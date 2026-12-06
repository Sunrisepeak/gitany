// gitcode adapter — Gitee-style API v5, Bearer header.
// Header support measured directly against api.gitcode.com (GET /user):
// Authorization: Bearer -> 200, PRIVATE-TOKEN -> 200, X-Gitee-Token -> 401.
// Shapes from the published API reference (docs.gitcode.com/docs/apis, 2026-12;
// each row cites its page) and the xlings mirror tool that has run against it
// for ~1400 assets. The shapes a template cannot state stay functions:
//   GET    /repos/{owner}/{repo}/releases/{tag}/upload_url?file_name=X
//          -> {url: pre-signed, headers: {...}}  then PUT the bytes to url,
//             sending those headers unchanged and NO credential header.
// The reference publishes no release-delete endpoint (only attachment delete),
// so the registry says release_delete=false and the command is refused; it
// publishes no repository-archive endpoint either, so no row states one.
// Every other verb is an OpSpec row (design §4.2). Plans are pure and
// credential-free: gitany.net injects the auth header.

export module gitany.backend:gitcode;

import std;
import nlohmann.json;
import gitany.backend.model;

// The rows' tables. Not exported: the partition reaches them through ops().
namespace gitany::backend::gitcode::rows {

// A contents write: the message, the bytes as base64, the sha it replaces when
// it replaces one, the branch when one is named.
constexpr BodyField file_put_fields[]{{"message", "message", "string", "", true}, {"content", "content", "string", "", true},
                                      {"sha", "sha", "string"}, {"branch", "branch", "string"}};

using enum Conv;

constexpr Header accept[]     = {{"Accept", "application/json"}};
constexpr Header accept_json[] = {{"Accept", "application/json"}, {"Content-Type", "application/json"}};
constexpr std::string_view list_query = "per_page={#limit}&page={#page}";

// the primitives (design §4.2): the shapes v0.2's plan closures stated in code.
constexpr BodyField repo_update_fields[]{{"name", "name", "string"}, {"description", "description", "string"},
                                         {"private", "visibility", "bool", "private"}};   // gitcode also takes default_branch, but no flag of `repo update` names it: not stated
// A body assembled from what was given: a member per option passed, none for one
// not passed; the create used to write `"private":false` whatever --visibility said.
constexpr BodyField repo_create_fields[]{{"name", "name", "string", "", true}, {"description", "description", "string"},
                                         {"private", "visibility", "bool", "private"}};
constexpr Var body_is_tag[]{Var{.name = "body", .tmpl = "{tag}"}};
constexpr BodyField release_create_fields[]{{"tag_name", "tag", "", "", true}, {"name", "title"}, {"body", "body"},
                                            {"prerelease", "prerelease", "bool", "true"}, {"target_commitish", "target", "string"}};
constexpr std::string_view merge_methods[]{"merge"};   // the v5 merge endpoint states one way
constexpr BodyField release_edit_fields[]{{"name", "title"}, {"body", "body"}};
// An edit carries what was given and nothing else: a --body alone must not blank the title;
// an issue is named by its repository beside the owner
constexpr BodyField discussion_edit_fields[]{{"title", "title"}, {"body", "body"}};
constexpr BodyField issue_edit_fields[]{{"repo", "repo", "", "", true}, {"title", "title"}, {"body", "body"}};
constexpr BodyArray labels_array[]{{"labels", "labels", ","}};
constexpr BodyField label_create_fields[]{{"name", "name", "string", "", true}, {"color", "color", "string", "", true}};  // gitee and gitcode want both
constexpr Step upload_steps[]{
    {.name = "prepare", .method = "GET", .path = "repos/{owner}/{repo}/releases/{tag}/upload_url", .query = "file_name={file}", .headers = accept},
    {.name = "put", .method = "PUT", .body = "@file", .content_type = "application/octet-stream",
     .url_from = "prepare./url", .headers_from = "prepare./headers", .authed = false},
};

constexpr FieldMap tag_fields[] = {
    {"name", "/name", text},
    {"sha", "/commit/sha", text},
    {"protected", "", text},
};
constexpr FieldMap branch_fields[] = {
    {"name", "/name", text},
    {"sha", "/commit/sha", text},
    {"protected", "/protected", boolean},
};
constexpr FieldMap commit_fields[] = {
    {"sha", "/sha", text},
    {"summary", "/commit/message", first_line},
    {"author", "/commit/author/name", text},
    {"date", "/commit/author/date", rfc3339},
    {"url", "/html_url", text},
};
// A v5 release: `prerelease` is stated, no draft and no publish time.
constexpr FieldMap release_fields[] = {
    {"id", "/id", id},
    {"tag", "/tag_name", text},
    {"name", "/name", text},
    {"draft", "", boolean},
    {"prerelease", "/prerelease", boolean},
    {"created_at", "/created_at", rfc3339},
    {"published_at", "", rfc3339},
    {"url", "/html_url", text},
    {"body", "/body", text},
};
constexpr FieldMap asset_fields[] = {
    {"id", "/id", id},
    {"name", "/name", text},
    {"size", "/size", size},
    {"url", "/browser_download_url", text},
};
// A v5 pull request or issue is GitHub's shape: number, id, title, state,
// user.login, html_url; a pull request adds the two branch refs. Measured with
// a credential (2026-12-03, src-openeuler/mcpp): a label is an object with a
// `name`, the text is `body`, a pull request's head commit is `head.sha`.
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
// A pull request: the discussion shape plus where a push goes. Measured 2026-12-05 on gitee.com
// and on api.gitcode.com with a credential: both carry `base.sha` and `head.repo.full_name` in a list
// and in a get, and neither states a maintainer-edits flag (`maintainer_can_modify` reads null).
constexpr FieldMap pr_fields[] = {
    {"id", "/id", id},
    {"number", "/number", id},
    {"title", "/title", text},
    {"state", "/state", state},
    {"user", "/user/login", text},
    {"head", "/head/ref", text},
    {"base", "/base/ref", text},
    {"head_sha", "/head/sha", text},
    {"base_sha", "/base/sha", text},
    {"head_repo", "/head/repo/full_name", text},
    {"merged", "/merged_at", present},
    {"labels", "/labels", names},
    {"url", "/html_url", text},
    {"created_at", "/created_at", rfc3339},
    {"updated_at", "/updated_at", rfc3339},
    {"body", "/body", text},
};
constexpr FieldMap repo_fields[] = {
    {"id", "/id", id},
    {"name", "/full_name|/name", base_name},
    {"owner", "/full_name|/namespace/path", dir_name},
    {"full_name", "/full_name", text},
    {"visibility", "", text},
    {"private", "/private", boolean},
    {"description", "/description", text},
    {"url", "/html_url", text},
    {"archived", "", boolean},
    {"default_branch", "/default_branch", text},
};
constexpr FieldMap comment_fields[] = {
    {"id", "/id", id},
    {"body", "/body", text},
    {"user", "/user/login", text},
    {"created_at", "/created_at", rfc3339},
    {"url", "", text},
};
constexpr FieldMap label_fields[] = {
    {"id", "/id", id},
    {"name", "/name", text},
    {"color", "/color", text},
    {"description", "", text},
};
constexpr FieldMap milestone_fields[] = {
    {"id", "", id},
    {"number", "/number", id},
    {"title", "/title", text},
    {"state", "/state", state},
    {"due_on", "/due_on", rfc3339},
};

// (design §3.1): search — measured with a credential (probed 2026-12-03):
// both endpoints answer a bare array; a repository hit names its page as
// `web_url`, an issue hit its repository as `repository.full_name`, its number
// as a string, and its times with an offset (+08:00).
constexpr FieldMap search_repo_fields[] = {
    {"id", "/id", id},
    {"title", "/full_name", text},
    {"repo", "/full_name", text},
    {"url", "/web_url|/html_url", text},
    {"updated_at", "/pushed_at|/updated_at", rfc3339},
};
constexpr FieldMap search_discussion_fields[] = {
    {"id", "/id", id},
    {"title", "/title", text},
    {"repo", "/repository/full_name", text},
    {"url", "/html_url", text},
    {"updated_at", "/updated_at|/created_at", rfc3339},
};

// (design §3.1): the actions API — measured with a credential on 2026-12-03
// (gitcode-pipeline/test-pipeline-actions; AtomGit's API docs, /api/v8). A run
// and a job carry one word, in capitals, for the phase and the outcome
// (FAILED, RUNNING, COMPLETED); the times are milliseconds; neither states a
// page url, and the run states no duration.
constexpr FieldMap run_fields[] = {
    {"id", "/workflow_run_id", id},
    {"workflow", "/workflow_name", text},
    {"status", "/status", text},
    {"conclusion", "/status", result_word},
    {"branch", "/head_branch", text},
    {"sha", "/head_sha", text},
    {"url", "", text},
    {"created_at", "/start_time", epoch_ms},
};
constexpr FieldMap job_fields[] = {
    {"id", "/id", id},
    {"name", "/name", text},
    {"status", "/status", text},
    {"conclusion", "/status", result_word},
    {"started_at", "/start_time", epoch_ms},
    {"completed_at", "/end_time", epoch_ms},
    {"url", "", text},
};
// gitany#33, measured 2026-12-06 with a credential (xlings-res): a collaborator names its
// access as Gitee's word (`permission`: admin | push | pull) and GitLab's (`role_name`: Owner |
// Maintainer | Developer | Reporter | Guest, `access_level`), and how it joined (`join_way`:
// inherit, with the group in `source_name`). An organization's member names `member_role`; one
// membership's route answers 405, so a person of an organization is read from the list.
constexpr FieldMap member_fields[] = {
    {"login", "/login", text},
    {"id", "/id", id},
    {"role", "/permission", repo_role},
    {"native_role", "/role_name|/permission", text},
};
constexpr FieldMap org_member_fields[] = {
    {"login", "/login", text},
    {"id", "/id", id},
    {"role", "/member_role", org_role},
    {"native_role", "/member_role", text},
};

} // namespace gitany::backend::gitcode::rows

