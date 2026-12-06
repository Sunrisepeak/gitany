// gitany.config — accounts are data, never code.
//
// Precedence rule (design §3.2): CLI flag > environment > config file >
// platform default. Tokens arrive from an env reference, a 0600 file or the
// 0600 config file; a token on argv is refused by the CLI (AGENTS.md, security invariant 3). A
// token stored in the file is a vault record (design §6.4, gitany.vault): the
// file never holds the token's bytes, and the install key beside it — `key`,
// 0600 — is what turns a record back into the token. A plaintext token from
// an older file is still read; `gitany auth migrate` rewrites it.
//
// (design §6): accounts are scoped to (backend, host) and so are their
// defaults; env accounts come per platform and numbered for a pool; `[host]`
// declares self-managed instances; `[pool]` names the accounts a pool draws;
// `[output]`/`[defaults]`/`[http]` hold the settings, each described once in
// `config_keys` — the one table `config list`, `gitany schema` and the
// validation read.
//
// TOML is parsed and edited with the index's tomlplusplus module (design §11.1:
// use what mcpp-index has): `gitany auth add` appends through the DOM, so every
// table and key the user wrote outside [[account]] survives the round trip.

export module gitany.config;

import std;
import mcpplibs.os.env;
import mcpplibs.os.platform;
import mcpplibs.os.random;
import tomlplusplus;
import gitany.vault;
namespace os = mcpplibs::os;

