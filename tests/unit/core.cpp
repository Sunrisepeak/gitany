// core: the one pipeline over a fake transport — need → plan → send → parse →
// paginate — and the flows that compose rows (an ensure, a fetch-then-delete,
// an upload's two hops, a verification through a CDN hop). The cases state
// both what the platform answered and what gitany did with it.
import std;
import mcpplibs.mtest;

import nlohmann.json;
import gitany.auth;
import gitany.backend;
import gitany.core;
import gitany.net;
import gitany.output;
import gitany.sha256;

using namespace gitany::backend;
// A `<<` operand is evaluated before expect() sees the condition, so a message
// must not read `.error()` of a success: on a hardened libc++ (the openkal
// image) that is a trap, not a blank message.
template <class T, class E>
std::string why(const std::expected<T, E>& r) {
    return r ? std::string("<no error>") : r.error().message;
}

using namespace mcpplibs::mtest;

namespace {

// What the platform answers, in order; every request is kept.
struct Fake final : gitany::net::Transport {
    std::vector<Request>                               sent;
    std::vector<Result<HttpResponseLike>>        script;
    std::function<Result<HttpResponseLike>(const Request&)> on_send;

    Result<HttpResponseLike> send(const Request& r) override {
        sent.push_back(r);
        if (on_send) return on_send(r);
        if (script.empty()) return HttpResponseLike{200, "{}", true};
        auto out = script.front();
        script.erase(script.begin());
        return out;
    }
};

Result<HttpResponseLike> ok(std::string body, std::vector<std::pair<std::string, std::string>> headers = {}) {
    return HttpResponseLike{200, std::move(body), true, std::move(headers), 1};
}
// A non-2xx answer, classified the way the real transport classifies it.
Result<HttpResponseLike> fail(int status, std::string body, std::vector<std::pair<std::string, std::string>> headers = {}) {
    return std::unexpected(gitany::net::classify(Request{}, HttpResponseLike{status, std::move(body), true, std::move(headers), 0}));
}

const std::string token = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
gitany::auth::ResolvedToken tok() {
    gitany::auth::ResolvedToken t;
    t.header_name   = "Authorization";
    t.header_value  = "Bearer " + token;
    t.secret        = token;
    t.account       = "a";
    t.backend       = "gitcode";
    t.host          = "api.gitcode.com";
    t.allowed_hosts = {"api.gitcode.com", "api.github.com", "gitlab.com", "gitee.com"};
    return t;
}

void no_retries() {
    gitany::net::retry_policy() = gitany::net::RetryPolicy{};
    gitany::net::retry_policy().retries = 0;
}

Vars repo(std::initializer_list<std::pair<std::string, std::string>> extra = {}) {
    Vars v{{"owner", "o"}, {"repo", "r"}};
    for (const auto& [k, val] : extra) v[k] = val;
    return v;
}

const std::string two_tags = R"([{"name":"v1","commit":{"sha":"bb"}},{"name":"v0","commit":{"sha":"cc"}}])";

} // namespace

