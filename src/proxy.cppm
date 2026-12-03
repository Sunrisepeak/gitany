// gitany.proxy — which proxy a request uses, and whether it uses one at all.
//
// The rules (design §7): the proxy is read from the environment
// (HTTPS_PROXY, then ALL_PROXY, either spelling) and then from
// [http] proxy; NO_PROXY is read the same way. There is no --proxy flag: a
// proxy URL may carry `user:password`, and argv is visible to `ps`. A proxy
// URL that cannot be parsed is refused before any request — never silently
// replaced by a direct connection. A request that NO_PROXY exempts never
// reaches the transport's proxy.
export module gitany.proxy;

import std;

export namespace gitany::proxy {

struct Choice {
    std::string url;      // the normalized URL the transport is given
    std::string display;  // scheme://host:port — what a message may print
    std::string source;   // "HTTPS_PROXY", "ALL_PROXY", "[http] proxy" or "none"
};

// The schemes tinyhttps speaks. `socks` is `socks5h` (remote DNS), the
// spelling ALL_PROXY commonly uses.
inline std::string normalize_scheme(std::string_view scheme) {
    std::string lower(scheme);
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower == "socks") return "socks5h";
    return lower;
}

// The URL as the transport takes it, or why it is not one. Userinfo is kept
// for the transport (it becomes Proxy-Authorization) and never enters
// `display`.
inline std::optional<Choice> parse(std::string_view url, std::string_view source, std::string& error) {
    if (url.empty()) {
        error = std::format("{} is empty", source);
        return std::nullopt;
    }
    const auto scheme_end = url.find("://");
    if (scheme_end == std::string_view::npos) {
        error = std::format("{} '{}' names no scheme (http, https, socks5 or socks5h)", source, url);
        return std::nullopt;
    }
    const std::string scheme = normalize_scheme(url.substr(0, scheme_end));
    if (scheme != "http" && scheme != "https" && scheme != "socks5" && scheme != "socks5h") {
        error = std::format("{} names scheme '{}'; use http, https, socks5 or socks5h", source, std::string(url.substr(0, scheme_end)));
        return std::nullopt;
    }
    const auto rest = url.substr(scheme_end + 3);
    const auto at = rest.rfind('@');
    const auto authority = at == std::string_view::npos ? rest : rest.substr(at + 1);
    const auto path = authority.find('/');
    const auto host_port = path == std::string_view::npos ? authority : authority.substr(0, path);
    if (host_port.empty()) {
        error = std::format("{} '{}' names no host", source, url);
        return std::nullopt;
    }
    std::string host;
    std::string port;
    if (host_port.starts_with('[')) { // [::1]:8080
        const auto close = host_port.find(']');
        if (close == std::string_view::npos) {
            error = std::format("{} '{}' has an unclosed IPv6 host", source, url);
            return std::nullopt;
        }
        host = std::string(host_port.substr(0, close + 1));
        if (close + 1 < host_port.size()) {
            if (host_port[close + 1] != ':') {
                error = std::format("{} '{}' has text after its IPv6 host", source, url);
                return std::nullopt;
            }
            port = std::string(host_port.substr(close + 2));
        }
    } else {
        const auto colon = host_port.rfind(':');
        if (colon == std::string_view::npos) {
            host = std::string(host_port);
        } else {
            host = std::string(host_port.substr(0, colon));
            port = std::string(host_port.substr(colon + 1));
        }
    }
    if (host.empty()) {
        error = std::format("{} '{}' names no host", source, url);
        return std::nullopt;
    }
    if (!port.empty()) {
        if (!std::ranges::all_of(port, [](unsigned char c) { return std::isdigit(c) != 0; })) {
            error = std::format("{} '{}' has a port that is not a number", source, url);
            return std::nullopt;
        }
        const long n = std::stol(port);
        if (n < 1 || n > 65535) {
            error = std::format("{} '{}' has a port outside 1-65535", source, url);
            return std::nullopt;
        }
    }
    // Normalize socks -> socks5h in the URL the transport reads, and drop a
    // trailing path (a proxy URL names a proxy, not a resource).
    std::string normalized = scheme + "://";
    if (at != std::string_view::npos) normalized += std::string(rest.substr(0, at + 1));
    normalized += host;
    if (!port.empty()) normalized += ":" + port;
    Choice choice{.url = std::move(normalized), .display = scheme + "://" + host + (port.empty() ? "" : ":" + port), .source = std::string(source)};
    return choice;
}

