// pool: the executor over accounts, run against a fake clock. Every wait the
// pool takes goes through the injected sleep, which here only advances the
// clock: seconds of cooldown pass in microseconds, and the fake time at the
// end of a run is the time that batch really took on the platform.
import std;
import mcpplibs.mtest;

import gitany.backend;
import gitany.pool;

using namespace std::chrono_literals;
using namespace mcpplibs::mtest;
namespace xp = gitany::pool;
using gitany::backend::ErrCode;
using gitany::backend::Error;
using Result = gitany::backend::Result<std::monostate>;

namespace {

constexpr std::size_t npos = std::numeric_limits<std::size_t>::max();
const std::string     gh   = "github/github.com";

Error error(ErrCode code, int http, std::string message = {}, std::chrono::seconds retry_after = 0s) {
    Error e;
    e.code        = code;
    e.http        = http;
    e.message     = std::move(message);
    e.retry_after = retry_after;
    return e;
}
const Result ok = std::monostate{};
Result rate_limited(int http, std::chrono::seconds retry_after = 0s) {
    return std::unexpected(error(ErrCode::RateLimit, http, "rate limit", retry_after));
}
Result unauthorized() { return std::unexpected(error(ErrCode::Auth, 401, "bad credentials")); }
Result forbidden(std::string message = "no permission") {
    return std::unexpected(error(ErrCode::Remote, 403, std::move(message)));
}
Result server(int http = 503) { return std::unexpected(error(ErrCode::Remote, http, "server error")); }

xp::Slot slot(std::string id, std::string scope = gh, double rps = 2.0, double burst = 5.0) {
    xp::Slot s;
    s.id     = std::move(id);
    s.scope  = std::move(scope);
    s.rps    = rps;
    s.burst  = burst;
    s.tokens = burst;
    return s;
}

// A pool run's whole world: the clock the pool reads, the sleep it takes (which
// only advances that clock), and the per-slot script each job's run answers from.
struct Fake {
    std::atomic<long long>                     now_ms{0};
    std::mutex                                 mu;
    std::map<std::string, std::deque<Result>>  script; // per slot, answered in order; an exhausted script answers ok
    std::vector<std::tuple<int, std::string, long long>> calls; // (job, slot, fake time of the call)
    std::map<std::string, std::vector<xp::Slot>> seen;            // the slot as each run saw it
    std::atomic<int>                           live{0};
    std::atomic<int>                           busiest{0}; // runs in flight at once

    long long now() const { return now_ms.load(); }

    xp::Options options(std::size_t parallel = 1) {
        xp::Options o;
        o.parallel = parallel;
        o.clock    = [this] { return std::chrono::steady_clock::time_point{std::chrono::milliseconds{now_ms.load()}}; };
        o.sleep    = [this](std::chrono::milliseconds d) { now_ms.fetch_add(d.count()); };
        return o;
    }

    xp::Job job(int id, std::string_view scope = gh, bool idempotent = true) {
        return {id, std::string(scope),
                [this, id](const xp::Slot& s) -> Result {
                    const int in = ++live;
                    for (int b = busiest.load(); in > b && !busiest.compare_exchange_weak(b, in);) {}
                    struct Leave {
                        std::atomic<int>& live;
                        ~Leave() { --live; }
                    } leave{live};
                    std::lock_guard lk{mu};
                    calls.emplace_back(id, s.id, now_ms.load());
                    seen[s.id].push_back(s);
                    auto it = script.find(s.id);
                    if (it == script.end() || it->second.empty()) return ok;
                    Result r = it->second.front();
                    it->second.pop_front();
                    return r;
                },
                idempotent};
    }
    std::vector<xp::Job> jobs(int count, std::string_view scope = gh) {
        std::vector<xp::Job> out;
        for (int i = 0; i < count; ++i) out.push_back(job(i, scope));
        return out;
    }

