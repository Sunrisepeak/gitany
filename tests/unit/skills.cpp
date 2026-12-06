// The skills the binary ships — docs/gitany-skills/<name>/SKILL.md, embedded by
// mcpplibs.mplugin.cmdline: each is a skill of the Agent Skills format, they
// cover the root and self command tables, their links resolve, and the word
// for a platform is never the banned one — the guards that keep them from
// rotting. The examples guard is tests/e2e/skills (it runs the program); this
// file owns the skills' contents as data.
import std;
import mcpplibs.mtest;

import gitany.agent_skills;
import gitany.schema;

using namespace mcpplibs::mtest;

namespace {

// The checkout this test runs in: the skills link repository files, so the
// guard resolves links against the root that holds mcpp.toml.
std::optional<std::filesystem::path> repo_root() {
    auto dir = std::filesystem::current_path();
    for (int depth = 0; depth < 8; ++depth) {
        if (std::filesystem::exists(dir / "mcpp.toml")) return dir;
        if (!dir.has_parent_path()) return std::nullopt;
        dir = dir.parent_path();
    }
    return std::nullopt;
}

// The skill's directory in the checkout: `gitany-pr` for pr, `gitany` for the
// root — the Agent Skills rule that a skill's name is its directory's.
std::string skill_name(std::string_view command) {
    return command == "root" ? "gitany" : std::format("gitany-{}", command);
}

} // namespace

