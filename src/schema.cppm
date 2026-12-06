// gitany.schema — the command catalog (design §3.1): the one table the
// command tree is generated from, `--help` describes, `gitany schema` prints and
// the completion offers. A verb is one row: its op, its output shape, whether
// it is destructive (needs --yes off a terminal) and whether it can be
// rehearsed (--dry-run). Adding a verb is a row here plus the platform rows
// in the partitions (design §4.2) — gitany.core and gitany.output do not change.

export module gitany.schema;

import std;
import mcpplibs.cmdline;
import nlohmann.json;
import gitany.backend;
import gitany.output;

namespace cl = mcpplibs::cmdline;

export namespace gitany::schema {

struct Arg {
    std::string_view name;
    std::string_view help;
    bool             required   = true;
    bool             repeatable = false;
};

struct Opt {
    std::string_view                name;
    char                            short_name = '\0';
    std::string_view                value_name;
    std::string_view                help;
    std::span<const std::string_view> values;  // a closed set, when it has one
    bool                            required = false; // refused before any request when missing
    bool                            flag = false;     // takes no value: given or not
    bool                            scope = false;    // given, it names the target instead of -R (member --org, --team)
};

// How a verb's flow is run: "op" is the generic pipeline on the verb's op; the
// others are the flows gitany.core composes (an ensure, a fetch-then-delete, an
// upload's two hops).
enum class Flow : std::uint8_t { op, repo_create, repo_get, repo_delete, repo_set_default, ref_create, asset_upload, asset_verify,
                                 asset_download, asset_delete, release_create, release_get, release_edit, release_delete,
                                 run_view, run_retry, commit_checks, run_download, file_get, file_put, run_watch,
                                 member_list, member_get, member_add, member_remove };

struct Verb {
    std::string_view name;
    backend::Op      op = backend::Op::none;
    std::string_view doc;
    std::string_view shape;   // "release[]" | "release" | "action" | "requests" | "upload" | "verify" | "steps" | "raw" | "none"
    Flow             flow = Flow::op;
    bool             destructive = false; // --yes when stdin is not a terminal
    bool             dry_run     = false; // a write verb: the plan is the answer
    bool             needs_repo  = true;  // -R applies
    std::span<const Arg> args;
    std::span<const Opt> opts;
    // It moves a file or waits by design (an upload, a download, a watch): the
    // default deadline of a CI run (120 s) does not apply, its idle bound does.
    bool                 long_running = false;
};

struct Noun {
    std::string_view      name;
    std::string_view      doc;
    std::span<const Verb> verbs;
};

namespace rows {

inline constexpr std::string_view state_values[] = {"open", "closed", "all"};
inline constexpr std::string_view on_exists_values[] = {"skip", "fail"};
inline constexpr std::string_view visibility_values[] = {"public", "private"};
inline constexpr std::string_view bool_values[] = {"true", "false"};
inline constexpr std::string_view method_values[] = {"merge", "squash", "rebase"};

inline constexpr Opt state_opt{"state", '\0', "open|closed|all", "what a list shows (default open)", state_values};
inline constexpr Opt limit_opt{"limit", 'L', "N", "the most items a list shows (0 = every page, bounded by --max-pages)", {}};
inline constexpr Opt page_opt{"page", '\0', "N", "the first page a list reads", {}};
inline constexpr Opt max_pages_opt{"max-pages", '\0', "N", "the most pages a list reads (default 100)", {}};
inline constexpr Opt ref_opt{"ref", '\0', "branch|sha", "what the new tag or branch points at", {}};
inline constexpr Opt org_opt{"org", '\0', "owner", "the organization to list or create in (default: the account's own)", {}};
inline constexpr Opt on_exists_opt{"on-exists", '\0', "skip|fail", "what `create` does when the object exists: reuse it (skip, default) or fail (8)", on_exists_values};
inline constexpr Opt title_opt{"title", 't', "text", "the title", {}};
inline constexpr Opt body_opt{"body", 'b', "text", "the text (markdown)", {}};
inline constexpr Opt body_file_opt{"body-file", 'F', "FILE|-", "the text from a file, or stdin", {}};
inline constexpr Opt labels_opt{"labels", 'l', "a,b", "the labels to add (required)", {}, true}; // without them the verb has nothing to write
inline constexpr Opt tag_opt{"tag", 'T', "tag", "the release's tag", {}};
inline constexpr Opt manifest_opt{"manifest", 'm', "FILE", "the manifest: JSON lines or an array of {file, sha256|xxh64}", {}};
inline constexpr Opt out_opt{"out", 'o', "PATH", "where the download lands (default: the file's name)", {}};
inline constexpr Opt description_opt{"description", 'd', "text", "the description", {}};
inline constexpr Opt visibility_opt{"visibility", '\0', "public|private", "who can see it", visibility_values};
inline constexpr Opt name_opt{"name", 'n', "text", "the new name", {}};
inline constexpr Opt color_opt{"color", 'c', "RRGGBB", "the label's color", {}};
inline constexpr Opt draft_opt{"draft", '\0', "true|false", "whether the release is a draft", bool_values};
inline constexpr Opt prerelease_opt{"prerelease", 'p', "true|false", "whether the release is a prerelease", bool_values};
inline constexpr Opt latest_opt{"latest", '\0', "true|false", "whether this is the release users get by default", bool_values};
inline constexpr Opt target_opt{"target", '\0', "commit|branch", "what the new tag points at, when it does not exist yet (default: the default branch's head)", {}};
inline constexpr Opt method_opt{"method", '\0', "merge|squash|rebase", "how the change lands (default: the repository's own way)", method_values};
inline constexpr Opt expect_head_opt{"expect-head", '\0', "sha", "merge only while the head is this commit: a head that moved is refused (8), nothing is merged"};
inline constexpr Opt subject_opt{"subject", '\0', "text", "the merge commit's title (default: the platform's; a platform that states none refuses it by name)"};
inline constexpr Opt labels_opt_any{"labels", 'l', "a,b", "the labels it starts with", {}};
inline constexpr Opt workflow_opt{"workflow", '\0', "name", "only the runs of this workflow (github: its id, name or file name; gitcode: its name)", {}};
inline constexpr Opt branch_opt{"branch", '\0', "branch", "only the runs of this branch", {}};
inline constexpr Opt sha_opt{"sha", '\0', "sha", "only the runs on this commit", {}};
inline constexpr Opt failed_flag{"failed", '\0', "", "only the jobs that did not pass", {}, false, true};
inline constexpr Opt replace_flag{"replace", '\0', "", "replace an existing asset with the same name when its bytes differ (needs --yes off a terminal)", {}, false, true};
inline constexpr Opt no_backup_flag{"no-backup", '\0', "", "with --replace: skip the backup of the old bytes (they become unrecoverable)", {}, false, true};
inline constexpr Opt artifact_names_opt{"name", 'n', "a,b", "only these artifacts (default: every one)", {}};
inline constexpr Opt dir_opt{"dir", 'D', "DIR", "where the archives land (default: the current directory)", {}};
inline constexpr Opt latest_flag{"latest", '\0', "", "the release the platform calls latest (not a draft, not a prerelease), instead of <tag>", {}, false, true};
inline constexpr Opt label_filter_opt{"label", '\0', "a,b", "only the issues with all these labels", {}};
inline constexpr Opt event_opt{"event", '\0', "event", "only the runs a trigger of this kind started (github: push, pull_request, schedule, workflow_dispatch, …)", {}};
inline constexpr Opt file_ref_opt{"ref", '\0', "branch|tag|sha", "read it at this ref (default: the default branch)", {}};
inline constexpr Opt file_out_opt{"out", 'o', "PATH", "write the file's bytes here", {}};
inline constexpr Opt from_req_opt{"from", '\0', "FILE", "the new content, read from a local file", {}, true};
inline constexpr Opt message_req_opt{"message", 'm', "text", "the commit's message", {}, true};
inline constexpr Opt file_branch_opt{"branch", '\0', "branch", "the branch the commit goes to (default: the default branch)", {}};
inline constexpr Opt expect_sha_opt{"expect-sha", '\0', "sha", "replace the file only while it is at this blob sha; without it a put only creates", {}};
inline constexpr Opt interval_opt{"interval", '\0', "SECONDS", "seconds between two reads of the run (default 10)", {}};
inline constexpr Opt exit_status_flag{"exit-status", '\0', "", "a run that did not succeed exits 5 (the answer is the run either way)", {}, false, true};
inline constexpr Opt wait_mergeable_opt{"wait-mergeable", '\0', "SECONDS", "wait this long for the platform to compute mergeability (0: one read, no wait)", {}};
inline constexpr Opt admin_flag{"admin", '\0', "", "send the merge although the platform says blocked or behind: the platform decides for this account (an administrator a ruleset lets through); a draft, a conflict or a moved head is still refused", {}, false, true};

// The options a verb cannot run without: refused before any request, named.
inline constexpr Opt title_req_opt{"title", 't', "text", "the title", {}, true};
inline constexpr Opt head_req_opt{"head", 'H', "branch", "the source branch", {}, true};
inline constexpr Opt base_req_opt{"base", 'B', "branch", "the target branch", {}, true};
inline constexpr Opt base_only_req_opt{"base", '\0', "ref", "the base of the comparison", {}, true};
inline constexpr Opt ref_req_opt{"ref", '\0', "branch|sha", "what the new tag or branch points at", {}, true}; // a create at nothing is no create
inline constexpr Opt head_only_req_opt{"head", '\0', "ref", "the head of the comparison", {}, true};
inline constexpr Opt tag_req_opt{"tag", 'T', "tag", "the release's tag", {}, true};
inline constexpr Opt manifest_req_opt{"manifest", 'm', "FILE", "the manifest: JSON lines or an array of {file, sha256|xxh64}", {}, true};

inline constexpr Arg name_arg{"name", "the name"};
inline constexpr Arg tag_arg{"tag", "the tag"};
inline constexpr Arg tag_or_latest_arg{"tag", "the tag (or --latest)", false};
inline constexpr Arg path_arg{"path", "the file's path from the repository's root"};
inline constexpr Arg number_arg{"number", "the pull request's or issue's number"};
inline constexpr Arg sha_arg{"sha", "the commit id"};
inline constexpr Arg file_arg{"file", "an asset's name"};
inline constexpr Arg files_arg{"file", "the files to upload", false, true};
inline constexpr Arg input_arg{"input", "key=value, an input the workflow declares", false, true};
inline constexpr Arg target_arg{"target", "owner/repo, host/owner/repo or a URL"};

inline constexpr std::span<const Opt> none_opt{};
inline constexpr std::span<const Arg> none_arg{};


inline constexpr std::array list_opts{limit_opt, page_opt};
inline constexpr std::array state_list_opts{state_opt, limit_opt, page_opt};
inline constexpr std::array ref_list_opts{ref_opt, limit_opt, page_opt};
inline constexpr std::array compare_opts{base_only_req_opt, head_only_req_opt};
inline constexpr std::array repo_list_opts{org_opt, limit_opt, page_opt};
inline constexpr std::array repo_create_opts{org_opt, on_exists_opt, description_opt, visibility_opt};
inline constexpr std::array repo_update_opts{description_opt, visibility_opt, name_opt};
inline constexpr std::array ref_create_opts{ref_req_opt};
inline constexpr std::array name_arg_only{name_arg};
inline constexpr std::array tag_arg_only{tag_arg};
inline constexpr std::array tag_or_latest_arg_only{tag_or_latest_arg};
inline constexpr std::array path_arg_only{path_arg};
inline constexpr std::array file_get_opts{file_ref_opt, file_out_opt};
inline constexpr std::array file_put_opts{from_req_opt, message_req_opt, file_branch_opt, expect_sha_opt};
inline constexpr std::array release_get_opts{latest_flag};
inline constexpr std::array issue_list_opts{state_opt, label_filter_opt, limit_opt, page_opt};
inline constexpr std::array number_arg_only{number_arg};
inline constexpr std::array sha_arg_only{sha_arg};
inline constexpr std::array file_arg_only{file_arg};
inline constexpr std::array files_arg_only{files_arg};
inline constexpr std::array target_arg_only{target_arg};
inline constexpr std::array release_create_opts{on_exists_opt, name_opt, body_opt, body_file_opt, draft_opt, prerelease_opt, target_opt};
inline constexpr std::array release_edit_opts{name_opt, body_opt, body_file_opt, draft_opt, prerelease_opt, latest_opt};
inline constexpr std::array tag_opt_only{tag_req_opt};
inline constexpr std::array asset_verify_opts{tag_req_opt, manifest_req_opt};
inline constexpr std::array asset_download_opts{tag_req_opt, out_opt};
inline constexpr std::array asset_upload_opts{tag_req_opt, replace_flag, no_backup_flag};
inline constexpr std::array pr_create_opts{title_req_opt, body_opt, body_file_opt, head_req_opt, base_req_opt, labels_opt_any};
inline constexpr std::array issue_create_opts{title_req_opt, body_opt, body_file_opt, labels_opt_any};
inline constexpr std::array edit_opts{title_opt, body_opt, body_file_opt};
inline constexpr std::array comment_opts{body_opt, body_file_opt};
inline constexpr std::array labels_opt_only{labels_opt};
inline constexpr std::array pr_merge_opts{method_opt, expect_head_opt, subject_opt, body_opt, wait_mergeable_opt, admin_flag};
inline constexpr std::array pr_get_opts{wait_mergeable_opt};
inline constexpr Opt update_expect_head_opt{"expect-head", '\0', "sha", "update only while the head is this commit: a head that moved is refused by the platform, nothing is pushed"};
inline constexpr std::array pr_update_branch_opts{update_expect_head_opt};
inline constexpr std::array label_create_opts{color_opt, description_opt};
inline constexpr std::array max_pages_opt_only{max_pages_opt};
inline constexpr std::array run_list_opts{workflow_opt, branch_opt, sha_opt, event_opt, limit_opt, page_opt};
inline constexpr std::array run_download_opts{artifact_names_opt, dir_opt};
inline constexpr std::array run_watch_opts{interval_opt, exit_status_flag};
inline constexpr std::array run_retry_opts{failed_flag};

inline constexpr std::array repo_verbs{
    Verb{"list", backend::Op::repo_list, "list the account's repositories, or an organization's", "repo[]", Flow::op, false, false, false, none_arg, repo_list_opts},
    Verb{"create", backend::Op::none, "create a repository (ensured: an existing one is reported, never modified)", "action", Flow::repo_create,
         false, true, false, name_arg_only, repo_create_opts},
    Verb{"get", backend::Op::none, "the repository", "repo", Flow::repo_get, false, false, true, none_arg, none_opt},
    Verb{"update", backend::Op::repo_update, "change a repository's description, visibility or name", "action", Flow::op, false, true, true, none_arg, repo_update_opts},
    Verb{"delete", backend::Op::none, "delete the repository (read first: a missing one is reported)", "action", Flow::repo_delete, true, true, true, none_arg, none_opt},
    Verb{"archive", backend::Op::repo_archive, "archive the repository on the platform", "action", Flow::op, true, true, true, none_arg, none_opt},
    Verb{"set-default", backend::Op::none, "make <target> the repository commands act on from this checkout", "none", Flow::repo_set_default,
         false, false, false, target_arg_only, none_opt},
};

inline constexpr std::array tag_verbs{
    Verb{"list", backend::Op::tags_list, "the tags", "ref[]", Flow::op, false, false, true, none_arg, list_opts},
    Verb{"create", backend::Op::tag_create, "create the tag at --ref (a branch, a tag or a commit id)", "action", Flow::ref_create, false, true, true,
         name_arg_only, ref_create_opts},
    Verb{"delete", backend::Op::tag_delete, "delete the tag", "action", Flow::op, true, true, true, name_arg_only, none_opt},
};

inline constexpr std::array branch_verbs{
    Verb{"list", backend::Op::branches_list, "the branches", "ref[]", Flow::op, false, false, true, none_arg, list_opts},
    Verb{"create", backend::Op::branch_create, "create the branch at --ref", "action", Flow::ref_create, false, true, true, name_arg_only, ref_create_opts},
    Verb{"delete", backend::Op::branch_delete, "delete the branch", "action", Flow::op, true, true, true, name_arg_only, none_opt},
};

inline constexpr std::array commit_verbs{
    Verb{"get", backend::Op::commit_get, "the commit", "commit", Flow::op, false, false, true, sha_arg_only, none_opt},
    Verb{"list", backend::Op::commits_list, "the commits of --ref (default: the platform's default branch)", "commit[]", Flow::op, false, false, true, none_arg, ref_list_opts},
    Verb{"compare", backend::Op::compare, "what --head adds to --base, and the reverse", "compare", Flow::op, false, false, true, none_arg, compare_opts},
    Verb{"checks", backend::Op::none, "the checks of the commit, each with its name, status and page (github: check runs, then commit statuses)", "check[]",
         Flow::commit_checks, false, false, true, sha_arg_only, none_opt},
};

inline constexpr std::array release_verbs{
    Verb{"list", backend::Op::releases_list, "the releases, newest first", "release[]", Flow::op, false, false, true, none_arg, list_opts},
    Verb{"create", backend::Op::none, "create the release at <tag> (ensured: an existing one is reported, never modified)", "action", Flow::release_create,
         false, true, true, tag_arg_only, release_create_opts},
    Verb{"get", backend::Op::none, "the release at <tag>, or the platform's latest (--latest)", "release", Flow::release_get, false, false, true, tag_or_latest_arg_only, release_get_opts},
    Verb{"edit", backend::Op::release_edit, "change the release's name, notes, draft or prerelease flags", "action", Flow::release_edit, false, true, true,
         tag_arg_only, release_edit_opts},
    Verb{"delete", backend::Op::none, "delete the release (read first: a missing one is reported)", "action", Flow::release_delete, true, true, true,
         tag_arg_only, none_opt},
};

inline constexpr std::array asset_verbs{
    Verb{"upload", backend::Op::none, "upload files to the release at --tag (ensured: the same name and digest is unchanged; --replace overwrites)", "upload", Flow::asset_upload, false, true, true, files_arg_only, asset_upload_opts, true},
    Verb{"verify", backend::Op::none, "download the release's assets and compare them with --manifest", "verify", Flow::asset_verify, false, false, true, none_arg, asset_verify_opts, true},
    Verb{"list", backend::Op::assets_list, "the release's assets", "asset[]", Flow::op, false, false, true, none_arg, tag_opt_only},
    Verb{"download", backend::Op::none, "download <file> of the release (no credential on the download)", "action", Flow::asset_download, false, false, true,
         file_arg_only, asset_download_opts, true},
    Verb{"delete", backend::Op::none, "delete <file> from the release (listed first: a missing one is reported)", "action", Flow::asset_delete, true, true, true,
         file_arg_only, tag_opt_only},
};

inline constexpr std::array pr_verbs{
    Verb{"list", backend::Op::pr_list, "the pull requests", "pr[]", Flow::op, false, false, true, none_arg, state_list_opts},
    Verb{"get", backend::Op::pr_get, "the pull request by its number (--wait-mergeable waits for a verdict the platform has not computed yet)", "pr", Flow::op, false, false, true, number_arg_only, pr_get_opts},
    Verb{"create", backend::Op::pr_create, "open a pull request --head → --base", "action", Flow::op, false, true, true, none_arg, pr_create_opts},
    Verb{"edit", backend::Op::pr_edit, "change the title or the text", "action", Flow::op, false, true, true, number_arg_only, edit_opts},
    Verb{"comment", backend::Op::pr_comment, "comment (--body or --body-file)", "action", Flow::op, false, true, true, number_arg_only, comment_opts},
    Verb{"comments", backend::Op::pr_comments, "the comments", "comment[]", Flow::op, false, false, true, number_arg_only, list_opts},
    Verb{"labels", backend::Op::pr_labels, "add the labels (--labels a,b)", "action", Flow::op, false, true, true, number_arg_only, labels_opt_only},
    Verb{"merge", backend::Op::pr_merge, "merge the pull request (--method picks the way; a draft, a conflict or a moved head is refused before the merge)", "action", Flow::op, true, true, true, number_arg_only, pr_merge_opts, true},
    Verb{"update-branch", backend::Op::pr_update_branch, "bring the pull request's branch up to date with its base (the platform pushes a commit to the head; it is asynchronous: read the new head with pr get)", "action", Flow::op, false, true, true,
         number_arg_only, pr_update_branch_opts},
    Verb{"close", backend::Op::pr_close, "close the pull request", "action", Flow::op, true, true, true, number_arg_only, none_opt},
    Verb{"reopen", backend::Op::pr_reopen, "reopen the pull request", "action", Flow::op, false, true, true, number_arg_only, none_opt},
    Verb{"files", backend::Op::pr_files, "the files the pull request changes", "file[]", Flow::op, false, false, true, number_arg_only, list_opts},
    Verb{"reviews", backend::Op::pr_reviews, "the reviews of the pull request (comments are discussion; reviews are state)", "review[]", Flow::op, false, false, true, number_arg_only, list_opts},
};

inline constexpr std::array issue_verbs{
    Verb{"list", backend::Op::issue_list, "the issues (--label narrows them where the platform takes it)", "issue[]", Flow::op, false, false, true, none_arg, issue_list_opts},
    Verb{"get", backend::Op::issue_get, "the issue by its number", "issue", Flow::op, false, false, true, number_arg_only, none_opt},
    Verb{"create", backend::Op::issue_create, "open an issue", "action", Flow::op, false, true, true, none_arg, issue_create_opts},
    Verb{"edit", backend::Op::issue_edit, "change the title or the text", "action", Flow::op, false, true, true, number_arg_only, edit_opts},
    Verb{"comment", backend::Op::issue_comment, "comment (--body or --body-file)", "action", Flow::op, false, true, true, number_arg_only, comment_opts},
    Verb{"comments", backend::Op::issue_comments, "the comments", "comment[]", Flow::op, false, false, true, number_arg_only, list_opts},
    Verb{"labels", backend::Op::issue_labels, "add the labels (--labels a,b)", "action", Flow::op, false, true, true, number_arg_only, labels_opt_only},
    Verb{"close", backend::Op::issue_close, "close the issue", "action", Flow::op, true, true, true, number_arg_only, none_opt},
    Verb{"reopen", backend::Op::issue_reopen, "reopen the issue", "action", Flow::op, false, true, true, number_arg_only, none_opt},
};

// (gitany#21, V8): one file of a repository through the platform's contents
// route — no clone, no git transport. One file, one commit; compare-and-swap by
// the blob sha the platform states.
inline constexpr std::array file_verbs{
    Verb{"get", backend::Op::none, "a file of the repository: its blob sha, its size, its text (-o writes its bytes)", "content", Flow::file_get, false, false, true,
         path_arg_only, file_get_opts},
    Verb{"put", backend::Op::none, "create a file, or replace it while it is at --expect-sha: one file, one commit (the same bytes: unchanged)", "action",
         Flow::file_put, false, true, true, path_arg_only, file_put_opts},
};

inline constexpr std::array label_verbs{
    Verb{"list", backend::Op::labels_list, "the labels", "label[]", Flow::op, false, false, true, none_arg, list_opts},
    Verb{"create", backend::Op::label_create, "create a label", "action", Flow::op, false, true, true, name_arg_only, label_create_opts},
    Verb{"delete", backend::Op::label_delete, "delete the label", "action", Flow::op, true, true, true, name_arg_only, none_opt},
};

inline constexpr std::array milestone_verbs{
    Verb{"list", backend::Op::milestones_list, "the milestones", "milestone[]", Flow::op, false, false, true, none_arg, state_list_opts},
};

// (design §3.1): search — the platform's own search API as typed verbs; the
// query travels as the platform's search box takes it (its operators, its
// language). Cross-repository by nature: `-R` does not apply. A kind a
// platform does not serve is declared with the reason (design §3.1).
inline constexpr Arg query_arg{"query", "the search text"};
inline constexpr std::array query_arg_only{query_arg};
inline constexpr std::array search_verbs{
    Verb{"repo", backend::Op::search_repos, "search repositories", "search_result[]", Flow::op, false, false, false, query_arg_only, none_opt},
    Verb{"issue", backend::Op::search_issues, "search issues", "search_result[]", Flow::op, false, false, false, query_arg_only, none_opt},
    Verb{"pr", backend::Op::search_prs, "search pull requests", "search_result[]", Flow::op, false, false, false, query_arg_only, none_opt},
    Verb{"code", backend::Op::search_code, "search code", "search_result[]", Flow::op, false, false, false, query_arg_only, none_opt},
};

// (design §3.1): CI executions — `run` at the execution's own grain, its jobs
// listed by `run view` and `run jobs`; `workflow` for the definition and its
// trigger. The status folds both ways: queued | running | done, with the conclusion.
inline constexpr Arg id_arg{"id", "the execution's id, as the platform names it"};
inline constexpr Opt ref_branch_req_opt{"ref", '\0', "branch", "the branch the workflow runs on", {}, true};
inline constexpr std::array id_arg_only{id_arg};
inline constexpr std::array id_input_args{id_arg, input_arg};
inline constexpr std::array workflow_start_opts{ref_branch_req_opt};
inline constexpr std::array run_verbs{
    Verb{"list", backend::Op::run_list, "the runs, newest first (--workflow, --branch and --sha narrow them where the platform takes them)", "run[]", Flow::op,
         false, false, true, none_arg, run_list_opts},
    Verb{"view", backend::Op::run_get, "one run, with its jobs (where the platform lists them)", "run", Flow::run_view, false, false, true, id_arg_only, none_opt},
    Verb{"watch", backend::Op::none, "wait for the run to finish, then answer it with its jobs (bounded by --timeout)", "run", Flow::run_watch, false, false, true,
         id_arg_only, run_watch_opts, true},
    Verb{"jobs", backend::Op::run_jobs, "the run's jobs", "job[]", Flow::op, false, false, true, id_arg_only, list_opts},
    Verb{"cancel", backend::Op::run_cancel, "cancel a run", "action", Flow::op, true, true, true, id_arg_only, none_opt},
    Verb{"retry", backend::Op::run_retry, "run it again (--failed: only the jobs that did not pass)", "action", Flow::run_retry, false, true, true, id_arg_only,
         run_retry_opts},
    Verb{"logs", backend::Op::run_logs, "the run's log, raw bytes (no envelope)", "raw", Flow::op, false, false, true, id_arg_only, none_opt, true},
    Verb{"job-logs", backend::Op::job_logs, "one job's log, raw bytes (no envelope); the job's id is in `run jobs`", "raw", Flow::op, false, false, true, id_arg_only, none_opt, true},
    Verb{"artifacts", backend::Op::run_artifacts, "the run's artifacts", "artifact[]", Flow::op, false, false, true, id_arg_only, none_opt},
    Verb{"download", backend::Op::none, "download the run's artifacts, each as <name>.zip under -D (no credential on the bytes)", "download", Flow::run_download, false, false, true,
         id_arg_only, run_download_opts, true},
};
inline constexpr std::array workflow_verbs{
    Verb{"list", backend::Op::workflow_list, "the workflows", "workflow[]", Flow::op, false, false, true, none_arg, list_opts},
    Verb{"start", backend::Op::workflow_start, "dispatch a workflow (github: workflow_dispatch; key=value arguments are its inputs)", "action", Flow::op, true, true, true, id_input_args, workflow_start_opts},
};

// (gitany#33): the people of a repository (-R), an organization (--org) or a team (--team
// org/slug), with one role vocabulary mapped per platform; a word the platform does not have is
// refused with its words, never rounded to the nearest. `source` says where a role comes from.
inline constexpr std::string_view member_role_values[] = {"read", "triage", "write", "maintain", "admin", "member", "owner", "maintainer"};
inline constexpr std::string_view member_on_exists_values[] = {"update", "skip", "fail"};
inline constexpr Opt member_org_opt{"org", '\0', "org", "an organization's people instead of a repository's", {}, false, false, true};
inline constexpr Opt member_team_opt{"team", '\0', "org/slug", "a team's people instead of a repository's", {}, false, false, true};
inline constexpr Opt member_role_opt{"role", '\0', "role",
                                     "the role: a repository's read|triage|write|maintain|admin, an organization's member|owner, a team's member|maintainer",
                                     member_role_values};
inline constexpr Opt member_native_role_opt{"native-role", '\0', "word", "the platform's own word for the role (a custom role), sent as it is", {}};
inline constexpr Opt member_on_exists_opt{"on-exists", '\0', "update|skip|fail",
                                          "a member with another role: make it --role (update, default), leave it (skip), or fail (8)", member_on_exists_values};
inline constexpr Arg user_arg{"user", "the person's login"};
inline constexpr std::array user_arg_only{user_arg};
inline constexpr Arg invitation_arg{"id", "the invitation's id (member invitations lists them)"};
inline constexpr std::array invitation_arg_only{invitation_arg};
inline constexpr std::array member_scope_opts{member_org_opt, member_team_opt};
inline constexpr std::array member_list_opts{member_org_opt, member_team_opt, limit_opt, page_opt};
inline constexpr std::array member_add_opts{member_role_opt, member_native_role_opt, member_on_exists_opt, member_org_opt, member_team_opt};
inline constexpr std::array member_verbs{
    Verb{"list", backend::Op::none, "the people and their roles (-R, --org or --team); source says where each role comes from", "member[]",
         Flow::member_list, false, false, true, none_arg, member_list_opts},
    Verb{"get", backend::Op::none, "one person's role and where it comes from (not a member: exit 7)", "member", Flow::member_get, false, false, true,
         user_arg_only, member_scope_opts},
    Verb{"add", backend::Op::none, "make <user> a member with --role: invited, added, updated or unchanged (read first; --on-exists for another role)", "action",
         Flow::member_add, false, true, true, user_arg_only, member_add_opts},
    Verb{"remove", backend::Op::none, "remove <user>'s own grant (read first: one who is not a member, or whose role comes from a team or the organization, is reported)",
         "action", Flow::member_remove, true, true, true, user_arg_only, member_scope_opts},
    Verb{"invitations", backend::Op::member_invitations, "the invitations not yet answered", "invitation[]", Flow::op, false, false, true, none_arg, member_list_opts},
    Verb{"cancel-invitation", backend::Op::member_uninvite, "withdraw an invitation (its id is in member invitations)", "action", Flow::op, true, true, true,
         invitation_arg_only, member_scope_opts},
};

} // namespace rows

inline constexpr Noun catalog[] = {
    {"repo", "repositories", rows::repo_verbs},
    {"tag", "tags", rows::tag_verbs},
    {"branch", "branches", rows::branch_verbs},
    {"commit", "commits", rows::commit_verbs},
    {"release", "releases and their notes", rows::release_verbs},
    {"asset", "the assets of a release", rows::asset_verbs},
    {"file", "one file of a repository, read or written through the platform (no clone)", rows::file_verbs},
    {"pr", "pull requests (GitLab: merge requests)", rows::pr_verbs},
    {"issue", "issues", rows::issue_verbs},
    {"label", "labels", rows::label_verbs},
    {"milestone", "milestones", rows::milestone_verbs},
    {"search", "the platform's search (repositories, issues, pull requests, code)", rows::search_verbs},
    {"run", "CI executions (github: workflow runs; gitlab: pipelines)", rows::run_verbs},
    {"workflow", "CI definitions and their triggers", rows::workflow_verbs},
    {"member", "the people of a repository, an organization or a team, and their roles", rows::member_verbs},
};

// What a write verb did, in one past-tense word, where its row's answer names nothing of its own
// (a delete, a merge, a close through a row): the word `data.action` carries. Each is a word of the
// `action` shape (output::data_schema); a verb of that shape without one is a red test (unit/schema),
// never the verb's own name -- `labels`, `cancel`, `retry`, `start` and `archive` went out that way
// until 2026.12.6.2, outside the declared words.
inline constexpr std::pair<std::string_view, std::string_view> verb_outcomes[]{
    {"create", "created"},   {"delete", "deleted"},     {"merge", "merged"},     {"update-branch", "requested"},
    {"close", "closed"},     {"edit", "updated"},       {"update", "updated"},   {"reopen", "reopened"},
    {"comment", "commented"}, {"labels", "labeled"},    {"cancel", "cancelled"}, {"cancel-invitation", "cancelled"},
    {"retry", "retried"},    {"start", "started"},      {"archive", "archived"},
};

inline constexpr std::string_view outcome_of(std::string_view verb) {
    for (const auto& [name, word] : verb_outcomes)
        if (name == verb) return word;
    return {};
}

// The two sections the root help prints, and the commands in each: the
// everyday surface first, then the commands that manage gitany itself. `self`
// is the one entry of its section; `auth`, `config`, `platforms` and `schema`
// are also reachable as `gitany self <command>` but are listed here because
// they are what a first run needs. `alias`, `completion`, `history` and
// `version` are hidden root aliases of `self`'s commands (kept for scripts).
// One table for every place that lists the root: help, the bare run's message,
// the root skill's index, completion's candidates.
inline constexpr std::pair<std::string_view, std::string_view> root_commands[]{
    {"api", "SUBCOMMANDS"}, {"asset", "SUBCOMMANDS"}, {"auth", "SUBCOMMANDS"}, {"branch", "SUBCOMMANDS"},
    {"commit", "SUBCOMMANDS"}, {"config", "SUBCOMMANDS"}, {"file", "SUBCOMMANDS"}, {"issue", "SUBCOMMANDS"}, {"label", "SUBCOMMANDS"},
    {"member", "SUBCOMMANDS"}, {"milestone", "SUBCOMMANDS"}, {"mirror", "SUBCOMMANDS"}, {"platforms", "SUBCOMMANDS"}, {"pr", "SUBCOMMANDS"},
    {"release", "SUBCOMMANDS"}, {"repo", "SUBCOMMANDS"}, {"run", "SUBCOMMANDS"}, {"schema", "SUBCOMMANDS"},
    {"search", "SUBCOMMANDS"}, {"tag", "SUBCOMMANDS"}, {"workflow", "SUBCOMMANDS"},
    {"self", "SELF MANAGEMENT"},
};

// `gitany self <command>`: the commands that manage the tool itself, in the
// order its help lists them.
inline constexpr std::string_view self_commands[]{
    "alias", "auth", "completion", "config", "doctor", "history", "platforms", "schema", "version",
};

// The root's visible commands, in the help's order: section by section, by
// name inside a section.
inline std::vector<std::string_view> root_command_names() {
    return std::ranges::to<std::vector<std::string_view>>(
        root_commands | std::views::transform([](const auto& row) { return row.first; }));
}

inline std::vector<std::string_view> self_command_names() {
    return std::ranges::to<std::vector<std::string_view>>(self_commands);
}

// The group a visible root command sits in; empty for a name the tree does not
// list (a hidden alias, a self child).
inline constexpr std::string_view group_of(std::string_view command) {
    for (const auto& [name, group] : root_commands)
        if (name == command) return group;
    return {};
}

// The sections in the order they are read.
inline std::vector<std::string_view> group_order() {
    std::vector<std::string_view> out;
    for (const auto& [name, group] : root_commands)
        if (std::ranges::find(out, group) == out.end()) out.push_back(group);
    return out;
}

// The root's visible commands, in the help's order (the two sections, by name
// inside each). What the root skill's index lists.
inline std::vector<std::string_view> command_order() {
    std::vector<std::string_view> out;
    for (const auto group : group_order()) {
        std::vector<std::string_view> names;
        for (const auto& [name, g] : root_commands)
            if (g == group) names.push_back(name);
        std::ranges::sort(names);
        out.insert(out.end(), names.begin(), names.end());
    }
    return out;
}

// The variables a flow hands a row beyond the verb's own arguments and options:
// resolved from them (a ref to its commit id) or read from the platform first
// (an id). What a platform file's templates may name for the op (design §4.5).
inline constexpr std::pair<backend::Op, std::string_view> flow_vars[] = {
    {backend::Op::tag_create, "sha"},    {backend::Op::branch_create, "sha"}, // --ref, resolved to a commit id
    {backend::Op::commit_get, "ref"},                                          // the sha argument, as the platform's path spells it
    {backend::Op::release_create, "title"},                                     // --name; a create with no --name is named after its tag
    {backend::Op::release_edit, "title"}, {backend::Op::release_edit, "id"},   // --name; the release's id, read first
    {backend::Op::asset_delete, "release_id"}, {backend::Op::asset_delete, "asset_id"}, // both read first
    {backend::Op::release_delete, "id"},                                          // the release's id, read first ("" when the platform deletes by tag)
    {backend::Op::asset_upload, "file"},                                          // the file's name
    {backend::Op::asset_upload, "origin"},
    {backend::Op::asset_upload, "release_id"},                                    // a draft release read by list fallback
    {backend::Op::assets_list, "release_id"},                                        // the instance's origin: the API base's scheme, host and port
    {backend::Op::repo_create, "name"},                                           // -R's repository name, as the body's member
    {backend::Op::workflow_start, "inputs"},                                      // the key=value arguments after the id, one per line
    {backend::Op::commit_checks, "ref"},   {backend::Op::commit_statuses, "ref"}, // the sha argument, as the platform's path spells it
    {backend::Op::job_retry, "job"},                                            // the id of a job the flow read (run retry --failed)
    {backend::Op::run_retry, "failed_jobs"},                                    // the ids of the jobs that did not pass, a JSON array
    {backend::Op::artifact_download, "artifact_id"},                            // each artifact's id, read from the run's list
    {backend::Op::file_get, "raw"},                                             // the flow's second read of a file the platform described without carrying (gitany#25, #8)
    {backend::Op::file_put, "content"},                                         // the file's bytes, base64
    {backend::Op::file_put, "sha"},                                             // the blob sha the file is at, read first
    {backend::Op::file_put, "ref"},                                             // the read before the write is at --branch
    {backend::Op::member_list, "role_filter"},                                  // an organization's owners, read apart (github lists one role at a time)
    {backend::Op::member_list, "affiliation"},                                  // a repository's direct grants, read apart (where a role comes from)
    {backend::Op::member_add, "invitation"},                                    // a pending invitation's id, read first: its role changes in place
};

// The verb that runs an op: the verb whose `op` it is, else the flow verb that
// reaches it as a step (a release's get and create, an asset's delete).
// The op bits behind the multi-step verbs (design §4.4): a flow verb's
// catalog row names its flow; its op is derived here, one place.
inline backend::Op op_of(Flow flow) {
    switch (flow) {
    case Flow::repo_create:    return backend::Op::repo_create;
    case Flow::repo_get:       return backend::Op::repo_get;
    case Flow::repo_delete:    return backend::Op::repo_delete;
    case Flow::release_delete: return backend::Op::release_delete;
    case Flow::asset_upload:   return backend::Op::asset_upload;
    case Flow::run_download:   return backend::Op::artifact_download;
    case Flow::file_get:       return backend::Op::file_get;
    case Flow::file_put:       return backend::Op::file_put;
    case Flow::member_list:    return backend::Op::member_list;
    case Flow::member_get:     return backend::Op::member_get;
    case Flow::member_add:     return backend::Op::member_add;
    case Flow::member_remove:  return backend::Op::member_remove;
    default:                   return backend::Op::none;
    }
}

inline const Verb* verb_of(backend::Op op) {
    for (const auto& n : catalog)
        for (const auto& v : n.verbs)
            if (v.op == op && op != backend::Op::none) return &v;
    Flow flow = Flow::op;
    switch (op) {
    case backend::Op::release_create: flow = Flow::release_create; break;
    case backend::Op::release_get:    flow = Flow::release_get;    break;
    case backend::Op::release_delete: flow = Flow::release_delete; break;
    case backend::Op::asset_delete:   flow = Flow::asset_delete;   break;
    case backend::Op::job_retry:       flow = Flow::run_retry;       break;
    case backend::Op::commit_checks:   flow = Flow::commit_checks;   break;
    case backend::Op::commit_statuses: flow = Flow::commit_checks;   break;
    case backend::Op::asset_upload:   flow = Flow::asset_upload;   break;
    case backend::Op::repo_create:    flow = Flow::repo_create;    break;
    case backend::Op::repo_get:       flow = Flow::repo_get;       break;
    case backend::Op::repo_delete:    flow = Flow::repo_delete;    break;
    case backend::Op::release_latest: flow = Flow::release_get;    break; // release get --latest
    case backend::Op::artifact_download: flow = Flow::run_download; break;
    case backend::Op::file_get:       flow = Flow::file_get;       break;
    case backend::Op::file_put:       flow = Flow::file_put;       break;
    case backend::Op::member_list:    flow = Flow::member_list;    break;
    case backend::Op::member_teams:   flow = Flow::member_list;    break; // where a role comes from
    case backend::Op::member_get:     flow = Flow::member_get;     break;
    case backend::Op::member_check:   flow = Flow::member_get;     break; // get, add and remove read first
    case backend::Op::member_add:     flow = Flow::member_add;     break;
    case backend::Op::member_remove:  flow = Flow::member_remove;  break;
    default: return nullptr;
    }
    for (const auto& n : catalog)
        for (const auto& v : n.verbs)
            if (v.flow == flow) return &v;
    return nullptr;
}

inline const Noun* noun(std::string_view name) {
    for (const auto& n : catalog)
        if (n.name == name) return &n;
    return nullptr;
}

inline const Verb* verb(std::string_view noun_name, std::string_view verb_name) {
    const auto* n = noun(noun_name);
    if (!n) return nullptr;
    for (const auto& v : n->verbs)
        if (v.name == verb_name) return &v;
    return nullptr;
}

// "release.list": what the history records and `meta.command` states.
inline std::string command_name(std::string_view noun_name, std::string_view verb_name) {
    return std::format("{}.{}", noun_name, verb_name);
}

// The resource a shape names ("release[]" -> "release"); "" for special shapes.
inline std::string_view shape_resource(std::string_view shape) {
    if (shape.ends_with("[]")) shape = shape.substr(0, shape.size() - 2);
    return output::resource(shape) ? shape : std::string_view{};
}

// --- `gitany schema`: the tree as cmdline declares it, annotated ------------------------------

// The envelope schema of a command by its path ("release.list"); nothing for
// commands whose data is free-form.
inline nlohmann::json output_schema(std::string_view command) {
    const auto dot = command.find('.');
    if (dot == std::string_view::npos) return nlohmann::json();
    const auto* v = verb(command.substr(0, dot), command.substr(dot + 1));
    if (!v) return nlohmann::json();
    return output::envelope_schema(v->shape);
}

namespace detail {

inline nlohmann::json arg_json(const cl::Arg& a) {
    nlohmann::json j;
    j["name"]     = a.name;
    j["help"]     = a.help_;
    j["required"] = a.required_;
    if (a.repeatable_) j["repeatable"] = true;
    if (!a.values_.empty()) j["values"] = a.values_;
    return j;
}

inline nlohmann::json option_json(const cl::Option& o) {
    nlohmann::json j;
    j["name"] = o.long_name;
    if (o.short_) j["short"] = std::string(1, o.short_);
    j["help"] = o.help_;
    if (o.takes_value_) {
        j["takes_value"] = true;
        if (!o.value_name_.empty()) j["value"] = o.value_name_;
        if (!o.values_.empty()) j["values"] = o.values_;
    }
    if (o.global_) j["global"] = true;
    return j;
}

inline nlohmann::json tree_json(const cl::completions::Command& c) {
    nlohmann::json j;
    j["name"]        = c.name;
    if (!c.description.empty()) j["description"] = c.description;
    if (!c.version.empty()) j["version"] = c.version;
    nlohmann::json args = nlohmann::json::array(), opts = nlohmann::json::array();
    for (const auto& a : c.args) args.push_back(arg_json(a));
    for (const auto& o : c.options) opts.push_back(option_json(o));
    j["args"]    = std::move(args);
    j["options"] = std::move(opts);
    nlohmann::json subs = nlohmann::json::array();
    for (const auto& s : c.subcommands) subs.push_back(tree_json(s));
    j["subcommands"] = std::move(subs);
    return j;
}

} // namespace detail

// The command tree with each resource verb annotated from the catalog:
// `gitany schema` prints this. `root` is the App as built (cmdline's snapshot).
inline nlohmann::json command_tree(const cl::App& root, std::string_view version) {
    nlohmann::json j;
    j["gitany"]    = std::string(version);
    j["schema"]  = output::schema_version;
    j["tree"]    = detail::tree_json(cl::snapshot(root));
    // annotations, keyed by "noun.verb"
    nlohmann::json verbs = nlohmann::json::object();
    for (const auto& n : catalog)
        for (const auto& v : n.verbs) {
            nlohmann::json a;
            a["op"]            = backend::to_string(v.op);
            a["shape"]         = v.shape;
            a["destructive"]   = v.destructive;
            a["dry_run"]       = v.dry_run;
            a["needs_repo"]    = v.needs_repo;
            // the options a request cannot do without: refused before any request when missing
            a["required_options"] = std::ranges::to<std::vector<std::string_view>>(
                v.opts | std::views::filter([](const Opt& o) { return o.required; }) | std::views::transform(&Opt::name));
            a["output_schema"] = output::envelope_schema(v.shape);
            verbs[command_name(n.name, v.name)] = std::move(a);
        }
    j["verbs"] = std::move(verbs);
    return j;
}

} // namespace gitany::schema
