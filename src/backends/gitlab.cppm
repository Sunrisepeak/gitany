// gitlab adapter — REST v4, PRIVATE-TOKEN header (per GitLab docs).
// Shapes from docs.gitlab.com/api (projects, repositories, releases,
// releases/links, merge_requests, issues, labels, milestones; each row cites
// its page). A project is named by its URL-encoded path "owner%2Frepo". The
// shapes a template cannot state stay functions:
//   POST   /projects                        {name, path[, namespace_id]} (id = numeric group id)
//   POST   /projects/{id}/uploads           multipart field "file"
//          -> {url: "/-/project/<id>/uploads/<secret>/<file>", ...}
//   DELETE /projects/{id}/releases/{tag}    the tag comes from the fetched release
// Every other verb is an OpSpec row (design §4.2). Plans are pure and
// credential-free: gitany.net injects the auth header.

export module gitany.backend:gitlab;

import std;
import nlohmann.json;
import gitany.backend.model;

// The rows' tables. Not exported: the partition reaches them through ops().
namespace gitany::backend::gitlab::rows {

using enum Conv;

constexpr Header json_headers[] = {{"Content-Type", "application/json"}};
constexpr std::string_view list_query  = "per_page={#limit}&page={#page}";
constexpr std::string_view state_query = "per_page={#limit}&page={#page}&state={state}";

// the primitives (design §4.2): the shapes v0.2's plan closures stated in code.
constexpr std::pair<std::string_view, std::string_view> opened_map[]{{"open", "opened"}};
constexpr Var state_opened[]{Var{.name = "state", .tmpl = "{state}", .map = opened_map}};
constexpr BodyField repo_update_fields[]{{"name", "name", "string"}, {"description", "description", "string"}, {"visibility", "visibility", "string"}};
constexpr BodyField label_create_fields[]{{"name", "name", "string", "", true}, {"color", "color", "string"}, {"description", "description", "string"}};   // GitLab's word for xgit's "open" is "opened"
// A body assembled from what was given: a member per option passed, none for one
// not passed. gitany's visibility words become GitLab's levels (0 private, 10 internal, 20 public).
constexpr std::pair<std::string_view, std::string_view> visibility_level_map[]{{"private", "0"}, {"internal", "10"}, {"public", "20"}};
constexpr Var visibility_level[]{Var{.name = "visibility_level", .tmpl = "{visibility}", .map = visibility_level_map}};
constexpr BodyField repo_create_fields[]{{"name", "name", "string", "", true}, {"path", "name"}, {"description", "description"},
                                         {"namespace_id", "owner", "number"}, {"visibility_level", "visibility_level", "number"}};
// Releases › Create a release: `ref` is the commit or branch the tag is made
// at when it does not exist ("ref: ... will create the tag from it"), which is
// what --target names on every platform.
constexpr BodyField release_create_fields[]{{"tag_name", "tag", "", "", true}, {"name", "title"}, {"description", "body"},
                                            {"ref", "target", "string"}};
constexpr BodyField release_edit_fields[]{{"name", "title"}, {"description", "body"}};
// An edit carries what was given and nothing else: a --body alone must not blank the title
constexpr BodyField discussion_edit_fields[]{{"title", "title"}, {"description", "body"}};
// Merge requests › Accept merge request: `squash` is the squash method (the
// rebase onto the target is another endpoint there); Issues › New issue takes
// the labels as one comma-separated string.
constexpr BodyField squash_fields[]{{"squash", "method", "bool", "squash"}, {"squash_commit_message", "body", "string"}};
constexpr BodyField merge_message_fields[]{{"merge_commit_message", "body", "string"}};
constexpr BodyField issue_create_fields[]{{"title", "title", "string", "", true}, {"description", "body", "string"},
                                          {"labels", "labels", "string"}};
constexpr std::string_view merge_methods[]{"merge", "squash"};
// The upload is two steps: the project's uploads endpoint takes the
// bytes as a one-field multipart and answers a path relative to the instance;
// the file is a release asset only once a release link names it (Release links
// API), whose url is that path behind the instance's origin — `{origin}`, the
// API base's scheme, host and port, which plan_step provides. The link's
// answer names the asset. Both as the inside of one string literal, escaped
// (`{=…}`): the path is the platform's answer, and raw it could close the
// literal and open a member of its own.
constexpr Step upload_steps[]{
    {.name = "put", .method = "POST", .path = "projects/{project}/uploads", .body = "@file"}, // "" content type: multipart "file"
    {.name = "link", .method = "POST", .path = "projects/{project}/releases/{tag}/assets/links",
     .body = R"({{"name":{file},"url":"{=origin}{=$.put.full_path}"}})", .headers = json_headers},
};

constexpr FieldMap tag_fields[] = {
    {"name", "/name", text},
    {"sha", "/commit/id", text},
    {"protected", "", text},
};
constexpr FieldMap branch_fields[] = {
    {"name", "/name", text},
    {"sha", "/commit/id", text},
    {"protected", "/protected", boolean},
};
constexpr FieldMap commit_fields[] = {
    {"sha", "/id", text},
    {"summary", "/title", text},
    {"author", "/author_name", text},
    {"date", "/authored_date", rfc3339},
    {"url", "/web_url", text},
};
// A release has no id on GitLab (it is deleted by tag) and no draft flag.
constexpr FieldMap release_fields[] = {
    {"id", "", id},
    {"tag", "/tag_name", text},
    {"name", "/name", text},
    {"draft", "", boolean},
    {"prerelease", "", boolean},
    {"created_at", "/created_at", rfc3339},
    {"published_at", "/released_at", rfc3339},
    {"url", "/_links/self", text},
    {"body", "/description", text},
};
// Assets are links; a link states no size.
constexpr FieldMap asset_fields[] = {
    {"id", "/id", id},
    {"name", "/name", text},
    {"size", "", size},
    {"url", "/url", text},
};
// A merge request or an issue: `iid` is the number, `author` who wrote it,
// `merged_at` whether it was merged (REST › merge_requests / issues). Measured
// anonymously on a public project (2026-12-03, gitlab-org/gitlab): a label is
// the string itself, the text is `description`, a merge request's head commit
// is `sha`.
constexpr FieldMap discussion_fields[] = {
    {"id", "/id", id},
    {"number", "/iid", id},
    {"title", "/title", text},
    {"state", "/state", state},
    {"user", "/author/username", text},
    {"head", "/source_branch", text},
    {"base", "/target_branch", text},
    {"head_sha", "/sha", text},
    {"merged", "/merged_at", present},
    {"labels", "/labels", names},
    {"url", "/web_url", text},
    {"created_at", "/created_at", rfc3339},
    {"updated_at", "/updated_at", rfc3339},
    {"body", "/description", text},
};
constexpr FieldMap pr_fields[] = {
    {"id", "/id", id},
    {"number", "/iid", id},
    {"title", "/title", text},
    {"state", "/state", state},
    {"user", "/author/username", text},
    {"head", "/source_branch", text},
    {"base", "/target_branch", text},
    {"head_sha", "/sha", text},
    // `diff_refs` is null once a merge request is merged and for a list's items (measured
    // 2026-12-05), and the source is a project id, not a name: `head_repo` stays null
    {"base_sha", "/diff_refs/base_sha", text},
    {"maintainer_can_modify", "/allow_collaboration", boolean},
    {"merged", "/merged_at", present},
    {"draft", "/draft", boolean},
    {"merge_state", "/detailed_merge_status", merge_state},
    {"files_changed", "/changes_count", number},
    {"labels", "/labels", names},
    {"url", "/web_url", text},
    {"created_at", "/created_at", rfc3339},
    {"updated_at", "/updated_at", rfc3339},
    {"body", "/description", text},
};
constexpr FieldMap file_fields[] = {
    {"path", "/new_path|/old_path", text},
    {"previous_path", "/old_path", text},
    {"status", "", change_status},
    {"additions", "/additions", number},
    {"deletions", "/deletions", number},
    {"changes", "/changes", number},
};
constexpr FieldMap repo_fields[] = {
    {"id", "/id", id},
    {"name", "/path_with_namespace|/path", base_name},
    {"owner", "/path_with_namespace|/namespace/full_path", dir_name},
    {"full_name", "/path_with_namespace", text},
    {"visibility", "/visibility", text},
    {"private", "", boolean},
    {"description", "/description", text},
    {"url", "/web_url", text},
    {"archived", "/archived", boolean},
    {"default_branch", "/default_branch", text},
};
// The comparison names the commits `to` adds, not how far `from` is behind.
constexpr FieldMap compare_fields[] = {
    {"status", "", text},
    {"ahead", "", number},
    {"behind", "", number},
};
// A note states no url of its own.
constexpr FieldMap comment_fields[] = {
    {"id", "/id", id},
    {"body", "/body", text},
    {"user", "/author/username", text},
    {"created_at", "/created_at", rfc3339},
    {"url", "", text},
};
constexpr FieldMap label_fields[] = {
    {"id", "/id", id},
    {"name", "/name", text},
    {"color", "/color", text},
    {"description", "/description", text},
};
constexpr FieldMap milestone_fields[] = {
    {"id", "/id", id},
    {"number", "/iid", id},
    {"title", "/title", text},
    {"state", "/state", state},
    {"due_on", "/due_date", rfc3339},
};

// (design §3.1): search — the global search speaks to the token (an
// anonymous probe answers 401, measured); a scope names the kind. Hit objects
// carry project_id, not a project path: the web URL is where owner/repository
// comes from. The blobs scope's hits name their project by id only, so code
// stays unshaped here — declared below with the reason.
constexpr FieldMap search_repo_fields[] = {
    {"id", "/id", id},
    {"title", "/name|/path_with_namespace", text},
    {"repo", "/path_with_namespace", text},
    {"url", "/web_url", text},
    {"updated_at", "/last_activity_at|/updated_at", rfc3339},
};
constexpr FieldMap search_discussion_fields[] = {
    {"id", "/id", id},
    {"title", "/title", text},
    {"repo", "/web_url", web_repo},
    {"url", "/web_url", text},
    {"updated_at", "/updated_at|/created_at", rfc3339},
};

// (design §3.1): pipelines. One word (`status`) carries both the phase and the
// outcome — Post::run_state folds the phase, result_word reads the outcome;
// `duration` is stated in seconds. Measured 2026-12-03 on gitlab.com
// (gitlab-org/gitlab-foss): a pipeline, its jobs, and the list's `ref`/`sha` filters.
constexpr FieldMap run_fields[] = {
    {"id", "/id", id},
    {"status", "/status", text},
    {"conclusion", "/status", result_word},
    {"branch", "/ref", text},
    {"sha", "/sha", text},
    {"url", "/web_url", text},
    {"created_at", "/created_at", rfc3339},
    {"duration_s", "/duration", number},
    {"event", "/source", text}, // push, web, schedule, merge_request_event, … (Pipelines › Get a single pipeline)
};
// A job of a pipeline (Pipelines › List pipeline jobs): the same word, the
// two timestamps a job states, its page.
constexpr FieldMap job_fields[] = {
    {"id", "/id", id},
    {"name", "/name", text},
    {"status", "/status", text},
    {"conclusion", "/status", result_word},
    {"started_at", "/started_at", rfc3339},
    {"completed_at", "/finished_at", rfc3339},
    {"url", "/web_url", text},
};
constexpr FieldMap workflow_fields[] = {
    {"id", "/id", id},
    {"name", "/name", text},
    {"url", "/web_url", text},
};

} // namespace gitany::backend::gitlab::rows