export namespace gitany::config {

// How the account's token is stored in the file.
enum class TokenStore {
    plain,        // the bytes, as an older file has them (read; `auth migrate` rewrites)
    record,       // a vault record, decoded with the key file
    key_missing,  // a vault record whose key file is not there: no token until `auth add` again
    unreadable,   // a vault record the key does not decode
    ambiguous,    // both `token' and `token-keyring': no token until one of the two lines goes (gitany#26)
};

// Where the account came from.
enum class Source { file, env };

struct Account {
    std::string  name;       // reference name the CLI speaks
    std::string  backend;    // github | gitcode | gitee | gitlab
    std::string  host;       // default per platform when empty
    std::string  token;      // the token itself in memory; never the file's bytes of it
    std::string  token_env;  // env var name holding the token; preferred
    bool         is_default = false;
    TokenStore   store      = TokenStore::plain;
    std::string  problem;   // why `token` is empty: set for key_missing / unreadable
    std::string  token_file;   // a 0600 file holding the token (a mounted secret)
    std::string  token_keyring; // the token is in the system's keyring under service "gitany", this account (gitany#26)
    std::string  user;         // the login the platform stated at the last verify ("" = unverified)
    std::string  token_hint;   // the token's last four characters, for a person to tell tokens apart; written only for 12+ characters
    Source       source = Source::file;
};

// The last four characters of a token of 12 or more — what `auth list` and
// the line `auth add` answers show a person, as `***7KxQ`. A shorter token is
// not hinted: four characters of a short secret are the secret.
inline std::string token_hint_of(std::string_view token) {
    return token.size() >= 12 ? std::string(token.substr(token.size() - 4)) : std::string();
}

// A lookup indirection so tests inject environments instead of mutating the
// process environment.
using Env = std::map<std::string, std::string, std::less<>>;

// What the operation history records (design §9.1): the file is
// <config dir>/history.jsonl; `level` is how much of a target it names.
enum class HistoryLevel { ops, names, minimal };

struct HistorySettings {
    bool         enabled     = true;
    HistoryLevel level       = HistoryLevel::ops;
    long         max_entries = 2000;
};

// A self-managed instance: which platform a host runs, and the API path its
// installation keeps (the platform's own when empty).
struct HostRule {
    std::string host;
    std::string backend;
    std::string api_path;
    std::string ca_file; // a PEM of roots to trust beside the system's (design §8.5)
};

// A named group of accounts the pool draws from (design §6.1).
struct Pool {
    std::string              name;
    std::vector<std::string> accounts;
    std::string              strategy = "round-robin"; // round-robin | ordered
    double                   max_rps  = 0;              // 0 = the platform's default
};

// The settings under [output] [defaults] [http], validated through config_keys.
struct Settings {
    std::string output_format = "human";
    std::string time_format   = "relative";
    std::string color         = "auto";
    long        limit         = 30;
    long        parallel      = 4;
    long        max_pages     = 100;
    // [http] timeout: how long one read or write waits for progress. 300 until
    // 2026.12.4.1, when it bounded nothing inside a TLS record (tinyhttps#28)
    // and one stalled read could hold a job for twenty minutes with the retries.
    long        timeout_s     = 30;
    long        retries       = 3;
    // [defaults] timeout: the whole command's bound, seconds; 0 = none.
    long        deadline_s    = 0;
    // The keys the file states, "table.key": `config list` says `config` for
    // these and `default` for the rest.
    std::set<std::string> stated;
    bool        tls_verify    = true;
    std::string proxy;         // [http] proxy; env HTTPS_PROXY/ALL_PROXY wins
    std::string no_proxy;      // [http] no_proxy; env NO_PROXY wins
};

// `gitany alias`: a name that expands to gitany arguments, never a shell (design
// (design §3.5). `[alias] name = "words …"`.
struct Alias {
    std::string name;
    std::string args;
};

struct ParsedConfig {
    std::vector<Account>     accounts;
    std::vector<std::string> errors; // unreadable TOML, unknown keys, bad types
    HistorySettings          history;
    Settings                 settings;
    std::vector<HostRule>    hosts;
    std::vector<Pool>        pools;
    std::vector<Alias>       aliases;
};

inline constexpr std::array<std::string_view, 10> account_keys{"name", "platform", "host", "token", "token-env",
                                                                   "token-file", "token-keyring", "user", "default", "token-hint"};
inline constexpr std::array<std::string_view, 3> history_keys{"enabled", "level", "max-entries"};

// One row per setting key: what `config list` prints, what `config set`
// validates and what the schema states. `env` names the environment variable
// that overrides the key.
struct KeyInfo {
    std::string_view table;
    std::string_view key;
    std::string_view type; // "enum:…" | "integer" | "boolean" | "string"
    std::string_view default_value;
    std::string_view env;
    std::string_view doc;
};

inline constexpr KeyInfo config_keys[] = {
    {"output", "format", "enum:human,json,ndjson,raw", "human", "GITANY_OUTPUT_FORMAT", "the default --output-format"},
    {"output", "time_format", "enum:relative,absolute", "relative", "", "how human lines print dates (json is always UTC)"},
    {"output", "color", "enum:auto,never,always", "auto", "NO_COLOR", "colour in human output"},
    {"defaults", "limit", "integer", "30", "", "the default --limit of a list (0 = all pages)"},
    {"defaults", "max_pages", "integer", "100", "", "the most pages a list reads"},
    {"defaults", "parallel", "integer", "4", "GITANY_PARALLEL", "the default --parallel of the pool"},
    {"defaults", "timeout", "integer", "0", "GITANY_TIMEOUT", "the whole command's bound, seconds (--timeout); 0 = none, and 120 under CI for a command that moves no file"},
    {"http", "timeout", "integer", "30", "GITANY_HTTP_TIMEOUT", "how long one read or write waits for progress, seconds (at most 10 of it to connect)"},
    {"http", "retries", "integer", "3", "GITANY_HTTP_RETRIES", "idempotent retries on 408/429/5xx and on a read that timed out"},
    {"http", "tls_verify", "boolean", "true", "GITANY_TLS_VERIFY", "certificate verification; off is a recorded degradation"},
    {"http", "proxy", "string", "", "HTTPS_PROXY", "the proxy (http, https, socks5, socks5h); HTTPS_PROXY/ALL_PROXY win"},
    {"http", "no_proxy", "string", "", "NO_PROXY", "hosts that bypass the proxy: a host, a domain suffix, *"},
    {"history", "enabled", "boolean", "true", "GITANY_NO_HISTORY", "the operation history"},
    {"history", "level", "enum:ops,names,minimal", "ops", "", "how much of a target the history names"},
    {"history", "max_entries", "integer", "2000", "", "past this the oldest steps go"},
};

inline const KeyInfo* key_info(std::string_view table, std::string_view key) {
    for (const auto& k : config_keys)
        if (k.table == table && k.key == key) return &k;
    return nullptr;
}

// The install key beside the config (design §6.4): `<home>/key`.
inline std::optional<std::filesystem::path> key_path(const Env& env);
inline std::optional<vault::Key> read_key(const std::optional<std::filesystem::path>& path, std::string* problem);

inline std::string_view to_string(HistoryLevel level) {
    switch (level) {
    case HistoryLevel::ops:     return "ops";
    case HistoryLevel::names:   return "names";
    case HistoryLevel::minimal: return "minimal";
    }
    return "ops";
}

inline std::optional<HistoryLevel> history_level(std::string_view word) {
    if (word == "ops") return HistoryLevel::ops;
    if (word == "names") return HistoryLevel::names;
    if (word == "minimal") return HistoryLevel::minimal;
    return std::nullopt;
}

// One reader for both builds of toml++: with exceptions enabled `toml::parse`
// throws and the result always succeeded; with them disabled it answers the
// error inside a parse_result whose table is empty. Reading the result covers
// both — an unreadable document is reported, never read as "no accounts", and
// `auth add` never overwrites a file it could not parse.
template <class Result>
std::optional<toml::table> take(Result&& result, std::string& error) {
    if constexpr (requires { result.failed(); }) {
        if (result.failed()) {
            const auto& e = result.error();
            error = std::format("config line {}: {}", e.source().begin.line, std::string(e.description()));
            return std::nullopt;
        }
        return std::move(result).table();
    } else {
        return std::move(result);
    }
}

std::optional<toml::table> parse_table(std::string_view text, std::string& error) {
    try {
        return take(toml::parse(text), error);
    } catch (const toml::parse_error& e) {
        error = std::format("config line {}: {}", e.source().begin.line, std::string(e.description()));
        return std::nullopt;
    }
}

namespace detail {

inline void parse_history(const toml::table& tbl, ParsedConfig& out) {
    const auto* h = tbl.get_as<toml::table>("history");
    if (!h) return;
    for (const auto& [raw_key, value] : *h) {
        const std::string key(raw_key.str());
        if (std::ranges::find(history_keys, std::string_view(key)) == history_keys.end()) {
            out.errors.push_back(std::format("[history]: unknown key '{}'", key));
            continue;
        }
        if (key == "enabled") {
            if (const auto* b = value.as_boolean()) out.history.enabled = b->get();
            else out.errors.push_back("[history]: 'enabled' is not a boolean");
        } else if (key == "level") {
            const auto* s = value.as_string();
            if (s) {
                if (auto level = history_level(s->get())) out.history.level = *level;
                else out.errors.push_back(std::format("[history]: level '{}' is not ops, names or minimal", s->get()));
            } else out.errors.push_back("[history]: 'level' is not a string");
        } else if (key == "max-entries") {
            if (const auto* n = value.as_integer(); n && n->get() >= 1) out.history.max_entries = n->get();
            else out.errors.push_back("[history]: 'max-entries' is not a positive integer");
        }
    }
}

// [output] [defaults] [http]: each key read through its KeyInfo row, so the
// validation and the documentation cannot disagree.
inline void parse_settings(const toml::table& tbl, ParsedConfig& out) {
    for (const std::string_view table : {"output", "defaults", "http"}) {
        const auto* t = tbl.get_as<toml::table>(table);
        if (!t) continue;
        for (const auto& [raw_key, value] : *t) {
            const std::string key(raw_key.str());
            const auto*       info = key_info(table, key);
            if (!info) {
                out.errors.push_back(std::format("[{}]: unknown key '{}'", table, key));
                continue;
            }
            const std::string type(info->type);
            Settings&         s = out.settings;
            s.stated.insert(std::format("{}.{}", table, key));
            const auto set_long = [&](long& slot) {
                if (const auto* v = value.as_integer()) slot = static_cast<long>(v->get());
                else out.errors.push_back(std::format("[{}]: '{}' is not an integer", table, key));
            };
            if (type.starts_with("enum:")) {
                std::string                        word;
                std::vector<std::string>           allowed;
                std::string                         list(type.substr(5));
                for (const auto part : std::views::split(list, ',')) allowed.emplace_back(part.begin(), part.end());
                if (const auto* v = value.as_string()) word = v->get();
                else {
                    out.errors.push_back(std::format("[{}]: '{}' is not a string", table, key));
                    continue;
                }
                if (std::ranges::find(allowed, word) == allowed.end()) {
                    out.errors.push_back(std::format("[{}]: '{}' is not one of {}", table, key, list));
                    continue;
                }
                if (table == "output" && key == "format") s.output_format = word;
                else if (table == "output" && key == "time_format") s.time_format = word;
                else if (table == "output" && key == "color") s.color = word;
                continue;
            }
            if (table == "defaults" && key == "limit") set_long(s.limit);
            else if (table == "defaults" && key == "max_pages") set_long(s.max_pages);
            else if (table == "defaults" && key == "parallel") set_long(s.parallel);
            else if (table == "defaults" && key == "timeout") set_long(s.deadline_s);
            else if (table == "http" && key == "timeout") set_long(s.timeout_s);
            else if (table == "http" && key == "retries") set_long(s.retries);
            else if (table == "http" && key == "tls_verify") {
                if (const auto* b = value.as_boolean()) s.tls_verify = b->get();
                else out.errors.push_back("[http]: 'tls_verify' is not a boolean");
            } else if (type == "string") {
                if (const auto* v = value.as_string()) {
                    if (table == "http" && key == "proxy") s.proxy = v->get();
                    else if (table == "http" && key == "no_proxy") s.no_proxy = v->get();
                } else {
                    out.errors.push_back(std::format("[{}]: '{}' is not a string", table, key));
                }
            }
        }
    }
}

// [host."<name>"] backend = "…" [, api_path = "…"]: a self-managed instance.
inline void parse_hosts(const toml::table& tbl, ParsedConfig& out) {
    const auto* hosts = tbl.get_as<toml::table>("host");
    if (!hosts) return;
    for (const auto& [raw_key, value] : *hosts) {
        const auto* t = value.as_table();
        if (!t) {
            out.errors.push_back("[host]: an entry is a table: [host.\"example.com\"]");
            continue;
        }
        HostRule h;
        h.host = raw_key.str();
        for (const auto& [k, v] : *t) {
            const std::string key(k.str());
            if (key == "platform") {
                if (const auto* s = v.as_string()) h.backend = s->get();
                else out.errors.push_back(std::format("[host.{}]: 'platform' is not a string", h.host));
            } else if (key == "api_path") {
                if (const auto* s = v.as_string()) h.api_path = s->get();
                else out.errors.push_back(std::format("[host.{}]: 'api_path' is not a string", h.host));
            } else if (key == "ca_file") {
                if (const auto* s = v.as_string()) h.ca_file = s->get();
                else out.errors.push_back(std::format("[host.{}]: 'ca_file' is not a string", h.host));
            } else out.errors.push_back(std::format("[host.{}]: unknown key '{}'", h.host, key));
        }
        if (h.backend.empty()) out.errors.push_back(std::format("[host.{}]: 'platform' is required", h.host));
        else out.hosts.push_back(std::move(h));
    }
}

// [pool.<name>] accounts = […] [, strategy = "…"] [, max_rps = n]
inline void parse_pools(const toml::table& tbl, ParsedConfig& out) {
    const auto* pools = tbl.get_as<toml::table>("pool");
    if (!pools) return;
    for (const auto& [raw_key, value] : *pools) {
        const auto* t = value.as_table();
        if (!t) {
            out.errors.push_back("[pool]: an entry is a table: [pool.mirror]");
            continue;
        }
        Pool p;
        p.name = raw_key.str();
        for (const auto& [k, v] : *t) {
            const std::string key(k.str());
            if (key == "accounts") {
                const auto* arr = v.as_array();
                if (!arr) {
                    out.errors.push_back(std::format("[pool.{}]: 'accounts' is not an array", p.name));
                    continue;
                }
                for (const auto& item : *arr)
                    if (const auto* s = item.as_string()) p.accounts.push_back(s->get());
            } else if (key == "strategy") {
                if (const auto* s = v.as_string()) p.strategy = s->get();
                else out.errors.push_back(std::format("[pool.{}]: 'strategy' is not a string", p.name));
            } else if (key == "max_rps") {
                if (const auto* n = v.as_floating_point()) p.max_rps = static_cast<double>(n->get());
                else if (const auto* n = v.as_integer()) p.max_rps = static_cast<double>(n->get());
                else out.errors.push_back(std::format("[pool.{}]: 'max_rps' is not a number", p.name));
            } else out.errors.push_back(std::format("[pool.{}]: unknown key '{}'", p.name, key));
        }
        if (p.strategy != "round-robin" && p.strategy != "ordered") {
            out.errors.push_back(std::format("[pool.{}]: strategy '{}' is not round-robin or ordered", p.name, p.strategy));
            continue;
        }
        if (p.accounts.empty()) out.errors.push_back(std::format("[pool.{}]: 'accounts' is required", p.name));
        else out.pools.push_back(std::move(p));
    }
}

// [alias] name = "words …": every key is an alias, its value the arguments it
// expands to.
inline void parse_aliases(const toml::table& tbl, ParsedConfig& out) {
    const auto* aliases = tbl.get_as<toml::table>("alias");
    if (!aliases) return;
    for (const auto& [raw_key, value] : *aliases) {
        const auto* s = value.as_string();
        if (!s || s->get().find_first_not_of(" \t\r\n") == std::string::npos) {
            out.errors.push_back(std::format("[alias]: '{}' is not a string of arguments", raw_key.str()));
            continue;
        }
        out.aliases.push_back(Alias{std::string(raw_key.str()), s->get()});
    }
}

} // namespace detail

ParsedConfig parse(std::string_view text) {
    ParsedConfig out;
    std::string error;
    auto        tbl = parse_table(text, error);
    if (!tbl) {
        out.errors.push_back(error);
        return out;
    }
    detail::parse_history(*tbl, out);
    detail::parse_settings(*tbl, out);
    detail::parse_hosts(*tbl, out);
    detail::parse_pools(*tbl, out);
    detail::parse_aliases(*tbl, out);
    if (const auto* arr = tbl->get_as<toml::array>("account")) {
        for (const auto& node : *arr) {
            const auto* t = node.as_table();
            if (!t) {
                out.errors.push_back("[[account]] entry is not a table");
                continue;
            }
            Account a;
            std::vector<std::string> problems;
            for (const auto& [raw_key, value] : *t) {
                const std::string key(raw_key.str()); // toml::key is not a string
                if (std::ranges::find(account_keys, std::string_view(key)) == account_keys.end()) {
                    problems.push_back(std::format("unknown key '{}'", key));
                    continue;
                }
                if (key == "default") {
                    if (const auto* b = value.as_boolean()) a.is_default = b->get();
                    else problems.push_back("'default' is not a boolean");
                    continue;
                }
                const auto* s = value.as_string();
                if (!s) {
                    problems.push_back(std::format("'{}' is not a string", key));
                    continue;
                }
                if (key == "name") a.name = s->get();
                else if (key == "platform") a.backend = s->get();
                else if (key == "host") a.host = s->get();
                else if (key == "token") {
                    a.token = s->get();
                    if (vault::is_record(a.token)) a.store = TokenStore::record;
                }
                else if (key == "token-env") a.token_env = s->get();
                else if (key == "token-file") a.token_file = s->get();
                else if (key == "token-keyring") {
                    a.token_keyring = s->get();
                    if (a.token_keyring.empty()) problems.push_back("'token-keyring' is empty");
                }
                else if (key == "user") a.user = s->get();
                else if (key == "token-hint") a.token_hint = s->get();
            }
            // One place for a token gitany keeps: a reader never guesses
            // which of two it meant (gitany#26).
            if (!a.token_keyring.empty() && !a.token.empty())
                problems.push_back("'token' and 'token-keyring' both name its token; an account keeps it in one place");
            for (const auto& p : problems)
                out.errors.push_back(std::format("account '{}': {}", a.name, p));
            if (a.name.empty() || a.backend.empty())
                out.errors.push_back("[[account]] without name/platform");
            else
                out.accounts.push_back(std::move(a));
        }
    }
    return out;
}

namespace detail {

// The TOML table of an account, in the order the keys are documented. A token
// that is to be stored as a record is encoded here, with the key.
inline toml::table account_table(const Account& a, std::span<const std::byte> key, std::string& error) {
    toml::table t;
    t.insert_or_assign("name", a.name);
    t.insert_or_assign("platform", a.backend);
    if (!a.host.empty()) t.insert_or_assign("host", a.host);
    if (!a.token_env.empty()) t.insert_or_assign("token-env", a.token_env);
    if (!a.token_file.empty()) t.insert_or_assign("token-file", a.token_file);
    if (!a.token_keyring.empty()) t.insert_or_assign("token-keyring", a.token_keyring);
    if (!a.user.empty()) t.insert_or_assign("user", a.user);
    if (!a.token_keyring.empty()) {
        // the token is the keyring's; the file names where, and its hint
        if (const auto hint = token_hint_of(a.token); !hint.empty()) t.insert_or_assign("token-hint", hint);
    } else if (!a.token.empty()) {
        if (a.store != TokenStore::record) {
            t.insert_or_assign("token", a.token);
        } else {
            auto record = vault::encode(a.token, key);
            if (!record) error = record.error().message;
            else t.insert_or_assign("token", *record);
        }
        if (const auto hint = token_hint_of(a.token); !hint.empty()) t.insert_or_assign("token-hint", hint); // the bytes are here, once
    }
    t.insert_or_assign("default", a.is_default);
    return t;
}

// An unreadable document is an error to the editor, not an empty file.
inline std::optional<toml::table> parse_or_report(std::string_view text, std::string& error) {
    return parse_table(text, error);
}

inline std::string serialize(const toml::table& tbl) {
    std::ostringstream out;
    out << tbl;
    return out.str();
}

// The accounts array of a document, or an error: "no accounts in config".
inline toml::array* accounts_of(toml::table& tbl, std::string& error) {
    auto* arr = tbl.get_as<toml::array>("account");
    if (!arr) error = "no accounts in config";
    return arr;
}

} // namespace detail

// Appends an account, keeping the rest of the file as written. `error` says
// why nothing was appended (a name that exists, a platform the registry lacks,
// a record to write without a key).
inline std::string add_account(std::string_view text, const Account& a, std::string& error,
                               std::span<const std::byte> key = {}) {
    for (const auto& existing : parse(text).accounts)
        if (existing.name == a.name) {
            error = std::format("account '{}' exists", a.name);
            return std::string(text);
        }
    auto tbl = detail::parse_or_report(text, error);
    if (!tbl) return std::string(text);
    auto table = detail::account_table(a, key, error);
    if (!error.empty()) return std::string(text);
    if (auto* arr = tbl->get_as<toml::array>("account")) arr->push_back(std::move(table));
    else tbl->insert("account", toml::array{std::move(table)});
    return detail::serialize(*tbl);
}

namespace detail {

inline toml::table* find_account(toml::table& tbl, std::string_view name, std::string& error) {
    auto* arr = accounts_of(tbl, error);
    if (!arr) return nullptr;
    for (auto& node : *arr) {
        auto* t = node.as_table();
        if (!t) continue;
        const auto* n = t->get_as<std::string>("name");
        if (n && n->get() == name) return t;
    }
    error = std::format("no account named '{}'", name);
    return nullptr;
}

} // namespace detail

// Marks one account default and the other accounts of ITS SCOPE not: the
// scope is the platform and the host (design §6.1), so an account of another
// platform keeps its own default. `error` names an unknown account.
inline std::string set_default_account(std::string_view text, std::string_view name, std::string_view backend,
                                       std::string_view host, std::string& error) {
    auto tbl = detail::parse_or_report(text, error);
    if (!tbl) return std::string(text);
    auto* arr = tbl->get_as<toml::array>("account");
    if (!arr) {
        error = "no accounts in config";
        return std::string(text);
    }
    bool found = false;
    for (auto& node : *arr) {
        auto* t = node.as_table();
        if (!t) continue;
        const auto* n = t->get_as<std::string>("name");
        const auto* b = t->get_as<std::string>("platform");
        const auto* h = t->get_as<std::string>("host");
        const bool is_mine    = n && n->get() == name;
        const bool same_scope = b && b->get() == backend && (h ? h->get() == host : host.empty());
        found |= is_mine;
        const bool mark = is_mine; // the others of the scope are unmarked below
        if (is_mine || same_scope) t->insert_or_assign("default", mark);
    }
    if (!found) {
        error = std::format("no account named '{}'", name);
        return std::string(text);
    }
    return detail::serialize(*tbl);
}

// Removes an account; `error` names an unknown one.
inline std::string remove_account(std::string_view text, std::string_view name, std::string& error) {
    auto tbl = detail::parse_or_report(text, error);
    if (!tbl) return std::string(text);
    auto* arr = detail::accounts_of(*tbl, error);
    if (!arr) return std::string(text);
    for (auto it = arr->begin(); it != arr->end(); ++it) {
        auto*     t = it->as_table();
        const auto* n = t ? t->get_as<std::string>("name") : nullptr;
        if (n && n->get() == name) {
            arr->erase(it);
            return detail::serialize(*tbl);
        }
    }
    error = std::format("no account named '{}'", name);
    return std::string(text);
}

// Renames an account; `error` names an unknown one or a taken name.
inline std::string rename_account(std::string_view text, std::string_view from, std::string_view to, std::string& error) {
    for (const auto& existing : parse(text).accounts)
        if (existing.name == to) {
            error = std::format("account '{}' exists", to);
            return std::string(text);
        }
    auto tbl = detail::parse_or_report(text, error);
    if (!tbl) return std::string(text);
    if (auto* t = detail::find_account(*tbl, from, error)) t->insert_or_assign("name", std::string(to));
    if (!error.empty()) return std::string(text);
    return detail::serialize(*tbl);
}

// Replaces an account's token record (a rotation keeps the name, the default
// and the pool membership) and its cached login; `hint` is the new token's
// last four characters (token_hint_of) — empty for a token too short to hint,
// and then the hint that was there goes with the token it described.
inline std::string replace_token(std::string_view text, std::string_view name, std::string_view record, std::string_view user,
                                 std::string& error, std::string_view hint = {}) {
    auto tbl = detail::parse_or_report(text, error);
    if (!tbl) return std::string(text);
    auto* t = detail::find_account(*tbl, name, error);
    if (!t) return std::string(text);
    t->insert_or_assign("token", std::string(record));
    if (hint.empty()) t->erase("token-hint");
    else t->insert_or_assign("token-hint", std::string(hint));
    t->erase("token-env");
    t->erase("token-file");
    t->erase("token-keyring");
    if (!user.empty()) t->insert_or_assign("user", std::string(user));
    return detail::serialize(*tbl);
}

// Names the keyring's entry as the account's token (gitany#26): `ref' under
// the service "gitany". Whatever named its token before --- a record, a
// variable, a file --- is removed with it, so the file names one place; the
// login and the default stay.
inline std::string set_token_keyring(std::string_view text, std::string_view name, std::string_view ref, std::string_view user,
                                     std::string& error, std::string_view hint = {}) {
    auto tbl = detail::parse_or_report(text, error);
    if (!tbl) return std::string(text);
    auto* t = detail::find_account(*tbl, name, error);
    if (!t) return std::string(text);
    t->insert_or_assign("token-keyring", std::string(ref));
    t->erase("token");
    t->erase("token-env");
    t->erase("token-file");
    if (hint.empty()) t->erase("token-hint");
    else t->insert_or_assign("token-hint", std::string(hint));
    if (!user.empty()) t->insert_or_assign("user", std::string(user));
    return detail::serialize(*tbl);
}

// Remembers the login a verify stated for an account.
inline std::string set_account_user(std::string_view text, std::string_view name, std::string_view user, std::string& error) {
    auto tbl = detail::parse_or_report(text, error);
    if (!tbl) return std::string(text);
    auto* t = detail::find_account(*tbl, name, error);
    if (!t) return std::string(text);
    if (user.empty()) t->erase("user");
    else t->insert_or_assign("user", std::string(user));
    return detail::serialize(*tbl);
}

// Writes a setting under its table in the type its KeyInfo row states (an
// integer or a boolean written as a string would not read back); the caller
// validates the value against the row. An unreadable document is an error,
// never an empty file.
inline std::string set_setting(std::string_view text, std::string_view table, std::string_view key, std::string_view value,
                               std::string& error) {
    auto tbl = detail::parse_or_report(text, error);
    if (!tbl) return std::string(text);
    auto* t = tbl->get_as<toml::table>(table);
    if (!t) {
        tbl->insert(std::string(table), toml::table{});
        t = tbl->get_as<toml::table>(table);
    }
    const auto* info = key_info(table, key);
    const std::string type(info ? info->type : "string");
    if (type == "integer") {
        long long n = 0;
        const auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), n);
        if (ec == std::errc{}) t->insert_or_assign(std::string(key), static_cast<std::int64_t>(n));
        else error = std::format("[{}]: '{}' is not an integer", table, key);
    } else if (type == "boolean") {
        if (value == "true") t->insert_or_assign(std::string(key), true);
        else if (value == "false") t->insert_or_assign(std::string(key), false);
        else error = std::format("[{}]: '{}' is not a boolean", table, key);
    } else t->insert_or_assign(std::string(key), std::string(value));
    return error.empty() ? detail::serialize(*tbl) : std::string(text);
}

