// gitany.net — the ONE place a credential touches a request.
//
// Invariants enforced here, in one place, because they are structural
// (design §8.2): a request whose URL carries a URL-parameter
// credential is refused before it is sent; the auth header is injected from
// the resolved account — never baked into a plan by a backend partition; a
// request that carries the credential does not follow redirects (tinyhttps
// re-sends every header to whatever host a Location names, which would hand
// the token to a third party); a pre-signed upload (authed=false) never sees
// the header); a credential reaches only the hosts its platform declares
// (`allowed_hosts`: a plan, an api url or a mirror step cannot send it
// elsewhere), over https only, and every URL is read by the one parser
// (`backend::url_authority`): a URL a second reader could take as another
// host is refused before anything is sent; and no request body carries the
// token's value (a paste of the token into a title or a comment is refused,
// not sent).
//
// one HttpClient per thread (tinyhttps pools keep-alive connections
// inside a client; the first implementation built one per request and paid a TLS handshake each
// time); the answer carries the platform's headers (Link, X-Next-Page,
// X-RateLimit-*, Retry-After) for pagination and the limiter; the HTTP
// status → error class mapping of design §5.2 lives here, once.

export module gitany.net;

import std;
import gitany.auth;
import gitany.backend;
import gitany.proxy;
import gitany.sanitize;
import mcpplibs.mwrap.xxhash;
import mcpplibs.tinyhttps;

namespace tinyhttps = mcpplibs::tinyhttps;

