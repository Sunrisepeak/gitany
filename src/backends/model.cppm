// gitany.backend.model — the shared vocabulary of the backend layer.
//
// It is its own module for one structural reason (design §2.3, recorded there):
// a module partition must see the primary interface, and the primary must
// re-export its partitions — an explicit import in that pair reads as a cycle
// to a module-graph builder. Partitions therefore import THIS module, the
// primary re-exports it, and the dependency graph stays a tree:
//
//   gitany.backend.model  <-  gitany.backend:github|gitcode|gitee|gitlab
//                         <-  gitany.backend (primary, re-exports all)
//
// Plans carry no credentials: a Request leaving a partition must not contain
// the account's token — auth headers are injected by gitany.net from the
// resolved account, which keeps "token only in headers" enforceable in ONE
// place (design §8.2). The platform facts (URL shapes, field names, which platform
// can delete a release) are DATA inside each partition; nothing here knows a
// platform.
//
// (design §4.2): a platform states its verbs as OpSpec ROWS — method,
// path template, query template, page style, and the field map from its JSON
// to gitany's normalized object. gitany.core renders, sends and maps through one
// flow; a shape a row cannot state keeps a function in the partition.

export module gitany.backend.model;

import std;
// The index has nlohmann.json as a C++23 module (design §11.1: use what the
// index has), so platform answers are parsed, not scanned for substrings.
import nlohmann.json;
import gitany.sanitize;