// `gitany alias set NAME ARGUMENTS…`: writes [alias] NAME = "ARGUMENTS…". A name
// that is empty, holds whitespace or starts with '-' is refused, and so are
// arguments that begin with '!': an alias expands to gitany arguments, never a
// shell (design §3.5) — gitany runs no external program.
inline std::string set_alias(std::string_view text, std::string_view name, std::string_view args, std::string& error) {
    if (name.empty() || name.find_first_of(" \t\r\n") != std::string_view::npos || name.starts_with('-')) {
        error = std::format("alias name '{}' must be one word that does not start with '-'", name);
        return std::string(text);
    }
    if (args.find_first_not_of(" \t\r\n") == std::string_view::npos) {
        error = "an alias needs the arguments it expands to";
        return std::string(text);
    }
    if (args.starts_with('!')) {
        error = "an alias expands to gitany arguments only; '!' (a shell command) is refused";
        return std::string(text);
    }
    auto tbl = detail::parse_or_report(text, error);
    if (!tbl) return std::string(text);
    auto* t = tbl->get_as<toml::table>("alias");
    if (!t) {
        tbl->insert("alias", toml::table{});
        t = tbl->get_as<toml::table>("alias");
    }
    t->insert_or_assign(std::string(name), std::string(args));
    return detail::serialize(*tbl);
}

