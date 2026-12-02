// gitany.history — what gitany did, for review; never what it used to do it (design §9.1).
//
// The record is built from typed fields by allowlist: op, backend, account
// NAME, target ids, result, time. The only free text is an error message, and
// it passes a history-specific sanitizer; then every string of the finished
// record is re-scanned against the resolved token (by value) and the credential
// shapes — a hit becomes "[redacted]" and the record says so, and the record is
// still written: an audit trail that loses the fact that an operation happened
// is worth less than one that loses a sentence. Never recorded, by structure:
// headers, URL queries, bodies, the token in any form, environment values,
// local paths (HOME becomes ~), e-mail addresses.
//
// JSON Lines at <config dir>/history.jsonl, one line per operation step, the
// config's 0600 rule. Levels (design §9.1): ops names targets, names hashes them,
// minimal drops them. History never fails a command.

module;

export module gitany.history;

import std;
import mcpplibs.os.fs;
import mcpplibs.mwrap.xxhash;
import mcpplibs.os.random;
import nlohmann.json;
import gitany.config;
import gitany.sanitize;
import gitany.vault;
namespace os = mcpplibs::os;

export namespace gitany::history {

struct Target {
    std::string owner;
    std::string repo;
    std::string tag;
    std::string id; // a remote id (a release's), when the platform stated one
};

struct Entry {
    std::string ts;  // UTC, ISO 8601, seconds
    std::string run; // one id per invocation; --json output carries it too
    long        seq  = 1;
    std::string op;      // "release.create", the design §3.1 grammar
    std::string backend; // registry id; "" when none was resolved
    std::string account; // the config's account name
    Target      target;
    bool        ok       = true;
    int         exit     = 0;
    long        duration_ms = 0;
    bool        dry_run  = false;
    std::string version;
    bool        has_error = false;
    std::string error_code;
    std::string error_message;
    std::string error_remedy;
    bool        redacted  = false;
};

// UTC as "2026-12-01T05:40:12Z": text that sorts by time and prefixes by day.
// system_clock and gmtime, not utc_clock: libc++ 23 has no utc_clock.
inline std::string iso_utc(std::chrono::sys_seconds t) {
    const std::time_t tt = std::chrono::system_clock::to_time_t(t);
    const std::tm*   tm = std::gmtime(&tt);
    if (!tm) return "1970-01-01T00:00:00Z";
    return std::format("{:04d}-{:02d}-{:02d}T{:02d}:{:02d}:{:02d}Z", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
                       tm->tm_hour, tm->tm_min, tm->tm_sec);
}

inline std::string now_iso() {
    return iso_utc(std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
}

// "r" + six hex digits from the system's generator; a clock-based id would
// repeat between agents running in the same second.
inline std::string new_run_id() {
    std::array<std::byte, 3> b{};
    if (!vault::random_bytes(b)) b.fill(std::byte{0});
    return std::format("r{:02x}{:02x}{:02x}", std::to_integer<unsigned>(b[0]), std::to_integer<unsigned>(b[1]),
                       std::to_integer<unsigned>(b[2]));
}

// --- the history-specific sanitizer (design §9.2) ---------------------------------------

// HOME under `home` becomes ~; each secret (by value) becomes <redacted>; the
// credential shapes and URL queries go the way of sanitize::scrub; the local
// part of an e-mail address goes. Idempotent.
inline std::string sanitize_free_text(std::string_view text, std::span<const std::string> secrets,
                                      std::string_view home) {
    std::string out(text);
    if (!home.empty()) {
        for (auto at = out.find(home); at != std::string::npos; at = out.find(home, at + 1))
            out.replace(at, home.size(), "~");
    }
    out = sanitize::mask(out, secrets);
    out = sanitize::scrub(out);
    static const std::regex mail(R"((\b[A-Za-z0-9._%+-]+)@([A-Za-z0-9.-]+\.[A-Za-z]{2,}))", std::regex::optimize);
    out = std::regex_replace(out, mail, "***@$2");
    return out;
}

// --- shaping -------------------------------------------------------------------------

namespace detail {

inline std::string hashed(std::string_view value) {
    return std::format("h:{:016x}", XXH3_64bits(value.data(), value.size())).substr(0, 10);
}

inline bool hit(const std::string& value, std::span<const std::string> secrets) {
    for (const auto& s : secrets)
        if (s.size() >= 8 && value.find(s) != std::string::npos) return true;
    return sanitize::has_credential_shape(value);
}

// Re-scan (design §9.2): every string of the finished record against the
// secrets and the shapes; a hit is replaced, and the record says so.
inline bool redact_strings(nlohmann::json& j, std::span<const std::string> secrets) {
    bool any = false;
    if (j.is_string()) {
        if (hit(j.get_ref<const std::string&>(), secrets)) {
            j = "[redacted]";
            return true;
        }
        return false;
    }
    if (j.is_array() || j.is_object())
        for (auto& x : j) any = redact_strings(x, secrets) || any;
    return any;
}

} // namespace detail

// The record as JSON at a level: ops names the target, names hashes it,
// minimal leaves it out. `error` appears only on failure.
inline nlohmann::json to_json(const Entry& e, config::HistoryLevel level) {
    nlohmann::json j;
    j["ts"]      = e.ts;
    j["run"]     = e.run;
    j["seq"]     = e.seq;
    j["op"]      = e.op;
    j["platform"] = e.backend;
    j["account"] = e.account;
    if (level == config::HistoryLevel::ops) {
        nlohmann::json t;
        if (!e.target.owner.empty()) t["owner"] = e.target.owner;
        if (!e.target.repo.empty()) t["repo"] = e.target.repo;
        if (!e.target.tag.empty()) t["tag"] = e.target.tag;
        if (!e.target.id.empty()) t["id"] = e.target.id;
        if (!t.is_null()) j["target"] = std::move(t);
    } else if (level == config::HistoryLevel::names) {
        nlohmann::json t;
        if (!e.target.owner.empty()) t["owner"] = detail::hashed(e.target.owner);
        if (!e.target.repo.empty()) t["repo"] = detail::hashed(e.target.repo);
        if (!e.target.tag.empty()) t["tag"] = detail::hashed(e.target.tag);
        if (!t.is_null()) j["target"] = std::move(t);
    }
    j["ok"]          = e.ok;
    j["exit"]        = e.exit;
    j["duration_ms"] = e.duration_ms;
    j["dry_run"]     = e.dry_run;
    j["version"]     = e.version;
    if (e.has_error) {
        j["error"] = {{"code", e.error_code}, {"message", e.error_message}, {"remedy", e.error_remedy}};
    }
    if (e.redacted) j["redacted"] = true;
    return j;
}

// One human line: time, op, backend, account, target, how it went, how long.
inline std::string line(const Entry& e, config::HistoryLevel level) {
    std::string target = "-";
    if (level == config::HistoryLevel::ops && !e.target.repo.empty()) {
        target = e.target.owner.empty() ? e.target.repo : e.target.owner + "/" + e.target.repo;
        if (!e.target.tag.empty()) target += "@" + e.target.tag;
        if (!e.target.id.empty()) target += " #" + e.target.id;
    } else if (level == config::HistoryLevel::names && !e.target.repo.empty()) {
        target = detail::hashed(e.target.owner) + "/" + detail::hashed(e.target.repo);
        if (!e.target.tag.empty()) target += "@" + detail::hashed(e.target.tag);
    }
    const auto status = e.ok ? std::string("ok") : std::format("FAIL({}) {}", e.exit, e.error_code);
    return std::format("{}  {}  {}  {}  {}  {}  {}  {}ms", e.ts, e.run, e.op, e.backend.empty() ? "-" : e.backend,
                       e.account.empty() ? "-" : e.account, target, status, e.duration_ms);
}

// --- the log ---------------------------------------------------------------------------

inline std::vector<Entry> read(const std::filesystem::path& file);

namespace detail {

// One atomic append: mcpplibs.os.fs appends in one write that the system
// places whole at the end whatever other writers do (POSIX O_APPEND; Windows'
// FILE_APPEND_DATA — the CRT's append mode seeks and writes in two steps, and
// two writers overwrite each other).
inline bool append(const std::filesystem::path& path, std::string_view bytes) {
    return static_cast<bool>(os::fs::append(path, bytes));
}

} // namespace detail

class Log {
public:
    Log(config::HistorySettings settings, std::filesystem::path file, std::string home)
        : settings_(settings), file_(std::move(file)), home_(std::move(home)) {}

    bool                 enabled() const { return settings_.enabled && !file_.empty(); }
    config::HistoryLevel level() const { return settings_.level; }
    const std::filesystem::path& file() const { return file_; }

    // Appends one step. Free text is sanitized, the finished record re-scanned,
    // the file compacted past max_entries. Nothing here throws: a history that
    // cannot be written is a warning's worth at most, never the command's result.
    void append(const Entry& e, std::span<const std::string> secrets) {
        if (!enabled()) return;
        std::error_code ec;
        // Only where a config directory already exists: a usage error on a
        // machine without one must not create directories.
        if (!std::filesystem::exists(file_.parent_path(), ec)) return;
        make_private();
        Entry clean = e;
        clean.error_message = sanitize_free_text(e.error_message, secrets, home_);
        clean.error_remedy  = sanitize_free_text(e.error_remedy, secrets, home_);
        auto j = to_json(clean, settings_.level);
        if (detail::redact_strings(j, secrets)) {
            j["redacted"] = true;
            clean.redacted = true;
        }
        std::string text = j.dump();
        text.push_back('\n'); // one write per record: two writers never split a line
        if (!detail::append(file_, text)) return;
        compact_if_large();
    }

private:
    // The file is private before it holds a byte of this Log's: 0600 where
    // mode bits apply, once, before the first append. A file that is not there
    // yet is made under a temp name and renamed onto the name only when nobody
    // has it: the name appears private or not at all, and a concurrent
    // writer's file is never replaced. This replaces a chmod after the first
    // append, which raced a second writer's append on macOS and lost the line
    // (CI #111: 399 of 400).
    void make_private() {
        std::call_once(private_yet_, [this] {
            if (!config::private_mode_applies()) return;
            using P             = std::filesystem::perms;
            const auto owner_only = P::owner_read | P::owner_write;
            std::error_code ec;
            if (std::filesystem::exists(file_, ec)) {
                std::filesystem::permissions(file_, owner_only, std::filesystem::perm_options::replace, ec);
                return;
            }
            auto tmp = file_;
            if (auto hex = os::random::hex(8); hex && !hex->empty()) tmp += ".tmp-" + *hex;
            if (tmp == file_) return;
            {
                std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                if (!out) return;
                std::filesystem::permissions(tmp, owner_only, std::filesystem::perm_options::replace, ec);
            }
            if (os::fs::rename(tmp, file_, false)) return;
            std::filesystem::remove(tmp, ec);
            if (std::filesystem::exists(file_, ec)) return; // another writer named it first
            // A volume that cannot rename without replacing (NFS v3): the name
            // is taken exclusively, and made private while it is still empty.
            if (os::fs::publish(file_, ""))
                std::filesystem::permissions(file_, owner_only, std::filesystem::perm_options::replace, ec);
        });
    }

    // Past max_entries the oldest steps go: the file is rewritten from the
    // newest max_entries lines, through a temp file and a rename. A line is
    // never shorter than ~60 bytes, so a size below 60 * max proves the count.
    void compact_if_large() {
        std::error_code ec;
        const auto      size = std::filesystem::file_size(file_, ec);
        if (ec || size <= static_cast<std::uintmax_t>(settings_.max_entries) * 60) return;
        const auto all = read(file_);
        if (static_cast<long>(all.size()) <= settings_.max_entries) return;
        const auto keep = static_cast<std::size_t>(all.size() - static_cast<std::size_t>(settings_.max_entries));
        std::string text;
        for (std::size_t i = keep; i < all.size(); ++i) text += to_json(all[i], settings_.level).dump() + "\n";
        std::string problem;
        config::write_config(file_, text, problem);
    }

    config::HistorySettings settings_;
    std::filesystem::path   file_;
    std::string             home_;
    std::once_flag          private_yet_;
};

// --- reading, for `gitany history` ------------------------------------------------------

// Every parseable line, oldest first; a line that is not JSON is skipped.
inline std::vector<Entry> read(const std::filesystem::path& file) {
    std::vector<Entry> out;
    std::ifstream      in(file, std::ios::binary);
    if (!in) return out;
    std::string row;
    while (std::getline(in, row)) {
        if (row.empty()) continue;
        const auto j = nlohmann::json::parse(row, nullptr, false);
        if (j.is_discarded() || !j.is_object()) continue;
        Entry e;
        e.ts      = j.value("ts", "");
        e.run     = j.value("run", "");
        e.seq     = j.value("seq", 1);
        e.op      = j.value("op", "");
        e.backend = j.value("platform", "");
        e.account = j.value("account", "");
        if (const auto t = j.find("target"); t != j.end() && t->is_object()) {
            e.target.owner = t->value("owner", "");
            e.target.repo  = t->value("repo", "");
            e.target.tag   = t->value("tag", "");
            e.target.id    = t->value("id", "");
        }
        e.ok          = j.value("ok", true);
        e.exit        = j.value("exit", 0);
        e.duration_ms = j.value("duration_ms", 0);
        e.dry_run     = j.value("dry_run", false);
        e.version     = j.value("version", "");
        if (const auto er = j.find("error"); er != j.end() && er->is_object()) {
            e.has_error    = true;
            e.error_code   = er->value("code", "");
            e.error_message = er->value("message", "");
            e.error_remedy  = er->value("remedy", "");
        }
        e.redacted = j.value("redacted", false);
        out.push_back(std::move(e));
    }
    return out;
}

inline bool purge(const std::filesystem::path& file) {
    std::error_code ec;
    return std::filesystem::remove(file, ec) || !std::filesystem::exists(file, ec);
}

struct Filter {
    long        last = 20;
    std::string op;      // "release.create"
    std::string noun;    // "release"
    std::string backend;
    std::string account;
    std::string run;
    std::string since;   // an ISO prefix ("2026-12-01", "2026-12-01T05") or "2d", "6h", "30m"
};

// "2d" / "6h" / "30m" -> the UTC moment that long ago, as the ts prefix to
// compare with; anything else is taken as an ISO prefix. False when it is
// neither.
inline std::optional<std::string> since_cutoff(std::string_view word) {
    static const std::regex relative(R"((\d+)([dhm]))", std::regex::optimize);
    std::smatch              m;
    const std::string        s(word);
    if (std::regex_match(s, m, relative)) {
        const auto n = std::stol(m[1].str());
        const auto unit = m[2].str();
        const auto seconds = n * (unit == "d" ? 86400 : unit == "h" ? 3600 : 60);
        const auto then = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()) - std::chrono::seconds{seconds};
        return iso_utc(then);
    }
    static const std::regex iso_prefix(R"(\d{4}(-\d{2}(-\d{2}(T\d{2}(:\d{2}(:\d{2})?)?)?)?)?)", std::regex::optimize);
    if (std::regex_match(s, iso_prefix)) return s;
    return std::nullopt;
}

// The entries a filter keeps, then the newest `last` of them, oldest first.
inline std::vector<Entry> apply(std::vector<Entry> all, const Filter& f) {
    std::vector<Entry> kept;
    for (auto& e : all) {
        if (!f.op.empty() && e.op != f.op) continue;
        if (!f.noun.empty() && !e.op.starts_with(f.noun + ".")) continue;
        if (!f.backend.empty() && e.backend != f.backend) continue;
        if (!f.account.empty() && e.account != f.account) continue;
        if (!f.run.empty() && e.run != f.run) continue;
        if (!f.since.empty() && e.ts.compare(0, f.since.size(), f.since) < 0) continue;
        kept.push_back(std::move(e));
    }
    if (f.last >= 0 && static_cast<long>(kept.size()) > f.last)
        kept.erase(kept.begin(), kept.end() - static_cast<std::ptrdiff_t>(f.last));
    return kept;
}

} // namespace gitany::history
