// gitany.pool — the executor over accounts (design §7): jobs on slots, a token
// bucket and a cooldown state per slot, events in happening order.
//
// A Slot is an account; a Job is one step that runs on a slot of its scope.
// `--parallel` workers pop jobs and run each one OUTSIDE the lock — the
// transports are meant to be in flight at the same time, which is the point
// of the pool — and every mutable slot field is touched under one mutex. A
// failure is classified by the Error the job returns (design §7.4): a rate limit
// cools the slot and halves its rate, a 401 retires the slot for the run, a
// permission 403 asks another account, a transport failure retries an
// idempotent job on the same slot with backoff and never repeats a
// non-idempotent one (design §7.5: the remote state is unknown, so the result says
// so instead of guessing).
//
// The clock and the sleep are injected rather than a condition_variable on
// steady_clock: a fake clock never wakes a condvar, and a test that advances
// minutes of cooldown inside `sleep` runs the whole state machine in
// microseconds. A wait is therefore a sleep of exactly the time until the
// earliest cooldown ends or a token refills, bounded by `wait_limit` counted
// from the job's first wait; a wake-up that lost the slot to another worker
// simply computes the next wait.

export module gitany.pool;

import std;
import gitany.backend;

export namespace gitany::pool {

// Injected time: a test runs minutes of cooldown in microseconds by advancing
// its own clock inside `sleep` and returning at once.
using Clock = std::function<std::chrono::steady_clock::time_point()>;
using Sleep = std::function<void(std::chrono::milliseconds)>;

// One account and its limiter. The pool owns the mutable fields; a job sees
// them as a copy taken under the lock when it was admitted (the `run` argument).
struct Slot {
    std::string id;     // the account name, what events print
    std::string scope;  // "backend/host", e.g. "github/github.com": a job whose scope differs may not use the slot
    double      rps = 2.0;   // token bucket rate
    double      burst = 5.0; // bucket size; full at start
    enum class State { ready, cooling, invalid } state = State::ready;
    std::chrono::steady_clock::time_point cooldown_until{};
    int         consecutive_rate_limits = 0;
    double      tokens = burst; // bucket state
    std::chrono::steady_clock::time_point last_refill{};
};

struct Job {
    int         id;     // the caller's index: steps come back in this order
    std::string scope;  // which slots may serve it
    // Runs the job on the slot. The returned Error's code and fields drive the state machine.
    std::function<backend::Result<std::monostate>(const Slot& slot)> run;
    bool        idempotent = true;
};

struct Event {
    enum class Kind { retry, cooldown, invalid, requeue, start, done } kind;
    int                          job = -1;
    std::string                  slot;
    int                          attempt = 0; // the attempt the event is about, counting from 1
    std::chrono::milliseconds    after{};    // retry/cooldown: how long
    std::string                  reason;     // the HTTP status or "transport"
};

struct Options {
    std::size_t             parallel = 4;
    bool                    fail_fast = false;
    int                     retries = 3;          // idempotent retries per job per slot
    std::chrono::milliseconds retry_backoff{500}; // 0.5 s · 2^n, plus a jitter of 0–50%
    std::chrono::milliseconds cooldown_base{2000}; // 2 s · 2^n (n = consecutive rate limits of the slot), capped
    std::chrono::milliseconds cooldown_cap{60000};
    std::chrono::milliseconds wait_limit{300000};  // no usable slot for this long → the job fails RateLimit
    Clock                   clock = [] { return std::chrono::steady_clock::now(); };
    Sleep                   sleep = [](std::chrono::milliseconds d) { std::this_thread::sleep_for(d); };
    std::uint64_t           seed = 0;              // jitter
    std::function<void(const Event&)> on_event;    // called from worker threads, in happening order
};

struct Step {
    int                               id;
    backend::Result<std::monostate>   outcome;
    std::string                       slot;      // the slot that finished it ("" when never run)
    int                               attempts = 0;
    bool                              skipped = false; // --fail-fast: never started
    std::vector<std::string>          tried;          // slot ids tried, in order
};

struct Report {
    std::vector<Step>  steps;   // in job order, whatever the completion order
    std::vector<Event> events;  // in happening order
    // The batch's class: the heaviest failure in it (design §5.2: 6 > 3 > 4 > 2 > 5 > 7 > 8); 0 when all ok.
    int exit_code() const;
};

Report run(std::vector<Slot> slots, std::vector<Job> jobs, const Options& opts = {});

} // namespace gitany::pool