export namespace gitany::backend::gitlab {

class GitlabBackend final : public Backend {
public:
    explicit GitlabBackend(std::string base) : base_(std::move(base)), rows_(build()) {}

    std::string_view id() const override { return "gitlab"; }
    Capabilities     caps() const override { return find_builtin("gitlab")->caps; }
    PagingFacts      paging() const override { return find_builtin("gitlab")->paging; }
    const std::string& base() const override { return base_; }

    // --- the operation table (design §4.2) ---------------------------------------------
    // Not measured: the shapes are the reference's.
    std::span<const OpSpec> ops() const override { return rows_; }

    // probes (design §3.1): the global search speaks to the token (401 to an
    // anonymous probe, measured). Its blobs scope names hits' projects by id
    // only — owner/repository is nowhere in the item — so code stays unshaped.
    std::span<const backend::SupportDecl> support() const override { return unsupported_; }
    std::span<const backend::ValuesDecl>  option_values() const override { return option_values_; }

private:
    static constexpr backend::SupportDecl unsupported_[] = {
        {backend::Op::search_code, backend::Support::unsupported, "gitlab's blob-search hits name their project by id; owner/repository is nowhere in the item, and the shape would lie"},
        // (design §3.1): the pipeline is the grain — its log lives on its jobs,
        // its artifacts on its jobs, and gitlab names no workflow entity.
        {backend::Op::run_logs, backend::Support::unsupported, "a pipeline has no log of its own; a job's log does (gitany api projects/{owner}%2F{repo}/jobs/{id}/trace)"},
        // (gitany#25): GitLab's rebase rebases the source onto the target; it does not merge the target in
        {backend::Op::pr_update_branch, backend::Support::unsupported, "GitLab's rebase endpoint (PUT merge_requests/:iid/rebase) rebases the source branch onto the target, which is another operation than merging the base into the head"},
        {backend::Op::job_logs, backend::Support::planned, "the trace route (GET projects/:id/jobs/:id/trace) answered 401 to an anonymous probe on a public project (measured 2026-12-05); its shape waits for a credential"},
        {backend::Op::run_artifacts, backend::Support::unsupported, "a pipeline's artifacts hang off its jobs, not the pipeline (gitany api .../jobs lists them)"},
        {backend::Op::artifact_download, backend::Support::unsupported, "a pipeline's artifacts hang off its jobs, not the pipeline (gitany api .../jobs/<id>/artifacts reads one)"},
        {backend::Op::release_latest, backend::Support::planned, "GitLab names it releases/permalink/latest; not yet measured on an instance"},
        // GitLab's files route (repository/files/:path) has another shape: not yet measured on an instance
        {backend::Op::file_get, backend::Support::planned, "GitLab reads a file through repository/files/:path, a shape not yet measured on an instance"},
        {backend::Op::file_put, backend::Support::planned, "GitLab writes a file through repository/files/:path, a shape not yet measured on an instance"},
        // gitany#33: GitLab's members (projects/:id/members/all, groups/:id/members, an access_level,
        // a numeric user_id resolved from users?username=) wait for a credential on an instance.
        {backend::Op::member_list, backend::Support::planned, "GitLab's members routes (projects/:id/members/all, groups/:id/members) are not yet measured on an instance"},
        {backend::Op::member_get, backend::Support::planned, "GitLab's members routes are not yet measured on an instance"},
        {backend::Op::member_check, backend::Support::planned, "GitLab's members routes are not yet measured on an instance"},
        {backend::Op::member_teams, backend::Support::unsupported, "GitLab has no teams: a role through a group is the member's group source"},
        {backend::Op::member_add, backend::Support::planned, "GitLab's members writes (a numeric user_id and an access_level) are not yet measured on an instance"},
        {backend::Op::member_remove, backend::Support::planned, "GitLab's members writes are not yet measured on an instance"},
        {backend::Op::member_invitations, backend::Support::planned, "GitLab's invitations route (projects/:id/invitations) is not yet measured on an instance"},
        {backend::Op::member_uninvite, backend::Support::planned, "GitLab's invitations route is not yet measured on an instance"},
        {backend::Op::workflow_list, backend::Support::unsupported, "gitlab names no workflow entity: a pipeline is its ref's .gitlab-ci.yml"},
        {backend::Op::workflow_start, backend::Support::unsupported, "a pipeline is started by its ref (gitany api .../pipelines POST ref=…) — no workflow entity to dispatch"},
        // (design §3.1): a commit's results are commit statuses here, and no
        // check runs; that route answered 401 to an anonymous probe (measured
        // 2026-12-03), so its shape waits for a credential.
        {backend::Op::commit_checks, backend::Support::unsupported, "gitlab states a commit's results as commit statuses, not as check runs"},
        {backend::Op::commit_statuses, backend::Support::planned, "the commit statuses route answers 401 to an anonymous probe; the shape is unverified until probed with a credential"},
        {backend::Op::pr_reviews, backend::Support::unsupported, "GitLab has no review state; approvals are another endpoint (GET .../approvals), so gitany does not pretend they are reviews"},
    };
    // The words of --method this platform serves for a merge.
    static constexpr backend::ValuesDecl option_values_[] = {
        {backend::Op::pr_merge, "method", rows::merge_methods, "a merge request is merged or squashed into its target; a rebase onto it is another endpoint there"},
        // a flag with no word it serves: refused by name until a ruleset's bypass is measured here (gitany#25, #1)
        {backend::Op::pr_merge, "admin", {}, "no way past a blocked or behind verdict was measured on this platform: its merge answers for itself"},
    };
    static std::string project_id(std::string_view org, std::string_view repo) {
        return url_encode(std::format("{}/{}", org, repo));
    }

