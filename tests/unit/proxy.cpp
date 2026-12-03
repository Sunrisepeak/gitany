// gitany.proxy — which proxy a request uses, and when NO_PROXY exempts it.
// The module is pure: no transport, no environment read of its own.
import std;
import mcpplibs.mtest;
import gitany.proxy;

using namespace mcpplibs::mtest;

namespace {

UTest proxy_suite{"proxy", [] {
    "NO_PROXY matches a host, a suffix, a port, * and whitespace"_test = [] {
        expect(eq(gitany::proxy::exempt("api.github.com", 443, "api.github.com"), true));
        expect(eq(gitany::proxy::exempt("api.github.com", 443, "github.com"), true));
        expect(eq(gitany::proxy::exempt("api.github.com", 443, ".github.com"), true));
        expect(eq(gitany::proxy::exempt("api.github.com", 443, "example.com, .GitHub.com"), true));
        expect(eq(gitany::proxy::exempt("api.github.com", 443, "api.github.com:8443"), false));
        expect(eq(gitany::proxy::exempt("api.github.com", 443, "api.github.com:443"), true));
        expect(eq(gitany::proxy::exempt("api.github.com", 443, "*"), true));
        expect(eq(gitany::proxy::exempt("notgithub.com", 443, "github.com"), false));
        expect(eq(gitany::proxy::exempt("api.github.com", 443, ""), false));
    };

    "a proxy URL is normalized, and socks is socks5h"_test = [] {
        std::string error;
        auto http = gitany::proxy::parse("http://127.0.0.1:7897", "HTTPS_PROXY", error);
        expect(fatal(http.has_value())) << error;
        expect(eq(http->url, std::string("http://127.0.0.1:7897")));
        expect(eq(http->display, std::string("http://127.0.0.1:7897")));
        auto socks = gitany::proxy::parse("socks://proxy.example:1080", "ALL_PROXY", error);
        expect(fatal(socks.has_value())) << error;
        expect(eq(socks->url, std::string("socks5h://proxy.example:1080")));
        expect(eq(socks->display, std::string("socks5h://proxy.example:1080")));
        // userinfo is for the transport, never for a message
        auto secret = gitany::proxy::parse("http://user:pass@proxy.example:3128", "HTTPS_PROXY", error);
        expect(fatal(secret.has_value())) << error;
        expect(eq(secret->display, std::string("http://proxy.example:3128")));
        expect(secret->display.find("pass") == std::string::npos);
    };

    "a bad proxy URL is refused, never a direct connection"_test = [] {
        std::string error;
        expect(!gitany::proxy::parse("", "HTTPS_PROXY", error));
        expect(!gitany::proxy::parse("proxy.example:3128", "HTTPS_PROXY", error));
        expect(!gitany::proxy::parse("ftp://proxy.example:21", "HTTPS_PROXY", error));
        expect(!gitany::proxy::parse("http://proxy.example:notaport", "HTTPS_PROXY", error));
        expect(!gitany::proxy::parse("http://proxy.example:99999", "HTTPS_PROXY", error));
        expect(!gitany::proxy::parse("http://:3128", "HTTPS_PROXY", error));
    };

    "for_url bypasses an exempt host and keeps the proxy for the rest"_test = [] {
        auto exempted = gitany::proxy::for_url("https://api.github.com/repos", "http://127.0.0.1:7897", "github.com", "HTTPS_PROXY");
        expect(fatal(exempted.has_value()));
        expect(!exempted->has_value());
        auto proxied = gitany::proxy::for_url("https://api.github.com/repos", "http://127.0.0.1:7897", "example.com", "HTTPS_PROXY");
        expect(fatal(proxied.has_value()));
        expect(proxied->has_value());
        expect(eq((*proxied)->display, std::string("http://127.0.0.1:7897")));
        auto none = gitany::proxy::for_url("https://api.github.com/repos", "", "", "HTTPS_PROXY");
        expect(fatal(none.has_value()));
        expect(!none->has_value());
    };
}};

} // namespace