    std::size_t count(const std::string& slot_id) const { return times(slot_id).size(); }
    std::vector<long long> times(const std::string& slot_id) const {
        std::vector<long long> out;
        for (const auto& [job, s, t] : calls)
            if (s == slot_id) out.push_back(t);
        return out;
    }
    std::vector<std::string> order() const {
        std::vector<std::string> out;
        for (const auto& [job, s, t] : calls) out.push_back(s);
        return out;
    }
    const std::vector<xp::Slot>& seen_on(const std::string& slot_id) const { return seen.at(slot_id); }
};

std::size_t index_of(const std::vector<xp::Event>& events, xp::Event::Kind kind, int job = -1) {
    for (std::size_t i = 0; i < events.size(); ++i)
        if (events[i].kind == kind && (job < 0 || events[i].job == job)) return i;
    return npos;
}
template <class P>
std::size_t index_where(const std::vector<xp::Event>& events, P pred) {
    for (std::size_t i = 0; i < events.size(); ++i)
        if (pred(events[i])) return i;
    return npos;
}
std::size_t count_of(const std::vector<xp::Event>& events, xp::Event::Kind kind) {
    std::size_t n = 0;
    for (const auto& e : events) n += e.kind == kind;
    return n;
}
std::vector<xp::Event> of_kind(const std::vector<xp::Event>& events, xp::Event::Kind kind) {
    std::vector<xp::Event> out;
    for (const auto& e : events)
        if (e.kind == kind) out.push_back(e);
    return out;
}
std::vector<long long> afters(const std::vector<xp::Event>& events, xp::Event::Kind kind) {
    std::vector<long long> out;
    for (const auto& e : events)
        if (e.kind == kind) out.push_back(e.after.count());
    return out;
}

} // namespace

