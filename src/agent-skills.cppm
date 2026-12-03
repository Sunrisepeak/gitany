// gitany.agent_skills — the skills the binary ships, rendered at build time
// into the generated module `gitany.skills`: one SKILL.md per first-level
// command under docs/gitany-skills/<gitany-command>/ and the root's. The
// build plugin scans, validates and writes the module; this unit imports it
// and registers cmdline's flag hook, so `gitany <anything>
// --agent-skill-doc` needs no account, no network, and no runtime file.
//
// The helpers below are the readers the repository's guards share with the
// flag: the table rows, the frontmatter and the index.

export module gitany.agent_skills;

import std;
import mcpplibs.cmdline;
import mcpplibs.cmdline.agent_skills;
import gitany.schema;
import gitany.skills;

namespace cl = mcpplibs::cmdline;

export namespace gitany::agent_skills {

// The sheet of one command path: the top-level word names the sheet ("pr" for
// "pr.create", "auth" for "auth.add", "self.auth" for a nested self sheet).
// nullopt names a command the tree grew without a sheet — the guards turn that
// into a red test, not a silent answer.
inline std::optional<std::string_view> sheet(std::string_view path) {
    const std::string_view key = path.substr(0, path.find('.'));
    for (const auto& row : gitany::skills::sheets)
        if (key == row.key) return std::string_view(reinterpret_cast<const char*>(row.data), row.size);
    return std::nullopt;
}

// The sheet keys, in build order ("root" first): the link guard walks them.
inline std::vector<std::string> sheet_keys() {
    std::vector<std::string> keys;
    keys.reserve(gitany::skills::sheets_size);
    for (const auto& row : gitany::skills::sheets) keys.emplace_back(row.key);
    return keys;
}

// The instructions and one frontmatter field: the two readers the guards share
// with the flag.
inline std::string_view body(std::string_view skill) {
    if (!skill.starts_with("---\n")) return skill;
    const auto end = skill.find("\n---\n", 4);
    if (end == std::string_view::npos) return skill;
    const auto rest = skill.substr(end + 5);
    const auto first = rest.find_first_not_of('\n');
    return first == std::string_view::npos ? std::string_view{} : rest.substr(first);
}

inline std::string_view frontmatter_field(std::string_view skill, std::string_view key) {
    if (!skill.starts_with("---\n")) return {};
    const auto end = skill.find("\n---\n", 4);
    if (end == std::string_view::npos) return {};
    const auto block = skill.substr(4, end - 4 + 1);
    for (std::size_t i = 0; i < block.size();) {
        const auto eol = block.find('\n', i);
        const auto line = block.substr(i, eol == std::string_view::npos ? std::string_view::npos : eol - i);
        i = eol == std::string_view::npos ? block.size() : eol + 1;
        if (!line.starts_with(key) || line.size() <= key.size() || line[key.size()] != ':') continue;
        const auto value = line.substr(key.size() + 1);
        const auto first = value.find_first_not_of(' ');
        return first == std::string_view::npos ? std::string_view{} : value.substr(first);
    }
    return {};
}

// The index that ends the root's answer: one row per root command, from the
// frontmatter, in the help's order.
inline std::string index(std::span<const std::string_view> commands) {
    std::string out = "\n## The skills in this binary\n\n| command | skill | use it when |\n|---|---|---|\n";
    for (const std::string_view command : commands) {
        const auto skill = sheet(command);
        if (!skill) continue;
        out += std::format("| `gitany {} --agent-skill-doc` | {} | {} |\n", command,
                           frontmatter_field(*skill, "name"), frontmatter_field(*skill, "description"));
    }
    return out;
}

// Register the flag on the built tree; cmdline's helper answers the generated
// table, appends the root/self index, and never touches a file.
inline void install(cl::App& app) {
    const auto names = [](const std::vector<std::string_view>& in) {
        std::vector<std::string> out;
        out.reserve(in.size());
        for (const auto name : in) out.emplace_back(name);
        return out;
    };
    cl::agent_skills::install_default(
        app, gitany::skills::sheets,
        {.root_commands = names(schema::root_command_names()), .self_commands = names(schema::self_command_names())});
}

} // namespace gitany::agent_skills