UTest core_suite{"core", [] {
    "a list verb renders its row, sends it with the credential, and maps the answer into the normalized object"_test = [] {
        no_retries();
        Fake t;
        t.script = {ok(two_tags)};
        auto b = gitany::backend::make("gitcode");
        auto r = gitany::core::run_op(t, *b, tok(), Op::tags_list, repo({{"limit", "30"}, {"page", "1"}}));
        expect(fatal(static_cast<bool>(r))) << why(r);
        expect(eq(t.sent.size(), std::size_t{1}));
        expect(eq(t.sent[0].method, std::string("GET")));
        expect(eq(t.sent[0].url, std::string("https://api.gitcode.com/api/v5/repos/o/r/tags?per_page=100&page=1"))) << "a page-param list reads the platform's maximum page";
        expect(eq(t.sent[0].headers.at("Authorization"), std::string("Bearer " + token)));
        expect(eq(r->count, 2L));
        expect(eq(r->data[0]["name"], std::string("v1")));
        expect(eq(r->data[0]["sha"], std::string("bb")));
        expect(eq(r->data[0]["protected"], nullptr)) << "the platform stated none: the key is present and null";
        expect(eq(r->http, 200));
    };

    "a verb the platform says is coming is refused as unsupported with planned set; one nobody declared names the platform"_test = [] {
        no_retries();
        Fake t;
        // a platform that declares compare planned and leaves milestone.list out
        struct Half : gitany::backend::Backend {
            std::string_view id() const override { return "half"; }
            gitany::backend::Capabilities caps() const override { return {}; }
            const std::string& base() const override { static const std::string b = "https://half.example"; return b; }
            gitany::backend::SupportDecl decls[1] = {{Op::compare, gitany::backend::Support::planned, "announced for the 1.23 release"}};
            std::span<const gitany::backend::SupportDecl> support() const override { return decls; }
        } half;
        auto r = gitany::core::run_op(t, half, tok(), Op::compare, repo({{"base", "a"}, {"head", "b"}}));
        expect(fatal(!r));
        expect(eq(r.error().code, ErrCode::Unsupported));
        expect(eq(r.error().planned, true));
        expect(r.error().message.find("half does not support commit.compare yet: announced for the 1.23 release") != std::string::npos) << r.error().message;
        expect(eq(gitany::core::exit_code(r.error()), 2));
        auto r2 = gitany::core::run_op(t, half, tok(), Op::milestones_list, repo({}));
        expect(fatal(!r2));
        expect(eq(r2.error().code, ErrCode::Unsupported));
        expect(r2.error().message.find("half neither serves nor declares milestone.list") != std::string::npos) << r2.error().message;
        expect(r2.error().remedy.find("gitany platforms show half") != std::string::npos) << r2.error().remedy;
        expect(eq(t.sent.size(), std::size_t{0})) << "nothing was sent for either";
    };

    "a verb the platform declares it does not serve is refused before any request, as unsupported, with the platform's fact"_test = [] {
        no_retries();
        Fake t;
        auto b = gitany::backend::make("gitcode");
        auto r = gitany::core::run_op(t, *b, tok(), Op::compare, repo({{"base", "a"}, {"head", "b"}}));
        expect(fatal(!r));
        expect(eq(r.error().code, ErrCode::Unsupported));
        expect(eq(r.error().planned, false));
        expect(r.error().message.find("gitcode does not support commit.compare: gitcode publishes no compare endpoint") != std::string::npos)
            << r.error().message;
        expect(r.error().remedy.find("another platform") != std::string::npos) << r.error().remedy;
        expect(eq(gitany::core::exit_code(r.error()), 2));
        expect(eq(t.sent.size(), std::size_t{0}));
    };

    "a 404 is not_found (exit 7), a 409 conflict (8), a 401 auth (3), a 429 rate limit (4) with Retry-After"_test = [] {
        no_retries();
        for (const auto& [status, code, exit] : std::array<std::tuple<int, ErrCode, int>, 4>{{{404, ErrCode::NotFound, 7}, {409, ErrCode::Conflict, 8}, {401, ErrCode::Auth, 3}, {429, ErrCode::RateLimit, 4}}}) {
            Fake t;
            t.script = {fail(status, R"({"message":"nope"})", {{"Retry-After", "7"}})};
            auto b = gitany::backend::make("gitcode");
            auto r = gitany::core::run_op(t, *b, tok(), Op::commit_get, repo({{"ref", "main"}}));
            expect(!r);
            expect(eq(r.error().code, code));
            expect(eq(r.error().http, status));
            expect(eq(gitany::core::exit_code(r.error()), exit));
            if (status == 429) expect(eq(r.error().retry_after.count(), 7L));
        }
    };

    "a 403 with X-RateLimit-Remaining: 0 is a rate limit; another 403 is a permission problem"_test = [] {
        no_retries();
        {
            Fake t;
            t.script = {fail(403, "{}", {{"X-RateLimit-Remaining", "0"}})};
            auto b = gitany::backend::make("github");
            auto r = gitany::core::run_op(t, *b, tok(), Op::releases_list, repo());
            expect(!r);
            expect(eq(r.error().code, ErrCode::RateLimit));
            expect(r.error().rate_limited);
        }
        {
            Fake t;
            t.script = {fail(403, "{}")};
            auto b = gitany::backend::make("github");
            auto r = gitany::core::run_op(t, *b, tok(), Op::releases_list, repo());
            expect(!r);
            expect(eq(r.error().code, ErrCode::Remote));
            expect(!r.error().rate_limited);
        }
    };

    "a non-idempotent request that fails in transport is uncertain: it may have been applied"_test = [] {
        no_retries();
        Fake t;
        t.script = {fail(0, "")};
        auto b = gitany::backend::make("gitcode");
        auto r = gitany::core::run_op(t, *b, tok(), Op::pr_create, repo({{"title", "t"}, {"head", "h"}, {"base", "b"}, {"body", ""}}));
        expect(!r);
        expect(r.error().uncertain);
        Fake t2;
        t2.script = {fail(0, "")};
        auto r2 = gitany::core::run_op(t2, *b, tok(), Op::tags_list, repo({{"limit", "5"}, {"page", "1"}}));
        expect(!r2);
        expect(!r2.error().uncertain) << "a GET that failed was not applied";
    };

    "an idempotent request is retried on 503 with the thread's policy; a POST is not"_test = [] {
        gitany::net::retry_policy() = gitany::net::RetryPolicy{};
        gitany::net::retry_policy().retries  = 2;
        gitany::net::retry_policy().backoff  = std::chrono::milliseconds{1};
        int seen = 0;
        Fake t;
        t.on_send = [&](const Request&) { return ++seen == 1 ? fail(503, "{}") : ok(two_tags); };
        auto b = gitany::backend::make("gitcode");
        auto r = gitany::core::run_op(t, *b, tok(), Op::tags_list, repo({{"limit", "5"}, {"page", "1"}}));
        expect(static_cast<bool>(r));
        expect(eq(seen, 2));
        no_retries();
        int posts = 0;
        Fake t2;
        t2.on_send = [&](const Request&) { ++posts; return fail(503, "{}"); };
        auto r2 = gitany::core::run_op(t2, *b, tok(), Op::issue_create, repo({{"title", "t"}, {"body", ""}}));
        expect(!r2);
        expect(eq(posts, 1)) << "a POST is never repeated by the retry policy";
    };

    "the credential never reaches a host the account does not allow"_test = [] {
        no_retries();
        Fake t;
        auto t2 = tok();
        t2.allowed_hosts = {"api.gitcode.com"};
        auto b = gitany::backend::make("github");
        auto r = gitany::core::run_op(t, *b, t2, Op::releases_list, repo());
        expect(!r);
        expect(eq(r.error().code, ErrCode::Usage));
        expect(eq(t.sent.size(), std::size_t{0}));
    };

    "a body carrying the token's value is refused before it is sent"_test = [] {
        no_retries();
        Fake t;
        auto b = gitany::backend::make("gitcode");
        auto r = gitany::core::run_op(t, *b, tok(), Op::issue_create, repo({{"title", "paste " + token + " here"}, {"body", ""}}));
        expect(!r);
        expect(eq(r.error().code, ErrCode::Usage));
        expect(eq(t.sent.size(), std::size_t{0}));
    };

    "a truncated body is never parsed"_test = [] {
        no_retries();
        Fake t;
        t.script = {HttpResponseLike{200, two_tags.substr(0, 10), false}};
        auto b = gitany::backend::make("gitcode");
        auto r = gitany::core::run_op(t, *b, tok(), Op::tags_list, repo({{"limit", "5"}, {"page", "1"}}));
        expect(!r);
        expect(eq(r.error().message, std::string("truncated response")));
    };

    "a Link-header list follows rel=next until the limit, and says whether more remain"_test = [] {
        no_retries();
        Fake t;
        t.on_send = [&](const Request& r) {
            const bool second = r.url.find("&page=2") != std::string::npos;
            return ok(second ? R"([{"name":"v2","commit":{"sha":"dd"}}])" : two_tags,
                      second ? std::vector<std::pair<std::string, std::string>>{} : std::vector<std::pair<std::string, std::string>>{{"Link", R"(<https://api.github.com/repos/o/r/tags?per_page=2&page=2>; rel="next")"}});
        };
        auto b = gitany::backend::make("github");
        gitany::core::Page page{0, 1, 10};
        auto r = gitany::core::run_op(t, *b, tok(), Op::tags_list, repo(), page);
        expect(fatal(static_cast<bool>(r))) << why(r);
        expect(eq(t.sent.size(), std::size_t{2}));
        expect(eq(t.sent[1].url, std::string("https://api.github.com/repos/o/r/tags?per_page=2&page=2")));
        expect(eq(r->count, 3L));
        expect(!r->has_more) << "the second page had no next";
        Fake t2;
        t2.on_send = t.on_send;
        gitany::core::Page small{2, 1, 10};
        auto r2 = gitany::core::run_op(t2, *b, tok(), Op::tags_list, repo(), small);
        expect(static_cast<bool>(r2));
        expect(eq(t2.sent.size(), std::size_t{1})) << "the limit was reached on the first page";
        expect(r2->has_more) << "and the platform said there is more";
        expect(eq(r2->count, 2L));
    };

    "a page-param list reads fixed 100-sized pages and stops on a short page; the limit trims locally"_test = [] {
        no_retries();
        Fake t;
        t.on_send = [&](const Request&) { return ok(two_tags); };
        auto b = gitany::backend::make("gitcode");
        auto r = gitany::core::run_op(t, *b, tok(), Op::tags_list, repo(), gitany::core::Page{1, 1, 10});
        expect(static_cast<bool>(r));
        expect(eq(t.sent.size(), std::size_t{1})) << "two items of a 100-sized page: the last page";
        expect(t.sent[0].url.ends_with("tags?per_page=100&page=1"));
        expect(eq(r->count, 1L)) << "trimmed to the limit";
        expect(!r->has_more);
    };

    "X-Next-Page drives a next-header list"_test = [] {
        no_retries();
        Fake t;
        t.on_send = [&](const Request& r) {
            const bool second = r.url.find("&page=2") != std::string::npos;
            return ok(second ? R"([{"tag_name":"b"}])" : R"([{"tag_name":"a"}])",
                      {{"X-Next-Page", second ? "" : "2"}, {"X-Total-Pages", "2"}, {"X-Page", second ? "2" : "1"}});
        };
        auto b = gitany::backend::make("gitlab");
        auto r = gitany::core::run_op(t, *b, tok(), Op::releases_list, repo(), gitany::core::Page{0, 1, 10});
        expect(fatal(static_cast<bool>(r))) << why(r);
        expect(eq(r->count, 2L));
        expect(eq(t.sent.size(), std::size_t{2}));
        expect(t.sent[0].url.find("projects/o%2Fr/releases?per_page=100") != std::string::npos) << t.sent[0].url;
    };

    "github's issues feed drops the items that are pull requests"_test = [] {
        no_retries();
        Fake t;
        t.script = {ok(R"([{"number":12,"title":"pr","pull_request":{"url":"u"}},{"number":7,"title":"issue","state":"open"}])")};
        auto b = gitany::backend::make("github");
        auto r = gitany::core::run_op(t, *b, tok(), Op::issue_list, repo({{"state", "open"}}));
        expect(fatal(static_cast<bool>(r))) << why(r);
        expect(eq(r->count, 1L));
        expect(eq(r->data[0]["number"], std::string("7"))) << "a number is a string: 64-bit ids never lose digits";
        expect(eq(r->data[0]["state"], std::string("open")));
        expect(t.sent[0].url.find("state=open") != std::string::npos);
    };

    "dates become UTC RFC 3339 and state words become open | closed | merged"_test = [] {
        no_retries();
        Fake t;
        t.script = {ok(R"([{"iid":5,"title":"MR","state":"opened","author":{"username":"ada"},"source_branch":"dev","target_branch":"main","created_at":"2026-12-01T05:40:12.000Z"}])")};
        auto b = gitany::backend::make("gitlab");
        auto r = gitany::core::run_op(t, *b, tok(), Op::pr_list, repo({{"state", "open"}}));
        expect(fatal(static_cast<bool>(r))) << why(r);
        expect(eq(r->data[0]["state"], std::string("open")));
        expect(eq(r->data[0]["number"], std::string("5")));
        expect(eq(r->data[0]["user"], std::string("ada")));
        expect(eq(r->data[0]["created_at"], std::string("2026-12-01T05:40:12Z")));
        expect(eq(r->data[0]["head"], std::string("dev")));
        Fake t2;
        t2.script = {ok(R"({"number":11,"state":"closed","merged_at":"2026-11-01T00:00:00Z"})")};
        auto b2 = gitany::backend::make("github");
        auto r2 = gitany::core::run_op(t2, *b2, tok(), Op::pr_get, repo({{"number", "11"}}));
        expect(fatal(static_cast<bool>(r2))) << why(r2);
        expect(eq(r2->data["state"], std::string("merged"))) << "merged_at makes the state merged";
        expect(eq(r2->data["merged"], true));
    };

    "--dry-run answers the requests with header names and body sizes, and sends nothing"_test = [] {
        no_retries();
        Fake t;
        auto b = gitany::backend::make("gitcode");
        auto r = gitany::core::run_op(t, *b, tok(), Op::pr_create, repo({{"title", "Add \"x\""}, {"head", "feat"}, {"base", "main"}, {"body", ""}}), {}, true);
        expect(static_cast<bool>(r));
        expect(eq(t.sent.size(), std::size_t{0}));
        expect(r->data.is_array());
        expect(eq(r->data[0]["method"], std::string("POST")));
        expect(eq(r->data[0]["url"], std::string("https://api.gitcode.com/api/v5/repos/o/r/pulls")));
        expect(eq(r->data[0]["header_names"], nlohmann::json({"Accept", "Content-Type", "Authorization"})));
        expect(r->data.dump().find(token) == std::string::npos);
        expect(eq(r->data[0]["body_bytes"], static_cast<long>(std::string(R"({"title":"Add \"x\"","head":"feat","base":"main","body":""})").size())));
    };

    "release create is ensured: a found release is reported, never recreated"_test = [] {
        no_retries();
        Fake t;
        t.script = {ok(R"({"tag_name":"v1","id":"77","name":"v1"})")};
        auto b = gitany::backend::make("gitcode");
        auto r = gitany::core::release_create(t, *b, tok(), "o", "r", "v1", {});
        expect(static_cast<bool>(r));
        expect(eq(t.sent.size(), std::size_t{1})) << "only the read";
        expect(eq(r->data["action"], std::string("found")));
        expect(eq(r->data["id"], std::string("77")));
        Fake t2;
        t2.script = {fail(404, R"({"message":"Not Found Release"})"), ok("[]"), ok(R"({"tag_name":"v2","id":"78","name":"v2","body":""})")};
        auto r2 = gitany::core::release_create(t2, *b, tok(), "o", "r", "v2", {{"title", "One"}, {"body", "the notes"}});
        expect(static_cast<bool>(r2));
        expect(eq(t2.sent.size(), std::size_t{3}));
        expect(eq(t2.sent[2].method, std::string("POST")));
        // what the user asked the release to be reaches the platform (it was dropped on the way)
        expect(eq(t2.sent[2].body, std::string(R"({"body":"the notes","name":"One","tag_name":"v2"})"))) << t2.sent[2].body;
        expect(eq(r2->data["action"], std::string("created")));
    };

    "release delete reads first and deletes by the id it read; a missing one is not_found"_test = [] {
        no_retries();
        Fake t;
        t.script = {ok(R"({"tag_name":"v1","id":"77"})")};
        auto b = gitany::backend::make("github");
        auto r = gitany::core::release_delete(t, *b, tok(), "o", "r", "v1");
        expect(static_cast<bool>(r));
        expect(eq(t.sent.size(), std::size_t{2}));
        expect(eq(t.sent[1].url, std::string("https://api.github.com/repos/o/r/releases/77")));
        expect(eq(t.sent[1].method, std::string("DELETE")));
        Fake t2;
        t2.script = {fail(404, "{}"), ok("[]")};
        auto r2 = gitany::core::release_delete(t2, *b, tok(), "o", "r", "nope");
        expect(!r2);
        expect(eq(r2.error().code, ErrCode::NotFound));
        expect(eq(t2.sent.size(), std::size_t{2})) << "the tag read and the fallback list; nothing was deleted";
        auto gc = gitany::backend::make("gitcode");
        auto r3 = gitany::core::release_delete(t, *gc, tok(), "o", "r", "v1");
        expect(!r3);
        expect(eq(r3.error().code, ErrCode::Unsupported)) << "gitcode publishes no release delete: refused with the fact";
    };

    "a tag is created at a resolved commit: a branch name is looked up first"_test = [] {
        no_retries();
        Fake t;
        t.script = {ok(R"({"sha":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb","commit":{"message":"m"}})"), ok(R"({"name":"v9","commit":{"sha":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"}})")};
        auto b = gitany::backend::make("gitcode");
        auto r = gitany::core::ref_create(t, *b, tok(), "o", "r", "v9", "main", true);
        expect(static_cast<bool>(r));
        expect(eq(t.sent.size(), std::size_t{2}));
        expect(eq(t.sent[0].url, std::string("https://api.gitcode.com/api/v5/repos/o/r/commits/main")));
        expect(eq(t.sent[1].url, std::string("https://api.gitcode.com/api/v5/repos/o/r/tags")));
        expect(eq(r->data["sha"], std::string("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb")));
        expect(eq(r->data["action"], std::string("created")));
        Fake t2;
        auto r2 = gitany::core::ref_create(t2, *b, tok(), "o", "r", "v9", "cccccccccccccccccccccccccccccccccccccccc", false);
        expect(static_cast<bool>(r2));
        expect(eq(t2.sent.size(), std::size_t{1})) << "a commit id needs no lookup";
    };

    "asset delete lists, finds by name, then deletes with the ids the row names"_test = [] {
        no_retries();
        Fake t;
        t.script = {ok(R"({"tag_name":"v1","id":"77","assets":[{"id":"9","name":"a.tar.gz"}]})"), ok(R"({"tag_name":"v1","id":"77"})"), HttpResponseLike{204, "", true}};
        auto b = gitany::backend::make("github");
        auto r = gitany::core::asset_delete(t, *b, tok(), "o", "r", "v1", "a.tar.gz");
        expect(static_cast<bool>(r));
        expect(eq(t.sent.back().url, std::string("https://api.github.com/repos/o/r/releases/assets/9")));
        Fake t2;
        t2.script = {ok(R"({"tag_name":"v1","id":"77","assets":[{"id":"9","name":"a.tar.gz"}]})")};
        auto r2 = gitany::core::asset_delete(t2, *b, tok(), "o", "r", "v1", "nope.bin");
        expect(!r2);
        expect(eq(r2.error().code, ErrCode::NotFound));
        Fake t3;
        t3.script = {ok(R"({"tag_name":"v1","id":"77","assets":[{"id":"9","name":"a.tar.gz"}]})"), ok(R"({"tag_name":"v1","id":"77"})"), HttpResponseLike{204, "", true}};
        auto gc = gitany::backend::make("gitee");
        auto r3 = gitany::core::asset_delete(t3, *gc, tok(), "o", "r", "v1", "a.tar.gz");
        expect(static_cast<bool>(r3));
        expect(eq(t3.sent.back().url, std::string("https://gitee.com/api/v5/repos/o/r/releases/77/attach_files/9"))) << t3.sent.back().url;
        // gitcode (gitany#32): the attachment's id the list states, not its name (a name is a 400);
        // the rehearsal says the id in place, since nothing was read
        Fake t4;
        t4.script = {ok(R"({"tag_name":"v1","assets":[{"name":"v1.zip","type":"source"},{"id":404407,"name":"a.zip","type":"attach"}]})"),
                     ok(R"({"tag_name":"v1"})"), HttpResponseLike{204, "", true}};
        auto code = gitany::backend::make("gitcode");
        auto r4   = gitany::core::asset_delete(t4, *code, tok(), "o", "r", "v1", "a.zip");
        expect(fatal(static_cast<bool>(r4))) << why(r4);
        expect(eq(t4.sent.back().url, std::string("https://api.gitcode.com/api/v5/repos/o/r/releases/v1/attach_files/404407"))) << t4.sent.back().url;
        Fake t5;
        auto dry = gitany::core::asset_delete(t5, *code, tok(), "o", "r", "v1", "a.zip", true);
        expect(fatal(static_cast<bool>(dry))) << why(dry);
        expect(eq(t5.sent.size(), std::size_t{0})) << "a rehearsal sends nothing";
        expect(eq(dry->requests.back().url.ends_with("/attach_files/a.zip"), false)) << dry->requests.back().url;
        expect(eq(dry->requests.back().url.find("the%20id%20the%20list%20states%20for%20a.zip") != std::string::npos, true)) << dry->requests.back().url;
    };

    "upload asks where the bytes go, then PUTs them there without the credential"_test = [] {
        no_retries();
        Fake t;
        t.script = {ok(R"({"tag_name":"v1","id":"77","assets":[]})"),
                    ok(R"({"url":"https://obs.example.com/put/a.tar.gz?Signature=abc","headers":{"x-obs-acl":"public-read"}})"), ok(""),
                    ok(R"({"tag_name":"v1","id":"77","assets":[{"name":"a.tar.gz","browser_download_url":"https://dl.example.com/a.tar.gz"}]})")};
        auto b = gitany::backend::make("gitcode");
        std::filesystem::path dir  = std::filesystem::temp_directory_path() / "gitany-core-upload-test";
        std::filesystem::create_directories(dir);
        std::filesystem::path file = dir / "a.tar.gz"; // the asset's name is the file's
        { std::ofstream out(file, std::ios::binary); out << "the bytes"; }
        auto up = gitany::core::asset_upload(t, *b, tok(), "o", "r", "v1", file);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        expect(fatal(static_cast<bool>(up))) << why(up);
        expect(eq(t.sent.size(), std::size_t{4}));
        expect(eq(t.sent[2].url, std::string("https://obs.example.com/put/a.tar.gz?Signature=abc")));
        expect(!t.sent[2].headers.count("Authorization")) << "the pre-signed hop carries no credential";
        expect(eq(t.sent[2].headers.at("x-obs-acl"), std::string("public-read")));
        expect(eq(t.sent[2].body, std::string("the bytes")));
        expect(eq(up->url, std::string("https://dl.example.com/a.tar.gz")));
    };

    "the bytes carry the type the answer names: a pre-signed url is signed with it (GitCode, a .zip)"_test = [] {
        no_retries();
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / "gitany-core-upload-type-test";
        fs::create_directories(dir);
        const fs::path file = dir / "a.zip";
        { std::ofstream out(file, std::ios::binary); out << "the bytes"; }
        auto b = gitany::backend::make("gitcode");
        Fake t;
        t.script = {ok(R"({"tag_name":"v1","id":"77","assets":[]})"),
                    ok(R"({"url":"https://obs.example.com/put/a.zip?Signature=abc","headers":{"Content-Type":"application/zip","x-obs-acl":"public-read"}})"),
                    ok(""), ok(R"({"tag_name":"v1","id":"77","assets":[]})")};
        auto up = gitany::core::asset_upload(t, *b, tok(), "o", "r", "v1", file);
        std::error_code ec;
        fs::remove_all(dir, ec);
        expect(fatal(static_cast<bool>(up))) << why(up);
        expect(fatal(eq(t.sent.size(), std::size_t{4})));
        const auto& put = t.sent[2].headers;
        expect(eq(put.at("Content-Type"), std::string("application/zip"))) << "the type the url was signed with, not the step's default";
        std::size_t types = 0;
        for (const auto& [name, value] : put)
            if (std::ranges::equal(name, std::string_view("content-type"), [](unsigned char a, unsigned char c) { return std::tolower(a) == c; })) ++types;
        expect(eq(types, std::size_t{1})) << "one content type";
    };

    "headers an answer names are taken by name through a filter; an Authorization among them refuses the step"_test = [] {
        no_retries();
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / "gitany-core-upload-test";
        fs::create_directories(dir);
        const fs::path file = dir / "a.tar.gz";
        { std::ofstream out(file, std::ios::binary); out << "the bytes"; }
        auto b = gitany::backend::make("gitcode");
        // droppable names go, the rest stay (case-insensitively): the framing is
        // the request's own, a name that is not a header name is not a header
        {
            Fake t;
            t.script = {ok(R"({"tag_name":"v1","id":"77","assets":[]})"),
                        ok(R"({"url":"https://obs.example.com/put","headers":{"x-obs-acl":"public-read","Host":"evil.example","content-length":"1","Transfer-Encoding":"chunked","Connection":"close","Cookie":"a=b","Bad Name":"v","X-Ok":"1"}})"),
                        ok(""), ok(R"({"tag_name":"v1","id":"77","assets":[]})")};
            auto up = gitany::core::asset_upload(t, *b, tok(), "o", "r", "v1", file);
            expect(fatal(static_cast<bool>(up))) << why(up);
            expect(fatal(eq(t.sent.size(), std::size_t{4})));
            const auto& put = t.sent[2].headers;
            expect(eq(put.at("x-obs-acl"), std::string("public-read")));
            expect(eq(put.at("X-Ok"), std::string("1")));
            for (const std::string name : {"host", "content-length", "transfer-encoding", "connection", "cookie", "Bad Name"})
                expect(eq(put.count(name), std::size_t{0})) << name;
            expect(eq(put.size(), std::size_t{3})) << "the two the answer named and the content type; the framing is the request's own";
        }
        {
            // a platform answer that names the credential header is hostile: the step is refused, nothing is sent
            Fake t;
            t.script = {ok(R"({"tag_name":"v1","id":"77","assets":[]})"),
                        ok(R"({"url":"https://obs.example.com/put","headers":{"Authorization":"Bearer someone-elses"}})")};
            auto up = gitany::core::asset_upload(t, *b, tok(), "o", "r", "v1", file);
            expect(fatal(!up)) << "the step is refused";
            expect(eq(up.error().code, ErrCode::Remote)) << up.error().message;
            expect(up.error().message.find("Authorization") != std::string::npos) << up.error().message;
            expect(eq(t.sent.size(), std::size_t{2})) << "the list and the prepare; nothing was put";
        }
        {
            // a line break in an answer-named header's value would start a header of
            // the answer's choosing on the credential-free hop
            Fake t;
            t.script = {ok(R"({"tag_name":"v1","id":"77","assets":[]})"),
                        ok(R"({"url":"https://obs.example.com/put","headers":{"X-Ok":"1\r\nAuthorization: Bearer x"}})")};
            auto up = gitany::core::asset_upload(t, *b, tok(), "o", "r", "v1", file);
            expect(fatal(!up)) << "the step is refused";
            expect(up.error().message.find("line break") != std::string::npos) << up.error().message;
            expect(eq(t.sent.size(), std::size_t{2})) << "the list and the prepare; nothing was put";
        }
        // an asset past what a send can hold (256 MiB, the cap of 2026.12.3) goes up from
        // the file: the put names the file and carries none of its bytes in memory
        {
            struct Streaming final : gitany::net::Transport {
                Fake inner;
                bool streams_body_file() const override { return true; }
                Result<HttpResponseLike> send(const Request& r) override { return inner.send(r); }
            } t;
            const fs::path big = dir / "big.bin";
            { std::ofstream out(big, std::ios::binary); }
            std::error_code ec;
            fs::resize_file(big, static_cast<std::uintmax_t>(gitany::net::max_body_bytes) + 1, ec);
            if (ec) skip("this volume cannot make a sparse file that large");
            t.inner.script = {ok(R"({"tag_name":"v1","id":"77","assets":[]})"), ok(R"({"url":"https://obs.example.com/put","headers":{}})"), ok("")};
            auto up = gitany::core::asset_upload(t, *b, tok(), "o", "r", "v1", big);
            expect(fatal(up.has_value())) << (up ? std::string() : up.error().message);
            expect(eq(up->bytes, static_cast<std::uint64_t>(gitany::net::max_body_bytes) + 1));
            expect(fatal(t.inner.sent.size() >= std::size_t{3}));
            expect(eq(t.inner.sent[2].body_file, big.string())) << "the bytes come from the file";
            expect(eq(t.inner.sent[2].body.size(), std::size_t{0})) << "and none of them sit in the request";
            fs::remove(big, ec);
        }
        std::error_code ec;
        fs::remove_all(dir, ec);
    };

    "gitlab's upload makes the file a release asset: the bytes to the uploads endpoint, then a link whose url is the upload's path behind the origin"_test = [] {
        no_retries();
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / "gitany-core-upload-test";
        fs::create_directories(dir);
        const fs::path file = dir / "a.tar.gz";
        { std::ofstream out(file, std::ios::binary); out << "the bytes"; }
        auto t = gitany::auth::ResolvedToken{};
        t.header_name  = "PRIVATE-TOKEN";
        t.header_value = token;
        t.secret       = token;
        t.allowed_hosts = {"gitlab.com"};
        Fake fake;
        fake.script = {ok("[]"),
                       ok(R"({"id":7,"url":"/uploads/3f2a91c0/a.tar.gz","full_path":"/-/project/5/uploads/3f2a91c0/a.tar.gz"})"),
                       ok(R"({"id":3,"name":"a.tar.gz","url":"https://gitlab.com/-/project/5/uploads/3f2a91c0/a.tar.gz"})"),
                       ok(R"([{"id":3,"name":"a.tar.gz","url":"https://gitlab.com/-/project/5/uploads/3f2a91c0/a.tar.gz"}])")};
        auto b  = gitany::backend::make("gitlab");
        auto up = gitany::core::asset_upload(fake, *b, t, "o", "r", "v1", file);
        std::error_code ec;
        fs::remove_all(dir, ec);
        expect(fatal(static_cast<bool>(up))) << why(up);
        expect(eq(fake.sent.size(), std::size_t{4})) << "the list, the bytes, the link, the read-back";
        expect(eq(fake.sent[1].url, std::string("https://gitlab.com/api/v4/projects/o%2Fr/uploads")));
        expect(eq(fake.sent[2].url, std::string("https://gitlab.com/api/v4/projects/o%2Fr/releases/v1/assets/links")));
        expect(eq(fake.sent[2].headers.at("PRIVATE-TOKEN"), token)) << "the link is made with the credential";
        expect(eq(fake.sent[2].body, std::string(R"({"name":"a.tar.gz","url":"https://gitlab.com/-/project/5/uploads/3f2a91c0/a.tar.gz"})"))) << fake.sent[2].body;
        expect(eq(up->url, std::string("https://gitlab.com/-/project/5/uploads/3f2a91c0/a.tar.gz"))) << "the link's answer names the asset";
    };

    "the link's url is the origin and the answer's path inside one JSON string, whatever the path holds"_test = [] {
        no_retries();
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / "gitany-core-upload-poison-test";
        fs::create_directories(dir);
        const fs::path file = dir / "a.tar.gz";
        { std::ofstream out(file, std::ios::binary); out << "the bytes"; }
        auto t = gitany::auth::ResolvedToken{};
        t.header_name  = "PRIVATE-TOKEN";
        t.header_value = token;
        t.secret       = token;
        t.allowed_hosts = {"gitlab.com"};
        Fake fake;
        // the answer's path closes the string and opens a member: raw, it would have made the body the answer's
        fake.script = {ok("[]"),
                       ok(R"({"url":"/uploads/x","full_path":"/-/project/5/uploads/x\",\"admin\":\"1","path":""})"),
                       ok(R"({"id":3,"name":"a.tar.gz","url":"https://gitlab.com/x"})"),
                       ok(R"([{"id":3,"name":"a.tar.gz","url":"https://gitlab.com/x"}])")};
        auto b  = gitany::backend::make("gitlab");
        auto up = gitany::core::asset_upload(fake, *b, t, "o", "r", "v1", file);
        std::error_code ec;
        fs::remove_all(dir, ec);
        expect(fatal(static_cast<bool>(up))) << why(up);
        expect(fatal(eq(fake.sent.size(), std::size_t{4}))) << "list, bytes, link, read-back";
        const auto link = nlohmann::json::parse(fake.sent[2].body);
        expect(eq(link.at("url").get<std::string>(), std::string(R"j(https://gitlab.com/-/project/5/uploads/x","admin":"1)j"))) << fake.sent[1].body;
        expect(eq(link.size(), std::size_t{2})) << fake.sent[1].body << ": the answer opened no member";
    };

    "verify downloads through the CDN hop without a credential and compares the digest"_test = [] {
        no_retries();
        Fake t;
        t.on_send = [&](const Request& r) {
            if (r.url.starts_with("https://dl.example.com/")) return ok(std::string("the asset's bytes, as the release publishes them\n"));
            return ok(R"({"tag_name":"v1","id":"77","assets":[{"name":"a.tar.gz","browser_download_url":"https://dl.example.com/a.tar.gz"}]})");
        };
        auto b = gitany::backend::make("gitcode");
        const std::string sha = "a02dd99766552a66f1bcbd6c7536ee89426415d07708ff0059925cdf14536e87";
        std::array<gitany::core::ManifestEntry, 1> manifest{{{std::string("a.tar.gz"), sha, ""}}};
        auto v = gitany::core::asset_verify(t, *b, tok(), "o", "r", "v1", manifest);
        expect(static_cast<bool>(v));
        expect(v->all_match());
        expect(eq(t.sent.size(), std::size_t{2}));
        expect(!t.sent[1].headers.count("Authorization")) << "a public download carries no credential";
        expect(t.sent[1].follow_redirects);
        std::array<gitany::core::ManifestEntry, 1> wrong{{{std::string("a.tar.gz"), std::string(64, '0'), ""}}};
        auto v2 = gitany::core::asset_verify(t, *b, tok(), "o", "r", "v1", wrong);
        expect(static_cast<bool>(v2));
        expect(!v2->all_match());
        expect(eq(v2->json()["rows"][0]["match"], false));
    };

    "the mirror plan parses entries and assets, and the v1.1 keys"_test = [] {
        auto steps = gitany::core::parse_plan(R"([{"platform":"gitcode","org":"o","repo":"r","tag":"v1","pool":"mirror","assets":[{"file":"a.tar.gz","sha256":"x","path":"dist/a.tar.gz"},{"file":"b.tar.gz","sha256":"y"}]},{"platform":"github","org":"o","repo":"r","tag":"v1","account":"gh","after":0}])");
        expect(fatal(static_cast<bool>(steps))) << why(steps);
        expect(eq(steps->size(), std::size_t{3}));
        expect(eq((*steps)[0].file, std::string("a.tar.gz")));
        expect(eq((*steps)[0].local_path, std::string("dist/a.tar.gz")));
        expect(eq((*steps)[0].pool, std::string("mirror")));
        expect(eq((*steps)[0].after, -1L)) << "no dependency: it starts at once";
        expect(eq((*steps)[1].local_path, std::string(""))) << "verified only";
        expect(eq((*steps)[2].account, std::string("gh")));
        expect(eq((*steps)[2].after, 0L)) << "and waits for the first step";
        auto bad = gitany::core::parse_plan(R"({"platform":"gitcode"})");
        expect(!bad);
        auto missing = gitany::core::parse_plan(R"([{"platform":"gitcode","org":"o"}])");
        expect(!missing);
        // `after` names a step: each release, then its assets waiting for it. Entry 3
        // waits for step 3 (the second release); the check compared the entry's index.
        auto ordered = gitany::core::parse_plan(
            R"([{"platform":"github","org":"o","repo":"r","tag":"v1","assets":[]},)"
            R"({"platform":"github","org":"o","repo":"r","tag":"v1","after":0,"assets":[{"file":"a","sha256":"x"},{"file":"b","sha256":"y"}]},)"
            R"({"platform":"github","org":"o","repo":"r","tag":"latest","assets":[]},)"
            R"({"platform":"github","org":"o","repo":"r","tag":"latest","after":3,"assets":[{"file":"a","sha256":"x"}]}])");
        expect(fatal(static_cast<bool>(ordered))) << why(ordered);
        expect(eq((*ordered)[4].after, 3L));
        auto own = gitany::core::parse_plan(
            R"([{"platform":"github","org":"o","repo":"r","tag":"v1","assets":[]},{"platform":"github","org":"o","repo":"r","tag":"v1","after":2,"assets":[{"file":"a","sha256":"x"},{"file":"b","sha256":"y"}]}])");
        expect(fatal(!own)) << "step 2 is the entry's own second asset";
        auto itself = gitany::core::parse_plan(R"([{"platform":"gitcode","org":"o","repo":"r","tag":"v1","after":0}])");
        expect(fatal(!itself)) << "a step that waits for itself never starts";
        expect(eq(itself.error().code, ErrCode::Usage));
        expect(eq(itself.error().message.find("follows itself") != std::string::npos, true)) << itself.error().message;
    };

    "the rate limit of an answer is read from the platform's headers"_test = [] {
        HttpResponseLike resp;
        resp.headers = {{"X-RateLimit-Remaining", "4321"}, {"X-RateLimit-Reset", "1796097127"}, {"X-RateLimit-Limit", "5000"}};
        auto rl = gitany::net::rate_limit_state(*gitany::backend::find("github"), resp);
        expect(eq(rl.remaining, std::optional<long>{4321}));
        expect(eq(rl.limit, std::optional<long>{5000}));
        expect(eq(rl.reset_epoch, std::optional<long long>{1796097127}));
        auto none = gitany::net::rate_limit_state(*gitany::backend::find("gitcode"), resp);
        expect(!none.remaining) << "gitcode states none in the registry";
    };

    "a draft release is found by the release list, and a fallback failure keeps the 404"_test = [] {
        no_retries();
        Fake t;
        t.script = {fail(404, R"({"message":"Not Found"})"),
                    ok(R"([{"id":77,"tag_name":"v1","draft":true,"name":"draft"}])")};
        auto b = gitany::backend::make("github");
        gitany::core::OpResult out;
        std::vector<Request> requests;
        auto found = gitany::core::resolve_release(t, *b, tok(), repo({{"tag", "v1"}}), requests, false, out);
        expect(fatal(found.has_value())) << why(found);
        expect(fatal(found->has_value()));
        expect(eq((*found)->at("draft").get<bool>(), true));
        expect(eq((*found)->at("id"), std::string("77")));
        expect(eq(requests.size(), std::size_t{2})) << "the tag read, then one list page";
        expect(eq(requests[1].url.find("/releases?per_page=100&page=1") != std::string::npos, true)) << requests[1].url;

        Fake tired;
        tired.script = {fail(404, "{}"), fail(429, "{}")};
        gitany::core::OpResult degraded;
        std::vector<Request> more;
        auto none = gitany::core::resolve_release(tired, *b, tok(), repo({{"tag", "v1"}}), more, false, degraded);
        expect(fatal(none.has_value()));
        expect(!none->has_value()) << "the 404 stands";
        expect(eq(degraded.degradations.empty(), false)) << "the fallback says why it did not run";
    };

    "a release read that settles reads a clean miss again, three times at most; one that does not, and a fallback that could not run, answer at once (gitany#39)"_test = [] {
        gitany::net::retry_policy()         = gitany::net::RetryPolicy{};
        gitany::net::retry_policy().retries = 0; // a pool's job: the settle is not the transport's retries
        gitany::net::retry_policy().backoff = std::chrono::milliseconds{1};
        std::vector<int> named; // the retry event names each wait, with the read it repeats
        gitany::net::retry_policy().on_retry = [&named](const Request& r, const Error& e, int attempt, std::chrono::milliseconds) {
            if (e.http == 404 && r.url.find("/releases/tags/v1") != std::string::npos) named.push_back(attempt);
        };
        auto b = gitany::backend::make("github");

        Fake t; // created a moment ago: the list lacks it at the first read and holds it at the second
        t.script = {fail(404, "{}"), ok("[]"), fail(404, "{}"), ok(R"([{"id":77,"tag_name":"v1","draft":true}])")};
        gitany::core::OpResult out;
        std::vector<Request>   requests;
        auto found = gitany::core::resolve_release(t, *b, tok(), repo({{"tag", "v1"}}), requests, false, out, true);
        expect(fatal(found.has_value())) << why(found);
        expect(fatal(found->has_value())) << "the second read finds the draft";
        expect(eq((*found)->at("id"), std::string("77")));
        expect(eq(t.sent.size(), std::size_t{4})) << "the tag read and the list, twice";
        expect(named == std::vector<int>{1}) << "one wait, named";

        Fake never; // a release that is not there: the miss stands after three more reads
        never.on_send = [](const Request& r) { return r.url.find("/releases/tags/") != std::string::npos ? fail(404, "{}") : ok("[]"); };
        named.clear();
        std::vector<Request> more;
        auto none = gitany::core::resolve_release(never, *b, tok(), repo({{"tag", "v1"}}), more, false, out, true);
        expect(fatal(none.has_value())) << why(none);
        expect(!none->has_value()) << "the 404 stands";
        expect(eq(never.sent.size(), std::size_t{2 * (1 + gitany::core::release_settles)}));
        expect(named == std::vector<int>{1, 2, 3}) << "every wait named";

        Fake once; // a caller that does not expect the release answers at the first miss
        once.on_send = never.on_send;
        std::vector<Request> first;
        auto missed = gitany::core::resolve_release(once, *b, tok(), repo({{"tag", "v1"}}), first, false, out);
        expect(fatal(missed.has_value())) << why(missed);
        expect(!missed->has_value());
        expect(eq(once.sent.size(), std::size_t{2})) << "no settle unless asked";

        Fake tired; // the list could not be read: that is no clean miss, and it is not read again
        tired.script = {fail(404, "{}"), fail(429, "{}")};
        gitany::core::OpResult degraded;
        std::vector<Request>   tried;
        auto unread = gitany::core::resolve_release(tired, *b, tok(), repo({{"tag", "v1"}}), tried, false, degraded, true);
        expect(fatal(unread.has_value())) << why(unread);
        expect(!unread->has_value());
        expect(eq(tired.sent.size(), std::size_t{2}));
        expect(eq(degraded.degradations.empty(), false)) << "the fallback says why it did not run";
    };

    "an upload right after `release create` finds the draft the first list read lacked (gitany#39)"_test = [] {
        namespace fs = std::filesystem;
        gitany::net::retry_policy()         = gitany::net::RetryPolicy{};
        gitany::net::retry_policy().backoff = std::chrono::milliseconds{1};
        const fs::path dir = fs::temp_directory_path() / "gitany-core-settle-test";
        fs::create_directories(dir);
        const fs::path file = dir / "a.tar.gz";
        { std::ofstream out(file, std::ios::binary); out << "the bytes"; }
        auto k = tok();
        k.allowed_hosts.push_back("uploads.github.com");
        int  lists = 0;
        Fake t;
        t.on_send = [&lists](const Request& r) -> Result<HttpResponseLike> {
            if (r.url.find("/releases/tags/") != std::string::npos) return fail(404, R"({"message":"Not Found"})"); // a draft, by tag
            if (r.url.find("/releases?per_page=100") != std::string::npos)
                return ++lists == 1 ? ok("[]") : ok(R"([{"id":77,"tag_name":"v1","draft":true}])");
            if (r.method == "POST") return ok(R"({"browser_download_url":"https://dl/a.tar.gz"})");
            if (r.url.find("/releases/77/assets") != std::string::npos) return ok("[]");
            if (r.url.ends_with("/releases/77")) return ok(R"({"upload_url":"https://uploads.github.com/repos/o/r/releases/77/assets{?name,label}"})");
            return fail(404, "{}");
        };
        auto b  = gitany::backend::make("github");
        auto up = gitany::core::asset_upload(t, *b, k, "o", "r", "v1", file);
        std::error_code ec;
        fs::remove_all(dir, ec);
        expect(fatal(static_cast<bool>(up))) << why(up);
        expect(eq(up->action, std::string("uploaded")));
        expect(eq(lists, 2)) << "the list was read again, once";
        const auto put = std::ranges::find(t.sent, std::string("POST"), &Request::method);
        expect(fatal(put != t.sent.end()));
        expect(eq(put->url.starts_with("https://uploads.github.com/repos/o/r/releases/77/assets?name=a.tar.gz"), true)) << put->url;
    };

    "asset list reads a draft's assets by the release's id: the tag read is 404, the release list names the id (gitany#13)"_test = [] {
        no_retries();
        Fake t;
        t.script = {fail(404, R"({"message":"Not Found"})"), fail(404, R"({"message":"Not Found"})"),
                    ok(R"([{"id":77,"tag_name":"v2","draft":true,"name":"draft"}])"),
                    ok(R"([{"id":9,"name":"a.tar.gz","size":4,"browser_download_url":"https://dl/a.tar.gz"}])")};
        auto b = gitany::backend::make("github");
        auto listed = gitany::core::asset_list(t, *b, tok(), repo({{"tag", "v2"}, {"limit", "30"}, {"page", "1"}}), gitany::core::Page{30, 1, 1});
        expect(fatal(listed.has_value())) << why(listed);
        expect(eq(listed->data.size(), std::size_t{1}));
        expect(eq(listed->data[0]["name"], "a.tar.gz"));
        expect(fatal(eq(t.sent.size(), std::size_t{4})));
        expect(eq(t.sent[3].url.find("/releases/77/assets") != std::string::npos, true)) << t.sent[3].url;

        Fake gone;
        gone.script = {fail(404, "{}"), fail(404, "{}"), ok("[]")};
        auto none = gitany::core::asset_list(gone, *b, tok(), repo({{"tag", "v404"}, {"limit", "30"}, {"page", "1"}}), gitany::core::Page{30, 1, 1});
        expect(fatal(!none));
        expect(eq(none.error().code, ErrCode::NotFound)) << "no release by that tag: the 404 stands";

        Fake plain;
        plain.script = {fail(404, "{}")};
        auto gitcode = gitany::backend::make("gitcode");
        auto direct = gitany::core::asset_list(plain, *gitcode, tok(), repo({{"tag", "v404"}, {"limit", "30"}, {"page", "1"}}), gitany::core::Page{30, 1, 1});
        expect(fatal(!direct));
        expect(eq(plain.sent.size(), std::size_t{1})) << "no by-id route: nothing more is read";
    };

    "an upload is ensured: same digest unchanged, different digest conflict, --replace marked"_test = [] {
        no_retries();
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / "gitany-core-ensure-test";
        fs::create_directories(dir);
        const fs::path file = dir / "a.tar.gz";
        { std::ofstream out(file, std::ios::binary); out << "the bytes"; }
        const auto digest = gitany::sha256::hash("the bytes").hex();
        auto b = gitany::backend::make("github");

        Fake same;
        same.script = {ok(std::format(R"({{"assets":[{{"id":9,"name":"a.tar.gz","digest":"sha256:{}","browser_download_url":"https://dl/a.tar.gz"}}]}})", digest))};
        auto unchanged = gitany::core::asset_upload(same, *b, tok(), "o", "r", "v1", file);
        expect(fatal(static_cast<bool>(unchanged))) << why(unchanged);
        expect(eq(unchanged->action, std::string("unchanged")));
        expect(eq(same.sent.size(), std::size_t{1})) << "zero writes";

        Fake different;
        different.script = {ok(R"({"assets":[{"id":9,"name":"a.tar.gz","digest":"sha256:0000","browser_download_url":"https://dl/a.tar.gz"}]})")};
        auto conflict = gitany::core::asset_upload(different, *b, tok(), "o", "r", "v1", file);
        expect(fatal(!conflict));
        expect(eq(conflict.error().code, ErrCode::Conflict));
        expect(conflict.error().remedy.find("--replace") != std::string::npos) << conflict.error().remedy;
        expect(eq(different.sent.size(), std::size_t{1})) << "conflict before a write";

        different.script = {ok(R"({"assets":[{"id":9,"name":"a.tar.gz","digest":"sha256:0000","browser_download_url":"https://dl/a.tar.gz"}]})"),
                            ok(R"({"assets":[{"id":9,"name":"a.tar.gz","digest":"sha256:0000","browser_download_url":"https://dl/a.tar.gz"}]})"),
                            ok(""), ok(R"({"upload_url":"https://api.github.com/repos/o/r/releases/1/assets{?name}"})"),
                            ok(R"({"browser_download_url":"https://dl/a.tar.gz"})"),
                            ok(std::format(R"({{"assets":[{{"id":10,"name":"a.tar.gz","digest":"sha256:{}","browser_download_url":"https://dl/a.tar.gz"}}]}})", digest))};
        auto replaced = gitany::core::asset_upload(different, *b, tok(), "o", "r", "v1", file, false,
                                                   gitany::core::AssetUploadOptions{.replace = true, .backup = false});
        expect(fatal(static_cast<bool>(replaced))) << why(replaced);
        expect(eq(replaced->action, std::string("replaced")));
        fs::remove_all(dir);
    };

    // The gate before a merge (gitany#25, #1 #6): what the platform's verdict, the head and the
    // flags decide, as a table. Pure: nothing is read or sent.
    "the merge gate: every verdict, with and without --admin — blocked and behind pass only for an administrator's request, nothing else does"_test = [] {
        using gitany::core::MergeOptions;
        const auto pr = [](std::string state, std::string merge_state, bool draft = false, bool merged = false) {
            return nlohmann::json{{"state", state}, {"merge_state", merge_state}, {"draft", draft}, {"merged", merged}, {"head_sha", "aaa"}};
        };
        struct Row { std::string_view name; nlohmann::json pr; MergeOptions o; bool go; std::string_view says; std::string bypassed; };
        MergeOptions plain{.platform = "github"};
        MergeOptions admin{.admin = true, .platform = "github"};
        const Row rows[]{
            {"clean goes",                         pr("open", "clean"),    plain, true,  "",                      ""},
            {"unstable is the platform's",         pr("open", "unstable"), plain, true,  "",                      ""},
            {"other is the platform's",            pr("open", "other"),    plain, true,  "",                      ""},
            {"blocked is refused",                 pr("open", "blocked"),  plain, false, "blocked by the platform's rules", ""},
            {"blocked names the way through",      pr("open", "blocked"),  plain, false, "--admin",               ""},
            {"blocked passes for --admin",         pr("open", "blocked"),  admin, true,  "",                      "blocked"},
            {"behind is refused",                  pr("open", "behind"),   plain, false, "behind its base",       ""},
            {"behind passes for --admin",          pr("open", "behind"),   admin, true,  "",                      "behind"},
            {"a conflict is no one's to merge",    pr("open", "conflict"), admin, false, "conflicts with its base", ""},
            {"a draft verdict is no one's",        pr("open", "draft"),    admin, false, "is a draft",            ""},
            {"a draft is no one's",                pr("open", "clean", true), admin, false, "is a draft",          ""},
            {"closed is no one's",                 pr("closed", "clean"),  admin, false, "is closed",             ""},
            {"merged is no one's",                 pr("merged", "unknown", false, true), admin, false, "already merged", ""},
            {"unknown is refused with the wait",   pr("open", "unknown"),  plain, false, "--wait-mergeable 10",   ""},
            {"unknown is not --admin's to pass",   pr("open", "unknown"),  admin, false, "not computed yet",      ""},
        };
        for (const auto& r : rows) {
            const auto v = gitany::core::merge_gate(r.pr, "7", r.o);
            expect(eq(!v.refuse.has_value(), r.go)) << r.name;
            if (!r.says.empty()) {
                expect(fatal(v.refuse.has_value())) << r.name;
                expect(v.refuse->message.find(r.says) != std::string::npos || v.refuse->remedy.find(r.says) != std::string::npos) << r.name << ": " << v.refuse->message << " / " << v.refuse->remedy;
                expect(eq(v.refuse->code, ErrCode::Conflict)) << r.name;
            }
            expect(eq(v.bypassed, r.bypassed)) << r.name;
        }
    };

    "the merge gate: a head that moved, a verdict being waited for, and a platform that states none"_test = [] {
        using gitany::core::MergeOptions;
        nlohmann::json open_unknown{{"state", "open"}, {"merge_state", "unknown"}, {"head_sha", "aaa"}};
        // --expect-head: the head read must be the one named, whatever else holds
        MergeOptions pinned{.expect_head = "bbb", .platform = "github"};
        auto moved = gitany::core::merge_gate(nlohmann::json{{"state", "open"}, {"merge_state", "clean"}, {"head_sha", "aaa"}}, "7", pinned);
        expect(fatal(moved.refuse.has_value()));
        expect(moved.refuse->message.find("head is aaa, not bbb") != std::string::npos) << moved.refuse->message;
        // unknown with a wait asks the caller to settle; once settled and still unknown it is final
        MergeOptions waiting{.wait_s = 10, .platform = "github"};
        auto settle = gitany::core::merge_gate(open_unknown, "7", waiting);
        expect(eq(settle.settle, true));
        expect(eq(settle.refuse.has_value(), false));
        waiting.waited = true;
        auto final_ = gitany::core::merge_gate(open_unknown, "7", waiting);
        expect(fatal(final_.refuse.has_value()));
        expect(final_.refuse->message.find("still unknown after 10s") != std::string::npos) << final_.refuse->message;
        // a platform that states no mergeability: left to the merge's own answer — and a wait would change nothing
        nlohmann::json silent{{"state", "open"}, {"head_sha", "aaa"}};
        expect(eq(gitany::core::merge_gate(silent, "7", MergeOptions{.platform = "gitee"}).refuse.has_value(), false));
        auto useless = gitany::core::merge_gate(silent, "7", MergeOptions{.wait_s = 5, .platform = "gitee"});
        expect(fatal(useless.refuse.has_value()));
        expect(eq(useless.refuse->code, ErrCode::Usage));
        expect(useless.refuse->message.find("states no mergeability") != std::string::npos) << useless.refuse->message;
    };

    "settle_mergeable reads an open pull request again until its verdict is stated; a merged one is not waited for; the wait is bounded"_test = [] {
        using gitany::core::settle_mergeable;
        const auto pr = [](std::string state, std::string merge_state) { return nlohmann::json{{"state", state}, {"merge_state", merge_state}}; };
        int reads = 0;
        const auto becomes_clean_on_the_third = [&]() -> Result<nlohmann::json> { return pr("open", ++reads >= 2 ? "clean" : "unknown"); };
        auto settled = settle_mergeable(pr("open", "unknown"), becomes_clean_on_the_third, 5, std::chrono::milliseconds{1});
        expect(fatal(static_cast<bool>(settled))) << why(settled);
        expect(eq(settled->settled, true));
        expect(eq(settled->data["merge_state"], std::string("clean")));
        expect(eq(reads, 2));
        reads = 0;
        const auto never = [&]() -> Result<nlohmann::json> { ++reads; return pr("open", "unknown"); };
        auto spent = settle_mergeable(pr("open", "unknown"), never, 1, std::chrono::milliseconds{50});
        expect(fatal(static_cast<bool>(spent))) << why(spent);
        expect(eq(spent->settled, false)) << "not final, and said so";
        expect(eq(spent->data["merge_state"], std::string("unknown"))) << "the last read is the answer";
        expect(reads >= 1 && reads <= 25) << reads << " reads in a bounded second";
        reads = 0;
        auto merged = settle_mergeable(pr("merged", "unknown"), never, 30, std::chrono::milliseconds{1});
        expect(fatal(static_cast<bool>(merged))) << why(merged);
        expect(eq(merged->settled, true)) << "unknown is all a merged one ever says: there is nothing to wait for";
        expect(eq(reads, 0));
        // the step never runs past the wait that was asked for: one second is one second, not one step
        reads = 0;
        const auto began = std::chrono::steady_clock::now();
        auto one_second = settle_mergeable(pr("open", "unknown"), never, 1, std::chrono::seconds{5});
        expect(fatal(static_cast<bool>(one_second))) << why(one_second);
        expect(std::chrono::steady_clock::now() - began < std::chrono::milliseconds{2500}) << "a step of 5 s inside a wait of 1 s";
        expect(eq(reads, 1)) << "one read, at the end of the wait";
        // a verdict stated as an empty word is not stated
        reads = 0;
        auto empty_word = settle_mergeable(pr("open", ""), becomes_clean_on_the_third, 5, std::chrono::milliseconds{1});
        expect(fatal(static_cast<bool>(empty_word))) << why(empty_word);
        expect(eq(empty_word->data["merge_state"], std::string("clean"))) << "an empty verdict is waited for like unknown";
        auto failing = settle_mergeable(pr("open", "unknown"), []() -> Result<nlohmann::json> { return std::unexpected(Error{ErrCode::Remote, "boom", "retry"}); }, 5,
                                        std::chrono::milliseconds{1});
        expect(!failing) << "a failed read ends the wait with its error";
    };

    // `run watch` (gitany#25, #10): a run the platform calls done before it writes the conclusion
    "run watch reads a done run again while its conclusion is not stated yet, and answers the one that is; one that never is comes back with a degradation, not a quiet none"_test = [] {
        auto gh = make("github");
        const auto run = [](std::string conclusion) {
            return std::string(R"({"id":4242,"name":"CI","status":"completed","conclusion":)") + conclusion + R"(,"head_branch":"main","head_sha":"s"})";
        };
        const auto watch = [&](std::function<std::string()> run_body, int& reads) {
            Fake t;
            t.on_send = [&](const Request& r) -> Result<HttpResponseLike> {
                if (r.url.find("/jobs") != std::string::npos) return ok(R"({"total_count":0,"jobs":[]})");
                ++reads;
                return ok(run_body());
            };
            Vars v{{"owner", "o"}, {"repo", "r"}, {"id", "4242"}};
            return gitany::core::run_watch(t, *gh, tok(), v, std::chrono::seconds{1}, 5, false, {}, std::chrono::milliseconds{1});
        };
        // the conclusion arrives on the second read of the finished run: watch (1) + view (2, none) + view (3, success)
        int reads = 0;
        auto settled = watch([&] { return run(reads >= 3 ? "\"success\"" : "null"); }, reads);
        expect(fatal(static_cast<bool>(settled))) << why(settled);
        expect(eq(settled->data["conclusion"], std::string("success")));
        expect(settled->degradations.empty()) << "nothing to say: the answer is final";
        // one that never comes: watch (1) + the view and its three re-reads (4), then it says so
        int never = 0;
        auto spent = watch([&] { return run("null"); }, never);
        expect(fatal(static_cast<bool>(spent))) << why(spent);
        expect(eq(spent->data["conclusion"], std::string("none")));
        expect(eq(never, 5));
        expect(fatal(eq(spent->degradations.size(), std::size_t{1})));
        expect(spent->degradations[0].find("states no conclusion") != std::string::npos) << spent->degradations[0];
        // a run that has a conclusion is read once, as before: the poll and the view
        int plain = 0;
        auto done = watch([&] { return run("\"failure\""); }, plain);
        expect(fatal(static_cast<bool>(done))) << why(done);
        expect(eq(plain, 2));
    };

    // gitany#25 #8: the text limit is the raw route's, not every platform's
    "file get: a file a platform carries inline keeps its text at any size; only what the raw route read whole is held back"_test = [] {
        auto b = gitany::backend::make("gitcode");
        expect(fatal(static_cast<bool>(b)));
        std::string bytes;
        for (std::size_t i = 0; i < 400'000; ++i) bytes += "AAA"; // 1.2 MB of text, past the 1 MiB a document carries from a raw read
        std::string b64;
        for (std::size_t i = 0; i < 400'000; ++i) b64 += "QUFB";
        Fake t;
        t.script = {ok(std::format(R"({{"type":"file","path":"big.txt","size":{},"sha":"{}","encoding":"base64","content":"{}"}})",
                                   bytes.size(), gitany::sha256::git_blob_id(bytes), b64))};
        Vars v{{"owner", "o"}, {"repo", "r"}, {"path", "big.txt"}};
        auto got = gitany::core::file_get(t, *b, tok(), v, {}, false);
        expect(fatal(static_cast<bool>(got))) << why(got);
        expect(eq(got->data["size"], static_cast<long long>(bytes.size())));
        expect(fatal(got->data["text"].is_string())) << "carried inline: delivered, as before";
        expect(eq(got->data["text"].get<std::string>().size(), bytes.size()));
        expect(got->degradations.empty());
        expect(eq(t.sent.size(), std::size_t{1})) << "one read: nothing was missing";
    };
}};