inline std::string lower(std::string_view text) {
    std::string out(text);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// NO_PROXY: `*`, an exact host, a domain suffix (with or without a leading
// dot), each optionally with `:port`; comma-separated, whitespace ignored,
// case-insensitive. CIDR is not in this version (design §7.1).
inline bool exempt(std::string_view host, int port, std::string_view no_proxy) {
    const auto h = lower(host);
    for (const auto raw : std::views::split(no_proxy, ',')) {
        std::string_view item(raw.begin(), raw.end());
        const auto first = item.find_first_not_of(" \t");
        const auto last = item.find_last_not_of(" \t");
        if (first == std::string_view::npos) continue;
        item = item.substr(first, last - first + 1);
        if (item == "*") return true;
        int         item_port = 0;
        std::string item_host(item);
        if (!item.starts_with('[')) {
            const auto colon = item.rfind(':');
            if (colon != std::string_view::npos && item.find(':') == colon) {
                const auto maybe = item.substr(colon + 1);
                if (!maybe.empty() && std::ranges::all_of(maybe, [](unsigned char c) { return std::isdigit(c) != 0; })) {
                    item_port = std::stoi(std::string(maybe));
                    item_host = std::string(item.substr(0, colon));
                }
            }
        }
        if (item_port != 0 && item_port != port) continue;
        std::string pattern = lower(item_host);
        if (pattern.starts_with('.')) pattern.erase(0, 1);
        if (pattern.empty()) continue;
        if (h == pattern) return true;
        if (h.size() > pattern.size() && h.ends_with(pattern) && h[h.size() - pattern.size() - 1] == '.') return true;
    }
    return false;
}

// The proxy this target uses, or none. `proxy` is already the winning source;
// `no_proxy` is the merged list. A malformed proxy URL is an error, not a
// direct connection.
inline std::expected<std::optional<Choice>, std::string> for_url(std::string_view url, std::string_view proxy,
                                                                std::string_view no_proxy, std::string_view source) {
    if (proxy.empty()) return std::optional<Choice>{};
    // The target's host and port, read from the URL without importing the
    // backend's parser: scheme://[userinfo@]host[:port]/…
    const auto scheme_end = url.find("://");
    const auto rest = scheme_end == std::string_view::npos ? url : url.substr(scheme_end + 3);
    const auto at = rest.rfind('@');
    const auto authority = at == std::string_view::npos ? rest : rest.substr(at + 1);
    const auto slash = authority.find('/');
    const auto host_port = slash == std::string_view::npos ? authority : authority.substr(0, slash);
    std::string host;
    int         port = 443;
    if (host_port.starts_with('[')) {
        const auto close = host_port.find(']');
        if (close == std::string_view::npos) return std::unexpected("the target URL has no host");
        host = std::string(host_port.substr(1, close - 1));
        if (close + 1 < host_port.size() && host_port[close + 1] == ':') port = std::stoi(std::string(host_port.substr(close + 2)));
    } else {
        const auto colon = host_port.rfind(':');
        if (colon == std::string_view::npos) {
            host = std::string(host_port);
        } else {
            host = std::string(host_port.substr(0, colon));
            const auto p = host_port.substr(colon + 1);
            if (!p.empty()) port = std::stoi(std::string(p));
        }
    }
    if (exempt(host, port, no_proxy)) return std::optional<Choice>{};
    std::string error;
    auto        choice = parse(proxy, source, error);
    if (!choice) return std::unexpected(error);
    return std::optional<Choice>{std::move(*choice)};
}

} // namespace gitany::proxy