module :private;

namespace gitany::pool {

namespace {

using backend::ErrCode;
using backend::Error;
using Time = std::chrono::steady_clock::time_point;
using std::chrono::milliseconds;
constexpr Time        never = Time::max();
constexpr std::size_t npos  = std::numeric_limits<std::size_t>::max();
constexpr std::string_view transport = "transport";
constexpr std::string_view uncertain_remedy = "the remote state is unknown: check with a read (gitany … get) before repeating";

// The exit class of one error: core::exit_code's table (design §5.2), repeated here
// because core runs its flows through the pool and cannot be its import.
constexpr int exit_of(ErrCode code) noexcept {
    switch (code) {
    case ErrCode::Auth:      return 3;
    case ErrCode::RateLimit: return 4;
    case ErrCode::Verify:    return 6;
    case ErrCode::Usage:
    case ErrCode::Config:    return 2;
    case ErrCode::Remote:    return 5;
    case ErrCode::NotFound:  return 7;
    case ErrCode::Conflict:  return 8;
    case ErrCode::Internal:  return 1;
    }
    return 1;
}

// Which failure the batch reports: the heaviest (design §5.2: a verify failure is the
// one worth seeing; auth, rate-limit and usage are causes of the whole batch).
// Internal ranks below the listed classes so that it never masks one.
constexpr int rank_of(int exit) noexcept {
    switch (exit) {
    case 6: return 7;
    case 3: return 6;
    case 4: return 5;
    case 2: return 4;
    case 5: return 3;
    case 7: return 2;
    case 8: return 1;
    default: return 0;
    }
}

std::string reason_of(const Error& e) { return e.http > 0 ? std::to_string(e.http) : std::string(transport); }

bool is_permission(const Error& e) { return e.code == ErrCode::Remote && e.http == 403 && !e.rate_limited; }
bool is_transport(const Error& e) {
    return e.code == ErrCode::Remote && (e.http == 0 || e.http == 408 || e.http >= 500);
}

long long seconds_ceil(milliseconds d) { return std::max<long long>(1, (d.count() + 999) / 1000); }

std::string show(milliseconds d) {
    if (d.count() % 1000 == 0) return std::format("{} s", d.count() / 1000);
    return std::format("{} ms", d.count());
}

template <class Range, class F>
std::string join(const Range& parts, std::string_view sep, F text) {
    std::string out;
    for (const auto& p : parts) {
        if (!out.empty()) out += sep;
        out += text(p);
    }
    return out;
}

// A job's `run` is the caller's code over a transport; one that throws would
// end the worker thread, and with it the process. It is a failure of the job.
template <class F>
backend::Result<std::monostate> guarded(int id, F&& f) {
    try {
        return std::forward<F>(f)();
    } catch (const std::exception& e) {
        return std::unexpected(Error{ErrCode::Internal, std::format("job {} threw: {}", id, e.what()), "this is a bug in gitany: report it"});
    } catch (...) {
        return std::unexpected(Error{ErrCode::Internal, std::format("job {} threw something that is not a std::exception", id),
                                     "this is a bug in gitany: report it"});
    }
}

// What one job has done so far; owned by the one worker running it.
struct Progress {
    std::vector<char> tried;    // slot index -> ran there once (a same-slot retry is not a second try)
    int              forced = -1; // the slot a same-slot retry goes back to
    int              retries = 0; // transport retries done on the current slot
    std::optional<Time> first_wait; // where the wait budget started
    std::vector<std::pair<std::string, Error>> refusals; // permission 403: slot, its answer
    bool   have_last = false;
    Error  last; // the error of the latest attempt
};

} // namespace

int Report::exit_code() const {
    int exit = 0, rank = -1; // -1: Internal (rank 0) must be recordable too
    for (const auto& s : steps) {
        if (s.outcome) continue;
        const int code = exit_of(s.outcome.error().code);
        if (rank_of(code) > rank) {
            rank = rank_of(code);
            exit = code;
        }
    }
    return exit;
}

namespace {

struct State {
    struct Decision {
        enum class Kind { run, wait, fail, skip } kind;
        std::size_t              index = npos; // run
        Slot                     slot;         // run: as admitted, the token already taken
        milliseconds             wait{};       // wait
        std::optional<Error>     error;        // fail
    };