export namespace gitany::backend::gitcode {

class GitcodeBackend final : public Backend {
public:
    explicit GitcodeBackend(std::string base) : base_(std::move(base)), rows_(build()) {}

    std::string_view id() const override { return "gitcode"; }
    Capabilities     caps() const override { return find_builtin("gitcode")->caps; }
    const std::string& base() const override { return base_; }

    // --- the operation table (design §4.2) ---------------------------------------------
    // Not measured. `refs` is what a new tag or branch points at: a commit id
    // (gitany resolves a branch name first) — never guessed here.
    std::span<const OpSpec> ops() const override { return rows_; }
    std::span<const backend::SupportDecl> support() const override { return unsupported_; }
    std::span<const backend::ValuesDecl>  option_values() const override { return option_values_; }

private:
    static std::string repo_path(const Vars& v) {
        return "/repos/" + std::string(url_encode(var(v, "owner"))) + "/" + std::string(url_encode(var(v, "repo")));
    }

    // A GET to `path` (already encoded) with `query` rendered from the vars.
    Result<Request> get(std::string path, std::string_view query, const Vars& vars) const {
        Request r = request("GET", std::move(path), false);
        if (query.empty()) return r;
        auto q = render(query, vars, 1);
        if (!q) return std::unexpected(q.error());
        r.url += "?" + *q;
        return r;
    }

