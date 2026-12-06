// github adapter — REST v3, Bearer header (verified header-support class).
// Shapes from docs.github.com/en/rest (each row cites its page). The shapes a
// template cannot state stay functions:
//   POST   /orgs/{org}/repos or /user/repos          create under an owner or the user
//   POST   <release.upload_url minus {…}>?name=X    bytes as application/octet-stream
//   DELETE /repos/{owner}/{repo}/releases/{id}       the id comes from the fetched release
// Every other verb is an OpSpec row (design §4.2): method, path, query, body
// templates, the page style, and the field map from GitHub's JSON to gitany's
// normalized object. Plans are pure and credential-free: gitany.net injects the
// auth header.

export module gitany.backend:github;

import std;
import nlohmann.json;
import gitany.backend.model;

// The rows' tables. Not exported: the partition reaches them through ops().
namespace gitany::backend::github::rows {

using enum Conv;

// Every request carries the Accept and API version GitHub documents (REST
// reference › "API versions": 2022-11-28); a body also names its type.
constexpr Header accept[]       = {{"Accept", "application/vnd.github+json"}, {"X-GitHub-Api-Version", "2022-11-28"}};
constexpr Header accept_json[]   = {{"Accept", "application/vnd.github+json"}, {"X-GitHub-Api-Version", "2022-11-28"},
                                    {"Content-Type", "application/json"}};
// The raw media type: the file's own bytes, not a JSON object about them.
constexpr Header accept_raw[]    = {{"Accept", "application/vnd.github.raw+json"}, {"X-GitHub-Api-Version", "2022-11-28"}};
constexpr std::string_view list_query = "per_page={#limit}&page={#page}";

// the primitives (design §4.2): the shapes v0.2's plan closures stated in code.
constexpr Var ref_tag[]{Var{.name = "ref", .tmpl = "refs/tags/{name}"}};   // a ref is spelled around the name
constexpr Var ref_head[]{Var{.name = "ref", .tmpl = "refs/heads/{name}"}};
constexpr BodyField repo_update_fields[]{{"name", "name", "string"}, {"description", "description", "string"},
                                         {"private", "visibility", "bool", "private"}};   // xgit's --visibility private -> GitHub's `private: true`
// A body assembled from what was given: a flag the user passed is a member, one
// they did not pass is absent — the platform's default, never a value written here. The
// release create used to answer `--draft true` with a body that carried no draft, and the
// repository create answered `--visibility private` with `"private":false`.
constexpr BodyField repo_create_fields[]{{"name", "name", "string", "", true}, {"description", "description", "string"},
                                         {"private", "visibility", "bool", "private"}};
// The create carries `target_commitish` only when the tag does not exist yet
// (Releases › Create a release: "Unused if the Git tag already exists"); the
// edit carries `make_latest` as GitHub spells it, the word true or false.
constexpr BodyField release_create_fields[]{{"tag_name", "tag", "", "", true}, {"name", "title"}, {"body", "body"},
                                            {"draft", "draft", "bool", "true"}, {"prerelease", "prerelease", "bool", "true"},
                                            {"target_commitish", "target", "string"}};
constexpr BodyField release_edit_fields[]{{"name", "title"}, {"body", "body"}, {"draft", "draft", "bool", "true"},
                                          {"prerelease", "prerelease", "bool", "true"}, {"make_latest", "latest", "string"}};
// An edit carries what was given and nothing else: a --body alone must not blank the title
constexpr BodyField discussion_edit_fields[]{{"title", "title"}, {"body", "body"}};
// A contents write: the message, the bytes as base64, the sha it replaces when
// it replaces one, the branch when one is named.
constexpr BodyField file_put_fields[]{{"message", "message", "string", "", true}, {"content", "content", "string", "", true},
                                      {"sha", "sha", "string"}, {"branch", "branch", "string"}};

constexpr BodyArray labels_array[]{{"labels", "labels", ","}};
// An issue starts with its labels in the same request (Issues › Create an issue
// takes `labels`); a pull request's create endpoint takes none, so its labels
// are a second request (`pr labels`).
constexpr BodyField issue_create_fields[]{{"title", "title", "string", "", true}, {"body", "body", "string"}};
// Pull requests › Merge a pull request: `merge_method` is one of merge, squash,
// rebase; given nothing, the repository's own allowed method is used. The commit
// the merge lands is named by `--subject` and `--body` when they are given.
// `sha` makes the platform the guard of --expect-head: it answers 409 to a head that moved after
// the read (the Merge a pull request reference), where the read-then-write alone leaves a window.
// Pull requests › Update a pull request branch: the only member is the head the caller read.
constexpr BodyField update_branch_fields[]{{"expected_head_sha", "expect_head", "string"}};
constexpr BodyField merge_fields[]{{"merge_method", "method", "string"}, {"commit_title", "subject", "string"}, {"commit_message", "body", "string"},
                                   {"sha", "expect_head", "string"}};
// Actions › Create a workflow dispatch event: `ref`, and `inputs` as the
// workflow declares them (each a string).
constexpr BodyField dispatch_fields[]{{"ref", "ref", "string", "", true}};
constexpr BodyPair dispatch_inputs[]{{"inputs", "inputs", '\n', '='}};
constexpr BodyField label_create_fields[]{{"name", "name", "string", "", true}, {"color", "color", "string"}, {"description", "description", "string"}};
// The upload: the release's upload_url names where the bytes go — uploads.github.com,
// a host of the platform's own — and the credential travels with them there
// ("you'll still need to pass your authentication to be able to upload an asset",
// GitHub docs on uploads). The registry declares that host beside the
// API's (upload_host_prefix), which is what lets the token reach it.
constexpr Step upload_steps[]{
    {.name = "prepare", .method = "GET", .path = "repos/{owner}/{repo}/releases/tags/{tag}", .headers = accept},
    {.name = "put", .method = "POST", .query = "name={file}", .body = "@file", .content_type = "application/octet-stream",
     .url_from = "prepare./upload_url", .url_cut = "{"},
};
constexpr Step upload_steps_by_id[]{
    {.name = "prepare", .method = "GET", .path = "repos/{owner}/{repo}/releases/{release_id}", .headers = accept},
    {.name = "put", .method = "POST", .query = "name={file}", .body = "@file", .content_type = "application/octet-stream",
     .url_from = "prepare./upload_url", .url_cut = "{"},
};
constexpr Header asset_content_headers[]{{"Accept", "application/octet-stream"}};

// [{name, commit:{sha}, protected}] — tags and branches.
constexpr FieldMap ref_fields[] = {
    {"name", "/name", text},
    {"sha", "/commit/sha", text},
    {"protected", "/protected", boolean},
};
// A created ref answers the full ref ("refs/tags/v2"): the name is read off it.
constexpr FieldMap ref_created_fields[] = {
    {"name", "/ref", text},
    {"sha", "/object/sha", text},
    {"protected", "", text},
};
constexpr FieldMap commit_fields[] = {
    {"sha", "/sha", text},
    {"summary", "/commit/message", first_line},
    {"author", "/commit/author/name", text},
    {"date", "/commit/author/date", rfc3339},
    {"url", "/html_url", text},
};
constexpr FieldMap release_fields[] = {
    {"id", "/id", id},
    {"tag", "/tag_name", text},
    {"name", "/name", text},
    {"draft", "/draft", boolean},
    {"prerelease", "/prerelease", boolean},
    {"created_at", "/created_at", rfc3339},
    {"published_at", "/published_at", rfc3339},
    {"url", "/html_url", text},
    {"body", "/body", text},
};
constexpr FieldMap asset_fields[] = {
    {"id", "/id", id},
    {"name", "/name", text},
    {"size", "/size", size},
    {"digest", "/digest", text},
    {"url", "/browser_download_url", text},
};
// A pull request or an issue: one shape (REST › Pull requests / Issues).
// Measured (2026-12-03): a label is an object with a `name`, the text is
// `body`, a pull request's head commit is `head.sha`.
constexpr FieldMap discussion_fields[] = {
    {"id", "/id", id},
    {"number", "/number", id},
    {"title", "/title", text},
    {"state", "/state", state},
    {"user", "/user/login", text},
    {"head", "/head/ref", text},
    {"base", "/base/ref", text},
    {"head_sha", "/head/sha", text},
    {"merged", "/merged_at", present},
    {"labels", "/labels", names},
    {"url", "/html_url", text},
    {"created_at", "/created_at", rfc3339},
    {"updated_at", "/updated_at", rfc3339},
    {"body", "/body", text},
};
// The review surface: the discussion shape plus what a get reports. A list
// states only `draft`; the rest stay null (never false).
constexpr FieldMap pr_fields[] = {
    {"id", "/id", id},
    {"number", "/number", id},
    {"title", "/title", text},
    {"state", "/state", state},
    {"user", "/user/login", text},
    {"head", "/head/ref", text},
    {"base", "/base/ref", text},
    {"head_sha", "/head/sha", text},
    // where a push goes and whether it is allowed (measured 2026-12-05): the base's commit
    // and the head's repository come with a list too; `maintainer_can_modify` only with a get
    {"base_sha", "/base/sha", text},
    {"head_repo", "/head/repo/full_name", text},
    {"maintainer_can_modify", "/maintainer_can_modify", boolean},
    {"merged", "/merged_at", present},
    {"draft", "/draft", boolean},
    {"mergeable", "/mergeable", boolean},
    {"merge_state", "/mergeable_state|/mergeable", merge_state},
    {"files_changed", "/changed_files", number},
    {"commits", "/commits", number},
    {"labels", "/labels", names},
    {"url", "/html_url", text},
    {"created_at", "/created_at", rfc3339},
    {"updated_at", "/updated_at", rfc3339},
    {"body", "/body", text},
};
constexpr FieldMap file_fields[] = {
    {"path", "/filename", text},
    {"previous_path", "/previous_filename", text},
    {"status", "/status", text},
    {"additions", "/additions", number},
    {"deletions", "/deletions", number},
    {"changes", "/changes", number},
};
constexpr FieldMap review_fields[] = {
    {"user", "/user/login", text},
    {"state", "/state", review_state},
    {"submitted_at", "/submitted_at", rfc3339},
    {"body", "/body", text},
};
constexpr FieldMap repo_fields[] = {
    {"id", "/id", id},
    {"name", "/full_name|/name", base_name},
    {"owner", "/full_name|/owner/login", dir_name},
    {"full_name", "/full_name", text},
    {"visibility", "/visibility", text},
    {"private", "/private", boolean},
    {"description", "/description", text},
    {"url", "/html_url", text},
    {"archived", "/archived", boolean},
    {"default_branch", "/default_branch", text},
};
constexpr FieldMap compare_fields[] = {
    {"status", "/status", text},
    {"ahead", "/ahead_by", number},
    {"behind", "/behind_by", number},
};
constexpr FieldMap comment_fields[] = {
    {"id", "/id", id},
    {"body", "/body", text},
    {"user", "/user/login", text},
    {"created_at", "/created_at", rfc3339},
    {"url", "/html_url", text},
};
constexpr FieldMap label_fields[] = {
    {"id", "/id", id},
    {"name", "/name", text},
    {"color", "/color", text},
    {"description", "/description", text},
};
constexpr FieldMap milestone_fields[] = {
    {"id", "/id", id},
    {"number", "/number", id},
    {"title", "/title", text},
    {"state", "/state", state},
    {"due_on", "/due_on", rfc3339},
};

// (design §3.1): search — REST search v3; `q` takes the platform's own
// operators (is:pr selects pull requests). Search has its own, smaller budget
// (measured: limit 10/min unauthenticated, resource "search"); the shape drops
// the score the API adds to every hit.
constexpr FieldMap search_repo_fields[] = {
    {"id", "/id", id},
    {"title", "/full_name", text},
    {"repo", "/full_name", text},
    {"url", "/html_url", text},
    {"updated_at", "/pushed_at|/updated_at", rfc3339},
};
constexpr FieldMap search_discussion_fields[] = {
    {"id", "/id", id},
    {"title", "/title", text},
    // an issue or pull request hit carries `repository_url` (the API's) and `html_url`, and
    // no `repository` object (measured 2026-12-05): its repository is the web url's
    {"repo", "/html_url", web_repo},
    {"url", "/html_url", text},
    {"updated_at", "/updated_at|/created_at", rfc3339},
};
constexpr FieldMap search_code_fields[] = {
    {"path", "/path", text},
    {"repo", "/html_url", web_repo},
    {"url", "/html_url", text},
};

// (design §3.1): CI executions — the actions surface. `run` is the
// workflow run; status and conclusion fold through Post::run_state; the
// platform states no duration (it states the two timestamps instead).
constexpr FieldMap run_fields[] = {
    {"id", "/id", id},
    {"workflow", "/name", text},
    {"status", "/status", text},
    {"conclusion", "/conclusion", text},
    {"branch", "/head_branch", text},
    {"sha", "/head_sha", text},
    {"url", "/html_url", text},
    {"created_at", "/created_at", rfc3339},
    // Actions › Get a workflow run (measured 2026-12-04): the trigger, the head's
    // repository, the definition's path and the attempt are stated; the
    // duration is not, and Post::run_state reads it from the start and the
    // last update of a finished run.
    {"event", "/event", text},
    {"head_repo", "/head_repository/full_name", text},
    {"workflow_path", "/path", text},
    {"attempt", "/run_attempt", number},
    {"_started", "/run_started_at", rfc3339},
    {"_updated", "/updated_at", rfc3339},
};
// A job of a run and a commit's check run (measured 2026-12-03: Actions › List
// jobs for a workflow run, Checks › List check runs for a commit reference):
// the same status/conclusion pair as a run, the two timestamps, the page.
constexpr FieldMap job_fields[] = {
    {"id", "/id", id},
    {"name", "/name", text},
    {"status", "/status", text},
    {"conclusion", "/conclusion", text},
    {"started_at", "/started_at", rfc3339},
    {"completed_at", "/completed_at", rfc3339},
    {"url", "/html_url", text},
};
constexpr FieldMap check_fields[] = {
    {"name", "/name", text},
    {"status", "/status", text},
    {"conclusion", "/conclusion", text},
    {"url", "/details_url", text},
    {"started_at", "/started_at", rfc3339},
    {"completed_at", "/completed_at", rfc3339},
};
// A commit status (Repos › Get the combined status for a specific reference;
// measured 2026-12-03: `{state, total_count, statuses}`, empty until a context
// reports): the context names it; the state is the phase and the outcome both.
constexpr FieldMap status_fields[] = {
    {"name", "/context", text},
    {"status", "/state", text},
    {"conclusion", "/state", result_word},
    {"url", "/target_url", text},
    {"started_at", "", text},
    {"completed_at", "/updated_at", rfc3339},
};
constexpr FieldMap artifact_fields[] = {
    {"id", "/id", id},
    {"name", "/name", text},
    {"digest", "/digest", digest},
    {"expired", "/expired", boolean},
    {"size", "/size_in_bytes", number},
    {"url", "/archive_download_url", text},
};
constexpr FieldMap workflow_fields[] = {
    {"id", "/id", id},
    {"name", "/name", text},
    {"path", "/path", text},
    {"state", "/state", text},
    {"url", "/html_url", text},
};

// gitany#33, measured 2026-12-06 (a scratch repository of an account and of an organization,
// a scratch team, mcpplibs/mwrap): a collaborator's role is `role_name`, exact; `permission` is
// the legacy word and folds maintain into write and triage into read. A team's member list with
// role=all states each role; an organization's states none, so the flow reads its owners apart.
constexpr FieldMap member_fields[] = {
    {"login", "/login", text},
    {"id", "/id", id},
    {"role", "/role_name", repo_role},
    {"native_role", "/role_name", text},
};
constexpr FieldMap member_permission_fields[] = {
    {"login", "/user/login", text},
    {"id", "/user/id", id},
    {"role", "/role_name", repo_role},
    {"native_role", "/role_name", text},
};
constexpr FieldMap org_member_fields[] = {
    {"login", "/login", text},
    {"id", "/id", id},
};
constexpr FieldMap org_membership_fields[] = {
    {"login", "/user/login", text},
    {"id", "/user/id", id},
    {"role", "/role", org_role},
    {"native_role", "/role", text},
    {"state", "/state", text},
};
constexpr FieldMap team_member_fields[] = {
    {"login", "/login", text},
    {"id", "/id", id},
    {"role", "/role", team_role},
    {"native_role", "/role", text},
};
constexpr FieldMap team_membership_fields[] = {
    {"role", "/role", team_role},
    {"native_role", "/role", text},
    {"state", "/state", text},
};
constexpr FieldMap repo_team_fields[] = {
    {"slug", "/slug", text},
    {"name", "/name", text},
    {"permission", "/permission", text},
};
// A repository's invitation names its grant in `permissions` (read | triage | write | maintain |
// admin); an organization's in `role` (direct_member | admin | billing_manager).
constexpr FieldMap repo_invitation_fields[] = {
    {"id", "/id", id},
    {"login", "/invitee/login", text},
    {"role", "/permissions", repo_role},
    {"native_role", "/permissions", text},
    {"inviter", "/inviter/login", text},
    {"created_at", "/created_at", rfc3339},
    {"expired", "/expired", boolean},
};
constexpr FieldMap org_invitation_fields[] = {
    {"id", "/id", id},
    {"login", "/login", text},
    {"role", "/role", org_role},
    {"native_role", "/role", text},
    {"inviter", "/inviter/login", text},
    {"created_at", "/created_at", rfc3339},
    {"expired", "/expired", boolean},
};
// gitany's words to GitHub's: a collaborator's permission (pull | triage | push | maintain |
// admin), an organization's role (member | admin), a team's (member | maintainer). A word the
// map does not hold travels as it is: --native-role, a custom role's name.
constexpr std::pair<std::string_view, std::string_view> repo_role_words[]{
    {"read", "pull"}, {"triage", "triage"}, {"write", "push"}, {"maintain", "maintain"}, {"admin", "admin"}};
constexpr std::pair<std::string_view, std::string_view> org_role_words[]{{"member", "member"}, {"owner", "admin"}};
constexpr Var repo_native[]{Var{.name = "native", .tmpl = "{role}", .map = repo_role_words}};
constexpr Var org_native[]{Var{.name = "native", .tmpl = "{role}", .map = org_role_words}};
constexpr Var team_native[]{Var{.name = "native", .tmpl = "{role}"}};
constexpr BodyField permission_field[]{{"permission", "native", "string", "", true}};
constexpr BodyField permissions_field[]{{"permissions", "native", "string", "", true}};
constexpr BodyField role_field[]{{"role", "native", "string", "", true}};

} // namespace gitany::backend::github::rows