    const Options&      opts;
    std::vector<Slot>   slots;        // guarded by mu
    std::vector<double> initial_rps;  // guarded by mu: what a success restores
    std::size_t         rr = 0;       // guarded by mu: the round-robin cursor
    std::mt19937_64     rng;          // guarded by mu: the jitter
    bool                failed = false; // guarded by mu: a step failed
    int                 first_failed = 0; // guarded by mu
    std::mutex          mu;

    std::vector<Event>  events; // guarded by events_mu
    std::mutex          events_mu;

    std::vector<Step>   steps;        // element i is written by the worker of job i only
    std::atomic<std::size_t> next{0}; // the queue: the next job to pop

    State(const Options& o, std::vector<Slot>&& s, std::size_t jobs) : opts(o), slots(std::move(s)), rng(o.seed) {
        initial_rps.reserve(slots.size());
        for (const auto& slot : slots) initial_rps.push_back(slot.rps);
        steps.resize(jobs);
    }
    State(const State&)            = delete;
    State& operator=(const State&) = delete;

    // One mutex serializes the appends and the callback, so a consumer sees
    // events in the order they happened.
    void emit(const Event& e) {
        std::lock_guard lk{events_mu};
        events.push_back(e);
        if (opts.on_event) opts.on_event(e);
    }

    // The bucket refills lazily, against the injected clock, whenever the slot
    // is looked at; a cooling slot is ready again once its cooldown has passed.
    static void refresh(Slot& s, Time now) {
        const double elapsed = std::chrono::duration<double>(now - s.last_refill).count();
        if (elapsed > 0) {
            s.tokens = std::min(s.burst, s.tokens + s.rps * elapsed);
            s.last_refill = now;
        }
        if (s.state == Slot::State::cooling && now >= s.cooldown_until) s.state = Slot::State::ready;
    }

    // 1e-9: rps·elapsed may land just under the 1 that a whole number of ms refills.
    static bool has_token(const Slot& s) { return s.tokens >= 1.0 - 1e-9; }

    // When a slot that is not usable now becomes usable; `never` for one that
    // cannot (invalid for the run, or a bucket with no rate to refill it).
    static Time usable_at(const Slot& s, Time now) {
        if (s.state == Slot::State::invalid) return never;
        if (s.state == Slot::State::cooling) return s.cooldown_until;
        if (s.rps <= 0) return never;
        return now + milliseconds{static_cast<long long>(std::ceil((1.0 - s.tokens) / s.rps * 1000.0))};
    }

    // 2 s · 2^n over the slot's consecutive rate limits, capped (design §7.3).
    milliseconds cooldown_for(const Slot& s) const {
        const long long factor = 1ll << std::clamp(s.consecutive_rate_limits, 0, 30);
        return milliseconds{std::min(static_cast<long long>(opts.cooldown_base.count()) * factor,
                                     static_cast<long long>(opts.cooldown_cap.count()))};
    }

    // retry_backoff · 2^n plus a jitter of 0–50%, so that a batch that hit one
    // outage does not retry its jobs in step.
    milliseconds backoff(int n) {
        const double base = static_cast<double>(opts.retry_backoff.count() * (1ll << std::clamp(n, 0, 30)));
        const double jitter = std::uniform_real_distribution<double>{0.0, 0.5}(rng) * base;
        return milliseconds{static_cast<long long>(base + jitter)};
    }

    // The job's remaining slots (in scope, not tried — or the one forced slot)
    // and when each becomes usable.
    std::vector<std::pair<std::size_t, Time>> candidates(const Progress& p, std::string_view scope, int forced, Time now) const {
        std::vector<std::pair<std::size_t, Time>> out;
        for (std::size_t i = 0; i < slots.size(); ++i) {
            const Slot& s = slots[i];
            if (s.scope != scope) continue;
            if (forced >= 0 ? i != static_cast<std::size_t>(forced) : p.tried[i] != 0) continue;
            out.emplace_back(i, usable_at(s, now));
        }
        return out;
    }

    bool any_viable(const Progress& p, std::string_view scope, Time now) const {
        for (const auto& [i, at] : candidates(p, scope, -1, now))
            if (at != never) return true;
        return false;
    }

