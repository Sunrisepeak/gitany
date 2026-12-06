// backend: the registry data, plan purity (no credential ever in a plan), the
// functions that stay functions (repo create/get/delete, release delete, the
// upload pair), and the operation table: every row of every platform renders
// the request its reference states and reads the documented answer into
// gitany's normalized object.
import std;
import mcpplibs.mtest;

import nlohmann.json;
import gitany.backend;
import gitany.core;
import gitany.schema;
import gitany.net;

using namespace gitany::backend;
using namespace mcpplibs::mtest;

namespace {

// What a row renders to, the way the core renders it: a plan closure is
// honoured, else the templates are rendered and set after the platform's base.
// A refused closure (nothing to change) answers nullopt; a verb with no row
// answers a sentinel, so an assertion fails instead of dereferencing null.
struct Planned {
    std::string                        method;
    std::string                        url;
    std::string                        body;
    std::map<std::string, std::string> headers;
};

std::string platform_base(std::string_view id) { return std::string(find(id)->api_base) + "/"; }

// A row planned the way the core plans it (templates and the primitives);
// nullopt when the platform refuses what was given.
std::optional<Planned> plan(const Backend& b, Op op, Vars vars) {
    if (!b.row(op, vars)) return Planned{"<no row>", "<no row>", "<no row>"};
    auto req = gitany::core::plan(b, op, vars);
    if (!req) return std::nullopt;
    return Planned{req->method, req->url, req->body, req->headers};
}

Vars repo_vars() { return {{"owner", "o"}, {"repo", "r"}, {"limit", "10"}, {"page", "1"}}; }

// A row's answer mapped the way the core maps it: the object, or the array at
// `items` with the skip rule, each item through `fields` and its nested array.
nlohmann::json parse(const Backend& b, Op op, std::string_view body, const Vars& vars = {}) {
    const OpSpec* r = b.row(op, vars);
    if (!r) return nullptr;
    const auto     j     = parse_json(body);
    const auto&    items = r->items.empty() ? j : at_pointer(j, r->items);
    const auto     one   = [&](const nlohmann::json& item) {
        nlohmann::json mapped = map_fields(item, r->fields, r->post);
        if (!r->nested_to.empty()) {
            nlohmann::json nested = nlohmann::json::array();
            for (const auto& n : at_pointer(item, r->nested_from)) nested.push_back(map_fields(n, r->nested_fields));
            mapped[std::string(r->nested_to)] = std::move(nested);
        }
        return mapped;
    };
    // a get's answer is one object even when the platform answers an array (nothing to map)
    if (!items.is_array() || (r->items.empty() && r->page == PageStyle::none)) return one(items);
    nlohmann::json out = nlohmann::json::array();
    for (const auto& item : items) {
        if (!r->skip_when_present.empty() && !at_pointer(item, r->skip_when_present).is_null()) continue;
        out.push_back(one(item));
    }
    return out;
}

// Every key a resource's rows state, and no other.
bool keys_are(const nlohmann::json& object, std::initializer_list<std::string_view> keys) {
    if (!object.is_object() || object.size() != keys.size()) return false;
    for (const auto k : keys)
        if (!object.contains(k)) return false;
    return true;
}

const OpSpec* row_of(const Backend& b, Op op) { return b.row(op); }

} // namespace

// xlings-res/revive: the repository the flow-verb plans below name.
Vars revive() { return {{"owner", "xlings-res"}, {"repo", "revive"}, {"name", "revive"}}; }

// A transport no test should reach: the refusal under test happens before any request.
struct NoNet : gitany::net::Transport {
    Result<HttpResponseLike> send(const Request&) override { return std::unexpected(Error{ErrCode::Internal, "a request was sent", "this test refuses before any request"}); }
};