    static std::string repo_path(const Vars& v) { return "/projects/" + project_id(var(v, "owner"), var(v, "repo")); }

    // A GET to `path` (already encoded) with `query` rendered from the vars.
    Result<Request> get(std::string path, std::string_view query, const Vars& vars) const {
        Request r = request("GET", std::move(path), false);
        if (query.empty()) return r;
        auto q = render(query, vars, 1);
        if (!q) return std::unexpected(q.error());
        r.url += "?" + *q;
        return r;
    }

    std::vector<OpSpec> build() const {
        using enum PageStyle;
        return {
            // Repositories › Tags: GET /projects/{id}/repository/tags; a tag's commit is `commit.id`.
            {.op = Op::tags_list, .method = "GET", .path = "projects/{project}/repository/tags",
             .query = rows::list_query, .page = next_header, .fields = rows::tag_fields},
            // Repositories › Create a new tag: `ref` is a commit id or a branch, which
            // gitany resolves first (POST /repository/tags, {"tag_name","ref"}).
            {.op = Op::tag_create, .method = "POST", .path = "projects/{project}/repository/tags",
             .body = R"({{"tag_name":{name},"ref":{sha}}})", .fields = rows::tag_fields, .headers = rows::json_headers},
            // Repositories › Delete a tag.
            {.op = Op::tag_delete, .method = "DELETE", .path = "projects/{project}/repository/tags/{name}"},
            // Repositories › List repository branches.
            {.op = Op::branches_list, .method = "GET", .path = "projects/{project}/repository/branches",
             .query = rows::list_query, .page = next_header, .fields = rows::branch_fields},
            // Repositories › Create a branch: the ref is a commit id or a branch.
            {.op = Op::branch_create, .method = "POST", .path = "projects/{project}/repository/branches",
             .body = R"({{"branch":{name},"ref":{sha}}})", .fields = rows::branch_fields, .headers = rows::json_headers},
            // Repositories › Delete a branch.
            {.op = Op::branch_delete, .method = "DELETE", .path = "projects/{project}/repository/branches/{name}"},
            // Commits › Get a single commit: `sha` is a sha, a branch or a tag, so the
            // same row resolves a name to its commit.
            {.op = Op::commit_get, .method = "GET", .path = "projects/{project}/repository/commits/{ref}",
             .fields = rows::commit_fields},
            // Commits › List commits: `ref_name` selects the branch to walk; without --ref the
            // platform walks its default branch, and the query names none.
            {.op = Op::commits_list, .method = "GET", .path = "projects/{project}/repository/commits",
             .query = "per_page={#limit}&page={#page}&ref_name={ref}", .page = next_header, .fields = rows::commit_fields, .when = "ref"},
            {.op = Op::commits_list, .method = "GET", .path = "projects/{project}/repository/commits",
             .query = "per_page={#limit}&page={#page}", .page = next_header, .fields = rows::commit_fields, .when = "!ref"},
            // Commits › Compare branches, tags or commits: ?from=&to=. The answer's
            // `commits` are the ones `to` adds; no ahead/behind is stated.
            {.op = Op::compare, .method = "GET", .path = "projects/{project}/repository/compare",
             .query = "from={base}&to={head}", .fields = rows::compare_fields, .nested_to = "commits",
             .nested_from = "/commits", .nested_fields = rows::commit_fields},
            // Releases › List releases.
            {.op = Op::releases_list, .method = "GET", .path = "projects/{project}/releases", .query = rows::list_query,
             .page = next_header, .fields = rows::release_fields},
            // Releases › Create a release: the answer is the release; the members are what was given.
            {.op = Op::release_create, .method = "POST", .path = "projects/{project}/releases",
             .fields = rows::release_fields, .headers = rows::json_headers, .body_fields = rows::release_create_fields},
            // Releases › Get a release by a tag name.
            {.op = Op::release_get, .method = "GET", .path = "projects/{project}/releases/{tag}",
             .fields = rows::release_fields},
            // Releases › Get links: GET /releases/{tag}/assets/links; the body is the
            // array, a page of it (page, per_page; X-Next-Page says whether more follow).
            {.op = Op::assets_list, .method = "GET", .path = "projects/{project}/releases/{tag}/assets/links",
             .query = rows::list_query, .page = next_header, .fields = rows::asset_fields},
            // Releases › Delete a link: DELETE /releases/{tag}/assets/links/{id}.
            {.op = Op::asset_delete, .method = "DELETE",
             .path = "projects/{project}/releases/{tag}/assets/links/{asset_id}"},
            // the flow verbs as rows (design §4.4). Projects › Create a project: in the
            // user's namespace, or in the group whose numeric id is --org (namespace_id); the
            // member is absent when no --org was given, so one row states both.
            {.op = Op::repo_create, .method = "POST", .path = "projects", .fields = rows::repo_fields, .headers = rows::json_headers, .vars = rows::visibility_level, .body_fields = rows::repo_create_fields},
            {.op = Op::repo_get, .method = "GET", .path = "projects/{project}", .fields = rows::repo_fields},
            {.op = Op::repo_delete, .method = "DELETE", .path = "projects/{project}", .headers = rows::json_headers},
            // Releases › Delete a release: by the tag.
            {.op = Op::release_delete, .method = "DELETE", .path = "projects/{project}/releases/{tag}", .headers = rows::json_headers},
            // Uploads › Upload a file: a fixed endpoint, a one-field multipart, with the credential.
            // The answer's url is project-relative: the asset is then asked for by name among
            // the release's links (assets_list), and that url is what gitany reports.
            {.op = Op::asset_upload, .steps = rows::upload_steps, .uploaded_url_pointer = "/url"},
            // Merge requests › List merge requests; `state` is opened | closed | all.
{.op = Op::pr_list, .method = "GET", .path = "projects/{project}/merge_requests", .query = rows::state_query,
                         .page = next_header, .fields = rows::pr_fields, .post = Post::pr_state, .vars = rows::state_opened},
            // Merge requests › Get single merge request.
            {.op = Op::pr_get, .method = "GET", .path = "projects/{project}/merge_requests/{number}",
             .fields = rows::pr_fields, .post = Post::pr_state},
            // Merge requests › List a merge request's changed files. `/changes` is
            // one page on every version; `/diffs` pages but is newer than some
            // self-managed instances (design §6.2).
            {.op = Op::pr_files, .method = "GET", .path = "projects/{project}/merge_requests/{number}/changes",
             .items = "/changes", .fields = rows::file_fields},
            // Merge requests › Create merge request.
            {.op = Op::pr_create, .method = "POST", .path = "projects/{project}/merge_requests",
             .body = R"({{"title":{title},"source_branch":{head},"target_branch":{base},"description":{body}}})",
             .fields = rows::discussion_fields, .post = Post::pr_state, .headers = rows::json_headers},
            // Merge requests › Accept merge request: with --method squash the
            // request says so; with merge or nothing, it carries no body.
            {.op = Op::pr_merge, .method = "PUT", .path = "projects/{project}/merge_requests/{number}/merge",
             .headers = rows::json_headers, .when = "method=squash", .body_fields = rows::squash_fields},
            {.op = Op::pr_merge, .method = "PUT", .path = "projects/{project}/merge_requests/{number}/merge",
             .headers = rows::json_headers, .when = "!method=squash", .body_fields = rows::merge_message_fields,
             .body_optional = true},
            // Merge requests › Update merge request, with state_event close.
            {.op = Op::pr_close, .method = "PUT", .path = "projects/{project}/merge_requests/{number}",
             .body = R"({{"state_event":"close"}})", .fields = rows::discussion_fields, .post = Post::pr_state,
             .headers = rows::json_headers},
            // Issues › List issues; `state` is opened | closed | all.
{.op = Op::issue_list, .method = "GET", .path = "projects/{project}/issues", .query = rows::state_query,
                         .page = next_header, .fields = rows::discussion_fields, .post = Post::pr_state, .vars = rows::state_opened},
            // Issues › Get single issue.
            {.op = Op::issue_get, .method = "GET", .path = "projects/{project}/issues/{number}",
             .fields = rows::discussion_fields},
            {.op = Op::issue_create, .method = "POST", .path = "projects/{project}/issues",
             .fields = rows::discussion_fields, .headers = rows::json_headers, .body_fields = rows::issue_create_fields},
            // Issues › Update issue, with state_event close.
            {.op = Op::issue_close, .method = "PUT", .path = "projects/{project}/issues/{number}",
             .body = R"({{"state_event":"close"}})", .fields = rows::discussion_fields, .headers = rows::json_headers},

            // --- the second tier (design §3.1) --------------------------------------------
            // Projects › List all projects (?membership=true: the user's own) and Groups ›
            // List a group's projects (GET /groups/{id}/projects): the path is picked by
            // whether an owner was given, which one template cannot state.
{.op = Op::repo_list, .method = "GET", .path = "groups/{owner}/projects", .query = rows::list_query, .page = next_header,
                         .fields = rows::repo_fields, .when = "owner"},
                        {.op = Op::repo_list, .method = "GET", .path = "projects", .query = "membership=true&per_page={#limit}&page={#page}",
                         .page = next_header, .fields = rows::repo_fields, .when = "!owner"},
            // Projects › Edit project (PUT /projects/{id}): the body carries only the
            // flags that were given, which one template cannot state.
{.op = Op::repo_update, .method = "PUT", .path = "projects/{project}", .fields = rows::repo_fields,
                         .headers = rows::json_headers, .body_fields = rows::repo_update_fields},
            // Projects › Archive a project: POST /projects/{id}/archive. (Unarchive is
            // the same path with DELETE; no verb of gitany's states it, so no row does.)
            {.op = Op::repo_archive, .method = "POST", .path = "projects/{project}/archive",
             .fields = rows::repo_fields, .headers = rows::json_headers},
            // Releases › Update a release: PUT /releases/{tag}; `name` is the title,
            // `description` the notes, and the members are what was given.
            {.op = Op::release_edit, .method = "PUT", .path = "projects/{project}/releases/{tag}",
             .fields = rows::release_fields, .headers = rows::json_headers, .body_fields = rows::release_edit_fields},
            // Merge requests › Update merge request, with the given title and description.
            {.op = Op::pr_edit, .method = "PUT", .path = "projects/{project}/merge_requests/{number}",
             .fields = rows::discussion_fields,
             .post = Post::pr_state, .headers = rows::json_headers, .body_fields = rows::discussion_edit_fields},
            // Merge requests › Update merge request, with state_event reopen.
            {.op = Op::pr_reopen, .method = "PUT", .path = "projects/{project}/merge_requests/{number}",
             .body = R"({{"state_event":"reopen"}})", .fields = rows::discussion_fields, .post = Post::pr_state,
             .headers = rows::json_headers},
            // Merge requests › List merge request notes.
            {.op = Op::pr_comments, .method = "GET", .path = "projects/{project}/merge_requests/{number}/notes",
             .query = rows::list_query, .page = next_header, .fields = rows::comment_fields},
            // Merge requests › Create new merge request note.
            {.op = Op::pr_comment, .method = "POST", .path = "projects/{project}/merge_requests/{number}/notes",
             .body = R"({{"body":{body}}})", .fields = rows::comment_fields, .headers = rows::json_headers},
            // Merge requests › Update merge request with `add_labels` (comma-separated
            // names; docs.gitlab.com/api/merge_requests "#update-mr" attributes).
            {.op = Op::pr_labels, .method = "PUT", .path = "projects/{project}/merge_requests/{number}",
             .query = "add_labels={labels}", .fields = rows::discussion_fields, .post = Post::pr_state},
            // Issues › Edit issue: `add_labels` is the same attribute a merge request takes.
            {.op = Op::issue_labels, .method = "PUT", .path = "projects/{project}/issues/{number}",
             .query = "add_labels={labels}", .fields = rows::discussion_fields, .post = Post::pr_state},
            // Issues › Update issue, with the given title and description.
            {.op = Op::issue_edit, .method = "PUT", .path = "projects/{project}/issues/{number}",
             .fields = rows::discussion_fields,
             .headers = rows::json_headers, .body_fields = rows::discussion_edit_fields},
            // Issues › Update issue, with state_event reopen.
            {.op = Op::issue_reopen, .method = "PUT", .path = "projects/{project}/issues/{number}",
             .body = R"({{"state_event":"reopen"}})", .fields = rows::discussion_fields, .headers = rows::json_headers},
            // Issues › List project issue notes.
            {.op = Op::issue_comments, .method = "GET", .path = "projects/{project}/issues/{number}/notes",
             .query = rows::list_query, .page = next_header, .fields = rows::comment_fields},
            // Issues › Create new issue note.
            {.op = Op::issue_comment, .method = "POST", .path = "projects/{project}/issues/{number}/notes",
             .body = R"({{"body":{body}}})", .fields = rows::comment_fields, .headers = rows::json_headers},
            // Labels › List project labels.
            {.op = Op::labels_list, .method = "GET", .path = "projects/{project}/labels", .query = rows::list_query,
             .page = next_header, .fields = rows::label_fields},
            // Labels › Create a new project label: the body carries the name and the
            // color and description when they were given.
{.op = Op::label_create, .method = "POST", .path = "projects/{project}/labels", .fields = rows::label_fields,
                         .headers = rows::json_headers, .body_fields = rows::label_create_fields},
            // Labels › Delete a label: DELETE /projects/{id}/labels/{label_id}, where GitLab
            // takes the label's title as well as an id (the row asked for an id
            // that no flow read, and the verb exited 1).
            {.op = Op::label_delete, .method = "DELETE", .path = "projects/{project}/labels/{name}"},
            // Milestones › List project milestones; `iid` is the number the UI uses.
            {.op = Op::milestones_list, .method = "GET", .path = "projects/{project}/milestones",
             .query = rows::list_query, .page = next_header, .fields = rows::milestone_fields},
            // search (design §3.1) — scopes name the kind; the token travels.
            {.op = Op::search_repos, .method = "GET", .path = "search",
             .query = "scope=projects&search={query}&per_page={#limit}&page={#page}", .page = next_header,
             .fields = rows::search_repo_fields, .stamp = "repo"},
            {.op = Op::search_issues, .method = "GET", .path = "search",
             .query = "scope=issues&search={query}&per_page={#limit}&page={#page}", .page = next_header,
             .fields = rows::search_discussion_fields, .stamp = "issue"},
            {.op = Op::search_prs, .method = "GET", .path = "search",
             .query = "scope=merge_requests&search={query}&per_page={#limit}&page={#page}", .page = next_header,
             .fields = rows::search_discussion_fields, .stamp = "pr"},
            // CI executions (design §3.1) — `run` stays at the pipeline's
            // grain: a pipeline has no log of its own and its artifacts hang
            // off jobs (declared below), and gitlab names no workflow entity.
            {.op = Op::run_list, .method = "GET", .path = "projects/{project}/pipelines",
             .query = "per_page={#limit}&page={#page}{?ref=branch}{?sha=sha}", .page = next_header,
             .fields = rows::run_fields, .post = Post::run_state},
            {.op = Op::run_get, .method = "GET", .path = "projects/{project}/pipelines/{id}",
             .fields = rows::run_fields, .post = Post::run_state},
            {.op = Op::run_jobs, .method = "GET", .path = "projects/{project}/pipelines/{id}/jobs",
             .query = "per_page={#limit}&page={#page}", .page = next_header,
             .fields = rows::job_fields, .post = Post::run_state},
            {.op = Op::run_cancel, .method = "POST", .path = "projects/{project}/pipelines/{id}/cancel"},
            // The pipeline again (Pipelines › Retry a pipeline). The jobs that did
            // not pass go one by one (Jobs › Retry a job): gitlab states no
            // failed-only route, which is what `run retry --failed` composes.
            {.op = Op::run_retry, .method = "POST", .path = "projects/{project}/pipelines/{id}/retry", .when = "!failed"},
            {.op = Op::job_retry, .method = "POST", .path = "projects/{project}/jobs/{job}/retry"},
        };
    }

    Request request(std::string_view method, std::string path, bool json_body) const {
        Request r;
        r.method = method;
        r.url    = base_ + path;
        if (json_body) r.headers["Content-Type"] = "application/json";
        return r;
    }

    std::string         base_;

    std::vector<OpSpec> rows_; // per instance: the plan closures build urls from base_
};

std::unique_ptr<Backend> make(std::string base) { return std::make_unique<GitlabBackend>(std::move(base)); }

} // namespace gitany::backend::gitlab