// Removes an alias; `error` names an unknown one.
inline std::string remove_alias(std::string_view text, std::string_view name, std::string& error) {
    auto tbl = detail::parse_or_report(text, error);
    if (!tbl) return std::string(text);
    auto* t = tbl->get_as<toml::table>("alias");
    if (!t || !t->contains(std::string(name))) {
        error = std::format("no alias named '{}'", name);
        return std::string(text);
    }
    t->erase(std::string(name));
    return detail::serialize(*tbl);
}

// `gitany auth migrate` (design §6.4): every plaintext token becomes a record; records
// are left alone; everything else in the file stays as written. Answers the
// new text and how many tokens moved.
inline std::pair<std::string, std::size_t> migrate_tokens(std::string_view text, std::span<const std::byte> key,
                                                           std::string& error) {
    auto tbl = detail::parse_or_report(text, error);
    if (!tbl) return {std::string(text), 0};
    std::size_t moved = 0;
    if (auto* arr = tbl->get_as<toml::array>("account")) {
        for (auto& node : *arr) {
            auto* t = node.as_table();
            if (!t) continue;
            auto* tok = t->get_as<std::string>("token");
            if (!tok || tok->get().empty() || vault::is_record(tok->get())) continue;
            auto record = vault::encode(tok->get(), key);
            if (!record) {
                error = record.error().message;
                return {std::string(text), 0};
            }
            const auto hint = token_hint_of(tok->get()); // the bytes, before they become the record
            tok->get() = *record;
            if (!hint.empty()) t->insert_or_assign("token-hint", hint);
            ++moved;
        }
    }
    return {detail::serialize(*tbl), moved};
}