export namespace gitany::backend::github {

class GithubBackend final : public Backend {
public:
    explicit GithubBackend(std::string base) : base_(std::move(base)), rows_(build()) {}

    std::string_view id() const override { return "github"; }
    Capabilities     caps() const override { return find_builtin("github")->caps; }
    const std::string& base() const override { return base_; }

    // --- the operation table (design §4.2) ---------------------------------------------
    // Not measured: the shapes are the reference's.
    std::span<const OpSpec> ops() const override { return rows_; }
    std::span<const backend::SupportDecl> support() const override { return unsupported_; }
    // Reported on 2026-12-05 (gitany#25, #14) on a contributor's fork: the write answers 404
    // although the repository reads and the pull request allows edits from maintainers.
    std::string_view contents_write_note() const override {
        return "someone else's fork is not written through the contents route, even when its pull request allows edits from maintainers: push with git";
    }
    // Measured 2026-12-06 (gitany#33): a PUT of any other role on an account's repository answers 422.
    std::string_view member_write_note() const override {
        return "a repository an account owns has one collaborator role, write: read, triage and maintain are an organization repository's";
    }
    std::optional<Request> asset_content(const Vars& v) const override {
        Request r = request("GET", repo_path(v) + "/releases/assets/" + std::string(url_encode(var(v, "asset_id"))), false);
        r.headers[std::string(rows::asset_content_headers[0].name)] = std::string(rows::asset_content_headers[0].value);
        return r;
    }

private:
    // A GET to `path` (already encoded) with `query` rendered from the vars.
    Result<Request> get(std::string path, std::string_view query, const Vars& vars) const {
        Request r = request("GET", std::move(path), false);
        if (query.empty()) return r;
        auto q = render(query, vars, 1);
        if (!q) return std::unexpected(q.error());
        r.url += "?" + *q;
        return r;
    }

