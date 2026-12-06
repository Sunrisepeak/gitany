// The program as its users run it, with no platform to talk to: the built
// gitany, its arguments, its exit codes, its envelope — above all what it must
// never print. The platform-backed behaviour is tests/e2e/replay.cpp.
import std;
import mcpplibs.mtest;
import mcpplibs.mtest.e2e;
import mcpplibs.os.env;
import mcpplibs.os.fs;
import nlohmann.json;

using namespace mcpplibs::mtest;

namespace {

using env_entry = std::pair<std::string, std::optional<std::string>>;

// The home of a run that configures nothing: a directory of this test program's
// own, removed when it ends. The first suite left HOME the host's, so `version`
// read the developer's own ~/.gitany/config.toml — and on a machine where the
// openkal image had written that file (0664: the image cannot chmod, design
// §6.2) a native build refused it, and 21 cases failed before their first check.
const std::filesystem::path& own_home() {
    static std::filesystem::path dir;
    static const bool            made = [] {
        std::error_code ec;
        dir = std::filesystem::temp_directory_path(ec) /
              std::format("gitany-e2e-home-{}", std::chrono::steady_clock::now().time_since_epoch().count());
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
        std::atexit([] {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        });
        return true;
    }();
    (void)made;
    return dir;
}

// The host's own credential never reaches a case: every GITANY_* account and
// output variable is removed first, HOME is a directory of this program's own,
// and a case that needs an account sets its own.
std::vector<env_entry> clean_env() {
    std::vector<env_entry> env{{"HOME", own_home().string()},
                               {"GITANY_TOKEN", std::nullopt}, {"GITANY_PLATFORM", std::nullopt}, {"GITANY_HOST", std::nullopt},
                               {"GITANY_OUTPUT_FORMAT", std::nullopt}, {"GITANY_TLS_VERIFY", std::nullopt}, {"GITANY_PARALLEL", std::nullopt},
                               {"GITANY_CONFIG", std::nullopt}, {"GITANY_HOME", std::nullopt}, {"GITANY_NO_HISTORY", std::nullopt},
                               {"CI", std::nullopt}, {"NO_COLOR", std::nullopt}, {"GITANY_TIMEOUT", std::nullopt},
                               {"GITANY_HTTP_TIMEOUT", std::nullopt}, {"GITANY_HTTP_RETRIES", std::nullopt},
                               {"HTTPS_PROXY", std::nullopt}, {"https_proxy", std::nullopt}, {"ALL_PROXY", std::nullopt},
                               {"all_proxy", std::nullopt}, {"NO_PROXY", std::nullopt}, {"no_proxy", std::nullopt},
                               // a token given on stdin is a vault record here: no case reaches a user's
                               // own keyring, and on Linux not even its bus (tests/e2e/keyring.cpp makes its own)
                               {"GITANY_KEYRING", "off"}, {"DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/gitany-e2e-bus"}};
    for (const std::string_view platform : {"GITHUB", "GITLAB", "GITEE", "GITCODE"}) {
        env.push_back({"GITANY_TOKEN_" + std::string(platform), std::nullopt});
        env.push_back({"GITANY_HOST_" + std::string(platform), std::nullopt});
        for (int n = 2; n <= 3; ++n) env.push_back({"GITANY_TOKEN_" + std::string(platform) + "_" + std::to_string(n), std::nullopt});
    }
    return env;
}

// A case's own config file (0600 where mode bits exist): nothing else of the
// host's configuration reaches the program.
std::vector<env_entry> config_env(const std::filesystem::path& dir) {
    auto env  = clean_env();
    env.push_back({"GITANY_CONFIG", (dir / "config.toml").string()});
    env.push_back({"HOME", dir.string()});
    return env;
}

// One run of the program. Retried only when it did not start: a loaded runner
// can fail before the program does (a shell spawn, a real-time scanner holding
// the exe), and `started` says so. An exit code is the program's own answer
// and stands — a retry on "exit 2 with no output" would hide the next bug
// that looks like one (the CRLF sheets did).
e2e::outcome run(std::initializer_list<std::string> args, std::vector<env_entry> env = clean_env(), std::string input = {}) {
    std::vector<std::string> argv{e2e::program("gitany")};
    argv.insert(argv.end(), args.begin(), args.end());
    auto r = e2e::run({.argv = argv, .env = env, .input = std::move(input)});
    if (!r.started) r = e2e::run({.argv = std::move(argv), .env = std::move(env)});
    return r;
}

e2e::outcome run(const std::vector<std::string>& args, std::vector<env_entry> env = clean_env()) {
    std::vector<std::string> argv{e2e::program("gitany")};
    argv.insert(argv.end(), args.begin(), args.end());
    auto r = e2e::run({.argv = argv, .env = env});
    if (!r.started) r = e2e::run({.argv = std::move(argv), .env = std::move(env)});
    return r;
}

std::string show(const e2e::outcome& r) {
    return std::format("{}\n--- stdout ---\n{}\n--- stderr ---\n{}", r.line, r.out, r.err);
}

std::string everything(const e2e::outcome& r) { return r.out + '\n' + r.err; }

bool mentions(const e2e::outcome& r, std::string_view text) { return everything(r).find(text) != std::string::npos; }

// The one JSON document on stdout, or a discarded value.
nlohmann::json document(const e2e::outcome& r) { return nlohmann::json::parse(r.out, nullptr, false); }

// A file's whole text, the stream closed again before the caller's next run:
// Windows refuses to replace a file a reader still holds open, and a case
// reads the config and then runs a command that rewrites it.
std::string read_file(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The version the package declares (mcpp.toml, `[package] version`): the one
// the program must state. Read from the checkout this test runs in, so the
// test holds no second copy of the number.
std::string manifest_version() {
    auto dir = std::filesystem::current_path();
    for (int depth = 0; depth < 8; ++depth) {
        const auto file = dir / "mcpp.toml";
        std::error_code ec;
        if (std::filesystem::exists(file, ec)) {
            std::ifstream in(file);
            std::string   line;
            bool          in_package = false;
            while (std::getline(in, line)) {
                if (line.starts_with("[")) in_package = line.starts_with("[package]");
                else if (in_package && line.starts_with("version")) {
                    const auto first = line.find('"');
                    const auto last  = line.rfind('"');
                    if (first != std::string::npos && last > first) return line.substr(first + 1, last - first - 1);
                }
            }
            return {};
        }
        dir = dir.parent_path();
    }
    return {};
}

// The version is a date — the day of the release and its number that day, the
// way mcpp numbers its releases (2026.12.2.1; a component is never zero-padded).
bool is_date_version(std::string_view v) {
    std::vector<std::pair<std::size_t, bool>> groups; // a component's length, and whether it is all digits
    std::size_t length = 0;
    bool        digits = true;
    for (const char c : v) {
        if (c == '.') {
            groups.emplace_back(length, digits);
            length = 0;
            digits = true;
        } else {
            ++length;
            digits = digits && c >= '0' && c <= '9';
        }
    }
    groups.emplace_back(length, digits);
    const auto ok = [](const auto& group, std::size_t at_most) { return group.second && group.first >= 1 && group.first <= at_most; };
    return (groups.size() == 3 || groups.size() == 4) && ok(groups[0], 4) && groups[0].first == 4 && ok(groups[1], 2) &&
           ok(groups[2], 2) && (groups.size() == 3 || ok(groups[3], 3));
}

// An gitany.v1 envelope's fixed shape.
bool is_envelope(const nlohmann::json& j) {
    if (!j.is_object()) return false;
    for (std::string_view key : {"schema", "run", "ok", "data", "error", "meta"})
        if (!j.contains(key)) return false;
    return j["schema"] == "gitany.v1" && j["run"].get<std::string>().starts_with('r') && j["ok"].is_boolean() &&
           j["meta"].is_object() && (j["error"].is_null() || j["error"].is_object());
}

const std::string token = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"; // 32 chars: credential-shaped

} // namespace

E2E cli{"cli", [] {
    "version: the program states the version the manifest declares"_test = [] {
        const auto declared = manifest_version();
        expect(fatal(is_date_version(declared))) << "mcpp.toml's [package] version is not a date: '" << declared << "'";
        const auto plain = run({"version"});
        expect(fatal(e2e::succeeded(plain))) << show(plain);
        expect(eq(plain.out, declared + "\n")) << show(plain);
        expect(eq(document(run({"version", "--json"}))["data"]["version"], declared)) << "version --json";
    };

    "help exits 0, names every command, and lists two sections by name"_test = [] {
        auto r = run({"--help"});
        expect(fatal(e2e::succeeded(r))) << show(r);
        for (std::string_view word : {"USAGE", "auth", "repo", "release", "asset", "self", "api", "schema", "--output-format", "--jq", "-R"})
            expect(mentions(r, word)) << word;
        // two sections, no second level; then the lines to copy and where to read on
        std::size_t at = 0;
        for (std::string_view heading : {"SUBCOMMANDS:", "SELF MANAGEMENT:", "EXAMPLES:", "LEARN MORE:"}) {
            const auto found = r.out.find(heading, at);
            expect(fatal(found != std::string::npos)) << std::format("{} after the one before it", heading) << show(r);
            at = found + 1;
        }
        const auto commands = r.out.substr(r.out.find("SUBCOMMANDS:"));
        expect(commands.find("\n    api ") < commands.find("\n    asset ") && commands.find("\n    asset ") < commands.find("\n    auth "))
            << "by name inside the section" << show(r);
        expect(commands.find("workflow") < commands.find("SELF MANAGEMENT:")) << "the self section comes after the commands";
        for (std::string_view hidden : {"alias", "completion", "history", "version"})
            expect(commands.find(std::format("    {} ", hidden)) == std::string::npos) << hidden << " is a hidden root alias" << show(r);
    };

    "no subcommand is a usage error that lists the two sections"_test = [] {
        auto r = run({});
        expect(e2e::exited(r, 2));
        expect(mentions(r, "a subcommand is required"));
        expect(mentions(r, "SUBCOMMANDS:") && mentions(r, "SELF MANAGEMENT:"));
        expect(r.err.find("api, asset, auth") < r.err.find("self")) << show(r) << "the sections in the help's order";
    };

    "a bare command names its own verbs; a word that is not one of them is named"_test = [] {
        const struct Case { std::vector<std::string> args; std::string_view says; bool roots_list; } cases[]{
            {{"issue"}, "issue needs one of its verbs: list, get, create", true},
            {{"auth"}, "auth needs one of its verbs: list, add, test", true},
            {{"issue", "view", "743"}, "'view' is not a verb of issue: its verbs are list, get", false},
            {{"auth", "nud"}, "'nud' is not a verb of auth", false},
        };
        for (const auto& c : cases) {
            auto r = run(c.args);
            expect(fatal(e2e::exited(r, 2))) << show(r);
            expect(mentions(r, c.says)) << show(r);
            if (c.roots_list) expect(!mentions(r, "a subcommand is required")) << show(r) << "the root's commands are not the answer to a bare command";
        }
    };

    "a required positional that is missing is a usage error, before any account"_test = [] {
        auto r = run({"release", "create", "-R", "github.com/o/r", "--dry-run"});
        expect(e2e::exited(r, 2)) << show(r);
        expect(mentions(r, "required argument 'tag' missing"));
    };

    "a required option that is missing is a usage error naming it, before any request"_test = [] {
        const struct Case { std::vector<std::string> args; std::string_view says; } cases[]{
            {{"pr", "create", "-R", "github.com/o/r", "--dry-run"}, "required option --title missing"},
            {{"pr", "create", "-R", "github.com/o/r", "--dry-run", "--title", "t"}, "required option --head missing"},
            {{"pr", "create", "-R", "github.com/o/r", "--dry-run", "--title", "t", "--head", "h"}, "required option --base missing"},
            {{"commit", "compare", "-R", "github.com/o/r", "--dry-run"}, "required option --base missing"},
            {{"asset", "list", "-R", "github.com/o/r", "--dry-run"}, "required option --tag missing"},
            {{"asset", "verify", "-R", "github.com/o/r", "--tag", "v1", "--dry-run"}, "required option --manifest missing"},
            {{"asset", "upload", "-R", "github.com/o/r", "--tag", "v1", "--dry-run"}, "required argument 'file' missing"},
        };
        for (const auto& c : cases) {
            auto r = run(c.args);
            expect(e2e::exited(r, 2)) << show(r);
            expect(mentions(r, c.says)) << show(r);
        }
    };

    "a number flag that is not a number, or a state word that is not one, is a usage error"_test = [] {
        for (const std::vector<std::string> args : {std::vector<std::string>{"tag", "list", "-R", "github.com/o/r", "--dry-run", "--limit", "many"},
                                                    std::vector<std::string>{"tag", "list", "-R", "github.com/o/r", "--dry-run", "--page", "-1"},
                                                    std::vector<std::string>{"pr", "list", "-R", "github.com/o/r", "--dry-run", "--state", "pending"},
                                                    std::vector<std::string>{"tag", "list", "-R", "github.com/o/r", "--dry-run", "--fields", "nosuch"}}) {
            auto r = run(args);
            expect(e2e::exited(r, 2)) << show(r);
            expect(eq(r.out.empty(), true)) << "nothing ran: " << r.out;
        }
        expect(mentions(run({"tag", "list", "-R", "github.com/o/r", "--dry-run", "--limit", "many"}), "--limit takes a number, not 'many'"));
        expect(mentions(run({"tag", "list", "-R", "github.com/o/r", "--dry-run", "--fields", "nosuch"}), "unknown field 'nosuch' for a ref"));
    };

    "a token on argv is refused before anything runs, and is not echoed"_test = [] {
        auto r = run({"--token", token, "release", "list", "-R", "github.com/o/r", "--dry-run"});
        expect(e2e::exited(r, 2));
        expect(mentions(r, "--token refused"));
        expect(eq(mentions(r, token), false));
    };

    "without an account the remedy prints and the status is a usage error; --dry-run needs the platform, not the credential"_test = [] {
        auto r = run({"release", "list", "-R", "github.com/o/r"});
        expect(e2e::exited(r, 2));
        expect(mentions(r, "no accounts configured"));
        expect(mentions(r, "GITANY_TOKEN"));
        auto d = run({"release", "list", "-R", "github.com/o/r", "--dry-run"});
        expect(fatal(e2e::succeeded(d))) << show(d);
        expect(mentions(d, "GET https://api.github.com/repos/o/r/releases")) << show(d);
        expect(mentions(d, "Authorization")) << "the header's name, never a value";
        expect(eq(mentions(d, "Bearer "), false));
        expect(mentions(run({"release", "create", "v1", "-R", "gitlab.com/o/r", "--dry-run"}), "PRIVATE-TOKEN"));
        expect(mentions(run({"tag", "create", "v1", "-R", "o/r", "--ref", "main", "--platform", "gitee", "--dry-run"}), "https://gitee.com/api/v5/repos/o/r"));
        expect(e2e::exited(run({"tag", "create", "v1", "-R", "o/r", "--platform", "gitee", "--dry-run"}), 2)) << "a create at nothing is refused: --ref is required";
        auto none = run({"release", "list", "-R", "o/r", "--dry-run"});
        expect(e2e::exited(none, 2)) << "no host, no --platform: no platform to show";
        expect(mentions(none, "does not say which platform"));
    };

    "--dry-run answers one gitany.v1 envelope whose data is the request, and the human line the same"_test = [] {
        auto r = run({"issue", "create", "-R", "github.com/o/r", "--title", "t", "--dry-run", "--json"});
        expect(fatal(e2e::succeeded(r))) << show(r);
        const auto j = document(r);
        expect(fatal(is_envelope(j))) << r.out;
        expect(eq(j["meta"]["dry_run"], true));
        expect(eq(j["meta"]["command"], "issue.create"));
        expect(eq(j["meta"]["platform"], "github"));
        expect(eq(j["meta"]["account"], "")) << "no account was involved";
        expect(eq(j["data"].size(), std::size_t{1}));
        expect(eq(j["data"][0]["method"], "POST"));
        expect(eq(j["data"][0]["url"], "https://api.github.com/repos/o/r/issues"));
        expect(eq(j["data"][0]["body_bytes"] > 0, true));
        bool has_auth = false;
        for (const auto& h : j["data"][0]["header_names"]) has_auth = has_auth || h == "Authorization";
        expect(eq(has_auth, true));
        expect(eq(mentions(r, token), false));
        auto human = run({"issue", "create", "-R", "github.com/o/r", "--title", "t", "--dry-run"});
        expect(mentions(human, "POST https://api.github.com/repos/o/r/issues"));
        expect(mentions(human, "bytes"));
    };

    "an unknown platform is a config error, not a crash"_test = [] {
        auto env = clean_env();
        env.push_back({"GITANY_TOKEN", token});
        env.push_back({"GITANY_PLATFORM", "nosuchplatform"});
        auto r = run({"auth", "list"}, env);
        expect(fatal(e2e::succeeded(r))) << show(r) << "the listing still runs: it is how the account is seen";
        expect(mentions(r, "unknown platform 'nosuchplatform'")) << show(r);
        expect(eq(r.out.find("nosuchplatform") != std::string::npos, false)) << "and never lists it: " << r.out;
        auto test = run({"auth", "test"}, env);
        expect(e2e::exited(test, 2)) << show(test) << "nothing is sent for a platform that does not exist";
        expect(eq(mentions(r, token), false));
    };

    "platforms states the capability table: every header form verified, gitcode without release delete"_test = [] {
        auto r = run({"platforms"});
        expect(fatal(e2e::succeeded(r))) << show(r);
        std::istringstream lines(r.out);
        std::string        line;
        bool               saw_gitcode = false, saw_gitee = false;
        while (std::getline(lines, line)) {
            if (line.starts_with("gitcode")) {
                saw_gitcode = true;
                expect(eq(line.find("release.delete") != std::string::npos, false)) << line;
                expect(eq(line.find("tag.list") != std::string::npos, true)) << line;
            }
            if (line.starts_with("gitee")) {
                saw_gitee = true;
                expect(line.find("header auth: verified") != std::string::npos) << line; // measured 2026-12-03: Authorization: token -> 200 on /user
            }
        }
        expect(eq(saw_gitcode && saw_gitee, true));
        expect(mentions(r, "UNVERIFIED") == false) << r.out;
        auto j = document(run({"platforms", "--json"}));
        expect(fatal(is_envelope(j))) << "backends --json";
        expect(eq(j["data"].size(), std::size_t{4}));
        expect(eq(j["data"][0]["id"], "github"));
    };

    "auth add, list and use round-trip through GITANY_CONFIG, and the token is never listed"_test = [] {
        const auto dir = e2e::tree({{"placeholder", ""}});
        auto        env = config_env(dir);
        auto added = run({"auth", "add", "mirror", "--platform", "gitcode", "--token-env", "GITCODE_TOKEN"}, env);
        expect(fatal(e2e::succeeded(added))) << show(added);
        expect(mentions(added, "added account 'mirror'")) << show(added);
        // where the token goes is said, in the header's name (design §8.4)
        expect(mentions(added, "the token goes to https://api.gitcode.com/ with header 'Authorization'")) << show(added);
        auto piped = e2e::run({.argv = {e2e::program("gitany"), "auth", "add", "gh", "--platform", "github", "--token-stdin"},
                               .env = env,
                               .input = token + "\n"});
        expect(fatal(e2e::succeeded(piped))) << show(piped);
        expect(mentions(piped, "the token as a vault record (***AAAA)")) << show(piped);
        // the token from stdin is a vault record on disk (design §6.4): not its bytes, not its prefix
        const auto on_disk = read_file(dir / "config.toml");
        expect(eq(on_disk.find(token), std::string::npos)) << "the config file has the token's bytes";
        expect(on_disk.find("ga1.") != std::string::npos) << "a vault record is there";
        expect(std::filesystem::exists(dir / "key")) << "the install key beside the config";
        auto used = run({"auth", "use", "gh"}, env);
        expect(fatal(e2e::succeeded(used))) << show(used);
        auto list = run({"auth", "list"}, env);
        expect(fatal(e2e::succeeded(list))) << show(list);
        expect(mentions(list, "gh\tconfig\tgithub\tgithub.com\t-\ttrue\tga1")) << show(list);
        expect(mentions(list, "ga1 ***AAAA")) << "the last four, for a person to tell tokens apart" << show(list);
        expect(mentions(list, "mirror\tconfig\tgitcode\tgitcode.com\t-\tfalse\tenv")) << show(list);
        expect(eq(mentions(list, token), false)) << "the token is on disk, never in a listing";
        auto as_json = run({"auth", "list", "--json"}, env);
        expect(fatal(e2e::succeeded(as_json))) << show(as_json);
        const auto doc      = document(as_json);
        const auto accounts = doc["data"];
        expect(fatal(is_envelope(doc) && accounts.is_array() && accounts.size() == 2)) << as_json.out;
        const nlohmann::json* gh = nullptr;
        for (const auto& a : accounts)
            if (a["name"] == "gh") gh = &a;
        expect(fatal(gh != nullptr)) << as_json.out;
        expect(eq((*gh)["default"].get<bool>(), true));
        expect(eq((*gh)["source"], std::string("config")));
        expect(eq((*gh)["token"], std::string("ga1"))) << "the storage form, never the token";
        expect(eq(gh->contains("token_hint"), false)) << "the envelope states the storage form, never a hint";
        expect(eq((*gh)["host"], "github.com")) << "the effective host: the platform's own";
        expect(eq(doc["meta"]["command"], "auth.list"));
        auto again = run({"auth", "add", "gh", "--platform", "github", "--token-env", "X"}, env);
        expect(fatal(e2e::exited(again, 2))) << show(again);
        expect(mentions(again, "account 'gh' exists")) << show(again);
        // rename and remove keep the file readable
        auto renamed = run({"auth", "rename", "gh", "gh2"}, env);
        expect(fatal(e2e::succeeded(renamed))) << show(renamed);
        expect(mentions(run({"auth", "list"}, env), "gh2\tconfig\tgithub"));
        auto removed = run({"auth", "remove", "mirror", "--yes"}, env);
        expect(fatal(e2e::succeeded(removed))) << show(removed);
        expect(eq(mentions(run({"auth", "list"}, env), "mirror"), false));
    };

    "auth add needs a backend and a token source, and the token source is never an argument"_test = [] {
        const auto dir = e2e::tree({{"placeholder", ""}});
        auto        env = config_env(dir);
        auto no_source = run({"auth", "add", "a", "--platform", "gitcode"}, env);
        expect(e2e::exited(no_source, 2));
        expect(mentions(no_source, "no token source"));
        auto no_backend = run({"auth", "add", "a", "--token-env", "X"}, env);
        expect(e2e::exited(no_backend, 2)) << show(no_backend);
        expect(mentions(no_backend, "--platform"));
        auto bad_backend = run({"auth", "add", "a", "--platform", "nosuch", "--token-env", "X"}, env);
        expect(e2e::exited(bad_backend, 2));
        expect(mentions(bad_backend, "unknown platform 'nosuch'"));
    };

    "env accounts: one per platform, scoped to GITANY_HOST_<PLATFORM>, listed and picked per platform"_test = [] {
        const auto dir = e2e::tree({{"placeholder", ""}});
        auto        env = config_env(dir);
        env.push_back({"GITANY_TOKEN_GITHUB", token});
        env.push_back({"GITANY_TOKEN_GITLAB", "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB"});
        env.push_back({"GITANY_HOST_GITLAB", "https://127.0.0.1:1"});
        auto list = run({"auth", "list"}, env);
        expect(fatal(e2e::succeeded(list))) << show(list);
        expect(mentions(list, "env:github\tenv\tgithub\tgithub.com\t-\ttrue\tenv")) << show(list);
        expect(mentions(list, "env:gitlab\tenv\tgitlab\thttps://127.0.0.1:1\t-\ttrue\tenv")) << show(list);
        expect(eq(mentions(list, token), false));
        // the github account plans github's request; the gitlab one's API is where its host says
        expect(mentions(run({"release", "list", "-R", "github.com/o/r", "--dry-run"}, env), "https://api.github.com/repos/o/r/releases"));
        expect(mentions(run({"release", "list", "-R", "gitlab.com/o/r", "--dry-run"}, env), "https://127.0.0.1:1/api/v4/projects/o%2Fr/releases"));
        expect(mentions(run({"release", "list", "-R", "gitee.com/o/r", "--dry-run"}, env), "https://gitee.com/api/v5/repos/o/r/releases"))
            << "gitee has no account: the dry run shows its platform's own request";
        // an account of another platform is refused by name
        auto wrong = run({"release", "list", "-R", "github.com/o/r", "--account", "env:gitlab"}, env);
        expect(e2e::exited(wrong, 2)) << show(wrong);
        expect(mentions(wrong, "is for gitlab")) << show(wrong);
    };

    "a token on argv, acknowledged outside CI, is the account's token"_test = [] {
        auto env = clean_env();
        env.push_back({"CI", std::nullopt});
        auto r = run({"--token", token, "--i-know-argv-is-visible", "auth", "list"}, env);
        expect(fatal(e2e::succeeded(r))) << show(r);
        expect(mentions(r, "env\tenv\tgitcode")) << "the argv token is the env account";
        expect(eq(mentions(r, token), false));
    };

    "a token on argv is refused in CI even when acknowledged, and --debug-tokens is refused in CI"_test = [] {
        auto env = clean_env();
        env.push_back({"CI", "true"});
        auto r = run({"--token", token, "--i-know-argv-is-visible", "auth", "list"}, env);
        expect(e2e::exited(r, 2));
        expect(mentions(r, "refused in CI"));
        expect(eq(mentions(r, token), false));
        auto d = run({"--debug-tokens", "auth", "list"}, env);
        expect(e2e::exited(d, 2));
        expect(mentions(d, "--debug-tokens refused in CI"));
    };

    "CI is CI when the variable is set to nothing, and --ci says it by hand"_test = [] {
        // CI= (empty) was read as "not CI": the variable is what a runner sets
        auto empty_env = clean_env(); // every variable stated: nothing of the host's reaches the child (CI included)
        empty_env.push_back({"CI", ""});
        auto empty = run({"--debug-tokens", "auth", "list"}, empty_env);
        expect(fatal(e2e::exited(empty, 2))) << show(empty);
        expect(mentions(empty, "--debug-tokens refused in CI")) << show(empty);
        auto by_hand = run({"--debug-tokens", "auth", "list", "--ci"});
        expect(fatal(e2e::exited(by_hand, 2))) << show(by_hand);
        expect(mentions(by_hand, "refused in CI")) << show(by_hand);
        // TLS verification off is the other degradation a runner refuses
        auto off_env = clean_env();
        off_env.push_back({"GITANY_TLS_VERIFY", "0"});
        off_env.push_back({"CI", ""});
        auto off = run({"auth", "list"}, off_env);
        expect(fatal(e2e::exited(off, 2))) << show(off);
        expect(mentions(off, "GITANY_TLS_VERIFY=0 refused in CI")) << show(off);
        auto local_env = clean_env();
        local_env.push_back({"GITANY_TLS_VERIFY", "0"});
        auto local = run({"auth", "list"}, local_env);
        expect(fatal(e2e::succeeded(local))) << show(local);
        expect(mentions(local, "certificate verification is OFF")) << "locally it is a said degradation";
        // the unverified-header downgrade is the third: by the variable or by --ci
        auto qa = run({"auth", "list", "--allow-query-auth", "--ci"});
        expect(fatal(e2e::exited(qa, 2))) << show(qa);
        expect(mentions(qa, "--allow-query-auth refused in CI")) << show(qa);
        auto qa_env = clean_env();
        qa_env.push_back({"CI", ""});
        auto qa2 = run({"auth", "list", "--allow-query-auth"}, qa_env);
        expect(fatal(e2e::exited(qa2, 2))) << show(qa2);
        expect(mentions(qa2, "--allow-query-auth refused in CI")) << show(qa2);
        // --dry-run on a command that rehearses nothing is refused by name; auth test
        // --all --dry-run sent its requests
        auto dr = run({"auth", "test", "--dry-run"});
        expect(fatal(e2e::exited(dr, 2))) << show(dr);
        expect(mentions(dr, "--dry-run")) << show(dr);
        auto dr2 = run({"config", "get", "output.format", "--dry-run"});
        expect(fatal(e2e::exited(dr2, 2))) << show(dr2);
        expect(mentions(dr2, "nothing ran")) << show(dr2);
    };

    "--json answers a failure as one gitany.v1 envelope: kind, exit, remedy, the command"_test = [] {
        auto r = run({"release", "list", "-R", "github.com/o/r", "--json"});
        expect(e2e::exited(r, 2));
        const auto j = document(r);
        expect(fatal(is_envelope(j))) << r.out;
        expect(eq(j["ok"], false));
        expect(eq(j["data"], nlohmann::json(nullptr)));
        expect(eq(j["error"]["kind"], "config"));
        expect(eq(j["error"]["exit"], 2));
        expect(eq(j["error"]["http"], 0));
        expect(eq(j["error"]["message"], "no accounts configured"));
        expect(eq(j["error"]["remedy"].get<std::string>().find("GITANY_TOKEN") != std::string::npos, true));
        expect(eq(j["meta"]["command"], "release.list"));
        expect(eq(j["meta"]["redactions"], nlohmann::json::array()));
        // the usage class: a missing option, before anything
        auto u = document(run({"pr", "create", "-R", "github.com/o/r", "--json"}));
        expect(fatal(is_envelope(u))) << "pr create --json";
        expect(eq(u["error"]["kind"], "usage"));
        expect(eq(u["error"]["exit"], 2));
        expect(eq(u["error"]["message"], "required option --title missing"));
    };

    "--output-format: ndjson ends with one end record; raw is for the byte streams only; an unknown word is refused"_test = [] {
        auto nd = run({"version", "--output-format", "ndjson"});
        expect(fatal(e2e::succeeded(nd))) << show(nd);
        expect(eq(std::ranges::count(nd.out, '\n'), 1)) << show(nd) << "one end record";
        const auto end = document(nd);
        expect(eq(end["type"], "end"));
        expect(eq(end["ok"], true));
        expect(eq(end["meta"]["command"], "version"));
        auto raw = run({"version", "--output-format", "raw"});
        expect(e2e::exited(raw, 2)) << show(raw);
        expect(mentions(raw, "raw is the platform's own bytes"));
        auto yaml = run({"version", "--output-format", "yaml"});
        expect(e2e::exited(yaml, 2));
        expect(mentions(yaml, "unknown output format 'yaml'") || mentions(yaml, "takes one of"));
        expect(is_date_version(document(run({"version", "--json"}))["data"]["version"].get<std::string>()));
        expect(eq(document(run({"version", "--output-format", "json", "--compact"}))["data"]["schema"], "gitany.v1"));
    };

    "--jq: the envelope is its input; without a document format it is a usage error; a bad expression names the column"_test = [] {
        expect(eq(run({"platforms", "--json", "--jq", ".data[0].id"}).out, "github\n"));
        expect(eq(run({"platforms", "--json", "--jq", "[.data[].id] | length"}).out, "4\n"));
        expect(eq(run({"platforms", "--json", "--jq", ".data[] | select(.id == \"gitcode\") | .auth_header"}).out.empty(), false));
        auto human = run({"platforms", "--jq", ".data"});
        expect(e2e::exited(human, 2)) << show(human);
        expect(mentions(human, "needs --output-format json or ndjson"));
        auto bad = run({"platforms", "--json", "--jq", "def f: 1; ."});
        expect(e2e::exited(bad, 2)) << show(bad);
        expect(mentions(bad, "column 1"));
        const auto j = document(bad);
        expect(fatal(is_envelope(j))) << bad.out;
        expect(eq(j["error"]["kind"], "usage"));
        expect(eq(j["ok"], false));
        // a run-time failure is an error envelope too
        const auto rt = document(run({"platforms", "--json", "--jq", ".data[0].id | .[0] | .x"}));
        expect(fatal(is_envelope(rt))) << "runtime failure";
        expect(eq(rt["ok"], false));
        // ndjson: the expression filters the records; the end record stays
        auto nd = run({"platforms", "--output-format", "ndjson", "--jq", ".id"});
        expect(fatal(e2e::succeeded(nd))) << show(nd);
        expect(eq(document(nd)["type"], "end")) << show(nd);
    };

    "alias: set, list, use, chain and remove; '!' and a command's name are refused; a cycle is refused"_test = [] {
        const auto dir = e2e::tree({{"placeholder", ""}});
        auto        env = config_env(dir);
        auto set = run({"alias", "set", "rl", "release list -R github.com/o/r --limit 5"}, env);
        expect(fatal(e2e::succeeded(set))) << show(set);
        expect(mentions(set, "rl = release list -R github.com/o/r --limit 5")) << show(set);
        expect(fatal(e2e::succeeded(run({"alias", "set", "v", "version --json"}, env))));
        expect(fatal(e2e::succeeded(run({"alias", "set", "vv", "v"}, env))));
        auto list = run({"alias", "list"}, env);
        expect(fatal(e2e::succeeded(list))) << show(list);
        expect(mentions(list, "rl\trelease list -R github.com/o/r --limit 5")) << show(list);
        // the alias runs as its arguments; the arguments after it still apply
        auto used = run({"rl", "--dry-run", "--json", "--jq", ".meta.command"}, env);
        expect(fatal(e2e::succeeded(used))) << show(used);
        expect(eq(used.out, "release.list\n")) << show(used);
        const auto declared = manifest_version();
        expect(fatal(!declared.empty())) << "mcpp.toml's [package] version was not read";
        expect(eq(run({"v", "--jq", ".data.version"}, env).out, declared + "\n"));
        expect(eq(document(run({"vv"}, env))["data"]["version"], declared)) << "a chain of aliases";
        auto shell = run({"alias", "set", "sh", "!ls"}, env);
        expect(e2e::exited(shell, 2)) << show(shell);
        expect(mentions(shell, "never a shell") || mentions(shell, "'!' (a shell command) is refused")) << show(shell);
        auto builtin = run({"alias", "set", "release", "x"}, env);
        expect(e2e::exited(builtin, 2)) << show(builtin);
        expect(mentions(builtin, "does not shadow")) << show(builtin);
        expect(fatal(e2e::succeeded(run({"alias", "set", "loop", "loop"}, env))));
        auto cycle = run({"loop"}, env);
        expect(e2e::exited(cycle, 2)) << show(cycle);
        expect(mentions(cycle, "expands to itself")) << show(cycle);
        auto removed = run({"alias", "remove", "vv"}, env);
        expect(fatal(e2e::succeeded(removed))) << show(removed);
        expect(e2e::exited(run({"alias", "remove", "vv"}, env), 2));
        expect(mentions(run({"alias", "remove", "vv"}, env), "no alias named 'vv'"));
        const auto j = document(run({"alias", "list", "--json"}, env));
        expect(fatal(is_envelope(j))) << "alias list --json";
        expect(eq(j["data"]["fields"].size(), std::size_t{3})) << j.dump();
    };

    "config get/set/list: a setting written is the default next time; a bad value is refused"_test = [] {
        const auto dir = e2e::tree({{"placeholder", ""}});
        auto        env = config_env(dir);
        auto list = run({"config", "list"}, env);
        expect(fatal(e2e::succeeded(list))) << show(list);
        // a value the file does not state is the built-in default, and says so (gitany#20, G5)
        expect(mentions(list, "output.format\thuman\tdefault")) << show(list);
        expect(mentions(list, "defaults.limit\t30\tdefault")) << show(list);
        expect(mentions(list, "http.timeout\t30\tdefault")) << show(list);
        // every [http] and [defaults] number has an environment name (gitany#20, G1)
        auto with_env = env;
        with_env.push_back({"GITANY_HTTP_TIMEOUT", "7"});
        with_env.push_back({"GITANY_TIMEOUT", "90"});
        auto from_env = run({"config", "list"}, with_env);
        expect(mentions(from_env, "http.timeout\t7\tenvironment")) << show(from_env);
        expect(mentions(from_env, "defaults.timeout\t90\tenvironment")) << show(from_env);
        auto get = run({"config", "get", "output.format"}, env);
        expect(fatal(e2e::succeeded(get))) << show(get);
        expect(eq(get.out, "human\n")) << show(get);
        auto set = run({"config", "set", "output.format", "json"}, env);
        expect(fatal(e2e::succeeded(set))) << show(set);
        expect(is_envelope(document(run({"version"}, env)))) << "json is now the default";
        expect(eq(document(run({"config", "get", "output.format"}, env))["data"]["value"], "json"));
        expect(fatal(e2e::succeeded(run({"config", "set", "defaults.limit", "7"}, env))));
        expect(mentions(run({"config", "get", "defaults.limit"}, env), "7"));
        expect(mentions(run({"config", "list", "--output-format", "human"}, env), "defaults.limit\t7\tconfig")) << "a stated value is the config's";
        expect(fatal(e2e::succeeded(run({"config", "set", "http.tls_verify", "false"}, env))));
        expect(mentions(run({"config", "get", "http.tls_verify"}, env), "false"));
        expect(mentions(run({"config", "list"}, env), "degraded: TLS certificate verification is OFF"));
        auto bad = run({"config", "set", "defaults.limit", "ten"}, env);
        expect(e2e::exited(bad, 2)) << show(bad);
        expect(mentions(bad, "'ten' is not an integer"));
        auto bad_enum = run({"config", "set", "output.format", "yaml"}, env);
        expect(e2e::exited(bad_enum, 2));
        expect(mentions(bad_enum, "not one of"));
        auto unknown = run({"config", "set", "pool.x", "1"}, env);
        expect(e2e::exited(unknown, 2));
        expect(mentions(unknown, "unknown key 'pool.x'"));
        // the file says what was written, as typed values
        const auto on_disk = read_file(dir / "config.toml");
        expect(on_disk.find("format = 'json'") != std::string::npos || on_disk.find("format = \"json\"") != std::string::npos)
            << on_disk;
        expect(on_disk.find("limit = 7") != std::string::npos) << on_disk;
        expect(on_disk.find("tls_verify = false") != std::string::npos) << on_disk;
    };

    "schema: the command tree as data, and a command's output schema"_test = [] {
        auto tree = document(run({"schema", "--json"}));
        expect(fatal(is_envelope(tree))) << "schema --json";
        expect(eq(tree["meta"]["command"], "schema"));
        expect(is_date_version(tree["data"]["gitany"].get<std::string>()));
        expect(eq(tree["data"]["tree"]["name"], "gitany"));
        bool has_release = false;
        for (const auto& sub : tree["data"]["tree"]["subcommands"])
            has_release = has_release || sub["name"] == "release";
        expect(eq(has_release, true));
        auto release = document(run({"schema", "release.list", "--json"}));
        expect(fatal(is_envelope(release))) << "schema release.list --json";
        const auto& schema = release["data"];
        expect(eq(schema["properties"]["data"]["items"]["properties"]["tag"]["type"], "string"))
            << schema.dump();
        expect(eq(schema["properties"]["schema"]["const"], "gitany.v1")) << schema.dump();
        expect(eq(schema["properties"]["error"]["properties"]["exit"]["enum"][0], 1)) << schema.dump();
        auto human = run({"schema", "release.list"});
        expect(fatal(e2e::succeeded(human))) << show(human);
        expect(mentions(human, "tag"));
        expect(mentions(human, "published_at"));
        auto commands = run({"schema"});
        expect(fatal(e2e::succeeded(commands))) << show(commands);
        expect(mentions(commands, "--yes") && mentions(commands, "--dry-run"));
    };

    "a destructive verb off a terminal needs --yes; with it, a platform that does not answer is exit 5"_test = [] {
        auto env = clean_env();
        env.push_back({"GITANY_TOKEN_GITHUB", token});
        env.push_back({"GITANY_HOST_GITHUB", "https://127.0.0.1:1"});
        auto refused = run({"repo", "delete", "-R", "github.com/o/r"}, env);
        expect(e2e::exited(refused, 2)) << show(refused);
        expect(mentions(refused, "destructive and stdin is not a terminal")) << show(refused);
        expect(mentions(refused, "pass --yes")) << show(refused);
        auto dry = run({"repo", "delete", "-R", "github.com/o/r", "--dry-run"}, env);
        expect(fatal(e2e::succeeded(dry))) << show(dry) << "--dry-run asks nothing";
        expect(mentions(dry, "DELETE https://api.github.com/repos/o/r") || mentions(dry, "DELETE https://127.0.0.1:1/api/v3/repos/o/r"))
            << show(dry);
        auto yes = run({"repo", "delete", "-R", "github.com/o/r", "--yes", "--json"}, env);
        expect(e2e::exited(yes, 5)) << show(yes);
        const auto j = document(yes);
        expect(fatal(is_envelope(j))) << yes.out;
        expect(eq(j["error"]["kind"], "remote"));
        expect(eq(j["error"]["http"], 0));
        expect(eq(mentions(yes, token), false));
        auto test = run({"auth", "test", "--json"}, env);
        expect(e2e::exited(test, 5)) << show(test) << "a silent host is remote, never auth";
        expect(eq(document(test)["error"]["kind"], "remote"));
    };

    "a --jq that fails at run time never covers the command's own failure"_test = [] {
        auto env = clean_env();
        env.push_back({"GITANY_TOKEN_GITHUB", token});
        env.push_back({"GITANY_HOST_GITHUB", "https://127.0.0.1:1"});
        // `.meta | keys | .[0]` is a string; indexing it is a run-time error
        auto r = run({"release", "get", "v1", "-R", "github.com/o/r", "--json", "--jq", ".meta | keys | .[0].foo"}, env);
        expect(fatal(e2e::exited(r, 5))) << show(r) << "remote stays 5 (it was 2)";
        expect(mentions(r, "gitany: --jq:")) << show(r);
        expect(fatal(is_envelope(document(r)))) << r.out;
        expect(eq(document(r)["error"]["kind"], "remote"));
        // on a command that succeeded, the --jq failure is the command's
        auto ok = run({"version", "--json", "--jq", ".meta | keys | .[0].foo"});
        expect(fatal(e2e::exited(ok, 2))) << show(ok);
        expect(fatal(is_envelope(document(ok)))) << ok.out;
    };

    "platforms remove takes an id, never a path; a bare noun answers its own sheet; api -X names a method; a byte stream is one document"_test = [] {
        // ../config reached the config file and --yes removed it
        const auto dir = e2e::tree({{"config.toml", ""}});
        auto       env  = config_env(dir);
        std::error_code ec;
        std::filesystem::permissions(dir / "config.toml", std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                     std::filesystem::perm_options::replace, ec); // the config's 0600 rule, or the run stops there
        auto       refused = run({"platforms", "remove", "../config", "--yes"}, env);
        expect(fatal(e2e::exited(refused, 2))) << show(refused);
        expect(mentions(refused, "not a platform id")) << show(refused);
        expect(fatal(std::filesystem::exists(dir / "config.toml"))) << "the config file is where it was";
        // a bare noun's --agent-skill-doc is that noun's sheet, not the root's
        auto sheet = run({"release", "--agent-skill-doc"});
        expect(fatal(e2e::succeeded(sheet))) << show(sheet);
        expect(fatal(sheet.out.starts_with("# release"))) << sheet.out.substr(0, 80);
        // -X names a method; another word is refused before any request
        auto bad = run({"api", "user", "-X", "FETCH", "--platform", "github"});
        expect(fatal(e2e::exited(bad, 2))) << show(bad);
        expect(mentions(bad, "FETCH")) << show(bad);
        // the token is the whole answer, whatever format was asked
        auto token_env = clean_env();
        token_env.push_back({"GITANY_TOKEN_GITHUB", token});
        auto tok = run({"auth", "token", "--account", "env:github", "--show-token", "--json"}, token_env);
        expect(fatal(e2e::succeeded(tok))) << show(tok);
        expect(eq(tok.out, token + "\n")) << show(tok);
        auto filtered = run({"auth", "token", "--account", "env:github", "--show-token", "--json", "--jq", ".x"}, token_env);
        expect(fatal(e2e::exited(filtered, 2))) << show(filtered) << "--jq needs a document";
        expect(mentions(filtered, "token is not one")) << show(filtered);
    };

    "without GITANY_CONFIG the home is ~/.gitany under HOME — not XDG — and GITANY_HOME moves the whole directory"_test = [] {
        const auto dir = e2e::tree({{"placeholder", ""}});
        auto        env = clean_env();
        env.push_back({"HOME", dir.string()});
        env.push_back({"XDG_CONFIG_HOME", (dir / "xdg").string()});
        auto added = run({"auth", "add", "gh", "--platform", "github", "--token-env", "GH_TOKEN"}, env);
        expect(fatal(e2e::succeeded(added))) << show(added);
        expect(eq(std::filesystem::exists(dir / ".gitany" / "config.toml"), true)) << "config under ~/.gitany";
        expect(eq(std::filesystem::exists(dir / "xdg"), false)) << "XDG_CONFIG_HOME is not read any more";
        env.push_back({"GITANY_HOME", (dir / "elsewhere").string()});
        auto listed = run({"auth", "list"}, env);
        expect(fatal(e2e::succeeded(listed))) << show(listed);
        expect(eq(listed.out.find("gh") == std::string::npos, true)) << "GITANY_HOME moves the whole directory";
        expect(eq(std::filesystem::exists(dir / "elsewhere"), false)) << "a read creates nothing";
    };

    "a legacy plaintext config migrates to vault records; a lost key says so and refuses"_test = [] {
        const auto dir = e2e::tree({{"placeholder", ""}});
        auto        env = config_env(dir);
        // an older file: the token's bytes, as they were written before the vault
        {
            std::ofstream out(dir / "config.toml", std::ios::binary);
            out << "[[account]]\nname = \"gh\"\nplatform = \"github\"\ntoken = \"" << token << "\"\ndefault = true\n";
        }
        // an older file is 0600 too where the 0600 rule is enforced, harmless where it
        // is not. Not gated on a platform define: a test TU inherits __OPENKAL__ from a
        // dependency's compile flags (mtest -> mcpplibs.os), which silently skipped the
        // chmod and made gitany refuse the file as group-readable. The error_code overload:
        // a system without mode bits ignores the call instead of throwing.
        std::error_code ignored;
        std::filesystem::permissions(dir / "config.toml", std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                     std::filesystem::perm_options::replace, ignored);
        auto before = run({"auth", "list"}, env);
        expect(fatal(e2e::succeeded(before))) << show(before);
        expect(mentions(before, "gh\tconfig\tgithub\tgithub.com\t-\ttrue\tplaintext")) << show(before);
        expect(eq(mentions(before, token), false));
        auto migrated = run({"auth", "migrate"}, env);
        expect(fatal(e2e::succeeded(migrated))) << show(migrated);
        expect(mentions(migrated, "1 token(s) rewritten as vault records")) << show(migrated);
        const auto on_disk = read_file(dir / "config.toml");
        expect(eq(on_disk.find(token), std::string::npos)) << "no plaintext left";
        expect(on_disk.find("'gh'") != std::string::npos && on_disk.find("'github'") != std::string::npos)
            << "the file is otherwise as it was: " << on_disk;
        expect(mentions(run({"auth", "list"}, env), "ga1 ***AAAA")) << "the record is the token's storage form now, with its last four";
        auto again = run({"auth", "migrate"}, env);
        expect(mentions(again, "nothing to migrate")) << show(again);
        // the key gone: the account says so, and nothing is sent anywhere
        std::filesystem::remove(dir / "key");
        env.push_back({"GITANY_HOST_GITHUB", "https://127.0.0.1:1"});
        auto lost = run({"auth", "test", "gh"}, env);
        expect(e2e::exited(lost, 3)) << show(lost);
        expect(mentions(lost, "key file missing")) << show(lost);
        expect(mentions(lost, "auth add gh --token-stdin")) << show(lost);
        auto listed = run({"auth", "list"}, env);
        expect(mentions(listed, "\ttrue\tkey missing")) << show(listed);
    };

    "a config file others can read is refused where mode bits are real, named, with the remedy"_test = [] {
        const auto dir = e2e::tree({{"placeholder", ""}});
        auto        env = config_env(dir);
        {
            std::ofstream out(dir / "config.toml", std::ios::binary);
            out << "[[account]]\nname = \"gh\"\nplatform = \"github\"\ntoken = \"x\"\n";
        }
        // Where a system can make a file private the 0600 rule is enforced
        // (design §6.3). The openkal image reports mode bits a program cannot
        // change (a chmod does not stick), and there the same program reads the
        // file. Whether a chmod sticks decides what is asserted — not the test
        // TU's defines, and not whether bits are reported.
        std::error_code ec;
        namespace fs   = std::filesystem;
        const auto cfg = dir / "config.toml";
        fs::permissions(cfg, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
        const auto tightened = fs::status(cfg, ec).permissions();
        const bool applies   = !ec && (tightened & fs::perms::group_read) == fs::perms::none;
        fs::permissions(cfg, fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read, fs::perm_options::replace, ec);
        if (applies) {
            auto r = run({"auth", "list"}, env);
            expect(e2e::exited(r, 2)) << show(r);
            expect(mentions(r, "readable or writable by group/others")) << show(r);
            expect(mentions(r, "chmod 600")) << show(r);
            expect(eq(r.out.empty(), true)) << show(r) << "nothing of a loose file is shown";
            return;
        }
        expect(fatal(e2e::succeeded(run({"auth", "list"}, env))));
    };

    "history records what happened, names the run, and never the credential"_test = [] {
        const auto dir = e2e::tree({{"placeholder", ""}});
        auto        env = config_env(dir);
        env.push_back({"GITANY_TOKEN", token});
        env.push_back({"GITANY_PLATFORM", "github"});
        // a failure before the platform (no account of the scope's platform
        // is not the case here: the env account is github's); a missing
        // option inside the verb is recorded with its class
        auto failed = run({"pr", "create", "-R", "github.com/o/r"}, env);
        expect(e2e::exited(failed, 2));
        auto as_json = run({"pr", "create", "-R", "github.com/o/r", "--json"}, env);
        const auto j = document(as_json);
        expect(fatal(is_envelope(j))) << as_json.out;
        auto hist = run({"history"}, env);
        expect(fatal(e2e::succeeded(hist))) << show(hist);
        expect(mentions(hist, "pr.create")) << show(hist);
        expect(mentions(hist, "FAIL(2) usage")) << show(hist);
        expect(mentions(hist, j["run"].get<std::string>())) << show(hist) << "the output and the record share the run";
        expect(eq(mentions(hist, token), false)) << "the env credential never reaches the history view";
        std::string on_disk;
        {
            std::ifstream file(dir / "history.jsonl"); // closed before the purge: Windows keeps an open file
            std::ostringstream bytes;
            bytes << file.rdbuf();
            on_disk = bytes.str();
        }
        expect(eq(on_disk.find(token), std::string::npos)) << "nor the file";
        expect(on_disk.find("\"op\":\"pr.create\"") != std::string::npos);
        // the filters, the machine form, redaction, purge
        auto none = run({"history", "--op", "repo.get"}, env);
        expect(mentions(none, "no history")) << show(none);
        auto only = run({"history", "--noun", "pr", "--last", "1"}, env);
        expect(fatal(e2e::succeeded(only))) << show(only);
        auto as_array = run({"history", "--json", "--last", "1"}, env);
        const auto rows = document(as_array);
        expect(fatal(is_envelope(rows) && rows["data"].is_array() && rows["data"].size() == 1)) << as_array.out;
        expect(eq(rows["data"][0]["op"], "pr.create"));
        expect(eq(rows["data"][0]["exit"], 2));
        auto redacted = run({"history", "--redact"}, env);
        expect(mentions(redacted, "names shown as hashes")) << show(redacted);
        auto bad_since = run({"history", "--since", "soon"}, env);
        expect(e2e::exited(bad_since, 2));
        auto refused = run({"history", "--purge"}, env);
        expect(e2e::exited(refused, 2));
        expect(mentions(refused, "--purge needs --yes"));
        auto purged = run({"history", "--purge", "--yes"}, env);
        expect(fatal(e2e::succeeded(purged))) << show(purged);
        expect(eq(std::filesystem::exists(dir / "history.jsonl"), false));
        // history itself is a view: it records nothing
        auto empty = run({"history"}, env);
        expect(mentions(empty, "no history")) << show(empty);
    };

    "completion prints the shell's script and the program answers its own completion protocol"_test = [] {
        auto bash = run({"completion", "bash"});
        expect(fatal(e2e::succeeded(bash))) << show(bash);
        expect(mentions(bash, "gitany"));
        expect(mentions(bash, "complete"));
        expect(fatal(e2e::succeeded(run({"completion", "zsh"}))));
        expect(e2e::exited(run({"completion", "nosuchshell"}), 2));
        auto words = run({"__complete", "rele"});
        expect(fatal(e2e::succeeded(words))) << show(words);
        expect(mentions(words, "release")) << show(words);
    };

    "every noun is in the help, and --fields list names a resource's fields"_test = [] {
        auto help = run({"--help"});
        for (std::string_view noun : {"repo", "tag", "branch", "commit", "pr", "issue", "label", "milestone", "asset", "history"})
            expect(mentions(help, noun)) << noun;
        auto fields = run({"release", "list", "-R", "github.com/o/r", "--dry-run", "--fields", "tag,name"});
        expect(fatal(e2e::succeeded(fields))) << show(fields);
    };

    "a terminal asked for a token sees its shadow — *** and, from twelve characters, the last four — and never the token itself"_test = [] {
        std::string python;
        for (std::string_view name : {"python3", "python"})
            if (auto r = e2e::run({.argv = {std::string(name), "--version"}, .timeout = std::chrono::seconds{15}}); e2e::succeeded(r)) python = name;
        const auto dir    = e2e::tree({{"placeholder", ""}});
        const auto env    = config_env(dir);
        const auto script = std::filesystem::absolute(__FILE__).parent_path() / "data" / "pty_run.py";
        const std::string token = std::string(36, 'T') + "7KxQ";
        const auto has          = [](std::string_view text, std::string_view needle) { return text.find(needle) != std::string_view::npos; };
        // An ok image is started by its loader, the way mtest.e2e's run does it for every
        // case: this driver execs what it is given, and the image itself is no kernel
        // program (it took SIGSEGV when the loader was left out).
        std::vector<std::string> command{e2e::program("gitany")};
        if (command.front().ends_with(".oke")) {
            auto loader = mcpplibs::os::env::loader();
            if (!loader) loader = mcpplibs::os::env::find_executable("okrun");
            if (!loader) skip("an ok image and no loader to start it (os::env::loader, else okrun on PATH)");
            command.insert(command.begin(), mcpplibs::os::fs::utf8(*loader));
        }
        // The child inherits this run's environment; PATH is named again because the
        // loader resolves what it loads through it.
        auto child_env = env;
        if (const char* path = std::getenv("PATH")) child_env.push_back({"PATH", std::string(path)});
        // No terminal to drive (no python, or no pty module: Windows): the token comes through
        // --token-stdin there (the prompt's own fallback), and the account and its hint are the
        // same. Asserted, not skipped — a skipped case is a case nobody ran.
        const auto fallback = [&] {
            auto piped = run({"auth", "add", "work", "--platform", "github", "--token-stdin"}, env, token + "\n");
            expect(fatal(e2e::succeeded(piped))) << show(piped);
            expect(eq(piped.out.find(token), std::string::npos)) << "the token reaches neither stream";
            expect(eq(piped.err.find(token), std::string::npos)) << "the token reaches neither stream";
            expect(mentions(run({"auth", "list"}, env), "***7KxQ")) << "the stored account carries the hint";
        };
        if (python.empty()) {
            fallback();
            return;
        }
        // The command line this scenario starts: the program as resolved above, then its arguments.
        const auto with_args = [&](std::initializer_list<std::string> args) {
            auto argv = command;
            for (const auto& a : args) argv.push_back(a);
            return argv;
        };
        // What the terminal showed, from a spec of steps (data/pty_run.py)
        struct Driven {
            nlohmann::json answer;
            e2e::outcome   raw;
        };
        const auto shown = [&](const nlohmann::json& spec) -> Driven {
            { std::ofstream f(dir / "pty.json"); f << spec.dump(); }
            auto r = e2e::run({.argv = {python, script.string(), (dir / "pty.json").string()}, .cwd = dir, .env = child_env, .timeout = std::chrono::seconds{60}});
            return {nlohmann::json::parse(r.out, nullptr, false), std::move(r)};
        };
        // The driver's own answer before any field of it is trusted: a discarded document's fields
        // are not read (the first CI run of this test read one and said nothing useful).
        const auto checked = [&](const Driven& d, std::string_view what) {
            expect(fatal(e2e::succeeded(d.raw))) << what << show(d.raw);
            expect(fatal(!d.answer.is_discarded() && d.answer.is_object())) << what << ": the driver answered no document" << show(d.raw);
            // The message is built even when the check passes: nothing may index a key the driver
            // did not write (nlohmann's const operator[] asserts on a missing key).
            const auto failure = d.answer.contains("error") ? d.answer["error"].dump() : std::string("<none>");
            expect(fatal(!d.answer.contains("error"))) << what << ": the driver failed: " << failure << show(d.raw);
            expect(fatal(d.answer.contains("transcript") && d.answer.contains("status"))) << what << show(d.raw) << d.answer.dump();
        };
        // A driver with no terminal to give (no pty module) says so; the fallback answers instead.
        const auto drove = [&](const Driven& d) {
            if (d.answer.is_object() && d.answer.contains("skipped")) {
                fallback();
                return false;
            }
            return true;
        };
        // A paste lands on the screen as its shadow; Enter stores the account
        const auto first = shown({
            {"argv", with_args({"auth", "add", "work", "--platform", "github"})},
            {"cwd", dir.string()},
            {"steps", {{{"expect", "paste, then Enter"}}, {{"send", token}}, {{"expect", R"(\*\*\*7KxQ)"}}, {{"send", "\r"}}, {{"eof", true}}}}});
        if (!drove(first)) return;
        checked(first, "the first scenario");
        const std::string screen = first.answer["transcript"];
        expect(has(screen, "***7KxQ")) << screen << " — the last four, as `auth list` shows them";
        expect(eq(has(screen, token.substr(0, token.size() - 4)), false)) << screen << " — the token itself never reaches the terminal";
        expect(eq(first.answer["status"], 0)) << screen << show(first.raw);
        expect(eq(first.answer["restored"], true)) << "Enter leaves the terminal's mode as it was" << show(first.raw);
        expect(mentions(run({"auth", "list"}, env), "***7KxQ")) << "the stored account carries the same hint";
        // Backspace under twelve characters takes the hint back; Ctrl-C leaves, and the mode is restored
        const auto second = shown({
            {"argv", with_args({"auth", "add", "again", "--platform", "github"})},
            {"cwd", dir.string()},
            {"steps", {{{"expect", "paste, then Enter"}},
                       {{"send", std::string(11, 'A') + "7KxQ"}},
                       {{"expect", R"(\*\*\*7KxQ)"}},
                       {{"mark", "hinted"}},
                       {{"send", "\x7f\x7f\x7f\x7f\x7f"}},
                       {{"expect", R"(\r\*\*\*    )"}}, // *** and the blanks that cleared the hint
                       {{"mark", "shortened"}},
                       {{"send", "\x03"}},
                       {{"expect", "interrupted"}},
                       {{"eof", true}}}}});
        if (!drove(second)) return;
        checked(second, "the second scenario");
        expect(fatal(second.answer.contains("marks") && second.answer["marks"].contains("hinted") && second.answer["marks"].contains("shortened")))
            << second.answer.dump() << show(second.raw);
        const auto text = std::string(second.answer["transcript"]);
        const auto part = text.substr(second.answer["marks"]["hinted"].get<std::size_t>(),
                                      second.answer["marks"]["shortened"].get<std::size_t>() - second.answer["marks"]["hinted"].get<std::size_t>());
        const auto frame = part.substr(part.rfind('\r'));
        expect(frame.starts_with("\r***") && std::string_view(frame).substr(4).find_first_not_of(' ') == std::string_view::npos) << part << " — the shadow after backspaces";
        expect(eq(second.answer["status"], 2)) << text << show(second.raw);
        expect(eq(second.answer["restored"], true)) << "Ctrl-C leaves the terminal's mode as it was" << show(second.raw);
    };
}};