export namespace gitany::backend {

// Timeout: a bound of gitany's own ran out (the command's deadline, a wait's
// limit), exit 5 as a remote failure is, told apart so a caller can rerun.
enum class ErrCode { Auth, RateLimit, Remote, Verify, Config, Usage, NotFound, Conflict, Internal, Unsupported, Timeout };

// A failure: its class, what happened, what to do next, and the facts an agent
// branches on. `http` is the status the platform answered (0: no response),
// `rate_limited` a 403/429 that the platform's limiter produced, `uncertain`
// a non-idempotent request that may have been applied before the transport
// failed (design §7.5), `retry_after` what the platform asked for.
struct Error {
    ErrCode                  code = ErrCode::Remote;
    std::string              message;
    std::string              remedy; // what the user does next; empty = none
    int                      http = 0;
    bool                     rate_limited = false;
    bool                     uncertain = false;
    // The verb is one the platform says it will serve (design §4.3): the
    // refusal carries the announcement instead of a workaround.
    bool                     planned = false;
    std::chrono::seconds     retry_after{0};
    // What the platform says the token lacks, as it spells it (the permissions
    // header of a refused request); "" = it says nothing. The message then
    // names what to add to the token, not only that the token was refused.
    std::string              permissions;
};

template <typename T>
using Result = std::expected<T, Error>;


// The resources gitany speaks of, and what can be done to each (design §3.1).
// One op per verb (and per step a flow takes); a platform's partition states its
// rows, and a verb the platform lacks is refused with the fact before any request.
// An op is an index, not a bit: the 64 bits of 2026.12.3 were all taken, and a
// platform's set of ops is an OpSet of any size.
enum class Op : std::uint8_t {
    none = 0,
    tags_list,
    tag_create,
    tag_delete,
    branches_list,
    branch_create,
    branch_delete,
    commit_get,
    commits_list,
    compare,
    releases_list,
    assets_list,
    asset_delete,
    pr_list,
    pr_get,
    pr_create,
    pr_merge,
    pr_close,
    issue_list,
    issue_get,
    issue_create,
    issue_close,
    // the second tier (design §3.1)
    repo_list,
    repo_update,
    repo_archive,
    release_edit,
    pr_edit,
    pr_reopen,
    pr_comment,
    pr_comments,
    pr_labels,
    issue_edit,
    issue_reopen,
    issue_comment,
    issue_comments,
    labels_list,
    label_create,
    label_delete,
    milestones_list,
    // a release's own get and create were reached through the pure
    // plan_release_* functions only; as rows they join the table, the functions
    // stay for the upload and verify flows that read a release's assets.
    release_create,
    release_get,
    // the flow verbs as rows (design §4.4) — a repository's create, get
    // and delete; a release's delete (by the id the get read, or by the tag);
    // an asset's upload, in steps.
    repo_create,
    repo_get,
    repo_delete,
    release_delete,
    asset_upload,
    // search (design §3.1) — the platform's own search API as typed verbs,
    // one shape across kinds; the kind is stamped into every item.
    search_repos,
    search_issues,
    search_prs,
    search_code,
    // CI executions (design §3.1) — `run` is one execution, `workflow` the
    // definition and its trigger. `run` stays at the execution's own grain:
    // jobs/stages are `api` (design §3.1 的粒度裁剪).
    run_list,
    run_get,
    run_cancel,
    run_retry,
    run_logs,
    run_artifacts,
    workflow_list,
    workflow_start,
    // an issue's labels (a pull request's were pr_labels): the same write on
    // the other noun, as its own op so a platform can state it apart.
    issue_labels,
    // A run's jobs, read by `run view` and by a retry of the jobs that did not
    // pass (design §3.1); the retry of one job, where a platform retries job
    // by job.
    run_jobs,
    job_retry,
    // A commit's checks: check runs where a platform has them, commit
    // statuses where it states only those.
    commit_checks,
    commit_statuses,
    // the review surface (design §6): a pull request's files and its reviews.
    pr_files,
    pr_reviews,
    // 2026.12.4.1, the scripted profile: one artifact's archive (run download),
    // the platform's own latest release, and one file of a repository read and
    // written through the contents API (file get | put).
    artifact_download,
    release_latest,
    file_get,
    file_put,
    // gitany#25: a pull request's branch brought up to date with its base, and one job's log
    pr_update_branch,
    job_logs,
    // gitany#33: the people of a repository, an organization or a team, one role vocabulary
    // mapped per platform. The reads a flow joins are ops of their own, so a platform states
    // them apart: a collaborator's check (204 or 404), the repository's teams (where a role
    // comes from), the pending invitations.
    member_list,
    member_get,
    member_check,
    member_teams,
    member_add,
    member_remove,
    member_invitations,
    member_uninvite,
};

// Every op of the table, in order: what a platform's rows and its
// declarations together must cover (design §4.3) — the built-ins are
// asserted against it, a platform file is validated against it.
inline constexpr std::array<Op, 78> ops_all{{
    Op::tags_list,
    Op::tag_create,
    Op::tag_delete,
    Op::branches_list,
    Op::branch_create,
    Op::branch_delete,
    Op::commit_get,
    Op::commits_list,
    Op::compare,
    Op::releases_list,
    Op::assets_list,
    Op::asset_delete,
    Op::pr_list,
    Op::pr_get,
    Op::pr_create,
    Op::pr_merge,
    Op::pr_close,
    Op::issue_list,
    Op::issue_get,
    Op::issue_create,
    Op::issue_close,
    Op::repo_list,
    Op::repo_update,
    Op::repo_archive,
    Op::release_edit,
    Op::pr_edit,
    Op::pr_reopen,
    Op::pr_comment,
    Op::pr_comments,
    Op::pr_labels,
    Op::issue_edit,
    Op::issue_reopen,
    Op::issue_comment,
    Op::issue_comments,
    Op::labels_list,
    Op::label_create,
    Op::label_delete,
    Op::milestones_list,
    Op::release_create,
    Op::release_get,
    Op::repo_create,
    Op::repo_get,
    Op::repo_delete,
    Op::release_delete,
    Op::asset_upload,
    Op::search_repos,
    Op::search_issues,
    Op::search_prs,
    Op::search_code,
    Op::run_list,
    Op::run_get,
    Op::run_cancel,
    Op::run_retry,
    Op::run_logs,
    Op::run_artifacts,
    Op::workflow_list,
    Op::workflow_start,
    Op::issue_labels,
    Op::run_jobs,
    Op::job_retry,
    Op::commit_checks,
    Op::commit_statuses,
    Op::pr_files,
    Op::pr_reviews,
    Op::artifact_download,
    Op::release_latest,
    Op::file_get,
    Op::file_put,
    Op::pr_update_branch,
    Op::job_logs,
    Op::member_list,
    Op::member_get,
    Op::member_check,
    Op::member_teams,
    Op::member_add,
    Op::member_remove,
    Op::member_invitations,
    Op::member_uninvite,
}};

// A set of ops: what a platform serves. `a | b` is the set of both; `has(set,
// op)` whether the set holds it, `has(set, other)` whether it holds any of other.
using OpSet = std::bitset<ops_all.size() + 1>;
inline OpSet operator|(Op a, Op b) {
    OpSet s;
    s.set(static_cast<std::size_t>(a));
    s.set(static_cast<std::size_t>(b));
    return s;
}
inline OpSet operator|(OpSet s, Op b) {
    s.set(static_cast<std::size_t>(b));
    return s;
}
inline bool has(const OpSet& verbs, Op op) { return op != Op::none && verbs.test(static_cast<std::size_t>(op)); }
inline bool has(const OpSet& verbs, const OpSet& any) { return (verbs & any).any(); }

// What a platform can do. A false flag is a fact about the platform's API, and the
// command that needs it is refused with the fact, never approximated.
struct Capabilities {
    bool create_repo;
    bool delete_repo;
    bool release_delete;     // false: the platform publishes no API to delete a release (gitcode)
    bool immutable_release;
    bool asset_sha256_remote; // whether the platform states hashes itself
    bool header_auth;         // false = the header form is UNVERIFIED (design §8.1)
    std::string_view auth_header;
    // The general surface (design §3.1): the resource × verb bits the platform serves.
    // verbs still reached through a plan_*/parse_* pair carry their bit
    // here; verbs stated as OpSpec rows add theirs through Backend::verbs().
    OpSet verbs{};
};

// The name the CLI and the history use: "tag.list", "pr.merge", ...
inline std::string to_string(Op op) {
    switch (op) {
    case Op::run_list:       return "run.list";
    case Op::run_get:        return "run.view";
    case Op::run_cancel:     return "run.cancel";
    case Op::run_retry:      return "run.retry";
    case Op::run_logs:       return "run.logs";
    case Op::run_artifacts:  return "run.artifacts";
    case Op::workflow_list:  return "workflow.list";
    case Op::workflow_start: return "workflow.start";
    case Op::run_jobs:        return "run.jobs";
    case Op::job_retry:       return "job.retry";
    case Op::commit_checks:   return "commit.checks";
    case Op::commit_statuses: return "commit.statuses";
    case Op::pr_files:        return "pr.files";
    case Op::pr_reviews:      return "pr.reviews";
    case Op::artifact_download: return "run.download";
    case Op::release_latest:  return "release.latest";
    case Op::file_get:        return "file.get";
    case Op::file_put:        return "file.put";
    case Op::pr_update_branch: return "pr.update-branch";
    case Op::job_logs:        return "run.job-logs";
    case Op::member_list:     return "member.list";
    case Op::member_get:      return "member.get";
    case Op::member_check:    return "member.check";
    case Op::member_teams:    return "member.teams";
    case Op::member_add:      return "member.add";
    case Op::member_remove:   return "member.remove";
    case Op::member_invitations: return "member.invitations";
    case Op::member_uninvite: return "member.cancel-invitation";
    case Op::search_repos:  return "search.repo";
    case Op::search_issues: return "search.issue";
    case Op::search_prs:    return "search.pr";
    case Op::search_code:   return "search.code";
    case Op::tags_list:      return "tag.list";
    case Op::tag_create:     return "tag.create";
    case Op::tag_delete:     return "tag.delete";
    case Op::branches_list:  return "branch.list";
    case Op::branch_create:  return "branch.create";
    case Op::branch_delete:  return "branch.delete";
    case Op::commit_get:     return "commit.get";
    case Op::commits_list:   return "commit.list";
    case Op::compare:        return "commit.compare";
    case Op::releases_list:  return "release.list";
    case Op::assets_list:    return "asset.list";
    case Op::asset_delete:   return "asset.delete";
    case Op::pr_list:        return "pr.list";
    case Op::pr_get:         return "pr.get";
    case Op::pr_create:      return "pr.create";
    case Op::pr_merge:       return "pr.merge";
    case Op::pr_close:       return "pr.close";
    case Op::issue_list:     return "issue.list";
    case Op::issue_get:      return "issue.get";
    case Op::issue_create:   return "issue.create";
    case Op::issue_close:    return "issue.close";
    case Op::repo_list:      return "repo.list";
    case Op::repo_update:    return "repo.update";
    case Op::repo_archive:   return "repo.archive";
    case Op::release_edit:   return "release.edit";
    case Op::pr_edit:        return "pr.edit";
    case Op::pr_reopen:      return "pr.reopen";
    case Op::pr_comment:     return "pr.comment";
    case Op::pr_comments:    return "pr.comments";
    case Op::pr_labels:      return "pr.labels";
    case Op::issue_edit:     return "issue.edit";
    case Op::issue_reopen:   return "issue.reopen";
    case Op::issue_comment:  return "issue.comment";
    case Op::issue_comments: return "issue.comments";
    case Op::issue_labels:  return "issue.labels";
    case Op::labels_list:    return "label.list";
    case Op::label_create:   return "label.create";
    case Op::label_delete:   return "label.delete";
    case Op::milestones_list: return "milestone.list";
    case Op::repo_create:     return "repo.create";
    case Op::repo_get:        return "repo.get";
    case Op::repo_delete:     return "repo.delete";
    case Op::release_delete:  return "release.delete";
    case Op::asset_upload:    return "asset.upload";
    case Op::release_create:  return "release.create";
    case Op::release_get:     return "release.get";
    case Op::none:           return "none";
    }
    return "none";
}

// --- the operation table (design §4.2) ---------------------------------------------

// How a list says "there is another page" (design §4.2).
enum class PageStyle : std::uint8_t {
    none,        // not a list
    link_next,   // Link: <...>; rel="next" (github)
    next_header, // X-Next-Page / X-Total-Pages (gitlab)
    page_param,  // nothing states the end: a short page (or an empty one) ends it
};

// What a platform's JSON value becomes in gitany's normalized object (design §4.2).
enum class Conv : std::uint8_t {
    text,      // a string as is; a number or bool as its spelling; absent -> null
    id,        // a number or a string -> a string (64-bit ids never lose digits)
    number,    // a number (or a numeric string) -> a number
    boolean,   // a bool, "true"/"false", or a number -> a bool
    first_line,// a multi-line text -> its first line
    state,     // the platform's vocabulary -> open | closed | merged | other
    rfc3339,   // the platform's ISO 8601 text -> UTC "YYYY-MM-DDTHH:MM:SSZ"
    size,      // a number of bytes (number or numeric string) -> a number
    present,   // non-null and non-empty -> true
    base_name, // a path's last segment ("o/r" -> "r"; no slash -> the text)
    dir_name,  // a path's leading segments ("a/b/r" -> "a/b"; no slash -> the text)
    web_repo,  // a web URL's owner/repository ("…/o/r/-/issues/1" -> "o/r", "…/o/r/blob/x" -> "o/r")
    names,     // an array of objects (or of strings) -> their names, an array of strings
    epoch_ms,    // milliseconds since the epoch (a platform's timestamp; 0 = none) -> UTC "YYYY-MM-DDTHH:MM:SSZ"
    result_word, // a status word that names a result, in whatever case -> success | failure | cancelled | skipped | timed_out; null for any other word
    merge_state, // a platform's mergeability word -> clean | conflict | blocked | behind | draft | unstable | unknown | other
    review_state,// a review state -> approved | changes_requested | commented | pending | dismissed | other
    change_status, // a change object's new_file/deleted_file/renamed_file -> added | removed | renamed | modified | changed
    digest,      // "sha256:<hex>" or "<hex>" -> the lowercase hex; another algorithm's digest -> null
    // gitany#33, a role in gitany's words; a word the table does not hold reads null (the
    // platform's own word stays in `native_role`): a repository's role (read | triage | write |
    // maintain | admin) from a word (GitHub's role_name, Gitee's and GitCode's permission, GitLab's
    // and GitCode's role names), from an object of booleans (the highest that is true), or an
    // organization's (member | owner) and a team's (member | maintainer).
    repo_role,
    permissions_role,
    org_role,
    team_role,
};

struct FieldMap {
    std::string_view to;     // the normalized key ("tag")
    std::string_view from;   // a JSON pointer into the platform's object ("/tag_name"); several separated by `|`: the first that names something
    Conv            conv = Conv::text;
};

// Shapes a row states after the mapping: a pull request's `merged` makes its
// state "merged" whatever the platform's state word says.
// A member a GitLab-like platform lists (GitCode, measured 2026-12-06) names how it joined:
// `join_way: inherit` with the group in `source_name` is a role through the group, any other
// way a grant of the repository's own (gitany#33).
enum class Post : std::uint8_t { none, pr_state, run_state, member_source };

// The primitives (design §4.2): what v0.2's plan closures stated in code.
// A derived variable rendered before the templates, through a vocabulary when
// it has one (xgit's word -> the platform's; a word with no entry passes as is).
struct Var {
    std::string_view name; // "ref", "state"
    std::string_view tmpl; // "refs/tags/{name}", "{state}": text, {x} replaced raw
    std::span<const std::pair<std::string_view, std::string_view>> map = {};
};
// A body member written only when its variable is given.
struct BodyField {
    std::string_view name;         // the platform's member: "private"
    std::string_view from;         // the variable: "visibility"
    std::string_view type;         // "" | "string" | "bool" (true iff the variable equals `truth`) | "number"
    std::string_view truth;        // for "bool"
    bool            required = false; // the verb refuses when the variable is not given
};
// A body member that is an array of a variable's parts.
struct BodyArray {
    std::string_view name;  // "labels"
    std::string_view from;  // "labels"
    std::string_view split; // ","
};

// A body member that is an object of a variable's pairs ("inputs" of a
// workflow dispatch): the variable's items split by `item_sep`, each at its
// first `kv_sep`. Given nothing, the member is left out.
struct BodyPair {
    std::string_view name;      // "inputs"
    std::string_view from;      // "inputs"
    char             item_sep;  // '\n'
    char             kv_sep;    // '='
};

// A request header a row sends with every request.
struct Header {
    std::string_view name;
    std::string_view value;
};

// One request of a multi-step verb (design §4.4): an asset's upload asks where
// the bytes go (a prepare step), then sends them there. A step is a row's
// method/path/query/body/headers plus where a later step's url and headers
// come from — an earlier step's answer, read by a JSON pointer.
struct Step {
    std::string_view name;         // "prepare" | "put": what later steps refer to
    std::string_view method;
    std::string_view path;         // relative to the base; "" when `url_from` names the url
    std::string_view query;        // rendered and appended: "name={file}"
    std::string_view body;         // a template, or "@file" for the asset's bytes
    std::string_view content_type; // of the bytes; "" = a one-field multipart "file"
    std::span<const Header> headers;
    std::string_view url_from;     // "prepare./upload_url": the step, then a pointer into its answer
    std::string_view url_cut;      // a uri-template suffix cut from that url ("{")
    std::string_view headers_from; // "prepare./headers": an object of headers the answer names
    bool            authed = true; // false: the bytes go without the credential (another host)
};

// What a platform states about a verb (design §4.3). A row says supported;
// a declaration says why a verb is not; nothing at all is undeclared — a defect
// in a built-in, an error in a platform file. Refused before any request.
enum class Support : std::uint8_t { supported, unsupported, planned, undeclared };

struct SupportDecl {
    Op               op;
    Support          state;  // unsupported | planned
    std::string_view reason; // the platform's own fact, said to the user
};

// What a platform states about the values of an option (beside SupportDecl):
// the words of gitany's vocabulary its rows cover for that verb, and why
// another word is refused. Nothing stated: every word the option names.
struct ValuesDecl {
    Op                                 op;
    std::string_view                   option; // the option's variable: "method"
    std::span<const std::string_view>  values; // the words the platform serves
    std::string_view                   reason; // said when another word is given
};

inline constexpr std::string_view to_string(Support s) {
    switch (s) {
    case Support::supported:   return "supported";
    case Support::unsupported: return "unsupported";
    case Support::planned:     return "planned";
    case Support::undeclared:  return "undeclared";
    }
    return "undeclared";
}

using Vars = std::map<std::string, std::string, std::less<>>;

// --- template rendering and field mapping: the mechanism, platform-free ------------

// Percent-encoding of one path segment or query value (RFC 3986 unreserved
// characters kept). A tag with a slash, a project path used as a GitLab id,
// a file name with a space: each is ONE segment.
inline std::string url_encode(std::string_view text) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size() * 3);
    for (unsigned char c : text) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
            c == '_' || c == '.' || c == '~')
            out.push_back(static_cast<char>(c));
        else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 15]);
        }
    }
    return out;
}