export namespace gitany::net {

// What a streamed download left: the status, the bytes written, how long it took.
struct Downloaded {
    int           status     = 0;
    std::uint64_t bytes      = 0;
    long          elapsed_ms = 0;
};

// The seam tests fake. Real transport goes through mcpplibs.tinyhttps.
class Transport {
public:
    virtual ~Transport() = default;
    virtual backend::Result<backend::HttpResponseLike> send(const backend::Request& r) = 0;
    // A credential-free GET streamed to `to` (design §7.8): the bytes never sit
    // in memory whole, so an asset is bounded by the platform, not by gitany.
    // This default reads through send() and writes what it got: the fakes'.
    virtual backend::Result<Downloaded> download(const backend::Request& r, const std::filesystem::path& to) {
        auto out = send(r);
        if (!out) return std::unexpected(out.error());
        if (!out->body_complete)
            return std::unexpected(backend::Error{backend::ErrCode::Remote, "the download ended before its last byte", "retry", out->status});
        std::ofstream f(to, std::ios::binary | std::ios::trunc);
        f.write(out->body.data(), static_cast<std::streamsize>(out->body.size()));
        if (!f) return std::unexpected(backend::Error{backend::ErrCode::Usage, std::format("cannot write {}", to.string()), "pass a writable path"});
        return Downloaded{out->status, out->body.size(), out->elapsed_ms};
    }
    // What a request WOULD be, for --dry-run: the transport's own header
    // names, the ones no plan carries (TinyTransport's is User-Agent).
    virtual std::vector<std::string> extra_header_names() const { return {}; }
    // Whether send() streams a request's body_file itself. A transport that
    // does not (the fakes) is handed the file's bytes in `body` instead.
    virtual bool streams_body_file() const { return false; }
};

// The largest body `send()` will hold: a release asset bigger than this is
// read as truncated and reported as such, never hashed from half its bytes.
inline constexpr std::int64_t max_body_bytes = 256ll * 1024 * 1024;

// --- the command's deadline (design §7.4) -------------------------------------------------------
//
// One bound for the whole command, `--timeout` / GITANY_TIMEOUT: when it passes,
// every request in flight is abandoned through tinyhttps's stop token and every
// later one is refused at once, so a pool's workers end too. It is apart from
// the per-read bound (`[http] timeout`), which a transfer that keeps moving
// never meets.
struct Deadline {
    std::stop_source                 source;
    std::chrono::seconds             limit{0};
    std::mutex                       mutex;
    std::condition_variable_any      wake;
    bool                             done = false;
    // Declared last, destroyed first: its stop ends the wait, then it joins.
    std::optional<std::jthread>      watch;
};

inline Deadline& deadline() {
    static Deadline d;
    return d;
}

// The token every send carries; never stopped while no deadline is armed.
inline std::stop_token command_stop() { return deadline().source.get_token(); }

inline bool deadline_passed() { return deadline().source.stop_requested(); }

// Arms the deadline once; a second call, or a limit of 0, changes nothing.
inline void arm_deadline(std::chrono::seconds limit) {
    auto& d = deadline();
    if (limit.count() <= 0 || d.watch) return;
    d.limit = limit;
    d.watch.emplace([&d, limit](std::stop_token own) {
        std::unique_lock lock(d.mutex);
        if (!d.wake.wait_for(lock, own, limit, [&d] { return d.done; }) && !own.stop_requested()) d.source.request_stop();
    });
}

// Ends the watch at the command's end, so the process does not wait for it.
inline void disarm_deadline() {
    auto& d = deadline();
    if (!d.watch) return;
    {
        std::lock_guard lock(d.mutex);
        d.done = true;
    }
    d.wake.notify_all();
    d.watch.reset();
}

inline backend::Error deadline_error(std::string_view what) {
    return backend::Error{backend::ErrCode::Timeout,
                          std::format("{} — the command's deadline of {}s passed", what, deadline().limit.count()),
                          "raise --timeout / GITANY_TIMEOUT, or 0 for none; a transfer is bounded by its idle time ([http] timeout) instead"};
}

// Waits `wait` unless the deadline passes first; false when it did.
inline bool pause(std::chrono::milliseconds wait) {
    std::mutex                  m;
    std::condition_variable_any cv;
    std::unique_lock            lock(m);
    cv.wait_for(lock, command_stop(), wait, [] { return false; });
    return !deadline_passed();
}

// The host of a URL as a send reads it — through the one parser, so a URL
// that parser refuses (userinfo, a port that is not a number) has no host
// here either, and a request to it is refused before that matters.
inline std::string host_of(std::string_view url) {
    const auto a = backend::url_authority(url);
    return a ? a->host : std::string{};
}

// Seconds until the platform's Retry-After: a number of seconds, or an HTTP
// date; 0 when absent or unreadable.
inline std::chrono::seconds retry_after(const std::string& value) {
    if (value.empty()) return {};
    if (const long secs = std::atol(value.c_str()); secs > 0 && value.find_first_not_of("0123456789") == std::string::npos)
        return std::chrono::seconds(secs);
    std::tm tm{};
    if (std::sscanf(value.c_str(), "%*[^,], %d-%3[a-zA-Z]-%d %d:%d:%d", &tm.tm_mday, nullptr, &tm.tm_year, &tm.tm_hour, &tm.tm_min, &tm.tm_sec) >= 5)
        return std::chrono::seconds(60); // an HTTP date: the common "retry in a minute"
    return {};
}

// "issues=write; pull_requests=read" -> "Issues (write), Pull Requests (read)": the
// platform's words, said as a person reads them. A shape that is not
// `resource=permission` is left as the platform spelled it.
inline std::string spoken_permissions(const std::string& stated) {
    std::string out;
    for (const auto part : std::views::split(stated, ';')) {
        std::string item(part.begin(), part.end());
        const auto eq = item.find('=');
        if (eq == std::string::npos) continue;
        const auto first = item.find_first_not_of(' ');
        std::string resource = item.substr(first == std::string::npos ? 0 : first, eq - (first == std::string::npos ? 0 : first));
        bool upper = true;
        for (auto& c : resource) {
            if (c == '_') {
                c = ' ';
                upper = true;
            } else {
                c = upper ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                upper = false;
            }
        }
        if (resource.empty()) continue;
        auto right = item.substr(eq + 1);
        if (const auto comma = right.find(','); comma != std::string::npos) right = right.substr(0, comma);
        out += (out.empty() ? "" : ", ") + resource + " (" + right + ")";
    }
    return out.empty() ? stated : out;
}



// The class of a non-2xx answer (design §5.2; the platform decides only
// which 403 is rate limiting, through its rate-limit headers). One place: the
// real transport and every fake classify through it, so a test's 404 is the
// same not_found a platform's is.
inline backend::Error classify(const backend::Request& r, const backend::HttpResponseLike& out) {
    using backend::ErrCode;
    const auto answer  = backend::parse_json(out.body);
    const auto message = backend::jstr(answer, "message");
    backend::Error e;
    e.http    = out.status;
    e.message = std::format("{} {} -> {}", r.method, sanitize::redact_url(r.url), out.status);
    if (!message.empty()) e.message += std::format(": {}", message);
    // GitHub states why it refused a request's content in `errors[].message`
    // ("must be a collaborator", measured 2026-12-04 on a pull request create),
    // where `message` says only "Validation Failed". Each is a short fact of the
    // platform's; at most three, each bounded, all through the sanitizer.
    if (answer.is_object() && answer.contains("errors") && answer["errors"].is_array()) {
        int shown = 0;
        for (const auto& item : answer["errors"]) {
            const auto why = item.is_object() ? backend::jstr(item, "message") : std::string{};
            if (why.empty() || shown == 3) continue;
            e.message += std::format("{} {}", shown == 0 ? " —" : ";", sanitize::scrub(why.substr(0, 200)));
            ++shown;
        }
    }
    const bool rate_limited_403 = out.status == 403 && out.header("X-RateLimit-Remaining") == "0";
    switch (out.status) {
    case 401:
        e.code   = ErrCode::Auth;
        e.remedy = "check the token's validity and scopes: gitany auth test <account>";
        break;
    case 407:
        e.code   = ErrCode::Auth;
        e.remedy = "the proxy requires authentication: put user:password in HTTPS_PROXY (config [http] proxy), never on argv";
        break;
    case 429:
    case 403:
        if (out.status == 429 || rate_limited_403) {
            e.code         = ErrCode::RateLimit;
            e.rate_limited = true;
            e.retry_after  = retry_after(out.header("Retry-After"));
            if (e.retry_after.count() == 0 && out.status == 403) e.retry_after = std::chrono::seconds(60);
            e.remedy = std::format("retry after {}s, or add an account to the pool (--pool)", e.retry_after.count());
        } else {
            e.code   = ErrCode::Remote;
            e.remedy = "the token lacks the permission for this; gitany auth test <account> shows what it has";
            // The platform says which (github: "issues=write; pull_requests=write", measured
            // 2026-12-03 on every refusal of a read-only token): the remedy names them.
            if (!r.permissions_header.empty()) {
                const auto stated = out.header(r.permissions_header);
                if (!stated.empty()) {
                    e.permissions = stated;
                    e.remedy     = "the token lacks " + spoken_permissions(stated) + ": add them to the token, then `gitany auth test <account>`";
                }
            }
        }
        break;
    case 404:
        e.code   = ErrCode::NotFound;
        e.remedy = "check the owner/repo/tag; gitany <noun> list -R owner/repo";
        break;
    case 409:
        e.code   = ErrCode::Conflict;
        e.remedy = "it already exists; gitany <noun> get, or pass --on-exists skip";
        break;
    case 400:
    case 422:
        e.code   = ErrCode::Remote;
        e.remedy = "the platform refused the request's content; gitany <noun> create --dry-run shows what would be sent";
        break;
    default:
        if (out.status >= 300 && out.status < 400) {
            e.code   = ErrCode::Remote;
            e.remedy = "a redirect is not followed with a credential; call the platform's own API host";
        } else {
            e.code   = ErrCode::Remote;
            e.remedy = out.status == 0 ? "is the host reachable, and is the scheme https? (GITANY_TLS_VERIFY=0 for a test CA)"
                                       : "the platform failed; an idempotent request was retried, this one was not";
            // A request that may have been applied before the failure left
            // the remote state unknown (design §7.5).
            e.uncertain = !r.idempotent() && (out.status == 0 || out.status == 408 || out.status >= 500);
        }
    }
    return e;
}


namespace detail {

// The one header the transport adds of its own. GitHub's REST API refuses a
// request without a User-Agent: measured 2026-12-03, `GET /user` with a valid
// token answered 403 — "Request forbidden by administrative rules. Please
// make sure your request has a User-Agent header" — and the same request
// with the header 200; tinyhttps sends none. A User-Agent the caller named
// (`api -H`, in any spelling of the name) stays: this one is the default.
inline void add_user_agent(std::map<std::string, std::string>& headers, std::string_view user_agent) {
    if (user_agent.empty()) return;
    const auto is_user_agent = [](std::string_view name) {
        return name.size() == 10 && std::ranges::equal(name, std::string_view{"User-Agent"}, [](unsigned char a, unsigned char b) {
                   return std::tolower(a) == std::tolower(b);
               });
    };
    for (const auto& [name, _] : headers)
        if (is_user_agent(name)) return;
    headers.emplace("User-Agent", std::string(user_agent));
}

} // namespace detail

// tinyhttps-backed transport. Response fields land in the backend layer's own
// vocabulary (no platform detail leaks past this seam).
class TinyTransport final : public Transport {
public:
    // Verification off is a recorded degradation the CLI must announce (a
    // self-managed instance behind a private CA, the loopback fake in tests);
    // it is never the transport's own decision. `timeout` is the config's
    // [http] timeout in seconds: how long one read or write waits for progress
    // (tinyhttps 0.3.7 bounds every recv and send with it, inside a TLS record
    // too), and at most 10 s of it to connect (0: the library's own, 10 s to
    // connect and 60 s to read).
    // `user_agent` is what every request names itself with — the CLI hands in
    // `gitany/<version>`, the transport does not know the program's version;
    // empty adds none.
    explicit TinyTransport(bool verify_tls = true, std::chrono::seconds timeout = {}, std::string user_agent = {},
                           std::string proxy = {}, std::string no_proxy = {}, std::string proxy_source = "HTTPS_PROXY")
        : verify_tls_(verify_tls), timeout_(timeout), user_agent_(std::move(user_agent)), proxy_(std::move(proxy)),
          no_proxy_(std::move(no_proxy)), proxy_source_(std::move(proxy_source)) {}

