// gitany.sanitize — the single output boundary for credential hygiene.
//
// Why this exists: provider error bodies are hostile input. They echo request
// URLs, headers and tokens, in shapes nobody can enumerate. The structural
// answer is rules enforced HERE, not at call sites:
//
//   1. every byte of user-visible output passes scrub()/safe_output();
//   2. the credential this invocation resolved is masked by VALUE, whatever
//      shape it appears in (mask()) — prose included;
//   3. after both, a credential-shaped residue QUARANTINES the output
//      (fail-closed) — a caller that wants the raw text must ask for it
//      explicitly with --debug-tokens, and the CLI refuses that flag in CI.
//
// The scrub is a generic credential blacklist first: assignments, then the
// scheme forms ("Bearer …"). The well-known token prefixes are a last net,
// not the mechanism: a prefix list alone misses every new shape by construction.

export module gitany.sanitize;

import std;

export namespace gitany::sanitize {

namespace detail {

inline constexpr auto flags = std::regex::icase | std::regex::optimize;

// token=…, access_token: "…", secret=…, password=…, api_key=… — a value long
// enough to be a credential, not a placeholder. The key's closing quote is
// optional: a JSON body says "token": "…".
inline const std::regex& assignment() {
    static const std::regex re(
        R"(\b(access[_-]?token|token|secret|password|api[_-]?key)["']?\s*[=:]\s*["']?[A-Za-z0-9_\-.]{16,})",
        flags);
    return re;
}
// "Authorization: Bearer eyJ…", "token ghp_…": a scheme word, then a long value.
inline const std::regex& scheme() {
    static const std::regex re(R"(\b(bearer|token|basic)\s+[A-Za-z0-9_\-.=+/]{20,})", flags);
    return re;
}
// The shapes the large platforms issue.
inline const std::regex& prefixes() {
    static const std::regex re(
        R"(\b(gh[pousr]_[A-Za-z0-9]{20,}|github_pat_[A-Za-z0-9_]{20,}|glpat-[A-Za-z0-9\-_]{20,}|xox[baprs]-[A-Za-z0-9\-]{10,}))",
        flags);
    return re;
}

} // namespace detail

// True when the text carries something credential-shaped: an assignment, a
// scheme form, or a known platform token.
bool has_credential_shape(std::string_view text) {
    const std::string s(text);
    return std::regex_search(s, detail::assignment()) || std::regex_search(s, detail::scheme()) ||
           std::regex_search(s, detail::prefixes());
}

// A request URL never belongs in user-visible text with its query: the query
// is where URL-parameter credentials travel. Everything from `?` on is cut.
std::string redact_url(std::string_view url) {
    const auto q = url.find('?');
    return std::string(q == std::string_view::npos ? url : url.substr(0, q));
}

// Masks every occurrence of each secret by value. This is what makes the
// boundary fail-closed for OUR credential: a platform may echo it in any shape
// — prose, a path segment, a header dump — and it still never prints.
std::string mask(std::string_view text, std::span<const std::string> secrets) {
    std::string out(text);
    for (const auto& secret : secrets) {
        if (secret.size() < 8) continue; // a short value would shred the text
        for (auto at = out.find(secret); at != std::string::npos; at = out.find(secret, at + 10))
            out.replace(at, secret.size(), "<redacted>");
    }
    return out;
}

// Scrub free text: every credential shape becomes <redacted>, and any URL
// loses its query. Idempotent.
std::string scrub(std::string_view text) {
    std::string out(text);
    out = std::regex_replace(out, detail::assignment(), "$1<redacted>");
    out = std::regex_replace(out, detail::scheme(), "$1 <redacted>");
    out = std::regex_replace(out, detail::prefixes(), "<redacted>");
    // URLs: cut the query wherever a http(s) link appears in the text.
    static const std::regex url_q(R"(https?://[^\s"']+)");
    std::sregex_iterator it(out.begin(), out.end(), url_q);
    std::string result;
    std::size_t last = 0;
    while (it != std::sregex_iterator()) {
        const auto& m = *it;
        result.append(out, last, m.position() - last); // a length, not a position: the second url duplicated the tail
        result.append(redact_url(m.str()));
        last = m.position() + m.length();
        ++it;
    }
    result.append(out, last, std::string::npos);
    return result;
}

// The fail-closed gate: scrub, then re-scan. Residue quarantines the output.
struct SafeText {
    std::string text;       // what may reach a user; empty when quarantined
    bool        quarantined = false;
    std::string quarantine; // the scrubbed-but-suspicious text, for the log file
};

SafeText safe_output(std::string_view raw) {
    SafeText s;
    s.quarantine = scrub(raw);
    if (has_credential_shape(s.quarantine)) {
        s.quarantined = true;
        s.text.clear();
    } else {
        s.text = std::move(s.quarantine);
        s.quarantine.clear();
    }
    return s;
}

} // namespace gitany::sanitize
