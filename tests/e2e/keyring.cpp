// The system's keyring through the program (gitany#26): where `auth add` keeps a
// token it is given, how it is read back, moved and removed, and what an account
// whose keyring cannot be read says.
//
// NO CASE READS OR WRITES A USER'S OWN STORE. On Linux a case makes a session
// bus and a scratch gnome-keyring of its own (data/scratch-secret-service.sh,
// the script openkal-linux's own tests use). A machine that exists for the run
// lends its own store only where GITANY_TEST_KEYRING=system says so (CI's macOS
// and Windows legs); GITANY_TEST_KEYRING=private makes a run without a private
// store a failure (CI's Linux legs). Anywhere else the keyring is kept out ---
// GITANY_KEYRING=off, or a bus that is not there --- and a case that needs a
// store asserts what the program says without one instead. An image is run by
// the runner of the platform the manifest names (openkal-platform 0.32.3: okrun
// 0.7.4, which binds the keyring); a run that has a store and reaches a runner
// that binds none (okrun before 0.7.4) fails, rather than passing as a run
// without one.
import std;
import mcpplibs.mtest;
import mcpplibs.mtest.e2e;
import mcpplibs.os.env;
import mcpplibs.os.platform;
import nlohmann.json;

using namespace mcpplibs::mtest;
namespace os = mcpplibs::os;

