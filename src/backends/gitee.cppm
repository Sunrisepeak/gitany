// gitee adapter — API v5, Gitee's own platform. The header form is UNVERIFIED
// (design §8.1): Gitee documents the query parameter and the alternative
// header "Authorization: token <access_token>"; no request has been sent to
// confirm the header is honoured. The registry therefore says header_auth=false,
// which makes gitany refuse the backend until --allow-query-auth states the
// acknowledgement — and even then the token travels in the HEADER form only:
// a query credential is structurally impossible in gitany.net.
// Shapes from the v5 swagger (gitee.com/api/v5/swagger, swagger_doc.json; each
// row cites its operation). The shapes a template cannot state stay functions:
//   POST   /orgs/{org}/repos                            create under an owner
//   POST   /repos/{owner}/{repo}/releases/{id}/attach_files   multipart field "file"
//   DELETE /repos/{owner}/{repo}/releases/{id}          the id comes from the fetched release
// Every other verb is an OpSpec row (design §4.2). Plans are pure and
// credential-free: gitany.net injects the auth header.

export module gitany.backend:gitee;

import std;
import nlohmann.json;
import gitany.backend.model;

// The rows' tables. Not exported: the partition reaches them through ops().
namespace gitany::backend::gitee::rows {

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
                                         {"private", "visibility", "bool", "private"}};
// A body assembled from what was given: a member per option passed, none for one
// not passed; the create used to write `"private":false` whatever --visibility said.
constexpr BodyField repo_create_fields[]{{"name", "name", "string", "", true}, {"description", "description", "string"},
                                         {"private", "visibility", "bool", "private"}};
constexpr BodyField release_create_fields[]{{"tag_name", "tag", "", "", true}, {"name", "title"}, {"body", "body"},
                                            {"prerelease", "prerelease", "bool", "true"}, {"target_commitish", "target", "string"}};
constexpr std::string_view merge_methods[]{"merge"};   // the v5 merge endpoint states one way
constexpr BodyField release_edit_fields[]{{"tag_name", "tag", "", "", true}, {"name", "title"}, {"body", "body"},
                                          {"prerelease", "prerelease", "bool", "true"}};
// An edit carries what was given and nothing else: a --body alone must not blank the title;
// an issue is named by its repository beside the owner
constexpr BodyField discussion_edit_fields[]{{"title", "title"}, {"body", "body"}};
constexpr BodyField issue_edit_fields[]{{"repo", "repo", "", "", true}, {"title", "title"}, {"body", "body"}};
constexpr BodyArray labels_array[]{{"", "labels", ","}};   // the body is the bare array of names (gitee's shape)
constexpr BodyField label_create_fields[]{{"name", "name", "string", "", true}, {"color", "color", "string", "", true}};  // gitee and gitcode want both
constexpr Step upload_steps[]{
    {.name = "prepare", .method = "GET", .path = "repos/{owner}/{repo}/releases/tags/{tag}", .headers = accept},
    {.name = "put", .method = "POST", .path = "repos/{owner}/{repo}/releases/{$.prepare.id}/attach_files", .body = "@file"}, // "" content type: multipart "file"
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
// user.login, html_url; a pull request adds the two branch refs. Measured
// anonymously on a public repository (2026-12-03, mindspore/mindspore): a
// label is an object with a `name`, the text is `body`, a pull request's head
// commit is `head.sha`.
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
// A v5 milestone is numbered, not id'd.
constexpr FieldMap milestone_fields[] = {
    {"id", "", id},
    {"number", "/number", id},
    {"title", "/title", text},
    {"state", "/state", state},
    {"due_on", "/due_on", rfc3339},
};

// (design §3.1): search — the v5 search endpoints (measured: both answer
// 200 to an anonymous probe). Gitee publishes no pull-request or code search:
// declared below with the reason.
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
    {"repo", "/repository/full_name", text},
    {"url", "/html_url", text},
    {"updated_at", "/updated_at|/created_at", rfc3339},
};

