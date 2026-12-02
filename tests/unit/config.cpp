// config: account parsing and precedence — accounts are data; a scope is a
// platform and a host.
import std;
import mcpplibs.mtest;

import gitany.config;
import gitany.vault;

using namespace mcpplibs::mtest;

UTest config_suite{"config", [] {
    "parses account blocks: the scoped keys, a token file, the login, the default"_test = [] {
        auto p = gitany::config::parse(R"(
# comment
[[account]]
name      = "mirror-bot"
platform   = "gitcode"
host      = "gitcode.com"
token-env = "GITCODE_TOKEN"
default   = true

[[account]]
name       = "gh"
platform    = "github"
token      = "literal-not-recommended"
token-file = "/run/secrets/gh"
user       = "octocat"
)");
        expect(eq(p.errors.size(), std::size_t{0}));
        expect(fatal(eq(p.accounts.size(), std::size_t{2})));
        expect(eq(p.accounts[0].name, std::string("mirror-bot")));
        expect(eq(p.accounts[0].backend, std::string("gitcode")));
        expect(eq(p.accounts[0].host, std::string("gitcode.com")));
        expect(eq(p.accounts[0].token_env, std::string("GITCODE_TOKEN")));
        expect(eq(p.accounts[0].is_default, true));
        expect(eq(p.accounts[0].source, gitany::config::Source::file));
        expect(eq(p.accounts[1].token, std::string("literal-not-recommended")));
        expect(eq(p.accounts[1].token_file, std::string("/run/secrets/gh")));
        expect(eq(p.accounts[1].user, std::string("octocat")));
        expect(eq(p.accounts[1].is_default, false));
    };

    "reports unknown keys instead of ignoring them"_test = [] {
        auto p = gitany::config::parse("[[account]]\nname = \"a\"\nplatform = \"github\"\nfoo = \"bar\"\n");
        expect(eq(p.errors.size(), std::size_t{1}));
        expect(eq(p.errors[0], std::string("account 'a': unknown key 'foo'")));
    };

    "rejects an account without backend"_test = [] {
        auto p = gitany::config::parse("[[account]]\nname = \"only-name\"\n");
        expect(eq(p.accounts.size(), std::size_t{0}));
        expect(eq(p.errors.size(), std::size_t{1}));
    };

    "the single-account env form builds one default account"_test = [] {
        gitany::config::Env env{{"GITANY_TOKEN", "t"}, {"GITANY_PLATFORM", "github"}};
        auto a = gitany::config::from_env(env);
        expect(fatal(eq(a.size(), std::size_t{1})));
        expect(eq(a[0].name, std::string("env")));
        expect(eq(a[0].backend, std::string("github")));
        expect(eq(a[0].token_env, std::string("GITANY_TOKEN")));
        expect(eq(a[0].is_default, true));
        expect(eq(a[0].source, gitany::config::Source::env));
    };

    "one env account per platform, default on GITANY_HOST_<PLATFORM>; numbered members are pool accounts"_test = [] {
        gitany::config::Env env{{"GITANY_TOKEN_GITHUB", "g1"},
                              {"GITANY_TOKEN_GITHUB_2", "g2"},
                              {"GITANY_TOKEN_GITHUB_3", "g3"},
                              {"GITANY_TOKEN_GITLAB", "l1"},
                              {"GITANY_HOST_GITLAB", "https://gitlab.example.com"}};
        auto a = gitany::config::from_env(env);
        expect(fatal(eq(a.size(), std::size_t{4})));
        expect(eq(a[0].name, std::string("env:github")));
        expect(eq(a[0].backend, std::string("github")));
        expect(eq(a[0].token_env, std::string("GITANY_TOKEN_GITHUB")));
        expect(eq(a[0].host, std::string("")));
        expect(eq(a[0].is_default, true)) << "the platform's own account is its scope's default";
        expect(eq(a[1].name, std::string("env:github:2")));
        expect(eq(a[1].token_env, std::string("GITANY_TOKEN_GITHUB_2")));
        expect(eq(a[1].is_default, false)) << "a numbered member is a pool account, never a default";
        expect(eq(a[2].name, std::string("env:github:3")));
        expect(eq(a[3].name, std::string("env:gitlab")));
        expect(eq(a[3].host, std::string("https://gitlab.example.com"))) << "the platform's env accounts are served there";
        expect(eq(a[3].is_default, true));
    };

    "load puts the env accounts first; the file's default stays for its own scope"_test = [] {
        gitany::config::Env env{{"GITANY_TOKEN", "t"}, {"GITANY_CONFIG", "/nonexistent/gitany-unit/config.toml"}};
        auto accounts = gitany::config::load(std::optional<std::string_view>(
                                               "[[account]]\nname = \"cfg\"\nplatform = \"gitcode\"\ndefault = true\n"),
                                           env);
        expect(fatal(eq(accounts.size(), std::size_t{2})));
        expect(eq(accounts[0].name, std::string("env")));
        expect(eq(accounts[0].is_default, true));
        expect(eq(accounts[1].name, std::string("cfg")));
        expect(eq(accounts[1].is_default, true)); // --account cfg picks it
    };

    "load falls back to env when config is absent"_test = [] {
        gitany::config::Env env{{"GITANY_TOKEN", "t"}, {"GITANY_CONFIG", "/nonexistent/gitany-unit/config.toml"}};
        auto accounts = gitany::config::load(std::nullopt, env);
        expect(fatal(eq(accounts.size(), std::size_t{1})));
        expect(eq(accounts[0].name, std::string("env")));
    };

    "[host] rules and [pool] tables parse; an unknown key or a bad strategy is an error"_test = [] {
        auto p = gitany::config::parse(R"(
[host."gitlab.example.com"]
platform  = "gitlab"
api_path = "/api/v4"

[pool.mirror]
accounts = ["a", "b"]
strategy = "ordered"
max_rps = 2.5

[pool.bad]
accounts = ["a"]
strategy = "fastest"

[pool.empty]
strategy = "round-robin"

[host."no-platform"]
api_path = "/x"

[pool.typo]
accounts = ["a"]
speed = 1
)");
        expect(eq(p.errors.size(), std::size_t{4}));
        expect(eq(p.hosts.size(), std::size_t{1}));
        expect(eq(p.hosts[0].host, std::string("gitlab.example.com")));
        expect(eq(p.hosts[0].backend, std::string("gitlab")));
        expect(eq(p.hosts[0].api_path, std::string("/api/v4")));
        expect(eq(p.pools.size(), std::size_t{2})) << "an unknown key is reported, the pool still reads";
        expect(eq(p.pools[0].name, std::string("mirror")));
        expect(eq(p.pools[1].name, std::string("typo")));
        expect(eq(p.pools[0].accounts, std::vector<std::string>{"a", "b"}));
        expect(eq(p.pools[0].strategy, std::string("ordered")));
        expect(eq(p.pools[0].max_rps, 2.5));
        for (const auto& e : p.errors) {
            expect(eq(e.find("[host.no-platform]: 'platform' is required") != std::string::npos ||
                          e.find("strategy 'fastest' is not round-robin or ordered") != std::string::npos ||
                          e.find("[pool.empty]: 'accounts' is required") != std::string::npos ||
                          e.find("[pool.typo]: unknown key 'speed'") != std::string::npos,
                      true))
                << e;
        }
    };

    "[output] [defaults] [http] read through config_keys; a bad value names the allowed list"_test = [] {
        auto p = gitany::config::parse(R"(
[output]
format      = "json"
time_format = "absolute"
colour      = "never"

[defaults]
limit     = 10
max_pages = 5
parallel  = 8

[http]
timeout     = 10
retries     = 0
tls_verify  = false
)");
        expect(eq(p.errors.size(), std::size_t{1})) << p.errors.empty() ? "" : p.errors[0];
        expect(eq(p.errors[0], std::string("[output]: unknown key 'colour'")));
        expect(eq(p.settings.output_format, std::string("json")));
        expect(eq(p.settings.time_format, std::string("absolute")));
        expect(eq(p.settings.color, std::string("auto"))) << "the default stands";
        expect(eq(p.settings.limit, 10L));
        expect(eq(p.settings.max_pages, 5L));
        expect(eq(p.settings.parallel, 8L));
        expect(eq(p.settings.timeout_s, 10L));
        expect(eq(p.settings.retries, 0L));
        expect(eq(p.settings.tls_verify, false));
        auto bad = gitany::config::parse("[output]\nformat = \"yaml\"\n[defaults]\nlimit = \"ten\"\n");
        expect(eq(bad.errors.size(), std::size_t{2}));
        expect(eq(bad.errors[0], std::string("[output]: 'format' is not one of human,json,ndjson,raw")));
        expect(eq(bad.errors[1], std::string("[defaults]: 'limit' is not an integer")));
        expect(eq(bad.settings.output_format, std::string("human")));
        // every key the parser reads has its row: the documentation and the
        // validation cannot disagree
        for (const auto& k : gitany::config::config_keys)
            expect(gitany::config::key_info(k.table, k.key) == &k);
        expect(gitany::config::key_info("output", "format") != nullptr);
        expect(gitany::config::key_info("pool", "accounts") == nullptr);
    };

    "add_account appends and keeps every other table; set_default_account switches the default within the scope"_test = [] {
        std::string error;
        const std::string_view text =
            "[preferences]\ncolor = \"never\"\n\n[[account]]\nname = \"a\"\nplatform = \"github\"\ndefault = true\n";
        gitany::config::Account b;
        b.name      = "b";
        b.backend   = "gitcode";
        b.token_env = "GITCODE_TOKEN";
        auto added = gitany::config::add_account(text, b, error);
        expect(eq(error, std::string("")));
        expect(eq(added.find("[preferences]") != std::string::npos, true)); // other tables survive the round trip
        auto parsed = gitany::config::parse(added);
        expect(fatal(eq(parsed.accounts.size(), std::size_t{2})));
        expect(eq(parsed.accounts[1].token_env, std::string("GITCODE_TOKEN")));
        auto switched = gitany::config::set_default_account(added, "b", "gitcode", "", error);
        expect(eq(error, std::string("")));
        parsed = gitany::config::parse(switched);
        expect(eq(parsed.accounts[0].is_default, true)) << "github's default is untouched by a gitcode choice";
        expect(eq(parsed.accounts[1].is_default, true));
        // a token in memory is written as a record, with its hint; both read back
        gitany::config::Account c;
        c.name    = "c";
        c.backend = "github";
        c.token   = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
        c.store   = gitany::config::TokenStore::record;
        const gitany::vault::Key key{};
        added = gitany::config::add_account(added, c, error, key);
        expect(eq(error, std::string(""))) << error;
        const auto back = gitany::config::parse(added).accounts[2];
        expect(eq(back.store, gitany::config::TokenStore::record));
        expect(eq(back.token_hint, std::string("AAAA")));
        expect(eq(added.find("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"), std::string::npos)) << "the bytes stay out of the file";
    };

    "set_default_account unmarks the other accounts of the scope only: another platform, or another host, keeps its own"_test = [] {
        std::string error;
        const std::string_view text =
            "[[account]]\nname = \"gh\"\nplatform = \"github\"\ndefault = true\n"
            "[[account]]\nname = \"gh-self\"\nplatform = \"github\"\nhost = \"gh.example.com\"\n"
            "[[account]]\nname = \"gl\"\nplatform = \"gitlab\"\ndefault = true\n";
        auto out = gitany::config::set_default_account(text, "gh-self", "github", "gh.example.com", error);
        expect(eq(error, std::string("")));
        auto parsed = gitany::config::parse(out);
        expect(eq(parsed.accounts.size(), std::size_t{3}));
        expect(eq(parsed.accounts[0].is_default, true)) << "github.com's own default stays";
        expect(eq(parsed.accounts[1].is_default, true));
        expect(eq(parsed.accounts[2].is_default, true)) << "gitlab's default is another scope";
        out     = gitany::config::set_default_account(out, "gh", "github", "", error);
        parsed = gitany::config::parse(out);
        expect(eq(parsed.accounts[0].is_default, true));
        expect(eq(parsed.accounts[1].is_default, true)) << "the self-managed host keeps its default";
        expect(eq(parsed.accounts[2].is_default, true));
        out     = gitany::config::set_default_account(text, "gl", "gitlab", "", error);
        parsed = gitany::config::parse(out);
        expect(eq(parsed.accounts[0].is_default, true));
        expect(eq(parsed.accounts[2].is_default, true));
        // a second default in one scope is replaced
        const std::string_view two = "[[account]]\nname = \"x\"\nplatform = \"gitlab\"\ndefault = true\n"
                                     "[[account]]\nname = \"y\"\nplatform = \"gitlab\"\ndefault = true\n";
        parsed = gitany::config::parse(gitany::config::set_default_account(two, "y", "gitlab", "", error));
        expect(eq(parsed.accounts[0].is_default, false));
        expect(eq(parsed.accounts[1].is_default, true));
    };

    "add_account refuses a name that exists; set_default_account names the unknown"_test = [] {
        std::string error;
        const std::string_view text = "[[account]]\nname = \"a\"\nplatform = \"github\"\n";
        gitany::config::Account dup;
        dup.name    = "a";
        dup.backend = "gitcode";
        gitany::config::add_account(text, dup, error);
        expect(eq(error, std::string("account 'a' exists")));
        error.clear();
        gitany::config::set_default_account(text, "zzz", "github", "", error);
        expect(eq(error, std::string("no account named 'zzz'")));
        error.clear();
        gitany::config::set_default_account("[output]\nformat = \"json\"\n", "zzz", "github", "", error);
        expect(eq(error, std::string("no accounts in config")));
    };

    "remove, rename, replace_token, set_account_user and set_setting round-trip through the file text"_test = [] {
        std::string error;
        const std::string_view text =
            "[[account]]\nname = \"a\"\nplatform = \"github\"\ntoken = \"old\"\ntoken-env = \"OLD\"\n"
            "[[account]]\nname = \"b\"\nplatform = \"gitlab\"\ndefault = true\n";
        auto renamed = gitany::config::rename_account(text, "a", "c", error);
        expect(eq(error, std::string("")));
        expect(eq(gitany::config::parse(renamed).accounts[0].name, std::string("c")));
        gitany::config::rename_account(text, "a", "b", error);
        expect(eq(error, std::string("account 'b' exists")));
        error.clear();
        gitany::config::rename_account(text, "zz", "q", error);
        expect(eq(error, std::string("no account named 'zz'")));
        error.clear();

        // a rotation keeps the name and the default, drops the other token sources
        auto rotated = gitany::config::replace_token(text, "a", "RECORD", "octocat", error);
        expect(eq(error, std::string("")));
        auto a = gitany::config::parse(rotated).accounts[0];
        expect(eq(a.token, std::string("RECORD")));
        expect(eq(a.token_env, std::string(""))) << "the env reference no longer wins";
        expect(eq(a.user, std::string("octocat")));
        expect(eq(a.is_default, false));
        // the hint travels with the token: a rotation names the new token's, or drops it for one too short to hint
        expect(eq(gitany::config::token_hint_of("ghp_abcdefghijklmnop7KxQ"), std::string("7KxQ")));
        expect(eq(gitany::config::token_hint_of("short"), std::string())) << "four characters of a short secret are the secret";
        auto hinted = gitany::config::replace_token(text, "a", "RECORD", "octocat", error, "7KxQ");
        expect(eq(error, std::string("")));
        expect(eq(gitany::config::parse(hinted).accounts[0].token_hint, std::string("7KxQ")));
        const auto dropped = gitany::config::replace_token(hinted, "a", "RECORD2", "", error);
        expect(eq(error, std::string("")));
        expect(eq(gitany::config::parse(dropped).accounts[0].token_hint, std::string("")));
        const auto read = gitany::config::parse("[[account]]\nname = \"a\"\nplatform = \"github\"\ntoken = \"ga1.x\"\ntoken-hint = \"7KxQ\"\n");
        expect(eq(read.errors.size(), std::size_t{0})) << "the key has its spelling in the whitelist";
        expect(eq(read.accounts[0].token_hint, std::string("7KxQ")));

        auto user = gitany::config::set_account_user(text, "b", "root", error);
        expect(eq(error, std::string("")));
        expect(eq(gitany::config::parse(user).accounts[1].user, std::string("root")));
        user = gitany::config::set_account_user(user, "b", "", error);
        expect(eq(gitany::config::parse(user).accounts[1].user, std::string("")));

        auto setting = gitany::config::set_setting(text, "output", "format", "ndjson", error);
        expect(eq(error, std::string("")));
        expect(eq(gitany::config::parse(setting).settings.output_format, std::string("ndjson")));
        setting = gitany::config::set_setting(setting, "http", "retries", "0", error);
        auto p  = gitany::config::parse(setting);
        expect(eq(p.errors.size(), std::size_t{0}));
        expect(eq(p.settings.retries, 0L));

        auto removed = gitany::config::remove_account(text, "a", error);
        expect(eq(error, std::string("")));
        expect(eq(gitany::config::parse(removed).accounts.size(), std::size_t{1}));
        expect(eq(gitany::config::parse(removed).accounts[0].name, std::string("b")));
        gitany::config::remove_account(text, "zz", error);
        expect(eq(error, std::string("no account named 'zz'")));
        error.clear();
        gitany::config::remove_account("[output]\nformat = \"json\"\n", "a", error);
        expect(eq(error, std::string("no accounts in config")));
        error.clear();
        gitany::config::remove_account("not = [toml", "a", error);
        expect(eq(error.empty(), false)) << "an unreadable document is an error, never an empty file";
    };

    "a vault record decodes with the key beside the config; without the key the account has no token and says why"_test = [] {
        const auto dir = std::filesystem::temp_directory_path() / "gitany-unit-config-vault";
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir);
        gitany::config::Env env{{"GITANY_CONFIG", (dir / "config.toml").string()}};
        gitany::vault::Key key{};
        for (std::size_t i = 0; i < key.size(); ++i) key[i] = static_cast<std::byte>(i * 7 + 1);
        auto record = gitany::vault::encode("s3cret", key);
        expect(fatal(static_cast<bool>(record)));
        const std::string text = std::format("[[account]]\nname = \"a\"\nplatform = \"github\"\ntoken = \"{}\"\n", *record);

        auto locked = gitany::config::load(text, env);
        expect(fatal(eq(locked.size(), std::size_t{1})));
        expect(eq(locked[0].store, gitany::config::TokenStore::key_missing));
        expect(eq(locked[0].token, std::string("")));
        expect(eq(locked[0].problem.empty(), false)) << locked[0].problem;

        std::string problem;
        expect(gitany::config::write_key(dir / "key", key, problem)) << problem;
        auto unlocked = gitany::config::load(text, env);
        expect(fatal(eq(unlocked.size(), std::size_t{1})));
        expect(eq(unlocked[0].store, gitany::config::TokenStore::record));
        expect(eq(unlocked[0].token, std::string("s3cret")));
        expect(eq(unlocked[0].problem, std::string("")));

        // a key that is not the one the record was sealed with: unreadable, not a wrong token
        gitany::vault::Key other{};
        for (std::size_t i = 0; i < other.size(); ++i) other[i] = static_cast<std::byte>(255 - i);
        expect(gitany::config::write_key(dir / "key", other, problem)) << problem;
        auto wrong = gitany::config::load(text, env);
        expect(eq(wrong[0].store, gitany::config::TokenStore::unreadable));
        expect(eq(wrong[0].token, std::string("")));
        expect(eq(wrong[0].problem.empty(), false));
        std::filesystem::remove_all(dir, ec);
    };

    // The atomic private write (design §9.2): the target is replaced in
    // one step, no temp remains, and the file is 0600 where mode bits exist.
    "writes a private file atomically: replaced in one step, private from birth"_test = [] {
        auto dir = std::filesystem::temp_directory_path() / "gitany-config-atomic";
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        std::string problem;
        const auto path = dir / "config.toml";
        expect(gitany::config::write_private_file(path, "first = true\n", problem)) << problem;
        expect(gitany::config::write_private_file(path, "second = true\n", problem)) << problem;
        auto text = gitany::config::read_private_file(path, "config", problem);
        expect(fatal(text.has_value())) << problem;
        expect(eq(*text, std::string("second = true\n"))) << "the replacement won";
        for (const auto& e : std::filesystem::directory_iterator(dir))
            expect(eq(e.path(), path)) << std::format("a temp survived: {}", e.path().string());
        if (gitany::config::private_mode_applies()) {
            const auto perms = std::filesystem::status(path).permissions();
            expect(eq(perms, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write)) << "0600";
        }
        std::filesystem::remove_all(dir);
    };

    // A write that cannot land names the problem and leaves the target as it was.
    "a failing write leaves the old file and cleans its temp"_test = [] {
        auto dir = std::filesystem::temp_directory_path() / "gitany-config-atomic-fail";
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        std::string problem;
        const auto wall = dir / "wall"; // a file where a directory would be needed
        { std::ofstream w(wall); w << 'x'; }
        expect(!gitany::config::write_private_file(wall / "nested.toml", "x", problem));
        expect(!problem.empty()) << "the failure is named";
        { // the fixture is not a config: read it as bytes, no 0600 rule involved
          std::ifstream in(wall);
          const std::string c{std::istreambuf_iterator<char>(in), {}};
          expect(eq(c, std::string("x"))) << "the file in the way is untouched";
        }

        // a target that cannot be replaced: a DIRECTORY holds the name — rename
        // fails, and the fallback (remove + rename) must not delete a directory
        const auto busy = dir / "busy.toml";
        std::filesystem::create_directories(busy);
        expect(!gitany::config::write_private_file(busy, "x", problem));
        expect(!problem.empty()) << "the rename failure is named";
        expect(eq(std::filesystem::is_directory(busy), true)) << "a directory is not replaced";
        for (const auto& e : std::filesystem::directory_iterator(dir)) {
            if (e.path() == busy) continue; // the immovable target itself stays
            expect(eq(e.path(), wall)) << std::format("something lingered: {}", e.path().string());
        }
        std::filesystem::remove_all(dir);
    };
}};
