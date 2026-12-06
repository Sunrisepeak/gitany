// The people of a repository, an organization or a team (gitany#33): the role words each
// platform's rows map, the flows that read before they write, and where a role comes from.
// The answers are the platforms' shapes as measured on 2026-12-06 (GitHub: a scratch
// repository of an account and of an organization, a scratch team; GitCode and Gitee: the probe
// account's own repository and organization).
import std;
import mcpplibs.mtest;

import nlohmann.json;
import gitany.auth;
import gitany.backend;
import gitany.core;
import gitany.net;
import gitany.output;

using namespace gitany::backend;
using namespace mcpplibs::mtest;

namespace {

template <class T, class E>
std::string why(const std::expected<T, E>& r) {
    return r ? std::string("<no error>") : r.error().message;
}

// A write's answer is what `gitany schema member.add` states: its action word and its fields' types.
bool stated(const nlohmann::json& data) { return !gitany::output::validate(data, gitany::output::data_schema("action")); }

// A platform that answers by route: "METHOD path" matches the path exactly, "METHOD path?query"
// is a prefix of the request with its query; the first that matches answers. What was sent is kept.
struct Routes final : gitany::net::Transport {
    std::vector<Request>                                       sent;
    std::vector<std::pair<std::string, Result<HttpResponseLike>>> table;

    Result<HttpResponseLike> send(const Request& r) override {
        sent.push_back(r);
        const auto at   = r.url.find("/api.github.com/") != std::string::npos ? r.url.find("api.github.com/") + 15
                        : r.url.find("/api/v5/") != std::string::npos      ? r.url.find("/api/v5/") + 8
                                                                              : r.url.size();
        const auto key  = r.method + " " + r.url.substr(at);
        const auto path = key.substr(0, key.find('?'));
        for (const auto& [route, answer] : table)
            if (route.find('?') != std::string::npos ? key.starts_with(route) : path == route) return answer;
        return std::unexpected(gitany::net::classify(r, HttpResponseLike{404, R"({"message":"Not Found"})", true, {}, 0}));
    }
    bool wrote(std::string_view method, std::string_view path) const {
        for (const auto& r : sent)
            if (r.method == method && r.url.find(path) != std::string::npos) return true;
        return false;
    }
    std::string body_of(std::string_view method, std::string_view path) const {
        for (const auto& r : sent)
            if (r.method == method && r.url.find(path) != std::string::npos) return r.body;
        return {};
    }
};

Result<HttpResponseLike> ok(std::string body, int status = 200) { return HttpResponseLike{status, std::move(body), true, {}, 1}; }
Result<HttpResponseLike> none(int status = 204) { return HttpResponseLike{status, "", true, {}, 1}; }
Result<HttpResponseLike> refused(int status, std::string body = R"({"message":"Not Found"})") {
    return std::unexpected(gitany::net::classify(Request{}, HttpResponseLike{status, std::move(body), true, {}, 0}));
}

gitany::auth::ResolvedToken tok() {
    gitany::auth::ResolvedToken t;
    t.header_name   = "Authorization";
    t.header_value  = "Bearer AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    t.secret        = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    t.account       = "a";
    t.backend       = "github";
    t.host          = "api.github.com";
    t.allowed_hosts = {"api.github.com", "api.gitcode.com", "gitee.com"};
    return t;
}

void no_retries() {
    gitany::net::retry_policy()         = gitany::net::RetryPolicy{};
    gitany::net::retry_policy().retries = 0;
}

Vars repo(std::initializer_list<std::pair<std::string, std::string>> extra = {}) {
    Vars v{{"owner", "o"}, {"repo", "r"}};
    for (const auto& [k, val] : extra) v[k] = val;
    return v;
}

const nlohmann::json* person(const nlohmann::json& list, std::string_view login) {
    for (const auto& m : list)
        if (m.value("login", "") == login) return &m;
    return nullptr;
}

// mcpplibs/mwrap's shape: an owner through the organization, two through a team, one direct.
std::vector<std::pair<std::string, Result<HttpResponseLike>>> github_repo() {
    return {
        {"GET repos/o/r/collaborators?per_page=100&page=1&affiliation=direct", ok(R"([{"login":"alice","id":2,"role_name":"write"}])")},
        {"GET repos/o/r/collaborators?", ok(R"([{"login":"owner","id":1,"role_name":"admin"},{"login":"alice","id":2,"role_name":"write"},
                                                {"login":"bob","id":3,"role_name":"maintain"},{"login":"carol","id":4,"role_name":"read"}])")},
        {"GET repos/o/r/teams", ok(R"([{"slug":"core","name":"Core","permission":"maintain"}])")},
        {"GET orgs/o/teams/core/members", ok(R"([{"login":"owner","id":1,"role":"maintainer"},{"login":"bob","id":3,"role":"member"}])")},
    };
}

} // namespace