    std::vector<std::string> extra_header_names() const override {
        return user_agent_.empty() ? std::vector<std::string>{} : std::vector<std::string>{"User-Agent"};
    }

    bool streams_body_file() const override { return true; }

    backend::Result<Downloaded> download(const backend::Request& r, const std::filesystem::path& to) override {
        std::string display;
        auto        client = client_for(r, display);
        if (!client) return std::unexpected(client.error());
        if (deadline_passed()) return std::unexpected(deadline_error(std::format("GET {}", sanitize::redact_url(r.url))));
        const auto began = std::chrono::steady_clock::now();
        auto       res   = (*client)->download_to_file(r.url, to, nullptr, nullptr, command_stop());
        const long ms    = static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count());
        if (res.cancelled) return std::unexpected(deadline_error(std::format("GET {}", sanitize::redact_url(r.url))));
        if (res.writeFailed)
            return std::unexpected(backend::Error{backend::ErrCode::Usage, std::format("cannot write {}: {}", to.string(), res.error),
                                                  "pass a writable path with room for the file"});
        if (res.statusCode < 200 || res.statusCode >= 300) {
            backend::HttpResponseLike seen;
            seen.status = res.statusCode;
            auto e      = classify(r, seen);
            if (res.statusCode == 0 && !res.error.empty()) e.message += ": " + res.error;
            return std::unexpected(e);
        }
        if (!res.error.empty())
            return std::unexpected(backend::Error{backend::ErrCode::Remote, std::format("GET {} — {}", sanitize::redact_url(r.url), res.error),
                                                  "retry: the download ended before its last byte", res.statusCode});
        return Downloaded{res.statusCode, static_cast<std::uint64_t>(res.bytesWritten), ms};
    }

