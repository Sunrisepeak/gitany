// The sheet guards that need the program itself (design §10): the command
// tree's first level is covered by sheets (guard 1), and every console example
// a sheet shows still runs, rehearsed with --dry-run against nothing at all —
// the drift between a sheet and the behaviour dies here (guard 3).
import std;
import mcpplibs.mtest;
import mcpplibs.mtest.e2e;
import nlohmann.json;

using namespace mcpplibs::mtest;

namespace {

using env_entry = std::pair<std::string, std::optional<std::string>>;

// The host's own credential never reaches a case, and neither does its config:
// one fresh HOME per sheet (the examples write config — auth add, alias set).
std::vector<env_entry> home_env(const std::filesystem::path& home) {
    std::vector<env_entry> env{{"GITANY_TOKEN", std::nullopt},   {"GITANY_PLATFORM", std::nullopt},
                               {"GITANY_HOST", std::nullopt},    {"GITANY_OUTPUT_FORMAT", std::nullopt},
                               {"GITANY_TLS_VERIFY", std::nullopt}, {"CI", std::nullopt},
                               {"NO_COLOR", std::nullopt},       {"GITANY_CONFIG", (home / "config.toml").string()},
                               {"GITANY_HOME", std::nullopt},    {"GITANY_NO_HISTORY", std::nullopt},
                               {"HOME", home.string()},          {"USERPROFILE", home.string()},
                               // a sheet's `auth add` keeps its token a vault record: no user's keyring is reached
                               {"GITANY_KEYRING", "off"},        {"DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/gitany-e2e-bus"}};
    for (const std::string_view platform : {"GITHUB", "GITLAB", "GITEE", "GITCODE"})
        env.push_back({std::format("GITANY_TOKEN_{}", platform), std::nullopt});
    return env;
}

e2e::outcome run(std::vector<std::string> args, const std::vector<env_entry>& env, const std::filesystem::path& cwd = {}) {
    std::vector<std::string> argv{e2e::program("gitany")};
    argv.insert(argv.end(), args.begin(), args.end());
    auto r = e2e::run({.argv = argv, .cwd = cwd, .env = env});
    // Retried only when it did not start: a loaded runner can fail before the
    // program does, and `started` says so. An exit code stands.
    if (!r.started) r = e2e::run({.argv = std::move(argv), .cwd = cwd, .env = env});
    return r;
}

std::string show(const e2e::outcome& r) { return std::format("{}\n{}\n{}", r.line, r.out, r.err); }

// Every rehearsal directory this program made, and their removal when it ends:
// the first suite left one per call in the system's temporary directory — 68
// after a run — and named them by the second, which two processes can share.
std::vector<std::filesystem::path>& rehearsal_dirs() {
    static std::vector<std::filesystem::path> made;
    static const bool                         cleanup = [] {
        std::atexit([] {
            std::error_code ec;
            for (const auto& dir : rehearsal_dirs()) std::filesystem::remove_all(dir, ec);
        });
        return true;
    }();
    (void)cleanup;
    return made;
}

// A rehearsal directory: a project checkout the examples can run in — the
// sheets' examples name no -R where the checkout's remote says the target —
// holding the small files they name (dist/my-tool.tar.gz, manifest.jsonl, pointers.json).
std::filesystem::path rehearsal_dir() {
    static unsigned n = 0;
    auto dir = std::filesystem::temp_directory_path() /
               std::format("gitany-skills-{}-{}", std::chrono::steady_clock::now().time_since_epoch().count(), n++);
    rehearsal_dirs().push_back(dir);
    std::filesystem::create_directories(dir / "dist");
    { std::ofstream f(dir / "dist" / "my-tool.tar.gz"); f << "bytes"; }
    { std::ofstream f(dir / "manifest.jsonl"); f << R"({"file":"my-tool.tar.gz","sha256":"0000000000000000000000000000000000000000000000000000000000000000"})" << '\n'; }
    { std::ofstream f(dir / "pointers.json"); f << "{}\n"; } // file put --from
    // the checkout: what gitany reads of a repository, the nearest .git/config and its remotes; no git is run
    std::filesystem::create_directories(dir / ".git");
    { std::ofstream f(dir / ".git" / "HEAD"); f << "ref: refs/heads/main\n"; }
    {
        std::ofstream f(dir / ".git" / "config");
        f << "[core]\n\tbare = false\n[remote \"origin\"]\n\turl = https://github.com/acme/my-tool.git\n\tfetch = +refs/heads/*:refs/remotes/origin/*\n";
    }
    return dir;
}

// The `$ ` lines of a sheet's console blocks. A line with a <placeholder>
// names what a rehearsal cannot conjure — a platform file to install, a plan
// to read — and is a template, not an example.
std::vector<std::string> examples(const std::string& sheet) {
    std::vector<std::string> lines;
    bool in_console = false;
    const std::string_view text{sheet};
    for (std::size_t i = 0; i < text.size();) {
        const auto eol = text.find('\n', i);
        auto       line = text.substr(i, eol == std::string_view::npos ? std::string_view::npos : eol - i);
        if (line.ends_with('\r')) line.remove_suffix(1); // a CR before the LF is never part of an example
        i = eol == std::string_view::npos ? text.size() : eol + 1;
        if (line.starts_with("```console")) in_console = true;
        else if (line == "```") in_console = false;
        else if (in_console && line.starts_with("$ ") && line.find('<') == std::string::npos)
            lines.emplace_back(line.substr(2));
    }
    return lines;
}

// The words of one example line: shell-simple but quote-aware, because a
// sheet's realistic text carries spaces inside quotes.
std::vector<std::string> words(const std::string& line) {
    std::vector<std::string> out;
    std::string word;
    char quote = '\0';
    for (const char c : line) {
        if (quote != '\0') {
            if (c == quote) quote = '\0';
            else word.push_back(c);
        } else if (c == '\'' || c == '"') quote = c;
        else if (c == ' ') { if (!word.empty()) out.push_back(std::move(word)); word.clear(); }
        else word.push_back(c);
    }
    if (!word.empty()) out.push_back(std::move(word));
    return out;
}

} // namespace

