// net: the transport seam — URL-credential guard, header injection, and the
// fake-transport flow the core tests build on.
import std;
import mcpplibs.mtest;

import gitany.auth;
import gitany.backend;
import gitany.config;
import gitany.net;

using namespace mcpplibs::mtest;
namespace {

struct FakeTransport final : gitany::net::Transport {
    std::vector<gitany::backend::Request> sent;
    gitany::backend::Result<gitany::backend::HttpResponseLike> next =
        gitany::backend::HttpResponseLike{200, "{}", true};

    gitany::backend::Result<gitany::backend::HttpResponseLike>
    send(const gitany::backend::Request& r) override {
        sent.push_back(r);
        return next;
    }
};

// Answers in turn, the last one for every request after it.
struct SeqTransport final : gitany::net::Transport {
    std::vector<gitany::backend::Request>         sent;
    std::deque<gitany::backend::HttpResponseLike> answers;

    gitany::backend::Result<gitany::backend::HttpResponseLike>
    send(const gitany::backend::Request& r) override {
        sent.push_back(r);
        auto a = answers.front();
        if (answers.size() > 1) answers.pop_front();
        return a;
    }
};

// The policy of the thread for one case: a short backoff, and what each retry said.
struct ShortBackoff {
    gitany::net::RetryPolicy saved = gitany::net::retry_policy();
    std::vector<std::string> said;
    ShortBackoff() {
        auto& p    = gitany::net::retry_policy();
        p.backoff  = std::chrono::milliseconds{1};
        p.on_retry = [this](const gitany::backend::Request&, const gitany::backend::Error& e, int, std::chrono::milliseconds) { said.push_back(e.message); };
    }
    ~ShortBackoff() { gitany::net::retry_policy() = saved; }
};

} // namespace