    backend::Result<backend::HttpResponseLike> send(const backend::Request& r) override {
        std::string proxy_display;
        auto        acquired = client_for(r, proxy_display);
        if (!acquired) return std::unexpected(acquired.error());
        auto& client = *acquired;
        tinyhttps::HttpRequest req;
        if (r.method == "GET") req.method = tinyhttps::Method::GET;
        else if (r.method == "POST") req.method = tinyhttps::Method::POST;
        else if (r.method == "PUT") req.method = tinyhttps::Method::PUT;
        else if (r.method == "DELETE") req.method = tinyhttps::Method::DELETE_;
        else if (r.method == "PATCH") req.method = tinyhttps::Method::PATCH;
        else if (r.method == "HEAD") req.method = tinyhttps::Method::HEAD;
        req.url     = r.url;
        req.headers = r.headers;
        detail::add_user_agent(req.headers, user_agent_);
        req.body    = r.body;
        if (!r.body_file.empty()) {
            // what precedes, the file, what follows: read as they are sent (tinyhttps 0.3.7)
            std::error_code ec;
            const auto      size = std::filesystem::file_size(r.body_file, ec);
            auto            in   = std::make_shared<std::ifstream>(r.body_file, std::ios::binary);
            if (ec || !*in)
                return std::unexpected(backend::Error{backend::ErrCode::Usage, std::format("{} cannot be read", r.body_file), "pass a readable file"});
            const auto head = std::make_shared<std::string>(std::move(req.body));
            const auto tail = std::make_shared<std::string>(r.body_tail);
            const auto file = static_cast<std::int64_t>(size);
            req.body.clear();
            req.bodySource = tinyhttps::BodySource{
                static_cast<std::int64_t>(head->size()) + file + static_cast<std::int64_t>(tail->size()),
                [head, tail, in, file](std::int64_t offset, std::span<char> out) -> std::int64_t {
                    const auto h = static_cast<std::int64_t>(head->size());
                    if (offset < h) {
                        const auto n = std::min<std::int64_t>(h - offset, static_cast<std::int64_t>(out.size()));
                        std::memcpy(out.data(), head->data() + offset, static_cast<std::size_t>(n));
                        return n;
                    }
                    if (offset < h + file) {
                        in->clear();
                        in->seekg(offset - h);
                        const auto want = std::min<std::int64_t>(h + file - offset, static_cast<std::int64_t>(out.size()));
                        in->read(out.data(), static_cast<std::streamsize>(want));
                        const auto got = in->gcount();
                        return got > 0 ? static_cast<std::int64_t>(got) : -1;
                    }
                    const auto at = offset - h - file;
                    const auto n  = std::min<std::int64_t>(static_cast<std::int64_t>(tail->size()) - at, static_cast<std::int64_t>(out.size()));
                    if (n <= 0) return -1;
                    std::memcpy(out.data(), tail->data() + at, static_cast<std::size_t>(n));
                    return n;
                }};
        }

        if (deadline_passed()) return std::unexpected(deadline_error(std::format("{} {}", r.method, sanitize::redact_url(r.url))));
        const auto began = std::chrono::steady_clock::now();
        auto       resp  = client->send(req, command_stop());
        if (resp.cancelled) return std::unexpected(deadline_error(std::format("{} {}", r.method, sanitize::redact_url(r.url))));

        backend::HttpResponseLike out;
        out.status        = resp.statusCode;
        out.body          = std::move(resp.body);
        out.body_complete = resp.bodyComplete;
        out.elapsed_ms    = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
        for (const auto& [k, v] : resp.headers) out.headers.emplace_back(k, v);
        // A raw-byte stream asked for the redirect itself: the 3xx is the
        // answer, and the credential-free fetch of Location happens in core.
        const bool redirect_is_the_answer = r.expect_redirect && out.status >= 300 && out.status < 400;
        if (!resp.ok() && !redirect_is_the_answer) {
            auto e = classify(r, out);
            // No answer at all: the client's own reason ("Connection failed", "no CA certificate
            // bundle found ...") is the only fact there is; it is the client's text, not a platform's
            if (out.status == 0 && !resp.statusText.empty()) e.message += ": " + sanitize::scrub(std::string_view(resp.statusText).substr(0, 200));
            // tinyhttps puts the path in its text when a CA file cannot be read
            // or holds no certificate; say which knob, before anyone turns verification off
            if (out.status == 0 && !proxy_display.empty())
                e.remedy = std::format("the proxy {} could not reach {}: check {} / NO_PROXY", proxy_display, r.url, proxy_source_);
            else if (out.status == 0 && !r.ca_file.empty() && resp.statusText.find(r.ca_file) != std::string::npos)
                e.remedy = std::format("the CA file '{}' cannot be read or holds no certificate; fix it ([host.<name>] ca_file / GITANY_CA_FILE)", r.ca_file);
            // an image with no root store (openkal on Windows reads none) fails before it adds
            // the extra CA; the roots are then named in SSL_CERT_FILE
            else if (out.status == 0 && resp.statusText.find("no CA certificate bundle") != std::string::npos)
                e.remedy = "this image carries no root store: name a PEM of roots in SSL_CERT_FILE (a private CA: [host.<name>] ca_file / "
                           "GITANY_CA_FILE adds to those roots); GITANY_TLS_VERIFY=0 for a test CA";
            return std::unexpected(e);
        }
        return out;
    }