// The parts of a URL a send decides by: the scheme, the host (lowercase; an
// address in brackets keeps them) and the port text ("" when none). Parsed
// the one way every send path reads a URL, because two readers that read one
// URL differently are a way past the allow-list: tinyhttps takes
// the text before the first ':' of the authority as the host and counts only
// digits as the port, so `https://127.0.0.1:8443@api.github.com/user` was host
// api.github.com to gitany's check and host 127.0.0.1:8443 to the transport,
// and the credential went to the loopback listener. So the authority — from
// `://` to the first `/`, `?` or `#` — may carry no `@` (an API URL has no
// use for userinfo), its port is digits only, and the scheme is a scheme.
struct UrlAuthority {
    std::string scheme;
    std::string host;
    std::string port;
};
inline std::expected<UrlAuthority, std::string> url_authority(std::string_view url) {
    const auto sep = url.find("://");
    if (sep == std::string_view::npos) return std::unexpected("no scheme (an API URL is https://…)");
    auto lower = [](std::string s) {
        std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    };
    UrlAuthority a;
    a.scheme = lower(std::string(url.substr(0, sep)));
    if (a.scheme.empty() || !std::isalpha(static_cast<unsigned char>(a.scheme.front())) ||
        a.scheme.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789+-.") != std::string::npos)
        return std::unexpected("the scheme is not a URL scheme");
    const auto rest       = url.substr(sep + 3);
    const auto authority  = rest.substr(0, rest.find_first_of("/?#"));
    std::string_view tail = authority;
    if (authority.empty()) return std::unexpected("no host");
    if (authority.find('@') != std::string_view::npos) return std::unexpected("the URL carries userinfo ('user@host'), which an API URL never does");
    if (authority.front() == '[') { // an IP address: the host runs to the closing bracket
        const auto close = authority.find(']');
        if (close == std::string_view::npos) return std::unexpected("an address in brackets is not closed");
        a.host = lower(std::string(authority.substr(0, close + 1)));
        tail   = authority.substr(close + 1);
    } else {
        const auto colon = authority.find(':');
        a.host = lower(std::string(authority.substr(0, colon)));
        tail   = colon == std::string_view::npos ? std::string_view{} : authority.substr(colon);
    }
    if (a.host.empty()) return std::unexpected("no host");
    if (!tail.empty()) {
        if (tail.front() != ':') return std::unexpected("text after the host that is not a port");
        a.port = std::string(tail.substr(1));
        if (a.port.empty() || a.port.find_first_not_of("0123456789") != std::string::npos) return std::unexpected("the port is not a number");
    }
    return a;
}

inline bool is_raw_number(std::string_view name) { return !name.empty() && name.front() == '#'; }

// {name} -> encoded segment / value; {#name} -> raw; {project} -> "owner%2Frepo".
// {=name} -> in a body, the value as the inside of a string literal (escaped,
// unquoted): the way two values join inside one literal. Raw text there let an
// answer's quote close the string and open a member of its own.
// `{{` and `}}` are a literal brace: a JSON body is written once, with its
// own braces doubled (R"({{"tag_name":{tag}}})").
// A name the vars lack is an internal error (a row and a flow disagree: a bug).
inline std::expected<std::string, Error> render(std::string_view text, const Vars& vars, int kind /* 0 path, 1 query, 2 body */) {
    std::string out;
    out.reserve(text.size() + 32);
    for (std::size_t i = 0; i < text.size();) {
        const char c = text[i];
        if (c != '{' && c != '}') { // a literal run, up to the next brace
            const auto next = text.find_first_of("{}", i);
            const auto stop = next == std::string_view::npos ? text.size() : next;
            out.append(text.substr(i, stop - i));
            i = stop;
            continue;
        }
        if (c == '}') { // `}}` is a literal closing brace; a single one is a stray, kept
            out.push_back('}');
            i += (i + 1 < text.size() && text[i + 1] == '}') ? 2 : 1;
            continue;
        }
        if (i + 1 < text.size() && text[i + 1] == '{') { // `{{` opens a JSON object literally
            out.push_back('{');
            i += 2;
            continue;
        }
        const auto close = text.find('}', i + 1);
        if (close == std::string_view::npos)
            return std::unexpected(Error{ErrCode::Internal, std::format("template '{}' has an unterminated placeholder", text),
                                         "this is a bug in an OpSpec row"});
        std::string name(text.substr(i + 1, close - i - 1));
        const bool raw = is_raw_number(name);
        const bool inner = !raw && !name.empty() && name.front() == '=';
        if (raw || inner) name.erase(name.begin());
        // `{?key=name}`: an extra query parameter, `&key=value`, sent only when
        // the variable is given — nothing at all otherwise. A list's filters are
        // optional by nature, and before this a template could not say "this
        // parameter only when asked": every name had to be given.
        if (!raw && !inner && !name.empty() && name.front() == '?') {
            const auto eq = name.find('=');
            if (kind != 1 || eq == std::string::npos)
                return std::unexpected(Error{ErrCode::Internal, std::format("template '{}' uses {{?{}}} outside a query, or names no '=variable'", text, name.substr(1)),
                                         "this is a bug in an OpSpec row"});
            const auto part = vars.find(name.substr(eq + 1));
            if (part != vars.end() && !part->second.empty()) out.append("&").append(name.substr(1, eq - 1)).append("=").append(url_encode(part->second));
            i = close + 1;
            continue;
        }
        if (name == "project") {
            const auto o = vars.find("owner"), r = vars.find("repo");
            if (o == vars.end() || r == vars.end())
                return std::unexpected(Error{ErrCode::Internal, "template uses {project} without owner/repo", "this is a bug in a flow"});
            out.append(url_encode(o->second + "/" + r->second)); // already one segment
            i = close + 1;
            continue;
        }
        const auto it = vars.find(name);
        if (it == vars.end())
            return std::unexpected(Error{ErrCode::Internal, std::format("template '{}' wants {{{}}}, which the flow did not give", text, name),
                                     "this is a bug in an OpSpec row or its flow"});
        if (raw) out.append(it->second);
        else if (inner) {
            if (kind != 2)
                return std::unexpected(Error{ErrCode::Internal, std::format("template '{}' uses {{={}}} outside a body", text, name),
                                         "this is a bug in an OpSpec row"});
            const auto literal = nlohmann::json(it->second).dump();
            out.append(std::string_view(literal).substr(1, literal.size() - 2)); // the quotes go, the escapes stay
        } else if (kind == 2) out.append(nlohmann::json(it->second).dump());
        else out.append(url_encode(it->second));
        i = close + 1;
    }
    return out;
}

// A derived variable's template (Var::tmpl): text, {x} replaced by the value raw
// ("" when the vars lack it) — a ref is spelled "refs/tags/" around a name, a
// template of JSON values cannot say that.
inline std::string render_text(std::string_view text, const Vars& vars) {
    std::string out;
    out.reserve(text.size() + 16);
    for (std::size_t i = 0; i < text.size();) {
        if (text[i] != '{') {
            out.push_back(text[i++]);
            continue;
        }
        const auto close = text.find('}', i + 1);
        if (close == std::string_view::npos) {
            out.append(text.substr(i));
            break;
        }
        const auto it = vars.find(text.substr(i + 1, close - i - 1));
        if (it != vars.end()) out.append(it->second);
        i = close + 1;
    }
    return out;
}

// A JSON pointer ("/commit/message") read without exceptions: absent or
// mistyped -> null.
inline const nlohmann::json& at_pointer(const nlohmann::json& j, std::string_view pointer) {
    static const nlohmann::json nil = nlohmann::json(nullptr);
    const nlohmann::json* cur = &j;
    std::size_t             i = 0;
    while (i < pointer.size()) {
        if (pointer[i] != '/' || !cur->is_object()) return nil;
        const auto slash = pointer.find('/', ++i);
        const auto token = pointer.substr(i, slash == std::string_view::npos ? std::string_view::npos : slash - i);
        std::string key; // ~1 is '/', ~0 is '~'
        for (std::size_t k = 0; k < token.size(); ++k) {
            if (token[k] == '~' && k + 1 < token.size() && token[k + 1] == '0') { key += '~'; ++k; }
            else if (token[k] == '~' && k + 1 < token.size() && token[k + 1] == '1') { key += '/'; ++k; }
            else key += token[k];
        }
        const auto found = cur->find(key);
        if (found == cur->end()) return nil;
        cur = &*found;
        if (slash == std::string_view::npos) break;
        i = slash; // the next token opens with that slash
    }
    return *cur;
}

// Seconds since the epoch -> UTC "YYYY-MM-DDTHH:MM:SSZ" (Howard Hinnant's
// civil-from-days; floor division, so dates before 1970 read too).
inline std::string format_epoch(long long secs) {
    long long days = secs / 86400;
    long long rem  = secs % 86400;
    if (rem < 0) { rem += 86400; --days; }
    const long long z = days + 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const long long yy = static_cast<long long>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned dd = doy - (153 * mp + 2) / 5 + 1;
    const unsigned mm = mp < 10 ? mp + 3 : mp - 9;
    return std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}Z", yy + (mm <= 2 ? 1 : 0), mm, dd, rem / 3600, (rem % 3600) / 60, rem % 60);
}