UTest net_suite{"net", [] {
    "an idempotent read that arrives cut short is read again, and the retry says how much arrived (gitany#25, #13)"_test = [] {
        ShortBackoff policy;
        SeqTransport t;
        gitany::backend::HttpResponseLike cut{200, "{\"half\":", false};
        cut.headers.emplace_back("Content-Length", "4096");
        t.answers = {cut, gitany::backend::HttpResponseLike{200, "{\"whole\":true}", true}};
        gitany::backend::Request plan;
        plan.url = "https://api.example.com/x";
        gitany::auth::ResolvedToken tok{"Authorization", "Bearer t"};
        tok.allowed_hosts = {"api.example.com"};
        auto r = gitany::net::send_authed(t, tok, plan);
        expect(fatal(static_cast<bool>(r)));
        expect(eq(r->body_complete, true));
        expect(eq(r->body, std::string("{\"whole\":true}")));
        expect(eq(t.sent.size(), std::size_t{2}));
        expect(fatal(eq(policy.said.size(), std::size_t{1})));
        expect(policy.said[0].find("truncated response") != std::string::npos) << policy.said[0];
        expect(policy.said[0].find("8 bytes read of 4096 declared") != std::string::npos) << policy.said[0];
        // the same without a credential (a public read)
        SeqTransport u;
        u.answers = {cut, gitany::backend::HttpResponseLike{200, "{}", true}};
        gitany::auth::ResolvedToken anon{};
        anon.anonymous = true;
        auto again = gitany::net::send_authed(u, anon, plan);
        expect(fatal(static_cast<bool>(again)));
        expect(eq(again->body_complete, true));
        expect(eq(u.sent.size(), std::size_t{2}));
    };

    "pause waits what it was asked, not less (a poll that wakes early polls too often)"_test = [] {
        for (const auto ms : {50, 300}) {
            const auto began = std::chrono::steady_clock::now();
            expect(eq(gitany::net::pause(std::chrono::milliseconds{ms}), true));
            const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
            expect(took >= ms - 5) << "asked for " << ms << " ms, waited " << took << " ms";
        }
    };

    "a cut-short answer that was never meant to carry a body (a redirect, a 204) is not read again"_test = [] {
        ShortBackoff policy;
        gitany::auth::ResolvedToken tok{"Authorization", "Bearer t"};
        tok.allowed_hosts = {"api.example.com"};
        for (const int status : {302, 204, 304}) {
            SeqTransport t;
            t.answers = {gitany::backend::HttpResponseLike{status, "", false}};
            gitany::backend::Request get;
            get.url             = "https://api.example.com/x";
            get.expect_redirect = true;
            auto r = gitany::net::send_authed(t, tok, get);
            expect(fatal(static_cast<bool>(r))) << status;
            expect(eq(t.sent.size(), std::size_t{1})) << status << ": sent once";
        }
    };

    "a write that arrives cut short is not sent again; a read that stays cut short is returned as it came, after the retries"_test = [] {
        ShortBackoff policy;
        gitany::auth::ResolvedToken tok{"Authorization", "Bearer t"};
        tok.allowed_hosts = {"api.example.com"};
        SeqTransport w;
        w.answers = {gitany::backend::HttpResponseLike{200, "{\"half\":", false}};
        gitany::backend::Request post;
        post.method = "POST";
        post.url    = "https://api.example.com/x";
        auto once = gitany::net::send_authed(w, tok, post);
        expect(fatal(static_cast<bool>(once)));
        expect(eq(once->body_complete, false));
        expect(eq(w.sent.size(), std::size_t{1})) << "a POST is never repeated: the first one may have been applied";
        // PUT and DELETE are repeated after a failed send, but not after an answer: this one arrived, and was applied
        for (const std::string method : {"PUT", "DELETE"}) {
            SeqTransport m;
            m.answers = {gitany::backend::HttpResponseLike{200, "{\"half\":", false}};
            gitany::backend::Request write;
            write.method = method;
            write.url    = "https://api.example.com/x";
            auto cut = gitany::net::send_authed(m, tok, write);
            expect(fatal(static_cast<bool>(cut))) << method;
            expect(eq(cut->body_complete, false)) << method;
            expect(eq(m.sent.size(), std::size_t{1})) << method << ": an answer that arrived cut short is not a reason to send a write twice";
        }

        SeqTransport g;
        g.answers = {gitany::backend::HttpResponseLike{200, "{\"half\":", false}};
        gitany::backend::Request get;
        get.url = "https://api.example.com/x";
        auto spent = gitany::net::send_authed(g, tok, get);
        expect(fatal(static_cast<bool>(spent)));
        expect(eq(spent->body_complete, false)) << "the caller that needs the body says so, as before";
        expect(eq(g.sent.size(), std::size_t{4})) << "one send and the policy's three retries";
        expect(eq(policy.said.size(), std::size_t{3}));
    };
    "a url carrying a credential parameter is refused before sending"_test = [] {
        FakeTransport t;
        gitany::backend::Request bad;
        bad.method = "POST";
        bad.url    = "https://gitee.com/api/v5/repos/a/b/releases?access_token=AAAAAAAAAAAAAAAAAAAA";
        auto g     = gitany::net::guard_url(bad);
        expect(!g);
        expect(eq(t.sent.size(), std::size_t{0}));
    };

    "a clean url passes the guard"_test = [] {
        gitany::backend::Request ok;
        ok.method = "GET";
        ok.url    = "https://api.gitcode.com/api/v5/repos/a/b";
        expect(static_cast<bool>(gitany::net::guard_url(ok)));
    };

    "send_authed injects the resolved header, nothing else changes"_test = [] {
        FakeTransport t;
        gitany::backend::Request plan;
        plan.method                  = "POST";
        plan.url                     = "https://api.gitcode.com/api/v5/orgs/o/repos";
        plan.headers["Content-Type"] = "application/json";
        gitany::auth::ResolvedToken tok{"Authorization", "Bearer SECRET"};
        tok.allowed_hosts = {"api.gitcode.com"};
        auto resp = gitany::net::send_authed(t, tok, plan);
        expect(static_cast<bool>(resp));
        expect(eq(t.sent.size(), std::size_t{1}));
        expect(eq(t.sent[0].headers.at("Authorization"), std::string("Bearer SECRET")));
        expect(eq(t.sent[0].headers.at("Content-Type"), std::string("application/json")));
    };

    "responses carry the truncation flag through (a fake must state it too)"_test = [] {
        FakeTransport t;
        t.next = gitany::backend::HttpResponseLike{200, "half", false};
        gitany::backend::Request plan;
        plan.url = "https://api.example.com/x";
        gitany::auth::ResolvedToken tok{"Authorization", "Bearer t"};
        tok.allowed_hosts = {"api.example.com"}; // a credential that may reach no host reaches none
        auto r            = gitany::net::send_authed(t, tok, plan);
        expect(static_cast<bool>(r));
        expect(eq(r->body_complete, false));
    };

    "one parser reads a URL's authority: scheme, host, port — or says why not"_test = [] {
        using gitany::backend::url_authority;
        const auto a = url_authority("HTTPS://API.Example.com:8443/x?y#z");
        expect(fatal(static_cast<bool>(a)));
        expect(eq(a->scheme, std::string("https")));
        expect(eq(a->host, std::string("api.example.com")));
        expect(eq(a->port, std::string("8443")));
        const auto b = url_authority("https://[::1]:8443/x");
        expect(fatal(static_cast<bool>(b)));
        expect(eq(b->host, std::string("[::1]")));
        expect(eq(b->port, std::string("8443")));
        const auto c = url_authority("https://api.github.com");
        expect(fatal(static_cast<bool>(c)));
        expect(eq(c->port, std::string{}));
        for (const std::string url : {"https://u:h@api.github.com/x", "https://api.github.com:44a/x", "https://api.github.com:/x", "api.github.com/x",
                                      "https://", "https://[::1/x", "git+ssh://git@github.com/o/r.git"})
            expect(fatal(!url_authority(url))) << url;
    };

    "a URL a second reader would take as another host never reaches the transport (userinfo, a port that is not a number, no scheme)"_test = [] {
        FakeTransport t;
        gitany::auth::ResolvedToken tok{"Authorization", "Bearer SECRET"};
        tok.allowed_hosts = {"api.github.com"};
        for (const std::string url : {"https://127.0.0.1:8443@api.github.com/user", "https://api.github.com:8443x/user", "api.github.com/user", "https://api.github.com:/user"}) {
            gitany::backend::Request r;
            r.url = url;
            auto refused = gitany::net::send_authed(t, tok, r);
            expect(fatal(!refused)) << url;
            expect(eq(refused.error().code, gitany::backend::ErrCode::Usage)) << url << ": " << refused.error().message;
        }
        expect(eq(t.sent.size(), std::size_t{0})) << "nothing was sent to any of them";
        // the same without a credential: the guard stands on every send path
        gitany::backend::Request r;
        r.url = "https://127.0.0.1:8443@api.github.com/user";
        expect(fatal(!gitany::net::send_plain(t, tok, r)));
        expect(eq(t.sent.size(), std::size_t{0}));
    };

    "a credential travels over https only"_test = [] {
        FakeTransport t;
        gitany::auth::ResolvedToken tok{"Authorization", "Bearer SECRET"};
        tok.allowed_hosts = {"api.github.com"};
        gitany::backend::Request r;
        r.url = "http://api.github.com/user";
        auto refused = gitany::net::send_authed(t, tok, r);
        expect(fatal(!refused));
        expect(eq(t.sent.size(), std::size_t{0}));
        expect(refused.error().message.find("https only") != std::string::npos) << refused.error().message;
    };

    "the declared hosts decide where a credential goes, whatever URL named them: the API's yes, the upload host's yes, any other no"_test = [] {
        FakeTransport t;
        gitany::auth::ResolvedToken tok{"Authorization", "Bearer SECRET"};
        tok.allowed_hosts = {"api.github.com", "uploads.github.com"};
        for (const std::string url : {"https://api.github.com/repos/o/r/releases/1/assets?name=a", "https://uploads.github.com/repos/o/r/releases/1/assets?name=a"}) {
            gitany::backend::Request r;
            r.method = "POST";
            r.url    = url;
            expect(fatal(static_cast<bool>(gitany::net::send_authed(t, tok, r)))) << url;
        }
        expect(eq(t.sent.size(), std::size_t{2})) << "both declared hosts received it";
        gitany::backend::Request elsewhere;
        elsewhere.method = "POST";
        elsewhere.url    = "https://objects.githubusercontent.com/repos/o/r/releases/1/assets";
        auto refused     = gitany::net::send_authed(t, tok, elsewhere);
        expect(fatal(!refused));
        expect(eq(t.sent.size(), std::size_t{2})) << "an undeclared host received nothing";
        expect(refused.error().message.find("api.github.com, uploads.github.com") != std::string::npos) << refused.error().message;
    };
    "a credential-free hop carries no credential, wherever its URL and headers came from: no credential header, no line break, not the token's value"_test = [] {
        FakeTransport t;
        gitany::auth::ResolvedToken tok{"PRIVATE-TOKEN", "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"};
        tok.secret        = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
        tok.allowed_hosts = {"gitlab.com"};
        const auto refused = [&](gitany::backend::Request r, std::string_view words) {
            auto out = gitany::net::send_plain(t, tok, r);
            expect(fatal(!out)) << "sent: a plain hop carried " << words;
            expect(eq(out.error().code, gitany::backend::ErrCode::Usage)) << out.error().message;
            expect(out.error().message.find(words) != std::string::npos) << out.error().message;
        };
        gitany::backend::Request r;
        r.url = "https://objects.example.com/put?Signature=abc";
        expect(fatal(static_cast<bool>(gitany::net::send_plain(t, tok, r)))) << "a clean plain hop goes";
        expect(eq(t.sent.size(), std::size_t{1}));
        // an answer named the credential header, in the platform's own spelling
        auto h = r;
        h.headers["PRIVATE-TOKEN"] = tok.secret;
        refused(h, "carries no 'PRIVATE-TOKEN' header");
        h.headers.clear();
        h.headers["Authorization"] = "Bearer " + tok.secret;
        refused(h, "carries no 'Authorization' header");
        // an answer named an innocent header with a line break in its value: the next header is its choosing
        h.headers.clear();
        h.headers["X-Ok"] = "1\r\nAuthorization: Bearer " + tok.secret;
        refused(h, "line break");
        // the token's value in an innocent header, or in the URL
        h.headers.clear();
        h.headers["X-Ok"] = "1 " + tok.secret;
        refused(h, "carries the token's value");
        h.headers.clear();
        h.url = "https://objects.example.com/put?x=" + tok.secret;
        refused(h, "URL carries the token's value");
        expect(eq(t.sent.size(), std::size_t{1})) << "nothing beyond the clean hop was sent";
        // the same guard on an authenticated send: a header line is one line there too
        gitany::auth::ResolvedToken gh{"Authorization", "Bearer " + tok.secret};
        gh.secret        = tok.secret;
        gh.allowed_hosts = {"api.github.com"};
        gitany::backend::Request a;
        a.url             = "https://api.github.com/repos/o/r/releases/1/assets";
        a.headers["X-Ok"] = "1\r\nX-Extra: 2";
        auto broken = gitany::net::send_authed(t, gh, a);
        expect(fatal(!broken));
        expect(broken.error().message.find("line break") != std::string::npos) << broken.error().message;
        // fail-closed: a credential that may reach no host reaches none
        gh.allowed_hosts.clear();
        a.headers.clear();
        auto nowhere = gitany::net::send_authed(t, gh, a);
        expect(fatal(!nowhere));
        expect(nowhere.error().message.find("declares no host") != std::string::npos) << nowhere.error().message;
        expect(eq(t.sent.size(), std::size_t{1})) << "nothing was sent for a refused request";
    };

    "the transport names itself on every request: a User-Agent is added, and one the caller named stays"_test = [] {
        std::map<std::string, std::string> h;
        gitany::net::detail::add_user_agent(h, "gitany/1.2.3");
        expect(eq(h.at("User-Agent"), std::string("gitany/1.2.3")));
        // `api -H` named it first, in a spelling of its own: the transport's is the default, not an override
        for (const std::string name : {"user-agent", "USER-AGENT", "User-Agent"}) {
            std::map<std::string, std::string> own{{name, "probe/1"}};
            gitany::net::detail::add_user_agent(own, "gitany/1.2.3");
            expect(eq(own.size(), std::size_t{1})) << name;
            expect(eq(own.at(name), std::string("probe/1"))) << name;
        }
        // nothing to name: nothing is added
        std::map<std::string, std::string> none;
        gitany::net::detail::add_user_agent(none, "");
        expect(eq(none.size(), std::size_t{0}));
        // and the seam a dry run reads names the header
        gitany::net::TinyTransport named(true, {}, "gitany/x");
        expect(eq(named.extra_header_names(), std::vector<std::string>{"User-Agent"}));
        gitany::net::TinyTransport silent;
        expect(eq(silent.extra_header_names().size(), std::size_t{0}));
    };
}};