UTest member_flows{"member", [] {
    "the role words: each platform's word reads as gitany's, an unknown one as null (its own word stays native_role)"_test = [] {
        for (const auto& [word, role] : std::initializer_list<std::pair<std::string_view, std::string_view>>{
                 {"read", "read"}, {"pull", "read"}, {"Guest", "read"}, {"triage", "triage"}, {"write", "write"}, {"push", "write"},
                 {"Developer", "write"}, {"maintain", "maintain"}, {"Maintainer", "maintain"}, {"admin", "admin"}, {"Owner", "admin"}})
            expect(eq(convert(nlohmann::json(word), Conv::repo_role), nlohmann::json(role))) << word;
        expect(convert(nlohmann::json("custom-reviewer"), Conv::repo_role).is_null()) << "never rounded to the nearest role";
        expect(eq(convert(nlohmann::json::parse(R"({"admin":false,"push":true,"pull":true})"), Conv::permissions_role), nlohmann::json("write")));
        expect(eq(convert(nlohmann::json::parse(R"({"admin":true,"push":true,"pull":true})"), Conv::permissions_role), nlohmann::json("admin")));
        expect(eq(convert(nlohmann::json("admin"), Conv::org_role), nlohmann::json("owner")));
        expect(eq(convert(nlohmann::json("direct_member"), Conv::org_role), nlohmann::json("member")));
        expect(eq(convert(nlohmann::json("maintainer"), Conv::team_role), nlohmann::json("maintainer")));
    };

    "a repository's list says where each role comes from: a direct grant, a team that grants the role, else the organization"_test = [] {
        no_retries();
        Routes t;
        t.table = github_repo();
        auto gh = make("github");
        auto r  = gitany::core::member_list(t, *gh, tok(), repo(), gitany::core::Page{0, 1, 10});
        expect(fatal(static_cast<bool>(r))) << why(r);
        const auto& d = r->data;
        expect(fatal(eq(d.size(), std::size_t{4})));
        expect(eq((*person(d, "alice"))["source"], nlohmann::json("direct")));
        expect(eq((*person(d, "bob"))["source"], nlohmann::json("team:core")));
        expect(eq((*person(d, "owner"))["source"], nlohmann::json("org"))) << "an admin no team grants: the organization's owner";
        expect(eq((*person(d, "carol"))["source"], nlohmann::json("org"))) << "the organization's base permission";
        expect(eq((*person(d, "bob"))["role"], nlohmann::json("maintain")));
        expect(eq((*person(d, "bob"))["state"], nlohmann::json("active")));
    };

    "an organization's list reads its owners apart: github lists one role at a time"_test = [] {
        no_retries();
        Routes t;
        t.table = {{"GET orgs/o/members?per_page=100&page=1&role=admin", ok(R"([{"login":"owner","id":1}])")},
                   {"GET orgs/o/members?", ok(R"([{"login":"owner","id":1},{"login":"m","id":5}])")}};
        auto r = gitany::core::member_list(t, *make("github"), tok(), Vars{{"owner", "o"}, {"org", "o"}}, gitany::core::Page{0, 1, 10});
        expect(fatal(static_cast<bool>(r))) << why(r);
        expect(eq((*person(r->data, "owner"))["role"], nlohmann::json("owner")));
        expect(eq((*person(r->data, "owner"))["native_role"], nlohmann::json("admin")));
        expect(eq((*person(r->data, "m"))["role"], nlohmann::json("member")));
        expect(eq((*person(r->data, "m"))["source"], nlohmann::json("direct")));
    };

    "gitcode's member names how it joined: inherit is the group's role, any other way the repository's own"_test = [] {
        no_retries();
        Routes t;
        t.table = {{"GET repos/o/r/collaborators", ok(R"([{"login":"g","id":"1","permission":"admin","role_name":"Owner","join_way":"inherit","source_name":"grp"},
                                                          {"login":"d","id":"2","permission":"push","role_name":"Developer","join_way":"invite"}])")}};
        auto r = gitany::core::member_list(t, *make("gitcode"), tok(), repo(), gitany::core::Page{0, 1, 10});
        expect(fatal(static_cast<bool>(r))) << why(r);
        expect(eq((*person(r->data, "g"))["source"], nlohmann::json("group:grp")));
        expect(eq((*person(r->data, "g"))["native_role"], nlohmann::json("Owner")));
        expect(eq((*person(r->data, "d"))["role"], nlohmann::json("write")));
        expect(eq((*person(r->data, "d"))["source"], nlohmann::json("direct")));
    };

    "add invites a person without access (201), and changes a pending invitation in place instead of sending another"_test = [] {
        no_retries();
        Routes t;
        t.table = {{"GET repos/o/r/collaborators/newbie", refused(404)},
                   {"GET repos/o/r/invitations", ok("[]")},
                   {"PUT repos/o/r/collaborators/newbie", ok(R"({"id":9,"permissions":"triage","invitee":{"login":"newbie"}})", 201)}};
        auto r = gitany::core::member_add(t, *make("github"), tok(), repo({{"user", "newbie"}, {"role", "triage"}}), "update");
        expect(fatal(static_cast<bool>(r))) << why(r);
        expect(eq(r->data["action"], nlohmann::json("invited")));
        expect(stated(r->data)) << r->data.dump();
        expect(eq(r->data["state"], nlohmann::json("pending")));
        expect(eq(r->data["invitation"], nlohmann::json("9"))) << "an id is a string";
        expect(eq(t.body_of("PUT", "collaborators/newbie"), std::string(R"({"permission":"triage"})")));
        Routes p;
        p.table = {{"GET repos/o/r/collaborators/newbie", refused(404)},
                   {"GET repos/o/r/invitations", ok(R"([{"id":9,"permissions":"triage","invitee":{"login":"newbie"}}])")},
                   {"PATCH repos/o/r/invitations/9", ok(R"({"id":9,"permissions":"maintain"})")}};
        auto u = gitany::core::member_add(p, *make("github"), tok(), repo({{"user", "newbie"}, {"role", "maintain"}}), "update");
        expect(fatal(static_cast<bool>(u))) << why(u);
        expect(eq(u->data["action"], nlohmann::json("updated")));
        expect(stated(u->data)) << u->data.dump();
        expect(eq(p.body_of("PATCH", "invitations/9"), std::string(R"({"permissions":"maintain"})")));
        expect(!p.wrote("PUT", "collaborators/newbie")) << "a pending invitation is not sent twice";
    };

    "add reads first: the same role is unchanged and nothing is written; another is updated, skipped or refused (8)"_test = [] {
        no_retries();
        const auto member = [] {
            Routes t;
            t.table = github_repo();
            t.table.insert(t.table.begin(), {"GET repos/o/r/collaborators/alice/permission", ok(R"({"role_name":"write","permission":"write","user":{"login":"alice","id":2}})")});
            t.table.insert(t.table.begin(), {"GET repos/o/r/collaborators/alice", none()});
            t.table.push_back({"PUT repos/o/r/collaborators/alice", none()});
            return t;
        };
        auto gh = make("github");
        {
            auto t = member();
            auto r = gitany::core::member_add(t, *gh, tok(), repo({{"user", "alice"}, {"role", "write"}}), "update");
            expect(fatal(static_cast<bool>(r))) << why(r);
            expect(eq(r->data["action"], nlohmann::json("unchanged")));
            expect(stated(r->data)) << r->data.dump();
            expect(!t.wrote("PUT", "collaborators/alice")) << "github answers a PUT 204 either way: unchanged is the read's";
        }
        {
            auto t = member();
            auto r = gitany::core::member_add(t, *gh, tok(), repo({{"user", "alice"}, {"role", "read"}}), "update");
            expect(fatal(static_cast<bool>(r))) << why(r);
            expect(eq(r->data["action"], nlohmann::json("updated")));
            expect(stated(r->data)) << r->data.dump();
            expect(eq(r->data["previous_role"], nlohmann::json("write")));
            expect(eq(t.body_of("PUT", "collaborators/alice"), std::string(R"({"permission":"pull"})"))) << "gitany's read is github's pull";
        }
        {
            auto t = member();
            auto r = gitany::core::member_add(t, *gh, tok(), repo({{"user", "alice"}, {"role", "read"}}), "skip");
            expect(fatal(static_cast<bool>(r))) << why(r);
            expect(eq(r->data["action"], nlohmann::json("skipped")));
            expect(stated(r->data)) << r->data.dump();
            expect(!t.wrote("PUT", "collaborators/alice"));
        }
        {
            auto t = member();
            auto r = gitany::core::member_add(t, *gh, tok(), repo({{"user", "alice"}, {"role", "read"}}), "fail");
            expect(fatal(!r));
            expect(eq(r.error().code, ErrCode::Conflict)) << "exit 8";
        }
    };

    "a role the scope does not hold is a usage error; a platform that has not measured the write refuses it before any request"_test = [] {
        no_retries();
        Routes t;
        auto r = gitany::core::member_add(t, *make("github"), tok(), repo({{"user", "u"}, {"role", "owner"}}), "update");
        expect(fatal(!r));
        expect(eq(r.error().code, ErrCode::Usage));
        expect(r.error().message.find("read|triage|write|maintain|admin") != std::string::npos) << r.error().message;
        auto planned = gitany::core::member_add(t, *make("gitee"), tok(), repo({{"user", "u"}, {"role", "write"}}), "update");
        expect(fatal(!planned));
        expect(eq(planned.error().code, ErrCode::Unsupported));
        auto team = gitany::core::member_list(t, *make("gitcode"), tok(), Vars{{"owner", "o"}, {"team", "t"}}, gitany::core::Page{0, 1, 10});
        expect(fatal(!team));
        expect(team.error().message.find("no teams") != std::string::npos) << team.error().message;
        expect(eq(t.sent.size(), std::size_t{0})) << "every refusal before any request";
    };

    "remove reads first: one who is not a member is absent, a role through a team is inherited and nothing is sent, a direct grant is removed"_test = [] {
        no_retries();
        auto gh = make("github");
        {
            Routes t;
            t.table = {{"GET repos/o/r/collaborators/nobody", refused(404)}, {"GET repos/o/r/invitations", ok("[]")}};
            auto r = gitany::core::member_remove(t, *gh, tok(), repo({{"user", "nobody"}}));
            expect(fatal(static_cast<bool>(r))) << why(r);
            expect(eq(r->data["action"], nlohmann::json("absent")));
            expect(stated(r->data)) << r->data.dump();
            expect(!t.wrote("DELETE", "collaborators/nobody")) << "github answers 204 either way: absent is the read's";
        }
        {
            Routes t;
            t.table = github_repo();
            t.table.insert(t.table.begin(), {"GET repos/o/r/collaborators/bob/permission", ok(R"({"role_name":"maintain","user":{"login":"bob","id":3}})")});
            t.table.insert(t.table.begin(), {"GET repos/o/r/collaborators/bob", none()});
            auto r = gitany::core::member_remove(t, *gh, tok(), repo({{"user", "bob"}}));
            expect(fatal(static_cast<bool>(r))) << why(r);
            expect(eq(r->data["action"], nlohmann::json("inherited")));
            expect(stated(r->data)) << r->data.dump();
            expect(eq(r->data["source"], nlohmann::json("team:core")));
            expect(!t.wrote("DELETE", "collaborators/bob"));
            expect(!r->degradations.empty() && r->degradations[0].find("--team o/core") != std::string::npos) << "where to remove it";
        }
        {
            Routes t;
            t.table = github_repo();
            t.table.insert(t.table.begin(), {"GET repos/o/r/collaborators/alice/permission", ok(R"({"role_name":"write","user":{"login":"alice","id":2}})")});
            t.table.insert(t.table.begin(), {"GET repos/o/r/collaborators/alice", none()});
            t.table.push_back({"DELETE repos/o/r/collaborators/alice", none()});
            auto r = gitany::core::member_remove(t, *gh, tok(), repo({{"user", "alice"}}));
            expect(fatal(static_cast<bool>(r))) << why(r);
            expect(eq(r->data["action"], nlohmann::json("removed")));
            expect(stated(r->data)) << r->data.dump();
            expect(t.wrote("DELETE", "collaborators/alice"));
        }
    };

    "a team's pending membership, removed, leaves the organization's invitation: read, and named by its id"_test = [] {
        no_retries();
        const auto pending = [] {
            return std::vector<std::pair<std::string, Result<HttpResponseLike>>>{
                {"GET orgs/o/teams/t/memberships/u", ok(R"({"role":"member","state":"pending"})")}, {"DELETE orgs/o/teams/t/memberships/u", none()}};
        };
        {
            Routes t;
            t.table = pending();
            t.table.push_back({"GET orgs/o/invitations?", ok(R"([{"id":81,"login":"u","role":"direct_member"}])")});
            auto r = gitany::core::member_remove(t, *make("github"), tok(), Vars{{"owner", "o"}, {"team", "t"}, {"user", "u"}});
            expect(fatal(static_cast<bool>(r))) << why(r);
            expect(eq(r->data["action"], nlohmann::json("uninvited")));
            expect(stated(r->data)) << r->data.dump();
            expect(fatal(!r->degradations.empty()));
            expect(r->degradations[0].find("cancel-invitation 81 --org o") != std::string::npos) << r->degradations[0] << " (measured 2026-12-06: it stays)";
        }
        {
            // the organization's invitations are an owner's read (admin:org): refused, the answer says where to look
            Routes t;
            t.table = pending();
            t.table.push_back({"GET orgs/o/invitations?", refused(403)});
            auto r = gitany::core::member_remove(t, *make("github"), tok(), Vars{{"owner", "o"}, {"team", "t"}, {"user", "u"}});
            expect(fatal(static_cast<bool>(r))) << why(r);
            expect(eq(r->data["action"], nlohmann::json("uninvited")));
            expect(fatal(!r->degradations.empty()));
            expect(r->degradations[0].find("member invitations --org o") != std::string::npos) << r->degradations[0];
        }
    };

    "get: not a member is not found (7), naming an invitation still pending"_test = [] {
        no_retries();
        Routes t;
        t.table = {{"GET repos/o/r/collaborators/newbie", refused(404)},
                   {"GET repos/o/r/invitations", ok(R"([{"id":9,"permissions":"triage","invitee":{"login":"newbie"}}])")}};
        auto r = gitany::core::member_get(t, *make("github"), tok(), repo({{"user", "newbie"}}));
        expect(fatal(!r));
        expect(eq(r.error().code, ErrCode::NotFound));
        expect(r.error().remedy.find("pending (id 9)") != std::string::npos) << r.error().remedy;
    };
}};