// ISO 8601 with an optional fraction and offset -> seconds since the epoch,
// UTC. Nothing when the text does not read as a date.
inline std::optional<long long> epoch_seconds(std::string_view text) {
    auto digits = [&](std::size_t pos, int n) {
        int v = 0;
        for (std::size_t k = 0; k < static_cast<std::size_t>(n); ++k) {
            if (pos + k >= text.size() || !std::isdigit(static_cast<unsigned char>(text[pos + k]))) return -1;
            v = v * 10 + (text[pos + k] - '0');
        }
        return v;
    };
    auto fixed = [&](std::size_t pos, char c) { return pos < text.size() && text[pos] == c; };
    const int y = digits(0, 4);
    if (y < 0 || !fixed(4, '-')) return std::nullopt;
    const int mo = digits(5, 2), d = digits(8, 2);
    if (mo < 1 || mo > 12 || !fixed(7, '-') || d < 1 || d > 31) return std::nullopt;
    int h = 0, mi = 0, s = 0, off = 0;
    std::size_t pos = 10;
    if (pos < text.size() && (text[pos] == 'T' || text[pos] == ' ' || text[pos] == 't')) {
        h = digits(pos + 1, 2);
        mi = digits(pos + 4, 2);
        if (h < 0 || !fixed(pos + 3, ':') || mi < 0) return std::nullopt;
        pos += 6;
        if (fixed(pos, ':')) {
            s = digits(pos + 1, 2);
            if (s < 0) return std::nullopt;
            pos += 3;
        }
        if (fixed(pos, '.')) { // the fraction is dropped
            std::size_t k = pos + 1;
            while (k < text.size() && std::isdigit(static_cast<unsigned char>(text[k]))) ++k;
            pos = k;
        }
        if (pos < text.size() && (text[pos] == 'Z' || text[pos] == 'z')) ++pos;
        else if (pos < text.size() && (text[pos] == '+' || text[pos] == '-')) {
            const char sign = text[pos];
            const int oh = digits(pos + 1, 2);
            int om = 0;
            std::size_t after = pos + 3;
            if (fixed(after, ':')) { om = digits(after + 1, 2); after += 3; } else om = digits(pos + 3, 2);
            if (oh < 0 || om < 0) return std::nullopt;
            off = oh * 3600 + om * 60;
            if (sign == '-') off = -off;
            pos = after;
        }
    }
    const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    static constexpr int cum[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    // `days` counts from 0000-01-01; the epoch is 719527 days later (measured:
    // 1970*365 + 477 leap days among 1..1969).
    const long long days = static_cast<long long>(y) * 365 + (y - 1) / 4 - (y - 1) / 100 + (y - 1) / 400 + cum[mo - 1] +
                           (mo > 2 && leap ? 1 : 0) + d - 1 - 719527; // days since 1970-01-01: the civil count starts at year 0
    return days * 86400 + h * 3600 + mi * 60 + s - off;
}

// The platform's ISO 8601 text -> UTC "YYYY-MM-DDTHH:MM:SSZ". Unparseable text
// is returned as is: a platform's spelling is never dropped, only normalized
// when it reads.
inline std::string rfc3339(std::string_view text) {
    const auto secs = epoch_seconds(text);
    return secs ? format_epoch(*secs) : std::string(text);
}

inline std::string first_line(std::string_view text) {
    const auto nl = text.find_first_of("\r\n");
    return std::string(nl == std::string_view::npos ? text : text.substr(0, nl));
}

// One value through one conversion; the result is null when the platform
// states nothing for it.
inline nlohmann::json convert(const nlohmann::json& v, Conv c) {
    if (v.is_null()) return nullptr;
    switch (c) {
    case Conv::digest: {
        if (!v.is_string()) return nullptr;
        std::string text = v.get<std::string>();
        if (const auto colon = text.find(':'); colon != std::string::npos) {
            if (text.substr(0, colon) != "sha256") return nullptr;
            text = text.substr(colon + 1);
        }
        std::ranges::transform(text, text.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (text.size() != 64 || text.find_first_not_of("0123456789abcdef") != std::string::npos) return nullptr;
        return text;
    }
    case Conv::text:
        if (v.is_string()) return v.get<std::string>();
        if (v.is_number() || v.is_boolean()) return v.dump();
        return nullptr;
    case Conv::id:
        if (v.is_string()) return v.get<std::string>();
        if (v.is_number()) return v.dump();
        return nullptr;
    case Conv::number:
    case Conv::size: {
        if (v.is_number()) return v;
        if (v.is_string()) {
            const auto& s = v.get_ref<const std::string&>();
            if (s.empty()) return nullptr;
            auto parsed = nlohmann::json::parse(s, nullptr, false);
            if (parsed.is_number()) return parsed;
        }
        return nullptr;
    }
    case Conv::boolean:
        if (v.is_boolean()) return v.get<bool>();
        if (v.is_number()) return v.get<double>() != 0.0;
        if (v.is_string()) {
            const auto& s = v.get_ref<const std::string&>();
            if (s == "true") return true;
            if (s == "false") return false;
        }
        return nullptr;
    case Conv::first_line:
        if (v.is_string()) return first_line(v.get_ref<const std::string&>());
        return nullptr;
    case Conv::state: {
        if (!v.is_string()) return nullptr;
        std::string s = v.get<std::string>();
        std::ranges::transform(s, s.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (s == "opened" || s == "open") return "open";
        if (s == "closed") return "closed";
        if (s == "merged") return "merged";
        return "other";
    }
    case Conv::rfc3339:
        if (v.is_string()) return rfc3339(v.get_ref<const std::string&>());
        return nullptr;
    case Conv::present:
        if (v.is_string()) return !v.get_ref<const std::string&>().empty();
        if (v.is_array() || v.is_object()) return !v.empty();
        return true;
    case Conv::base_name:
    case Conv::dir_name: {
        if (!v.is_string()) return nullptr;
        const auto& s    = v.get_ref<const std::string&>();
        const auto  slash = s.rfind('/');
        if (c == Conv::base_name) return slash == std::string::npos ? s : s.substr(slash + 1);
        return slash == std::string::npos ? s : s.substr(0, slash);
    }
    case Conv::web_repo: {
        // From a web URL, owner/repository: the path up to "/-/" (GitLab spells
        // its sub-pages there), else the first two segments (github, gitee,
        // gitcode). The scheme+host is dropped first; a URL without a path
        // names no repository.
        if (!v.is_string()) return nullptr;
        const auto& s      = v.get_ref<const std::string&>();
        const auto  scheme = s.find("://");
        const auto  slash  = s.find('/', scheme == std::string::npos ? 0 : scheme + 3);
        if (scheme == std::string::npos || slash == std::string::npos) return nullptr;
        auto       path = std::string_view(s).substr(slash + 1);
        const auto sub  = path.find("/-/");
        if (sub != std::string_view::npos) path = path.substr(0, sub);
        const auto first  = path.find('/');
        const auto owner  = path.substr(0, first);
        const auto second = first == std::string_view::npos ? std::string_view::npos : path.find('/', first + 1);
        const auto name   = second == std::string_view::npos ? path.substr(first + 1) : path.substr(first + 1, second - first - 1);
        if (owner.empty() || name.empty()) return nullptr;
        return nlohmann::json(std::string(owner) + "/" + std::string(name));
    }
    case Conv::names: {
        // Measured on the four platforms (2026-12-03): GitHub, GitCode and Gitee
        // state a label as an object with a `name` (a GitCode pull request's
        // label carries a `title` as well), GitLab as the string itself. An
        // element of another shape states no name and is not listed.
        if (!v.is_array()) return nullptr;
        nlohmann::json out = nlohmann::json::array();
        for (const auto& one : v) {
            if (one.is_string()) out.push_back(one.get<std::string>());
            else if (one.is_object() && one.contains("name") && one["name"].is_string()) out.push_back(one["name"].get<std::string>());
        }
        return out;
    }
    case Conv::epoch_ms: {
        if (v.is_number()) return v.get<long long>() > 0 ? nlohmann::json(format_epoch(v.get<long long>() / 1000)) : nlohmann::json(nullptr);
        if (v.is_string()) {
            const auto parsed = nlohmann::json::parse(v.get_ref<const std::string&>(), nullptr, false);
            if (parsed.is_number() && parsed.get<long long>() > 0) return format_epoch(parsed.get<long long>() / 1000);
        }
        return nullptr;
    }
    case Conv::merge_state: {
        std::string word = v.is_string() ? v.get<std::string>() : std::string{};
        std::ranges::transform(word, word.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (word == "clean" || word == "mergeable") return std::string("clean");
        if (word == "dirty" || word == "conflict" || word == "conflicts") return std::string("conflict");
        if (word == "blocked" || word == "not_approved" || word == "ci_must_pass" || word == "discussions_not_resolved" || word == "not_mergeable")
            return std::string("blocked");
        if (word == "behind" || word == "need_rebase") return std::string("behind");
        if (word == "draft" || word == "draft_status") return std::string("draft");
        if (word == "unstable" || word == "has_hooks" || word == "unchecked" || word == "checking") return std::string("unstable");
        if (word == "unknown" || word == "preparing" || word.empty()) return std::string("unknown");
        return std::string("other");
    }
    case Conv::repo_role: {
        if (!v.is_string()) return nullptr;
        std::string word = v.get<std::string>();
        std::ranges::transform(word, word.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        static constexpr std::pair<std::string_view, std::string_view> roles[]{
            {"read", "read"}, {"pull", "read"}, {"guest", "read"},          {"triage", "triage"},
            {"write", "write"}, {"push", "write"}, {"developer", "write"}, {"maintain", "maintain"},
            {"maintainer", "maintain"}, {"admin", "admin"}, {"owner", "admin"}};
        for (const auto& [from, to] : roles)
            if (word == from) return std::string(to);
        return nullptr;
    }
    case Conv::permissions_role: {
        if (!v.is_object()) return nullptr;
        static constexpr std::pair<std::string_view, std::string_view> highest_first[]{
            {"admin", "admin"}, {"maintain", "maintain"}, {"push", "write"}, {"triage", "triage"}, {"pull", "read"}};
        for (const auto& [key, role] : highest_first)
            if (const auto it = v.find(key); it != v.end() && it->is_boolean() && it->get<bool>()) return std::string(role);
        return nullptr;
    }
    case Conv::org_role: {
        if (!v.is_string()) return nullptr;
        std::string word = v.get<std::string>();
        std::ranges::transform(word, word.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (word == "admin" || word == "owner") return std::string("owner");
        if (word == "member" || word == "direct_member") return std::string("member");
        return nullptr;
    }
    case Conv::team_role: {
        if (!v.is_string()) return nullptr;
        std::string word = v.get<std::string>();
        std::ranges::transform(word, word.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (word == "maintainer") return std::string("maintainer");
        if (word == "member" || word == "direct_member") return std::string("member");
        return nullptr;
    }
    case Conv::review_state: {
        std::string word = v.is_string() ? v.get<std::string>() : std::string{};
        std::ranges::transform(word, word.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (word == "approved") return std::string("approved");
        if (word == "changes_requested" || word == "changes requested") return std::string("changes_requested");
        if (word == "commented" || word == "comment") return std::string("commented");
        if (word == "pending") return std::string("pending");
        if (word == "dismissed") return std::string("dismissed");
        return std::string("other");
    }
    case Conv::change_status: {
        if (!v.is_object()) return nlohmann::json();
        if (v.value("new_file", false) || v.value("new", false)) return std::string("added");
        if (v.value("deleted_file", false) || v.value("deleted", false)) return std::string("removed");
        if (v.value("renamed_file", false) || v.value("renamed", false)) return std::string("renamed");
        if (v.value("copied_file", false) || v.value("copied", false)) return std::string("copied");
        return std::string("modified");
    }
    case Conv::result_word: {
        // Measured 2026-12-03: gitlab spells a pipeline's or a job's result in its status
        // (success, failed, canceled, skipped); gitcode spells it in capitals (COMPLETED,
        // FAILED, CANCELED, IGNORED). A word that names no result reads null.
        if (!v.is_string()) return nullptr;
        std::string s = v.get<std::string>();
        std::ranges::transform(s, s.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        static constexpr std::pair<std::string_view, std::string_view> results[]{
            {"success", "success"}, {"succeeded", "success"}, {"successful", "success"}, {"passed", "success"}, {"completed", "success"},
            {"failure", "failure"}, {"failed", "failure"}, {"error", "failure"}, {"errored", "failure"},
            {"cancelled", "cancelled"}, {"canceled", "cancelled"},
            {"skipped", "skipped"}, {"ignored", "skipped"},
            {"timed_out", "timed_out"}, {"timeout", "timed_out"},
        };
        for (const auto& [word, to] : results)
            if (word == s) return std::string(to);
        return nullptr;
    }
    }
    return nullptr;
}

// A platform object through a field map: the normalized object, every `to`
// key present (null when the platform states nothing — an empty pointer says
// the platform has no such field at all, so the key stays and reads null).
inline nlohmann::json map_fields(const nlohmann::json& item, std::span<const FieldMap> fields, Post post = Post::none) {
    nlohmann::json out = nlohmann::json::object();
    for (const auto& f : fields) {
        nlohmann::json v = nullptr; // the first of `from`'s pointers that names something
        for (std::size_t at = 0; !f.from.empty() && at <= f.from.size();) {
            const auto bar = f.from.find('|', at);
            const auto one = f.from.substr(at, (bar == std::string_view::npos ? f.from.size() : bar) - at);
            if (one.empty()) break;
            v = at_pointer(item, one);
            if (!v.is_null()) break;
            at = bar == std::string_view::npos ? f.from.size() + 1 : bar + 1;
        }
        out[std::string(f.to)] = convert(v, f.conv);
    }
    // A merged pull request is stated either way: by a merged-at time (GitHub,
    // Gitee) or by the state word (GitLab). `merged` is null for an issue or an
    // open pull request, so value() would throw on it; nothing here throws (an
    // answer is data, never an exception).
    if (post == Post::member_source && item.is_object()) {
        const auto way = item.find("join_way");
        if (way != item.end() && way->is_string()) {
            const auto group = item.find("source_name");
            out["source"] = way->get<std::string>() == "inherit" && group != item.end() && group->is_string() ? "group:" + group->get<std::string>()
                                                                                                                : std::string("direct");
        }
    }
    if (post == Post::pr_state) {
        const auto m = out.find("merged");
        if (m != out.end() && m->is_boolean() && m->get<bool>()) out["state"] = "merged";
        else if (out["state"] == "merged") out["merged"] = true;
    }
    // The status word folds to the phase (design §3.1) — queued | running | done —
    // whatever its case (gitcode spells RUNNING). A word that says the execution
    // still waits or works names its phase; every other word says it is done. The
    // conclusion is the row's (github states it beside the status; gitlab and
    // gitcode state it in the same word, through result_word) and reads none
    // where the platform states none.
    if (post == Post::run_state) {
        static constexpr std::string_view waiting[]{"queued", "created",      "pending",          "waiting",       "requested",
                                                   "waiting_for_resource", "preparing", "manual",   "scheduled",     "paused",
                                                   "suspend",              "waiting_for_callback"};
        static constexpr std::string_view working[]{"in_progress", "running"};
        const auto w = out.find("status");
        if (w != out.end() && w->is_string()) {
            std::string word = w->get<std::string>();
            std::ranges::transform(word, word.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            const auto found = [](std::span<const std::string_view> words, std::string_view word) {
                return std::ranges::find(words, word) != words.end();
            };
            w->get_ref<std::string&>() = found(waiting, word) ? "queued" : found(working, word) ? "running" : "done";
        }
        if (out["conclusion"].is_null()) out["conclusion"] = "none";
        // A platform that states no duration (github) states when the run
        // started and when it last changed: a finished run's duration is the
        // difference (gitany#20 comment, N4). The two helper members go.
        const auto seconds = [](const nlohmann::json& t) -> std::optional<long long> {
            if (!t.is_string()) return std::nullopt;
            int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
            if (std::sscanf(t.get_ref<const std::string&>().c_str(), "%d-%d-%dT%d:%d:%dZ", &y, &mo, &d, &h, &mi, &s) != 6) return std::nullopt;
            const auto days = std::chrono::sys_days{std::chrono::year{y} / mo / d}.time_since_epoch().count();
            return static_cast<long long>(days) * 86400 + h * 3600 + mi * 60 + s;
        };
        if (out.contains("_started")) {
            const auto from = seconds(out["_started"]), to = seconds(out["_updated"]);
            if ((!out.contains("duration_s") || out["duration_s"].is_null()) && out["status"] == "done" && from && to && *to >= *from)
                out["duration_s"] = *to - *from;
            out.erase("_started");
            out.erase("_updated");
        }
    }
    return out;
}

// The value a flow gave, "" when it gave none: a closure assembling a body
// from the flags that were given reads the optional ones through this.
inline std::string_view var(const Vars& vars, std::string_view key) {
    const auto it = vars.find(key);
    return it == vars.end() ? std::string_view{} : std::string_view(it->second);
}

// One registry row = one platform: default base, the API path a self-managed
// host keeps, the auth header form, the capability flags, the status an
// authentication failure answers (403 on github is rate limiting too).
struct RateLimitFacts {
    std::string_view remaining_header; // "" when the platform states none
    std::string_view reset_header;
    std::string_view limit_header;
    double          default_rps = 2.0; // the token bucket until a response teaches better
    double          burst       = 5.0;
};

// What a page states itself by when the style is PageStyle::next_header: the header naming
// the next page, the one naming the last, the one naming the current (the names
// lived in the core, and they were one platform's).
struct PagingFacts {
    std::string_view next_header;
    std::string_view total_header;
    std::string_view page_header;
};

struct BackendDesc {
    std::string_view id;
    std::string_view api_base;
    std::string_view api_path;
    std::string_view auth_header;
    Capabilities     caps;
    std::string_view web_host;    // the platform's own site: github.com, gitlab.com, …
    RateLimitFacts   rate_limit;
    // a platform file's allow-list, the hosts its tokens may reach
    // (design §4.2); empty for a built-in, whose token goes to its api_base's host.
    std::span<const std::string_view> hosts;
    // Where a built-in's assets are uploaded, as a prefix of the site's host
    // (github's "uploads." makes uploads.github.com, and
    // uploads.<instance> for a self-managed one. The token may reach that
    // host beside the API's; the upload step needs it there ("you'll still
    // need to pass your authentication to be able to upload an asset", GitHub
    // docs). Empty: the platform's assets go to its API host alone.
    std::string_view upload_host_prefix;
    PagingFacts      paging;
    // The response header naming the permissions a refused request needed
    // (github: X-Accepted-GitHub-Permissions, on a 403 and on a 2xx alike);
    // "" = the platform states none.
    std::string_view permissions_header;
};

// The measured table (design §3.1). "measured" means a request was sent and
// the status read; everything else is marked so, and a flag that says
// "unverified" makes the adapter demand the explicit --allow-query-auth
// acknowledgement instead of silently sending a token the wrong way.
// The resource × verb bits (design §3.1): every general verb is an
// OpSpec row in its partition and reaches `Backend::verbs()` through `ops()`;
// a verb still reached through a function would carry its bit here (none of
// the general ones after the conversion), so all three masks are none.
inline const OpSet ops_github{};
inline const OpSet ops_gitlab = ops_github;
// gitee and gitcode publish no compare endpoint, and nothing verified says a
// pull request can be closed through the API: both have no row, and a verb
// with no row is refused.
inline const OpSet ops_gitee_like{};
inline const std::span<const BackendDesc> builtins() {
    static const std::array<BackendDesc, 4> rows = {{
        // header form measured (gtc, api.github.com); release delete by id.
        // 5000/h per token (X-RateLimit-*); the bucket takes a tenth as its
        // steady rate until the headers teach the real one (design §7.3).
        // Release assets are uploaded to uploads.github.com with the same
        // credential (GitHub docs on uploads): the prefix below says so.
        {"github", "https://api.github.com", "/api/v3", "Authorization: Bearer",
         {true, true, true, false, false, true, "Authorization: Bearer", ops_github},
         "github.com", {"X-RateLimit-Remaining", "X-RateLimit-Reset", "X-RateLimit-Limit", 1.0, 10.0},
         {}, "uploads.", {}, "X-Accepted-GitHub-Permissions"},
        // header form measured against api.gitcode.com (GET /user): Bearer -> 200.
        // No release-delete endpoint in the published API reference (2026-12).
        // The limit is not published: a 429 teaches the bucket (design §7.3).
        {"gitcode", "https://api.gitcode.com/api/v5", "/api/v5", "Authorization: Bearer",
         {true, true, false, false, false, true, "Authorization: Bearer", ops_gitee_like},
         "gitcode.com", {"", "", "", 2.0, 5.0}},
        // header form measured against gitee.com (GET /api/v5/user, 2026-12-03):
        // "Authorization: token <access_token>" -> 200 with the login, and Bearer
        // as well; anonymous -> 401. No X-RateLimit-* came with that answer: the
        // names below are the v5 swagger's, not yet read from a response.
        {"gitee", "https://gitee.com/api/v5", "/api/v5", "Authorization: token",
         {true, true, true, false, false, true, "Authorization: token", ops_gitee_like},
         "gitee.com", {"X-RateLimit-Remaining", "X-RateLimit-Reset", "X-RateLimit-Limit", 2.0, 5.0}},
        // header form per GitLab docs (PRIVATE-TOKEN); release delete by tag.
        // RateLimit-* headers come with a 429; the steady limit is not published.
        {"gitlab", "https://gitlab.com/api/v4", "/api/v4", "PRIVATE-TOKEN",
         {true, true, true, false, false, true, "PRIVATE-TOKEN", ops_gitlab},
         "gitlab.com", {"RateLimit-Remaining", "RateLimit-Reset", "RateLimit-Limit", 2.0, 5.0}, {}, {},
         {"X-Next-Page", "X-Total-Pages", "X-Page"}},
    }};
    return rows;
}
// A built-in by id; nullptr for any other (a file's platform is found through
// the primary interface's `find`).
inline const BackendDesc* find_builtin(std::string_view id) {
    for (const auto& r : builtins())
        if (r.id == id) return &r;
    return nullptr;
}


// The platform's site host (or the account's own host) as a target spells it.
inline std::string web_host(const BackendDesc& desc, std::string_view host_override = {}) {
    return host_override.empty() ? std::string(desc.web_host) : std::string(host_override);
}

struct Request {
    std::string                        method = "GET";
    std::string                        url;
    std::map<std::string, std::string> headers;
    std::string                        body;
    // An asset's bytes streamed from a file (design §7.8), never held whole:
    // the request's body is `body`, then the file's bytes, then `body_tail`
    // (a multipart's part head and closing boundary). Empty = no file.
    std::string                        body_file;
    std::string                        body_tail;
    // A redirect re-sends every header, a credential included, to whatever
    // host the Location names (tinyhttps copies the request). So it is off
    // unless the request carries no credential and a CDN hop is normal
    // (release asset downloads).
    bool follow_redirects = false;
    // A raw-byte stream (run logs, design §3.1) wants the platform's 3xx
    // back as the answer — the authed hop never follows it (the credential
    // stays on the platform's host); core fetches the Location itself.
    bool expect_redirect = false;
    // A PEM file of roots to trust beside the system's own (design §8.5):
    // the account's host rule or GITANY_CA_FILE, for a private CA. Empty = none.
    std::string ca_file;
    // The response header naming the permissions a refusal needed: the
    // platform's fact (BackendDesc::permissions_header), carried from the
    // account's token so the transport — which classifies a refusal in one
    // place — can read it. Empty = none.
    std::string permissions_header;
    // GET/HEAD/PUT/DELETE are idempotent (RFC 9110 §9.2.2); POST and PATCH
    // are not, and a transport failure after sending them leaves the remote
    // state unknown (design §7.5).
    bool idempotent() const { return method != "POST" && method != "PATCH"; }
    // A dry-run plan says why a request exists, and when it is conditional
    // (a draft fallback's list runs only when the tag read was 404). Empty on
    // a request a verb plans as itself.
    std::string purpose;
    std::string when;
};

// The transport's answer in this module's own vocabulary — what a plan's
// parse_* consumes. `body_complete=false` means a truncated read: the status
// was the server's, the body was not (tinyhttps states this; a fake must too).
// Headers are the platform's, as received; pagination and the rate limiter
// read them (Link, X-Next-Page, X-RateLimit-*, Retry-After).
struct HttpResponseLike {
    int                                              status = 0;
    std::string                                      body;
    bool                                             body_complete = true;
    std::vector<std::pair<std::string, std::string>> headers;
    long                                             elapsed_ms = 0;

    // The last header of that name, whatever its case; "" when absent.
    std::string header(std::string_view name) const {
        auto lower = [](std::string s) {
            std::ranges::transform(s, s.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            return s;
        };
        const std::string wanted = lower(std::string(name));
        std::string out;
        for (const auto& [k, v] : headers)
            if (lower(k) == wanted) out = v;
        return out;
    }
};

// A tag or a branch: a name pointing at a commit.
struct Ref {
    std::string name;
    std::string sha;
    bool        protected_ = false;
};

struct Commit {
    std::string sha;
    std::string summary;   // the message's first line
    std::string author;    // a name, as the platform states it
    std::string date;      // the platform's ISO 8601 text, as is
    std::string html_url;
};

struct Compare {
    std::string  status; // "ahead" | "behind" | "identical" | "diverged" (github's words; others mapped)
    long         ahead = 0;
    long         behind = 0;
    std::vector<Commit> commits; // the ones `head` adds
};

// An asset of a release, as the platform lists it.
struct Asset {
    std::string    name;
    std::string    id;         // the platform's asset id, "" when it names assets by name only
    std::string    release_id; // gitee-like platforms: the release an attachment hangs under
    std::string    url;        // the download url the platform states, "" when none
    std::uint64_t  size = 0;
};

// A pull request (GitLab: a merge request) or an issue, in one shape: `id` is
// the platform's own id, `number` what its web UI puts in the path.
struct Discussion {
    std::string id;
    std::string number;
    std::string title;
    std::string state;     // open | closed | merged, in the platform's words
    std::string user;
    std::string head;      // pr only: the source branch
    std::string base;      // pr only: the target branch
    bool        merged = false;
    std::string html_url;
};

// One row = one request shape + how its answer is read. Templates: in `path`
// every {name} is ONE percent-encoded segment; in `query` {name} is an encoded
// value and {#name} a raw one (a number); in `body` {name} is a JSON string
// literal and {#name} a raw token. `{{` and `}}` are literal braces. The
// special name {project} is the repository as one segment with its slash
// encoded ("owner%2Frepo": GitLab's project id).
//
// The vars a flow gives: owner, repo, tag, sha, ref, number, name, file, id;
// limit and page (numbers); state, title, body, head, base, description,
// visibility, color, labels. A row asks for the ones it needs by name.
//
// The escape hatch (design §4.2): a shape a row's templates cannot state — an
// upload's pre-signed hop, a repository created under a numeric namespace, a
// body assembled from the flags that were given — keeps a function in `plan`
// or `parse`. A row carrying one states in a comment why no template can.
struct Request;
// A header every request of the row carries: the platform's Accept and API
// version, the Content-Type a JSON body needs. The credential is never here.
//
// A row's designators name the members in declaration order. GCC 16 refuses
// any other order; clang 23 only warns (`-Wreorder-init-list`), so a row the
// local build takes can fail the gcc legs of CI: the write verbs' first run did,
// on seven rows that put `.headers` after `.when` or `.body_fields`.
struct OpSpec {
    Op                        op;
    std::string_view          method;
    std::string_view          path;
    std::string_view          query;     // "" | "per_page={#limit}&page={#page}"
    std::string_view          body;      // "" | R"({{"tag_name":{tag}}})"
    PageStyle                 page = PageStyle::none;
    std::string_view          items;     // "" = the answer IS the array/object | "/items" = where it sits
    std::span<const FieldMap> fields;    // platform object -> normalized object
    Post                      post = Post::none;
    // An item that has this pointer (GitHub's issues feed marks pull requests
    // with a `pull_request` object) is skipped by a list.
    std::string_view          skip_when_present;
    // An array of objects inside the item ("commits" of a compare, "assets" of
    // a release) mapped item by item with its own field map.
    std::string_view          nested_to;
    std::string_view          nested_from;
    std::span<const FieldMap> nested_fields;
    std::span<const Header>   headers;    // sent with every request of the row
    // the primitives (design §4.2). `when` picks the row among those of
    // one op: "owner" applies when the variable is given, "!owner" when it is
    // not. `vars` are derived before the templates render; `body_fields`,
    // `body_arrays` and `body_pairs` assemble the body from what was given,
    // instead of `body`.
    std::string_view          when;
    std::span<const Var>       vars;
    std::span<const BodyField> body_fields;
    std::span<const BodyArray> body_arrays;
    std::span<const BodyPair>  body_pairs;
    // A row whose body is wholly optional (a merge: commit title, commit text)
    // sends no body when nothing was given; every other row refuses instead of
    // sending nothing, so an edit with no changes never reaches the platform.
    bool body_optional = false;
    // a multi-step verb (asset.upload) states its steps instead of
    // method/path; `uploaded_url_pointer` is where the last step's answer names
    // the asset's url ("" = the platform states none: the file's name is reported).
    std::span<const Step>     steps;
    std::string_view          uploaded_url_pointer;
    // a search row stamps this value into every item's "kind" — one
    // shape across kinds, the item carries which it is (design §3.1).
    std::string_view          stamp;
    // The largest page this row's route serves, where it is smaller than the core's 100:
    // GitCode's search answers 400 to per_page=51 and over (measured 2026-12-05, gitany#25).
    // 0 = the core's default. The core reads whole pages of this size and trims.
    long                      page_size = 0;
};

// The interface the core drives. Plans are pure: they build requests and
// parse responses, no I/O — which is what makes the partitions testable
// against fakes without a network.
class Backend {
public:
    virtual ~Backend() = default;
    virtual std::string_view id() const   = 0;
    virtual Capabilities     caps() const = 0;
    // The API base every row's path is relative to (the platform's own, or an
    // account's host): what gitany.core prefixes a rendered path with.
    virtual const std::string& base() const = 0;

    // --- the operation table (design §4.2). A partition states its
    // verbs as rows; the core finds a row by op and renders it. A verb with
    // no row falls back to the plan_*/parse_* pair below while a partition
    // is being converted; when all four are rows, the pairs go.
    virtual std::span<const OpSpec> ops() const { return {}; }
    // The row of an op whose `when` holds for these variables; the first one.
    // A draft release's asset is read by its id with the credential, a route
    // no verb's row states (design §4.2). Empty: the platform has no draft.
    virtual std::optional<Request> asset_content(const Vars&) const { return std::nullopt; }
    const OpSpec* row(Op op, const Vars& vars = {}) const {
        for (const auto& r : ops()) {
            if (r.op != op || !holds(r.when, vars)) continue;
            return &r;
        }
        return nullptr;
    }
    // "" always; "x" when x is given; "!x" when x is not; "x=v" when x is v;
    // "!x=v" when x is not v (given another word, or not given).
    static bool holds(std::string_view when, const Vars& vars) {
        if (when.empty()) return true;
        const bool negated = when.front() == '!';
        const auto  clause = std::string_view(when).substr(negated ? 1 : 0);
        const auto  eq     = clause.find('=');
        const auto  name   = clause.substr(0, eq);
        const auto  it     = vars.find(name);
        const bool  given  = it != vars.end() && !it->second.empty();
        if (eq == std::string_view::npos) return negated ? !given : given;
        const bool is = given && it->second == clause.substr(eq + 1);
        return negated ? !is : is;
    }
    // The verbs the platform declares it does not serve, with the fact
    // (design §4.3). Every op of the catalog is a row or a declaration.
    virtual std::span<const SupportDecl> support() const { return {}; }
    // The values of an option a platform serves for a verb, where it serves
    // only some of them; nullptr when it states nothing (it serves them all).
    virtual std::span<const ValuesDecl> option_values() const { return {}; }
    // What the platform's contents route does with a write its account may not make:
    // github answers 404 (and ignores a pull request's allow-edits-from-maintainers).
    // Said after a refused write whose repository reads, so the 404 is explained
    // as a permission rather than as a missing path (gitany#25, #14). "" = nothing stated.
    virtual std::string_view contents_write_note() const { return {}; }
    // Why the platform's member write answers 422 where the reason is the repository's, not the
    // request's: github's repository an account owns has one collaborator role (gitany#33,
    // measured 2026-12-06). Said as the refusal's remedy. "" = nothing stated.
    virtual std::string_view member_write_note() const { return {}; }
    const ValuesDecl* values_of(Op op, std::string_view option) const {
        for (const auto& d : option_values())
            if (d.op == op && d.option == option) return &d;
        return nullptr;
    }
    // The names a next-header page states itself by (PagingFacts); none where no row pages so.
    virtual PagingFacts paging() const { return {}; }
    std::pair<Support, std::string_view> support_of(Op op) const {
        if (row(op)) return {Support::supported, std::string_view{}};
        for (const auto& d : support())
            if (d.op == op) return {d.state, d.reason};
        return {Support::undeclared, std::string_view{}};
    }
    // Every verb the platform serves: the registry's bits (function-backed
    // verbs) plus the rows' ops. One place, no second list to drift.
    virtual OpSet verbs() const {
        OpSet bits = caps().verbs;
        for (const auto& r : ops())
            if (r.op != Op::none) bits.set(static_cast<std::size_t>(r.op));
        return bits;
    }

    // A JSON string literal: titles and bodies come from the user, and may
    // carry quotes and newlines.
    static std::string quote(std::string_view text) { return nlohmann::json(text).dump(); }

};

// --- JSON helpers (not platform knowledge: just reading) ----------------------

// Parses without exceptions; unreadable text answers a discarded value, and
// every jstr/jfind below treats "absent" and "wrong type" alike.
inline nlohmann::json parse_json(std::string_view body) {
    return nlohmann::json::parse(body, nullptr, /*allow_exceptions=*/false, /*ignore_comments=*/true);
}

// A nested object by key, or a null value when absent or not an object: for
// reading "commit.sha" without an assertion on a const json.
inline const nlohmann::json& jsub(const nlohmann::json& j, std::string_view key) {
    static const nlohmann::json nil = nlohmann::json(nullptr);
    if (!j.is_object()) return nil;
    const auto it = j.find(key);
    return it != j.end() && it->is_object() ? *it : nil;
}

// A field as text: a string as itself, a number or bool as its JSON spelling
// (an id may be either), anything else — or absent — as "".
inline std::string jstr(const nlohmann::json& j, std::string_view key) {
    if (!j.is_object()) return {};
    const auto it = j.find(key);
    if (it == j.end()) return {};
    if (it->is_string()) return it->get<std::string>();
    if (it->is_number() || it->is_boolean()) return it->dump();
    return {};
}

} // namespace gitany::backend