    // The client of this thread for a request's redirect policy, CA file and
    // proxy; `proxy_display` names the proxy for a remedy. One client per
    // thread, per redirect policy and per CA file: a client owns a connection
    // pool and is not synchronized (tinyhttps), and its config is fixed at
    // construction. Kept across requests, a keep-alive connection spares the
    // next request its handshake.
    backend::Result<tinyhttps::HttpClient*> client_for(const backend::Request& r, std::string& proxy_display) {
        // NO_PROXY is per target: a proxy that exempts this host is not used,
        // and an unreadable proxy URL is refused before a byte is sent.
        std::string proxy_url;
        if (!proxy_.empty()) {
            const auto chosen = proxy::for_url(r.url, proxy_, no_proxy_, proxy_source_);
            if (!chosen)
                return std::unexpected(backend::Error{backend::ErrCode::Usage, "proxy: " + chosen.error(),
                                                      "fix [http] proxy / HTTPS_PROXY (http, https, socks5, socks5h), or add the host to NO_PROXY"});
            if (*chosen) {
                proxy_url     = (*chosen)->url;
                proxy_display = (*chosen)->display;
            }
        }
        tinyhttps::HttpClientConfig cfg;
        cfg.maxRedirects         = r.follow_redirects ? 3 : 0;
        cfg.maxResponseBodyBytes = max_body_bytes;
        cfg.verifySsl            = verify_tls_;
        cfg.extraCaFile          = r.ca_file; // trusted beside the system's roots (design §8.5)
        if (!proxy_url.empty()) cfg.proxy = proxy_url; // CONNECT for https targets; SOCKS for socks5
        if (timeout_ > std::chrono::seconds::zero()) {
            const auto ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(timeout_).count());
            cfg.readTimeoutMs    = ms;
            cfg.connectTimeoutMs = std::min(ms, 10000);
        }
        const int slot = r.follow_redirects ? 1 : 0;
        thread_local std::map<std::string, std::optional<tinyhttps::HttpClient>> clients[2];
        const std::string client_key = r.ca_file + "\n" + proxy_url;
        auto&      client = clients[slot][client_key];
        if (!client) client.emplace(cfg);
        return &*client;
    }

private:
    bool                verify_tls_;
    std::chrono::seconds timeout_;
    std::string          user_agent_;
    std::string          proxy_;
    std::string          no_proxy_;
    std::string          proxy_source_;
};

