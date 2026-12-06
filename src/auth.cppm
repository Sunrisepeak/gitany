// gitany.auth — accounts become headers, never query parameters, never argv.
//
// Resolution precedence (design §3.2, §6.1): an explicit CLI account > the
// environment > the config > the platform default. The token itself is read
// from the environment, from a 0600 file or from the config file through an
// injected lookup so tests never touch the process environment.
//
// an account is scoped to its platform and host, and so is its default;
// the resolved credential names the hosts it may reach (`allowed_hosts`, what
// gitany.net enforces — design §8.2); a pool is the accounts of a scope a
// [pool] table names.

export module gitany.auth;

import std;
import mcpplibs.os.env;
import mcpplibs.os.error;
import mcpplibs.os.keyring;
import gitany.backend;
import gitany.config;
import gitany.vault;
namespace os = mcpplibs::os;

export namespace gitany::auth {

using EnvLookup = std::function<std::optional<std::string>(std::string_view key)>;

EnvLookup process_env() {
    return [](std::string_view key) -> std::optional<std::string> {
        if (auto v = os::env::get(key); v && !v->empty()) return *v;
        return std::nullopt;
    };
}

struct ResolvedToken {
    std::string header_name;  // "Authorization" | "PRIVATE-TOKEN" | ...
    std::string header_value; // "<scheme> <token>" or the bare token
    std::string secret;       // the bare token: what the output boundary masks by value
    std::string account;      // the account's name
    std::string backend;      // its platform
    std::string host;         // the host its API answers on
    // The hosts this credential may be sent to (design §8.2): the
    // platform's declared hosts — the account's API host, a file's `hosts`, a
    // built-in's upload host beside its API. gitany.net refuses any other,
    // whatever URL a plan, an answer or a step named.
    std::vector<std::string> allowed_hosts;
    // The roots to trust beside the system's for this account's host
    // (design §8.5): the [host.<h>] rule's ca_file, else GITANY_CA_FILE. Empty = none.
    std::string ca_file;
    // The response header naming the permissions a refusal needed (the platform's
    // fact, BackendDesc::permissions_header): what gitany.net reads on a 403 to say
    // what the token lacks. Empty = the platform states none.
    std::string permissions_header;
    // A degradation record (design §1.3: "Doing less is never silent"). Set when
    // the platform's header form is unverified and the caller accepted that;
    // the CLI prints it, and the envelope carries it.
    bool        degraded = false;
    std::string degradation;
    // --anonymous (gitany#21, U2): no credential at all. The request carries no
    // header of the account's, and nothing is masked because nothing is held.
    // Last, so a token written member by member ({header, value}) stays as it was.
    bool        anonymous = false;
};

// The API base of an account: the platform's own, or `https://<host><api_path>`
// for an account that names a host — the same string backend::make builds.
inline std::string api_base(const backend::BackendDesc& desc, std::string_view host_override) {
    if (host_override.empty()) return std::string(desc.api_base);
    const std::string h(host_override);
    std::string base = (h.starts_with("http://") || h.starts_with("https://")) ? h : "https://" + h;
    base += desc.api_path;
    return base;
}

// The host an account's API answers on, lowercase ("" when its base is not a URL).
inline std::string api_host(const backend::BackendDesc& desc, const config::Account& a) {
    const auto authority = backend::url_authority(api_base(desc, a.host));
    return authority ? authority->host : std::string{};
}

// The site host of an account (the platform's own when it names none).
inline std::string effective_host(const backend::BackendDesc& desc, const config::Account& a) {
    return backend::web_host(desc, a.host);
}

// --- the keyring (gitany#26) ---------------------------------------------------------

inline std::string upper(std::string_view s) {
    return std::string(s) | std::views::transform([](char c) { return static_cast<char>(std::toupper(static_cast<unsigned char>(c))); })
         | std::ranges::to<std::string>();
}

// Why the system's keyring is not there for gitany now, as a clause after its
// name ("the Secret Service: …"). os::keyring's conditions (openkal.secret):
// nothing here waited for a person to find out.
inline std::string why_no_keyring(const os::error& e) {
    switch (e.code) {
    case os::errc::not_found:
        return "this session keeps none (no session bus or no Secret Service on Linux, no default keychain on macOS, a logon that keeps no credentials on Windows)";
    case os::errc::again:         return "it is locked, or needs a person before it can keep anything";
    case os::errc::not_supported: return "this program reaches none: its runner (okrun) predates openkal 0.26.2";
    case os::errc::permission:    return "it refused gitany";
    default:                      return e.message();
    }
}

// What a person does about it.
inline std::string keyring_remedy(const os::error& e) {
    switch (e.code) {
    case os::errc::again:         return "unlock it (log in to the desktop session) and run the command again";
    case os::errc::not_supported: return "install okrun 0.7.4 or later (`xlings install okrun`)";
    case os::errc::not_found:     return "run gitany in the session whose keyring holds it";
    default:                      return "check the system's keyring";
    }
}

// Why a token kept in the keyring cannot be had now: never a token from
// anywhere else. A store that is there and has no entry for the reference is
// the entry's problem; a store that cannot be read is the session's.
inline backend::Error keyring_unreadable(const config::Account& a, const os::error& e, const vault::Keyring& keyring) {
    const std::string inject = std::format("GITANY_TOKEN_{}", upper(a.backend));
    if (e.code == os::errc::not_found)
        if (const auto s = keyring.available())
            return backend::Error{backend::ErrCode::Auth,
                                  std::format("account '{}': its token is not in the {} (gitany/{})", a.name, os::keyring::name(*s), a.token_keyring),
                                  std::format("run `gitany auth rotate {}` to keep a token there again, or set {} for this run", a.name, inject)};
    return backend::Error{backend::ErrCode::Auth,
                          std::format("account '{}': its token is in the {}, which cannot be read now: {}", a.name, vault::keyring_name(), why_no_keyring(e)),
                          std::format("{}; or set {} for this run; or run `gitany auth migrate --to vault` where the keyring can be read",
                                      keyring_remedy(e), inject)};
}

// Where `auth add` and `auth migrate --to` keep a token gitany is given.
enum class Storage { automatic, keyring, vault };

inline std::optional<Storage> storage_of(std::string_view word) {
    if (word == "auto") return Storage::automatic;
    if (word == "keyring") return Storage::keyring;
    if (word == "vault") return Storage::vault;
    return std::nullopt;
}

struct Placement {
    bool        in_keyring = false; // false: the token is to be a vault record
    std::string ref;                // its reference in the keyring, when there
    std::string store;              // the keyring's name, when there
    std::string why_not;            // automatic: why the token is a vault record ("" when the vault was asked)
};

// Keeps `token' for `account' where `storage' says (gitany#26): in the keyring
// when it is there --- `automatic' and `keyring' --- else, for `automatic', as a
// vault record with the reason in `why_not', and for `keyring' an error that
// writes nothing. `switched_off' is the user's GITANY_KEYRING=off. Writes the
// keyring's entry and nothing else: the caller writes the config, and removes
// the entry again when that fails.
inline backend::Result<Placement> place_token(std::string_view account, std::string_view token, Storage storage, bool switched_off,
                                              const vault::Keyring& keyring) {
    Placement out;
    if (storage == Storage::vault) return out;
    const auto name = vault::keyring_name();
    if (switched_off) {
        if (storage == Storage::keyring)
            return std::unexpected(backend::Error{backend::ErrCode::Auth, "GITANY_KEYRING=off: gitany keeps no token in the keyring",
                                                  "unset GITANY_KEYRING, or pass --storage vault"});
        out.why_not = "GITANY_KEYRING=off";
        return out;
    }
    const auto s = keyring.available();
    if (!s) {
        if (storage == Storage::keyring)
            return std::unexpected(backend::Error{backend::ErrCode::Auth, std::format("no keyring to keep the token in: the {}: {}", name, why_no_keyring(s.error())),
                                                  keyring_remedy(s.error()) + ", or pass --storage vault"});
        out.why_not = std::format("the {}: {}", name, why_no_keyring(s.error()));
        return out;
    }
    const auto ref = vault::new_keyring_ref(account);
    if (ref.empty())
        return std::unexpected(backend::Error{backend::ErrCode::Config, "the system gave no random bytes for the keyring reference",
                                              "check the OS entropy source (getrandom / BCryptGenRandom)"});
    if (const auto put = keyring.put(ref, token); !put) {
        if (storage == Storage::keyring)
            return std::unexpected(backend::Error{backend::ErrCode::Auth, std::format("the {} did not keep the token: {}", os::keyring::name(*s), put.error().message()),
                                                  keyring_remedy(put.error()) + ", or pass --storage vault"});
        out.why_not = std::format("the {} did not keep it: {}", os::keyring::name(*s), put.error().message());
        return out;
    }
    out.in_keyring = true;
    out.ref        = ref;
    out.store      = std::string(os::keyring::name(*s));
    return out;
}

// Token resolution order for one account: token_env name -> token_file -> the
// keyring's entry (token-keyring, gitany#26) -> the token in the config (a
// decoded vault record). An account with none resolves to an error that names
// what to set. A vault record without its key (design §6.4), and a keyring
// that cannot be read now, are refused the same way: the account exists, its
// token does not, and the remedy says how to get it back.
backend::Result<std::string> resolve_token(const config::Account& a, const EnvLookup& env,
                                           const vault::Keyring& keyring = vault::system_keyring()) {
    if (!a.token_env.empty())
        if (auto v = env(a.token_env); v && !v->empty()) return *v;
    if (a.store == config::TokenStore::ambiguous)
        return std::unexpected(backend::Error{
            backend::ErrCode::Auth, a.problem,
            std::format("remove one of the two lines from account '{}' in the config (gitany config path shows the file)", a.name)});
    if (a.store == config::TokenStore::key_missing || a.store == config::TokenStore::unreadable)
        return std::unexpected(backend::Error{
            backend::ErrCode::Auth, a.problem,
            std::format("run `gitany auth add {} --token-stdin` again (the key file was lost or changed)", a.name)});
    if (!a.token_file.empty()) {
        std::string problem;
        if (auto t = config::read_token_file(a.token_file, problem)) return *t;
        return std::unexpected(backend::Error{backend::ErrCode::Auth, std::format("account '{}': {}", a.name, problem),
                                              "mount the token file (mode 0600), or run `gitany auth add <name> --token-stdin`"});
    }
    if (!a.token_keyring.empty()) {
        auto t = keyring.get(a.token_keyring);
        if (t) return std::string(t->view());
        return std::unexpected(keyring_unreadable(a, t.error(), keyring));
    }
    if (!a.token.empty()) return a.token;
    return std::unexpected(backend::Error{
        backend::ErrCode::Auth,
        std::format("account '{}': no token (set token-env, token-file or token)", a.name),
        "export the token env var, or run `gitany auth add <name> --token-env <VAR>`"});
}

// The header pair for one platform+account. A platform whose header form is
// unverified (caps.header_auth == false) is refused unless the caller states
// the acknowledgement explicitly — fail-closed, with the remedy in the error.
// Acknowledged, the token STILL travels only in the header form the registry
// declares: the transport has no path that puts it in a URL (design §8.1), so the
// downgrade is "send a form the platform may refuse", recorded as degraded.
// The header a token travels in, by name: the form is "Name: scheme" or a bare "Name"
// (a platform file's auth_header spells it the same way, design §8.4).
inline std::string header_name_of(const backend::BackendDesc& desc) {
    const std::string form(desc.caps.auth_header);
    const auto        colon = form.find(':');
    return colon == std::string::npos ? form : form.substr(0, colon);
}

backend::Result<ResolvedToken> resolve_header(const backend::BackendDesc& desc, const config::Account& a,
                                              const EnvLookup& env, bool allow_query_auth_downgrade,
                                              const vault::Keyring& keyring = vault::system_keyring()) {
    ResolvedToken out;
    if (!desc.caps.header_auth) {
        if (!allow_query_auth_downgrade)
            return std::unexpected(backend::Error{
                backend::ErrCode::Auth,
                std::format("backend '{}': header auth unverified; token refused", desc.id),
                "verify the header form first, or pass --allow-query-auth to accept the "
                "downgrade (not allowed in CI)"});
        out.degraded    = true;
        out.degradation = std::format(
            "degraded: backend '{}' — header form '{}' unverified; the token travels in that "
            "header only (never in a URL) and the platform may refuse it (401)",
            desc.id, desc.caps.auth_header);
    }
    auto token = resolve_token(a, env, keyring);
    if (!token) return std::unexpected(token.error());
    // "Authorization: Bearer" -> name "Authorization", value "Bearer <token>";
    // "PRIVATE-TOKEN" (no scheme) -> value "<token>". The name has one home
    // (header_name_of, also what auth add/test say); the scheme is local.
    const std::string form(desc.caps.auth_header);
    const auto        colon = form.find(':');
    out.header_name = header_name_of(desc);
    out.permissions_header = desc.permissions_header;
    const std::string scheme = colon == std::string::npos ? ""
                                                          : form.substr(colon + 1)
                                                                | std::views::drop_while([](char c) { return c == ' '; })
                                                                | std::ranges::to<std::string>();
    out.header_value = scheme.empty() ? *token : std::format("{} {}", scheme, *token);
    out.secret       = std::move(*token);
    out.account      = a.name;
    out.backend      = a.backend;
    out.host         = api_host(desc, a);
    // a platform file's allow-list (design §8.4): the account's host must be
    // one of the hosts the file names, compared as the URL's host (no port)
    if (!desc.hosts.empty()) {
        std::vector<std::string> hosts;
        for (const auto h : desc.hosts)
            if (const auto named = backend::url_authority("https://" + std::string(h))) hosts.push_back(named->host);
        if (std::ranges::find(hosts, out.host) == hosts.end()) {
            std::string all;
            for (const auto& h : desc.hosts) all += (all.empty() ? "" : ", ") + std::string(h);
            return std::unexpected(backend::Error{
                backend::ErrCode::Auth, std::format("platform '{}' lets its token go to {} only; the account's host is {}", desc.id, all, out.host),
                "name one of those hosts for the account (gitany auth add <name> --platform " + std::string(desc.id) + " --host <host>), or add the host to the platform file's hosts"});
        }
    }
    // Where the platform's assets are uploaded counts too (github's uploads.:
    // the upload step needs the credential there). The host is
    // the platform's fact; a self-managed instance's is its own site's.
    out.allowed_hosts.assign(1, out.host);
    if (!desc.upload_host_prefix.empty())
        if (const auto uploads = backend::url_authority("https://" + std::string(desc.upload_host_prefix) + effective_host(desc, a)))
            out.allowed_hosts.push_back(uploads->host);
    // a private CA named for the whole process (design §8.5); a [host.<h>] rule's
    // ca_file overrides it for that host — the CLI applies that, it knows the rules
    if (auto ca = env("GITANY_CA_FILE"); ca && !ca->empty()) out.ca_file = *ca;
    return out;
}

// --- selection (design §6.1) ------------------------------------------------------

// The accounts of a scope. An empty `backend` accepts every platform; an
// empty `host` every host of the platform. Hosts compare case-insensitively.
inline std::vector<const config::Account*> in_scope(std::span<const config::Account> accounts, std::string_view backend_id,
                                                    std::string_view host) {
    auto lower = [](std::string s) {
        std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    };
    const std::string want_host = lower(std::string(host));
    std::vector<const config::Account*> out;
    for (const auto& a : accounts) {
        if (!backend_id.empty() && a.backend != backend_id) continue;
        if (!want_host.empty()) {
            const auto* desc = backend::find(a.backend);
            const std::string effective = lower(desc ? effective_host(*desc, a) : a.host);
            if (effective != want_host) continue;
        }
        out.push_back(&a);
    }
    return out;
}

// One account for a scope: `--account` (which must belong to the scope) >
// the environment's default of the scope > the file's default of the scope >
// the scope's only account > an error naming the candidates. An empty backend
// (a command without a target) takes any platform.
inline backend::Result<const config::Account*> pick(std::span<const config::Account> accounts, std::string_view name,
                                                    std::string_view backend_id, std::string_view host) {
    if (accounts.empty())
        return std::unexpected(backend::Error{backend::ErrCode::Config, "no accounts configured",
                                             "set GITANY_TOKEN_<PLATFORM>, run `gitany auth add <name>`, or pass --anonymous for a public read"});
    if (!name.empty()) {
        const config::Account* found = nullptr;
        for (const auto& a : accounts)
            if (a.name == name) found = &a;
        if (!found)
            return std::unexpected(backend::Error{
                backend::ErrCode::Config, std::format("no account named '{}'", name),
                "run `gitany auth list` to see the accounts"});
        if (!backend_id.empty() && found->backend != backend_id) {
            const auto* desc = backend::find(found->backend);
            return std::unexpected(backend::Error{
                backend::ErrCode::Usage,
                std::format("account '{}' is for {}{}, but the target is {}", name, found->backend,
                            found->host.empty() ? "" : "/" + found->host, backend_id),
                std::format("pass --account with a {} account (gitany auth list), or -R a repository on {}", backend_id,
                            found->backend)});
        }
        if (!host.empty()) {
            const auto* desc = backend::find(found->backend);
            std::string  want(host), have(desc ? effective_host(*desc, *found) : found->host);
            std::ranges::transform(want, want.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            std::ranges::transform(have, have.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (want != have)
                return std::unexpected(backend::Error{
                    backend::ErrCode::Usage, std::format("account '{}' serves {}, but the target's host is {}", name, have, want),
                    "pass --account with an account of that host"});
        }
        return found;
    }
    const auto scoped = in_scope(accounts, backend_id, host);
    if (scoped.empty()) {
        std::string names;
        for (const auto& a : accounts) names += a.name + " ";
        return std::unexpected(backend::Error{
            backend::ErrCode::Config,
            std::format("no account for {}{} (have: {})", backend_id.empty() ? "any platform" : backend_id,
                        host.empty() ? "" : "/" + std::string(host), names.empty() ? "none" : names),
            std::format("run `gitany auth add <name> --platform {}`, or set GITANY_TOKEN_{}", backend_id.empty() ? "github" : backend_id,
                        std::string(backend_id.empty() ? "GITHUB" : backend_id) | std::views::transform([](char c) { return static_cast<char>(std::toupper(c)); })
                            | std::ranges::to<std::string>())});
    }
    for (const auto* a : scoped)
        if (a->is_default && a->source == config::Source::env) return a;
    for (const auto* a : scoped)
        if (a->is_default) return a;
    if (scoped.size() == 1) return scoped.front();
    std::string names;
    for (const auto* a : scoped) names += a->name + " ";
    return std::unexpected(backend::Error{
        backend::ErrCode::Config,
        std::format("no default account for {}{} (have: {})", backend_id.empty() ? "any platform" : backend_id,
                    host.empty() ? "" : "/" + std::string(host), names),
        "run `gitany auth use <name>` to choose the default, or pass --account"});
}

// The accounts a pool draws for a scope: the accounts the [pool] table names,
// of the scope. An empty pool name takes every account of the scope (so a
// bare `--pool` on one account works). A pool without an account of the scope
// is an error, never a silent fallback to the default (design §7.6).
inline backend::Result<std::vector<const config::Account*>> pool(std::span<const config::Account> accounts,
                                                                 std::span<const config::Pool> pools, std::string_view pool_name,
                                                                 std::string_view backend_id, std::string_view host) {
    const auto scoped = in_scope(accounts, backend_id, host);
    if (pool_name.empty()) {
        if (scoped.empty())
            return std::unexpected(backend::Error{backend::ErrCode::Config,
                                                 std::format("no account for {}{}", backend_id, host.empty() ? "" : "/" + std::string(host)),
                                                 std::format("set GITANY_TOKEN_{}, or run `gitany auth add <name> --platform {}`",
                                                             std::string(backend_id) | std::views::transform([](char c) { return static_cast<char>(std::toupper(c)); })
                                                                 | std::ranges::to<std::string>(),
                                                             backend_id)});
        return scoped;
    }
    const config::Pool* p = nullptr;
    for (const auto& candidate : pools)
        if (candidate.name == pool_name) p = &candidate;
    if (!p)
        return std::unexpected(backend::Error{backend::ErrCode::Config, std::format("no pool named '{}'", pool_name),
                                             "declare [pool.<name>] accounts = […] in the config"});
    std::vector<const config::Account*> out;
    for (const auto& name : p->accounts) {
        const auto found = std::ranges::find(scoped, name, [](const config::Account* a) { return a->name; });
        if (found != scoped.end()) out.push_back(*found);
    }
    if (out.empty())
        return std::unexpected(backend::Error{
            backend::ErrCode::Usage,
            std::format("pool '{}' has no account for {}{}", pool_name, backend_id, host.empty() ? "" : "/" + std::string(host)),
            "add an account of that platform to the pool, or drop --pool to use the default account"});
    return out;
}

} // namespace gitany::auth