    // The labels a flow gave as "a,b" -> a JSON array of names.
    static nlohmann::json split_labels(std::string_view text) {
        nlohmann::json out = nlohmann::json::array();
        for (const auto part : std::views::split(text, ',')) {
            std::string name(part.begin(), part.end());
            if (!name.empty()) out.push_back(std::move(name));
        }
        return out;
    }

    static std::string repo_path(const Vars& v) {
        return "/repos/" + std::string(url_encode(var(v, "owner"))) + "/" + std::string(url_encode(var(v, "repo")));
    }

    std::vector<OpSpec> build() const {
        using enum PageStyle;
        return {
            // Repositories › List repository tags: GET /repos/{owner}/{repo}/tags.
            {.op = Op::tags_list, .method = "GET", .path = "repos/{owner}/{repo}/tags", .query = rows::list_query,
             .page = link_next, .fields = rows::ref_fields, .headers = rows::accept},
            // Git database › Create a reference: POST /repos/{owner}/{repo}/git/refs with
            // {"ref":"refs/tags/<name>","sha"}; the answer is the ref created.
{.op = Op::tag_create, .method = "POST", .path = "repos/{owner}/{repo}/git/refs",
                         .body = R"({{"ref":{ref},"sha":{sha}}})", .fields = rows::ref_created_fields, .headers = rows::accept_json, .vars = rows::ref_tag},
            // Git database › Delete a reference: DELETE /repos/{owner}/{repo}/git/refs/tags/{ref}.
            {.op = Op::tag_delete, .method = "DELETE", .path = "repos/{owner}/{repo}/git/refs/tags/{name}",
             .headers = rows::accept},
            // Branches › List branches.
            {.op = Op::branches_list, .method = "GET", .path = "repos/{owner}/{repo}/branches",
             .query = rows::list_query, .page = link_next, .fields = rows::ref_fields, .headers = rows::accept},
            // Git database › Create a reference, for a head.
{.op = Op::branch_create, .method = "POST", .path = "repos/{owner}/{repo}/git/refs",
                         .body = R"({{"ref":{ref},"sha":{sha}}})", .fields = rows::ref_created_fields, .headers = rows::accept_json, .vars = rows::ref_head},
            // Git database › Delete a reference, for a head.
            {.op = Op::branch_delete, .method = "DELETE", .path = "repos/{owner}/{repo}/git/refs/heads/{name}",
             .headers = rows::accept},
            // Commits › Get a commit: GET /repos/{owner}/{repo}/commits/{ref}. The same
            // row resolves a name to its commit: `ref` is a sha, a branch or a tag.
            {.op = Op::commit_get, .method = "GET", .path = "repos/{owner}/{repo}/commits/{ref}",
             .fields = rows::commit_fields, .headers = rows::accept},
            // Commits › List commits: `sha` selects the branch (or commit) to walk; without
            // --ref the platform walks its default branch, and the query names no sha.
            {.op = Op::commits_list, .method = "GET", .path = "repos/{owner}/{repo}/commits",
             .query = "per_page={#limit}&page={#page}&sha={ref}", .page = link_next, .fields = rows::commit_fields,
             .headers = rows::accept, .when = "ref"},
            {.op = Op::commits_list, .method = "GET", .path = "repos/{owner}/{repo}/commits",
             .query = "per_page={#limit}&page={#page}", .page = link_next, .fields = rows::commit_fields,
             .headers = rows::accept, .when = "!ref"},
            // Commits › Compare two commits: GET /compare/{basehead}.
            {.op = Op::compare, .method = "GET", .path = "repos/{owner}/{repo}/compare/{base}...{head}",
             .fields = rows::compare_fields, .nested_to = "commits", .nested_from = "/commits",
             .nested_fields = rows::commit_fields, .headers = rows::accept},
            // Releases › List releases.
            {.op = Op::releases_list, .method = "GET", .path = "repos/{owner}/{repo}/releases",
             .query = rows::list_query, .page = link_next, .fields = rows::release_fields, .headers = rows::accept},
            // Releases › Create a release: the answer is the release; the members are what was given.
            {.op = Op::release_create, .method = "POST", .path = "repos/{owner}/{repo}/releases",
             .fields = rows::release_fields, .headers = rows::accept_json, .body_fields = rows::release_create_fields},
            // Releases › Get a release by tag name.
            {.op = Op::release_get, .method = "GET", .path = "repos/{owner}/{repo}/releases/tags/{tag}",
             .fields = rows::release_fields, .headers = rows::accept},
            // Repositories › Contents (measured 2026-12-04 on a scratch repository): a
            // file's blob sha and base64 content; a write PUTs both create and update,
            // the update naming the sha it replaces (409 when stale, 422 when missing).
            {.op = Op::file_get, .method = "GET", .path = "repos/{owner}/{repo}/contents/{#path}", .query = "{?ref=ref}",
             .headers = rows::accept, .when = "!raw"},
            // A file over 1 MB answers `encoding: none` and no content (measured 2026-12-05 on a
            // 14.5 MB file); the raw media type answers its bytes (all 14,548,958 of them),
            // up to the route's 100 MB.
            {.op = Op::file_get, .method = "GET", .path = "repos/{owner}/{repo}/contents/{#path}", .query = "{?ref=ref}",
             .headers = rows::accept_raw, .when = "raw"},
            {.op = Op::file_put, .method = "PUT", .path = "repos/{owner}/{repo}/contents/{#path}", .headers = rows::accept_json,
             .body_fields = rows::file_put_fields},
            // Releases › Get the latest release: the most recent that is neither a
            // draft nor a prerelease (measured 2026-12-04 on openxlings/xlings).
            {.op = Op::release_latest, .method = "GET", .path = "repos/{owner}/{repo}/releases/latest",
             .fields = rows::release_fields, .headers = rows::accept},
            // Releases › Get a release by tag name: the assets are the release's `assets`.
            {.op = Op::assets_list, .method = "GET", .path = "repos/{owner}/{repo}/releases/tags/{tag}",
             .items = "/assets", .fields = rows::asset_fields, .headers = rows::accept, .when = "!release_id"},
            // A draft release is invisible by tag; its assets are read by the id the
            // release list fallback found (design §4.2).
            {.op = Op::assets_list, .method = "GET", .path = "repos/{owner}/{repo}/releases/{release_id}/assets",
             .query = rows::list_query, .page = link_next, .fields = rows::asset_fields, .headers = rows::accept, .when = "release_id"},
            // Release assets › Delete a release asset: DELETE /releases/assets/{id}.
            {.op = Op::asset_delete, .method = "DELETE", .path = "repos/{owner}/{repo}/releases/assets/{asset_id}",
             .headers = rows::accept},
            // the flow verbs as rows (design §4.4). Repositories › Create a repository for
            // the authenticated user (POST /user/repos) or for an organization (POST /orgs/{org}/repos):
            // the row is picked by whether --org was given; the answer is the repository.
            {.op = Op::repo_create, .method = "POST", .path = "user/repos", .fields = rows::repo_fields, .headers = rows::accept_json, .when = "!owner", .body_fields = rows::repo_create_fields},
            {.op = Op::repo_create, .method = "POST", .path = "orgs/{owner}/repos", .fields = rows::repo_fields, .headers = rows::accept_json, .when = "owner", .body_fields = rows::repo_create_fields},
            {.op = Op::repo_get, .method = "GET", .path = "repos/{owner}/{repo}", .fields = rows::repo_fields, .headers = rows::accept},
            {.op = Op::repo_delete, .method = "DELETE", .path = "repos/{owner}/{repo}", .headers = rows::accept},
            // Releases › Delete a release: by the id the get read.
            {.op = Op::release_delete, .method = "DELETE", .path = "repos/{owner}/{repo}/releases/{id}", .headers = rows::accept},
            // Release assets › Upload: the release object names the asset endpoint as a uri
            // template (".../assets{?name,label}"); the bytes go there, to another host,
            // without the credential (rows::upload_steps).
            {.op = Op::asset_upload, .when = "!release_id", .steps = rows::upload_steps, .uploaded_url_pointer = "/browser_download_url"},
            {.op = Op::asset_upload, .when = "release_id", .steps = rows::upload_steps_by_id, .uploaded_url_pointer = "/browser_download_url"},
            // Pull requests › List pull requests; `state` is open | closed | all.
            {.op = Op::pr_list, .method = "GET", .path = "repos/{owner}/{repo}/pulls",
             .query = "per_page={#limit}&page={#page}&state={state}", .page = link_next,
             .fields = rows::pr_fields, .post = Post::pr_state, .headers = rows::accept},
            // Pull requests › Get a pull request.
            {.op = Op::pr_get, .method = "GET", .path = "repos/{owner}/{repo}/pulls/{number}",
             .fields = rows::pr_fields, .post = Post::pr_state, .headers = rows::accept},
            // Pull requests › List a pull request's files (the patch itself is not output).
            {.op = Op::pr_files, .method = "GET", .path = "repos/{owner}/{repo}/pulls/{number}/files",
             .query = rows::list_query, .page = link_next, .fields = rows::file_fields, .headers = rows::accept},
            // Pull requests › List a pull request's reviews.
            {.op = Op::pr_reviews, .method = "GET", .path = "repos/{owner}/{repo}/pulls/{number}/reviews",
             .query = rows::list_query, .page = link_next, .fields = rows::review_fields, .headers = rows::accept},
            // Pull requests › Create a pull request.
            {.op = Op::pr_create, .method = "POST", .path = "repos/{owner}/{repo}/pulls",
             .body = R"({{"title":{title},"head":{head},"base":{base},"body":{body}}})",
             .fields = rows::discussion_fields, .post = Post::pr_state, .headers = rows::accept_json},
            // Pull requests › Merge a pull request: no --method leaves merge_method
            // out and the repository's own allowed method is used; the commit the
            // merge lands is named by --subject and --body when they are given.
            {.op = Op::pr_merge, .method = "PUT", .path = "repos/{owner}/{repo}/pulls/{number}/merge",
             .headers = rows::accept_json, .body_fields = rows::merge_fields, .body_optional = true},
            // Pull requests › Update a pull request branch (documented 2026-12-05): the base is merged
            // into the head; the answer is 202 and the push happens after it. 422 when the branch
            // cannot be updated, 403 when the token may not push to the head.
            {.op = Op::pr_update_branch, .method = "PUT", .path = "repos/{owner}/{repo}/pulls/{number}/update-branch",
             .headers = rows::accept_json, .body_fields = rows::update_branch_fields, .body_optional = true},
            // Pull requests › Update a pull request, with state closed.
            {.op = Op::pr_close, .method = "PATCH", .path = "repos/{owner}/{repo}/pulls/{number}",
             .body = R"({{"state":"closed"}})", .fields = rows::discussion_fields, .post = Post::pr_state,
             .headers = rows::accept_json},
            // Issues › List repository issues. The feed carries pull requests too:
            // each is marked with a `pull_request` object and skipped.
            {.op = Op::issue_list, .method = "GET", .path = "repos/{owner}/{repo}/issues",
             .query = "per_page={#limit}&page={#page}&state={state}{?labels=label}", .page = link_next,
             .fields = rows::discussion_fields, .post = Post::pr_state, .skip_when_present = "/pull_request",
             .headers = rows::accept},
            // Issues › Get an issue.
            {.op = Op::issue_get, .method = "GET", .path = "repos/{owner}/{repo}/issues/{number}",
             .fields = rows::discussion_fields, .post = Post::pr_state, .headers = rows::accept},
            // Issues › Create an issue: the labels it starts with are the same request.
            {.op = Op::issue_create, .method = "POST", .path = "repos/{owner}/{repo}/issues",
             .fields = rows::discussion_fields, .post = Post::pr_state, .headers = rows::accept_json,
             .body_fields = rows::issue_create_fields, .body_arrays = rows::labels_array},
            // Issues › Update an issue, with state closed.
            {.op = Op::issue_close, .method = "PATCH", .path = "repos/{owner}/{repo}/issues/{number}",
             .body = R"({{"state":"closed"}})", .fields = rows::discussion_fields, .post = Post::pr_state,
             .headers = rows::accept_json},

            // --- the second tier (design §3.1) --------------------------------------------
            // Repositories › List repositories for the authenticated user (GET /user/repos) and
            // › List organization repositories (GET /orgs/{org}/repos): the path is picked by
            // whether an owner was given, which one template cannot state.
{.op = Op::repo_list, .method = "GET", .path = "orgs/{owner}/repos", .query = rows::list_query,
                         .page = link_next, .fields = rows::repo_fields, .headers = rows::accept, .when = "owner"},
                        {.op = Op::repo_list, .method = "GET", .path = "user/repos", .query = rows::list_query,
                         .page = link_next, .fields = rows::repo_fields, .headers = rows::accept, .when = "!owner"},
            // Repositories › Update a repository (PATCH /repos/{owner}/{repo}): the body
            // carries only the flags that were given, which one template cannot state.
{.op = Op::repo_update, .method = "PATCH", .path = "repos/{owner}/{repo}", .fields = rows::repo_fields,
                         .headers = rows::accept_json, .body_fields = rows::repo_update_fields},
            // Releases › Update a release: PATCH /repos/{owner}/{repo}/releases/{id}; `name`
            // is the title and `body` the notes, and the flags are what was given.
            {.op = Op::release_edit, .method = "PATCH", .path = "repos/{owner}/{repo}/releases/{id}",
             .fields = rows::release_fields, .headers = rows::accept_json, .body_fields = rows::release_edit_fields},
            // Pull requests › Update a pull request, with the given title and body.
            {.op = Op::pr_edit, .method = "PATCH", .path = "repos/{owner}/{repo}/pulls/{number}",
             .fields = rows::discussion_fields,
             .post = Post::pr_state, .headers = rows::accept_json, .body_fields = rows::discussion_edit_fields},
            // Pull requests › Update a pull request, with state open.
            {.op = Op::pr_reopen, .method = "PATCH", .path = "repos/{owner}/{repo}/pulls/{number}",
             .body = R"({{"state":"open"}})", .fields = rows::discussion_fields, .post = Post::pr_state,
             .headers = rows::accept_json},
            // Issues › List issue comments on a pull request: a pull request is an issue
            // for comments (REST › "Comments on pull requests use the issues API").
            {.op = Op::pr_comments, .method = "GET", .path = "repos/{owner}/{repo}/issues/{number}/comments",
             .query = rows::list_query, .page = link_next, .fields = rows::comment_fields, .headers = rows::accept},
            // Issues › Create an issue comment on a pull request.
            {.op = Op::pr_comment, .method = "POST", .path = "repos/{owner}/{repo}/issues/{number}/comments",
             .body = R"({{"body":{body}}})", .fields = rows::comment_fields, .headers = rows::accept_json},
            // Issues › Add labels to an issue, for a pull request: the body is a JSON
            // array of names, which a template of string values cannot state.
{.op = Op::pr_labels, .method = "POST", .path = "repos/{owner}/{repo}/issues/{number}/labels",
                         .headers = rows::accept_json, .body_arrays = rows::labels_array},
            // Issues › Add labels to an issue: a pull request's labels are the same request (it is an issue).
            {.op = Op::issue_labels, .method = "POST", .path = "repos/{owner}/{repo}/issues/{number}/labels",
             .headers = rows::accept_json, .body_arrays = rows::labels_array},
            // Issues › Update an issue, with the given title and body.
            {.op = Op::issue_edit, .method = "PATCH", .path = "repos/{owner}/{repo}/issues/{number}",
             .fields = rows::discussion_fields,
             .post = Post::pr_state, .headers = rows::accept_json, .body_fields = rows::discussion_edit_fields},
            // Issues › Update an issue, with state open.
            {.op = Op::issue_reopen, .method = "PATCH", .path = "repos/{owner}/{repo}/issues/{number}",
             .body = R"({{"state":"open"}})", .fields = rows::discussion_fields, .post = Post::pr_state,
             .headers = rows::accept_json},
            // Issues › List issue comments.
            {.op = Op::issue_comments, .method = "GET", .path = "repos/{owner}/{repo}/issues/{number}/comments",
             .query = rows::list_query, .page = link_next, .fields = rows::comment_fields, .headers = rows::accept},
            // Issues › Create an issue comment.
            {.op = Op::issue_comment, .method = "POST", .path = "repos/{owner}/{repo}/issues/{number}/comments",
             .body = R"({{"body":{body}}})", .fields = rows::comment_fields, .headers = rows::accept_json},
            // Issues › List labels for a repository (GET /repos/{owner}/{repo}/labels).
            {.op = Op::labels_list, .method = "GET", .path = "repos/{owner}/{repo}/labels", .query = rows::list_query,
             .page = link_next, .fields = rows::label_fields, .headers = rows::accept},
            // Issues › Create a label: the body carries the name and the color and
            // description when they were given (both are nullable in the reference).
{.op = Op::label_create, .method = "POST", .path = "repos/{owner}/{repo}/labels",
                         .fields = rows::label_fields, .headers = rows::accept_json, .body_fields = rows::label_create_fields},
            // Issues › Delete a label: DELETE /repos/{owner}/{repo}/labels/{name}.
            {.op = Op::label_delete, .method = "DELETE", .path = "repos/{owner}/{repo}/labels/{name}",
             .headers = rows::accept},
            // Issues › List milestones.
            {.op = Op::milestones_list, .method = "GET", .path = "repos/{owner}/{repo}/milestones",
             .query = rows::list_query, .page = link_next, .fields = rows::milestone_fields, .headers = rows::accept},
            // search (design §3.1) — the platform's own search; `stamp`
            // carries the kind into every item. Measured (probed 2026-12-03):
            // every search answers an object, {total_count, incomplete_results,
            // items}, and the hits sit in `items`. The first release read the
            // answer itself as the list and refused every search with "the
            // platform's list is not an array".
            {.op = Op::search_repos, .method = "GET", .path = "search/repositories",
             .query = "q={query}&per_page={#limit}&page={#page}", .page = link_next, .items = "/items",
             .fields = rows::search_repo_fields, .headers = rows::accept, .stamp = "repo"},
            {.op = Op::search_issues, .method = "GET", .path = "search/issues",
             .query = "q={query}+is:issue&per_page={#limit}&page={#page}", .page = link_next, .items = "/items",
             .fields = rows::search_discussion_fields, .headers = rows::accept, .stamp = "issue"},
            {.op = Op::search_prs, .method = "GET", .path = "search/issues",
             .query = "q={query}+is:pr&per_page={#limit}&page={#page}", .page = link_next, .items = "/items",
             .fields = rows::search_discussion_fields, .headers = rows::accept, .stamp = "pr"},
            {.op = Op::search_code, .method = "GET", .path = "search/code",
             .query = "q={query}&per_page={#limit}&page={#page}", .page = link_next, .items = "/items",
             .fields = rows::search_code_fields, .headers = rows::accept, .stamp = "code"},
            // CI executions (design §3.1) — actions runs and workflows. The
            // cancel/retry/start dispatches are POST with an empty body; the
            // answers carry no content. run.logs is the raw stream (core reads
            // it: the authed hop never follows github's 302 to the signed url).
            // The list filters by branch and head sha on both routes, and by
            // workflow on the workflow's own (measured 2026-12-03: `branch` and
            // `head_sha` narrow the list; the workflow is its id, name or file name).
            {.op = Op::run_list, .method = "GET", .path = "repos/{owner}/{repo}/actions/runs",
             .query = "per_page={#limit}&page={#page}{?branch=branch}{?head_sha=sha}{?event=event}", .page = link_next, .items = "/workflow_runs",
             .fields = rows::run_fields, .post = Post::run_state, .headers = rows::accept, .when = "!workflow"},
            {.op = Op::run_list, .method = "GET", .path = "repos/{owner}/{repo}/actions/workflows/{workflow}/runs",
             .query = "per_page={#limit}&page={#page}{?branch=branch}{?head_sha=sha}{?event=event}", .page = link_next, .items = "/workflow_runs",
             .fields = rows::run_fields, .post = Post::run_state, .headers = rows::accept, .when = "workflow"},
            {.op = Op::run_get, .method = "GET", .path = "repos/{owner}/{repo}/actions/runs/{id}",
             .fields = rows::run_fields, .post = Post::run_state, .headers = rows::accept},
            {.op = Op::run_jobs, .method = "GET", .path = "repos/{owner}/{repo}/actions/runs/{id}/jobs",
             .query = "per_page={#limit}&page={#page}", .page = link_next, .items = "/jobs",
             .fields = rows::job_fields, .post = Post::run_state, .headers = rows::accept},
            {.op = Op::run_cancel, .method = "POST", .path = "repos/{owner}/{repo}/actions/runs/{id}/cancel",
             .headers = rows::accept_json},
            // The run again (Actions › Re-run a workflow run); with --failed, the
            // jobs that failed and those that depend on them (Actions › Re-run failed jobs).
            {.op = Op::run_retry, .method = "POST", .path = "repos/{owner}/{repo}/actions/runs/{id}/rerun", .headers = rows::accept_json,
             .when = "!failed"},
            {.op = Op::run_retry, .method = "POST", .path = "repos/{owner}/{repo}/actions/runs/{id}/rerun-failed-jobs",
             .headers = rows::accept_json, .when = "failed"},
            {.op = Op::run_logs, .method = "GET", .path = "repos/{owner}/{repo}/actions/runs/{id}/logs",
             .headers = rows::accept},
            // Actions › Download job logs for a workflow run: a 302 to a signed url, as the run's
            // archive; the bytes are one job's text. The flow fetches the url without the credential.
            {.op = Op::job_logs, .method = "GET", .path = "repos/{owner}/{repo}/actions/jobs/{id}/logs",
             .headers = rows::accept},
            {.op = Op::run_artifacts, .method = "GET", .path = "repos/{owner}/{repo}/actions/runs/{id}/artifacts",
             .query = "per_page={#limit}&page={#page}", .page = link_next, .items = "/artifacts",
             .fields = rows::artifact_fields, .headers = rows::accept},
            // Actions › Download an artifact (measured 2026-12-04, gitany#20 G2): a 302
            // to a signed blob URL; the flow fetches it without the credential.
            {.op = Op::artifact_download, .method = "GET", .path = "repos/{owner}/{repo}/actions/artifacts/{artifact_id}/zip",
             .headers = rows::accept},
            // A commit's checks (measured 2026-12-03): the latest check run of
            // each suite on the commit reference, and the combined status's
            // statuses — empty until a context reports one.
            {.op = Op::commit_checks, .method = "GET", .path = "repos/{owner}/{repo}/commits/{ref}/check-runs",
             .query = "per_page={#limit}&page={#page}&check_suite_latest=true", .page = link_next, .items = "/check_runs",
             .fields = rows::check_fields, .post = Post::run_state, .headers = rows::accept},
            {.op = Op::commit_statuses, .method = "GET", .path = "repos/{owner}/{repo}/commits/{ref}/status", .items = "/statuses",
             .fields = rows::status_fields, .post = Post::run_state, .headers = rows::accept},
            {.op = Op::workflow_list, .method = "GET", .path = "repos/{owner}/{repo}/actions/workflows",
             .query = "per_page={#limit}&page={#page}", .page = link_next, .items = "/workflows",
             .fields = rows::workflow_fields, .headers = rows::accept},
            {.op = Op::workflow_start, .method = "POST", .path = "repos/{owner}/{repo}/actions/workflows/{id}/dispatches",
             .headers = rows::accept_json, .body_fields = rows::dispatch_fields, .body_pairs = rows::dispatch_inputs},
            // gitany#33, the people (measured 2026-12-06). The rows of one op: a team's
            // (`team`), an organization's (`org`), then a repository's (`!org`; the first that holds).
            // A team's members, each with its role (role=all states it); an organization's,
            // one role at a time (role_filter: the flow reads the owners apart); a
            // repository's collaborators, everyone with access unless affiliation=direct.
            {.op = Op::member_list, .method = "GET", .path = "orgs/{owner}/teams/{team}/members", .query = "per_page={#limit}&page={#page}&role=all",
             .page = link_next, .fields = rows::team_member_fields, .headers = rows::accept, .when = "team"},
            {.op = Op::member_list, .method = "GET", .path = "orgs/{owner}/members", .query = "per_page={#limit}&page={#page}{?role=role_filter}",
             .page = link_next, .fields = rows::org_member_fields, .headers = rows::accept, .when = "org"},
            {.op = Op::member_list, .method = "GET", .path = "repos/{owner}/{repo}/collaborators", .query = "per_page={#limit}&page={#page}{?affiliation=affiliation}",
             .page = link_next, .fields = rows::member_fields, .headers = rows::accept, .when = "!org"},
            // One person: a team's and an organization's membership (role and state: pending
            // until answered); a repository's permission, after the check (204 or 404: the
            // permission route answers read for anyone on a public repository, none while an
            // invitation is pending).
            {.op = Op::member_get, .method = "GET", .path = "orgs/{owner}/teams/{team}/memberships/{user}",
             .fields = rows::team_membership_fields, .headers = rows::accept, .when = "team"},
            {.op = Op::member_get, .method = "GET", .path = "orgs/{owner}/memberships/{user}",
             .fields = rows::org_membership_fields, .headers = rows::accept, .when = "org"},
            {.op = Op::member_get, .method = "GET", .path = "repos/{owner}/{repo}/collaborators/{user}/permission",
             .fields = rows::member_permission_fields, .headers = rows::accept, .when = "!org"},
            {.op = Op::member_check, .method = "GET", .path = "repos/{owner}/{repo}/collaborators/{user}", .headers = rows::accept},
            // The repository's teams and the permission each has: where a role comes from.
            {.op = Op::member_teams, .method = "GET", .path = "repos/{owner}/{repo}/teams", .query = "per_page={#limit}&page={#page}",
             .page = link_next, .fields = rows::repo_team_fields, .headers = rows::accept},
            // The writes. A team's PUT invites a person outside the organization (state pending:
            // the organization's invitation, team_count 1); an organization's needs a token with
            // admin:org (403 "You must be an admin" without it, even for an owner's token). A
            // repository's PUT answers 201 with an invitation for a person without access, 204
            // for a collaborator (a change of role or the same one); while an invitation is
            // pending another PUT answers it unchanged, and its role changes through its PATCH.
            // An account's repository has one role, write (422 for any other).
            {.op = Op::member_add, .method = "PUT", .path = "orgs/{owner}/teams/{team}/memberships/{user}", .headers = rows::accept_json,
             .when = "team", .vars = rows::team_native, .body_fields = rows::role_field},
            {.op = Op::member_add, .method = "PUT", .path = "orgs/{owner}/memberships/{user}", .headers = rows::accept_json,
             .when = "org", .vars = rows::org_native, .body_fields = rows::role_field},
            {.op = Op::member_add, .method = "PATCH", .path = "repos/{owner}/{repo}/invitations/{invitation}", .headers = rows::accept_json,
             .when = "invitation", .vars = rows::repo_native, .body_fields = rows::permissions_field},
            {.op = Op::member_add, .method = "PUT", .path = "repos/{owner}/{repo}/collaborators/{user}", .headers = rows::accept_json,
             .when = "!org", .vars = rows::repo_native, .body_fields = rows::permission_field},
            // 204 whether or not the person was one (measured): the flow reads first.
            {.op = Op::member_remove, .method = "DELETE", .path = "orgs/{owner}/teams/{team}/memberships/{user}", .headers = rows::accept, .when = "team"},
            {.op = Op::member_remove, .method = "DELETE", .path = "orgs/{owner}/memberships/{user}", .headers = rows::accept, .when = "org"},
            {.op = Op::member_remove, .method = "DELETE", .path = "repos/{owner}/{repo}/collaborators/{user}", .headers = rows::accept, .when = "!org"},
            {.op = Op::member_invitations, .method = "GET", .path = "orgs/{owner}/teams/{team}/invitations", .query = "per_page={#limit}&page={#page}",
             .page = link_next, .fields = rows::org_invitation_fields, .headers = rows::accept, .when = "team"},
            {.op = Op::member_invitations, .method = "GET", .path = "orgs/{owner}/invitations", .query = "per_page={#limit}&page={#page}",
             .page = link_next, .fields = rows::org_invitation_fields, .headers = rows::accept, .when = "org"},
            {.op = Op::member_invitations, .method = "GET", .path = "repos/{owner}/{repo}/invitations", .query = "per_page={#limit}&page={#page}",
             .page = link_next, .fields = rows::repo_invitation_fields, .headers = rows::accept, .when = "!org"},
            // An organization's cancel needs admin:org, as its writes (403 without it).
            {.op = Op::member_uninvite, .method = "DELETE", .path = "orgs/{owner}/invitations/{id}", .headers = rows::accept, .when = "org"},
            {.op = Op::member_uninvite, .method = "DELETE", .path = "repos/{owner}/{repo}/invitations/{id}", .headers = rows::accept, .when = "!org"},
        };
    }