UTest pool_suite{"pool", [] {
    "a 429 cools its slot, the job finishes on another, and the cooling slot is not retried before its cooldown ends"_test =
        [] {
            Fake f;
            f.script["A"].push_back(rate_limited(429));
            auto r = xp::run({slot("A"), slot("B")}, f.jobs(8), f.options());
            expect(fatal(eq(r.exit_code(), 0)));
            expect(fatal(eq(r.steps.size(), std::size_t{8})));
            expect(eq(f.count("A"), std::size_t{1}));
            expect(eq(f.count("B"), std::size_t{8}));
            expect(eq(r.steps[0].tried, std::vector<std::string>{"A", "B"}));
            expect(eq(r.steps[0].slot, std::string("B")));
            expect(eq(r.steps[0].attempts, 2));
            // B: five tokens at once, then one per 500 ms for the last three jobs
            expect(eq(f.now(), 1500));
            expect(eq(f.times("A"), std::vector<long long>{0}));
            const auto i = index_of(r.events, xp::Event::Kind::cooldown);
            expect(ne(i, npos));
            expect(eq(r.events[i].job, 0));
            expect(eq(r.events[i].slot, std::string("A")));
            expect(eq(r.events[i].attempt, 1));
            expect(eq(r.events[i].after, 2000ms));
            expect(eq(r.events[i].reason, std::string("429")));
            expect(eq(count_of(r.events, xp::Event::Kind::cooldown), std::size_t{1}));
        };

    "the cooldown doubles per consecutive 429 up to the cap, the rate halves to a floor, and a success resets both"_test =
        [] {
            Fake f;
            f.script["A"] = {rate_limited(429), rate_limited(429), rate_limited(429), rate_limited(429), ok, rate_limited(429)};
            auto opts      = f.options();
            opts.cooldown_base = 100ms;
            opts.cooldown_cap  = 250ms;
            // a burst of ten: no job waits for a token, the only waits are the cooldowns
            auto r = xp::run({slot("A", gh, 2.0, 10.0)}, f.jobs(6), opts);
            expect(fatal(eq(r.steps.size(), std::size_t{6})));
            expect(eq(r.exit_code(), 4));
            // 100 + 200 + 250 + 250: each job waits out the cooldown the one before earned
            expect(eq(f.now(), 800));
            expect(eq(afters(r.events, xp::Event::Kind::cooldown), std::vector<long long>{100, 200, 250, 250, 100}));
            // what each run saw of its slot: the rate halves 2 -> 1 -> 0.5 -> 0.5 (the floor), the count grows
            const auto& seen = f.seen_on("A");
            expect(fatal(eq(seen.size(), std::size_t{6})));
            const double rps[]  = {2.0, 1.0, 0.5, 0.5, 0.5, 2.0};
            const int    n[]    = {0, 1, 2, 3, 4, 0};
            for (std::size_t i = 0; i < 6; ++i) {
                expect(eq(seen[i].rps, rps[i])) << "run " << i;
                expect(eq(seen[i].consecutive_rate_limits, n[i])) << "run " << i;
                expect(eq(seen[i].state, xp::Slot::State::ready)) << "run " << i;
            }
            // the job 4 success restored the rate and the count before job 5's run
            for (const int i : {0, 1, 2, 3, 5}) expect(eq(r.steps[i].outcome.error().code, ErrCode::RateLimit));
            expect(static_cast<bool>(r.steps[4].outcome));
            expect(eq(count_of(r.events, xp::Event::Kind::requeue), std::size_t{0}));
        };

    "a Retry-After states the cooldown"_test = [] {
        Fake f;
        f.script["A"] = {rate_limited(403, 7s), ok};
        auto r        = xp::run({slot("A")}, f.jobs(2), f.options());
        expect(eq(r.exit_code(), 4));
        expect(static_cast<bool>(r.steps[1].outcome));
        expect(eq(f.now(), 7000));
        expect(eq(afters(r.events, xp::Event::Kind::cooldown), std::vector<long long>{7000}));
        expect(eq(r.events[1].reason, std::string("403")));
    };

    "a job runs at most once on each slot, whatever the answers"_test = [] {
        Fake f;
        f.script["A"] = {forbidden("A: no")};
        f.script["B"] = {forbidden("B: no")};
        f.script["C"] = {forbidden("C: no")};
        auto r = xp::run({slot("A"), slot("B"), slot("C")}, f.jobs(1), f.options());
        expect(eq(r.exit_code(), 5));
        expect(eq(f.order(), std::vector<std::string>{"A", "B", "C"}));
        expect(eq(r.steps[0].tried, std::vector<std::string>{"A", "B", "C"}));
        expect(eq(r.steps[0].attempts, 3));
        const auto& e = r.steps[0].outcome.error();
        expect(eq(e.code, ErrCode::Remote));
        expect(eq(e.http, 403));
        expect(contains(e.message, "A: no"));
        expect(contains(e.message, "B: no"));
        expect(contains(e.message, "C: no"));
        expect(contains(e.message, gh));
        expect(eq(e.remedy, std::string("check what the token may do: gitany auth test A")));
        expect(eq(count_of(r.events, xp::Event::Kind::requeue), std::size_t{2}));
        expect(eq(f.now(), 0));
    };

    "a permission 403 moves the job to another slot and leaves the refusing one untouched"_test = [] {
        Fake f;
        f.script["A"] = {forbidden("A lacks the scope")};
        auto r        = xp::run({slot("A"), slot("B")}, f.jobs(2), f.options());
        expect(fatal(eq(r.exit_code(), 0)));
        expect(eq(r.steps[0].tried, std::vector<std::string>{"A", "B"}));
        expect(eq(r.steps[0].attempts, 2));
        const auto i = index_of(r.events, xp::Event::Kind::requeue);
        expect(ne(i, npos));
        expect(eq(r.events[i].reason, std::string("403")));
        expect(eq(r.events[i].job, 0));
        // the next job rotates back to A: nothing happened to it
        expect(eq(f.order(), std::vector<std::string>{"A", "B", "A"}));
    };

    "a 429 or a 401 on every slot ends the job after one try per slot"_test = [] {
        for (const auto& [answer, code] : std::array<std::pair<Result, ErrCode>, 2>{{{rate_limited(429), ErrCode::RateLimit}, {unauthorized(), ErrCode::Auth}}}) {
            Fake f;
            for (const char* id : {"A", "B", "C"}) f.script[id].push_back(answer);
            auto r = xp::run({slot("A"), slot("B"), slot("C")}, f.jobs(1), f.options());
            expect(eq(f.order(), std::vector<std::string>{"A", "B", "C"}));
            expect(eq(r.steps[0].attempts, 3));
            expect(eq(r.steps[0].tried.size(), std::size_t{3}));
            expect(eq(r.steps[0].outcome.error().code, code));
            expect(eq(count_of(r.events, xp::Event::Kind::requeue), std::size_t{2}));
            expect(eq(f.now(), 0));
        }
    };

    "a 401 retires the slot for the run and the job finishes on another"_test = [] {
        Fake f;
        f.script["A"] = {unauthorized()};
        auto r        = xp::run({slot("A"), slot("B")}, f.jobs(6), f.options());
        expect(fatal(eq(r.exit_code(), 0)));
        expect(eq(f.count("A"), std::size_t{1}));
        expect(eq(r.steps[0].tried, std::vector<std::string>{"A", "B"}));
        const auto i = index_of(r.events, xp::Event::Kind::invalid);
        expect(ne(i, npos));
        expect(eq(r.events[i].slot, std::string("A")));
        expect(eq(r.events[i].reason, std::string("401")));
        expect(eq(r.events[i].job, 0));
        expect(eq(r.events[i + 1].kind, xp::Event::Kind::requeue));
        expect(eq(count_of(r.events, xp::Event::Kind::invalid), std::size_t{1}));
    };

    "401 from every slot fails the job with Auth, and the batch exits 3"_test = [] {
        Fake f;
        f.script["A"] = {unauthorized()};
        f.script["B"] = {unauthorized()};
        auto r        = xp::run({slot("A"), slot("B")}, f.jobs(2), f.options());
        expect(eq(r.exit_code(), 3));
        expect(eq(r.steps[0].outcome.error().code, ErrCode::Auth));
        expect(eq(r.steps[0].attempts, 2));
        expect(eq(r.steps[0].outcome.error().remedy, std::string("gitany auth test B")));
        // the second job never ran: every slot is retired, and there is nothing to wait for
        expect(eq(r.steps[1].attempts, 0));
        expect(eq(r.steps[1].slot, std::string{}));
        expect(eq(r.steps[1].outcome.error().code, ErrCode::Auth));
        expect(contains(r.steps[1].outcome.error().message, "A"));
        expect(contains(r.steps[1].outcome.error().message, "B"));
        expect(contains(r.steps[1].outcome.error().remedy, "gitany auth test"));
        expect(eq(f.now(), 0));
        expect(eq(f.calls.size(), std::size_t{2}));
    };

    "an idempotent job retries the same slot after 0.5 s·2^n plus a jitter of at most 50%, and succeeds on the 3rd attempt"_test =
        [] {
            Fake f;
            f.script["A"] = {server(503), std::unexpected(error(ErrCode::Remote, 0, "connection reset")), ok};
            auto r        = xp::run({slot("A", gh, 50.0, 50.0)}, f.jobs(1), f.options());
            expect(fatal(static_cast<bool>(r.steps[0].outcome)));
            expect(eq(r.exit_code(), 0));
            expect(eq(r.steps[0].attempts, 3));
            expect(eq(r.steps[0].tried, std::vector<std::string>{"A"}));
            expect(eq(r.steps[0].slot, std::string("A")));
            expect(eq(f.order(), std::vector<std::string>{"A", "A", "A"}));
            const auto retries = of_kind(r.events, xp::Event::Kind::retry);
            expect(fatal(eq(retries.size(), std::size_t{2})));
            expect(eq(retries[0].reason, std::string("503")));
            expect(eq(retries[0].attempt, 1));
            expect(eq(retries[1].reason, std::string("transport")));
            expect(eq(retries[1].attempt, 2));
            expect(ge(retries[0].after, 500ms));
            expect(le(retries[0].after, 750ms));
            expect(ge(retries[1].after, 1000ms));
            expect(le(retries[1].after, 1500ms));
            expect(eq(std::chrono::milliseconds{f.now()}, retries[0].after + retries[1].after));
            const std::vector kinds = {xp::Event::Kind::start, xp::Event::Kind::retry, xp::Event::Kind::start,
                                       xp::Event::Kind::retry, xp::Event::Kind::start, xp::Event::Kind::done};
            expect(fatal(eq(r.events.size(), kinds.size())));
            for (std::size_t i = 0; i < kinds.size(); ++i) expect(eq(r.events[i].kind, kinds[i])) << "event " << i;
            expect(eq(r.events.back().attempt, 3));
        };

    "three retries back off 0.5 s, 1 s and 2 s and the fourth attempt succeeds"_test = [] {
        Fake f;
        f.script["A"] = {server(500), server(503), server(500), ok};
        auto r        = xp::run({slot("A", gh, 50.0, 50.0)}, f.jobs(1), f.options());
        expect(static_cast<bool>(r.steps[0].outcome));
        expect(eq(r.steps[0].attempts, 4));
        const auto retries = of_kind(r.events, xp::Event::Kind::retry);
        expect(fatal(eq(retries.size(), std::size_t{3})));
        expect(ge(retries[2].after, 2000ms));
        expect(le(retries[2].after, 3000ms));
        expect(eq(std::chrono::milliseconds{f.now()}, retries[0].after + retries[1].after + retries[2].after));
    };

    "the retries stop at `retries`, and the slot is untouched"_test = [] {
        Fake f;
        f.script["A"] = {server(500), server(500), server(500), server(500)};
        auto r        = xp::run({slot("A", gh, 50.0, 50.0)}, f.jobs(2), f.options());
        expect(eq(r.exit_code(), 5));
        expect(eq(r.steps[0].attempts, 4));
        expect(eq(r.steps[0].outcome.error().http, 500));
        expect(eq(r.steps[0].outcome.error().uncertain, false));
        expect(eq(count_of(r.events, xp::Event::Kind::retry), std::size_t{3}));
        // the next job runs on the slot at once: no cooldown, no requeue
        expect(static_cast<bool>(r.steps[1].outcome));
        expect(eq(r.steps[1].attempts, 1));
        expect(eq(count_of(r.events, xp::Event::Kind::cooldown), std::size_t{0}));
        expect(eq(count_of(r.events, xp::Event::Kind::requeue), std::size_t{0}));
        expect(eq(f.seen_on("A")[4].state, xp::Slot::State::ready));
        expect(eq(std::chrono::milliseconds{f.now()},
                  of_kind(r.events, xp::Event::Kind::retry)[0].after + of_kind(r.events, xp::Event::Kind::retry)[1].after +
                      of_kind(r.events, xp::Event::Kind::retry)[2].after));
    };

    "a 408 is retried like a transport failure, and `retries = 0` means none"_test = [] {
        Fake f;
        f.script["A"] = {server(408), ok};
        auto r        = xp::run({slot("A")}, f.jobs(1), f.options());
        expect(static_cast<bool>(r.steps[0].outcome));
        expect(eq(r.steps[0].attempts, 2));
        expect(eq(of_kind(r.events, xp::Event::Kind::retry)[0].reason, std::string("408")));

        Fake g;
        g.script["A"] = {server(408)};
        auto opts     = g.options();
        opts.retries  = 0;
        auto r2       = xp::run({slot("A")}, g.jobs(1), opts);
        expect(eq(r2.steps[0].attempts, 1));
        expect(eq(r2.steps[0].outcome.error().http, 408));
        expect(eq(count_of(r2.events, xp::Event::Kind::retry), std::size_t{0}));
        expect(eq(g.now(), 0));
    };

    "a non-idempotent job fails at once on a transport failure, uncertain"_test = [] {
        for (const int http : {0, 408, 500, 503}) {
            Fake f;
            f.script["A"] = {std::unexpected(error(ErrCode::Remote, http, "gone"))};
            auto jobs     = f.jobs(1);
            jobs[0].idempotent = false;
            auto r = xp::run({slot("A")}, std::move(jobs), f.options());
            expect(eq(r.exit_code(), 5)) << "http " << http;
            expect(eq(r.steps[0].attempts, 1)) << "http " << http;
            const auto& e = r.steps[0].outcome.error();
            expect(eq(e.uncertain, true));
            expect(eq(e.http, http));
            expect(eq(e.message, std::string("gone")));
            expect(eq(e.remedy, std::string("the remote state is unknown: check with a read (gitany … get) before repeating")));
            expect(eq(count_of(r.events, xp::Event::Kind::retry), std::size_t{0}));
            expect(eq(f.now(), 0));
        }
    };

    "a 404, 409, 422, usage or verify failure ends the job at once and leaves the slot usable"_test = [] {
        Fake f;
        f.script["A"] = {std::unexpected(error(ErrCode::NotFound, 404, "no such release")),
                         std::unexpected(error(ErrCode::Conflict, 409, "exists")),
                         std::unexpected(error(ErrCode::Remote, 422, "unprocessable")),
                         std::unexpected(error(ErrCode::Usage, 0, "flag")),
                         std::unexpected(error(ErrCode::Verify, 0, "hash mismatch")),
                         ok};
        auto r = xp::run({slot("A", gh, 2.0, 10.0)}, f.jobs(6), f.options());
        expect(eq(r.exit_code(), 6));
        const ErrCode codes[] = {ErrCode::NotFound, ErrCode::Conflict, ErrCode::Remote, ErrCode::Usage, ErrCode::Verify};
        for (std::size_t i = 0; i < 5; ++i) {
            expect(eq(r.steps[i].attempts, 1)) << "step " << i;
            expect(eq(r.steps[i].tried, std::vector<std::string>{"A"})) << "step " << i;
            expect(eq(r.steps[i].outcome.error().code, codes[i])) << "step " << i;
        }
        expect(eq(count_of(r.events, xp::Event::Kind::requeue), std::size_t{0}));
        expect(eq(count_of(r.events, xp::Event::Kind::retry), std::size_t{0}));
        expect(eq(count_of(r.events, xp::Event::Kind::cooldown), std::size_t{0}));
        expect(static_cast<bool>(r.steps[5].outcome));
        expect(eq(f.now(), 0));
    };

    "--fail-fast marks the jobs that never started as skipped"_test = [] {
        Fake f;
        f.script["A"] = {ok, std::unexpected(error(ErrCode::NotFound, 404, "no such release"))};
        auto opts     = f.options();
        opts.fail_fast = true;
        auto r = xp::run({slot("A")}, f.jobs(5), opts);
        // the skipped carry Usage, which beats the NotFound that stopped the batch
        expect(eq(r.exit_code(), 2));
        expect(fatal(eq(r.steps.size(), std::size_t{5})));
        expect(static_cast<bool>(r.steps[0].outcome));
        expect(eq(r.steps[0].skipped, false));
        expect(eq(r.steps[1].outcome.error().code, ErrCode::NotFound));
        expect(eq(r.steps[1].skipped, false));
        for (int i = 2; i < 5; ++i) {
            expect(eq(r.steps[i].skipped, true)) << "step " << i;
            expect(eq(r.steps[i].outcome.error().code, ErrCode::Usage)) << "step " << i;
            expect(contains(r.steps[i].outcome.error().message, "not run: --fail-fast")) << "step " << i;
            expect(contains(r.steps[i].outcome.error().message, "job 1")) << "step " << i;
            expect(eq(r.steps[i].attempts, 0)) << "step " << i;
            expect(eq(r.steps[i].slot, std::string{})) << "step " << i;
        }
        expect(eq(f.calls.size(), std::size_t{2}));
        expect(eq(count_of(r.events, xp::Event::Kind::start), std::size_t{2}));
    };

    "--fail-fast keeps the class of a first failure heavier than Usage"_test = [] {
        for (const auto& [first, exit] : std::array<std::pair<Error, int>, 3>{{{error(ErrCode::Auth, 401, "x"), 3},
                                                                              {error(ErrCode::RateLimit, 429, "x"), 4},
                                                                              {error(ErrCode::Verify, 0, "x"), 6}}}) {
            Fake f;
            f.script["A"] = {std::unexpected(first)};
            auto opts     = f.options();
            opts.fail_fast = true;
            auto r = xp::run({slot("A")}, f.jobs(3), opts);
            expect(eq(r.exit_code(), exit));
            expect(eq(r.steps[1].skipped, true));
            expect(eq(r.steps[2].skipped, true));
        }
    };

    "--fail-fast lets the jobs already running finish"_test = [] {
        Fake f;
        // job 0 fails only once job 1 is in flight: that one is running, the rest are pending
        std::latch in_flight{1};
        auto jobs = f.jobs(4);
        const auto plain = jobs[1].run;
        jobs[0].run = [&in_flight](const xp::Slot&) -> Result {
            in_flight.wait();
            return std::unexpected(error(ErrCode::NotFound, 404, "no such release"));
        };
        jobs[1].run = [plain, &in_flight](const xp::Slot& s) -> Result {
            in_flight.count_down();
            std::this_thread::sleep_for(20ms);
            return plain(s);
        };
        auto opts = f.options(2);
        opts.fail_fast = true;
        auto r = xp::run({slot("A"), slot("B")}, std::move(jobs), opts);
        expect(fatal(eq(r.exit_code(), 2)));
        expect(static_cast<bool>(r.steps[1].outcome));
        expect(eq(r.steps[1].skipped, false));
        expect(eq(r.steps[0].outcome.error().code, ErrCode::NotFound));
        expect(eq(r.steps[2].skipped, true));
        expect(eq(r.steps[3].skipped, true));
    };

    "the token bucket bounds the runs: the burst at once, then rps per second"_test = [] {
        for (const std::size_t parallel : {std::size_t{1}, std::size_t{4}}) {
            Fake f;
            auto r = xp::run({slot("A", gh, 2.0, 5.0)}, f.jobs(100), f.options(parallel));
            expect(fatal(eq(r.exit_code(), 0)));
            expect(fatal(eq(f.calls.size(), std::size_t{100})));
            // by fake time T at most 5 + 2·T/1000 runs have started
            for (std::size_t k = 0; k < f.calls.size(); ++k) {
                const auto t = std::get<2>(f.calls[k]);
                expect(le(static_cast<double>(k) + 1.0, 5.0 + 2.0 * static_cast<double>(t) / 1000.0 + 1e-9))
                    << "run " << k << " at " << t << " ms with parallel " << parallel;
            }
            // (100 − 5) tokens at 2 per second
            expect(ge(f.now(), 47500));
            // the first run a single worker sees took the first token; with several
            // workers the runs record in the order they reach the fake, so the first
            // seen may be the second or third take (a Windows thread starts slower)
            if (parallel == 1) expect(eq(f.seen_on("A")[0].tokens, 4.0));
            else expect(ge(f.seen_on("A")[0].tokens, 4.0 - static_cast<double>(parallel - 1)));
        }
        // and exactly: one worker takes the burst, then waits 500 ms per token
        Fake f;
        (void)xp::run({slot("A", gh, 2.0, 5.0)}, f.jobs(100), f.options());
        expect(eq(f.now(), 47500));
        expect(eq(f.times("A")[5], 500));
        expect(eq(f.times("A")[99], 47500));
    };

    "a job whose scope has no slot waits out wait_limit and fails RateLimit, naming the slots"_test = [] {
        Fake f;
        auto opts = f.options();
        opts.wait_limit = 1000ms;
        auto jobs = f.jobs(1, "gitlab/gitlab.com");
        auto r    = xp::run({slot("A"), slot("B", "gitee/gitee.com")}, std::move(jobs), opts);
        expect(eq(r.exit_code(), 4));
        expect(eq(f.calls.size(), std::size_t{0}));
        expect(eq(f.now(), 1000));
        const auto& e = r.steps[0].outcome.error();
        expect(eq(e.code, ErrCode::RateLimit));
        expect(contains(e.message, "gitlab/gitlab.com"));
        expect(contains(e.message, "A"));
        expect(contains(e.message, "B"));
        expect(eq(e.remedy, std::string("retry after 1 s, or add an account to the pool")));
        expect(eq(r.steps[0].attempts, 0));
        expect(eq(r.steps[0].slot, std::string{}));
    };

    "a slot cooling past wait_limit fails the job RateLimit with the cooldown left"_test = [] {
        Fake f;
        f.script["A"] = {rate_limited(403, 30s)};
        auto opts     = f.options();
        opts.wait_limit = 1000ms;
        auto r = xp::run({slot("A")}, f.jobs(2), opts);
        expect(eq(r.exit_code(), 4));
        expect(eq(f.now(), 1000));
        expect(eq(f.count("A"), std::size_t{1}));
        const auto& e = r.steps[1].outcome.error();
        expect(eq(e.code, ErrCode::RateLimit));
        expect(contains(e.message, "A"));
        expect(contains(e.message, "29 s"));
        expect(eq(e.remedy, std::string("retry after 29 s, or add an account to the pool")));
        // the second job never ran: it waited out the limit while A was cooling
        expect(eq(r.steps[1].attempts, 0));
        expect(eq(r.steps[1].slot, std::string{}));
    };

    "a cooling slot is waited for and serves again when its cooldown has passed"_test = [] {
        Fake f;
        f.script["A"] = {rate_limited(429), ok};
        auto opts     = f.options();
        opts.cooldown_base = 300ms;
        auto r = xp::run({slot("A")}, f.jobs(2), opts);
        expect(eq(r.exit_code(), 4));
        expect(static_cast<bool>(r.steps[1].outcome));
        expect(eq(f.now(), 300));
        expect(eq(f.seen_on("A")[1].state, xp::Slot::State::ready));
        expect(eq(f.seen_on("A")[1].consecutive_rate_limits, 1));
    };

    "steps come back in job order whatever the completion order"_test = [] {
        Fake f;
        auto jobs     = f.jobs(3);
        const auto plain = jobs[0].run;
        jobs[0].run      = [plain](const xp::Slot& s) -> Result {
            std::this_thread::sleep_for(60ms);
            return plain(s);
        };
        auto r = xp::run({slot("A"), slot("B")}, std::move(jobs), f.options(3));
        expect(fatal(eq(r.exit_code(), 0)));
        expect(fatal(eq(r.steps.size(), std::size_t{3})));
        for (int i = 0; i < 3; ++i) {
            expect(eq(r.steps[i].id, i));
            expect(static_cast<bool>(r.steps[i].outcome));
        }
        // job 0 was the last to finish
        expect(eq(r.events.back().kind, xp::Event::Kind::done));
        expect(eq(r.events.back().job, 0));
        expect(lt(index_of(r.events, xp::Event::Kind::done, 1), r.events.size() - 1));
        expect(lt(index_of(r.events, xp::Event::Kind::done, 2), r.events.size() - 1));
    };

    "the exit code is the heaviest failure class in the batch"_test = [] {
        // lightest first; each prefix's exit is its last entry's class
        const std::vector<std::pair<Error, int>> ladder = {
            {error(ErrCode::Conflict, 409, "exists"), 8},       {error(ErrCode::NotFound, 404, "missing"), 7},
            {error(ErrCode::Remote, 422, "unprocessable"), 5},  {error(ErrCode::Usage, 0, "flag"), 2},
            {error(ErrCode::RateLimit, 429, "limited"), 4},     {error(ErrCode::Auth, 401, "credentials"), 3},
            {error(ErrCode::Verify, 0, "hash mismatch"), 6},
        };
        for (std::size_t n = 1; n <= ladder.size(); ++n) {
            Fake f;
            std::vector<xp::Slot> slots;
            std::vector<xp::Job>  jobs;
            // one scope per job, so each failure is the step's own and no slot is retired under another
            for (std::size_t i = 0; i < n; ++i) {
                const std::string scope = std::format("s{}", i);
                slots.push_back(slot(std::format("account{}", i), scope));
                const Error e = ladder[i].first;
                jobs.push_back({static_cast<int>(i), scope, [e](const xp::Slot&) -> Result { return std::unexpected(e); }, true});
            }
            auto r = xp::run(std::move(slots), std::move(jobs), f.options());
            expect(fatal(eq(r.steps.size(), n)));
            expect(eq(r.exit_code(), ladder[n - 1].second)) << "with " << n << " failing steps";
        }
        Fake f;
        auto all_ok = xp::run({slot("A")}, f.jobs(3), f.options());
        expect(eq(all_ok.exit_code(), 0));
    };

    "events are in happening order: a cooldown precedes the requeue it causes, and on_event sees the same sequence"_test =
        [] {
            Fake f;
            f.script["A"] = {rate_limited(429)};
            auto opts     = f.options();
            std::mutex    mu;
            std::vector<std::pair<xp::Event::Kind, int>> seen;
            opts.on_event = [&](const xp::Event& e) {
                std::lock_guard lk{mu};
                seen.emplace_back(e.kind, e.job);
            };
            auto r = xp::run({slot("A"), slot("B")}, f.jobs(3), opts);
            expect(fatal(eq(r.exit_code(), 0)));
            const auto cool = index_of(r.events, xp::Event::Kind::cooldown, 0);
            const auto requeue = index_of(r.events, xp::Event::Kind::requeue, 0);
            const auto second = index_where(r.events, [](const xp::Event& e) { return e.kind == xp::Event::Kind::start && e.job == 0 && e.attempt == 2; });
            expect(fatal(ne(cool, npos)));
            expect(fatal(ne(requeue, npos)));
            expect(fatal(ne(second, npos)));
            expect(eq(second, requeue + 1));
            expect(lt(cool, requeue));
            expect(eq(r.events[cool - 1].kind, xp::Event::Kind::start));
            expect(eq(r.events[requeue].slot, r.events[cool].slot));
            // the callback ran under the same lock as the append: same count, same order
            expect(fatal(eq(seen.size(), r.events.size())));
            for (std::size_t i = 0; i < seen.size(); ++i) {
                expect(eq(seen[i].first, r.events[i].kind)) << "event " << i;
                expect(eq(seen[i].second, r.events[i].job)) << "event " << i;
            }
        };

    "consecutive jobs spread over the ready slots"_test = [] {
        Fake f;
        auto r = xp::run({slot("A"), slot("B"), slot("C")}, f.jobs(6), f.options());
        expect(eq(r.exit_code(), 0));
        expect(eq(f.order(), std::vector<std::string>{"A", "B", "C", "A", "B", "C"}));
    };

    "workers run jobs outside the lock, at most min(parallel, jobs) at once"_test = [] {
        // every run waits at a gate of that size: the pool must have exactly that many in flight
        const auto busiest_with = [](std::size_t parallel, int jobs) {
            Fake f;
            std::barrier gate{static_cast<std::ptrdiff_t>(std::min(parallel, static_cast<std::size_t>(jobs)))};
            auto body = [&f, &gate](const xp::Slot&) -> Result {
                const int in = ++f.live;
                for (int b = f.busiest.load(); in > b && !f.busiest.compare_exchange_weak(b, in);) {}
                gate.arrive_and_wait();
                --f.live;
                return ok;
            };
            std::vector<xp::Job> list;
            for (int i = 0; i < jobs; ++i) list.push_back({i, gh, body, true});
            (void)xp::run({slot("A"), slot("B"), slot("C"), slot("D", gh, 2.0, 50.0)}, std::move(list), f.options(parallel));
            return f.busiest.load();
        };
        expect(eq(busiest_with(2, 6), 2));
        expect(eq(busiest_with(4, 2), 2));
        expect(eq(busiest_with(4, 8), 4));
    };

    "a run that throws is an Internal failure, and the batch goes on"_test = [] {
        Fake f;
        auto jobs = f.jobs(2);
        jobs[0].run = [](const xp::Slot&) -> Result { throw std::runtime_error("boom"); };
        auto r = xp::run({slot("A")}, std::move(jobs), f.options());
        expect(eq(r.exit_code(), 1));
        expect(eq(r.steps[0].outcome.error().code, ErrCode::Internal));
        expect(contains(r.steps[0].outcome.error().message, "boom"));
        expect(static_cast<bool>(r.steps[1].outcome));
    };

    "an empty batch and an empty pool"_test = [] {
        Fake f;
        auto none = xp::run({slot("A")}, {}, f.options());
        expect(eq(none.exit_code(), 0));
        expect(none.steps.empty());
        expect(none.events.empty());
        auto opts = f.options();
        opts.wait_limit = 10ms;
        auto empty = xp::run({}, f.jobs(1), opts);
        expect(eq(empty.exit_code(), 4));
        expect(contains(empty.steps[0].outcome.error().message, "the pool is empty"));
        expect(eq(f.now(), 10));
    };
}};