// gitany#33, measured 2026-12-06 with a credential (an account's repository, an organization):
// a collaborator in a list names its access as an object of booleans (admin, push, pull), one
// person's permission route names the word (admin | push | pull); an organization's member names
// `member_role`, one membership `role`. A check of a collaborator answers 204 or 404.
constexpr FieldMap member_fields[] = {
    {"login", "/login", text},
    {"id", "/id", id},
    {"role", "/permissions", permissions_role},
};
constexpr FieldMap member_permission_fields[] = {
    {"login", "/login", text},
    {"id", "/id", id},
    {"role", "/permission", repo_role},
    {"native_role", "/permission", text},
};
constexpr FieldMap org_member_fields[] = {
    {"login", "/login", text},
    {"id", "/id", id},
    {"role", "/member_role", org_role},
    {"native_role", "/member_role", text},
};
constexpr FieldMap org_membership_fields[] = {
    {"login", "/user/login", text},
    {"id", "/user/id", id},
    {"role", "/role", org_role},
    {"native_role", "/role", text},
};

} // namespace gitany::backend::gitee::rows

export namespace gitany::backend::gitee {

class GiteeBackend final : public Backend {
public:
    explicit GiteeBackend(std::string base) : base_(std::move(base)), rows_(build()) {}

    std::string_view id() const override { return "gitee"; }
    Capabilities     caps() const override { return find_builtin("gitee")->caps; }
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