namespace detail {

// The whole body of a request whose bytes are in a file, for a transport that
// does not stream: what precedes, the file, what follows.
inline backend::Result<backend::Request> materialized(backend::Request r) {
    if (r.body_file.empty()) return r;
    std::ifstream in(r.body_file, std::ios::binary);
    if (!in) return std::unexpected(backend::Error{backend::ErrCode::Usage, std::format("{} cannot be read", r.body_file), "pass a readable file"});
    r.body.append(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    r.body += r.body_tail;
    r.body_file.clear();
    r.body_tail.clear();
    return r;
}

inline backend::Result<backend::HttpResponseLike> send_body(Transport& transport, const backend::Request& r) {
    if (r.body_file.empty() || transport.streams_body_file()) return transport.send(r);
    auto whole = materialized(r);
    if (!whole) return std::unexpected(whole.error());
    return transport.send(*whole);
}

} // namespace detail

// The retry policy of the thread (design §7.4): idempotent requests are retried
// on 408/429/5xx and transport failures, `retries` times at most, after
// `backoff`·2^n plus a jitter of 0–50% — or the platform's Retry-After when it
// asks for longer. A pool's job runs with retries off: the pool retries jobs
// itself (design §7.2), and two layers would multiply. Non-idempotent requests
// are never retried here: a repeated POST is a duplicate.
struct RetryPolicy {
    int                         retries = 3;
    std::chrono::milliseconds   backoff{500};
    // Called before each retry (the request event of design §5.3 says why).
    std::function<void(const backend::Request&, const backend::Error&, int attempt, std::chrono::milliseconds after)> on_retry;
};

inline RetryPolicy& retry_policy() {
    thread_local RetryPolicy policy;
    return policy;
}

namespace detail {

inline std::chrono::milliseconds backoff_for(const RetryPolicy& p, int attempt, const backend::Error& e) {
    const auto base = p.backoff.count() * (1 << attempt);
    // 0 or half, from the clock: the spread two retrying callers need, no <random>
    const auto jitter = base / 2 * (std::chrono::steady_clock::now().time_since_epoch().count() & 1);
    auto wait = std::chrono::milliseconds(base + jitter);
    if (e.retry_after > wait) wait = e.retry_after; // the platform asked for longer
    return wait;
}

// A read that ended before its last byte, as an error the retry loop can name: the
// bytes that arrived and, when the platform declared one, the length it promised.
// The request itself was sent and answered, so this is not a transport failure
// to the transport — it is one to whoever must act on the body (design §7.4).
inline backend::Error truncated_answer(const backend::HttpResponseLike& r) {
    const auto declared = r.header("Content-Length");
    return backend::Error{backend::ErrCode::Remote,
                          std::format("truncated response: {} bytes read{}", r.body.size(),
                                      declared.empty() ? std::string{} : std::format(" of {} declared", declared)),
                          "retry", r.status};
}

// Whether a cut-short answer is read again: a GET, with attempts left. Not "idempotent" in
// `Request::idempotent()`'s wider sense (PUT and DELETE are, for a failed send): a write
// whose answer was cut short was most likely applied, and sending it again would trade a
// truncated success for a 404 or a 405 that hides it. Everything else keeps today's outcome —
// the answer is returned with `body_complete` false, and the caller that needs the body says so.
inline bool read_again(const RetryPolicy& p, const backend::Request& r, const backend::Result<backend::HttpResponseLike>& out, int attempt) {
    // an answer that carries a body: a redirect, a 204 and a 304 say what they say without one
    return out && !out->body_complete && r.method == "GET" && attempt < p.retries && out->status >= 200 && out->status < 300 && out->status != 204;
}

} // namespace detail

// The guard: a URL that names a credential parameter never leaves the tool,
// and neither does one a second reader could read as another host (userinfo
// in the authority, a port that is not a number). This is the
// structural half of the URL-credential leak prevention; the textual half
// lives in gitany.sanitize. Every send path passes here, credential or none.
backend::Result<std::monostate> guard_url(const backend::Request& r) {
    if (auto a = backend::url_authority(r.url); !a)
        return std::unexpected(backend::Error{
            backend::ErrCode::Usage,
            std::format("{} — {}", sanitize::redact_url(r.url), a.error()),
            "an API URL is https://<host>[:<port>]/… with no userinfo"});
    static const std::regex cred(R"((access[_-]?token|token|secret|api[_-]?key)=)", std::regex::icase);
    if (std::regex_search(r.url, cred))
        return std::unexpected(backend::Error{
            backend::ErrCode::Usage,
            sanitize::redact_url(r.url) + " — request URL carries a credential parameter",
            "credentials travel in headers only; this request shape is a bug"});
    return std::monostate{};
}

// A header is one line. A value with a CR, an LF or a NUL would end that line and
// start another — a header of a platform answer's choosing on a credential-free
// hop (tinyhttps writes values raw). Every send passes here,
// whatever built the request: a row, a file's step, `api -H`.
inline backend::Result<std::monostate> guard_headers(const backend::Request& r) {
    const auto line_break = [](std::string_view s) { return s.find_first_of("\r\n") != std::string_view::npos || s.find('\0') != std::string_view::npos; };
    for (const auto& [name, value] : r.headers) {
        if (line_break(name) || name.find(':') != std::string::npos)
            return std::unexpected(backend::Error{backend::ErrCode::Usage, std::format("a header name is not a name: {}", sanitize::scrub(name)),
                                                "a header name is a token; the value follows the colon"});
        if (line_break(value))
            return std::unexpected(backend::Error{backend::ErrCode::Usage,
                std::format("the '{}' header's value holds a line break", sanitize::scrub(name)),
                "an answer that names such a header is hostile; gitany platforms show states the step's headers_from"});
    }
    return std::monostate{};
}

// Authenticated send: guard, the credential's own three guards (scheme, host
// and body), inject header, transport.
backend::Result<backend::HttpResponseLike> send_authed(Transport& transport, const auth::ResolvedToken& token,
                                                       const backend::Request& plan) {
    if (auto g = guard_url(plan); !g) return std::unexpected(g.error());
    if (token.anonymous) {
        // nothing to inject and nothing to guard: the request is a public read,
        // retried as any idempotent read is
        if (auto g = guard_headers(plan); !g) return std::unexpected(g.error());
        backend::Request r = plan;
        r.follow_redirects = false;
        const auto& policy = retry_policy();
        for (int attempt = 0;; ++attempt) {
            auto       out       = detail::send_body(transport, r);
            const bool cut       = detail::read_again(policy, r, out, attempt);
            const bool retryable = cut || (!out && out.error().code != backend::ErrCode::Timeout && r.idempotent() && attempt < policy.retries &&
                                           (out.error().http == 0 || out.error().http == 408 || out.error().http == 429 || out.error().http >= 500));
            if (!retryable) return out;
            const auto why  = cut ? detail::truncated_answer(*out) : out.error();
            const auto wait = detail::backoff_for(policy, attempt, why);
            if (policy.on_retry) policy.on_retry(r, why, attempt + 1, wait);
            if (!pause(wait)) return std::unexpected(deadline_error(std::format("{} {}", r.method, sanitize::redact_url(r.url))));
        }
    }
    const auto authority = backend::url_authority(plan.url);
    if (authority->scheme != "https")
        // On another scheme the credential is text on the wire, wherever the
        // host is; an instance behind a private CA is still https.
        return std::unexpected(backend::Error{
            backend::ErrCode::Usage,
            std::format("{} — the scheme is {}, and a credential travels over https only", sanitize::redact_url(plan.url), authority->scheme),
            "name the host as https://<host> (a private CA: [host.<name>] ca_file / GITANY_CA_FILE; for a test double, GITANY_TLS_VERIFY=0)"});
    if (!token.allowed_hosts.empty() && std::ranges::find(token.allowed_hosts, authority->host) == token.allowed_hosts.end()) {
        std::string all;
        for (const auto& h : token.allowed_hosts) all += (all.empty() ? "" : ", ") + h;
        return std::unexpected(backend::Error{
            backend::ErrCode::Usage,
            std::format("account '{}' may send its credential to {} only, not {}", token.account, all, authority->host),
            "pass --account with an account of that platform, or declare the host under [host.<name>]"});
    }
    if (token.allowed_hosts.empty()) // fail-closed: a credential with no host it may reach reaches none
        return std::unexpected(backend::Error{
            backend::ErrCode::Usage, std::format("account '{}' declares no host its credential may reach", token.account),
            "an account names its host; a platform file names its hosts"});
    if (auto g = guard_headers(plan); !g) return std::unexpected(g.error());
    if (token.secret.size() >= 8 && plan.body.find(token.secret) != std::string::npos)
        return std::unexpected(backend::Error{
            backend::ErrCode::Usage, "the request body carries the token's value",
            "remove the token from the text (a title, a body, a comment), then repeat"});
    backend::Request r = plan;
    r.headers[token.header_name] = token.header_value;
    r.follow_redirects           = false; // the credential stays on the platform's host
    r.ca_file                    = token.ca_file; // the account's private CA, if it names one
    r.permissions_header         = token.permissions_header; // what a refusal's permissions header is called
    const auto& policy = retry_policy();
    for (int attempt = 0;; ++attempt) {
        auto out = detail::send_body(transport, r);
        if (!out) {
            // a request that may have been applied before the failure left the
            // remote state unknown (design §7.5): the real request decides
            auto e       = out.error();
            const bool maybe = e.http == 0 || e.http == 408 || e.http >= 500;
            e.uncertain = maybe && !r.idempotent();
            out = std::unexpected(e);
        }
        const bool cut       = detail::read_again(policy, r, out, attempt);
        const bool retryable = cut || (!out && out.error().code != backend::ErrCode::Timeout && r.idempotent() && attempt < policy.retries &&
                                       (out.error().http == 0 || out.error().http == 408 || out.error().http == 429 || out.error().http >= 500));
        if (!retryable) return out;
        const auto why  = cut ? detail::truncated_answer(*out) : out.error();
        const auto wait = detail::backoff_for(policy, attempt, why);
        if (policy.on_retry) policy.on_retry(r, why, attempt + 1, wait);
        if (!pause(wait)) return std::unexpected(deadline_error(std::format("{} {}", r.method, sanitize::redact_url(r.url))));
    }
}

// Credential-free send: the guard still applies (a plan is never trusted to be
// clean), no header is injected. Pre-signed uploads and public downloads. The
// credential is known to the caller, so it is named here: a plain hop that
// carries it — as a credential header, in a header's value, in its URL — is
// refused, wherever the hop's URL came from (an answer names it).
backend::Result<std::monostate> guard_plain(const auth::ResolvedToken& token, const backend::Request& plan);

backend::Result<backend::HttpResponseLike> send_plain(Transport& transport, const auth::ResolvedToken& token, const backend::Request& plan) {
    if (auto g = guard_plain(token, plan); !g) return std::unexpected(g.error());
    return detail::send_body(transport, plan);
}

// The same hop, streamed to a file (design §7.8): the guards of send_plain, then
// the bytes go to `to` as they arrive.
backend::Result<Downloaded> download_plain(Transport& transport, const auth::ResolvedToken& token, const backend::Request& plan,
                                           const std::filesystem::path& to) {
    if (auto g = guard_plain(token, plan); !g) return std::unexpected(g.error());
    return transport.download(plan, to);
}

backend::Result<std::monostate> guard_plain(const auth::ResolvedToken& token, const backend::Request& plan) {
    if (auto g = guard_url(plan); !g) return std::unexpected(g.error());
    if (auto g = guard_headers(plan); !g) return std::unexpected(g.error());
    static const std::set<std::string, std::less<>> credentials{"authorization", "proxy-authorization", "cookie", "private-token", "x-api-key"};
    for (const auto& [name, _] : plan.headers) {
        std::string lower(name);
        std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (credentials.contains(lower) || name == token.header_name)
            return std::unexpected(backend::Error{backend::ErrCode::Usage,
                std::format("{} — a credential-free hop carries no '{}' header", sanitize::redact_url(plan.url), name),
                "the credential goes to the platform's own host in the step that is authed; an answer that names the header is hostile"});
    }
    if (token.secret.size() >= 8) {
        if (plan.url.find(token.secret) != std::string::npos)
            return std::unexpected(backend::Error{backend::ErrCode::Usage, sanitize::redact_url(plan.url) + " — the URL carries the token's value",
                                                 "an answer that names such a URL is hostile; nothing is sent"});
        for (const auto& [name, value] : plan.headers)
            if (value.find(token.secret) != std::string::npos)
                return std::unexpected(backend::Error{backend::ErrCode::Usage, std::format("the '{}' header's value carries the token's value", sanitize::scrub(name)),
                                                     "an answer that names such a header is hostile; nothing is sent"});
    }
    return std::monostate{};
}

// multipart/form-data with ONE file field, as gitee and gitlab accept it. The
// boundary is derived from the bytes (XXH3, seeded until unique) so that a
// fixed string never appears in the file being sent.
struct MultipartBody {
    std::string content_type; // the whole header value, boundary included
    std::string body;
};

// The same one-field multipart around a file that is streamed, not held: the
// part's head and the closing boundary, the file's bytes go between them. The
// boundary is "gitany-" and the file's own sha256, a string the file cannot
// hold short of a SHA-256 fixed point, so no scan of the bytes is needed.
struct MultipartFrame {
    std::string content_type;
    std::string head;
    std::string tail;
};

inline MultipartFrame multipart_frame(std::string_view field, std::string_view file_name, std::string_view sha256_hex) {
    const std::string boundary = std::format("gitany-{}", sha256_hex);
    return MultipartFrame{"multipart/form-data; boundary=" + boundary,
                          std::format("--{}\r\nContent-Disposition: form-data; name=\"{}\"; filename=\"{}\"\r\n"
                                      "Content-Type: application/octet-stream\r\n\r\n",
                                      boundary, field, file_name),
                          std::format("\r\n--{}--\r\n", boundary)};
}

inline MultipartBody multipart(std::string_view field, std::string_view file_name, std::string_view bytes) {
    // A fast non-cryptographic digest is all a boundary needs (index module
    // mcpplibs.mwrap.xxhash); sha256 is reserved for integrity, where it is the
    // manifest's currency.
    std::string boundary = std::format("gitany-{:016x}", XXH3_64bits(bytes.data(), bytes.size()));
    for (std::uint64_t n = 1; bytes.find(boundary) != std::string_view::npos && n < 100; ++n)
        boundary = std::format("gitany-{:016x}", XXH3_64bits_withSeed(bytes.data(), bytes.size(), n));
    MultipartBody out;
    out.content_type = "multipart/form-data; boundary=" + boundary;
    out.body         = std::format("--{}\r\nContent-Disposition: form-data; name=\"{}\"; filename=\"{}\"\r\n"
                                   "Content-Type: application/octet-stream\r\n\r\n",
                                   boundary, field, file_name);
    out.body.append(bytes);
    out.body.append(std::format("\r\n--{}--\r\n", boundary));
    return out;
}

// What a response teaches about the account's budget (design §7.3): the
// remaining requests and when the window resets, as the platform's headers
// state them; nothing when it states none.
struct RateLimitState {
    std::optional<long>        limit;
    std::optional<long>        remaining;
    std::optional<long long>   reset_epoch;
};

inline RateLimitState rate_limit_state(const backend::BackendDesc& desc, const backend::HttpResponseLike& resp) {
    RateLimitState out;
    const auto number = [&](std::string_view name) -> std::optional<long> {
        const auto v = resp.header(name);
        if (v.empty() || v.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
        return std::atol(v.c_str());
    };
    const auto& facts = desc.rate_limit;
    out.limit     = facts.limit_header.empty() ? std::nullopt : number(facts.limit_header);
    out.remaining = facts.remaining_header.empty() ? std::nullopt : number(facts.remaining_header);
    if (!facts.reset_header.empty())
        if (const auto v = resp.header(facts.reset_header); !v.empty() && v.find_first_not_of("0123456789") == std::string::npos)
            out.reset_epoch = std::atoll(v.c_str());
    return out;
}

} // namespace gitany::net