    // A request to `path` with the JSON body `body`.
    Result<Request> send(std::string_view method, std::string path, const nlohmann::json& body) const {
        Request r = request(method, std::move(path), true);
        r.body    = body.dump();
        return r;
    }

    std::vector<OpSpec> build() const {
        using enum PageStyle;
        return {
            // 获取仓库 Tags: GET /api/v5/repos/{owner}/{repo}/tags.
            {.op = Op::tags_list, .method = "GET", .path = "repos/{owner}/{repo}/tags", .query = rows::list_query,
             .page = page_param, .fields = rows::tag_fields, .headers = rows::accept},
            // 创建 Tags: POST /api/v5/repos/{owner}/{repo}/tags with {"tag_name","refs","message"}.
            {.op = Op::tag_create, .method = "POST", .path = "repos/{owner}/{repo}/tags",
             .body = R"({{"tag_name":{name},"refs":{sha},"message":{name}}})", .fields = rows::tag_fields,
             .headers = rows::accept_json},
            // 删除 Tags: DELETE /api/v5/repos/{owner}/{repo}/tags/{name}.
            {.op = Op::tag_delete, .method = "DELETE", .path = "repos/{owner}/{repo}/tags/{name}", .headers = rows::accept},
            // 获取仓库的所有分支 (GET /branches) and 创建分支 (POST, {"refs","branch_name"}).
            {.op = Op::branches_list, .method = "GET", .path = "repos/{owner}/{repo}/branches", .query = rows::list_query,
             .page = page_param, .fields = rows::branch_fields, .headers = rows::accept},
            {.op = Op::branch_create, .method = "POST", .path = "repos/{owner}/{repo}/branches",
             .body = R"({{"refs":{sha},"branch_name":{name}}})", .fields = rows::branch_fields, .headers = rows::accept_json},
            // 删除分支: DELETE /api/v5/repos/{owner}/{repo}/branches/{name}.
            {.op = Op::branch_delete, .method = "DELETE", .path = "repos/{owner}/{repo}/branches/{name}",
             .headers = rows::accept},
            // 获取仓库的所有提交 (GET /commits/{sha}); a ref resolves too.
            {.op = Op::commit_get, .method = "GET", .path = "repos/{owner}/{repo}/commits/{ref}",
             .fields = rows::commit_fields, .headers = rows::accept},
            // The same operation: `sha` selects the branch to walk; without --ref the platform
            // walks its default branch, and the query names no sha.
            {.op = Op::commits_list, .method = "GET", .path = "repos/{owner}/{repo}/commits",
             .query = "per_page={#limit}&page={#page}&sha={ref}", .page = page_param, .fields = rows::commit_fields,
             .headers = rows::accept, .when = "ref"},
            {.op = Op::commits_list, .method = "GET", .path = "repos/{owner}/{repo}/commits",
             .query = "per_page={#limit}&page={#page}", .page = page_param, .fields = rows::commit_fields,
             .headers = rows::accept, .when = "!ref"},
            // 获取仓库的所有 Release: GET /api/v5/repos/{owner}/{repo}/releases.
            {.op = Op::releases_list, .method = "GET", .path = "repos/{owner}/{repo}/releases",
             .query = "per_page={#limit}&page={#page}&direction=desc", .page = page_param, .fields = rows::release_fields,
             .headers = rows::accept},
            // 创建 Release: POST /api/v5/repos/{owner}/{repo}/releases; the members are what was given.
            // A create with no body is refused with a bare 400 (measured 2026-12-04 on a
            // scratch repository: the same request with a body is 201), so a release
            // given no notes is created with its tag as its notes, as the mirror
            // repositories' releases always were.
            {.op = Op::release_create, .method = "POST", .path = "repos/{owner}/{repo}/releases",
             .fields = rows::release_fields, .headers = rows::accept_json, .when = "body", .body_fields = rows::release_create_fields},
            {.op = Op::release_create, .method = "POST", .path = "repos/{owner}/{repo}/releases",
             .fields = rows::release_fields, .headers = rows::accept_json, .when = "!body", .vars = rows::body_is_tag,
             .body_fields = rows::release_create_fields},
            // 获取仓库的单个 Release (by tag): GET /releases/tags/{tag}.
            {.op = Op::release_get, .method = "GET", .path = "repos/{owner}/{repo}/releases/tags/{tag}",
             .fields = rows::release_fields, .headers = rows::accept},
            // The contents route (measured 2026-12-04 on a scratch repository): a file's
            // blob sha and base64 content; POST creates, PUT replaces the sha it names
            // (a stale one answers 400).
            {.op = Op::file_get, .method = "GET", .path = "repos/{owner}/{repo}/contents/{#path}", .query = "{?ref=ref}",
             .headers = rows::accept},
            {.op = Op::file_put, .method = "POST", .path = "repos/{owner}/{repo}/contents/{#path}", .headers = rows::accept_json,
             .when = "!sha", .body_fields = rows::file_put_fields},
            {.op = Op::file_put, .method = "PUT", .path = "repos/{owner}/{repo}/contents/{#path}", .headers = rows::accept_json,
             .when = "sha", .body_fields = rows::file_put_fields},
            // The latest release (measured 2026-12-04 on xlings-res-1/gitany: 200, the
            // newest release that is not a prerelease, in the release's own shape).
            {.op = Op::release_latest, .method = "GET", .path = "repos/{owner}/{repo}/releases/latest",
             .fields = rows::release_fields, .headers = rows::accept},
            // The same release: its `assets` is the list.
            {.op = Op::assets_list, .method = "GET", .path = "repos/{owner}/{repo}/releases/tags/{tag}",
             .items = "/assets", .fields = rows::asset_fields, .headers = rows::accept},
            // 删除仓库下指定 Release 的指定附件: DELETE /releases/{tag}/attach_files/{attach_file_id}:
            // the attachment's id, which the release's asset list carries (measured 2026-12-06: a
            // name in its place is a 400, gitany#32); the core reads it from the list.
            {.op = Op::asset_delete, .method = "DELETE", .path = "repos/{owner}/{repo}/releases/{tag}/attach_files/{asset_id}",
             .headers = rows::accept},
            // the flow verbs as rows (design §4.4). 创建仓库: under the account
            // (POST /api/v5/user/repos) or an organization (POST /api/v5/orgs/{owner}/repos), by
            // whether --org was given; 仓库详情与删除 (/api/v5/repos/{owner}/{repo}).
            {.op = Op::repo_create, .method = "POST", .path = "user/repos", .fields = rows::repo_fields, .headers = rows::accept_json, .when = "!owner", .body_fields = rows::repo_create_fields},
            {.op = Op::repo_create, .method = "POST", .path = "orgs/{owner}/repos", .fields = rows::repo_fields, .headers = rows::accept_json, .when = "owner", .body_fields = rows::repo_create_fields},
            {.op = Op::repo_get, .method = "GET", .path = "repos/{owner}/{repo}", .fields = rows::repo_fields, .headers = rows::accept},
            {.op = Op::repo_delete, .method = "DELETE", .path = "repos/{owner}/{repo}", .headers = rows::accept},
            // 上传附件: the platform names a pre-signed object-storage url and the headers
            // the bytes must carry (x-obs-*); the credential must not (rows::upload_steps).
            // No release-delete row: declared unsupported (above).
            {.op = Op::asset_upload, .steps = rows::upload_steps},
            // 获取仓库 Pull Requests: `state` is open | closed | all.
            {.op = Op::pr_list, .method = "GET", .path = "repos/{owner}/{repo}/pulls",
             .query = "per_page={#limit}&page={#page}&state={state}", .page = page_param, .fields = rows::pr_fields,
             .post = Post::pr_state, .headers = rows::accept},
            // 获取单个 Pull Request.
            {.op = Op::pr_get, .method = "GET", .path = "repos/{owner}/{repo}/pulls/{number}",
             .fields = rows::pr_fields, .post = Post::pr_state, .headers = rows::accept},
            // 创建 Pull Request.
            {.op = Op::pr_create, .method = "POST", .path = "repos/{owner}/{repo}/pulls",
             .body = R"({{"title":{title},"head":{head},"base":{base},"body":{body}}})",
             .fields = rows::discussion_fields, .post = Post::pr_state, .headers = rows::accept_json},
            // 合并 Pull Request: PUT /pulls/{number}/merge.
            {.op = Op::pr_merge, .method = "PUT", .path = "repos/{owner}/{repo}/pulls/{number}/merge",
             .headers = rows::accept_json},
            // 获取仓库 Issues. The v5 issue shape is GitHub's, whose feed carries
            // pull requests marked with `pull_request`: each is skipped.
            {.op = Op::issue_list, .method = "GET", .path = "repos/{owner}/{repo}/issues",
             .query = "per_page={#limit}&page={#page}&state={state}", .page = page_param, .fields = rows::discussion_fields,
             .post = Post::pr_state, .skip_when_present = "/pull_request", .headers = rows::accept},
            // 获取仓库的某个 Issue.
            {.op = Op::issue_get, .method = "GET", .path = "repos/{owner}/{repo}/issues/{number}",
             .fields = rows::discussion_fields, .post = Post::pr_state, .headers = rows::accept},
            // 创建 Issue.
            {.op = Op::issue_create, .method = "POST", .path = "repos/{owner}/{repo}/issues",
             .body = R"({{"title":{title},"body":{body}}})", .fields = rows::discussion_fields, .post = Post::pr_state,
             .headers = rows::accept_json},
            // 更新 Issue: PATCH /api/v5/repos/{owner}/issues/{number} — the reference puts
            // the repository in the body, not the path — state close.
            {.op = Op::issue_close, .method = "PATCH", .path = "repos/{owner}/issues/{number}",
             .body = R"({{"repo":{repo},"state":"close"}})", .fields = rows::discussion_fields, .post = Post::pr_state,
             .headers = rows::accept_json},

            // --- the second tier (design §3.1) --------------------------------------------
            // 列出授权用户所有仓库 (GET /api/v5/user/repos) and 获取组织项目列表 (GET
            // /api/v5/orgs/{org}/repos): the path is picked by whether an owner was
            // given, which one template cannot state.
{.op = Op::repo_list, .method = "GET", .path = "orgs/{owner}/repos", .query = rows::list_query, .page = page_param,
                         .fields = rows::repo_fields, .headers = rows::accept, .when = "owner"},
                        {.op = Op::repo_list, .method = "GET", .path = "user/repos", .query = rows::list_query, .page = page_param,
                         .fields = rows::repo_fields, .headers = rows::accept, .when = "!owner"},
            // 更新仓库设置 (PATCH /api/v5/repos/{owner}/{repo}): the body carries only
            // the flags that were given, which one template cannot state.
{.op = Op::repo_update, .method = "PATCH", .path = "repos/{owner}/{repo}", .fields = rows::repo_fields,
                         .headers = rows::accept_json, .body_fields = rows::repo_update_fields},
            // 更新仓库 Release: PATCH /api/v5/repos/{owner}/{repo}/releases/{tag}; the
            // reference names the release by tag and takes `name` and `body`.
            {.op = Op::release_edit, .method = "PATCH", .path = "repos/{owner}/{repo}/releases/{tag}",
             .fields = rows::release_fields, .headers = rows::accept_json, .body_fields = rows::release_edit_fields},
            // 更新 Pull Request 信息: PATCH /api/v5/repos/{owner}/{repo}/pulls/{number}.
            {.op = Op::pr_edit, .method = "PATCH", .path = "repos/{owner}/{repo}/pulls/{number}",
             .fields = rows::discussion_fields,
             .post = Post::pr_state, .headers = rows::accept_json, .body_fields = rows::discussion_edit_fields},
            // 获取某个 Pull Request 的所有评论 / 提交 pull request 评论: /pulls/{number}/comments.
            {.op = Op::pr_comments, .method = "GET", .path = "repos/{owner}/{repo}/pulls/{number}/comments",
             .query = rows::list_query, .page = page_param, .fields = rows::comment_fields, .headers = rows::accept},
            {.op = Op::pr_comment, .method = "POST", .path = "repos/{owner}/{repo}/pulls/{number}/comments",
             .body = R"({{"body":{body}}})", .fields = rows::comment_fields, .headers = rows::accept_json},
            // 更新 Pull Request 信息 with `labels`: the reference's own spelling
            // (comma-separated names in the body of the same PATCH).
            {.op = Op::pr_labels, .method = "PATCH", .path = "repos/{owner}/{repo}/pulls/{number}",
             .body = R"({{"labels":{labels}}})", .fields = rows::discussion_fields, .post = Post::pr_state,
             .headers = rows::accept_json},
            // 给 Issue 加标签: the documented update (PATCH /api/v5/repos/{owner}/issues/{number})
            // with the repository in the body and the labels as a comma-separated string, as a
            // pull request's are. Not measured: a label on a test repository was not spent on it.
            {.op = Op::issue_labels, .method = "PATCH", .path = "repos/{owner}/issues/{number}",
             .body = R"({{"repo":{repo},"labels":{labels}}})", .fields = rows::discussion_fields, .post = Post::pr_state,
             .headers = rows::accept_json},
            // 更新 Issue: PATCH /api/v5/repos/{owner}/issues/{number} with the repository
            // in the body and the fields being changed.
            {.op = Op::issue_edit, .method = "PATCH", .path = "repos/{owner}/issues/{number}",
             .fields = rows::discussion_fields,
             .headers = rows::accept_json, .body_fields = rows::issue_edit_fields},
            // The same operation's `state` is enumerated reopen | close.
            {.op = Op::issue_reopen, .method = "PATCH", .path = "repos/{owner}/issues/{number}",
             .body = R"({{"repo":{repo},"state":"reopen"}})", .fields = rows::discussion_fields, .headers = rows::accept_json},
            // 获取仓库某个 Issue 所有的评论 / 创建 Issue 评论: /issues/{number}/comments.
            {.op = Op::issue_comments, .method = "GET", .path = "repos/{owner}/{repo}/issues/{number}/comments",
             .query = rows::list_query, .page = page_param, .fields = rows::comment_fields, .headers = rows::accept},
            {.op = Op::issue_comment, .method = "POST", .path = "repos/{owner}/{repo}/issues/{number}/comments",
             .body = R"({{"body":{body}}})", .fields = rows::comment_fields, .headers = rows::accept_json},
            // 获取仓库所有任务标签: GET /api/v5/repos/{owner}/{repo}/labels (page, per_page).
            // gitany#33: the people (reads measured 2026-12-06); an organization's rows first.
            {.op = Op::member_list, .method = "GET", .path = "orgs/{owner}/members", .query = rows::list_query, .page = page_param,
             .fields = rows::org_member_fields, .headers = rows::accept, .when = "org"},
            {.op = Op::member_list, .method = "GET", .path = "repos/{owner}/{repo}/collaborators", .query = rows::list_query, .page = page_param,
             .fields = rows::member_fields, .post = Post::member_source, .headers = rows::accept, .when = "!org"},
            {.op = Op::member_get, .method = "GET", .path = "repos/{owner}/{repo}/collaborators/{user}/permission",
             .fields = rows::member_fields, .post = Post::member_source, .headers = rows::accept, .when = "!org"},
            {.op = Op::member_check, .method = "GET", .path = "repos/{owner}/{repo}/collaborators/{user}", .headers = rows::accept},
            {.op = Op::labels_list, .method = "GET", .path = "repos/{owner}/{repo}/labels", .query = rows::list_query,
             .page = page_param, .fields = rows::label_fields, .headers = rows::accept},
            // 创建仓库任务标签: POST /labels with `name` and `color`.
{.op = Op::label_create, .method = "POST", .path = "repos/{owner}/{repo}/labels", .fields = rows::label_fields,
                         .headers = rows::accept_json, .body_fields = rows::label_create_fields},
            // 删除一个仓库任务标签: DELETE /api/v5/repos/{owner}/{repo}/labels/{name}.
            {.op = Op::label_delete, .method = "DELETE", .path = "repos/{owner}/{repo}/labels/{name}", .headers = rows::accept},
            // 获取仓库所有里程碑: GET /api/v5/repos/{owner}/{repo}/milestones (page, per_page).
            {.op = Op::milestones_list, .method = "GET", .path = "repos/{owner}/{repo}/milestones", .query = rows::list_query,
             .page = page_param, .fields = rows::milestone_fields, .headers = rows::accept},
            // (design §3.1): search — probed with a credential (2026-12-03): GET
            // /api/v5/search/repositories and /search/issues answer a bare array, paged by
            // page and per_page as every v5 list is.
            {.op = Op::search_repos, .method = "GET", .path = "search/repositories",
             .query = "q={query}&per_page={#limit}&page={#page}", .page = page_param,
             .fields = rows::search_repo_fields, .headers = rows::accept, .stamp = "repo", .page_size = 50},
            // GitCode's search answers 400 to a page over 50 (measured 2026-12-05: 50 reads,
            // 51 to 100 do not), where its other lists take 100.
            {.op = Op::search_issues, .method = "GET", .path = "search/issues",
             .query = "q={query}&per_page={#limit}&page={#page}", .page = page_param,
             .fields = rows::search_discussion_fields, .headers = rows::accept, .stamp = "issue", .page_size = 50},
            // (design §3.1): the actions API lives under /api/v8, beside the v5
            // base — these paths start with `//`, which reads from the host's
            // root. Measured with a credential (2026-12-03): the runs list, a run
            // and its jobs. The list pages by per_page and page with nothing that
            // names the next one; `workflow_name` and `branch` narrow it, and
            // `head_sha` is ignored — so --sha is refused here, by the row.
            {.op = Op::run_list, .method = "GET", .path = "//api/v8/repos/{owner}/{repo}/actions/runs",
             .query = "per_page={#limit}&page={#page}{?workflow_name=workflow}{?branch=branch}", .page = page_param, .items = "/workflow_runs",
             .fields = rows::run_fields, .post = Post::run_state, .headers = rows::accept},
            {.op = Op::run_get, .method = "GET", .path = "//api/v8/repos/{owner}/{repo}/actions/runs/{id}",
             .fields = rows::run_fields, .post = Post::run_state, .headers = rows::accept},
            {.op = Op::run_jobs, .method = "GET", .path = "//api/v8/repos/{owner}/{repo}/actions/runs/{id}/jobs",
             .items = "/jobs", .fields = rows::job_fields, .post = Post::run_state, .headers = rows::accept},
            // 重新运行流水线, 重试失败任务 (the jobs' ids in the body), 停止运行中的流水线实例 —
            // published in AtomGit's API docs, and not spent: the probe account
            // owns no pipeline to run again.
            {.op = Op::run_cancel, .method = "POST", .path = "//api/v8/repos/{owner}/{repo}/actions/runs/{id}/stop",
             .headers = rows::accept_json},
            {.op = Op::run_retry, .method = "POST", .path = "//api/v8/repos/{owner}/{repo}/actions/runs/{id}/rerun",
             .headers = rows::accept_json, .when = "!failed"},
            {.op = Op::run_retry, .method = "POST", .path = "//api/v8/repos/{owner}/{repo}/actions/runs/{id}/retry",
             .body = R"({{"job_run_ids":{#failed_jobs}}})", .headers = rows::accept_json, .when = "failed"},
        };
    }

