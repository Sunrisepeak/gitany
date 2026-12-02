// auth: scoped selection, token resolution and the header contract.
import std;
import mcpplibs.mtest;

import gitany.auth;
import gitany.backend;
import gitany.platform;
import gitany.config;

using namespace mcpplibs::mtest;

namespace {
const auto no_env = [](std::string_view) -> std::optional<std::string> { return std::nullopt; };

// The name pick() chose, or the error it refused with.
std::string name(const gitany::backend::Result<const gitany::config::Account*>& p) {
    return p ? (*p)->name : std::format("! {}", p.error().message);
}

gitany::config::Account acct(std::string name, std::string backend, std::string host = "", bool is_default = false,
                           gitany::config::Source source = gitany::config::Source::file) {
    gitany::config::Account a;
    a.name       = std::move(name);
    a.backend    = std::move(backend);
    a.host       = std::move(host);
    a.is_default = is_default;
    a.source     = source;
    return a;
}
} // namespace

UTest auth_suite{"auth", [] {
    "token comes from the env reference first"_test = [] {
        gitany::config::Account a{.name = "b", .backend = "gitcode", .host = "",
                                .token = "literal", .token_env = "T_ENV"};
        auto t = gitany::auth::resolve_token(a, [](std::string_view k) {
            return k == "T_ENV" ? std::optional(std::string("from-env")) : std::nullopt;
        });
        expect(static_cast<bool>(t));
        expect(eq(*t, std::string("from-env")));
    };

    "literal token is the fallback"_test = [] {
        gitany::config::Account a{.name = "b", .backend = "gitcode", .host = "",
                                .token = "literal", .token_env = ""};
        auto t = gitany::auth::resolve_token(a, no_env);
        expect(static_cast<bool>(t));
        expect(eq(*t, std::string("literal")));
    };

    "a token file is read between the env and the literal; one that is not there names the account and the remedy"_test = [] {
        const auto file = std::filesystem::temp_directory_path() / "gitany-unit-auth-token";
        std::string problem;
        expect(gitany::config::write_config(file, "from-file\n", problem)) << problem; // 0600: the rule a mounted secret meets
        gitany::config::Account a{.name = "b", .backend = "gitcode", .host = "",
                                .token = "literal", .token_env = ""};
        a.token_file = file.string();
        auto t = gitany::auth::resolve_token(a, no_env);
        expect(static_cast<bool>(t));
        expect(eq(*t, std::string("from-file")));
        std::error_code ec;
        std::filesystem::remove(file, ec);
        t = gitany::auth::resolve_token(a, no_env);
        expect(!t) << "a missing token file is not a silent fallback to the literal";
        expect(eq(t.error().code, gitany::backend::ErrCode::Auth));
        expect(eq(t.error().message.find("'b'") != std::string::npos, true)) << t.error().message;
        expect(eq(t.error().remedy.find("--token-stdin") != std::string::npos, true));
    };

    "an account with neither source names what to set"_test = [] {
        gitany::config::Account a{.name = "b", .backend = "gitcode", .host = "", .token = "", .token_env = ""};
        auto t = gitany::auth::resolve_token(a, no_env);
        expect(!t);
        expect(eq(t.error().message.find("'b'") != std::string::npos, true));
        expect(eq(t.error().remedy.empty(), false));
    };

    "gitcode header is Authorization Bearer from the capability table"_test = [] {
        auto* d = gitany::backend::find("gitcode");
        expect(d != nullptr);
        gitany::config::Account a{.name = "b", .backend = "gitcode", .host = "", .token = "T0K3N", .token_env = ""};
        auto h = gitany::auth::resolve_header(*d, a, no_env, false);
        expect(static_cast<bool>(h));
        expect(eq(h->header_name, std::string("Authorization")));
        expect(eq(h->header_value, std::string("Bearer T0K3N")));
        expect(eq(h->secret, std::string("T0K3N")));
        expect(eq(h->account, std::string("b")));
        expect(eq(h->backend, std::string("gitcode")));
        expect(eq(h->degraded, false));
    };

    "gitlab header is PRIVATE-TOKEN"_test = [] {
        auto* d = gitany::backend::find("gitlab");
        gitany::config::Account a{.name = "b", .backend = "gitlab", .host = "", .token = "T0K3N", .token_env = ""};
        auto h = gitany::auth::resolve_header(*d, a, no_env, false);
        expect(static_cast<bool>(h));
        expect(eq(h->header_name, std::string("PRIVATE-TOKEN")));
        expect(eq(h->header_value, std::string("T0K3N")));
    };

    "the resolved credential names the hosts it may reach: the platform's API host, or the account's own"_test = [] {
        const auto* gh = gitany::backend::find("github");
        const auto* gl = gitany::backend::find("gitlab");
        gitany::config::Account a{.name = "b", .backend = "github", .host = "", .token = "T", .token_env = ""};
        auto h = gitany::auth::resolve_header(*gh, a, no_env, false);
        expect(eq(h->host, std::string("api.github.com")));
        expect(eq(h->allowed_hosts, std::vector<std::string>{"api.github.com", "uploads.github.com"})) << "the API's host, and the one its uploads go to";
        a.host = "https://GitHub.example.com:8443";
        h      = gitany::auth::resolve_header(*gh, a, no_env, false);
        expect(eq(h->host, std::string("github.example.com"))) << "lowercase, no port: the host, not the authority";
        expect(eq(h->allowed_hosts, std::vector<std::string>{"github.example.com"})) << "an origin spelled as a URL names no upload host";
        expect(eq(gitany::auth::api_base(*gh, a.host), std::string("https://GitHub.example.com:8443/api/v3")));
        expect(eq(gitany::auth::api_base(*gh, ""), std::string("https://api.github.com")));
        expect(eq(gitany::auth::api_base(*gh, "gh.example.com"), std::format("https://gh.example.com{}", gh->api_path)))
            << "a self-managed instance keeps the platform's API path";
        expect(eq(gitany::auth::api_base(*gl, ""), std::string("https://gitlab.com/api/v4")));
        expect(eq(gitany::auth::effective_host(*gl, acct("x", "gitlab")), std::string("gitlab.com")));
        a.host = "gh.example.com";
        h      = gitany::auth::resolve_header(*gh, a, no_env, false);
        expect(eq(h->allowed_hosts, std::vector<std::string>{"gh.example.com", "uploads.gh.example.com"})) << "a self-managed instance uploads under its own site's host";
    };

    "a platform whose header form is unverified refuses without the explicit downgrade; acknowledged, the run is degraded"_test = [] {
        // Every built-in's form is measured (gitee's on 2026-12-03); a file's platform states its own.
        const auto file = gitany::platform::File::read(
            R"(schema = "gitany.platform.v1"
id = "corp"
api_base = "https://git.corp.example"
api_path = "/api/v1"
auth_header = "Authorization: Bearer"
header_auth = false
web_host = "git.corp.example"
hosts = ["git.corp.example"]

[rate_limit]
remaining = ""
reset = ""
limit = ""
rps = 2.0
burst = 5.0
)",
            "corp.toml");
        expect(fatal(file->problems().empty())) << (file->problems().empty() ? "" : file->problems().front());
        const gitany::platform::FileBackend unverified(file, "https://git.corp.example");
        gitany::config::Account a{.name = "b", .backend = "corp", .host = "", .token = "T0K3N", .token_env = ""};
        auto h = gitany::auth::resolve_header(unverified.file().desc(), a, no_env, false);
        expect(!h);
        expect(eq(h.error().code, gitany::backend::ErrCode::Auth));
        expect(eq(h.error().message.find("unverified") != std::string::npos, true));
        expect(eq(h.error().remedy.empty(), false));
        h = gitany::auth::resolve_header(unverified.file().desc(), a, no_env, true);
        expect(static_cast<bool>(h));
        expect(eq(h->degraded, true));
        expect(eq(h->degradation.empty(), false));
        expect(eq(h->header_value.find("T0K3N") != std::string::npos, true)) << "still the header, never a query";
    };


    "pick honours an explicit name over the default"_test = [] {
        std::vector<gitany::config::Account> accounts{acct("first", "github", "", true), acct("second", "gitcode")};
        auto p = gitany::auth::pick(accounts, "second", "", "");
        expect(static_cast<bool>(p));
        expect(eq((*p)->name, std::string("second")));
    };

    "pick with several accounts and no default names the remedy"_test = [] {
        std::vector<gitany::config::Account> accounts{acct("a", "github"), acct("b", "gitcode")};
        auto p = gitany::auth::pick(accounts, "", "", "");
        expect(!p);
        expect(eq(p.error().code, gitany::backend::ErrCode::Config));
        expect(eq(p.error().remedy.find("--account") != std::string::npos, true)) << p.error().remedy;
    };

    "pick refuses an account of another platform, or another host, as a usage error that names both"_test = [] {
        std::vector<gitany::config::Account> accounts{acct("gc", "gitcode", "", true), acct("gl", "gitlab", "", true),
                                                    acct("gl-self", "gitlab", "gitlab.example.com")};
        auto p = gitany::auth::pick(accounts, "gc", "github", "");
        expect(!p);
        expect(eq(p.error().code, gitany::backend::ErrCode::Usage));
        expect(eq(p.error().message.find("github") != std::string::npos, true)) << p.error().message;
        expect(eq(p.error().message.find("gitcode") != std::string::npos, true));
        p = gitany::auth::pick(accounts, "gl", "gitlab", "gitlab.example.com");
        expect(!p);
        expect(eq(p.error().code, gitany::backend::ErrCode::Usage));
        expect(eq(p.error().message.find("gitlab.example.com") != std::string::npos, true)) << p.error().message;
        p = gitany::auth::pick(accounts, "gl-self", "gitlab", "GitLab.Example.com");
        expect(static_cast<bool>(p)) << "hosts compare case-insensitively";
        expect(eq((*p)->name, std::string("gl-self")));
        p = gitany::auth::pick(accounts, "nobody", "github", "");
        expect(!p);
        expect(eq(p.error().message.find("'nobody'") != std::string::npos, true));
        expect(!gitany::auth::pick({}, "", "", ""));
    };

    "pick scopes by platform and host: a github target never takes the gitcode default"_test = [] {
        std::vector<gitany::config::Account> accounts{acct("gc", "gitcode", "", true), acct("gh", "github"),
                                                    acct("gl", "gitlab", "gitlab.com", true),
                                                    acct("gl-self", "gitlab", "gitlab.example.com", true)};
        expect(eq(name(gitany::auth::pick(accounts, "", "github", "")), std::string("gh"))) << "the scope's only account";
        expect(eq(name(gitany::auth::pick(accounts, "", "gitlab", "")), std::string("gl")));
        expect(eq(name(gitany::auth::pick(accounts, "", "gitlab", "gitlab.example.com")), std::string("gl-self")));
        expect(eq(name(gitany::auth::pick(accounts, "", "", "")), std::string("gc"))) << "no scope: any platform";
        expect(!gitany::auth::pick(accounts, "", "gitee", "")) << "no account of the platform is a config error";
        expect(!gitany::auth::pick(accounts, "", "gitlab", "gitlab.other.com"));
    };

    "the environment's default beats the file's default within a scope"_test = [] {
        std::vector<gitany::config::Account> accounts{
            acct("cfg", "github", "", true, gitany::config::Source::file),
            acct("env:github", "github", "", true, gitany::config::Source::env)};
        expect(eq(name(gitany::auth::pick(accounts, "", "github", "")), std::string("env:github")));
        expect(eq(name(gitany::auth::pick(accounts, "cfg", "github", "")), std::string("cfg"))) << "--account still wins";
    };

    "in_scope: an empty platform or host takes every account; hosts compare case-insensitively"_test = [] {
        std::vector<gitany::config::Account> accounts{acct("gc", "gitcode"), acct("gh", "github", "gh.example.com"),
                                                    acct("gh2", "github")};
        expect(eq(gitany::auth::in_scope(accounts, "", "").size(), std::size_t{3}));
        expect(eq(gitany::auth::in_scope(accounts, "github", "").size(), std::size_t{2}));
        expect(eq(gitany::auth::in_scope(accounts, "github", "GH.example.com").size(), std::size_t{1}));
        expect(eq(gitany::auth::in_scope(accounts, "github", "GitHub.com").size(), std::size_t{1}))
            << "an empty host is the platform's own site host";
        expect(eq(gitany::auth::in_scope(accounts, "gitcode", "api.github.com").size(), std::size_t{0}));
    };

    "a pool is the accounts its table names, of the scope: never a silent fallback to the default"_test = [] {
        std::vector<gitany::config::Account> accounts{acct("a", "github", "", true), acct("b", "github"),
                                                    acct("c", "gitlab", "", true)};
        std::vector<gitany::config::Pool> pools;
        gitany::config::Pool mirror;
        mirror.name     = "mirror";
        mirror.accounts = {"b", "c", "ghost"};
        pools.push_back(mirror);
        auto p = gitany::auth::pool(accounts, pools, "mirror", "github", "");
        expect(static_cast<bool>(p));
        expect(eq(p->size(), std::size_t{1})) << "c is another platform, ghost is not configured";
        expect(eq(p->front()->name, std::string("b")));
        p = gitany::auth::pool(accounts, pools, "", "github", "");
        expect(static_cast<bool>(p));
        expect(eq(p->size(), std::size_t{2})) << "a nameless pool is every account of the scope";
        p = gitany::auth::pool(accounts, pools, "mirror", "gitee", "");
        expect(!p);
        expect(eq(p.error().code, gitany::backend::ErrCode::Usage));
        expect(eq(p.error().message.find("mirror") != std::string::npos, true)) << p.error().message;
        expect(eq(p.error().remedy.find("--pool") != std::string::npos, true));
        p = gitany::auth::pool(accounts, pools, "nope", "github", "");
        expect(!p);
        expect(eq(p.error().message.find("'nope'") != std::string::npos, true));
        expect(!gitany::auth::pool({}, pools, "", "github", ""));
    };

    "process_env reads the process environment, and nothing when a variable is empty"_test = [] {
        const auto env = gitany::auth::process_env();
        expect(eq(env("PATH").has_value(), true));
        expect(eq(env("GITANY_UNIT_UNSET").has_value(), false));
    };
}};