UTest backend_suite{"platform", [] {
    "the registry carries exactly the four backends"_test = [] {
        auto rows = registry();
        expect(fatal(eq(rows.size(), std::size_t{4})));
        expect(eq(rows[0].id, std::string_view("github")));
        expect(eq(rows[1].id, std::string_view("gitcode")));
        expect(eq(rows[2].id, std::string_view("gitee")));
        expect(eq(rows[3].id, std::string_view("gitlab")));
    };

    "every built-in's header form is measured (gitee's on 2026-12-03: Authorization: token -> 200 on /user)"_test = [] {
        for (const auto& r : registry()) expect(eq(r.caps.header_auth, true)) << std::string(r.id);
    };

    "gitcode is the only platform that cannot delete a release (no published API)"_test = [] {
        for (const auto& r : registry()) expect(eq(r.caps.release_delete, r.id != "gitcode"));
        for (const auto& r : registry()) expect(eq(r.caps.delete_repo, true));
    };

    "every built-in platform serves or declares every op: a refusal can always say why"_test = [] {
        for (const auto& r : registry()) {
            auto b = make(r.id);
            expect(fatal(static_cast<bool>(b))) << std::string(r.id);
            std::size_t unsupported = 0;
            for (const auto op : ops_all) {
                const auto [state, reason] = b->support_of(op);
                expect(eq(state == Support::undeclared, false)) << std::format("{} leaves {} undeclared", r.id, to_string(op));
                if (state == Support::supported) continue;
                expect(eq(reason.empty(), false)) << std::format("{}: {} has no reason", r.id, to_string(op));
                unsupported += state == Support::unsupported;
            }
            // github lacks the archive and a single job's retry; gitee the compare, the archive,
            // pr.close and the two search kinds it publishes no endpoint for; gitcode the compare,
            // the archive, pr.close, pr.reopen, release.delete, the code search (probed: 404), the
            // step log (a POST answering JSON), a single job's retry and both commit-check routes
            // (probed: 404 Route Not Found); gitlab the code shape, a pipeline's log and artifacts,
            // the workflow entity and check runs. (The assertion found gitcode's pr.reopen
            // undeclared: the code of the time refused it with no fact.)
            // gitany#33: gitee, gitcode and gitlab list no repository's teams (a role's source is said otherwise).
            const std::size_t expected = std::string_view(r.id) == "github"   ? 2
                                         : std::string_view(r.id) == "gitlab" ? 10 // and an artifact's archive (2026.12.4.1), and a branch update that is a rebase there (gitany#25)
                                         : std::string_view(r.id) == "gitee"  ? 8
                                                                              : 12; // gitcode, and a job's log that is a JSON query (gitany#25)
            expect(eq(unsupported, expected)) << std::string(r.id);
        }
    };


    "make answers the right adapter, nullptr for an unknown id, and honours a host override"_test = [] {
        expect(static_cast<bool>(make("gitcode")));
        expect(!make("sourcehut"));
        auto b = make("gitlab", "gitlab.example.com");
        expect(eq(plan(*b, Op::repo_get, revive())->url, std::string("https://gitlab.example.com/api/v4/projects/xlings-res%2Frevive")));
        auto plain = make("gitcode", "http://127.0.0.1:8080");
        expect(eq(plan(*plain, Op::repo_get, revive())->url, std::string("http://127.0.0.1:8080/api/v5/repos/xlings-res/revive")));
    };

    "gitcode plans state the v5 paths and carry no credential"_test = [] {
        auto b = make("gitcode");
        auto r = plan(*b, Op::repo_create, revive());
        expect(static_cast<bool>(r));
        expect(eq(r->method, std::string("POST")));
        expect(eq(r->url, std::string("https://api.gitcode.com/api/v5/orgs/xlings-res/repos")));
        expect(eq(r->url.find("access_token"), std::string::npos));
        expect(eq(r->headers.contains("Authorization"), false));
        auto q = plan(*b, Op::release_get, {{"owner", "xlings-res"}, {"repo", "revive"}, {"tag", "0.19.2"}});
        expect(static_cast<bool>(q));
        expect(fatal(q.has_value())) << "q planned";
        expect(eq(q->url, std::string("https://api.gitcode.com/api/v5/repos/xlings-res/revive/releases/tags/0.19.2")));
        auto d = plan(*b, Op::repo_delete, revive());
        expect(fatal(d.has_value())) << "d planned";
        expect(eq(d->method, std::string("DELETE")));
        expect(fatal(d.has_value())) << "d planned";
        expect(eq(d->url, std::string("https://api.gitcode.com/api/v5/repos/xlings-res/revive")));
    };

    "gitcode upload asks upload_url, then PUTs to the pre-signed url without our credential"_test = [] {
        auto b = make("gitcode");
        expect(fatal(static_cast<bool>(b)));
        const auto* row = b->row(Op::asset_upload, {});
        expect(fatal(static_cast<bool>(row)));
        expect(fatal(eq(row->steps.size(), std::size_t{2})));
        const Vars vars{{"owner", "o"}, {"repo", "r"}, {"tag", "v1"}, {"file", "a b.tar.gz"}};
        auto prepare = gitany::core::plan_step(*b, row->steps[0], vars, {});
        expect(static_cast<bool>(prepare));
        expect(fatal(prepare.has_value())) << "prepare planned";
        expect(eq(prepare->url, std::string("https://api.gitcode.com/api/v5/repos/o/r/releases/v1/upload_url?file_name=a%20b.tar.gz")));
        const std::string answer = R"({"url":"https://obs.example/bucket/a?Signature=x","headers":{"Content-Type":"application/octet-stream","x-obs-acl":"public-read"}})";
        std::map<std::string, nlohmann::json, std::less<>> answers{{"prepare", parse_json(answer)}};
        auto put = gitany::core::plan_step(*b, row->steps[1], vars, answers);
        expect(static_cast<bool>(put));
        expect(fatal(put.has_value())) << "put planned";
        expect(eq(put->method, std::string("PUT")));
        expect(fatal(put.has_value())) << "put planned";
        expect(eq(put->url, std::string("https://obs.example/bucket/a?Signature=x")));
        expect(eq(row->steps[1].authed, false)); // the signed url is the auth; our header must not travel
        expect(eq(row->steps[1].content_type, std::string_view("application/octet-stream")));
        expect(fatal(put.has_value())) << "put planned";
        expect(eq(put->headers.at("x-obs-acl"), std::string("public-read")));
        expect(fatal(put.has_value())) << "put planned";
        expect(eq(put->headers.contains("Authorization"), false));
        expect(eq(row->uploaded_url_pointer, std::string_view(""))) << "the object store's answer is not the asset's url: the name is reported";
    };

    "gitcode declares release.delete unsupported, and the refusal says why"_test = [] {
        auto b = make("gitcode");
        NoNet none;
        auto r = gitany::core::release_delete(none, *b, {}, "o", "r", "v1", true);
        expect(fatal(!r));
        expect(eq(r.error().code, ErrCode::Unsupported));
        expect(r.error().message.find("no release-delete API") != std::string::npos) << r.error().message;
    };

    "github plans state the v3 paths and the api-version header"_test = [] {
        auto b = make("gitcode");
        expect(static_cast<bool>(plan(*b, Op::repo_get, revive())));
        auto gh = make("github");
        const Vars vars{{"owner", "my-org"}, {"repo", "my-repo"}, {"name", "my-repo"}, {"tag", "v1"}, {"id", "123"}};
        auto r = plan(*gh, Op::repo_create, vars);
        expect(static_cast<bool>(r));
        expect(eq(r->url, std::string("https://api.github.com/orgs/my-org/repos")));
        expect(eq(r->headers.contains("X-GitHub-Api-Version"), true));
        expect(eq(r->body, std::string(R"({"name":"my-repo"})"))) << r->body << "nothing given beyond the name: no private, the platform's default";
        auto del = plan(*gh, Op::release_delete, vars);
        expect(fatal(del.has_value())) << "del planned";
        expect(eq(del->url, std::string("https://api.github.com/repos/my-org/my-repo/releases/123")));
    };

    "search rows plan the platform's endpoints and stamp the kind into hits"_test = [] {
        auto gh = make("github");
        expect(fatal(static_cast<bool>(gh)));
        const Vars q{{"query", "gitany language:cpp"}, {"limit", "100"}, {"page", "1"}};
        auto r = plan(*gh, Op::search_repos, q);
        expect(fatal(r.has_value())) << "search repo planned";
        expect(eq(r->url, std::string("https://api.github.com/search/repositories?q=gitany%20language%3Acpp&per_page=100&page=1"))) << r->url;
        auto pr = plan(*gh, Op::search_prs, q);
        expect(fatal(pr.has_value())) << "search pr planned";
        expect(eq(pr->url, std::string("https://api.github.com/search/issues?q=gitany%20language%3Acpp+is:pr&per_page=100&page=1"))) << pr->url;
        const auto* row = gh->row(Op::search_repos, {});
        expect(fatal(static_cast<bool>(row)));
        expect(eq(row->stamp, std::string_view("repo")));
        // a hit through the row's fields: the normalized shape, the kind stamped by run_op
        const std::string hit  = R"({"id": 5, "full_name": "acme/my-tool", "html_url": "https://github.com/acme/my-tool", "pushed_at": "2026-02-03T04:05:06Z"})";
        auto              item = gitany::backend::map_fields(gitany::backend::parse_json(hit), row->fields);
        expect(eq(item["repo"], "acme/my-tool"));
        expect(eq(item["updated_at"], "2026-02-03T04:05:06Z"));
        // The answer is an object whose `items` hold the hits (measured 2026-12-03): the row
        // reads them from there. The first release read the answer itself as the list and
        // refused every search with "the platform's list is not an array".
        const std::string answer = R"({"total_count": 1, "incomplete_results": false, "items": [{"id": 5, "full_name": "acme/my-tool", "html_url": "https://github.com/acme/my-tool", "pushed_at": "2026-02-03T04:05:06Z"}]})";
        auto hits = gitany::core::parse(*gh, Op::search_repos, answer, q);
        expect(fatal(hits.has_value())) << "the core reads the hits out of the object";
        expect(eq(hits->size(), std::size_t{1}));
        expect(eq((*hits)[0]["repo"], "acme/my-tool"));
        // a web url folds to owner/repository
        auto gh2 = make("gitlab");
        expect(fatal(static_cast<bool>(gh2)));
        const auto* gl = gh2->row(Op::search_issues, {});
        expect(fatal(static_cast<bool>(gl)));
        auto hit2 = gitany::backend::map_fields(gitany::backend::parse_json(R"({"id": 707, "title": "Bug", "web_url": "https://gitlab.com/o/r/-/issues/7", "updated_at": "2026-02-04T05:06:07.000Z"})"), gl->fields);
        expect(eq(hit2["repo"], "o/r")) << hit2.dump();
        expect(eq(hit2["url"], "https://gitlab.com/o/r/-/issues/7"));
        // gitcode, measured with a credential (2026-12-03): both searches answer a bare array;
        // a repository hit names its page as web_url, an issue hit its repository and a number
        // spelled as a string; its times carry an offset. search/code is no route; search/pr
        // has no verified shape.
        auto gc = make("gitcode");
        expect(fatal(static_cast<bool>(gc)));
        auto gcr = plan(*gc, Op::search_issues, q);
        expect(fatal(gcr.has_value())) << "gitcode search issue planned";
        expect(eq(gcr->url, std::string("https://api.gitcode.com/api/v5/search/issues?q=gitany%20language%3Acpp&per_page=100&page=1"))) << gcr->url;
        const auto gchits = parse(*gc, Op::search_issues, R"([{"id": 3021043, "number": "10104", "title": "Bug", "state": "closed", "html_url": "https://gitcode.com/o/r/issues/10104", "repository": {"full_name": "o/r"}, "updated_at": "2026-02-04T05:06:07+08:00"}])", q);
        expect(fatal(gchits.is_array())) << "gitcode search answered a list";
        expect(eq(gchits.size(), std::size_t{1}));
        expect(eq(gchits[0]["repo"], "o/r")) << gchits.dump();
        expect(eq(gchits[0]["url"], "https://gitcode.com/o/r/issues/10104"));
        expect(eq(gchits[0]["updated_at"], "2026-02-03T21:06:07Z")) << gchits.dump();
        const auto [code_state, code_reason] = gc->support_of(Op::search_code);
        expect(eq(code_state, Support::unsupported));
        expect(eq(std::string_view(code_reason).find("404") != std::string_view::npos, true)) << code_reason;
    };

    "run rows plan the executions' endpoints and fold the status words both ways"_test = [] {
        auto gh = make("github");
        expect(fatal(static_cast<bool>(gh)));
        const Vars id{{"owner", "o"}, {"repo", "r"}, {"id", "4242"}, {"limit", "30"}, {"page", "2"}, {"ref", "main"}};
        auto list = plan(*gh, Op::run_list, id);
        expect(fatal(list.has_value())) << "run list planned";
        expect(eq(list->url, std::string("https://api.github.com/repos/o/r/actions/runs?per_page=30&page=2")));
        auto view = plan(*gh, Op::run_get, id);
        expect(fatal(view.has_value())) << "run view planned";
        expect(eq(view->url, std::string("https://api.github.com/repos/o/r/actions/runs/4242")));
        auto logs = plan(*gh, Op::run_logs, id);
        expect(fatal(logs.has_value())) << "run logs planned";
        expect(eq(logs->url, std::string("https://api.github.com/repos/o/r/actions/runs/4242/logs")));
        auto cancel = plan(*gh, Op::run_cancel, id);
        expect(fatal(cancel.has_value())) << "run cancel planned";
        expect(eq(cancel->url, std::string("https://api.github.com/repos/o/r/actions/runs/4242/cancel")));
        auto start = plan(*gh, Op::workflow_start, id);
        expect(fatal(start.has_value())) << "workflow start planned";
        expect(eq(start->url, std::string("https://api.github.com/repos/o/r/actions/workflows/4242/dispatches")));
        expect(eq(start->body, std::string(R"({"ref":"main"})")));
        // github's words fold: the run's status, the conclusion beside it
        const auto* row = gh->row(Op::run_list, {});
        expect(fatal(static_cast<bool>(row)));
        expect(eq(row->post, gitany::backend::Post::run_state));
        auto done = map_fields(gitany::backend::parse_json(R"({"id": 1, "name": "CI", "status": "completed", "conclusion": "success", "head_branch": "main", "head_sha": "abcd", "html_url": "https://github.com/o/r/actions/runs/1", "created_at": "2026-02-03T04:05:06Z"})"), row->fields, row->post);
        expect(eq(done["status"], "done"));
        expect(eq(done["conclusion"], "success"));
        auto running = map_fields(gitany::backend::parse_json(R"({"id": 2, "status": "in_progress", "conclusion": null})"), row->fields, row->post);
        expect(eq(running["status"], "running"));
        expect(eq(running["conclusion"], "none"));
        // gitlab's one word carries both; the pipeline states the seconds
        auto gl = make("gitlab");
        expect(fatal(static_cast<bool>(gl)));
        const auto* gl_row = gl->row(Op::run_list, {});
        expect(fatal(static_cast<bool>(gl_row)));
        auto failed = map_fields(gitany::backend::parse_json(R"({"id": 9, "status": "failed", "ref": "main", "sha": "beef", "web_url": "https://gitlab.com/o/r/-/pipelines/9", "created_at": "2026-02-04T05:06:07.000Z", "duration": 123.5})"), gl_row->fields, gl_row->post);
        expect(eq(failed["status"], "done"));
        expect(eq(failed["conclusion"], "failure"));
        expect(eq(failed["duration_s"], 123.5)) << failed.dump();
        auto queued = map_fields(gitany::backend::parse_json(R"({"id": 10, "status": "pending"})"), gl_row->fields, gl_row->post);
        expect(eq(queued["status"], "queued"));
        expect(eq(queued["conclusion"], "none"));
    };

    "github upload target comes from the release's upload_url template, and goes without the credential"_test = [] {
        auto b = make("github");
        expect(fatal(static_cast<bool>(b)));
        const auto* row = b->row(Op::asset_upload, {});
        const Vars vars{{"owner", "my-org"}, {"repo", "my-repo"}, {"tag", "v1"}, {"file", "tool.tar.gz"}};
        auto p = gitany::core::plan_step(*b, row->steps[0], vars, {});
        expect(fatal(p.has_value())) << "p planned";
        expect(eq(p->url, std::string("https://api.github.com/repos/my-org/my-repo/releases/tags/v1")));
        const std::string answer = R"({"upload_url":"https://uploads.github.com/repos/my-org/my-repo/releases/99/assets{?name,label}"})";
        std::map<std::string, nlohmann::json, std::less<>> answers{{"prepare", parse_json(answer)}};
        auto t = gitany::core::plan_step(*b, row->steps[1], vars, answers);
        expect(static_cast<bool>(t));
        expect(fatal(t.has_value())) << "t planned";
        expect(eq(t->method, std::string("POST")));
        expect(fatal(t.has_value())) << "t planned";
        expect(eq(t->url, std::string("https://uploads.github.com/repos/my-org/my-repo/releases/99/assets?name=tool.tar.gz")));
        expect(eq(row->steps[1].authed, true)) << "uploads.github.com is the platform's own host: the credential travels with the bytes";
        expect(eq(row->steps[1].content_type, std::string_view("application/octet-stream")));
        expect(eq(row->uploaded_url_pointer, std::string_view("/browser_download_url")));
    };

    "gitee attaches through a multipart endpoint named by the release id, and deletes a release by that id"_test = [] {
        auto b = make("gitee");
        const auto* row = b->row(Op::asset_upload, {});
        const Vars vars{{"owner", "o"}, {"repo", "r"}, {"tag", "v1"}, {"file", "x.zip"}};
        std::map<std::string, nlohmann::json, std::less<>> answers{{"prepare", parse_json(R"({"id":31337})")}};
        auto t = gitany::core::plan_step(*b, row->steps[1], vars, answers);
        expect(static_cast<bool>(t));
        expect(fatal(t.has_value())) << "t planned";
        expect(eq(t->url, std::string("https://gitee.com/api/v5/repos/o/r/releases/31337/attach_files")));
        expect(eq(row->steps[1].body, std::string_view("@file"))) << "the asset's bytes go in the body";
        expect(eq(row->steps[1].content_type, std::string_view(""))) << "no content type: a one-field multipart";
        expect(eq(row->steps[1].authed, true));
        auto del = plan(*b, Op::release_delete, {{"owner", "o"}, {"repo", "r"}, {"tag", "v1"}, {"id", "31337"}});
        expect(fatal(del.has_value())) << "del planned";
        expect(eq(del->url, std::string("https://gitee.com/api/v5/repos/o/r/releases/31337")));
    };

    // The plan (`--dry-run`) of an upload: every step, and what an earlier
    // step's answer will name, said in place (design §5.4).
    "the plan of an upload states each step; what an earlier step's answer names is said in place"_test = [] {
        const Vars vars{{"owner", "o"}, {"repo", "r"}, {"tag", "v1"}, {"file", "a.tar.gz"}};
        auto       gh = make("github");
        const auto gh_steps = gitany::core::describe_steps(*gh, *gh->row(Op::asset_upload, {}), vars, 12);
        expect(fatal(eq(gh_steps.size(), std::size_t{2})));
        expect(eq(gh_steps[0].url, std::string("https://api.github.com/repos/o/r/releases/tags/v1")));
        expect(eq(gh_steps[1].url, std::string("<prepare./upload_url>?name=a.tar.gz")));
        expect(eq(gh_steps[1].body, std::string("12 bytes")));
        expect(eq(gh_steps[1].headers.at("Content-Type"), std::string("application/octet-stream")));
        expect(eq(gh_steps[1].headers.contains("<the account's credential header>"), true)) << "the upload host is declared: the credential's header is named on the hop";
        auto       ge = make("gitee");
        const auto ge_steps = gitany::core::describe_steps(*ge, *ge->row(Op::asset_upload, {}), vars, 12);
        expect(fatal(eq(ge_steps.size(), std::size_t{2})));
        expect(eq(ge_steps[1].url, std::string("https://gitee.com/api/v5/repos/o/r/releases/<prepare.id>/attach_files")));
        expect(eq(ge_steps[1].headers.contains("<the account's credential header>"), true));
        expect(eq(ge_steps[1].headers.at("Content-Type"), std::string("<multipart/form-data; boundary=...>")));
        auto       gc = make("gitcode");
        const auto gc_steps = gitany::core::describe_steps(*gc, *gc->row(Op::asset_upload, {}), vars, 12);
        expect(fatal(eq(gc_steps.size(), std::size_t{2})));
        expect(eq(gc_steps[0].url, std::string("https://api.gitcode.com/api/v5/repos/o/r/releases/v1/upload_url?file_name=a.tar.gz")));
        expect(eq(gc_steps[1].url, std::string("<prepare./url>")));
        expect(eq(gc_steps[1].headers.contains("<prepare./headers>"), true));
        expect(eq(gc_steps[1].headers.at("Content-Type"), std::string("<prepare./headers names it, else application/octet-stream>")))
            << "the url is signed with the type the answer names (gitany#32)";
        auto       gl = make("gitlab");
        const auto gl_steps = gitany::core::describe_steps(*gl, *gl->row(Op::asset_upload, {}), vars, 12);
        expect(fatal(eq(gl_steps.size(), std::size_t{2}))) << "the bytes, then the release link";
        expect(eq(gl_steps[1].url, std::string("https://gitlab.com/api/v4/projects/o%2Fr/releases/v1/assets/links")));
        expect(eq(gl_steps[1].body, std::string(R"({"name":"a.tar.gz","url":"https://gitlab.com<put.full_path>"})")))
            << gl_steps[1].body << "the instance's origin is known, the upload's path is the answer's to state";
    };

    "gitlab names a project by its encoded path, deletes by tag, uploads to a fixed endpoint"_test = [] {
        auto b = make("gitlab");
        const Vars vars{{"owner", "my grp"}, {"repo", "my.repo"}, {"tag", "v1"}, {"file", "x"}};
        auto r = plan(*b, Op::release_get, vars);
        expect(fatal(r.has_value())) << "release.get plans for gitlab";
        expect(eq(r->url, std::string("https://gitlab.com/api/v4/projects/my%20grp%2Fmy.repo/releases/v1")));
        expect(eq(r->headers.contains("PRIVATE-TOKEN"), false)); // the header is injected by net, never planned
        auto del = plan(*b, Op::release_delete, vars);
        expect(fatal(del.has_value())) << "del planned";
        expect(eq(del->url, std::string("https://gitlab.com/api/v4/projects/my%20grp%2Fmy.repo/releases/v1")));
        const auto* row = b->row(Op::asset_upload, {});
        expect(fatal(eq(row->steps.size(), std::size_t{2}))) << "the bytes, then the release link";
        auto t = gitany::core::plan_step(*b, row->steps[0], vars, {});
        expect(fatal(t.has_value())) << "t planned";
        expect(eq(t->url, std::string("https://gitlab.com/api/v4/projects/my%20grp%2Fmy.repo/uploads")));
        expect(eq(row->steps[0].content_type, std::string_view(""))) << "multipart";
        // the upload answers a path relative to the instance; the link's url is that path behind the origin
        std::map<std::string, nlohmann::json, std::less<>> answers{{"put", parse_json(R"({"url":"/uploads/3f2a/x","full_path":"/-/project/9/uploads/3f2a/x"})")}};
        auto link = gitany::core::plan_step(*b, row->steps[1], vars, answers);
        expect(fatal(link.has_value())) << (link ? "" : link.error().message);
        expect(eq(link->url, std::string("https://gitlab.com/api/v4/projects/my%20grp%2Fmy.repo/releases/v1/assets/links")));
        expect(eq(link->body, std::string(R"({"name":"x","url":"https://gitlab.com/-/project/9/uploads/3f2a/x"})"))) << link->body;
        expect(eq(row->uploaded_url_pointer, std::string_view("/url"))) << "the link's answer names the asset";
    };

    "gitlab creates in the group whose numeric id is the owner, or in the user's namespace; the id goes in raw"_test = [] {
        // No row-level validation of an argument's shape yet: a path given where
        // gitlab wants a numeric id reaches gitlab, which answers 400 — a remote error, not a usage one.
        auto b = make("gitlab");
        auto r = plan(*b, Op::repo_create, {{"owner", "42"}, {"repo", "proj"}, {"name", "proj"}});
        expect(static_cast<bool>(r));
        expect(eq(r->body, std::string(R"({"name":"proj","namespace_id":42,"path":"proj"})"))) << r->body << "assembled: the object's own member order";
        auto own = plan(*b, Op::repo_create, {{"owner", ""}, {"repo", "proj"}, {"name", "proj"}});
        expect(static_cast<bool>(own));
        expect(fatal(own.has_value())) << "own planned";
        expect(eq(own->body, std::string(R"({"name":"proj","path":"proj"})")));
    };

    "parsers read the documented objects: repo, release, assets — by the rows' field maps"_test = [] {
        auto gc   = make("gitcode");
        auto repo = parse(*gc, Op::repo_get, R"({"full_name":"xlings-res/revive","html_url":"https://gitcode.com/xlings-res/revive"})");
        expect(fatal(!repo.is_null()));
        expect(eq(repo.at("name"), std::string("revive")));
        expect(eq(repo.at("url"), std::string("https://gitcode.com/xlings-res/revive")));
        const std::string release_answer = R"({"tag_name":"0.19.2","id":42,"assets":[]})";
        auto              rel_obj        = parse(*gc, Op::release_get, release_answer);
        expect(fatal(!rel_obj.is_null()));
        expect(eq(rel_obj.at("tag"), std::string("0.19.2")));
        expect(eq(rel_obj.at("id"), std::string("42"))) << "an id may be a number; it is read as text";
        auto gl   = make("gitlab");
        auto proj = parse(*gl, Op::repo_get, R"({"path_with_namespace":"group/proj","web_url":"https://gitlab.com/group/proj"})");
        expect(fatal(!proj.is_null()));
        expect(eq(proj.at("name"), std::string("proj")));
        expect(eq(proj.at("url"), std::string("https://gitlab.com/group/proj")));
    };

    "asset urls are read by name from the release's assets (gitcode, github, gitee) or links (gitlab)"_test = [] {
        const std::string release = R"({"tag_name":"0.19.2","assets":[{"name":"other.tar.gz","browser_download_url":"https://x/other.tar.gz"},{"name":"revive.tar.gz","browser_download_url":"https://x/revive.tar.gz"}]})";
        for (std::string_view id : {"gitcode", "github", "gitee"}) {
            auto b = make(id);
            auto listed = parse(*b, Op::assets_list, release);
            expect(fatal(!listed.is_null())) << id;
            expect(fatal(eq(listed.size(), std::size_t{2}))) << id;
            expect(eq(listed.at(1).at("name"), std::string("revive.tar.gz"))) << id;
            expect(eq(listed.at(1).at("url"), std::string("https://x/revive.tar.gz"))) << id;
        }
        auto gl     = make("gitlab");
        auto listed = parse(*gl, Op::assets_list, R"([{"name":"a.zip","url":"https://g/-/releases/a.zip"}])");
        expect(fatal(!listed.is_null()));
        expect(fatal(eq(listed.size(), std::size_t{1})));
        expect(eq(listed.at(0).at("url"), std::string("https://g/-/releases/a.zip")));
    };

    "an unreadable answer is a remote error, never a crash"_test = [] {
        auto b = make("gitcode");
        expect(!gitany::core::parse(*b, Op::repo_get, "<html>502 Bad Gateway</html>", {}));
        expect(!gitany::core::parse(*b, Op::release_get, "", {}));
        expect(!gitany::core::plan_step(*b, b->row(Op::asset_upload, {})->steps[1], {{"owner", "o"}, {"repo", "r"}, {"tag", "v"}, {"file", "f"}},
                                        {{"prepare", parse_json("not json")}}));
    };

    // --- the operation table (design §4.2) -----------------------------------------------

    "every platform serves its first tier as rows, and a verb nothing verified says has no row"_test = [] {
        for (const auto& r : registry()) {
            auto b = make(r.id);
            expect(fatal(static_cast<bool>(b))) << r.id;
            for (const auto op : {Op::tags_list, Op::tag_create, Op::tag_delete, Op::branches_list, Op::branch_create,
                                  Op::branch_delete, Op::commit_get, Op::commits_list, Op::releases_list, Op::release_create,
                                  Op::release_get, Op::assets_list, Op::asset_delete, Op::pr_list, Op::pr_get, Op::pr_create,
                                  Op::pr_merge, Op::issue_list, Op::issue_get, Op::issue_create, Op::issue_close})
                expect(fatal(row_of(*b, op) != nullptr)) << r.id << ' ' << to_string(op);
            const bool full = r.id == "github" || r.id == "gitlab";
            expect(eq(row_of(*b, Op::compare) != nullptr, full)) << r.id << "gitee and gitcode publish no compare endpoint";
            expect(eq(row_of(*b, Op::pr_close) != nullptr, full)) << r.id << "nothing verified says a v5 pull request closes through the API";
            // no row carries the credential, in a header or in a template
            for (const auto& row : b->ops())
                for (const auto& h : row.headers) expect(h.name != "Authorization" && h.value.find("Bearer") == std::string_view::npos) << r.id;
        }
        // a verb nobody states has no row: the core's need() refuses it first
        auto gitee = make("gitee");
        expect(gitee->row(Op::compare) == nullptr);
    };

    "verbs() is the union of the rows and the registry bits; rows of one verb differ in `when`, and a verb nobody states has no row"_test = [] {
        for (const auto& r : registry()) {
            auto               b   = make(r.id);
            OpSet              bits = r.caps.verbs;
            std::set<std::pair<Op, std::string>> seen; // (verb, when): several rows of one verb tell apart by `when` (design §4.2)
            std::map<Op, std::size_t>            per_op;
            for (const auto& row : b->ops()) {
                bits.set(static_cast<std::size_t>(row.op));
                expect(seen.insert({row.op, std::string(row.when)}).second) << r.id << ' ' << to_string(row.op) << ' ' << row.when;
                ++per_op[row.op];
            }
            for (const auto& [op, n] : per_op)
                if (n > 1)
                    for (const auto& row : b->ops())
                        if (row.op == op) expect(eq(row.when.empty(), false)) << r.id << ' ' << to_string(op) << " has several rows: each needs a `when`";
            expect(b->verbs() == bits) << r.id;
            expect(r.caps.verbs.none()) << r.id << "no general verb is function-backed after the conversion";
            for (const auto& row : b->ops()) expect(has(b->verbs(), row.op)) << r.id;
        }
        expect(has(make("github")->verbs(), Op::tags_list | Op::repo_list | Op::repo_update | Op::pr_labels | Op::milestones_list));
        expect(has(make("gitlab")->verbs(), Op::repo_archive | Op::label_delete | Op::issue_reopen));
        expect(has(make("gitee")->verbs(), Op::pr_reopen | Op::labels_list));
        expect(has(make("gitcode")->verbs(), Op::pr_labels | Op::milestones_list));
        expect(!has(make("gitee")->verbs(), Op::compare | Op::pr_close | Op::repo_archive));
        expect(!has(make("gitcode")->verbs(), Op::compare | Op::pr_close | Op::repo_archive | Op::pr_reopen));
        expect(!has(make("github")->verbs(), Op::repo_archive)) << "the REST reference has no archive endpoint";
        expect(!has(make("gitlab")->verbs(), Op::none));
    };

    "a template is rendered with encoded segments, literal braces and an internal error for a var the flow did not give"_test = [] {
        auto r = render(std::string_view(R"({{"tag_name":{tag}}})"), {{"tag", "v1"}}, 2);
        expect(static_cast<bool>(r));
        expect(eq(*r, std::string(R"({"tag_name":"v1"})")));
        expect(eq(*render("repos/{owner}/{repo}/tags/{tag}", {{"owner", "o"}, {"repo", "r"}, {"tag", "a/b c"}}, 0),
                  std::string("repos/o/r/tags/a%2Fb%20c")));
        expect(eq(*render("projects/{project}/releases", {{"owner", "my grp"}, {"repo", "r"}}, 0), std::string("projects/my%20grp%2Fr/releases")));
        expect(eq(*render("per_page={#limit}&page={#page}", {{"limit", "30"}, {"page", "2"}}, 1), std::string("per_page=30&page=2")));
        expect(eq(*render("add_labels={labels}", {{"labels", "a,b"}}, 1), std::string("add_labels=a%2Cb")));
        const auto missing = render("repos/{owner}/tags", {{"repo", "r"}}, 0);
        expect(!missing);
        expect(eq(missing.error().code, ErrCode::Internal));
        expect(missing.error().message.find("{owner}") != std::string::npos) << missing.error().message;
    };

    "an optional query part, {?key=name}, is sent only when its variable is given"_test = [] {
        const Vars with{{"branch", "feat/x"}, {"limit", "30"}, {"page", "2"}};
        const Vars without{{"limit", "30"}, {"page", "2"}};
        const char part[] = "per_page={#limit}&page={#page}{?branch=branch}{?head_sha=sha}";
        expect(eq(*render(part, with, 1), std::string("per_page=30&page=2&branch=feat%2Fx")));
        expect(eq(*render(part, without, 1), std::string("per_page=30&page=2")));
        expect(!render("repos/{?branch=branch}", with, 0)) << "a query part belongs to a query";
        expect(!render("{?branch}", with, 1)) << "and names its variable";
    };

    "github rows render the v3 paths and JSON bodies the reference states"_test = [] {
        auto                gh    = make("github");
        const std::string   o     = "https://api.github.com/";
        const std::string   sha40 = std::string(40, 'b');
        expect(plan(*gh, Op::tags_list, repo_vars())->url == o + "repos/o/r/tags?per_page=10&page=1");
        expect(plan(*gh, Op::branches_list, repo_vars())->url == o + "repos/o/r/branches?per_page=10&page=1");
        expect(plan(*gh, Op::releases_list, {{"owner", "o"}, {"repo", "r"}, {"limit", "30"}, {"page", "1"}})->url ==
               o + "repos/o/r/releases?per_page=30&page=1");
        auto tag = plan(*gh, Op::tag_create, {{"owner", "o"}, {"repo", "r"}, {"name", "v2"}, {"sha", sha40}});
        expect(fatal(tag.has_value()));
        expect(eq(tag->method, std::string("POST")));
        expect(eq(tag->url, o + "repos/o/r/git/refs"));
        expect(eq(tag->body, std::string(R"({"ref":"refs/tags/v2","sha":")" + sha40 + R"("})")));
        expect(plan(*gh, Op::tag_delete, {{"owner", "o"}, {"repo", "r"}, {"name", "v2"}})->url == o + "repos/o/r/git/refs/tags/v2");
        expect(plan(*gh, Op::branch_create, {{"owner", "o"}, {"repo", "r"}, {"name", "x"}, {"sha", std::string(40, 'c')}})->body ==
               std::string(R"({"ref":"refs/heads/x","sha":"cccccccccccccccccccccccccccccccccccccccc"})"));
        expect(plan(*gh, Op::commit_get, {{"owner", "o"}, {"repo", "r"}, {"ref", "main"}})->url == o + "repos/o/r/commits/main");
        expect(plan(*gh, Op::commits_list, {{"owner", "o"}, {"repo", "r"}, {"ref", "dev"}, {"limit", "5"}, {"page", "1"}})->url ==
               o + "repos/o/r/commits?per_page=5&page=1&sha=dev");
        expect(plan(*gh, Op::compare, {{"owner", "o"}, {"repo", "r"}, {"base", "main"}, {"head", "dev"}})->url ==
               o + "repos/o/r/compare/main...dev");
        expect(plan(*gh, Op::assets_list, {{"owner", "o"}, {"repo", "r"}, {"tag", "v1"}})->url == o + "repos/o/r/releases/tags/v1");
        expect(plan(*gh, Op::asset_delete, {{"owner", "o"}, {"repo", "r"}, {"asset_id", "42"}})->url == o + "repos/o/r/releases/assets/42");
        expect(plan(*gh, Op::pr_list, {{"owner", "o"}, {"repo", "r"}, {"state", "open"}, {"limit", "10"}, {"page", "1"}})->url ==
               o + "repos/o/r/pulls?per_page=10&page=1&state=open");
        expect(plan(*gh, Op::pr_get, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}})->url == o + "repos/o/r/pulls/12");
        // titles and bodies are the user's: a quote inside one is escaped, never spliced
        auto pr = plan(*gh, Op::pr_create, {{"owner", "o"}, {"repo", "r"}, {"head", "dev"}, {"base", "main"},
                                           {"title", "say \"hi\""}, {"body", "line one\nline two"}});
        expect(fatal(pr.has_value()));
        expect(eq(pr->body, std::string(R"({"title":"say \"hi\"","head":"dev","base":"main","body":"line one\nline two"})")));
        expect(plan(*gh, Op::pr_merge, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}})->method == "PUT");
        expect(plan(*gh, Op::pr_merge, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}})->body.empty()) << "no --method: no body, the repository's own way";
        expect(plan(*gh, Op::pr_close, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}})->body == R"({"state":"closed"})");
        expect(plan(*gh, Op::issue_list, {{"owner", "o"}, {"repo", "r"}, {"state", "closed"}, {"limit", "10"}, {"page", "1"}})->url ==
               o + "repos/o/r/issues?per_page=10&page=1&state=closed");
        expect(plan(*gh, Op::issue_close, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}})->method == "PATCH");
        expect(plan(*gh, Op::issue_close, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}})->url == o + "repos/o/r/issues/7");
        // the page style is read from the Link header, and a list asks for a page
        expect(eq(row_of(*gh, Op::tags_list)->page, PageStyle::link_next));
        expect(eq(row_of(*gh, Op::pr_get)->page, PageStyle::none));
        // every row carries GitHub's Accept and api version; a body names its type
        for (const auto& row : gh->ops()) expect(fatal(!row.headers.empty() || !row.steps.empty())) << to_string(row.op);
        expect(eq(row_of(*gh, Op::pr_merge)->headers.back().value, std::string_view("application/json")));
    };

    "github rows read refs, commits, compare, releases, assets, pulls and issues; the issues feed leaves pull requests out"_test = [] {
        auto gh   = make("github");
        auto tags = parse(*gh, Op::tags_list, R"([{"name":"v1","commit":{"sha":"b"}},{"name":"v0","commit":{"sha":"c"}}])");
        expect(eq(tags.size(), std::size_t{2}));
        expect(eq(tags.at(0).at("sha"), std::string("b")));
        auto branches = parse(*gh, Op::branches_list, R"([{"name":"main","commit":{"sha":"b"},"protected":true},{"name":"dev","commit":{"sha":"c"},"protected":false}])");
        expect(eq(branches.at(0).at("protected"), true));
        expect(eq(branches.at(1).at("protected"), false));
        expect(eq(parse(*gh, Op::commit_get, R"({"sha":"b"})").at("sha"), std::string("b")));
        auto c = parse(*gh, Op::commit_get, R"({"sha":"b","commit":{"message":"first line\n\nbody","author":{"name":"Ada","date":"2026-12-01T05:40:12Z"}},"html_url":"https://g/o/r/commit/b","author":{"login":"ada"}})");
        expect(eq(c.at("summary"), std::string("first line")));
        expect(eq(c.at("author"), std::string("Ada")));
        expect(eq(c.at("date"), std::string("2026-12-01T05:40:12Z")));
        auto cmp = parse(*gh, Op::compare, R"({"status":"ahead","ahead_by":2,"behind_by":1,"commits":[{"sha":"b","commit":{"message":"x"}},{"sha":"c","commit":{"message":"y"}}]})");
        expect(eq(cmp.at("ahead"), 2));
        expect(eq(cmp.at("behind"), 1));
        expect(eq(cmp.at("status"), std::string("ahead")));
        expect(eq(cmp.at("commits").size(), std::size_t{2}));
        expect(eq(cmp.at("commits").at(1).at("sha"), std::string("c")));
        auto rels = parse(*gh, Op::releases_list, R"([{"tag_name":"v1","id":9,"html_url":"u1","draft":false,"created_at":"2026-12-01T05:40:12Z"},{"tag_name":"v0","id":8,"html_url":"u0"}])");
        expect(eq(rels.size(), std::size_t{2}));
        expect(eq(rels.at(1).at("tag"), std::string("v0")));
        expect(eq(rels.at(0).at("id"), std::string("9"))) << "an id is a string, never a number";
        expect(eq(rels.at(0).at("created_at"), std::string("2026-12-01T05:40:12Z")));
        expect(rels.at(1).at("draft").is_null()) << "a key the platform left out stays, and reads null";
        auto assets = parse(*gh, Op::assets_list, R"({"tag_name":"v1","assets":[{"name":"a.tar.gz","id":42,"size":123,"browser_download_url":"https://g/a"}]})");
        expect(eq(assets.size(), std::size_t{1}));
        expect(eq(assets.at(0).at("id"), std::string("42")));
        expect(eq(assets.at(0).at("size"), 123));
        auto prs = parse(*gh, Op::pr_list, R"([{"number":12,"id":900,"title":"Add x","state":"open","html_url":"u","head":{"ref":"dev"},"base":{"ref":"main"},"user":{"login":"ada"}},{"number":11,"title":"Old","state":"closed","merged_at":"2026-12-01T00:00:00Z","head":{"ref":"g"},"base":{"ref":"main"}}])");
        expect(eq(prs.size(), std::size_t{2}));
        expect(eq(prs.at(0).at("number"), std::string("12")));
        expect(eq(prs.at(0).at("head"), std::string("dev")));
        expect(eq(prs.at(0).at("user"), std::string("ada")));
        expect(eq(prs.at(1).at("merged"), true));
        expect(eq(prs.at(1).at("state"), std::string("merged"))) << "merged_at makes the state merged";
        auto issues = parse(*gh, Op::issue_list, R"([{"number":12,"title":"Add x","pull_request":{"url":"x"}},{"number":7,"title":"Bug","state":"open"}])");
        expect(eq(issues.size(), std::size_t{1})) << "the pull request in the issues feed is left out";
        expect(eq(issues.at(0).at("number"), std::string("7")));
        expect(issues.at(0).at("head").is_null()) << "an issue has no branches, and still has the key";
        expect(eq(parse(*gh, Op::tag_create, R"({"ref":"refs/tags/v2","object":{"sha":"b"}})").at("name"), std::string("refs/tags/v2")));
        expect(parse(*gh, Op::commit_get, "[]").at("sha").is_null());
        expect(parse(*gh, Op::pr_get, R"({"number":3,"state":"locked"})").at("state") == "other") << "a word outside the vocabulary is other";
    };

    "github second-tier rows render the documented paths, and the bodies given as flags are assembled only from what was given"_test = [] {
        auto              gh = make("github");
        const std::string o  = "https://api.github.com/";
        const Vars        n  = {{"owner", "o"}, {"repo", "r"}, {"number", "12"}};
        expect(plan(*gh, Op::repo_list, {{"limit", "30"}, {"page", "1"}})->url == o + "user/repos?per_page=30&page=1");
        expect(plan(*gh, Op::repo_list, {{"owner", "octo"}, {"limit", "30"}, {"page", "1"}})->url ==
               o + "orgs/octo/repos?per_page=30&page=1");
        auto upd = plan(*gh, Op::repo_update, {{"owner", "o"}, {"repo", "r"}, {"description", "d"}, {"visibility", "private"}});
        expect(fatal(upd.has_value()));
        expect(eq(upd->method, std::string("PATCH")));
        expect(eq(upd->url, o + "repos/o/r"));
        expect(eq(upd->body, std::string(R"({"description":"d","private":true})")));
        expect(!plan(*gh, Op::repo_update, {{"owner", "o"}, {"repo", "r"}})) << "nothing to change is refused, not sent";
        expect(!row_of(*gh, Op::repo_archive)) << "the REST reference has no archive endpoint";
        auto edit = plan(*gh, Op::release_edit, {{"owner", "o"}, {"repo", "r"}, {"id", "7"}, {"title", "T"}, {"body", "B"}});
        expect(fatal(edit.has_value()));
        expect(eq(edit->url, o + "repos/o/r/releases/7"));
        expect(eq(edit->body, std::string(R"({"body":"B","name":"T"})"))) << edit->body;
        expect(plan(*gh, Op::pr_edit, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}, {"title", "T"}, {"body", "B"}})->url ==
               o + "repos/o/r/pulls/12");
        expect(plan(*gh, Op::pr_edit, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}, {"title", "T"}, {"body", "B"}})->body ==
               R"({"body":"B","title":"T"})");
        expect(plan(*gh, Op::pr_edit, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}, {"body", "B"}})->body == R"({"body":"B"})")
            << "a --body alone leaves the title alone";
        expect(plan(*gh, Op::pr_reopen, n)->body == R"({"state":"open"})");
        expect(plan(*gh, Op::pr_comments, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}, {"limit", "10"}, {"page", "1"}})->url ==
               o + "repos/o/r/issues/12/comments?per_page=10&page=1");
        expect(plan(*gh, Op::pr_comment, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}, {"body", "hi"}})->body == R"({"body":"hi"})");
        auto labels = plan(*gh, Op::pr_labels, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}, {"labels", "bug,perf"}});
        expect(fatal(labels.has_value()));
        expect(eq(labels->url, o + "repos/o/r/issues/12/labels"));
        expect(eq(labels->body, std::string(R"({"labels":["bug","perf"]})")));
        expect(!plan(*gh, Op::pr_labels, n)) << "no label given is refused, not sent";
        expect(plan(*gh, Op::issue_edit, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}, {"title", "T"}, {"body", "B"}})->url ==
               o + "repos/o/r/issues/7");
        expect(plan(*gh, Op::issue_edit, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}, {"title", "T"}, {"body", "B"}})->body ==
               R"({"body":"B","title":"T"})");
        expect(plan(*gh, Op::issue_reopen, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}})->body == R"({"state":"open"})");
        expect(plan(*gh, Op::issue_comments, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}, {"limit", "10"}, {"page", "1"}})->url ==
               o + "repos/o/r/issues/7/comments?per_page=10&page=1");
        expect(plan(*gh, Op::issue_comment, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}, {"body", "hi"}})->url ==
               o + "repos/o/r/issues/7/comments");
        expect(plan(*gh, Op::labels_list, repo_vars())->url == o + "repos/o/r/labels?per_page=10&page=1");
        auto label = plan(*gh, Op::label_create, {{"owner", "o"}, {"repo", "r"}, {"name", "bug"}, {"color", "ff0000"}, {"description", "d"}});
        expect(fatal(label.has_value()));
        expect(eq(label->body, std::string(R"({"color":"ff0000","description":"d","name":"bug"})"))) << "a body built from flags is a JSON object: keys are sorted";
        expect(!plan(*gh, Op::label_create, {{"owner", "o"}, {"repo", "r"}}));
        expect(plan(*gh, Op::label_delete, {{"owner", "o"}, {"repo", "r"}, {"name", "bug"}})->url == o + "repos/o/r/labels/bug");
        expect(plan(*gh, Op::milestones_list, repo_vars())->url == o + "repos/o/r/milestones?per_page=10&page=1");
    };

    "a merge states its method where the platform has more than one; an issue takes its labels on every platform; a release states where its tag is made and which is latest; a dispatch carries its inputs"_test = [] {
        const Vars n{{"owner", "o"}, {"repo", "r"}, {"number", "12"}};
        const auto with = [](Vars v, std::initializer_list<std::pair<std::string, std::string>> more) {
            for (const auto& [k, value] : more) v[k] = value;
            return v;
        };
        // GitHub: the method is the request's only member; none given is no body at all.
        auto gh = make("github");
        expect(plan(*gh, Op::pr_merge, with(n, {{"method", "squash"}}))->body == R"({"merge_method":"squash"})");
        expect(!gh->values_of(Op::pr_merge, "method")) << "github serves every word the option names";
        // GitLab: squash is a flag; merge, or nothing, is no body; rebase is a declaration away.
        auto gl = make("gitlab");
        expect(plan(*gl, Op::pr_merge, with(n, {{"method", "squash"}}))->body == R"({"squash":true})");
        expect(plan(*gl, Op::pr_merge, with(n, {{"method", "merge"}}))->body.empty());
        expect(plan(*gl, Op::pr_merge, n)->body.empty());
        expect(fatal(gl->values_of(Op::pr_merge, "method") != nullptr));
        // Gitee and GitCode: the merge row states one way, and the declaration says so.
        for (const std::string_view id : {"gitee", "gitcode"}) {
            auto        b     = make(id);
            const auto* words = b->values_of(Op::pr_merge, "method");
            expect(fatal(words != nullptr)) << id;
            expect(words->values.size() == 1 && words->values[0] == "merge") << id;
        }
        // an issue's labels: the request a pull request's are on GitHub (it is an issue),
        // `add_labels` on GitLab, the bare array on Gitee, the documented update on GitCode
        const Vars labelled{{"owner", "o"}, {"repo", "r"}, {"number", "7"}, {"labels", "bug,perf"}};
        expect(plan(*gh, Op::issue_labels, labelled)->body == R"({"labels":["bug","perf"]})");
        expect(plan(*gl, Op::issue_labels, labelled)->url == "https://gitlab.com/api/v4/projects/o%2Fr/issues/7?add_labels=bug%2Cperf");
        expect(plan(*make("gitee"), Op::issue_labels, labelled)->url == "https://gitee.com/api/v5/repos/o/r/issues/7/labels");
        expect(plan(*make("gitee"), Op::issue_labels, labelled)->body == R"(["bug","perf"])");
        expect(plan(*make("gitcode"), Op::issue_labels, labelled)->url == "https://api.gitcode.com/api/v5/repos/o/issues/7");
        expect(!plan(*gh, Op::issue_labels, n)) << "no label given is refused, not sent";
        // an issue starts with its labels where the create takes them: the array on GitHub, one string on GitLab
        const Vars issue{{"owner", "o"}, {"repo", "r"}, {"title", "T"}, {"labels", "bug"}};
        expect(plan(*gh, Op::issue_create, issue)->body == R"({"labels":["bug"],"title":"T"})");
        expect(plan(*gl, Op::issue_create, issue)->body == R"({"labels":"bug","title":"T"})");
        // a release: --target is where a new tag is made (GitHub's target_commitish, GitLab's ref);
        // --latest is GitHub's make_latest, and GitLab's row reads none of it
        const Vars release{{"owner", "o"}, {"repo", "r"}, {"tag", "v9"}, {"target", "abc"}};
        expect(plan(*gh, Op::release_create, release)->body == R"({"tag_name":"v9","target_commitish":"abc"})");
        expect(plan(*gl, Op::release_create, release)->body == R"({"ref":"abc","tag_name":"v9"})");
        expect(plan(*gh, Op::release_edit, {{"owner", "o"}, {"repo", "r"}, {"id", "5"}, {"latest", "true"}})->body == R"({"make_latest":"true"})");
        expect(!plan(*gl, Op::release_edit, {{"owner", "o"}, {"repo", "r"}, {"id", "5"}, {"latest", "true"}})) << "gitlab's edit reads no latest: given only that, nothing is written";
        // a dispatch: the inputs are an object of the key=value arguments; given nothing, no member
        const Vars dispatch{{"owner", "o"}, {"repo", "r"}, {"id", "42"}, {"ref", "main"}};
        expect(plan(*gh, Op::workflow_start, with(dispatch, {{"inputs", "draft_release=false\nversion=1.2"}}))->body ==
               R"({"inputs":{"draft_release":"false","version":"1.2"},"ref":"main"})");
        expect(plan(*gh, Op::workflow_start, dispatch)->body == R"({"ref":"main"})");
        expect(!plan(*gh, Op::workflow_start, with(dispatch, {{"inputs", "novalue"}}))) << "an input without '=' is refused, not sent";
    };

    "github rows read a repository, a comment, a label and a milestone in the documented shapes"_test = [] {
        auto gh      = make("github");
        auto repo    = parse(*gh, Op::repo_list, R"([{"id":1,"name":"r","owner":{"login":"o"},"full_name":"o/r","private":true,"visibility":"private","description":"d","html_url":"u","archived":false,"default_branch":"main"}])").at(0);
        expect(keys_are(repo, {"id", "name", "owner", "full_name", "visibility", "private", "description", "url", "archived", "default_branch"}));
        expect(eq(repo.at("id"), std::string("1")));
        expect(eq(repo.at("owner"), std::string("o")));
        expect(eq(repo.at("private"), true));
        expect(eq(repo.at("archived"), false));
        auto comment = parse(*gh, Op::pr_comments, R"([{"id":5,"body":"hi","user":{"login":"ada"},"created_at":"2026-12-01T05:40:12.000Z","html_url":"u"}])").at(0);
        expect(keys_are(comment, {"id", "body", "user", "created_at", "url"}));
        expect(eq(comment.at("created_at"), std::string("2026-12-01T05:40:12Z"))) << "the fraction is dropped, the time is UTC";
        auto label = parse(*gh, Op::labels_list, R"([{"id":9,"name":"bug","color":"ff0000","description":null}])").at(0);
        expect(keys_are(label, {"id", "name", "color", "description"}));
        expect(label.at("description").is_null());
        auto milestone = parse(*gh, Op::milestones_list, R"([{"id":3,"number":2,"title":"v1","state":"open","due_on":"2026-12-01T08:00:00+02:00"}])").at(0);
        expect(keys_are(milestone, {"id", "number", "title", "state", "due_on"}));
        expect(eq(milestone.at("number"), std::string("2")));
        expect(eq(milestone.at("due_on"), std::string("2026-12-01T06:00:00Z"))) << "an offset is read, the time is UTC";
        auto empty = parse(*gh, Op::pr_get, "{}");
        expect(keys_are(empty, {"id", "number", "title", "state", "user", "head", "base", "head_sha", "base_sha", "head_repo", "maintainer_can_modify", "merged", "draft", "mergeable",
                                "merge_state", "files_changed", "commits", "labels", "url", "created_at", "updated_at", "body"}));
        for (const auto& item : empty.items()) expect(item.value().is_null()) << item.key();
    };

    "a pull request says where a push goes: its base's commit, the head's repository, and whether the maintainers may push there (gitany#25 #5)"_test = [] {
        auto gh = make("github");
        // measured 2026-12-05: a get names all three
        auto get = parse(*gh, Op::pr_get,
                         R"j({"number":9,"state":"open","head":{"ref":"x","sha":"hhh","repo":{"full_name":"fork/r"}},"base":{"ref":"main","sha":"bbb","repo":{"full_name":"o/r"}},"maintainer_can_modify":true})j");
        expect(eq(get.at("base_sha"), std::string("bbb")));
        expect(eq(get.at("head_repo"), std::string("fork/r")));
        expect(eq(get.at("maintainer_can_modify"), true));
        // a deleted fork: no head repository, and the key stays
        auto gone = parse(*gh, Op::pr_get, R"j({"number":9,"head":{"ref":"x","sha":"hhh","repo":null},"base":{"ref":"main","sha":"bbb"},"maintainer_can_modify":false})j");
        expect(gone.at("head_repo").is_null());
        expect(eq(gone.at("maintainer_can_modify"), false)) << "a stated false is false";
        // a list names the first two and not the flag: null, never false
        auto list = parse(*gh, Op::pr_list, R"j([{"number":9,"head":{"ref":"x","sha":"hhh","repo":{"full_name":"fork/r"}},"base":{"ref":"main","sha":"bbb"}}])j").at(0);
        expect(eq(list.at("base_sha"), std::string("bbb")));
        expect(eq(list.at("head_repo"), std::string("fork/r")));
        expect(list.at("maintainer_can_modify").is_null()) << "the list route does not state it";
        // gitee and gitcode (measured 2026-12-05): the first two, no flag
        for (const std::string id : {"gitee", "gitcode"}) {
            auto b  = make(id);
            auto pr = parse(*b, Op::pr_get, R"j({"number":9,"head":{"ref":"x","sha":"hhh","repo":{"full_name":"fork/r"}},"base":{"ref":"main","sha":"bbb"}})j");
            expect(eq(pr.at("base_sha"), std::string("bbb"))) << id;
            expect(eq(pr.at("head_repo"), std::string("fork/r"))) << id;
            expect(!pr.contains("maintainer_can_modify") || pr.at("maintainer_can_modify").is_null()) << id;
        }
        // gitlab: allow_collaboration is the flag; the source is a project id, not a name
        auto gl = make("gitlab");
        auto mr = parse(*gl, Op::pr_get, R"j({"iid":3,"sha":"hhh","diff_refs":{"base_sha":"bbb"},"allow_collaboration":true,"source_project_id":7})j");
        expect(eq(mr.at("base_sha"), std::string("bbb")));
        expect(eq(mr.at("maintainer_can_modify"), true));
        expect(!mr.contains("head_repo") || mr.at("head_repo").is_null()) << "a project id names no repository";
    };

    "update-branch and job-logs plan the documented routes: the head guard is the body's only member, a job is read by its own id (gitany#25 #3 #4)"_test = [] {
        auto gh = make("github");
        Vars n{{"owner", "o"}, {"repo", "r"}, {"number", "9"}};
        auto bare = plan(*gh, Op::pr_update_branch, n);
        expect(fatal(static_cast<bool>(bare)));
        expect(eq(bare->method, std::string("PUT")));
        expect(bare->url.ends_with("/repos/o/r/pulls/9/update-branch")) << bare->url;
        expect(eq(bare->body, std::string{})) << "no head named: no body";
        n["expect_head"] = "abc123";
        auto guarded = plan(*gh, Op::pr_update_branch, n);
        expect(fatal(static_cast<bool>(guarded)));
        expect(eq(guarded->body, std::string(R"({"expected_head_sha":"abc123"})")));
        auto logs = plan(*gh, Op::job_logs, Vars{{"owner", "o"}, {"repo", "r"}, {"id", "5151"}});
        expect(fatal(static_cast<bool>(logs)));
        expect(eq(logs->method, std::string("GET")));
        expect(logs->url.ends_with("/repos/o/r/actions/jobs/5151/logs")) << logs->url;
        // the others say why, in the platform's own words
        for (const std::string id : {"gitlab", "gitee", "gitcode"}) {
            auto b = make(id);
            expect(!b->row(Op::pr_update_branch)) << id;
            const auto [state, reason] = b->support_of(Op::pr_update_branch);
            expect(state != gitany::backend::Support::supported && !reason.empty()) << id;
        }
        expect(eq(make("gitlab")->support_of(Op::job_logs).first, gitany::backend::Support::planned)) << "its trace answered 401 to an anonymous probe";
        expect(eq(make("gitcode")->support_of(Op::job_logs).first, gitany::backend::Support::unsupported)) << "a POST query answering JSON";
    };

    "a github search hit names its repository from its web url: an issue or pull request hit has no `repository` object (gitany#25 #9)"_test = [] {
        auto gh  = make("github");
        auto hit = parse(*gh, Op::search_prs,
                         R"j({"total_count":1,"incomplete_results":false,"items":[{"id":6795212566,"title":"t","html_url":"https://github.com/Sunrisepeak/gitany/pull/24","repository_url":"https://api.github.com/repos/Sunrisepeak/gitany"}]})j").at(0);
        expect(eq(hit.at("repo"), std::string("Sunrisepeak/gitany")));
    };

    "an issue and a pull request carry their labels, their text and their head's commit, in each platform's measured shape"_test = [] {
        // GitHub, measured 2026-12-03: a label is an object with a name, the text is
        // `body`, a pull request's head commit is `head.sha`.
        auto gh = make("github");
        auto pr = parse(*gh, Op::pr_get,
                        R"j({"number":4,"title":"fix(search)","state":"open","labels":[{"name":"bug"},{"name":"cli"}],"body":"## What\n\n- a",
                            "head":{"ref":"fix/search-shape","sha":"90d63021804c"},"base":{"ref":"main"}})j");
        expect(pr.at("labels") == nlohmann::json::parse(R"(["bug","cli"])")) << "the labels' names, in the platform's order";
        expect(eq(pr.at("body"), std::string("## What\n\n- a"))) << "the text, as written";
        expect(eq(pr.at("head_sha"), std::string("90d63021804c")));
        auto issue = parse(*gh, Op::issue_get, R"({"number":3,"labels":[],"body":""})");
        expect(issue.at("labels") == nlohmann::json::parse("[]")) << "a stated empty list is an empty list";
        expect(eq(issue.at("body"), std::string(""))) << "a stated empty text is an empty text";
        expect(issue.at("head_sha").is_null()) << "an issue has no head commit, and still has the key";
        // GitCode, measured with a credential (src-openeuler/mcpp): a pull request's
        // label carries a title beside its name.
        auto gc  = make("gitcode");
        auto gpr = parse(*gc, Op::pr_get,
                         R"({"number":37,"state":"merged","labels":[{"id":1,"name":"kind/bug","title":"kind/bug","color":"#d73a4a"}],)"
                         R"("body":"\n构建日志：","head":{"ref":"fix","sha":"abc123"},"merged_at":"2026-12-02T10:00:00+08:00"})");
        expect(gpr.at("labels") == nlohmann::json::parse(R"(["kind/bug"])")) << "one name per label";
        expect(eq(gpr.at("body"), std::string("\n构建日志：")));
        expect(eq(gpr.at("head_sha"), std::string("abc123")));
        // Gitee, measured anonymously (mindspore/mindspore): GitHub's shape.
        auto ge   = make("gitee");
        auto gepr = parse(*ge, Op::pr_get, R"({"number":91608,"labels":[{"id":1,"name":"kind/feature","url":"u"}],"body":"Does x","head":{"ref":"dev","sha":"def456"}})");
        expect(gepr.at("labels") == nlohmann::json::parse(R"(["kind/feature"])"));
        expect(eq(gepr.at("body"), std::string("Does x")));
        expect(eq(gepr.at("head_sha"), std::string("def456")));
        // GitLab, measured anonymously (gitlab-org/gitlab): a label is the string
        // itself, the text is `description`, a merge request's head commit is `sha`.
        auto gl   = make("gitlab");
        auto glpr = parse(*gl, Op::pr_get, R"({"iid":7,"labels":["bug","cli"],"description":"Does x","sha":"0da9ee3a06"})");
        expect(glpr.at("labels") == nlohmann::json::parse(R"(["bug","cli"])"));
        expect(eq(glpr.at("body"), std::string("Does x")));
        expect(eq(glpr.at("head_sha"), std::string("0da9ee3a06")));
    };

    "gitlab rows render the v4 paths and bodies the reference states, with gitany's open mapped to opened"_test = [] {
        auto              gl = make("gitlab");
        const std::string o  = "https://gitlab.com/api/v4/";
        const std::string p  = "projects/o%2Fr/";
        expect(plan(*gl, Op::tags_list, repo_vars())->url == o + p + "repository/tags?per_page=10&page=1");
        expect(plan(*gl, Op::tag_create, {{"owner", "o"}, {"repo", "r"}, {"name", "v2"}, {"sha", std::string(40, 'b')}})->body ==
               std::string(R"({"tag_name":"v2","ref":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"})"));
        expect(plan(*gl, Op::branch_create, {{"owner", "o"}, {"repo", "r"}, {"name", "x"}, {"sha", "main"}})->body ==
               std::string(R"({"branch":"x","ref":"main"})"));
        expect(plan(*gl, Op::commits_list, {{"owner", "o"}, {"repo", "r"}, {"limit", "5"}, {"page", "1"}})->url ==
               o + p + "repository/commits?per_page=5&page=1") << "no --ref: the platform's default branch, and no ref_name in the query";
        expect(plan(*gl, Op::compare, {{"owner", "o"}, {"repo", "r"}, {"base", "main"}, {"head", "dev"}})->url ==
               o + p + "repository/compare?from=main&to=dev");
        expect(plan(*gl, Op::assets_list, {{"owner", "o"}, {"repo", "r"}, {"tag", "v1"}, {"limit", "10"}, {"page", "1"}})->url ==
               o + p + "releases/v1/assets/links?per_page=10&page=1");
        expect(plan(*gl, Op::asset_delete, {{"owner", "o"}, {"repo", "r"}, {"tag", "v1"}, {"asset_id", "42"}})->url ==
               o + p + "releases/v1/assets/links/42");
        expect(plan(*gl, Op::pr_list, {{"owner", "o"}, {"repo", "r"}, {"state", "open"}, {"limit", "10"}, {"page", "1"}})->url ==
               o + p + "merge_requests?per_page=10&page=1&state=opened");
        expect(plan(*gl, Op::pr_create, {{"owner", "o"}, {"repo", "r"}, {"head", "dev"}, {"base", "main"}, {"title", "t"}, {"body", "b"}})->body ==
               std::string(R"({"title":"t","source_branch":"dev","target_branch":"main","description":"b"})"));
        expect(plan(*gl, Op::pr_merge, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}})->method == "PUT");
        expect(plan(*gl, Op::pr_close, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}})->body == R"({"state_event":"close"})");
        expect(plan(*gl, Op::issue_list, {{"owner", "o"}, {"repo", "r"}, {"state", "all"}, {"limit", "10"}, {"page", "1"}})->url ==
               o + p + "issues?per_page=10&page=1&state=all");
        expect(plan(*gl, Op::issue_close, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}})->body == R"({"state_event":"close"})");
        expect(eq(row_of(*gl, Op::tags_list)->page, PageStyle::next_header));
    };

    "gitlab rows read tags, merge requests, a comparison and release links in the v4 shapes"_test = [] {
        auto gl   = make("gitlab");
        auto prs  = parse(*gl, Op::pr_list, R"([{"iid":12,"id":900,"title":"Add x","state":"opened","web_url":"u","source_branch":"dev","target_branch":"main","author":{"username":"ada"}},{"iid":11,"title":"Old","state":"merged","web_url":"u2"}])");
        expect(eq(prs.at(0).at("number"), std::string("12")));
        expect(eq(prs.at(0).at("state"), std::string("open")));
        expect(eq(prs.at(0).at("user"), std::string("ada")));
        expect(eq(prs.at(1).at("merged"), true));
        expect(eq(prs.at(1).at("state"), std::string("merged")));
        auto tags = parse(*gl, Op::tags_list, R"([{"name":"v1","target":"b","commit":{"id":"b"}},{"name":"v0","commit":{"id":"c"}}])");
        expect(eq(tags.at(0).at("sha"), std::string("b")));
        expect(eq(tags.at(1).at("sha"), std::string("c")));
        expect(tags.at(0).at("protected").is_null()) << "GitLab's tags state no protection, and the key stays";
        auto cmp = parse(*gl, Op::compare, R"({"commits":[{"id":"c","title":"second","author_name":"Ada","authored_date":"d","web_url":"u"}]})");
        expect(eq(cmp.at("commits").size(), std::size_t{1}));
        expect(eq(cmp.at("commits").at(0).at("sha"), std::string("c")));
        expect(cmp.at("ahead").is_null() && cmp.at("behind").is_null() && cmp.at("status").is_null()) << "GitLab states no ahead/behind";
        auto links = parse(*gl, Op::assets_list, R"([{"id":42,"name":"a.zip","url":"https://g/a.zip"}])");
        expect(eq(links.size(), std::size_t{1}));
        expect(eq(links.at(0).at("id"), std::string("42")));
        expect(links.at(0).at("size").is_null());
    };

    "gitlab second-tier rows render the documented paths"_test = [] {
        auto              gl = make("gitlab");
        const std::string o  = "https://gitlab.com/api/v4/";
        const std::string p  = "projects/o%2Fr";
        const Vars        n  = {{"owner", "o"}, {"repo", "r"}, {"number", "12"}};
        expect(plan(*gl, Op::repo_list, {{"limit", "10"}, {"page", "1"}})->url == o + "projects?membership=true&per_page=10&page=1");
        expect(plan(*gl, Op::repo_list, {{"owner", "grp"}, {"limit", "10"}, {"page", "1"}})->url == o + "groups/grp/projects?per_page=10&page=1");
        auto upd = plan(*gl, Op::repo_update, {{"owner", "o"}, {"repo", "r"}, {"description", "d"}, {"visibility", "private"}});
        expect(fatal(upd.has_value()));
        expect(eq(upd->method, std::string("PUT")));
        expect(eq(upd->url, o + p));
        expect(eq(upd->body, std::string(R"({"description":"d","visibility":"private"})")));
        expect(!plan(*gl, Op::repo_update, {{"owner", "o"}, {"repo", "r"}}));
        auto archive = plan(*gl, Op::repo_archive, {{"owner", "o"}, {"repo", "r"}});
        expect(fatal(archive.has_value()));
        expect(eq(archive->method, std::string("POST")));
        expect(eq(archive->url, o + p + "/archive"));
        expect(plan(*gl, Op::release_edit, {{"owner", "o"}, {"repo", "r"}, {"tag", "v1"}, {"title", "T"}, {"body", "B"}})->url == o + p + "/releases/v1");
        expect(plan(*gl, Op::release_edit, {{"owner", "o"}, {"repo", "r"}, {"tag", "v1"}, {"title", "T"}, {"body", "B"}})->body ==
               R"({"description":"B","name":"T"})");
        expect(plan(*gl, Op::pr_edit, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}, {"title", "T"}, {"body", "B"}})->body ==
               R"({"description":"B","title":"T"})");
        expect(plan(*gl, Op::pr_reopen, n)->body == R"({"state_event":"reopen"})");
        expect(plan(*gl, Op::pr_comments, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}, {"limit", "10"}, {"page", "1"}})->url ==
               o + p + "/merge_requests/12/notes?per_page=10&page=1");
        expect(plan(*gl, Op::pr_comment, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}, {"body", "hi"}})->url ==
               o + p + "/merge_requests/12/notes");
        expect(plan(*gl, Op::pr_labels, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}, {"labels", "bug,perf"}})->url ==
               o + p + "/merge_requests/12?add_labels=bug%2Cperf");
        expect(plan(*gl, Op::issue_edit, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}, {"title", "T"}, {"body", "B"}})->url == o + p + "/issues/7");
        expect(plan(*gl, Op::issue_reopen, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}})->body == R"({"state_event":"reopen"})");
        expect(plan(*gl, Op::issue_comments, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}, {"limit", "10"}, {"page", "1"}})->url ==
               o + p + "/issues/7/notes?per_page=10&page=1");
        expect(plan(*gl, Op::issue_comment, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}, {"body", "hi"}})->body == R"({"body":"hi"})");
        expect(plan(*gl, Op::labels_list, repo_vars())->url == o + p + "/labels?per_page=10&page=1");
        expect(plan(*gl, Op::label_create, {{"owner", "o"}, {"repo", "r"}, {"name", "bug"}, {"color", "#ff0000"}, {"description", "d"}})->body ==
               std::string(R"({"color":"#ff0000","description":"d","name":"bug"})"));
        expect(plan(*gl, Op::label_create, {{"owner", "o"}, {"repo", "r"}, {"name", "bug"}})->body == R"({"name":"bug"})") << "GitLab states the color as optional";
        expect(!plan(*gl, Op::label_create, {{"owner", "o"}, {"repo", "r"}}));
        expect(plan(*gl, Op::label_delete, {{"owner", "o"}, {"repo", "r"}, {"name", "3"}})->url == o + p + "/labels/3") << "by title or id, as the path spells it";
        expect(plan(*gl, Op::milestones_list, repo_vars())->url == o + p + "/milestones?per_page=10&page=1");
    };

    "gitlab rows read a project, a note, a label and a milestone in the documented shapes"_test = [] {
        auto gl   = make("gitlab");
        auto repo = parse(*gl, Op::repo_list, R"([{"id":1,"path":"r","namespace":{"full_path":"g"},"path_with_namespace":"g/r","visibility":"private","description":"d","web_url":"u","archived":true,"default_branch":"main"}])").at(0);
        expect(keys_are(repo, {"id", "name", "owner", "full_name", "visibility", "private", "description", "url", "archived", "default_branch"}));
        expect(eq(repo.at("owner"), std::string("g")));
        expect(eq(repo.at("visibility"), std::string("private")));
        expect(repo.at("private").is_null()) << "GitLab states visibility, not a private flag";
        expect(eq(repo.at("archived"), true));
        auto note = parse(*gl, Op::pr_comments, R"([{"id":5,"body":"hi","author":{"username":"ada"},"created_at":"2026-12-01 05:40:12.000+00:00"}])").at(0);
        expect(keys_are(note, {"id", "body", "user", "created_at", "url"}));
        expect(eq(note.at("created_at"), std::string("2026-12-01T05:40:12Z")));
        expect(note.at("url").is_null());
        auto label = parse(*gl, Op::labels_list, R"([{"id":1,"name":"bug","description":"d","color":"#000"}])").at(0);
        expect(keys_are(label, {"id", "name", "color", "description"}));
        auto milestone = parse(*gl, Op::milestones_list, R"([{"id":1,"iid":3,"title":"v1","state":"active","due_date":"2026-12-01"}])").at(0);
        expect(keys_are(milestone, {"id", "number", "title", "state", "due_on"}));
        expect(eq(milestone.at("number"), std::string("3")));
        expect(eq(milestone.at("state"), std::string("other"))) << "GitLab's active is outside the vocabulary";
        expect(eq(milestone.at("due_on"), std::string("2026-12-01T00:00:00Z")));
    };

    "gitee and gitcode rows plan the v5 shapes: tags by refs, branches by branch_name, attachments under the release"_test = [] {
        for (const auto& [id, origin, closed] : {std::tuple{"gitee", "https://gitee.com/api/v5/", "closed"},
                                                 std::tuple{"gitcode", "https://api.gitcode.com/api/v5/", "close"}}) {
            auto b = make(id);
            const std::string o = origin, c = closed;
            expect(plan(*b, Op::tag_create, {{"owner", "o"}, {"repo", "r"}, {"name", "v2"}, {"sha", std::string(40, 'b')}})->body ==
                   std::string(R"({"tag_name":"v2","refs":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb","message":"v2"})")) << id;
            expect(plan(*b, Op::tag_delete, {{"owner", "o"}, {"repo", "r"}, {"name", "v2"}})->url == o + "repos/o/r/tags/v2") << id;
            expect(plan(*b, Op::branch_create, {{"owner", "o"}, {"repo", "r"}, {"name", "x"}, {"sha", "main"}})->body ==
                   std::string(R"({"refs":"main","branch_name":"x"})")) << id;
            expect(plan(*b, Op::commits_list, {{"owner", "o"}, {"repo", "r"}, {"ref", "dev"}, {"limit", "5"}, {"page", "1"}})->url ==
                   o + "repos/o/r/commits?per_page=5&page=1&sha=dev") << id;
            expect(plan(*b, Op::pr_merge, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}})->method == "PUT") << id;
            expect(!row_of(*b, Op::pr_close)) << id << "nothing verified says a v5 pull request closes through the API";
            auto close = plan(*b, Op::issue_close, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}});
            expect(fatal(close.has_value())) << id;
            expect(eq(close->method, std::string("PATCH"))) << id;
            expect(eq(close->url, o + "repos/o/issues/7")) << id << "the reference puts the repository in the body";
            expect(eq(close->body, std::string(R"({"repo":"r","state":")" + c + R"("})"))) << id;
            auto refs = parse(*b, Op::branches_list, R"([{"name":"main","commit":{"sha":"b"},"protected":true}])");
            expect(eq(refs.at(0).at("sha"), std::string("b"))) << id;
            expect(eq(refs.at(0).at("protected"), true)) << id;
            auto prs = parse(*b, Op::pr_list, R"([{"number":12,"id":900,"title":"Add x","state":"open","html_url":"u","head":{"ref":"dev"},"base":{"ref":"main"},"user":{"login":"ada"}}])");
            expect(eq(prs.at(0).at("head"), std::string("dev"))) << id;
            expect(eq(prs.at(0).at("base"), std::string("main"))) << id;
            expect(eq(row_of(*b, Op::tags_list)->page, PageStyle::page_param)) << id;
        }
        auto gitee = make("gitee");
        expect(plan(*gitee, Op::asset_delete, {{"owner", "o"}, {"repo", "r"}, {"release_id", "77"}, {"asset_id", "42"}})->url ==
               std::string("https://gitee.com/api/v5/repos/o/r/releases/77/attach_files/42"));
        auto gitcode = make("gitcode");
        // the attachment's id, not its name (gitany#32: a name is a 400)
        expect(plan(*gitcode, Op::asset_delete, {{"owner", "o"}, {"repo", "r"}, {"tag", "v1"}, {"file", "a.tar.gz"}, {"asset_id", "404407"}})->url ==
               std::string("https://api.gitcode.com/api/v5/repos/o/r/releases/v1/attach_files/404407"));
    };

    "gitee and gitcode second-tier rows render the documented paths, and gitcode has no archive and no release reopen"_test = [] {
        const Vars n = {{"owner", "o"}, {"repo", "r"}, {"number", "12"}};
        for (const auto& [id, origin] : {std::tuple{"gitee", "https://gitee.com/api/v5/"}, std::tuple{"gitcode", "https://api.gitcode.com/api/v5/"}}) {
            auto b = make(id);
            const std::string o = origin;
            expect(plan(*b, Op::repo_list, {{"limit", "10"}, {"page", "1"}})->url == o + "user/repos?per_page=10&page=1") << id;
            expect(plan(*b, Op::repo_list, {{"owner", "octo"}, {"limit", "10"}, {"page", "1"}})->url == o + "orgs/octo/repos?per_page=10&page=1") << id;
            auto upd = plan(*b, Op::repo_update, {{"owner", "o"}, {"repo", "r"}, {"description", "d"}, {"visibility", "private"}});
            expect(fatal(upd.has_value())) << id;
            expect(eq(upd->method, std::string("PATCH"))) << id;
            expect(eq(upd->url, o + "repos/o/r")) << id;
            expect(eq(upd->body, std::string(R"({"description":"d","private":true})"))) << id;
            expect(!plan(*b, Op::repo_update, {{"owner", "o"}, {"repo", "r"}})) << id;
            expect(!row_of(*b, Op::repo_archive)) << id << "no published archive endpoint";
            expect(plan(*b, Op::pr_edit, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}, {"title", "T"}, {"body", "B"}})->body == R"({"body":"B","title":"T"})") << id;
            expect(plan(*b, Op::pr_comments, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}, {"limit", "10"}, {"page", "1"}})->url ==
                   o + "repos/o/r/pulls/12/comments?per_page=10&page=1") << id;
            expect(plan(*b, Op::pr_comment, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}, {"body", "hi"}})->body == R"({"body":"hi"})") << id;
            expect(plan(*b, Op::issue_comment, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}, {"body", "hi"}})->url == o + "repos/o/r/issues/7/comments") << id;
            expect(plan(*b, Op::issue_comments, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}, {"limit", "10"}, {"page", "1"}})->url ==
                   o + "repos/o/r/issues/7/comments?per_page=10&page=1") << id;
            expect(plan(*b, Op::label_delete, {{"owner", "o"}, {"repo", "r"}, {"name", "bug"}})->url == o + "repos/o/r/labels/bug") << id;
            expect(plan(*b, Op::label_create, {{"owner", "o"}, {"repo", "r"}, {"name", "bug"}, {"color", "#ff0000"}})->body ==
                   std::string(R"({"color":"#ff0000","name":"bug"})")) << id;
            expect(!plan(*b, Op::label_create, {{"owner", "o"}, {"repo", "r"}, {"name", "bug"}})) << id << "the reference requires a color";
            expect(plan(*b, Op::milestones_list, repo_vars())->url == o + "repos/o/r/milestones?per_page=10&page=1") << id;
        }
        auto gitee = make("gitee");
        expect(plan(*gitee, Op::release_edit, {{"owner", "o"}, {"repo", "r"}, {"id", "7"}, {"tag", "v1"}, {"title", "T"}, {"body", "B"}})->url ==
               "https://gitee.com/api/v5/repos/o/r/releases/7");
        expect(plan(*gitee, Op::release_edit, {{"owner", "o"}, {"repo", "r"}, {"id", "7"}, {"tag", "v1"}, {"title", "T"}, {"body", "B"}})->body ==
               R"({"body":"B","name":"T","tag_name":"v1"})") << "the reference requires tag_name beside the fields";
        expect(plan(*gitee, Op::pr_reopen, n)->body == R"({"state":"open"})") << "the swagger enumerates the pull request state closed | open";
        expect(plan(*gitee, Op::issue_edit, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}, {"title", "T"}, {"body", "B"}})->body ==
               R"({"body":"B","repo":"r","title":"T"})");
        expect(plan(*gitee, Op::issue_reopen, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}})->body == R"({"repo":"r","state":"open"})");
        expect(plan(*gitee, Op::labels_list, repo_vars())->url == "https://gitee.com/api/v5/repos/o/r/labels") << "the labels operation states no page";
        auto labels = plan(*gitee, Op::pr_labels, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}, {"labels", "bug,perf"}});
        expect(fatal(labels.has_value()));
        expect(eq(labels->url, std::string("https://gitee.com/api/v5/repos/o/r/pulls/12/labels")));
        expect(eq(labels->body, std::string(R"(["bug","perf"])")));
        auto gitcode = make("gitcode");
        expect(!row_of(*gitcode, Op::pr_reopen)) << "the reference states no pull request state vocabulary";
        expect(plan(*gitcode, Op::release_edit, {{"owner", "o"}, {"repo", "r"}, {"tag", "v1"}, {"title", "T"}, {"body", "B"}})->url ==
               "https://api.gitcode.com/api/v5/repos/o/r/releases/v1") << "gitcode names the release to update by tag";
        expect(plan(*gitcode, Op::pr_labels, {{"owner", "o"}, {"repo", "r"}, {"number", "12"}, {"labels", "bug,perf"}})->body == R"({"labels":"bug,perf"})");
        expect(plan(*gitcode, Op::issue_edit, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}, {"title", "T"}, {"body", "B"}})->url ==
               "https://api.gitcode.com/api/v5/repos/o/issues/7");
        expect(plan(*gitcode, Op::issue_reopen, {{"owner", "o"}, {"repo", "r"}, {"number", "7"}})->body == R"({"repo":"r","state":"reopen"})");
        expect(plan(*gitcode, Op::labels_list, repo_vars())->url == "https://api.gitcode.com/api/v5/repos/o/r/labels?per_page=10&page=1");
        // gitcode's API also takes default_branch, but `repo update` has no flag for it: a
        // body member no flag can feed is not stated (design §4.3: support is declared, never dead)
        expect(eq(static_cast<bool>(plan(*gitcode, Op::repo_update, {{"owner", "o"}, {"repo", "r"}, {"default_branch", "dev"}})), false));
    };

    "gitee and gitcode rows read a repository, a comment, a label, a milestone and a release in the v5 shapes"_test = [] {
        for (const std::string_view id : {"gitee", "gitcode"}) {
            auto b    = make(id);
            auto repo = parse(*b, Op::repo_list, R"([{"id":1,"name":"r","namespace":{"path":"o"},"full_name":"o/r","private":true,"description":"d","html_url":"u","default_branch":"main"}])").at(0);
            expect(keys_are(repo, {"id", "name", "owner", "full_name", "visibility", "private", "description", "url", "archived", "default_branch"})) << id;
            expect(eq(repo.at("owner"), std::string("o"))) << id;
            expect(eq(repo.at("private"), true)) << id;
            expect(repo.at("archived").is_null() && repo.at("visibility").is_null()) << id;
            auto note = parse(*b, Op::pr_comments, R"([{"id":5,"body":"hi","user":{"login":"ada"},"created_at":"2026-12-01T13:40:12+08:00"}])").at(0);
            expect(keys_are(note, {"id", "body", "user", "created_at", "url"})) << id;
            expect(eq(note.at("created_at"), std::string("2026-12-01T05:40:12Z"))) << id;
            auto label = parse(*b, Op::labels_list, R"([{"id":1,"name":"bug","color":"#fff"}])").at(0);
            expect(keys_are(label, {"id", "name", "color", "description"})) << id;
            expect(label.at("description").is_null()) << id;
            auto milestone = parse(*b, Op::milestones_list, R"([{"number":2,"title":"v1","state":"open","due_on":"2026-12-08"}])").at(0);
            expect(keys_are(milestone, {"id", "number", "title", "state", "due_on"})) << id;
            expect(milestone.at("id").is_null()) << id << "a v5 milestone is numbered, not id'd";
            expect(eq(milestone.at("number"), std::string("2"))) << id;
            auto rel = parse(*b, Op::releases_list, R"([{"id":7,"tag_name":"v1","name":"n","prerelease":true,"created_at":"2026-12-01T13:40:12+08:00","body":"b","assets":[]}])").at(0);
            expect(keys_are(rel, {"id", "tag", "name", "draft", "prerelease", "created_at", "published_at", "url", "body"})) << id;
            expect(eq(rel.at("prerelease"), true)) << id;
            expect(rel.at("draft").is_null() && rel.at("published_at").is_null()) << id;
            expect(eq(rel.at("created_at"), std::string("2026-12-01T05:40:12Z"))) << id;
        }
    };

    "a create or edit body carries the options that were given and nothing else: three commands"_test = [] {
        // an assembled body's members are in the JSON object's order (sorted): the platform reads them by name
        auto gh = make("github");
        const Vars given{{"owner", "o"}, {"repo", "r"}, {"tag", "v1"}, {"title", "Release One"}, {"body", "notes"}, {"draft", "true"}, {"prerelease", "true"}};
        auto rel = plan(*gh, Op::release_create, given);
        expect(fatal(rel.has_value())) << "the create plans";
        expect(eq(rel->body, std::string(R"({"body":"notes","draft":true,"name":"Release One","prerelease":true,"tag_name":"v1"})"))) << rel->body;
        // nothing given beyond the tag: nothing written beyond it — a flag passed false is written false
        auto bare = plan(*gh, Op::release_create, {{"owner", "o"}, {"repo", "r"}, {"tag", "v1"}, {"title", "v1"}});
        expect(eq(bare->body, std::string(R"({"name":"v1","tag_name":"v1"})"))) << bare->body;
        auto undraft = plan(*gh, Op::release_create, {{"owner", "o"}, {"repo", "r"}, {"tag", "v1"}, {"title", "v1"}, {"draft", "false"}});
        expect(eq(undraft->body, std::string(R"({"draft":false,"name":"v1","tag_name":"v1"})"))) << undraft->body;
        auto edit = plan(*gh, Op::release_edit, {{"owner", "o"}, {"repo", "r"}, {"id", "7"}, {"title", "T"}, {"prerelease", "true"}});
        expect(eq(edit->body, std::string(R"({"name":"T","prerelease":true})"))) << edit->body;
        expect(!plan(*gh, Op::release_edit, {{"owner", "o"}, {"repo", "r"}, {"id", "7"}})) << "an edit with nothing to change is refused, not sent";
        // `repo create foo --visibility private --description sec` planned `{"name":"foo","private":false}`: a public repository
        auto repo = plan(*gh, Op::repo_create, {{"owner", "o"}, {"name", "foo"}, {"visibility", "private"}, {"description", "sec"}});
        expect(fatal(repo.has_value())) << "the create plans";
        expect(eq(repo->url, std::string("https://api.github.com/orgs/o/repos")));
        expect(eq(repo->body, std::string(R"({"description":"sec","name":"foo","private":true})"))) << repo->body;
        auto gl = make("gitlab");
        auto glrel = plan(*gl, Op::release_create, {{"owner", "o"}, {"repo", "r"}, {"tag", "v1"}, {"body", "notes"}});
        expect(eq(glrel->body, std::string(R"({"description":"notes","tag_name":"v1"})"))) << glrel->body << "the body was the tag's own name";
        auto glvis = plan(*gl, Op::repo_create, {{"owner", "42"}, {"name", "proj"}, {"visibility", "public"}, {"description", "d"}});
        expect(fatal(glvis.has_value())) << "the create plans";
        expect(eq(glvis->body, std::string(R"({"description":"d","name":"proj","namespace_id":42,"path":"proj","visibility_level":20})")))
            << glvis->body << "gitany's word becomes the platform's level";
        for (const std::string_view id : {"gitee", "gitcode"}) {
            auto b = make(id);
            auto r = plan(*b, Op::release_create, {{"owner", "o"}, {"repo", "r"}, {"tag", "v1"}, {"title", "One"}, {"body", "notes"}, {"prerelease", "true"}});
            expect(fatal(r.has_value())) << id;
            expect(eq(r->body, std::string(R"({"body":"notes","name":"One","prerelease":true,"tag_name":"v1"})"))) << id << r->body;
        }
    };

    "commit list names no ref without --ref; repo create plans the account's namespace without --org; gitlab deletes a label by name"_test = [] {
        for (const std::string_view id : {"github", "gitee", "gitcode"}) {
            auto b = make(id);
            const std::string o = std::string(id == "github"   ? "https://api.github.com"
                                            : id == "gitee"    ? "https://gitee.com/api/v5"
                                                               : "https://api.gitcode.com/api/v5");
            expect(plan(*b, Op::commits_list, {{"owner", "o"}, {"repo", "r"}, {"limit", "5"}, {"page", "1"}})->url ==
                   o + "/repos/o/r/commits?per_page=5&page=1") << id << "no sha without --ref";
            expect(plan(*b, Op::commits_list, {{"owner", "o"}, {"repo", "r"}, {"ref", "dev"}, {"limit", "5"}, {"page", "1"}})->url ==
                   o + "/repos/o/r/commits?per_page=5&page=1&sha=dev") << id;
            // without --org the account's namespace; with it the organization's
            auto own = plan(*b, Op::repo_create, {{"name", "foo"}});
            expect(fatal(own.has_value())) << id << "the create plans";
            expect(eq(own->url, o + "/user/repos")) << id << own->url;
            auto org = plan(*b, Op::repo_create, {{"owner", "acme"}, {"name", "foo"}});
            expect(fatal(org.has_value())) << id;
            expect(eq(org->url, o + "/orgs/acme/repos")) << id << org->url;
        }
        auto gl = make("gitlab");
        auto own = plan(*gl, Op::repo_create, {{"name", "proj"}});
        expect(fatal(own.has_value()));
        expect(eq(own->url, std::string("https://gitlab.com/api/v4/projects")));
        expect(eq(own->body, std::string(R"({"name":"proj","path":"proj"})"))) << own->body << "no namespace_id: the account's namespace";
        expect(plan(*gl, Op::label_delete, {{"owner", "o"}, {"repo", "r"}, {"name", "bug"}})->url == "https://gitlab.com/api/v4/projects/o%2Fr/labels/bug")
            << "the label's title, which GitLab takes as well as an id";
    };

    "a list is what its row says: on every built-in, each row's page style or items pointer agrees with the catalog's shape"_test = [] {
        std::size_t rows = 0;
        for (const std::string_view id : {"github", "gitlab", "gitee", "gitcode"}) {
            auto b = make(id);
            expect(fatal(b != nullptr)) << id;
            for (const auto& row : b->ops()) {
                if (row.op == Op::none) continue;
                const gitany::schema::Verb* verb = nullptr;
                for (const auto& n : gitany::schema::catalog)
                    for (const auto& v : n.verbs)
                        if (v.op == row.op) verb = &v;
                if (verb == nullptr) continue; // a lookup a flow drives (the release under an asset): no shape of its own
                expect(eq(gitany::core::is_list(row), verb->shape.ends_with("[]"))) << std::format("{}: {} ({})", id, verb->shape, to_string(row.op));
                ++rows;
            }
        }
        expect(rows > 150) << rows << " rows checked";
    };
}};