    Request request(std::string_view method, std::string path, bool json_body) const {
        Request r;
        r.method                = method;
        r.url                   = base_ + path;
        r.headers["Accept"]     = "application/json";
        if (json_body) r.headers["Content-Type"] = "application/json";
        return r;
    }

    std::string         base_;
    // What this platform declares it does not serve (design §4.3): every op of
    // the catalog is a row above or a line here, so a refusal can say why.
    static constexpr backend::SupportDecl unsupported_[] = {
        // measured (design §3.1): gitcode publishes no compare and no archive
        // endpoint, and nothing verified says a pull request can be closed through
        // the API. Declared, so the refusal says the fact (design §4.3).
        {backend::Op::compare, backend::Support::unsupported, "gitcode publishes no compare endpoint"},
        {backend::Op::repo_archive, backend::Support::unsupported, "gitcode publishes no archive endpoint: a repository is archived from its web UI"},
        {backend::Op::pr_close, backend::Support::unsupported, "nothing verified says a pull request can be closed through the API; close it from the web UI"},
        {backend::Op::pr_files, backend::Support::planned, "no pull request files endpoint is verified on this platform; `gitany api` can call one if the instance publishes it"},
        {backend::Op::pr_reviews, backend::Support::planned, "no pull request review-state endpoint is verified on this platform; `gitany api` can call one if the instance publishes it"},
        {backend::Op::pr_reopen, backend::Support::unsupported, "nothing verified says a pull request can be reopened through the API; reopen it from the web UI"},
        {backend::Op::release_delete, backend::Support::unsupported, "gitcode publishes no release-delete API: a release is deleted from the web UI, or a corrected one is published under a new tag"},
        // measured with a credential (design §3.1, probed 2026-12-03): search/code
        // answers 404 — gitcode publishes no code search endpoint; and the issues
        // search states nothing that tells a pull request from an issue, so that
        // kind waits for a verified shape.
        {backend::Op::search_code, backend::Support::unsupported, "gitcode publishes no code search endpoint: search/code answers 404 to an authenticated request"},
        {backend::Op::search_prs, backend::Support::planned, "the issues search states nothing that tells a pull request from an issue; that shape is unverified"},
        // probes (design §3.1), measured with a credential (2026-12-03; AtomGit's
        // API docs, /api/v8): a job's step log is a POST answering JSON, not a
        // byte stream; the workflows route answered an empty list for a
        // repository that has run a workflow, and so did a run's artifacts —
        // their item shapes are unverified. The dispatch route is published
        // (actions/workflows/{id}/dispatches: `ref` and an `inputs` object); its body was not spent.
        {backend::Op::run_logs, backend::Support::unsupported, "a job's step log is a POST query answering JSON (actions/runs/{id}/jobs/{job}/logs), not a byte stream: gitany api -X POST /api/v8/repos/<owner>/<repo>/actions/runs/<id>/jobs/<job>/logs"},
        {backend::Op::pr_update_branch, backend::Support::planned, "no route that brings a pull request's branch up to date was measured on this platform"},
        {backend::Op::job_logs, backend::Support::unsupported, "a job's step log is a POST query answering JSON (actions/runs/{id}/jobs/{job}/logs), not a byte stream: gitany api -X POST /api/v8/repos/<owner>/<repo>/actions/runs/<id>/jobs/<job>/logs"},
        {backend::Op::run_artifacts, backend::Support::planned, "the run's artifacts route answered an empty list to a credentialed probe; the item shape is unverified"},
        {backend::Op::artifact_download, backend::Support::planned, "no artifact has been read from a run here yet, so its archive route is unverified"},

        {backend::Op::workflow_list, backend::Support::planned, "the workflows route answered an empty list for a repository that has run a workflow; the item shape is unverified"},
        {backend::Op::workflow_start, backend::Support::planned, "the dispatch route is published (actions/workflows/{id}/dispatches, /api/v8: `ref` and an `inputs` object); its body's exact shape is unverified — no pipeline was started on the probe account's behalf"},
        // A job is not retried alone: the failed jobs of a run are, by their ids.
        {backend::Op::job_retry, backend::Support::unsupported, "gitcode retries the failed jobs of a run by their ids in one request (actions/runs/{id}/retry); it publishes no single-job route"},
        // measured with a credential (2026-12-03): no commit status or check-run
        // route — v5 and v8 answer 404 Route Not Found.
        {backend::Op::commit_checks, backend::Support::unsupported, "gitcode publishes no check-run route: commits/{sha}/check-runs answers 404 Route Not Found to an authenticated request (v5 and v8)"},
        {backend::Op::commit_statuses, backend::Support::unsupported, "gitcode publishes no commit-status route: commits/{sha}/status answers 404 Route Not Found to an authenticated request (v5 and v8)"},
        // gitany#33: the reads are measured; a write needs a second account to add, which the probe
        // account does not have (the v5 routes follow gitee's: collaborators/{user}, memberships/{user}).
        {backend::Op::member_teams, backend::Support::unsupported, "gitcode's v5 API lists no repository's teams: a role through a group is the member's join_way"},
        {backend::Op::member_add, backend::Support::planned, "the collaborator and membership writes are not yet measured on gitcode (no second account to add)"},
        {backend::Op::member_remove, backend::Support::planned, "the collaborator and membership writes are not yet measured on gitcode (no second account to add)"},
        {backend::Op::member_invitations, backend::Support::planned, "no invitation route was measured on gitcode"},
        {backend::Op::member_uninvite, backend::Support::planned, "no invitation route was measured on gitcode"},
    };
    // The words of --method this platform serves for a merge: the reference
    // states one. Not measured — a merge is final, none was spent on it.
    static constexpr backend::ValuesDecl option_values_[] = {
        {backend::Op::pr_merge, "method", rows::merge_methods, "the v5 merge endpoint states one way to merge, and none other was measured"},
        // a flag with no word it serves: refused by name until a ruleset's bypass is measured here (gitany#25, #1)
        {backend::Op::pr_merge, "admin", {}, "no way past a blocked or behind verdict was measured on this platform: its merge answers for itself"},
        {backend::Op::member_list, "team", {}, "gitcode's v5 API has no teams"},
        {backend::Op::member_get, "team", {}, "gitcode's v5 API has no teams"},
    };

    std::vector<OpSpec> rows_; // per instance: the plan closures build urls from base_
};

std::unique_ptr<Backend> make(std::string base) { return std::make_unique<GitcodeBackend>(std::move(base)); }

} // namespace gitany::backend::gitcode