// The env accounts (design §6.6): the single-account env form
// (GITANY_TOKEN + GITANY_PLATFORM + GITANY_HOST, named "env"), one per platform
// (GITANY_TOKEN_GITHUB, …, named "env:<platform>", default for its scope) and
// the numbered pool members (GITANY_TOKEN_GITHUB_2, …). Environment accounts
// come before the file's and shadow a file account of the same name.
inline std::vector<Account> from_env(const Env& env, std::span<const std::string_view> extra_ids = {}) {
    std::vector<Account> out;
    const auto has = [&](std::string_view k) {
        const auto it = env.find(k);
        return it != env.end() && !it->second.empty();
    };
    if (has("GITANY_TOKEN")) {
        Account a;
        a.name      = "env";
        a.backend   = "gitcode";
        a.token_env = "GITANY_TOKEN";
        a.is_default = true;
        a.source    = Source::env;
        if (auto b = env.find("GITANY_PLATFORM"); b != env.end()) a.backend = b->second;
        if (auto h = env.find("GITANY_HOST"); h != env.end()) a.host = h->second;
        out.push_back(std::move(a));
    }
    for (const auto& row : /* registry ids */ std::array<std::string_view, 4>{"github", "gitcode", "gitee", "gitlab"}) {
        std::string upper(row);
        std::ranges::transform(upper, upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        const std::string one = "GITANY_TOKEN_" + upper;
        // GITANY_HOST_<PLATFORM>: where that platform's env accounts are served
        // (a self-managed instance, the loopback fake of a test)
        std::string host;
        if (auto h = env.find("GITANY_HOST_" + upper); h != env.end()) host = h->second;
        if (has(one)) {
            Account a;
            a.name       = "env:" + std::string(row);
            a.backend    = std::string(row);
            a.token_env  = one;
            a.host       = host;
            a.is_default = true;
            a.source     = Source::env;
            out.push_back(std::move(a));
        }
        for (long n = 2; n <= 32; ++n) {
            const std::string numbered = std::format("{}_{}", one, n);
            if (!has(numbered)) continue;
            Account a;
            a.name      = std::format("env:{}:{}", row, n);
            a.backend   = std::string(row);
            a.token_env = numbered;
            a.host      = host;
            a.source    = Source::env;
            out.push_back(std::move(a));
        }
    }
    // a platform read from a file (design §4.5) has the same two variables
    for (const std::string_view row : extra_ids) {
        std::string upper(row);
        std::ranges::transform(upper, upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        const std::string one = "GITANY_TOKEN_" + upper;
        if (!has(one)) continue;
        Account a;
        a.name       = "env:" + std::string(row);
        a.backend    = std::string(row);
        a.token_env  = one;
        a.is_default = true;
        a.source     = Source::env;
        if (auto h = env.find("GITANY_HOST_" + upper); h != env.end()) a.host = h->second;
        out.push_back(std::move(a));
    }
    return out;
}

namespace detail {

// Whether this system lets a program make a file private: decided once, by
// trying it — std::filesystem's perms and permissions are standard on every
// system, so the question needs no platform branch. On Windows it answers
// itself: the read-only attribute is the whole of the mode, and 0600 reads
// back with the group bits set. The openkal image reports mode bits it will
// not let a program change (a chmod to 0600 reads back as 0664; measured
// 2026-12-01 with okrun 0.7.3), so there gitany cannot meet its own 0600 rule,
// and enforcing it would refuse every config it wrote itself.
inline bool private_mode_applies() {
    static const bool applies = [] {
        std::error_code ec;
        auto            probe = std::filesystem::temp_directory_path(ec);
        if (ec) return false;
        probe /= std::format("gitany-mode-probe-{}", std::chrono::steady_clock::now().time_since_epoch().count());
        {
            std::ofstream out(probe, std::ios::binary);
            if (!out) return false;
            out << 'x';
        }
        using P = std::filesystem::perms;
        std::filesystem::permissions(probe, P::owner_read | P::owner_write, std::filesystem::perm_options::replace, ec);
        const auto perms = std::filesystem::status(probe, ec).permissions();
        std::filesystem::remove(probe, ec);
        const auto loose = P::group_read | P::group_write | P::others_read | P::others_write;
        return !ec && (perms & loose) == P::none;
    }();
    return applies;
}

// Reads a private file (the config, the key) when it exists. The rule is 0600
// (design §6.3): a file group or others can read is a problem, reported rather
// than silently used — where the system can hold a private file at all.
// `what` names the file in the message. `refuse_links` is for a file that
// decides where a token goes (a platform file): a symbolic link is read
// wherever it points, and the 0600 rule is of the file gitany reads by name.
// A config, a key or a mounted token file may be a link (a dotfiles manager,
// a projected secret volume), and its target's mode is what is checked.
inline std::optional<std::string> read_private(const std::filesystem::path& path, std::string_view what,
                                               std::string& problem, bool refuse_links = false) {
    std::error_code ec;
    if (refuse_links && std::filesystem::symlink_status(path, ec).type() == std::filesystem::file_type::symlink) {
        problem = std::format("{} {} is a symbolic link: refused, it is read as the file it names", what, path.string());
        return std::nullopt;
    }
    if (!std::filesystem::exists(path, ec)) return std::nullopt;
    if (private_mode_applies()) {
        const auto perms = std::filesystem::status(path, ec).permissions();
        using P          = std::filesystem::perms;
        const auto loose = P::group_read | P::group_write | P::others_read | P::others_write;
        if ((perms & loose) != P::none) {
            problem = std::format("{} {} is readable or writable by group/others", what, path.string());
            return std::nullopt;
        }
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        problem = std::format("{} {} cannot be read", what, path.string());
        return std::nullopt;
    }
    std::ostringstream bytes;
    bytes << in.rdbuf();
    return bytes.str();
}

// Writes a private file with mode 0600 where mode bits exist, creating the
// directory. The bytes land in a sibling temp that is private before its first
// byte (chmod, then write), and rename() replaces the target in one step — a
// parallel reader never sees a half-written file, and there is no 0644 window
// (design §9.2). Concurrent writers may still lose updates — accepted:
// a config is a deployment action, not a lock-free database.
inline bool write_private(const std::filesystem::path& path, std::string_view bytes, std::string& problem) {
    std::error_code ec;
    if (path.has_parent_path() && !std::filesystem::create_directories(path.parent_path(), ec) && ec) {
        problem = std::format("cannot create {}", path.parent_path().string());
        return false;
    }
    auto tmp = path;
    if (auto hex = os::random::hex(8); hex && !hex->empty())
        tmp += ".tmp-" + *hex;
    else {
        problem = "cannot name a temporary file (no entropy)";
        return false;
    }
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            problem = std::format("cannot write {}", tmp.string());
            return false;
        }
        if constexpr (!os::is_windows)
            std::filesystem::permissions(tmp, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                         std::filesystem::perm_options::replace, ec);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        // Some standard libraries rename only onto a name that does not exist
        // (the CRT's _wrename on Windows), and a name Windows just deleted can
        // stay reserved for a moment. So the old file steps aside first — the
        // new file renames onto a vacated name, and the aside is removed. A
        // regular file only: a directory is somebody else's subtree, never
        // replaced. Between the two renames a reader sees the previous whole
        // file or none, never a half-written one; a crash leaves the previous
        // contents at `<name>.old`, whole.
        std::error_code st_ec;
        const auto st = std::filesystem::status(path, st_ec);
        if (!st_ec && st.type() == std::filesystem::file_type::regular) {
            std::error_code d;
            auto aside = path;
            aside += ".old";
            std::filesystem::remove(aside, d);
            std::filesystem::rename(path, aside, d);
            if (!d) {
                ec.clear();
                std::filesystem::rename(tmp, path, ec);
                std::filesystem::remove(aside, d);
            }
        }
    }
    if (ec) {
        problem = std::format("cannot replace {} with the new contents ({})", path.string(), ec.message());
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

} // namespace detail

// Whether this system lets a program make a file private (the 0600 rule applies).
inline bool private_mode_applies() { return detail::private_mode_applies(); }

// Any other private file by path (a platform file under GITANY_HOME/platforms):
// the 0600 rule applies where the system can hold a private file, and the
// file is a file, not a link to one.
inline std::optional<std::string> read_private_file(const std::filesystem::path& path, std::string_view what, std::string& problem) {
    return detail::read_private(path, what, problem, true);
}
inline bool write_private_file(const std::filesystem::path& path, std::string_view bytes, std::string& problem) {
    return detail::write_private(path, bytes, problem);
}

// Reads the config file when it exists (the 0600 rule applies).
inline std::optional<std::string> read_config(const std::filesystem::path& path, std::string& problem) {
    return detail::read_private(path, "config", problem);
}

// Writes the config file with mode 0600 where mode bits exist, creating the directory.
inline bool write_config(const std::filesystem::path& path, std::string_view text, std::string& problem) {
    return detail::write_private(path, text, problem);
}

// A token read from a 0600 file (a mounted secret): the file's first line,
// without its newline. A missing or loose file is the problem named.
inline std::optional<std::string> read_token_file(const std::filesystem::path& path, std::string& problem) {
    auto bytes = detail::read_private(path, "token file", problem);
    if (!bytes) {
        if (problem.empty()) problem = std::format("token file {} does not exist", path.string());
        return std::nullopt;
    }
    const auto nl = bytes->find_first_of("\r\n");
    if (nl != std::string::npos) bytes->erase(nl);
    if (bytes->empty()) {
        problem = std::format("token file {} is empty", path.string());
        return std::nullopt;
    }
    return bytes;
}

// The resolved view the rest of the tool works with. Environment beats the
// file (design §3.2): the env accounts come first; file accounts follow. A named
// --account still wins over both (auth::pick). A vault record is decoded
// here, with the key file beside the config; without it the account carries
// the reason and no token (fail-closed to the account).
inline std::vector<Account> load(std::optional<std::string_view> config_text, const Env& env, std::span<const std::string_view> extra_ids = {}) {
    std::vector<Account> accounts = from_env(env, extra_ids);
    if (!config_text) return accounts;
    auto        parsed = parse(*config_text);
    std::string key_problem;
    auto        key = read_key(key_path(env), &key_problem);
    for (auto& a : parsed.accounts) {
        if (!a.token_keyring.empty() && !a.token.empty()) {
            a.store = TokenStore::ambiguous;
            a.token.clear();
            a.problem = std::format("account '{}': 'token' and 'token-keyring' both name its token", a.name);
            continue;
        }
        if (a.store != TokenStore::record) continue;
        if (!key) {
            a.store  = TokenStore::key_missing;
            a.token.clear();
            a.problem = key_problem.empty()
                           ? std::format("account '{}': key file missing ({})", a.name,
                                         key_path(env).value_or(std::filesystem::path{"key"}).string())
                           : std::format("account '{}': {}", a.name, key_problem);
            continue;
        }
        // `parse` left the record in `token`; decode it in place.
        auto plain = vault::decode(a.token, *key);
        if (!plain) {
            a.store  = TokenStore::unreadable;
            a.token.clear();
            a.problem = std::format("account '{}': {}", a.name, plain.error().message);
            continue;
        }
        a.token = std::move(*plain);
    }
    accounts.insert(accounts.end(), parsed.accounts.begin(), parsed.accounts.end());
    return accounts;
}

// The tool's directory, the same on every system (design §6.2): $GITANY_HOME,
// else the directory of $GITANY_CONFIG when that is given (CI hands one
// directory), else ~/.gitany (USERPROFILE on Windows). XDG is not read: the
// directory holds state as well as config. Nothing when no home is known —
// the env account is then the only shape.
inline std::optional<std::filesystem::path> home_dir(const Env& env) {
    const auto get = [&](std::string_view key) -> std::optional<std::string> {
        if (auto it = env.find(key); it != env.end() && !it->second.empty()) return it->second;
        if (auto v = os::env::get(key); v && !v->empty()) return *v;
        return std::nullopt;
    };
    if (auto h = get("GITANY_HOME")) return std::filesystem::path(*h);
    if (auto c = get("GITANY_CONFIG")) return std::filesystem::path(*c).parent_path();
    if (auto home = get("HOME")) return std::filesystem::path(*home) / ".gitany";
    if (auto profile = get("USERPROFILE")) return std::filesystem::path(*profile) / ".gitany";
    return std::nullopt;
}

// Where the config lives: GITANY_CONFIG, else <home>/config.toml.
inline std::optional<std::filesystem::path> config_path(const Env& env) {
    const auto get = [&](std::string_view key) -> std::optional<std::string> {
        if (auto it = env.find(key); it != env.end() && !it->second.empty()) return it->second;
        if (auto v = os::env::get(key); v && !v->empty()) return *v;
        return std::nullopt;
    };
    if (auto p = get("GITANY_CONFIG")) return std::filesystem::path(*p);
    if (auto home = home_dir(env)) return *home / "config.toml";
    return std::nullopt;
}

// (declared above) Nothing when no home is known.
// <home>/platforms: the only directory platform files are read from (design §8.4).
inline std::optional<std::filesystem::path> platforms_dir(const Env& env) {
    if (auto home = home_dir(env)) return *home / "platforms";
    return std::nullopt;
}

inline std::optional<std::filesystem::path> key_path(const Env& env) {
    if (auto home = home_dir(env)) return *home / "key";
    return std::nullopt;
}

// The operation history (design §9.1): `<home>/history.jsonl`.
inline std::optional<std::filesystem::path> history_path(const Env& env) {
    if (auto home = home_dir(env)) return *home / "history.jsonl";
    return std::nullopt;
}


// Reads the key file when it exists: 32 bytes, or a problem (the 0600 rule, a
// short or long file). Absent file: nullopt and no problem.
inline std::optional<vault::Key> read_key(const std::optional<std::filesystem::path>& path,
                                         std::string* problem = nullptr) {
    if (!path) return std::nullopt;
    std::string why;
    auto        bytes = detail::read_private(*path, "key", why);
    if (!bytes) {
        if (problem) *problem = why;
        return std::nullopt;
    }
    if (bytes->size() != vault::key_bytes) {
        if (problem) *problem = std::format("key {} is {} bytes, not {}", path->string(), bytes->size(), vault::key_bytes);
        return std::nullopt;
    }
    vault::Key key{};
    for (std::size_t i = 0; i < key.size(); ++i) key[i] = static_cast<std::byte>((*bytes)[i]);
    return key;
}

// Writes the key file (the 0600 rule), creating the directory.
inline bool write_key(const std::filesystem::path& path, std::span<const std::byte> key, std::string& problem) {
    const std::string bytes(reinterpret_cast<const char*>(key.data()), key.size());
    return detail::write_private(path, bytes, problem);
}

} // namespace gitany::config