    // Takes a token from the job's next usable slot: the first in scope, not
    // yet tried, ready and with a token, scanning from the cursor — so that
    // consecutive jobs spread over the slots. `forced` is a same-slot retry:
    // that slot only, whatever the tried set says.
    std::optional<std::pair<std::size_t, Slot>> pick(const Progress& p, std::string_view scope, int forced) {
        const auto take = [&](std::size_t i) {
            Slot& s = slots[i];
            s.tokens = std::max(0.0, s.tokens - 1.0);
            return std::pair{i, s};
        };
        if (forced >= 0) {
            const std::size_t i = static_cast<std::size_t>(forced);
            return has_token(slots[i]) ? std::optional{take(i)} : std::nullopt;
        }
        const std::size_t n = slots.size();
        for (std::size_t k = 0; k < n; ++k) {
            const std::size_t i = (rr + k) % n;
            const Slot& s = slots[i];
            if (s.scope != scope || p.tried[i] != 0 || s.state != Slot::State::ready || !has_token(s)) continue;
            rr = (i + 1) % n;
            return take(i);
        }
        return std::nullopt;
    }

    // The job ran out of wait: the message names the slots it could have used
    // and what holds each, so the remedy's seconds can be checked against the
    // platform's own headers.
    Error wait_limit_error(const Job& job, const std::vector<std::pair<std::size_t, Time>>& cands, Time now) const {
        const auto held = [&](std::size_t i, Time at) {
            const Slot& s = slots[i];
            if (s.state == Slot::State::invalid) return std::string("invalid (401)");
            if (at == never) return std::string("out of tokens, no refill rate");
            const auto left = std::chrono::duration_cast<milliseconds>(at - now);
            return s.state == Slot::State::cooling ? std::format("cooling, {} more", show(left))
                                                   : std::format("out of tokens, next one in {}", show(left));
        };
        std::string details;
        Time        earliest = never;
        if (cands.empty()) {
            details = slots.empty()
                          ? std::string("the pool is empty")
                          : "the pool has no slot for that scope: " +
                                join(slots, ", ", [](const Slot& s) { return std::format("{} ({})", s.id, s.scope); });
        } else {
            for (const auto& [i, at] : cands) {
                if (!details.empty()) details += ", ";
                details += slots[i].id + ": " + held(i, at);
                if (at != never) earliest = std::min(earliest, at);
            }
        }
        const long long retry_s = earliest == never
                                      ? seconds_ceil(opts.wait_limit)
                                      : seconds_ceil(std::chrono::duration_cast<milliseconds>(earliest - now));
        return Error{ErrCode::RateLimit,
                     std::format("no usable slot for scope '{}' within {}: {}", job.scope, show(opts.wait_limit), details),
                     std::format("retry after {} s, or add an account to the pool", retry_s)};
    }

    // A job that never ran because every slot of its scope was retired by
    // another job's 401: an Auth failure, the class of the fact.
    Error invalid_error(const Job& job, const std::vector<std::pair<std::size_t, Time>>& cands) const {
        const std::string names = join(cands, ", ", [&](const auto& c) { return slots[c.first].id; });
        return Error{ErrCode::Auth, std::format("every slot for scope '{}' answered 401: {}", job.scope, names),
                     "gitany auth test " + slots[cands.front().first].id};
    }

    // One scheduling decision, under the lock: a slot to run on now, how long
    // to wait, or the end of the job.
    Decision schedule(const Job& job, const Step& step, Progress& p) {
        const Time now = opts.clock();
        for (auto& s : slots) refresh(s, now);
        // --fail-fast: a job that has not started yet never starts (design §7.2)
        if (opts.fail_fast && failed && step.attempts == 0) return {Decision::Kind::skip};
        if (auto got = pick(p, job.scope, p.forced)) {
            Decision d{Decision::Kind::run};
            d.index = got->first;
            d.slot  = std::move(got->second);
            return d;
        }
        const auto cands = candidates(p, job.scope, p.forced, now);
        if (!p.first_wait) p.first_wait = now;
        const milliseconds budget = opts.wait_limit - std::chrono::duration_cast<milliseconds>(now - *p.first_wait);
        if (budget <= milliseconds::zero()) return {Decision::Kind::fail, npos, {}, {}, wait_limit_error(job, cands, now)};
        Time earliest = never;
        bool unusable = !cands.empty();
        for (const auto& [i, at] : cands) {
            if (at != never) {
                unusable = false;
                earliest = std::min(earliest, at);
            } else if (slots[i].state != Slot::State::invalid) {
                unusable = false; // nothing to wait for, but not a 401 either: the limit decides
            }
        }
        // Every remaining slot answered 401 to some job: nothing will change by waiting.
        if (unusable) return {Decision::Kind::fail, npos, {}, {}, p.have_last ? p.last : invalid_error(job, cands)};
        milliseconds wait = budget;
        if (earliest != never) wait = std::min(std::chrono::duration_cast<milliseconds>(earliest - now), budget);
        if (wait <= milliseconds::zero()) wait = milliseconds{1}; // never spin at zero
        Decision d{Decision::Kind::wait};
        d.wait = wait;
        return d;
    }

