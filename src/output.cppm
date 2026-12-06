// gitany.output — the output contract (design §5). One module, one shape of
// truth: every command answers ONE document (json) or a stream of records
// (ndjson); human lines are rendered from the same normalized data and are
// NOT a contract.
//
// The schema is data (design §5.1): a field table per resource drives the
// projection (--fields), the JSON Schema `gitany schema` prints, the human
// columns and the test validator. No second list can drift.
//
// The sanitizer boundary (design §8.3) works per FIELD here: a string that still has
// a credential shape after scrubbing becomes "[redacted]" and its pointer is
// recorded in meta.redactions — the document stays parseable, where the first implementation
// replaced the whole line and broke the JSON.

module;

export module gitany.output;

import std;
import mcpplibs.os.stdio;
import mcpplibs.os.terminal;
import gitany.sanitize;
import gitany.backend;
import nlohmann.json;
namespace os = mcpplibs::os;

export namespace gitany::output {

// --- format ---------------------------------------------------------------------

inline constexpr std::string_view schema_version = "gitany.v1";

enum class Format : std::uint8_t { human, json, ndjson, raw };

inline std::string_view to_string(Format f) {
    switch (f) {
    case Format::human:  return "human";
    case Format::json:   return "json";
    case Format::ndjson: return "ndjson";
    case Format::raw:    return "raw";
    }
    return "human";
}

inline backend::Result<Format> parse_format(std::string_view word) {
    if (word == "human")  return Format::human;
    if (word == "json")   return Format::json;
    if (word == "ndjson") return Format::ndjson;
    if (word == "raw")    return Format::raw;
    return std::unexpected(backend::Error{
        backend::ErrCode::Usage, std::format("'{}' is not an output format (human, json, ndjson, raw)", word),
        "pass --output-format json (or ndjson for a stream)"});
}

// --- field tables (design §5.1) --------------------------------------------------------

enum class Class : std::uint8_t { base, expand };

struct Field {
    std::string_view name;
    std::string_view type; // "string" | "number" | "boolean" | "string|null" | "boolean|null" | "number|null" | "array" | "object"
    Class            cls = Class::base;
    std::string_view doc;
};

struct Resource {
    std::string_view          name;
    std::string_view          doc;
    std::span<const Field>    fields;
    std::span<const std::string_view> columns; // the human table's default columns, in order
};

namespace tables {

inline constexpr Field ref_fields[] = {
    {"name", "string", Class::base, "the tag or branch name"},
    {"sha", "string", Class::base, "the commit it points at"},
    {"protected", "boolean|null", Class::base, "whether the platform protects it"},
};
inline constexpr std::string_view ref_columns[] = {"name", "sha", "protected"};

inline constexpr Field commit_fields[] = {
    {"sha", "string", Class::base, "the commit id"},
    {"summary", "string|null", Class::base, "the first line of the message"},
    {"author", "string|null", Class::base, "the author's name as the platform states it"},
    {"date", "string|null", Class::base, "UTC RFC 3339"},
    {"url", "string|null", Class::base, "the page the platform serves for it"},
};
inline constexpr std::string_view commit_columns[] = {"sha", "date", "author", "summary"};

inline constexpr Field release_fields[] = {
    {"id", "string|null", Class::base, "the platform's release id"},
    {"tag", "string", Class::base, "the tag"},
    {"name", "string|null", Class::base, "the title"},
    {"draft", "boolean|null", Class::base, ""},
    {"prerelease", "boolean|null", Class::base, ""},
    {"created_at", "string|null", Class::base, "UTC RFC 3339"},
    {"published_at", "string|null", Class::base, "UTC RFC 3339"},
    {"url", "string|null", Class::base, "the release page"},
    {"body", "string|null", Class::base, "the notes"},
};
inline constexpr std::string_view release_columns[] = {"tag", "published_at", "name", "draft", "prerelease"};

inline constexpr Field asset_fields[] = {
    {"id", "string|null", Class::base, "the platform's asset id"},
    {"name", "string", Class::base, "the file name"},
    {"size", "number|null", Class::base, "bytes"},
    {"digest", "string|null", Class::base, "the platform's sha256, without the sha256: prefix; null when it states none"},
    {"url", "string|null", Class::base, "the download url"},
};
inline constexpr std::string_view asset_columns[] = {"name", "size", "url"};

inline constexpr Field discussion_fields[] = {
    {"id", "string|null", Class::base, "the platform's own id"},
    {"number", "string|null", Class::base, "what the web UI puts in the path"},
    {"title", "string|null", Class::base, ""},
    {"state", "string|null", Class::base, "open | closed | merged | other"},
    {"head", "string|null", Class::base, "pr: the source branch"},
    {"base", "string|null", Class::base, "pr: the target branch"},
    {"head_sha", "string|null", Class::base, "pr: the commit of the head"},
    {"merged", "boolean|null", Class::base, "pr: whether it was merged"},
    {"labels", "array", Class::base, "the labels' names, as the platform orders them"},
    {"url", "string|null", Class::base, ""},
    {"created_at", "string|null", Class::base, "UTC RFC 3339"},
    {"updated_at", "string|null", Class::base, "UTC RFC 3339"},
    {"body", "string|null", Class::base, "the text, as written"},
};
inline constexpr std::string_view pr_columns[]        = {"number", "state", "title", "head", "base", "user"};
inline constexpr std::string_view issue_columns[]     = {"number", "state", "title", "user"};

// A pull request is a discussion plus what review needs: draft, mergeability,
// and the change's size. A list states only `draft` (the platform's other
// fields are a get); a null is "not observed", never false.
inline constexpr Field pr_fields[] = {
    {"id", "string|null", Class::base, "the platform's own id"},
    {"number", "string|null", Class::base, "what the web UI puts in the path"},
    {"title", "string|null", Class::base, ""},
    {"state", "string|null", Class::base, "open | closed | merged | other"},
    {"user", "string|null", Class::base, "who opened it"},
    {"head", "string|null", Class::base, "the source branch"},
    {"base", "string|null", Class::base, "the target branch"},
    {"head_sha", "string|null", Class::base, "the commit of the head"},
    {"base_sha", "string|null", Class::base, "the commit of the base the change was made against"},
    {"head_repo", "string|null", Class::base, "owner/name of the repository the head lives in (a fork's, not the base's); null when it was deleted or the platform names none"},
    {"maintainer_can_modify", "boolean|null", Class::base, "whether the platform lets the base's maintainers push to the head; null = not observed (a list never states it)"},
    {"merged", "boolean|null", Class::base, "whether it was merged"},
    {"draft", "boolean|null", Class::base, "whether the platform calls it a draft"},
    {"mergeable", "boolean|null", Class::base, "null = the platform has not said"},
    {"merge_state", "string|null", Class::base, "clean | conflict | blocked | behind | draft | unstable | unknown | other"},
    {"files_changed", "number|null", Class::base, "how many files the change touches"},
    {"commits", "number|null", Class::base, "how many commits the head adds"},
    {"labels", "array", Class::base, "the labels' names, as the platform orders them"},
    {"url", "string|null", Class::base, ""},
    {"created_at", "string|null", Class::base, "UTC RFC 3339"},
    {"updated_at", "string|null", Class::base, "UTC RFC 3339"},
    {"body", "string|null", Class::base, "the text, as written"},
};

inline constexpr Field file_fields[] = {
    {"path", "string", Class::base, "the file's path after the change"},
    {"previous_path", "string|null", Class::base, "where a rename came from"},
    {"status", "string", Class::base, "added | modified | removed | renamed | copied | changed | other"},
    {"additions", "number|null", Class::base, "lines added"},
    {"deletions", "number|null", Class::base, "lines deleted"},
    {"changes", "number|null", Class::base, "lines changed"},
};
inline constexpr std::string_view file_columns[] = {"path", "status", "additions", "deletions"};

inline constexpr Field review_fields[] = {
    {"user", "string|null", Class::base, "who reviewed"},
    {"state", "string", Class::base, "approved | changes_requested | commented | pending | dismissed | other"},
    {"submitted_at", "string|null", Class::base, "UTC RFC 3339"},
    {"body", "string|null", Class::base, "the review's text"},
};
inline constexpr std::string_view review_columns[] = {"user", "state", "submitted_at"};

inline constexpr Field repo_fields[] = {
    {"id", "string|null", Class::base, "the platform's repository id"},
    {"name", "string", Class::base, ""},
    {"owner", "string|null", Class::base, "the owner (a user or an organization)"},
    {"full_name", "string|null", Class::base, "owner/name"},
    {"private", "boolean|null", Class::base, ""},
    {"visibility", "string|null", Class::base, "the platform's word: public, private, internal…"},
    {"description", "string|null", Class::base, ""},
    {"url", "string|null", Class::base, ""},
    {"archived", "boolean|null", Class::base, ""},
    {"default_branch", "string|null", Class::base, ""},
};
inline constexpr std::string_view repo_columns[] = {"full_name", "visibility", "default_branch", "description"};

inline constexpr Field compare_fields[] = {
    {"status", "string|null", Class::base, "ahead | behind | identical | diverged (github's words; null where not stated)"},
    {"ahead", "number|null", Class::base, "commits head adds"},
    {"behind", "number|null", Class::base, "commits base adds"},
    {"commits", "array", Class::base, "the commits head adds, each a commit object"},
};
inline constexpr std::string_view compare_columns[] = {"status", "ahead", "behind"};

inline constexpr Field comment_fields[] = {
    {"id", "string|null", Class::base, ""},
    {"body", "string", Class::base, "the text"},
    {"user", "string|null", Class::base, "the author's login"},
    {"created_at", "string|null", Class::base, "UTC RFC 3339"},
    {"url", "string|null", Class::base, ""},
};
inline constexpr std::string_view comment_columns[] = {"id", "user", "created_at", "body"};

inline constexpr Field label_fields[] = {
    {"id", "string|null", Class::base, ""},
    {"name", "string", Class::base, ""},
    {"color", "string|null", Class::base, "the platform's color code"},
    {"description", "string|null", Class::base, ""},
};
inline constexpr std::string_view label_columns[] = {"name", "color", "description"};

inline constexpr Field milestone_fields[] = {
    {"id", "string|null", Class::base, ""},
    {"number", "string|null", Class::base, ""},
    {"title", "string|null", Class::base, ""},
    {"state", "string|null", Class::base, "open | closed | other"},
    {"due_on", "string|null", Class::base, "UTC RFC 3339"},
};
inline constexpr std::string_view milestone_columns[] = {"number", "title", "state", "due_on"};

// (design §3.1): one shape across kinds. `code` answers kind, repo, path
// and url (search hits carry no stable id or time); the other kinds fill
// id/title/updated_at and leave path null.
inline constexpr Field search_result_fields[] = {
    {"kind", "string", Class::base, "repo | issue | pr | code"},
    {"id", "string|null", Class::base, "the object's id, as the platform's string spells it"},
    {"title", "string|null", Class::base, "the repository's full name, or the object's title"},
    {"repo", "string|null", Class::base, "owner/repo the hit belongs to"},
    {"path", "string|null", Class::base, "the file's path (code hits)"},
    {"url", "string|null", Class::base, "the hit's web url"},
    {"updated_at", "string|null", Class::base, "UTC RFC 3339"},
};
inline constexpr std::string_view search_result_columns[] = {"kind", "title", "repo", "url"};

// (design §3.1): one execution across platforms. `duration_s` is what the
// platform states (gitlab states seconds; github states the two timestamps an
// agent can subtract) and reads null where none is stated.
inline constexpr Field run_fields[] = {
    {"id", "string", Class::base, "the execution's id, as the platform's string spells it"},
    {"workflow", "string|null", Class::base, "the CI definition that ran"},
    {"status", "string", Class::base, "queued | running | done"},
    {"conclusion", "string|null", Class::base, "success | failure | cancelled | skipped | none, or the platform's own word"},
    {"branch", "string|null", Class::base, "the ref the run was for"},
    {"sha", "string|null", Class::base, "the commit the run was on"},
    {"url", "string|null", Class::base, "the run's web url"},
    {"created_at", "string|null", Class::base, "UTC RFC 3339"},
    {"duration_s", "number|null", Class::base, "the seconds the platform states, or from its start and last update once done"},
    {"event", "string|null", Class::base, "what started it, as the platform names the trigger (push, pull_request, schedule, …)"},
    {"head_repo", "string|null", Class::base, "owner/repo the run's commit came from (a fork's, for a pull request from one)"},
    {"workflow_path", "string|null", Class::base, "the definition file's path in the repository"},
    {"attempt", "number|null", Class::base, "which attempt of the run this is (1 = the first)"},
    {"jobs", "array", Class::base, "the run's jobs, each a job object (run view; absent where the platform lists none)"},
};
inline constexpr std::string_view run_columns[] = {"id", "workflow", "status", "conclusion", "branch", "sha", "created_at"};
// One job of a run: the same status and conclusion as the run, the two
// timestamps a job states.
inline constexpr Field job_fields[] = {
    {"id", "string|null", Class::base, "the platform's job id"},
    {"name", "string|null", Class::base, "the job's name, as the platform states it"},
    {"status", "string", Class::base, "queued | running | done"},
    {"conclusion", "string|null", Class::base, "success | failure | cancelled | skipped | none, or the platform's own word"},
    {"started_at", "string|null", Class::base, "UTC RFC 3339"},
    {"completed_at", "string|null", Class::base, "UTC RFC 3339"},
    {"url", "string|null", Class::base, "the job's web url"},
};
inline constexpr std::string_view job_columns[] = {"id", "name", "status", "conclusion"};
// One check of a commit: a check run or a commit status, in the run's vocabulary.
inline constexpr Field check_fields[] = {
    {"name", "string|null", Class::base, "the check's name (a status: its context)"},
    {"status", "string", Class::base, "queued | running | done"},
    {"conclusion", "string|null", Class::base, "success | failure | cancelled | skipped | none, or the platform's own word"},
    {"url", "string|null", Class::base, "the page the platform serves for it"},
    {"started_at", "string|null", Class::base, "UTC RFC 3339"},
    {"completed_at", "string|null", Class::base, "UTC RFC 3339"},
};
inline constexpr std::string_view check_columns[] = {"name", "status", "conclusion", "url"};
inline constexpr Field artifact_fields[] = {
    {"id", "string|null", Class::base, "the artifact's id, as the platform's string spells it"},
    {"name", "string", Class::base, "the artifact's name"},
    {"digest", "string|null", Class::base, "the archive's sha256 as the platform states it (lowercase hex), else null"},
    {"expired", "boolean|null", Class::base, "true when the platform no longer keeps the archive"},
    {"size", "number|null", Class::base, "bytes"},
    {"url", "string|null", Class::base, "the archive download url the platform names"},
};
inline constexpr std::string_view artifact_columns[] = {"name", "size"};
// One file of a repository (file get): what the contents route states.
inline constexpr Field content_fields[] = {
    {"path", "string", Class::base, "the file's path from the repository's root"},
    {"ref", "string|null", Class::base, "the ref it was read at (null: the default branch)"},
    {"sha", "string", Class::base, "its git blob id: what file put --expect-sha names"},
    {"size", "number", Class::base, "bytes"},
    {"text", "string|null", Class::base, "the bytes as text when they are UTF-8 without a NUL, else null (file get -o writes them)"},
};
inline constexpr std::string_view content_columns[] = {"path", "sha", "size"};
inline constexpr Field workflow_fields[] = {
    {"id", "string", Class::base, "the workflow's id, as the platform's string spells it"},
    {"name", "string|null", Class::base, "its name"},
    {"path", "string|null", Class::base, "the definition file's path in the repository"},
    {"state", "string|null", Class::base, "active | disabled | …, as the platform states"},
    {"url", "string|null", Class::base, "its web url"},
};
inline constexpr std::string_view workflow_columns[] = {"id", "name", "path", "state"};
// gitany#33: a person of a repository, an organization or a team, and an invitation not yet
// answered. `role` is gitany's word (repository: read | triage | write | maintain | admin;
// organization: member | owner; team: member | maintainer), null for a word the vocabulary does
// not hold; `native_role` is always the platform's own word.
inline constexpr Field member_fields[] = {
    {"login", "string", Class::base, "the person's login"},
    {"id", "string|null", Class::base, "the platform's id for the person"},
    {"role", "string|null", Class::base, "gitany's word for the role (null: the platform's word is none of the vocabulary's, see native_role)"},
    {"native_role", "string|null", Class::base, "the platform's own word for the role"},
    {"source", "string|null", Class::base, "where the role comes from: direct | team:<slug> | org | group:<path> (null: the platform does not say)"},
    {"state", "string|null", Class::base, "active, or pending (invited, not yet answered)"},
};
inline constexpr std::string_view member_columns[] = {"login", "role", "source", "state"};
inline constexpr Field invitation_fields[] = {
    {"id", "string", Class::base, "the invitation's id: what member cancel-invitation takes"},
    {"login", "string|null", Class::base, "the invited person's login (null: invited by e-mail)"},
    {"role", "string|null", Class::base, "gitany's word for the role it grants"},
    {"native_role", "string|null", Class::base, "the platform's own word for it"},
    {"inviter", "string|null", Class::base, "who invited"},
    {"created_at", "string|null", Class::base, "when (UTC)"},
    {"expired", "boolean|null", Class::base, "true when the platform says it has expired"},
};
inline constexpr std::string_view invitation_columns[] = {"id", "login", "role", "created_at"};

} // namespace tables

inline constexpr Resource resources[] = {
    {"ref", "a tag or a branch", tables::ref_fields, tables::ref_columns},
    {"commit", "a commit", tables::commit_fields, tables::commit_columns},
    {"release", "a release", tables::release_fields, tables::release_columns},
    {"asset", "an asset of a release", tables::asset_fields, tables::asset_columns},
    {"pr", "a pull request (GitLab: a merge request)", tables::pr_fields, tables::pr_columns},
    {"file", "one file of a pull request's change", tables::file_fields, tables::file_columns},
    {"review", "one review of a pull request", tables::review_fields, tables::review_columns},
    {"issue", "an issue", tables::discussion_fields, tables::issue_columns},
    {"repo", "a repository", tables::repo_fields, tables::repo_columns},
    {"compare", "two refs compared", tables::compare_fields, tables::compare_columns},
    {"comment", "a comment on a pull request or an issue", tables::comment_fields, tables::comment_columns},
    {"label", "a label", tables::label_fields, tables::label_columns},
    {"milestone", "a milestone", tables::milestone_fields, tables::milestone_columns},
    {"search_result", "one hit of a search", tables::search_result_fields, tables::search_result_columns},
    {"run", "one CI execution", tables::run_fields, tables::run_columns},
    {"artifact", "an artifact of a run", tables::artifact_fields, tables::artifact_columns},
    {"content", "one file of a repository at a ref", tables::content_fields, tables::content_columns},
    {"workflow", "a CI definition", tables::workflow_fields, tables::workflow_columns},
    {"job", "one job of a run", tables::job_fields, tables::job_columns},
    {"check", "one check of a commit", tables::check_fields, tables::check_columns},
    {"member", "a person of a repository, an organization or a team, with the role", tables::member_fields, tables::member_columns},
    {"invitation", "an invitation not yet answered", tables::invitation_fields, tables::invitation_columns},
};

inline const Resource* resource(std::string_view name) {
    for (const auto& r : resources)
        if (r.name == name) return &r;
    return nullptr;
}

inline std::span<const Field> fields_of(std::string_view name) {
    const auto* r = resource(name);
    return r ? r->fields : std::span<const Field>{};
}

// The selected field names: the request's subset (in the table's order), or
// every base field. An unknown name is a usage error that lists the table.
inline backend::Result<std::vector<std::string>> select_fields(std::string_view resource_name,
                                                               const std::vector<std::string>& requested) {
    std::vector<std::string> out;
    if (requested.empty()) {
        for (const auto& f : fields_of(resource_name))
            if (f.cls == Class::base) out.emplace_back(f.name);
        return out;
    }
    for (const auto& name : requested) {
        const Field* found = nullptr;
        for (const auto& f : fields_of(resource_name))
            if (f.name == name) found = &f;
        if (!found) {
            std::string known;
            for (const auto& f : fields_of(resource_name)) known += (known.empty() ? "" : ", ") + std::string(f.name);
            return std::unexpected(backend::Error{
                backend::ErrCode::Usage, std::format("unknown field '{}' for a {}", name, resource_name),
                "pass --fields list to see them (" + known + ")"});
        }
        if (std::ranges::find(out, name) == out.end()) out.push_back(name);
    }
    // the table's order is the contract, not the request's
    std::vector<std::string> ordered;
    for (const auto& f : fields_of(resource_name))
        if (std::ranges::find(out, std::string(f.name)) != out.end()) ordered.emplace_back(f.name);
    return ordered;
}

// One normalized object, projected to `fields`.
inline nlohmann::json project(const nlohmann::json& item, std::span<const std::string> fields) {
    nlohmann::json out = nlohmann::json::object();
    for (const auto& f : fields) out[f] = item.is_object() && item.contains(f) ? item[f] : nlohmann::json(nullptr);
    return out;
}

// `--fields list`: name, type, class and doc, one per line.
inline std::string fields_listing(std::string_view resource_name) {
    std::string out;
    for (const auto& f : fields_of(resource_name))
        out += std::format("{:<16} {:<14} {:<6} {}\n", f.name, f.type, f.cls == Class::base ? "base" : "expand", f.doc);
    return out;
}

// --- JSON Schema (design §5.1) ---------------------------------------------------------

namespace detail {

inline nlohmann::json schema_type(std::string_view type) {
    // "string|null" -> {"type": ["string", "null"]}
    const auto bar = type.find('|');
    if (bar == std::string_view::npos) return nlohmann::json(std::string(type));
    return nlohmann::json::array({std::string(type.substr(0, bar)), std::string(type.substr(bar + 1))});
}

} // namespace detail

// The schema of one normalized object of a resource (draft 2020-12).
inline nlohmann::json item_schema(std::string_view resource_name) {
    nlohmann::json properties = nlohmann::json::object();
    nlohmann::json required   = nlohmann::json::array();
    for (const auto& f : fields_of(resource_name)) {
        nlohmann::json p;
        if (f.name == "commits") {
            p = {{"type", "array"}, {"items", item_schema("commit")}};
        } else {
            p = {{"type", detail::schema_type(f.type)}};
        }
        if (!f.doc.empty()) p["description"] = std::string(f.doc);
        properties[std::string(f.name)] = std::move(p);
        required.push_back(std::string(f.name));
    }
    return {{"$schema", "https://json-schema.org/draft/2020-12/schema"},
            {"title", std::string(resource_name)},
            {"type", "object"},
            {"properties", std::move(properties)},
            {"required", std::move(required)},
            {"additionalProperties", false}};
}

// The `data` of a command: an array of a resource, one resource object, or one
// of the special shapes (`shape` names it).
namespace detail {

inline nlohmann::json obj_schema(std::initializer_list<std::pair<std::string, nlohmann::json>> properties,
                                 std::initializer_list<std::string> required, bool closed = false) {
    nlohmann::json s;
    s["type"] = "object";
    s["properties"] = nlohmann::json::object();
    for (const auto& [k, v] : properties) s["properties"][k] = v;
    s["required"] = nlohmann::json::array();
    for (const auto& k : required) s["required"].push_back(k);
    s["additionalProperties"] = !closed;
    return s;
}
inline nlohmann::json t(std::string_view type) { return nlohmann::json(std::string(type)); }
inline nlohmann::json nullable(nlohmann::json schema) {
    if (schema.is_string()) return nlohmann::json::array({schema, "null"});
    return schema;
}
inline nlohmann::json array_of(nlohmann::json items) {
    nlohmann::json s;
    s["type"]  = "array";
    s["items"] = std::move(items);
    return s;
}

} // namespace detail

inline nlohmann::json data_schema(std::string_view shape) {
    if (shape.ends_with("[]")) return detail::array_of(item_schema(shape.substr(0, shape.size() - 2)));
    if (resource(shape)) return item_schema(shape);
    if (shape == "none") return nlohmann::json("null");
    if (shape == "action") {
        // a write verb's answer: what acted, and what happened
        nlohmann::json action;
        action["type"]  = "string";
        action["enum"]  = {"created", "found", "deleted", "updated", "merged", "closed", "reopened", "archived", "unarchived", "unchanged", "downloaded",
                           // what a verb through a row did (schema::verb_outcomes): a comment, labels, a branch update asked for,
                           // a run cancelled, retried or started
                           "commented", "labeled", "requested", "retried", "started",
                           // member add | remove | cancel-invitation (gitany#33); `cancelled` is a run's too
                           "invited", "added", "skipped", "removed", "uninvited", "absent", "inherited", "cancelled"};
        // what a verb names besides: a ref's or a file's sha, the commit a file put made, a download's bytes and where they went;
        // a member's login, scope, target, role (gitany's word; null for a custom role), the role before, the platform's word,
        // state, where the role comes from and the invitation's id
        return detail::obj_schema({{"action", action}, {"kind", detail::t("string")}, {"name", detail::t("string")},
                                   {"login", detail::t("string")}, {"scope", detail::t("string")}, {"target", detail::t("string")},
                                   {"role", detail::nullable(detail::t("string"))}, {"previous_role", detail::nullable(detail::t("string"))},
                                   {"native_role", detail::nullable(detail::t("string"))}, {"state", detail::t("string")},
                                   {"source", detail::nullable(detail::t("string"))}, {"invitation", detail::nullable(detail::t("string"))},
                                   {"number", detail::t("string")}, {"tag", detail::t("string")}, {"file", detail::t("string")},
                                   {"owner", detail::t("string")}, {"repo", detail::t("string")}, {"platform", detail::t("string")},
                                   {"path", detail::t("string")}, {"sha", detail::t("string")},
                                   {"commit", detail::nullable(detail::t("string"))}, {"branch", detail::nullable(detail::t("string"))},
                                   {"jobs", detail::t("integer")},
                                   {"bytes", detail::t("integer")}, {"out", detail::t("string")}},
                                  {"action"});
    }
    if (shape == "requests") { // --dry-run: the plan, no credentials
        return detail::array_of(detail::obj_schema({{"method", detail::t("string")}, {"url", detail::t("string")},
                                                    {"header_names", detail::array_of(detail::t("string"))},
                                                    {"body_bytes", detail::t("integer")}},
                                                   {"method", "url", "header_names", "body_bytes"}, true));
    }
    if (shape == "upload") {
        return detail::array_of(detail::obj_schema({{"file", detail::t("string")}, {"bytes", detail::t("integer")},
                                                    {"url", detail::nullable(detail::t("string"))}},
                                                   {"file", "bytes", "url"}, true));
    }
    if (shape == "download") { // run download: one archive per artifact
        return detail::array_of(detail::obj_schema({{"name", detail::t("string")}, {"id", detail::t("string")},
                                                    {"file", detail::nullable(detail::t("string"))}, {"bytes", detail::t("integer")},
                                                    {"sha256", detail::nullable(detail::t("string"))}, {"expired", detail::t("boolean")}},
                                                   {"name", "id", "file", "bytes", "sha256", "expired"}, true));
    }
    if (shape == "verify") {
        nlohmann::json read_error = detail::obj_schema({{"kind", detail::t("string")}, {"http", detail::t("integer")}, {"message", detail::t("string")}},
                                                       {"kind", "http", "message"}, true);
        nlohmann::json row = detail::obj_schema({{"file", detail::t("string")}, {"expected", detail::nullable(detail::t("string"))},
                                                 {"actual", detail::nullable(detail::t("string"))}, {"match", detail::t("boolean")},
                                                 {"xxh64_expected", detail::t("string")}, {"xxh64_actual", detail::t("string")},
                                                 {"error", read_error}},
                                                {"file", "expected", "actual", "match"}, true);
        return detail::obj_schema({{"ok", detail::t("boolean")}, {"rows", detail::array_of(std::move(row))}}, {"ok", "rows"}, true);
    }
    if (shape == "steps") {
        nlohmann::json error;
        error["type"]       = "object";
        error["properties"] = {{"kind", detail::t("string")}, {"message", detail::t("string")}, {"http", detail::t("integer")}};
        nlohmann::json step = detail::obj_schema(
            {{"index", detail::t("integer")}, {"op", detail::t("string")}, {"platform", detail::t("string")},
             {"account", detail::t("string")}, {"target", detail::t("object")}, {"file", detail::t("string")},
             {"ok", detail::t("boolean")}, {"status", detail::t("string")}, {"detail", detail::t("string")}, {"error", error},
             {"result", detail::t("string")}},
            {"index", "op", "platform", "ok", "status", "detail", "result"}, true);
        return detail::obj_schema({{"steps", detail::array_of(std::move(step))}}, {"steps"}, true);
    }
    // the platform's own JSON (api), or an auth/config/history row
    return detail::obj_schema({}, {});
}

// The whole document's schema.
inline nlohmann::json envelope_schema(std::string_view shape) {
    nlohmann::json kind;
    kind["type"] = "string";
    kind["enum"] = {"usage", "config", "auth", "rate_limit", "remote", "not_found", "conflict", "verify", "internal", "unsupported", "timeout"};
    nlohmann::json exit_codes;
    exit_codes["type"] = "integer";
    exit_codes["enum"] = {1, 2, 3, 4, 5, 6, 7, 8};
    nlohmann::json retry_after;
    retry_after["type"]      = "integer";
    retry_after["nullable"]  = true;
    nlohmann::json error = detail::obj_schema(
        {{"kind", kind}, {"exit", exit_codes}, {"http", detail::t("integer")}, {"message", detail::t("string")},
         {"remedy", detail::t("string")}, {"platform", detail::t("string")}, {"uncertain", detail::t("boolean")},
         {"planned", detail::t("boolean")}, {"permissions", detail::t("string")},
         {"retry_after", retry_after}},
        {"kind", "exit", "message", "remedy"}, true);
    nlohmann::json target, pagination, rate_limit;
    target["type"]     = {"object", "null"};
    pagination["type"] = {"object", "null"};
    rate_limit["type"] = {"object", "null"};
    nlohmann::json meta = detail::obj_schema(
        {{"command", detail::t("string")}, {"platform", detail::t("string")}, {"account", detail::t("string")},
         {"host", detail::t("string")}, {"target", target}, {"pagination", pagination}, {"rate_limit", rate_limit},
         {"degradations", detail::array_of(detail::t("string"))}, {"redactions", detail::array_of(detail::t("string"))},
         {"duration_ms", detail::t("integer")}, {"dry_run", detail::t("boolean")}},
        {"command", "degradations", "redactions", "dry_run"}, true);
    // a failed run carries no data: data is null whenever ok is false
    nlohmann::json data = data_schema(shape);
    if (data.contains("type") && data["type"].is_string()) data["type"] = {data["type"], "null"};
    nlohmann::json schema_version_const = schema_version;
    nlohmann::json doc = detail::obj_schema(
        {{"schema", {{"const", schema_version_const}}}, {"run", detail::t("string")}, {"ok", detail::t("boolean")},
         {"data", std::move(data)}, {"error", {{"type", {"object", "null"}}, {"properties", error["properties"]},
                                                  {"required", error["required"]}, {"additionalProperties", false}}},
         {"meta", std::move(meta)}},
        {"schema", "run", "ok", "data", "error", "meta"}, true);
    doc["$schema"] = "https://json-schema.org/draft/2020-12/schema";
    doc["title"]   = std::format("gitany.v1 envelope ({})", shape);
    return doc;
}

// A minimal validator for the schemas this module writes: type (and a type
// list), const, enum, properties/required/additionalProperties, items,
// nullable. The first problem is returned as text, with its pointer; nothing
// when valid.
namespace detail {
inline std::optional<std::string> type_problem(const nlohmann::json& v, const std::string& t) {
    bool ok = t == "object" ? v.is_object()
            : t == "array"   ? v.is_array()
            : t == "string"  ? v.is_string()
            : t == "integer" ? v.is_number_integer()
            : t == "number"  ? v.is_number()
            : t == "boolean" ? v.is_boolean()
            : t == "null"    ? v.is_null()
                             : true;
    if (ok) return std::nullopt;
    return std::format("expected type {}, got {}", t, v.is_null() ? "null" : v.type_name());
}
inline std::optional<std::string> validate_at(const nlohmann::json& doc, const nlohmann::json& schema, std::string pointer) {
    if (schema.contains("nullable") && schema["nullable"].get<bool>() && doc.is_null()) return std::nullopt;
    if (schema.contains("type")) {
        const auto& t = schema["type"];
        if (t.is_array()) {
            bool any = false;
            for (const auto& one : t) any = any || !type_problem(doc, one.get<std::string>());
            if (!any) return std::format("{}: expected type {}, got {}", pointer, t.dump(), doc.is_null() ? "null" : doc.type_name());
        } else if (auto why = type_problem(doc, t.get<std::string>())) return std::format("{}: {}", pointer, *why);
    }
    if (schema.contains("const") && doc != schema["const"])
        return std::format("{}: expected {}, got {}", pointer, schema["const"].dump(), doc.dump());
    if (schema.contains("enum") && std::ranges::find(schema["enum"], doc) == schema["enum"].end())
        return std::format("{}: {} is not one of {}", pointer, doc.dump(), schema["enum"].dump());
    if (schema.contains("properties") && doc.is_object()) {
        for (auto it = schema["properties"].begin(); it != schema["properties"].end(); ++it)
            if (auto why = validate_at(doc.value(it.key(), nlohmann::json(nullptr)), it.value(), pointer + "/" + it.key())) return why;
        if (schema.contains("required"))
            for (const auto& key : schema["required"])
                if (!doc.contains(key.get<std::string>())) return std::format("{}: required key '{}' missing", pointer, key.get<std::string>());
        if (schema.value("additionalProperties", true) == false)
            for (auto it = doc.begin(); it != doc.end(); ++it)
                if (!schema["properties"].contains(it.key())) return std::format("{}: unexpected key '{}'", pointer, it.key());
    }
    if (schema.contains("items") && doc.is_array())
        for (std::size_t i = 0; i < doc.size(); ++i)
            if (auto why = validate_at(doc[i], schema["items"], std::format("{}/{}", pointer, i))) return why;
    return std::nullopt;
}
} // namespace detail

inline std::optional<std::string> validate(const nlohmann::json& doc, const nlohmann::json& schema) {
    return detail::validate_at(doc, schema, "");
}

// --- the envelope (design §5.1, §5.2) --------------------------------------------------

struct Pagination {
    long limit = 0;
    long page  = 1;
    long count = 0;
    bool has_more = false;
};

struct RateLimit {
    std::optional<long>        limit;
    std::optional<long>        remaining;
    std::optional<std::string> reset_at;
};

struct Meta {
    std::string                 command;     // "release.list"
    std::string                 backend;     // "" until an account resolved
    std::string                 account;
    std::string                 host;
    nlohmann::json              target = nullptr;
    std::optional<Pagination>   pagination;
    std::optional<RateLimit>    rate_limit;
    std::vector<std::string>    degradations;
    long                        duration_ms = 0;
    bool                        dry_run     = false;
};

// The error object's content; built from a backend::Error and its exit.
struct ErrorOut {
    std::string kind;
    int         exit = 5;
    backend::Error error;
};

inline std::string kind_name(backend::ErrCode code) {
    switch (code) {
    case backend::ErrCode::Auth:     return "auth";
    case backend::ErrCode::RateLimit: return "rate_limit";
    case backend::ErrCode::Remote:   return "remote";
    case backend::ErrCode::Verify:   return "verify";
    case backend::ErrCode::Config:   return "config";
    case backend::ErrCode::Usage:    return "usage";
    case backend::ErrCode::NotFound: return "not_found";
    case backend::ErrCode::Conflict: return "conflict";
    case backend::ErrCode::Internal: return "internal";
    case backend::ErrCode::Unsupported: return "unsupported";
    case backend::ErrCode::Timeout:  return "timeout";
    }
    return "internal";
}

namespace detail {

// Every string of the document through the boundary; a residue becomes
// "[redacted]" and its pointer is recorded (design §8.3). A key is a string too
// the platform's own JSON (`api`) may name a member with
// the credential. Two members that scrub to one name are one.
inline void sanitize_json(nlohmann::json& j, std::string pointer, std::span<const std::string> secrets,
                          std::vector<std::string>& redactions) {
    if (j.is_string()) {
        const std::string cleaned = sanitize::scrub(sanitize::mask(j.get_ref<const std::string&>(), secrets));
        if (sanitize::has_credential_shape(cleaned)) {
            j = "[redacted]";
            redactions.push_back(pointer);
        } else j = cleaned;
        return;
    }
    if (j.is_array()) {
        for (std::size_t i = 0; i < j.size(); ++i) sanitize_json(j[i], std::format("{}/{}", pointer, i), secrets, redactions);
        return;
    }
    if (j.is_object()) {
        // a key cannot be changed in place: the object is rebuilt over its keys
        nlohmann::json out = nlohmann::json::object();
        for (auto it = j.begin(); it != j.end(); ++it) {
            std::string key = sanitize::scrub(sanitize::mask(it.key(), secrets));
            if (sanitize::has_credential_shape(key)) {
                key = "[redacted]";
                redactions.push_back(pointer); // the member is named by its parent: the key is the secret
            }
            out[std::move(key)] = std::move(it.value());
        }
        j = std::move(out);
        for (auto it = j.begin(); it != j.end(); ++it)
            sanitize_json(it.value(), pointer + "/" + it.key(), secrets, redactions);
    }
}

} // namespace detail

// The document: data (projected, unsanitized strings in), the error, the meta.
inline nlohmann::json envelope(std::string_view run, bool ok, nlohmann::json data, const std::optional<ErrorOut>& error,
                               const Meta& meta, std::span<const std::string> secrets) {
    nlohmann::json doc;
    doc["schema"] = schema_version;
    doc["run"]    = std::string(run);
    doc["ok"]     = ok;
    doc["data"]   = std::move(data);
    if (error) {
        nlohmann::json e;
        e["kind"]        = error->kind;
        e["exit"]        = error->exit;
        e["http"]        = error->error.http;
        e["message"]     = error->error.message;
        e["remedy"]      = error->error.remedy;
        e["platform"]     = meta.backend;
        e["uncertain"]   = error->error.uncertain;
        e["planned"]     = error->error.planned;
        if (!error->error.permissions.empty()) e["permissions"] = error->error.permissions; // what the platform said the token lacks, as it spelled it
        e["retry_after"] = error->error.retry_after.count() > 0 ? nlohmann::json(error->error.retry_after.count()) : nlohmann::json(nullptr);
        doc["error"] = std::move(e);
    } else {
        doc["error"] = nullptr;
    }
    nlohmann::json m;
    m["command"]      = meta.command;
    m["platform"]      = meta.backend;
    m["account"]      = meta.account;
    m["host"]         = meta.host;
    m["target"]       = meta.target;
    if (meta.pagination) {
        m["pagination"] = {{"limit", meta.pagination->limit}, {"page", meta.pagination->page},
                           {"count", meta.pagination->count}, {"has_more", meta.pagination->has_more}};
    } else m["pagination"] = nullptr;
    if (meta.rate_limit) {
        nlohmann::json rl;
        rl["limit"]     = meta.rate_limit->limit ? nlohmann::json(*meta.rate_limit->limit) : nlohmann::json(nullptr);
        rl["remaining"] = meta.rate_limit->remaining ? nlohmann::json(*meta.rate_limit->remaining) : nlohmann::json(nullptr);
        rl["reset_at"]  = meta.rate_limit->reset_at ? nlohmann::json(*meta.rate_limit->reset_at) : nlohmann::json(nullptr);
        m["rate_limit"] = std::move(rl);
    } else m["rate_limit"] = nullptr;
    m["degradations"] = meta.degradations;
    m["duration_ms"]  = meta.duration_ms;
    m["dry_run"]      = meta.dry_run;
    doc["meta"]       = std::move(m);

    std::vector<std::string> redactions;
    detail::sanitize_json(doc["data"], "/data", secrets, redactions);
    if (doc["error"].is_object()) detail::sanitize_json(doc["error"], "/error", secrets, redactions);
    detail::sanitize_json(doc["meta"], "/meta", secrets, redactions);
    doc["meta"]["redactions"] = redactions;
    // The second net: a residue anywhere in the serialized document means a
    // field the walk did not see (a key, a number's spelling). Fail closed.
    if (sanitize::has_credential_shape(doc.dump())) {
        doc["data"] = "[redacted]";
        if (doc["error"].is_object()) doc["error"]["message"] = "[redacted]";
        doc["meta"]["redactions"] = nlohmann::json::array({"/data"});
    }
    return doc;
}

// One record through the boundary (an ndjson item, an event): the pointers
// of the fields it replaced.
inline std::vector<std::string> sanitize(nlohmann::json& doc, std::span<const std::string> secrets) {
    std::vector<std::string> redactions;
    detail::sanitize_json(doc, "", secrets, redactions);
    return redactions;
}

inline std::optional<ErrorOut> error_out(const backend::Error& e, int exit) {
    return ErrorOut{kind_name(e.code), exit, e};
}

inline std::string dump(const nlohmann::json& doc, bool pretty) {
    return pretty ? doc.dump(2) : doc.dump();
}

// --- ndjson (design §5.1) and events (design §5.3) --------------------------------------------

inline nlohmann::json item_record(const nlohmann::json& item) { return {{"type", "item"}, {"data", item}}; }
inline nlohmann::json step_record(const nlohmann::json& step, long index) {
    nlohmann::json r;
    r["type"]  = "step";
    r["index"] = index;
    r["data"]  = step;
    return r;
}
inline nlohmann::json end_record(const nlohmann::json& doc) {
    nlohmann::json r;
    r["type"]  = "end";
    r["ok"]    = doc["ok"];
    r["error"] = doc["error"];
    r["meta"]  = doc["meta"];
    return r;
}

// A diagnostic event on stderr: {"event": name, …}. Every string passes the
// boundary before it is serialized.
inline nlohmann::json event(std::string_view name, const nlohmann::json& fields, std::span<const std::string> secrets) {
    nlohmann::json e = fields.is_object() ? fields : nlohmann::json::object();
    std::vector<std::string> ignored;
    detail::sanitize_json(e, "", secrets, ignored);
    nlohmann::json out;
    out["event"] = std::string(name);
    if (e.is_object()) out.merge_patch(e);
    return out;
}

// --- human rendering (NOT a contract) -------------------------------------------

inline bool stdout_is_tty() { return os::terminal::interactive(os::terminal::stream::out); }
inline bool stdin_is_tty() { return os::terminal::interactive(os::terminal::stream::in); }

// The document and the diagnostics leave as bytes, through mcpplibs.os.stdio:
// openkal's streams translate nothing on any system, so a document's lines end
// in "\n" everywhere (Windows' text mode would make each one "\r\n") and the
// e2e suite compares bytes. The C++ streams are flushed first, so a line
// written through them (a prompt, a diagnostic) keeps its place.
inline void write_stdout(std::string_view bytes) {
    std::cout.flush();
    (void)os::stdio::write_output(bytes);
}
inline void write_stderr(std::string_view bytes) {
    std::cerr.flush();
    (void)os::stdio::write_error(bytes);
}

// A cell: null "-", bool true/false, number as is, string as is (multi-line
// folded to its first line), array/object as compact JSON.
inline std::string human_value(const nlohmann::json& v) {
    if (v.is_null()) return "-";
    if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
    if (v.is_string()) {
        const auto& s = v.get_ref<const std::string&>();
        const auto nl = s.find_first_of("\r\n");
        return std::string(nl == std::string::npos ? std::string_view(s) : std::string_view(s).substr(0, nl));
    }
    if (v.is_number()) return v.dump();
    return v.dump();
}

// Rows of cells: `\t`-separated when not a TTY (awk-friendly), aligned to the
// widest cell when it is; a header line first.
inline std::vector<std::string> table(std::span<const std::string> columns,
                                      const std::vector<std::vector<std::string>>& rows, bool tty) {
    std::vector<std::string> out;
    if (columns.empty()) return out;
    std::vector<std::size_t> widths(columns.size());
    for (std::size_t i = 0; i < columns.size(); ++i) widths[i] = columns[i].size();
    if (tty)
        for (const auto& row : rows)
            for (std::size_t i = 0; i < columns.size() && i < row.size(); ++i) widths[i] = std::max(widths[i], row[i].size());
    const auto line = [&](const std::vector<std::string>& cells) {
        std::string s;
        for (std::size_t i = 0; i < columns.size(); ++i) {
            const auto& cell = i < cells.size() ? cells[i] : std::string();
            if (i) s += tty ? "  " : "\t";
            if (tty && i + 1 < columns.size()) s += cell + std::string(widths[i] - cell.size(), ' ');
            else s += cell;
        }
        out.push_back(s);
    };
    line(std::vector<std::string>(columns.begin(), columns.end()));
    for (const auto& row : rows) line(row);
    return out;
}

// "--time-format relative": an RFC 3339 or ISO text as "3h ago", "now"; the
// text itself when it does not read as a date.
inline std::string relative_time(std::string_view iso, std::chrono::system_clock::time_point now) {
    const auto then = backend::epoch_seconds(iso);
    if (!then) return std::string(iso);
    const auto now_s  = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
    const auto s      = now_s - *then;
    const auto ago    = [&](long long n, std::string_view unit) {
        return std::format("{} {}", n, unit == "min" ? (n == 1 ? "min" : "mins") : unit);
    };
    if (s < 0) return std::string(iso);
    if (s < 60) return "now";
    if (s < 3600) return ago(s / 60, "min");
    if (s < 86400) return ago(s / 3600, "h");
    if (s < 30 * 86400) return ago(s / 86400, "d");
    return std::string(iso);
}

} // namespace gitany::output