UTest skills_suite{"agent skills", [] {

    "every skill is here and reads as a skill of the Agent Skills format"_test = [] {
        const auto keys = gitany::agent_skills::sheet_keys();
        expect(fatal(keys.size() >= 21)) << std::format("{} skills came in with the binary", keys.size());
        for (const auto& key : keys) {
            const auto command = key;
            auto        s      = gitany::agent_skills::sheet(command);
            expect(fatal(s.has_value() && !s->empty())) << key;
            // frontmatter, then instructions
            expect(fatal(s->starts_with("---\n"))) << std::format("{}: no frontmatter", key);
            expect(eq(gitany::agent_skills::frontmatter_field(*s, "name"), std::string_view{skill_name(command)}))
                << std::format("{}: the name is the directory's", key);
            const auto description = gitany::agent_skills::frontmatter_field(*s, "description");
            expect(fatal(!description.empty() && description.size() <= 1024)) << std::format("{}: the description says what and when", key);
            expect(fatal(description.find('|') == std::string_view::npos)) << std::format("{}: a pipe would break the index table", key);
            expect(fatal(gitany::agent_skills::body(*s).starts_with("# "))) << std::format("{}: {}", key, gitany::agent_skills::body(*s).substr(0, 24));
            expect(fatal(std::ranges::count(*s, '\n') + 1 <= 100)) << std::format("{}: a skill is under 100 lines", key);
            // The skills are embedded LF whatever the checkout put on disk
            // (build.mcpp): a CR in one is the CRLF checkout reaching the
            // binary, where it ended every console example's last word.
            expect(fatal(s->find('\r') == std::string_view::npos))
                << std::format("{}: a CR is embedded in the skill", key);
            // The word for a platform is "platform" (design §1.4): a skill that
            // says the banned name teaches an agent a word the program never answers to
            expect(eq(std::ranges::search(*s, std::string_view("forge"), [](char a, char b) { return std::tolower(a) == std::tolower(b); }).empty(), true))
                << std::format("{}: the banned word is in the skill", key);
            // the file in the checkout is where the format says it is
            if (const auto root = repo_root())
                expect(fatal(std::filesystem::exists(*root / "docs" / "gitany-skills" / skill_name(command) / "SKILL.md")))
                    << std::format("{}: no directory docs/gitany-skills/{} for it", key, skill_name(command));
        }
    };

    "a deeper command answers its top-level skill"_test = [] {
        auto pr     = gitany::agent_skills::sheet("pr.create");
        auto pr_top = gitany::agent_skills::sheet("pr");
        expect(fatal(pr.has_value() && pr_top.has_value()));
        expect(eq(pr->starts_with("---\n"), true)) << "the file, frontmatter and all";
        expect(eq(gitany::agent_skills::body(*pr).starts_with("# pr "), true));
        expect(eq(gitany::agent_skills::body(*pr), gitany::agent_skills::body(*pr_top)));
        expect(!gitany::agent_skills::sheet("no-such-command").has_value());
    };

    "the index names every root command but the root, with the description that says when"_test = [] {
        const auto index = gitany::agent_skills::index(gitany::schema::command_order());
        expect(fatal(index.starts_with("\n## The skills in this binary\n")));
        std::size_t rows = 0;
        for (const auto command : gitany::schema::command_order()) {
            const auto s = gitany::agent_skills::sheet(command);
            expect(fatal(s.has_value())) << command;
            expect(fatal(index.contains(std::format("| `gitany {} --agent-skill-doc` | {} | {} |", command, skill_name(command),
                                                   gitany::agent_skills::frontmatter_field(*s, "description")))))
                << std::format("{}: the index row", command);
            ++rows;
        }
        expect(eq(rows, std::size_t{22})) << rows;
        expect(eq(index.contains("| gitany |"), false)) << "the root is the skill the index follows";
        expect(eq(index.contains("| `gitany alias --agent-skill-doc`"), false)) << "a hidden alias is not in the root index";
    };

    "the help's order is one list: every command has a group and a sheet, every sheet a command, and the index reads in that order"_test = [] {
        const auto order = gitany::schema::command_order();
        expect(eq(order.size(), std::size_t{22})) << order.size() << "root commands";
        expect(fatal(!order.empty()));
        expect(order.front() == "api") << "the SUBCOMMANDS section, by name";
        std::vector<std::string_view> groups;
        for (const auto command : order) {
            const auto group = gitany::schema::group_of(command);
            expect(fatal(!group.empty())) << command << " sits in no section";
            if (groups.empty() || groups.back() != group) groups.push_back(group);
            expect(fatal(gitany::agent_skills::sheet(command).has_value())) << std::format("{}: a command with no sheet", command);
        }
        expect(eq(groups, gitany::schema::group_order())) << "section by section, as the table names them";
        // and no sheet without a command: the root and self tables, plus the
        // four hidden root aliases kept for scripts
        const auto self = gitany::schema::self_command_names();
        constexpr std::string_view hidden_aliases[]{"alias", "completion", "history", "version"};
        for (const auto& key : gitany::agent_skills::sheet_keys()) {
            if (key == "root") continue;
            const bool known = std::ranges::find(order, std::string_view(key)) != order.end()
                            || std::ranges::find(self, std::string_view(key)) != self.end()
                            || std::ranges::find(hidden_aliases, std::string_view(key)) != std::ranges::end(hidden_aliases);
            expect(fatal(known)) << key << " has a sheet but no command";
        }
        const auto index = gitany::agent_skills::index(order);
        std::size_t at   = 0;
        for (const auto command : order) {
            const auto row = index.find(std::format("| `gitany {} --agent-skill-doc` |", command), at);
            expect(fatal(row != std::string::npos)) << std::format("{}: the index names it, in the help's order", command);
            at = row + 1;
        }
    };

    "every link a skill makes resolves, from the skill's own directory"_test = [] {
        const auto root = repo_root();
        expect(fatal(root.has_value())) << "the guard runs inside a checkout";
        for (const auto& key : gitany::agent_skills::sheet_keys()) {
            const auto command = key;
            const auto s       = gitany::agent_skills::sheet(command);
            expect(fatal(s.has_value())) << key;
            const auto dir = *root / "docs" / "gitany-skills" / skill_name(command);
            for (std::size_t i = 0; i < s->size();) {
                const auto open = s->find("](", i);
                if (open == std::string_view::npos) break;
                const auto close = s->find(')', open);
                expect(fatal(close != std::string_view::npos)) << key;
                const auto target = s->substr(open + 2, close - open - 2);
                i                 = close + 1;
                if (target.starts_with("http://") || target.starts_with("https://") || target.starts_with("#") ||
                    target.empty())
                    continue;
                const auto resolved = dir / std::filesystem::path(target);
                expect(fatal(std::filesystem::exists(resolved)))
                    << std::format("{}: {} -> {} does not exist", key, target, resolved.string());
            }
        }
    };

    "a skill points at another skill by its command, and the command has a sheet"_test = [] {
        // A relative path to a sibling holds only inside the repository: an agent with the
        // binary alone could not open it, and the repository serves main's text, not this
        // binary's. Measured 2026-12-03: 138 such pointers across the 24 sheets.
        const auto keys = gitany::agent_skills::sheet_keys();
        const auto has  = [&](std::string_view command) { return std::ranges::find(keys, command) != keys.end(); };
        std::size_t pointers = 0;
        for (const auto& key : keys) {
            const auto s = gitany::agent_skills::sheet(key);
            expect(fatal(s.has_value())) << key;
            expect(s->find("](../gitany") == std::string_view::npos) << key << " points at a sibling skill by path";
            for (std::size_t at = 0; (at = s->find("--agent-skill-doc", at)) != std::string_view::npos; at += 17) {
                const auto open = s->rfind('`', at);
                if (open == std::string_view::npos || at - open > 24 || at < 2) continue;
                const auto words = s->substr(open + 1, at - open - 2);
                // prose that names the flag, and the root's `gitany <command> …` template, are not pointers
                if (!words.starts_with("gitany") || words.find('<') != std::string_view::npos) continue;
                const auto command = words.size() > 7 ? words.substr(7) : std::string_view{};
                expect(has(command.empty() ? std::string_view{"root"} : command))
                    << key << " names `gitany " << command << " --agent-skill-doc`, which has no sheet";
                ++pointers;
            }
        }
        expect(pointers > 100) << pointers << " pointers across the sheets";
    };
}};