    // The labels a flow gave as "a,b" -> a JSON array of names.
    static nlohmann::json split_labels(std::string_view text) {
        nlohmann::json out = nlohmann::json::array();
        for (const auto part : std::views::split(text, ',')) {
            std::string name(part.begin(), part.end());
            if (!name.empty()) out.push_back(std::move(name));
        }
        return out;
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
            // 获取仓库 Tags: GET /v5/repos/{owner}/{repo}/tags.
            {.op = Op::tags_list, .method = "GET", .path = "repos/{owner}/{repo}/tags", .query = rows::list_query,
             .page = page_param, .fields = rows::tag_fields, .headers = rows::accept},
            // 创建 Tags: POST /v5/repos/{owner}/{repo}/tags with {"tag_name","refs","message"}.
            {.op = Op::tag_create, .method = "POST", .path = "repos/{owner}/{repo}/tags",
             .body = R"({{"tag_name":{name},"refs":{sha},"message":{name}}})", .fields = rows::tag_fields,
             .headers = rows::accept_json},
            // 删除 Tags: DELETE /v5/repos/{owner}/{repo}/tags/{name}.
            {.op = Op::tag_delete, .method = "DELETE", .path = "repos/{owner}/{repo}/tags/{name}", .headers = rows::accept},
            // 获取仓库所有分支 (GET /branches) and 创建分支 (POST, {"refs","branch_name"}).
            {.op = Op::branches_list, .method = "GET", .path = "repos/{owner}/{repo}/branches", .query = rows::list_query,
             .page = page_param, .fields = rows::branch_fields, .headers = rows::accept},
            {.op = Op::branch_create, .method = "POST", .path = "repos/{owner}/{repo}/branches",
             .body = R"({{"refs":{sha},"branch_name":{name}}})", .fields = rows::branch_fields, .headers = rows::accept_json},
            // 删除分支: DELETE /v5/repos/{owner}/{repo}/branches/{name}.
            {.op = Op::branch_delete, .method = "DELETE", .path = "repos/{owner}/{repo}/branches/{name}",
             .headers = rows::accept},
            // 获取仓库具体路径下的内容 ... 提交: GET /commits/{sha}; a ref resolves too.
            {.op = Op::commit_get, .method = "GET", .path = "repos/{owner}/{repo}/commits/{ref}",
             .fields = rows::commit_fields, .headers = rows::accept},
            // 获取仓库的所有提交: `sha` selects the branch to walk; without --ref the platform
            // walks its default branch, and the query names no sha.
            {.op = Op::commits_list, .method = "GET", .path = "repos/{owner}/{repo}/commits",
             .query = "per_page={#limit}&page={#page}&sha={ref}", .page = page_param, .fields = rows::commit_fields,
             .headers = rows::accept, .when = "ref"},
            {.op = Op::commits_list, .method = "GET", .path = "repos/{owner}/{repo}/commits",
             .query = "per_page={#limit}&page={#page}", .page = page_param, .fields = rows::commit_fields,
             .headers = rows::accept, .when = "!ref"},
            // 获取仓库的所有 Release: GET /v5/repos/{owner}/{repo}/releases.
            {.op = Op::releases_list, .method = "GET", .path = "repos/{owner}/{repo}/releases",
             .query = "per_page={#limit}&page={#page}&direction=desc", .page = page_param, .fields = rows::release_fields,
             .headers = rows::accept},
            // 创建 Release: POST /v5/repos/{owner}/{repo}/releases; the members are what was given.
            {.op = Op::release_create, .method = "POST", .path = "repos/{owner}/{repo}/releases",
             .fields = rows::release_fields, .headers = rows::accept_json, .body_fields = rows::release_create_fields},
            // 获取仓库单个 Release: GET /releases/tags/{tag}.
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
            // The same release: its `assets` is the list.
            {.op = Op::assets_list, .method = "GET", .path = "repos/{owner}/{repo}/releases/tags/{tag}",
             .items = "/assets", .fields = rows::asset_fields, .headers = rows::accept},
            // 删除仓库下指定 Release 的指定附件: DELETE /releases/{release_id}/attach_files/{attach_file_id};
            // the core passes the release id as `id` and the asset's id (or name) as `file`.
            {.op = Op::asset_delete, .method = "DELETE",
             .path = "repos/{owner}/{repo}/releases/{release_id}/attach_files/{asset_id}", .headers = rows::accept},
            // the flow verbs as rows (design §4.4). 创建仓库: under the account
            // (POST /v5/user/repos) or an organization (POST /v5/orgs/{owner}/repos), by whether
            // --org was given; 仓库详情与删除 (/v5/repos/{owner}/{repo}).
            {.op = Op::repo_create, .method = "POST", .path = "user/repos", .fields = rows::repo_fields, .headers = rows::accept_json, .when = "!owner", .body_fields = rows::repo_create_fields},
            {.op = Op::repo_create, .method = "POST", .path = "orgs/{owner}/repos", .fields = rows::repo_fields, .headers = rows::accept_json, .when = "owner", .body_fields = rows::repo_create_fields},
            {.op = Op::repo_get, .method = "GET", .path = "repos/{owner}/{repo}", .fields = rows::repo_fields, .headers = rows::accept},
            {.op = Op::repo_delete, .method = "DELETE", .path = "repos/{owner}/{repo}", .headers = rows::accept},
            // 删除仓库 Release: by the id the get read.
            {.op = Op::release_delete, .method = "DELETE", .path = "repos/{owner}/{repo}/releases/{id}", .headers = rows::accept},
            // 上传附件: the release is read first (its id), then a one-field multipart POST
            // under it, with the credential (rows::upload_steps).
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
            // 获取仓库单个 Issue.
            {.op = Op::issue_get, .method = "GET", .path = "repos/{owner}/{repo}/issues/{number}",
             .fields = rows::discussion_fields, .post = Post::pr_state, .headers = rows::accept},
            // 创建 Issue.
            {.op = Op::issue_create, .method = "POST", .path = "repos/{owner}/{repo}/issues",
             .body = R"({{"title":{title},"body":{body}}})", .fields = rows::discussion_fields, .post = Post::pr_state,
             .headers = rows::accept_json},
            // 更新 Issue: PATCH /repos/{owner}/issues/{number} with the `repo` in the
            // body, state closed.
            {.op = Op::issue_close, .method = "PATCH", .path = "repos/{owner}/issues/{number}",
             .body = R"({{"repo":{repo},"state":"closed"}})", .fields = rows::discussion_fields, .post = Post::pr_state,
             .headers = rows::accept_json},

            // --- the second tier (design §3.1) --------------------------------------------
            // 列出授权用户的所有仓库 (GET /v5/user/repos) and 获取一个组织的仓库 (GET
            // /v5/orgs/{org}/repos): the path is picked by whether an owner was given,
            // which one template cannot state.
{.op = Op::repo_list, .method = "GET", .path = "orgs/{owner}/repos", .query = rows::list_query, .page = page_param,
                         .fields = rows::repo_fields, .headers = rows::accept, .when = "owner"},
                        {.op = Op::repo_list, .method = "GET", .path = "user/repos", .query = rows::list_query, .page = page_param,
                         .fields = rows::repo_fields, .headers = rows::accept, .when = "!owner"},
            // 更新仓库设置 (PATCH /v5/repos/{owner}/{repo}): the body carries only the
            // flags that were given, which one template cannot state.
{.op = Op::repo_update, .method = "PATCH", .path = "repos/{owner}/{repo}", .fields = rows::repo_fields,
                         .headers = rows::accept_json, .body_fields = rows::repo_update_fields},
            // 更新仓库 Release: PATCH /v5/repos/{owner}/{repo}/releases/{id}; `tag_name`
            // is required beside the name, body and prerelease being changed.
            {.op = Op::release_edit, .method = "PATCH", .path = "repos/{owner}/{repo}/releases/{id}",
             .fields = rows::release_fields, .headers = rows::accept_json, .body_fields = rows::release_edit_fields},
            // 更新 Pull Request 信息: PATCH /v5/repos/{owner}/{repo}/pulls/{number}.
            {.op = Op::pr_edit, .method = "PATCH", .path = "repos/{owner}/{repo}/pulls/{number}",
             .fields = rows::discussion_fields,
             .post = Post::pr_state, .headers = rows::accept_json, .body_fields = rows::discussion_edit_fields},
            // The same operation's `state` is enumerated closed | open in the swagger.
            {.op = Op::pr_reopen, .method = "PATCH", .path = "repos/{owner}/{repo}/pulls/{number}",
             .body = R"({{"state":"open"}})", .fields = rows::discussion_fields, .post = Post::pr_state,
             .headers = rows::accept_json},
            // 获取某个 Pull Request 的所有评论 / 提交 Pull Request 评论: /pulls/{number}/comments.
            {.op = Op::pr_comments, .method = "GET", .path = "repos/{owner}/{repo}/pulls/{number}/comments",
             .query = rows::list_query, .page = page_param, .fields = rows::comment_fields, .headers = rows::accept},
            {.op = Op::pr_comment, .method = "POST", .path = "repos/{owner}/{repo}/pulls/{number}/comments",
             .body = R"({{"body":{body}}})", .fields = rows::comment_fields, .headers = rows::accept_json},
            // 替换 Pull Request 所有标签: PUT /v5/repos/{owner}/{repo}/pulls/{number}/labels
            // with a JSON array of names, which a template of string values cannot state.
{.op = Op::pr_labels, .method = "PUT", .path = "repos/{owner}/{repo}/pulls/{number}/labels",
                         .fields = rows::discussion_fields, .headers = rows::accept_json, .body_arrays = rows::labels_array},
            // 添加 Issue 标签: POST /v5/repos/{owner}/{repo}/issues/{number}/labels, the
            // bare array of names, as a pull request's labels are.
            {.op = Op::issue_labels, .method = "POST", .path = "repos/{owner}/{repo}/issues/{number}/labels",
             .headers = rows::accept_json, .body_arrays = rows::labels_array},
            // 更新 Issue: PATCH /v5/repos/{owner}/issues/{number} with the `repo` in the
            // body and the fields being changed; `state` open is its "reopen".
            {.op = Op::issue_edit, .method = "PATCH", .path = "repos/{owner}/issues/{number}",
             .fields = rows::discussion_fields,
             .headers = rows::accept_json, .body_fields = rows::issue_edit_fields},
            {.op = Op::issue_reopen, .method = "PATCH", .path = "repos/{owner}/issues/{number}",
             .body = R"({{"repo":{repo},"state":"open"}})", .fields = rows::discussion_fields, .headers = rows::accept_json},
            // 获取仓库某个 Issue 所有的评论 / 创建某个 Issue 评论: /issues/{number}/comments.
            {.op = Op::issue_comments, .method = "GET", .path = "repos/{owner}/{repo}/issues/{number}/comments",
             .query = rows::list_query, .page = page_param, .fields = rows::comment_fields, .headers = rows::accept},
            {.op = Op::issue_comment, .method = "POST", .path = "repos/{owner}/{repo}/issues/{number}/comments",
             .body = R"({{"body":{body}}})", .fields = rows::comment_fields, .headers = rows::accept_json},
            // 获取仓库所有任务标签 (GET /v5/repos/{owner}/{repo}/labels; the operation
            // states no page parameters).
            // gitany#33: the people (reads measured 2026-12-06); an organization's rows first.
            {.op = Op::member_list, .method = "GET", .path = "orgs/{owner}/members", .query = "per_page={#limit}&page={#page}", .page = page_param,
             .fields = rows::org_member_fields, .headers = rows::accept, .when = "org"},
            {.op = Op::member_list, .method = "GET", .path = "repos/{owner}/{repo}/collaborators", .query = "per_page={#limit}&page={#page}",
             .page = page_param, .fields = rows::member_fields, .headers = rows::accept, .when = "!org"},
            {.op = Op::member_get, .method = "GET", .path = "orgs/{owner}/memberships/{user}", .fields = rows::org_membership_fields,
             .headers = rows::accept, .when = "org"},
            {.op = Op::member_get, .method = "GET", .path = "repos/{owner}/{repo}/collaborators/{user}/permission",
             .fields = rows::member_permission_fields, .headers = rows::accept, .when = "!org"},
            {.op = Op::member_check, .method = "GET", .path = "repos/{owner}/{repo}/collaborators/{user}", .headers = rows::accept},
            {.op = Op::labels_list, .method = "GET", .path = "repos/{owner}/{repo}/labels", .page = page_param,
             .fields = rows::label_fields, .headers = rows::accept},
            // 创建仓库任务标签: POST /labels with `name` and `color`, both required.
{.op = Op::label_create, .method = "POST", .path = "repos/{owner}/{repo}/labels", .fields = rows::label_fields,
                         .headers = rows::accept_json, .body_fields = rows::label_create_fields},
            // 删除一个仓库任务标签: DELETE /v5/repos/{owner}/{repo}/labels/{name}.
            {.op = Op::label_delete, .method = "DELETE", .path = "repos/{owner}/{repo}/labels/{name}",
             .headers = rows::accept},
            // 获取仓库所有里程碑: GET /v5/repos/{owner}/{repo}/milestones.
            {.op = Op::milestones_list, .method = "GET", .path = "repos/{owner}/{repo}/milestones",
             .query = rows::list_query, .page = page_param, .fields = rows::milestone_fields, .headers = rows::accept},
            // search (design §3.1) — the v5 search endpoints; `stamp` carries
            // the kind into every item.
            {.op = Op::search_repos, .method = "GET", .path = "search/repositories",
             .query = "q={query}&per_page={#limit}&page={#page}", .page = page_param,
             .fields = rows::search_repo_fields, .headers = rows::accept, .stamp = "repo"},
            {.op = Op::search_issues, .method = "GET", .path = "search/issues",
             .query = "q={query}&per_page={#limit}&page={#page}", .page = page_param,
             .fields = rows::search_discussion_fields, .headers = rows::accept, .stamp = "issue"},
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
        // measured (design §3.1): gitee publishes no compare and no archive
        // endpoint, and nothing verified says a pull request can be closed through
        // the API. Declared, so the refusal says the fact (design §4.3).
        {backend::Op::compare, backend::Support::unsupported, "gitee publishes no compare endpoint"},
        {backend::Op::repo_archive, backend::Support::unsupported, "gitee publishes no archive endpoint: a repository is archived from its web UI"},
        {backend::Op::pr_close, backend::Support::unsupported, "nothing verified says a pull request can be closed through the API; close it from the web UI"},
        {backend::Op::pr_files, backend::Support::planned, "no pull request files endpoint is verified on this platform; `gitany api` can call one if the instance publishes it"},
        {backend::Op::pr_reviews, backend::Support::planned, "no pull request review-state endpoint is verified on this platform; `gitany api` can call one if the instance publishes it"},
        // probes (design §3.1): the v5 search serves repositories and issues;
        // no pull-request or code search is published.
        {backend::Op::search_prs, backend::Support::unsupported, "gitee publishes no pull-request search endpoint (the v5 search serves repositories and issues)"},
        {backend::Op::search_code, backend::Support::unsupported, "gitee publishes no code search endpoint"},
        // probes (design §3.1), measured 2026-12-03 with a credential: an
        // /actions/runs route exists and answers 405 to a GET, actions/runs/{id}
        // and actions/jobs answer 404, and the account's repositories carry no
        // .workflow — no pipeline was there to read a run or a job from.
        {backend::Op::run_list, backend::Support::planned, "the actions/runs route answers 405 to a GET with a credential; no route that lists runs was found"},
        {backend::Op::run_get, backend::Support::planned, "actions/runs/{id} answered 404 to a credentialed probe; the run shape is unverified until a repository with a pipeline is read"},
        {backend::Op::run_cancel, backend::Support::planned, "no cancel route was found with a credential; the account's repositories run no pipeline"},
        {backend::Op::run_retry, backend::Support::planned, "no rerun route was found with a credential; the account's repositories run no pipeline"},
        {backend::Op::run_logs, backend::Support::planned, "no log route was found with a credential; the account's repositories run no pipeline"},
        {backend::Op::pr_update_branch, backend::Support::planned, "no route that brings a pull request's branch up to date was measured on this platform"},
        {backend::Op::job_logs, backend::Support::planned, "no log route was found with a credential; the account's repositories run no pipeline"},
        {backend::Op::run_artifacts, backend::Support::planned, "no artifacts route was found with a credential; the account's repositories run no pipeline"},
        {backend::Op::artifact_download, backend::Support::planned, "no artifacts route was found with a credential; the account's repositories run no pipeline"},
        {backend::Op::release_latest, backend::Support::planned, "releases/latest answered 404 on the repositories probed (2026-12-04), none of which had a release; unmeasured on one that has"},

        {backend::Op::run_jobs, backend::Support::planned, "actions/jobs answered 404 to a credentialed probe; the job shape is unverified until a repository with a pipeline is read"},
        {backend::Op::job_retry, backend::Support::planned, "no single-job route was found with a credential; the account's repositories run no pipeline"},
        {backend::Op::workflow_list, backend::Support::unsupported, "the probe found no workflow route (gitee's pipelines live outside the v5 API)"},
        {backend::Op::workflow_start, backend::Support::unsupported, "the probe found no workflow route (gitee's pipelines live outside the v5 API)"},
        // measured anonymously (2026-12-03) on public repositories: the
        // check-runs route answers an empty list (its item shape is unverified),
        // and the status routes answer 404 Commit not found.
        {backend::Op::commit_checks, backend::Support::planned, "the check-runs route answered an empty list to anonymous probes of public repositories; the item shape is unverified"},
        {backend::Op::commit_statuses, backend::Support::planned, "the commit status routes answer 404 Commit not found to an anonymous probe"},
        // gitany#33: the reads are measured; a write needs a second account to add, which the probe
        // account does not have (the routes: PUT and DELETE repos/{owner}/{repo}/collaborators/{user},
        // permission pull | push | admin; PUT and DELETE orgs/{owner}/memberships/{user}, role member | admin).
        {backend::Op::member_teams, backend::Support::unsupported, "gitee's v5 API has no teams"},
        {backend::Op::member_add, backend::Support::planned, "the collaborator and membership writes are not yet measured on gitee (no second account to add)"},
        {backend::Op::member_remove, backend::Support::planned, "the collaborator and membership writes are not yet measured on gitee (no second account to add)"},
        {backend::Op::member_invitations, backend::Support::planned, "no invitation route was measured on gitee; it adds a collaborator directly"},
        {backend::Op::member_uninvite, backend::Support::planned, "no invitation route was measured on gitee; it adds a collaborator directly"},
    };
    // The words of --method this platform serves for a merge: the reference
    // states one. Not measured — a merge is final, none was spent on it.
    static constexpr backend::ValuesDecl option_values_[] = {
        {backend::Op::pr_merge, "method", rows::merge_methods, "the v5 merge endpoint states one way to merge, and none other was measured"},
        // a flag with no word it serves: refused by name until a ruleset's bypass is measured here (gitany#25, #1)
        {backend::Op::pr_merge, "admin", {}, "no way past a blocked or behind verdict was measured on this platform: its merge answers for itself"},
        {backend::Op::member_list, "team", {}, "gitee's v5 API has no teams"},
        {backend::Op::member_get, "team", {}, "gitee's v5 API has no teams"},
    };

    std::vector<OpSpec> rows_; // per instance: the plan closures build urls from base_
};

std::unique_ptr<Backend> make(std::string base) { return std::make_unique<GiteeBackend>(std::move(base)); }

} // namespace gitany::backend::gitee