    void succeed(std::size_t i, const Job& job, const Step& step) {
        {
            std::lock_guard lk{mu};
            // A success relearns the slot (design §7.3): the count restarts and the rate is the configured one again.
            slots[i].consecutive_rate_limits = 0;
            slots[i].rps                      = initial_rps[i];
        }
        emit(Event{Event::Kind::done, job.id, step.slot, step.attempts, {}, {}});
    }

    void finish(const Job& job, Step& step, std::string_view slot_id, Error err) {
        step.slot    = std::string(slot_id);
        step.outcome = std::unexpected(std::move(err));
        std::lock_guard lk{mu};
        if (!failed) {
            failed       = true;
            first_failed = job.id;
        }
    }

    void skip(Step& step) {
        int first = 0;
        {
            std::lock_guard lk{mu};
            first = first_failed;
        }
        step.skipped = true;
        step.outcome = std::unexpected(Error{ErrCode::Usage,
                                             std::format("not run: --fail-fast stopped the batch after job {} failed", first),
                                             "run again without --fail-fast to attempt the skipped steps"});
    }
};

// Every account refused: one error that says what each answered (design §7.4).
Error refusal_error(const Job& job, const std::vector<std::pair<std::string, Error>>& refusals) {
    std::string remedy;
    for (const auto& [id, e] : refusals)
        if (remedy.empty()) remedy = e.remedy;
    if (remedy.empty()) remedy = "check what the token may do: gitany auth test " + refusals.front().first;
    return Error{ErrCode::Remote,
                 std::format("403 from every slot for scope '{}': ", job.scope) +
                     join(refusals, "; ", [](const auto& r) { return r.first + ": " + r.second.message; }),
                 remedy, 403};
}

// Runs one job to its end: success, a failure, or skipped.
void execute(State& st, const Job& job, Step& step) {
    using Kind = State::Decision::Kind;
    Progress p;
    p.tried.assign(st.slots.size(), 0);
    for (;;) {
        State::Decision d;
        {
            std::lock_guard lk{st.mu};
            d = st.schedule(job, step, p);
        }
        if (d.kind == Kind::skip) {
            st.skip(step);
            return;
        }
        if (d.kind == Kind::fail) {
            st.finish(job, step, step.slot, std::move(*d.error));
            return;
        }
        if (d.kind == Kind::wait) {
            st.opts.sleep(d.wait);
            continue;
        }
        const std::size_t idx = d.index;
        const Slot         slot = std::move(d.slot);
        const bool         same_slot = p.forced >= 0;
        p.forced = -1;
        if (!same_slot) {
            p.retries = 0; // the retry budget is per slot
            step.tried.push_back(slot.id);
        }
        p.tried[idx] = 1;
        step.slot = slot.id;
        ++step.attempts;
        st.emit(Event{Event::Kind::start, job.id, slot.id, step.attempts, {}, {}});
        auto r = guarded(job.id, [&] { return job.run(slot); });
        if (r) {
            st.succeed(idx, job, step);
            return;
        }
        Error err = std::move(r).error();
        p.last       = err;
        p.have_last  = true;
        const std::string reason = reason_of(err);

        if (err.code == ErrCode::RateLimit) {
            milliseconds after;
            bool         viable;
            {
                std::lock_guard lk{st.mu};
                Slot& s  = st.slots[idx];
                const Time now = st.opts.clock();
                // Retry-After when the platform states it, else 2 s · 2^n over the consecutive rate limits (design §7.3).
                after = err.retry_after > std::chrono::seconds::zero()
                            ? std::chrono::duration_cast<milliseconds>(err.retry_after)
                            : st.cooldown_for(s);
                s.state         = Slot::State::cooling;
                s.cooldown_until = now + after;
                ++s.consecutive_rate_limits;
                s.rps = std::max(0.5, s.rps / 2.0);
                viable = st.any_viable(p, job.scope, now);
            }
            st.emit(Event{Event::Kind::cooldown, job.id, slot.id, step.attempts, after, reason});
            if (!viable) {
                st.finish(job, step, slot.id, std::move(err));
                return;
            }
            st.emit(Event{Event::Kind::requeue, job.id, slot.id, step.attempts, {}, reason});
            continue;
        }
        if (err.code == ErrCode::Auth) {
            bool viable;
            {
                std::lock_guard lk{st.mu};
                st.slots[idx].state = Slot::State::invalid;
                viable              = st.any_viable(p, job.scope, st.opts.clock());
            }
            st.emit(Event{Event::Kind::invalid, job.id, slot.id, step.attempts, {}, reason});
            if (!viable) {
                if (err.remedy.empty()) err.remedy = "gitany auth test " + slot.id;
                st.finish(job, step, slot.id, std::move(err));
                return;
            }
            st.emit(Event{Event::Kind::requeue, job.id, slot.id, step.attempts, {}, reason});
            continue;
        }
        if (is_permission(err)) {
            p.refusals.emplace_back(slot.id, err);
            bool viable;
            {
                std::lock_guard lk{st.mu};
                viable = st.any_viable(p, job.scope, st.opts.clock());
            }
            if (!viable) {
                st.finish(job, step, slot.id, refusal_error(job, p.refusals));
                return;
            }
            st.emit(Event{Event::Kind::requeue, job.id, slot.id, step.attempts, {}, reason});
            continue;
        }
        if (is_transport(err)) {
            // A non-idempotent request may have been applied before the
            // connection failed (design §7.5): the result says so instead of repeating it.
            if (!job.idempotent) {
                err.uncertain = true;
                err.remedy    = uncertain_remedy;
                st.finish(job, step, slot.id, std::move(err));
                return;
            }
            if (p.retries >= std::max(0, st.opts.retries)) {
                st.finish(job, step, slot.id, std::move(err));
                return;
            }
            milliseconds delay;
            {
                std::lock_guard lk{st.mu};
                delay = st.backoff(p.retries);
            }
            ++p.retries;
            st.emit(Event{Event::Kind::retry, job.id, slot.id, step.attempts, delay, reason});
            st.opts.sleep(delay);
            p.forced = static_cast<int>(idx);
            continue;
        }
        // Any other failure (404, 409, 422, usage, verify…) is the job's own: it
        // ends here, and the slot is untouched (design §7.4: the account is not the cause).
        st.finish(job, step, slot.id, std::move(err));
        return;
    }
}

} // namespace

Report run(std::vector<Slot> slots, std::vector<Job> jobs, const Options& opts) {
    State st{opts, std::move(slots), jobs.size()};
    for (std::size_t i = 0; i < jobs.size(); ++i) st.steps[i].id = jobs[i].id;
    // One worker per job in flight, never more than there are jobs.
    const std::size_t workers = std::min<std::size_t>(std::max<std::size_t>(opts.parallel, 1), jobs.size());
    const auto worker = [&] {
        for (;;) {
            const std::size_t i = st.next.fetch_add(1);
            if (i >= jobs.size()) return;
            bool stop = false;
            {
                std::lock_guard lk{st.mu};
                stop = opts.fail_fast && st.failed;
            }
            if (stop) {
                st.skip(st.steps[i]);
                continue;
            }
            execute(st, jobs[i], st.steps[i]);
        }
    };
    std::vector<std::jthread> threads;
    threads.reserve(workers);
    for (std::size_t k = 0; k < workers; ++k) threads.emplace_back(worker);
    // Joined before the report moves the vectors out: a worker still running
    // would write into storage the caller now owns.
    for (auto& t : threads) t.join();
    return Report{std::move(st.steps), std::move(st.events)};
}

} // namespace gitany::pool