namespace {

using env_entry = std::pair<std::string, std::optional<std::string>>;

const std::string token = "ghp_keyringE2E0000000000000000000000AAAA";
constexpr std::string_view nowhere = "unix:path=/nonexistent/gitany-e2e-bus";

std::filesystem::path script() {
    return std::filesystem::absolute(std::filesystem::path(__FILE__)).parent_path() / "data" / "scratch-secret-service.sh";
}

// Where this run's store is: one made for it, the machine's own (lent), or none.
enum class store_kind { private_bus, system, none };

struct store_of_run {
    store_kind            kind = store_kind::none;
    std::string           address;   // the private bus's
    std::filesystem::path dir;
    std::string           why_not;   // a private store asked for and not made
};

const store_of_run& the_store() {
    static store_of_run s = [] {
        store_of_run out;
        const auto asked = os::env::get("GITANY_TEST_KEYRING").value_or("");
        if (asked == "system") {
            out.kind = store_kind::system;
            return out;
        }
        if (os::host() != os::platform::linux) return out;
        std::error_code ec;
        out.dir = std::filesystem::temp_directory_path(ec) /
                  std::format("gitany-e2e-keyring-{}", std::chrono::steady_clock::now().time_since_epoch().count());
        auto r = e2e::run({.argv = {"bash", script().string(), "start", out.dir.string()}, .timeout = std::chrono::seconds{60}});
        const auto at = r.out.find("DBUS_SESSION_BUS_ADDRESS='");
        if (!e2e::succeeded(r) || at == std::string::npos) {
            out.why_not = std::format("no private store: {} {}", r.out, r.err);
            return out;
        }
        const auto from = at + std::string_view("DBUS_SESSION_BUS_ADDRESS='").size();
        out.address     = r.out.substr(from, r.out.find('\'', from) - from);
        out.kind        = store_kind::private_bus;
        return out;
    }();
    return s;
}

// The directories the cases made, removed with the store when the suite ends.
std::vector<std::filesystem::path>& made() {
    static std::vector<std::filesystem::path> dirs;
    return dirs;
}

void tidy() {
    const auto& s = the_store();
    if (s.kind == store_kind::private_bus)
        (void)e2e::run({.argv = {"bash", script().string(), "stop", s.dir.string()}, .timeout = std::chrono::seconds{30}});
    std::error_code ec;
    for (const auto& d : made()) std::filesystem::remove_all(d, ec);
}

// A home of the case's own; no account variable of the host's reaches it.
std::vector<env_entry> home_env(const std::filesystem::path& dir) {
    std::vector<env_entry> env{{"HOME", dir.string()}, {"USERPROFILE", dir.string()}, {"GITANY_HOME", dir.string()},
                               {"GITANY_CONFIG", (dir / "config.toml").string()}, {"GITANY_TOKEN", std::nullopt},
                               {"GITANY_PLATFORM", std::nullopt}, {"GITANY_HOST", std::nullopt}, {"GITANY_OUTPUT_FORMAT", std::nullopt},
                               {"GITANY_NO_HISTORY", "1"}, {"CI", std::nullopt}, {"NO_COLOR", std::nullopt}};
    for (const std::string_view platform : {"GITHUB", "GITLAB", "GITEE", "GITCODE"})
        env.push_back({std::format("GITANY_TOKEN_{}", platform), std::nullopt});
    return env;
}

// The keyring kept out: GITANY_KEYRING=off and, on Linux, a bus that is not there.
std::vector<env_entry> kept_out(const std::filesystem::path& dir) {
    auto env = home_env(dir);
    env.push_back({"GITANY_KEYRING", "off"});
    env.push_back({"DBUS_SESSION_BUS_ADDRESS", std::string(nowhere)});
    return env;
}

// This run's store, as the program reaches it. Without one: on Linux a bus that
// is not there (the program then finds no store, and says so); elsewhere the
// switch, since the machine's own store is a user's.
std::vector<env_entry> with_store(const std::filesystem::path& dir) {
    auto env = home_env(dir);
    switch (the_store().kind) {
    case store_kind::private_bus:
        env.push_back({"GITANY_KEYRING", std::nullopt});
        env.push_back({"DBUS_SESSION_BUS_ADDRESS", the_store().address});
        break;
    case store_kind::system:
        env.push_back({"GITANY_KEYRING", std::nullopt});
        // macOS finds a session's default keychain through the user's home
        // (its preferences name it): with the case's home there is none, and
        // the program says so. The lent store's cases keep the runner's HOME;
        // gitany's own files stay the case's, through GITANY_HOME and
        // GITANY_CONFIG.
        if (os::host() == os::platform::macos)
            std::erase_if(env, [](const env_entry& e) { return e.first == "HOME"; });
        break;
    case store_kind::none:
        if (os::host() == os::platform::linux) env.push_back({"GITANY_KEYRING", std::nullopt});
        else env.push_back({"GITANY_KEYRING", "off"});
        env.push_back({"DBUS_SESSION_BUS_ADDRESS", std::string(nowhere)});
        break;
    }
    return env;
}

e2e::outcome run(std::vector<std::string> args, const std::vector<env_entry>& env, std::string input = {}) {
    std::vector<std::string> argv{e2e::program("gitany")};
    argv.insert(argv.end(), args.begin(), args.end());
    return e2e::run({.argv = std::move(argv), .env = env, .input = std::move(input)});
}

std::string show(const e2e::outcome& r) { return std::format("{}\n--- stdout ---\n{}\n--- stderr ---\n{}", r.line, r.out, r.err); }
bool mentions(const e2e::outcome& r, std::string_view text) { return (r.out + '\n' + r.err).find(text) != std::string::npos; }

std::string read_file(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::filesystem::path fresh_dir(std::string_view name) {
    std::error_code ec;
    auto dir = std::filesystem::temp_directory_path(ec) /
               std::format("gitany-e2e-{}-{}", name, std::chrono::steady_clock::now().time_since_epoch().count());
    std::filesystem::create_directories(dir, ec);
    made().push_back(dir);
    return dir;
}

// A config the case writes itself, readable by its owner alone (the program
// refuses one that others can read).
void write_private(const std::filesystem::path& file, std::string_view text) {
    {
        std::ofstream out(file, std::ios::binary);
        out << text;
    }
    std::error_code ec;
    std::filesystem::permissions(file, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace, ec);
}

// The reference the config names for an account, or "".
std::string ref_in(const std::filesystem::path& dir) {
    const auto text = read_file(dir / "config.toml");
    const auto at   = text.find("token-keyring = '");
    if (at == std::string::npos) return {};
    const auto from = at + std::string_view("token-keyring = '").size();
    return text.substr(from, text.find('\'', from) - from);
}

// A runner that binds no keyring (okrun before 0.7.4) answered for the store.
bool old_runner(const e2e::outcome& r) { return mentions(r, "predates openkal 0.26.2"); }

} // namespace

UTest keyring_e2e{"keyring", [] {
    if (os::env::get("GITANY_TEST_KEYRING").value_or("") == "private" && the_store().kind != store_kind::private_bus)
        fail(std::format("GITANY_TEST_KEYRING=private, and {}", the_store().why_not));

    "GITANY_KEYRING=off keeps a token gitany is given a vault record and says why; --storage keyring is refused and writes nothing"_test = [] {
        const auto dir = fresh_dir("keyring-off");
        const auto env = kept_out(dir);
        auto added = run({"auth", "add", "work", "--platform", "github", "--token-stdin"}, env, token + "\n");
        expect(fatal(e2e::succeeded(added))) << show(added);
        expect(mentions(added, "the token as a vault record (***AAAA)")) << show(added);
        expect(mentions(added, "keyring: the token of 'work' is a vault record, not in the keyring — GITANY_KEYRING=off")) << show(added);
        expect(read_file(dir / "config.toml").find("ga1.") != std::string::npos) << read_file(dir / "config.toml");
        auto strict = run({"auth", "add", "other", "--platform", "github", "--token-stdin", "--storage", "keyring"}, env, token + "\n");
        expect(fatal(e2e::exited(strict, 3))) << show(strict);
        expect(mentions(strict, "GITANY_KEYRING=off: gitany keeps no token in the keyring")) << show(strict);
        expect(read_file(dir / "config.toml").find("other") == std::string::npos) << "nothing was written";
        auto json = run({"auth", "add", "third", "--platform", "gitee", "--token-stdin", "--json"}, env, token + "\n");
        const auto doc = nlohmann::json::parse(json.out, nullptr, false);
        expect(fatal(doc.is_object())) << show(json);
        expect(doc["data"]["storage"] == "vault" && doc["meta"]["degradations"].size() == 1) << json.out;
        expect(json.out.find(token) == std::string::npos) << "the token is in no document";
    };

    "--storage is for a token gitany is given, and one of three words"_test = [] {
        const auto dir = fresh_dir("keyring-usage");
        const auto env = kept_out(dir);
        auto with_env = run({"auth", "add", "a", "--platform", "github", "--token-env", "X", "--storage", "vault"}, env);
        expect(fatal(e2e::exited(with_env, 2))) << show(with_env);
        expect(mentions(with_env, "--token-env and --token-file name where the token already is")) << show(with_env);
        auto word = run({"auth", "add", "a", "--platform", "github", "--token-stdin", "--storage", "elsewhere"}, env, token + "\n");
        expect(fatal(e2e::exited(word, 2))) << show(word);
        expect(mentions(word, "--storage 'elsewhere' is not auto, keyring or vault")) << show(word);
        auto to = run({"auth", "migrate", "--to", "elsewhere"}, env);
        expect(e2e::exited(to, 2) || e2e::exited(to, 3)) << show(to);
    };

    "a token kept in the keyring: the config names the entry, it is read back, moves to the vault and back, and goes with its account"_test = [] {
        const auto dir = fresh_dir("keyring-store");
        const auto env = with_store(dir);
        auto added = run({"auth", "add", "work", "--platform", "github", "--token-stdin"}, env, token + "\n");
        expect(fatal(e2e::succeeded(added))) << show(added);
        if (the_store().kind == store_kind::none) {
            // No store this run can reach: the token is a vault record, and why is said.
            expect(mentions(added, "the token as a vault record")) << show(added);
            expect(mentions(added, "keyring: the token of 'work' is a vault record")) << show(added);
            return;
        }
        expect(fatal(!old_runner(added))) << "this run has a store, and the image's runner binds no keyring: " << show(added);
        expect(mentions(added, "the token in the")) << show(added);
        const auto ref = ref_in(dir);
        expect(fatal(ref.starts_with("work."))) << read_file(dir / "config.toml");
        expect(read_file(dir / "config.toml").find("ghp_") == std::string::npos) << "the token's bytes are not in the file";
        auto back = run({"auth", "token", "work"}, env);
        expect(fatal(e2e::succeeded(back))) << show(back);
        expect(back.out == token + "\n") << show(back);
        auto list = run({"auth", "list", "--json"}, env);
        const auto rows = nlohmann::json::parse(list.out, nullptr, false);
        expect(fatal(rows.is_object() && rows["data"].is_array() && rows["data"].size() == 1)) << show(list);
        expect(rows["data"][0]["storage"] == "keyring" && rows["data"][0]["keyring"] == "gitany/" + ref) << list.out;
        // The keyring's section is the subject: the platforms' reach is kept off the network
        // (a proxy that refuses at once, no retry), which an image on Windows took past the
        // case's minute to measure (run 47620247109).
        auto offline = env;
        for (const std::string_view k : {"NO_PROXY", "no_proxy", "https_proxy", "ALL_PROXY", "all_proxy"}) offline.push_back({std::string(k), std::nullopt});
        offline.push_back({"HTTPS_PROXY", "http://127.0.0.1:9"});
        offline.push_back({"GITANY_HTTP_RETRIES", "0"});
        auto doctor = run({"self", "doctor", "--json"}, offline);
        const auto d = nlohmann::json::parse(doctor.out, nullptr, false);
        expect(fatal(d.is_object())) << show(doctor);
        expect(d["data"]["keyring"]["available"] == true && d["data"]["keyring"]["entries"][0]["present"] == true) << doctor.out;
        expect(doctor.out.find(token) == std::string::npos) << "doctor never holds the secret";

        auto to_vault = run({"auth", "migrate", "--to", "vault"}, env);
        expect(fatal(e2e::succeeded(to_vault))) << show(to_vault);
        expect(ref_in(dir).empty() && read_file(dir / "config.toml").find("ga1.") != std::string::npos) << read_file(dir / "config.toml");
        auto again = run({"auth", "token", "work"}, env);
        expect(e2e::succeeded(again) && again.out == token + "\n") << show(again);
        // the old entry is gone: an account that names it finds nothing
        const auto stale = fresh_dir("keyring-stale");
        write_private(stale / "config.toml", std::format("[[account]]\nname = 'old'\nplatform = 'github'\ntoken-keyring = '{}'\n", ref));
        auto gone = run({"auth", "token", "old"}, with_store(stale));
        expect(fatal(e2e::exited(gone, 3))) << show(gone);
        expect(mentions(gone, "is not in the") && mentions(gone, "gitany auth rotate old")) << show(gone);

        auto to_keyring = run({"auth", "migrate", "--to", "keyring"}, env);
        expect(fatal(e2e::succeeded(to_keyring))) << show(to_keyring);
        const auto moved = ref_in(dir);
        expect(fatal(moved.starts_with("work.") && moved != ref)) << read_file(dir / "config.toml");
        auto rotated = run({"auth", "token", "work"}, env);
        expect(e2e::succeeded(rotated) && rotated.out == token + "\n") << show(rotated);

        auto removed = run({"auth", "remove", "work", "--yes"}, env);
        expect(fatal(e2e::succeeded(removed))) << show(removed);
        expect(mentions(removed, "and its keyring entry")) << show(removed);
        write_private(stale / "config.toml", std::format("[[account]]\nname = 'old'\nplatform = 'github'\ntoken-keyring = '{}'\n", moved));
        auto after = run({"auth", "token", "old"}, with_store(stale));
        expect(e2e::exited(after, 3) && mentions(after, "is not in the")) << show(after);
    };

    "a keyring that cannot be read stops the command with why and the remedy, and nothing else is sent"_test = [] {
        const auto dir = fresh_dir("keyring-unreadable");
        write_private(dir / "config.toml", "[[account]]\nname = 'work'\nplatform = 'github'\ntoken-keyring = 'work.00000000'\n");
        // Where no store is there, the session's problem; where one is, the entry's.
        const bool lent = the_store().kind == store_kind::system;
        if (!lent && os::host() != os::platform::linux) return;   // a bus that is not there is Linux's
        auto env = lent ? with_store(dir) : kept_out(dir);
        auto r = run({"auth", "token", "work"}, env);
        expect(fatal(e2e::exited(r, 3))) << show(r);
        if (lent) {
            expect(mentions(r, "is not in the") && mentions(r, "gitany auth rotate work")) << show(r);
        } else {
            expect(mentions(r, "which cannot be read now")) << show(r);
            expect(mentions(r, "GITANY_TOKEN_GITHUB") && mentions(r, "auth migrate --to vault")) << show(r);
        }
        expect(r.out.empty()) << "no token was printed";
    };

    tidy();
}};