    Request request(std::string_view method, std::string path, bool json_body) const {
        Request r;
        r.method                          = method;
        r.url                             = base_ + path;
        r.headers["Accept"]               = "application/vnd.github+json";
        r.headers["X-GitHub-Api-Version"] = "2022-11-28";
        if (json_body) r.headers["Content-Type"] = "application/json";
        return r;
    }

    std::string     base_;
    // What this platform declares it does not serve (design §4.3): every op of
    // the catalog is a row above or a line here, so a refusal can say why.
    static constexpr backend::SupportDecl unsupported_[] = {
        // GitHub has no endpoint to archive a repository through the API: it is a web action.
        {backend::Op::repo_archive, backend::Support::unsupported, "GitHub has no archive endpoint: a repository is archived from its web UI"},
        // A job is not re-run alone: the run is (as a whole, or by its failed jobs).
        {backend::Op::job_retry, backend::Support::unsupported, "GitHub re-runs a run as a whole or by its failed jobs; it publishes no single-job retry"},
    };
    // A scope an op has no row for, said by name (gitany#33).
    static constexpr backend::ValuesDecl option_values_[] = {
        {backend::Op::member_uninvite, "team", {}, "a team's invitation is the organization's: cancel it with --org <org> (member invitations --org lists it)"},
    };
public:
    std::span<const backend::ValuesDecl> option_values() const override { return option_values_; }
private:

    std::vector<OpSpec> rows_; // per instance: the plan closures build urls from base_
};

std::unique_ptr<Backend> make(std::string base) { return std::make_unique<GithubBackend>(std::move(base)); }

} // namespace gitany::backend::github