// A command with a required positional (`api <endpoint>`) is refused by the
// parser before any action runs, so a guard that wants that command's sheet
// names a word for the argument — the sheet answers before it is looked at.
std::vector<std::string> sheet_argv(const std::string& name, const nlohmann::json& node) {
    std::vector<std::string> argv{name};
    if (node.contains("args") && node["args"].is_array() && !node["args"].empty())
        argv.push_back(node["args"][0]["name"].get<std::string>());
    argv.push_back("--agent-skill-doc");
    return argv;
}

UTest skills_suite{"agent skills", [] {

    "every first-level command of the tree answers its sheet"_test = [] {
        const auto env = home_env(rehearsal_dir());
        const auto tree = run({"schema", "--json"}, env);
        expect(fatal(e2e::succeeded(tree))) << show(tree);
        const auto j = nlohmann::json::parse(tree.out, nullptr, false);
        expect(fatal(j.is_discarded() == false)) << tree.out.substr(0, 200);
        const auto subs = j["data"]["tree"]["subcommands"];
        expect(fatal(subs.is_array() && subs.size() >= 20)) << std::format("{} first-level commands", subs.size());
        expect(fatal(e2e::succeeded(run({"--agent-skill-doc"}, env)))) << "the root sheet answers at the root";
        const auto root_sheet = run({"--agent-skill-doc"}, env);
        expect(fatal(root_sheet.out.find("## The skills in this binary") != std::string::npos)) << "the root's answer ends with the index";
        expect(fatal(root_sheet.out.find("| `gitany pr --agent-skill-doc` | gitany-pr |") != std::string::npos)) << root_sheet.out.substr(root_sheet.out.size() - 400);
        for (const auto& sub : subs) {
            const auto name = sub["name"].get<std::string>();
            const auto r = run(sheet_argv(name, sub), env);
            expect(fatal(e2e::succeeded(r))) << show(r) << name;
            expect(fatal(r.out.starts_with("# "))) << name << " does not answer a sheet: " << r.out.substr(0, 60);
            expect(fatal(r.out.size() > 64)) << name << " answers an empty sheet";
        }
        const auto deeper = run({"pr", "create", "--agent-skill-doc"}, env);
        expect(fatal(e2e::succeeded(deeper))) << show(deeper);
        expect(fatal(deeper.out.starts_with("# pr "))) << "pr.create answers the pr sheet";
        // Every skill a sheet points at, it points at by its command (a relative path would
        // hold only inside the repository): each of those answers, from the binary alone.
        std::set<std::string> pointed;
        const auto collect = [&](const std::string& text) {
            for (std::size_t at = 0; (at = text.find("--agent-skill-doc", at)) != std::string::npos; ++at) {
                const auto open = text.rfind('`', at);
                if (open == std::string::npos || at - open > 24 || at < 2) continue;
                const auto words = text.substr(open + 1, at - open - 2);
                if (words.starts_with("gitany")) pointed.insert(words.substr(6));
            }
        };
        collect(root_sheet.out);
        for (const auto& sub : subs) {
            const auto name = sub["name"].get<std::string>();
            collect(run(sheet_argv(name, sub), env).out);
        }
        for (const auto& words : pointed) {
            std::vector<std::string> argv{"--agent-skill-doc"};
            if (!words.empty()) argv.insert(argv.begin(), words.substr(1));
            expect(fatal(e2e::succeeded(run(argv, env)))) << "gitany" << words << " --agent-skill-doc";
        }
    };

    "a bare tree still names what is missing, and where an agent reads on"_test = [] {
        const auto r = run({}, home_env(rehearsal_dir()));
        expect(fatal(!e2e::succeeded(r))) << show(r);
        expect(fatal(r.err.find("a subcommand is required") != std::string::npos)) << show(r);
        expect(fatal(r.err.find("--agent-skill-doc") != std::string::npos)) << show(r);
    };

    "every console example a sheet shows still runs, rehearsed"_test = [] {
        const auto env = home_env(rehearsal_dir());
        const auto tree = run({"schema", "--json"}, env);
        const auto j = nlohmann::json::parse(tree.out, nullptr, false);
        std::vector<std::pair<std::string, nlohmann::json>> sheets{{"root", nlohmann::json{}}};
        for (const auto& sub : j["data"]["tree"]["subcommands"]) {
            const auto name = sub["name"].get<std::string>();
            if (name != "completion") sheets.emplace_back(name, sub);
        }
        for (const auto& [name, node] : sheets) {
            const auto text = name == "root" ? run({"--agent-skill-doc"}, env) : run(sheet_argv(name, node), env);
            expect(fatal(e2e::succeeded(text))) << show(text);
            const auto home = rehearsal_dir();
            for (const auto& line : examples(text.out)) {
                auto args = words(line);
                // a tool command's work is not a request to plan: --dry-run is refused by
                // name there, and its example runs as the sheet wrote it
                const std::string_view command = args.empty() ? std::string_view{} : args.front() == "gitany" ? std::string_view(args.at(1)) : std::string_view(args.front());
                constexpr std::array<std::string_view, 9> tools{"auth", "config", "platforms", "schema", "history", "alias", "version", "self", "completion"};
                const bool tool = std::ranges::find(tools, command) != tools.end();
                if (!tool && std::ranges::find(args, std::string_view{"--dry-run"}) == args.end()) args.push_back("--dry-run");
                const auto r = run(args, home_env(home), home);
                expect(fatal(e2e::succeeded(r))) << show(r) << std::format("sheet {} line: {}", name, line);
            }
        }
    };
}};
