// gitany.core — orchestration. Platform-agnostic by construction: it drives the
// Backend interface + Transport seam, so every flow is testable with a fake
// transport and no network. What differs between platforms is data inside the
// partitions (design §1.3: "mechanism in the engine, platform facts in data").
//
// (design §4.2): one pipeline for every row-backed verb —
//   need (the capability bit) → plan (render the row) → send (gitany.net injects
//   the credential) → parse (the field map) → paginate (the page style) —
//   and the flows that need several steps (an ensure-create, a fetch-then-
//   delete, an upload's two hops) compose the same rows. Everything a flow
//   answers is a normalized JSON object (design §4.2): gitany.output projects,
//   sanitizes and prints it; nothing here formats a line.
//
// While the partitions are being converted to rows (one at a time), a verb
// without a row falls back to the plan_*/parse_* pair it had before; the
// fallback goes when the last partition is rows.

export module gitany.core;

import std;
import gitany.auth;
import gitany.backend;
import gitany.net;
import gitany.sanitize;
import gitany.sha256;
import gitany.vault;
import mcpplibs.mwrap.xxhash;
import mcpplibs.os.fs;
import nlohmann.json;

namespace os = mcpplibs::os;

export namespace gitany::core {

using backend::Error;
using backend::ErrCode;
using backend::Result;
using backend::Vars;

// The exit is the contract (design §5.2): 0 ok, 1 internal, 2 usage/config,
// 3 auth, 4 rate limit, 5 remote, 6 verify, 7 not found, 8 conflict.
int exit_code(const Error& e) {
    switch (e.code) {
    case ErrCode::Auth:     return 3;
    case ErrCode::RateLimit: return 4;
    case ErrCode::Verify:   return 6;
    case ErrCode::Usage:
    case ErrCode::Config:
    case ErrCode::Unsupported: return 2;
    case ErrCode::Remote:
    case ErrCode::Timeout:  return 5;
    case ErrCode::NotFound: return 7;
    case ErrCode::Conflict: return 8;
    case ErrCode::Internal: return 1;
    }
    return 1;
}

namespace detail {

// Whether bytes are UTF-8 a JSON string can carry as text: every sequence well
// formed, no surrogate, nothing past U+10FFFF, no overlong form.
inline bool valid_utf8(std::string_view s) {
    for (std::size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        std::size_t n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        if (n == 0 || i + n > s.size()) return false;
        std::uint32_t cp = n == 1 ? c : n == 2 ? (c & 0x1F) : n == 3 ? (c & 0x0F) : (c & 0x07);
        for (std::size_t k = 1; k < n; ++k) {
            const auto d = static_cast<unsigned char>(s[i + k]);
            if ((d >> 6) != 0x2) return false;
            cp = (cp << 6) | (d & 0x3F);
        }
        if ((n == 2 && cp < 0x80) || (n == 3 && cp < 0x800) || (n == 4 && cp < 0x10000) || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            return false;
        i += n;
    }
    return true;
}

// A file of this process's own under the system's temporary directory, for a
// download that is hashed and dropped. The name is unique per call.
inline std::filesystem::path scratch_file(std::string_view what) {
    static std::atomic<std::uint64_t> n{0};
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::filesystem::temp_directory_path() / std::format("gitany-{}-{:x}-{}", what, static_cast<std::uint64_t>(now), n.fetch_add(1));
}

// A response whose body was cut short is never parsed: half a JSON document
// reads as "no repo in response", which would blame the platform for our read.
Result<backend::HttpResponseLike> checked(backend::Result<backend::HttpResponseLike> resp) {
    if (!resp) return std::unexpected(resp.error());
    if (!resp->body_complete)
        return std::unexpected(Error{ErrCode::Remote, "truncated response", "retry"});
    return resp;
}

// A flow-backed verb the platform lacks is refused before any request, with the
// platform's fact and what to do instead (design §4.3): kind `unsupported`.
Result<std::monostate> need(bool capability, std::string_view backend_id, std::string_view what,
                            std::string_view remedy, std::string_view reason) {
    if (capability) return std::monostate{};
    return std::unexpected(Error{ErrCode::Unsupported,
                                 std::format("{} does not support {}: {}", backend_id, what, reason),
                                 std::string(remedy)});
}

// A full commit id needs no lookup: 40 hex digits (SHA-1) or 64 (SHA-256).
inline bool is_commit_id(std::string_view text) {
    return (text.size() == 40 || text.size() == 64) &&
           std::ranges::all_of(text, [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); });
}

} // namespace detail

// --- the one pipeline (design §4.2) --------------------------------------------------

// A list's knobs (design §4.2): `limit` 0 reads every page, bounded by
// `max_pages`; `page` is the first page to read.
struct Page {
    long limit     = 30;
    long page      = 1;
    long max_pages = 100;
};

// What one op answers: the normalized data (an array for a list, an object
// otherwise), what the list knows about its pages, the last response's status
// and headers (the limiter and the envelope's meta read them), and the
// requests that were — or, under --dry-run, would be — sent.
struct OpResult {
    nlohmann::json                      data;
    long                                count    = 0;
    long                                page     = 1;
    bool                                has_more = false;
    int                                 http     = 0;
    backend::HttpResponseLike           last;
    std::vector<backend::Request>       requests;
    std::vector<std::string>            degradations; // a capability that could not run, said not hidden
};

// The support check (design §4.3): a verb the platform does not serve is
// refused before any request, with the platform's own fact and the next step —
// never a bare "no row".
Result<std::monostate> need(const backend::Backend& b, backend::Op op) {
    const auto [state, reason] = b.support_of(op);
    if (state == backend::Support::supported) return std::monostate{};
    const std::string name(backend::to_string(op)); // the user's spelling: "commit.compare"
    const auto elsewhere = "an account on another platform can (--platform, -R host/owner/repo), or do it from the platform's web UI";
    Error e{ErrCode::Unsupported, std::format("{} does not support {}", b.id(), name), elsewhere};
    switch (state) {
    case backend::Support::unsupported:
        e.message = std::format("{} does not support {}: {}", b.id(), name, reason);
        break;
    case backend::Support::planned:
        e.planned = true;
        e.message = std::format("{} does not support {} yet: {}", b.id(), name, reason);
        break;
    default:
        e.message = std::format("{} neither serves nor declares {}", b.id(), name);
        e.remedy  = std::format("see `gitany platforms show {}`; a built-in lacking the declaration is a bug, a platform file lacking it is a file to fix", b.id());
    }
    return std::unexpected(e);
}

// Whether a row answers an array: it pages (design §4.2), or it points at the array in the
// platform's answer — a release's embedded assets (the verbs were enumerated here).
inline bool is_list(const backend::OpSpec& row) { return row.page != backend::PageStyle::none || !row.items.empty(); }

// The body a row assembles from what was given (design §4.2): a member per
// given field, an array per split variable. Nothing given is a usage error
// that names the flags — the same refusal the closures gave.
Result<std::string> assemble_body(const backend::OpSpec& row, const Vars& v, std::string_view verb) {
    nlohmann::json            body = nlohmann::json::object();
    std::vector<std::string>  flags;
    const auto value = [&](std::string_view from) -> std::string {
        const auto it = v.find(from);
        return it == v.end() ? std::string{} : it->second;
    };
    for (const auto& f : row.body_fields) {
        if (value(f.from).empty()) {
            if (f.required) return std::unexpected(Error{ErrCode::Usage, std::format("{} needs {}", verb, f.from), std::format("pass --{}", f.from)});
            continue;
        }
        if (f.type == "bool") body[std::string(f.name)] = value(f.from) == f.truth;
        else if (f.type == "number") {
            const auto&   text = value(f.from);
            long          n    = 0;
            const auto*   end  = text.data();
            const auto    ok   = std::from_chars(text.data(), text.data() + text.size(), n).ec == std::errc{};
            body[std::string(f.name)] = ok ? nlohmann::json(n) : nlohmann::json(text);
            (void)end;
        } else body[std::string(f.name)] = value(f.from);
        flags.push_back(std::string(f.from));
    }
    for (const auto& a : row.body_arrays) {
        if (value(a.from).empty()) continue; // not given: the member is left out (a create's labels); given, it must name something
        nlohmann::json parts = nlohmann::json::array();
        for (const auto part : std::views::split(value(a.from), a.split.front())) {
            std::string name(part.begin(), part.end());
            if (!name.empty()) parts.push_back(std::move(name));
        }
        if (parts.empty()) return std::unexpected(Error{ErrCode::Usage, std::format("{} was given no {}", verb, a.from), std::format("pass --{} a,b", a.from)});
        if (a.name.empty()) return parts.dump(); // the body is the bare array (gitee's pull-request labels)
        body[std::string(a.name)] = std::move(parts);
        flags.push_back(std::string(a.from));
    }
    for (const auto& o : row.body_pairs) {
        nlohmann::json object = nlohmann::json::object();
        for (const auto part : std::views::split(value(o.from), o.item_sep)) {
            std::string pair(part.begin(), part.end());
            const auto  eq = pair.find(o.kv_sep);
            if (eq == std::string::npos || eq == 0 || eq + 1 == pair.size())
                return std::unexpected(Error{ErrCode::Usage, std::format("{} was given '{}' for {}", verb, pair, o.from),
                                             std::format("write each as key{}value, one per item", std::string(1, o.kv_sep))});
            object[pair.substr(0, eq)] = pair.substr(eq + 1);
        }
        if (object.empty()) continue; // given nothing: the member is left out, the platform's defaults stand
        body[std::string(o.name)] = std::move(object);
        flags.push_back(std::string(o.from));
    }
    if (body.empty()) {
        if (row.body_optional) return std::string{};
        std::string list;
        for (const auto& f : flags) list += list.empty() ? "--" + f : ", --" + f;
        return std::unexpected(Error{ErrCode::Usage, std::format("{} was given nothing to write", verb), std::format("pass one of {}", list)});
    }
    return body.dump();
}

// The request of a verb: its row rendered — the templates and the
// primitives (derived variables, the `when` that picked the row, a body
// assembled from what was given). A verb with no row whose `when` holds is a
// bug in the catalog or the partition (support_of would have refused first).
Result<backend::Request> plan(const backend::Backend& b, backend::Op op, const Vars& vars) {
    const auto* row = b.row(op, vars);
    if (!row)
        return std::unexpected(Error{ErrCode::Internal, std::format("{}: {} has no row for what was given", b.id(), backend::to_string(op)),
                                     "this is a bug: the catalog claims a verb the platform's rows do not cover"});
    // derived variables first, each through its vocabulary
    Vars v = vars;
    for (const auto& d : row->vars) {
        auto text = backend::render_text(d.tmpl, v);
        for (const auto& [from, to] : d.map)
            if (from == text) {
                text = std::string(to);
                break;
            }
        v[std::string(d.name)] = std::move(text);
    }
    backend::Request r;
    r.method = std::string(row->method);
    auto path = backend::render(row->path, v, 0);
    if (!path) return std::unexpected(path.error());
    auto base = std::string(b.base());
    if (!base.ends_with('/')) base += '/';
    // A row's path is relative to the base; starting with `//`, it is from the
    // host's root: a platform whose routes live under another version of its
    // API (gitcode's actions are /api/v8 beside a /api/v5 base). A single `/`
    // stays what it was — relative to the base, as the platform's own
    // reference spells its endpoints (gitlab's `/projects/:id`, after `/api/v4`).
    if (path->starts_with("//")) {
        const auto authority = backend::url_authority(base);
        if (!authority) return std::unexpected(Error{ErrCode::Internal, std::format("{} states a base that is not a URL: {}", b.id(), sanitize::redact_url(base)),
                                                     "this is a bug in the platform's registry row"});
        r.url = authority->scheme + "://" + authority->host + (authority->port.empty() ? std::string() : ":" + authority->port) + path->substr(1);
    } else r.url = base + (path->starts_with('/') ? path->substr(1) : *path);
    auto query = backend::render(row->query, v, 1);
    if (!query) return std::unexpected(query.error());
    if (!query->empty()) r.url += "?" + *query;
    if (!row->body_fields.empty() || !row->body_arrays.empty() || !row->body_pairs.empty()) {
        auto body = assemble_body(*row, v, backend::to_string(op));
        if (!body) return std::unexpected(body.error());
        r.body = std::move(*body);
    } else if (!row->body.empty()) {
        auto body = backend::render(row->body, v, 2);
        if (!body) return std::unexpected(body.error());
        r.body = *body;
    }
    for (const auto& h : row->headers) r.headers[std::string(h.name)] = std::string(h.value);
    if (!r.body.empty() && !r.headers.count("Content-Type")) r.headers["Content-Type"] = "application/json";
    return r;
}

// Whether a row reads a variable: in its templates, in its `when`, as a body
// field's source, or through a derived variable whose template names it. The
// review's rule for write verbs rests on this (B3): an option the user passed
// either changes the request or the command refuses it — never a silent drop.
bool row_reads(const backend::OpSpec& row, std::string_view var) {
    const auto mentions = [](std::string_view text, std::string_view name) {
        for (std::size_t at = text.find('{'); at != std::string_view::npos; at = text.find('{', at + 1)) {
            const auto close = text.find('}', at);
            if (close == std::string_view::npos) break;
            auto one = text.substr(at + 1, close - at - 1);
            if (one.starts_with('#')) one.remove_prefix(1);
            if (one.starts_with('?')) one = one.substr(one.find('=') + 1); // `{?key=name}` reads name
            if (one == name) return true;
        }
        return false;
    };
    std::vector<std::string_view> names{var};
    for (bool grew = true; grew;) {
        grew = false;
        for (const auto& d : row.vars)
            if (std::ranges::find(names, d.name) == names.end() &&
                std::ranges::any_of(names, [&](std::string_view n) { return mentions(d.tmpl, n); })) {
                names.push_back(d.name);
                grew = true;
            }
    }
    const auto clause = row.when.starts_with('!') ? row.when.substr(1) : row.when; // "!method=squash" still reads method
    if (clause.starts_with(var) && (clause.size() == var.size() || clause[var.size()] == '=')) return true;
    for (const auto& name : names) {
        if (mentions(row.path, name) || mentions(row.query, name) || mentions(row.body, name)) return true;
        for (const auto& f : row.body_fields)
            if (f.from == name) return true;
        for (const auto& a : row.body_arrays)
            if (a.from == name) return true;
        for (const auto& p : row.body_pairs)
            if (p.from == name) return true;
    }
    return false;
}

// The answer of a verb: through its row (items, field map, skip rule, nested
// arrays), or the row's own parse.
Result<nlohmann::json> parse(const backend::Backend& b, backend::Op op, std::string_view body, const Vars& vars) {
    const auto* row = b.row(op, vars);
    if (!row)
        return std::unexpected(Error{ErrCode::Internal, std::format("{}: {} has no row for what was given", b.id(), backend::to_string(op)),
                                     "this is a bug: the catalog claims a verb the platform's rows do not cover"});
    const bool list = is_list(*row);

    // a write the platform acknowledges with an empty body (a delete, a merge):
    // the status is the answer; nothing is read
    if (row->method != "GET" && body.find_first_not_of(" \t\r\n") == std::string_view::npos) return nlohmann::json::object();
    // a write whose row maps no field reads nothing from the answer either: GitHub
    // acknowledges added labels with the issue's whole label array (measured
    // 2026-12-04), and the status is the answer
    if (row->method != "GET" && row->fields.empty() && !list) return nlohmann::json::object();
    const auto j = backend::parse_json(body);
    if (j.is_discarded()) return std::unexpected(Error{ErrCode::Remote, "the platform's answer is not JSON", "retry"});
    const auto map_one = [&](const nlohmann::json& item) -> nlohmann::json {
        nlohmann::json out = backend::map_fields(item, row->fields, row->post);
        if (!row->nested_to.empty()) {
            nlohmann::json nested = nlohmann::json::array();
            const auto&    src    = backend::at_pointer(item, row->nested_from);
            if (src.is_array())
                for (const auto& one : src) nested.push_back(backend::map_fields(one, row->nested_fields));
            out[std::string(row->nested_to)] = std::move(nested);
        }
        return out;
    };
    if (list) {
        nlohmann::json out = nlohmann::json::array();
        const nlohmann::json* items = &j;
        nlohmann::json held;
        if (!row->items.empty()) {
            held  = backend::at_pointer(j, row->items);
            items = &held;
        }
        if (!items->is_array()) return std::unexpected(Error{ErrCode::Remote, "the platform's list is not an array", "retry"});
        for (const auto& item : *items) {
            if (!row->skip_when_present.empty() && !backend::at_pointer(item, row->skip_when_present).is_null()) continue;
            out.push_back(map_one(item));
        }
        return out;
    }
    if (!j.is_object()) return std::unexpected(Error{ErrCode::Remote, "the platform's answer is not an object", "retry"});
    return map_one(j);
}

// The next page's url as a Link header names it (<url>; rel="next"); "" when none.
inline std::string next_link(const std::string& link) {
    std::size_t at = 0;
    while (at < link.size()) {
        const auto lt = link.find('<', at);
        if (lt == std::string::npos) break;
        const auto gt = link.find('>', lt);
        if (gt == std::string::npos) break;
        const auto semi = link.find(';', gt);
        const auto rel  = link.find("rel=\"next\"", gt);
        if (semi != std::string::npos && rel != std::string::npos && rel < link.find(',', gt)) return link.substr(lt + 1, gt - lt - 1);
        at = (semi == std::string::npos) ? link.size() : semi + 1;
    }
    return {};
}

// Whether a page says there is another one (design §4.2).
bool has_more(const backend::Backend& b, const backend::OpSpec& row, const backend::HttpResponseLike& resp, std::size_t count, long per_page) {
    switch (row.page) {
    case backend::PageStyle::link_next: {
        const auto link = resp.header("Link");
        return link.find("rel=\"next\"") != std::string::npos;
    }
    case backend::PageStyle::next_header: {
        // the header names are the platform's facts, not the core's
        const auto facts = b.paging();
        const auto next  = resp.header(facts.next_header);
        if (!next.empty()) return true;
        const auto total = resp.header(facts.total_header);
        return !total.empty() && std::atol(total.c_str()) > std::atol(resp.header(facts.page_header).c_str()) && count > 0;
    }
    case backend::PageStyle::page_param: return count == static_cast<std::size_t>(per_page) && count > 0;
    case backend::PageStyle::none: break;
    }
    return false;
}

// The pipeline: need → plan → send → parse → paginate. `dry_run` renders the
// requests and sends nothing.
Result<OpResult> run_op(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, backend::Op op,
                        Vars vars, const Page& page = {}, bool dry_run = false) {
    if (auto ok = need(b, op); !ok) return std::unexpected(ok.error());
    OpResult out;
    const auto* row  = b.row(op);
    const bool  list = row && is_list(*row);
    // A page-param list reads fixed-size pages (the platform's maximum) and
    // trims locally: a short page would otherwise be misread as the end when
    // the platform caps per_page below what was asked.
    const long cap      = row && row->page_size > 0 ? row->page_size : 100L; // the largest page the route serves
    const long per_page = list ? (row && row->page == backend::PageStyle::page_param ? cap : std::clamp<long>(page.limit <= 0 ? cap : page.limit, 1L, cap)) : 0;
    long       n        = page.page;
    std::string next_url;
    for (long pages = 0; pages < std::max<long>(page.max_pages, 1L); ++pages, ++n) {
        vars["limit"] = std::to_string(per_page);
        vars["page"]  = std::to_string(n);
        auto req = plan(b, op, vars);
        if (!req) return std::unexpected(req.error());
        // a Link-header list follows the platform's own cursor (the next url it
        // named); the credential seam still checks that url's host
        if (!next_url.empty()) req->url = next_url;
        out.requests.push_back(*req);
        // a dry run shows the first request: how many pages a list has is
        // something only the platform's answers say
        if (dry_run) break;
        auto resp = detail::checked(net::send_authed(t, token, *req));
        if (!resp) return std::unexpected(resp.error());
        out.http = resp->status;
        out.last = *resp;
        auto data = parse(b, op, resp->body, vars);
        if (!data) return std::unexpected(data.error());
        if (!list) {
            out.data  = std::move(*data);
            out.count = 1;
            break;
        }
        if (!out.data.is_array()) out.data = nlohmann::json::array();
        const auto before = out.data.size();
        for (auto& item : *data) out.data.push_back(std::move(item));
        out.count  = static_cast<long>(out.data.size());
        out.page   = n;
        const auto got = out.data.size() - before;
        out.has_more = row ? has_more(b, *row, *resp, got, per_page) : false;
        next_url      = out.has_more && row && row->page == backend::PageStyle::link_next ? next_link(resp->header("Link")) : std::string();
        if (!out.has_more) break;
        if (page.limit > 0 && out.count >= page.limit) break;
        if (got == 0) break;
    }
    if (list && out.data.is_null()) out.data = nlohmann::json::array();
    // The search rows stamp their kind into every item (design §3.1): one
    // shape across kinds, and the item says which it is.
    if (list && row && !row->stamp.empty())
        for (auto& item : out.data)
            if (item.is_object()) item["kind"] = std::string(row->stamp);
    if (list && page.limit > 0 && out.data.size() > static_cast<std::size_t>(page.limit)) {
        out.data.erase(out.data.begin() + static_cast<long>(page.limit), out.data.end());
        out.count = page.limit;
    }
    if (dry_run) {
        nlohmann::json reqs = nlohmann::json::array();
        for (const auto& r : out.requests) {
            nlohmann::json headers = nlohmann::json::array();
            for (const auto& [k, _] : r.headers) headers.push_back(k);
            headers.push_back(token.header_name);
            nlohmann::json one{{"method", r.method}, {"url", sanitize::redact_url(r.url)}, {"header_names", headers}, {"body_bytes", static_cast<long>(r.body.size())}};
        if (!r.purpose.empty()) one["purpose"] = r.purpose;
        if (!r.when.empty()) one["when"] = r.when;
        reqs.push_back(std::move(one));
        }
        out.data = std::move(reqs);
    }
    return out;
}

// The dry-run document of a flow: its requests, no credentials.
nlohmann::json dry_run_data(const std::vector<backend::Request>& requests, const auth::ResolvedToken& token) {
    nlohmann::json reqs = nlohmann::json::array();
    for (const auto& r : requests) {
        nlohmann::json headers = nlohmann::json::array();
        for (const auto& [k, _] : r.headers) headers.push_back(k);
        headers.push_back(token.header_name);
        nlohmann::json one{{"method", r.method}, {"url", sanitize::redact_url(r.url)}, {"header_names", headers}, {"body_bytes", static_cast<long>(r.body.size())}};
        if (!r.purpose.empty()) one["purpose"] = r.purpose;
        if (!r.when.empty()) one["when"] = r.when;
        reqs.push_back(std::move(one));
    }
    return reqs;
}

// --- the reads and writes a flow composes from rows (design §4.4) -------------------------

// One run with its jobs: the run's own row, then the jobs' where the platform
// lists them (one that does not leaves `jobs` out, and says so in `gitany
// platforms`). Every job page is read, bounded by max_pages. Described (a dry
// run), the two requests are the plan and nothing is asked.
Result<OpResult> run_view(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, Vars vars, long max_pages, bool dry_run) {
    if (dry_run) {
        OpResult out;
        vars["limit"] = "1";
        vars["page"]  = "1";
        auto run = plan(b, backend::Op::run_get, vars);
        if (!run) return std::unexpected(run.error());
        out.requests.push_back(*run);
        if (b.support_of(backend::Op::run_jobs).first == backend::Support::supported) {
            vars["limit"] = "100";
            auto jobs = plan(b, backend::Op::run_jobs, vars);
            if (!jobs) return std::unexpected(jobs.error());
            out.requests.push_back(*jobs);
        }
        return out;
    }
    auto out = run_op(t, b, token, backend::Op::run_get, vars, Page{1, 1, 1});
    if (!out) return std::unexpected(out.error());
    if (b.support_of(backend::Op::run_jobs).first != backend::Support::supported) return out;
    auto jobs = run_op(t, b, token, backend::Op::run_jobs, vars, Page{0, 1, max_pages});
    if (!jobs) return std::unexpected(jobs.error());
    out->data["jobs"] = std::move(jobs->data);
    out->requests.insert(out->requests.end(), jobs->requests.begin(), jobs->requests.end());
    return out;
}

// Whether a job did not pass: finished, and not cleanly — success, skipped and
// neutral pass; a job still queued or running is left alone.
bool not_passed(const nlohmann::json& job) {
    const auto word = [&](std::string_view key) {
        const auto it = job.find(key);
        return it != job.end() && it->is_string() ? it->get<std::string>() : std::string(); // a stated null is no word, not a crash
    };
    if (word("status") != "done") return false;
    const auto conclusion = word("conclusion");
    return conclusion != "success" && conclusion != "skipped" && conclusion != "neutral" && conclusion != "none";
}

// Run it again: the whole run, or with `--failed` the jobs that did not pass.
// How a platform retries those is its rows': the run.retry row that holds only
// with `failed` — github's rerun-failed-jobs, gitcode's retry by the ids the
// flow reads first as `failed_jobs` — or job by job through a job.retry row
// (gitlab). Described (a dry run), the jobs are not read: one is named in
// their place.
Result<OpResult> run_retry(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, Vars vars, long max_pages, bool dry_run) {
    const auto failed = vars.find("failed");
    if (failed == vars.end() || failed->second.empty()) return run_op(t, b, token, backend::Op::run_retry, vars, {}, dry_run);
    if (auto ok = need(b, backend::Op::run_retry); !ok) return std::unexpected(ok.error());
    const auto* row         = b.row(backend::Op::run_retry, vars);
    const bool  one_request = row && !row->when.empty() && core::row_reads(*row, "failed");
    if (!one_request && b.support_of(backend::Op::job_retry).first != backend::Support::supported) {
        const auto [state, reason] = b.support_of(backend::Op::job_retry);
        return std::unexpected(Error{ErrCode::Unsupported,
            std::format("{} does not support run.retry --failed{}: {}", b.id(), state == backend::Support::planned ? " yet" : "", reason),
            "retry the whole run: gitany run retry " + (vars.contains("id") ? vars.at("id") : std::string())});
    }
    OpResult out;
    if (dry_run) {
        // The jobs' first page as the plan states it: one request, the ids unnamed.
        Vars listed_vars = vars;
        listed_vars["limit"] = "100";
        listed_vars["page"]  = "1";
        const auto jobs_request = [&]() -> Result<backend::Request> { return plan(b, backend::Op::run_jobs, listed_vars); };
        if (one_request && row_reads(*row, "failed_jobs")) {
            auto listed = jobs_request();
            if (!listed) return std::unexpected(listed.error());
            out.requests.push_back(*listed);
            vars["failed_jobs"] = R"(["<the ids run.jobs reads>"])";
            auto post = plan(b, backend::Op::run_retry, vars);
            if (!post) return std::unexpected(post.error());
            out.requests.push_back(*post);
        } else if (one_request) {
            auto post = plan(b, backend::Op::run_retry, vars);
            if (!post) return std::unexpected(post.error());
            out.requests.push_back(*post);
        } else {
            auto listed = jobs_request();
            if (!listed) return std::unexpected(listed.error());
            out.requests.push_back(*listed);
            Vars one = vars;
            one["job"] = "<the id of each job that did not pass>";
            auto post = plan(b, backend::Op::job_retry, one);
            if (!post) return std::unexpected(post.error());
            out.requests.push_back(*post);
        }
        return out;
    }
    auto listed = run_op(t, b, token, backend::Op::run_jobs, vars, Page{0, 1, max_pages});
    if (!listed) return std::unexpected(listed.error());
    out.requests.insert(out.requests.end(), listed->requests.begin(), listed->requests.end());
    out.http = listed->http; // the last answer, until a retry answers
    out.last = listed->last;
    nlohmann::json ids  = nlohmann::json::array();
    long           again = 0;
    for (const auto& job : listed->data) {
        if (!job.is_object() || !not_passed(job)) continue;
        const std::string id = backend::jstr(job, "id");
        if (one_request) {
            if (!id.empty()) ids.push_back(id);
            continue;
        }
        if (id.empty()) return std::unexpected(Error{ErrCode::Remote, "the platform's job carried no id to retry", "gitany run jobs shows what the platform states"});
        Vars one = vars;
        one["job"] = id;
        auto retried = run_op(t, b, token, backend::Op::job_retry, one, {}, false);
        if (!retried) return std::unexpected(retried.error());
        out.requests.insert(out.requests.end(), retried->requests.begin(), retried->requests.end());
        out.http = retried->http;
        out.last = retried->last;
        ++again;
    }
    if (one_request) {
        again = static_cast<long>(ids.size());
        if (again > 0) {
            vars["failed_jobs"] = ids.dump();
            auto retried = run_op(t, b, token, backend::Op::run_retry, vars, {}, false);
            if (!retried) return std::unexpected(retried.error());
            out.requests.insert(out.requests.end(), retried->requests.begin(), retried->requests.end());
            out.http = retried->http;
            out.last = retried->last;
        }
    }
    // Nothing to run again is `unchanged` with no job, and nothing is sent for it: a
    // platform asked to retry what passed answers an error of its own. The answer names
    // the run as the generic answer of a write would (it is not reached: action is set).
    out.data = {{"jobs", again}};
    if (again == 0)
        out.data = {{"action", "unchanged"}, {"kind", "run"}, {"name", vars.contains("id") ? vars.at("id") : std::string()}, {"jobs", 0},
                    {"platform", b.id()}, {"owner", std::string(backend::var(vars, "owner"))}, {"repo", std::string(backend::var(vars, "repo"))}};
    return out;
}

// A commit's checks (design §3.1): the check runs a platform states, then its
// commit statuses — one list, each in the run's vocabulary. A platform that
// states one of them answers with that; one that states neither refuses before
// any request.
Result<OpResult> commit_checks(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, const Vars& vars, const Page& page, bool dry_run) {
    OpResult         out;
    nlohmann::json   items = nlohmann::json::array();
    for (const auto op : {backend::Op::commit_checks, backend::Op::commit_statuses}) {
        if (b.support_of(op).first != backend::Support::supported) continue;
        auto part = run_op(t, b, token, op, vars, page, dry_run);
        if (!part) return std::unexpected(part.error());
        out.requests.insert(out.requests.end(), part->requests.begin(), part->requests.end());
        if (dry_run) { // the plan: each request, as a dry run states it
            for (auto& r : part->data) items.push_back(std::move(r));
            continue;
        }
        out.http    = part->http;
        out.last    = part->last;
        out.has_more = out.has_more || part->has_more;
        for (auto& item : part->data) items.push_back(std::move(item));
    }
    if (out.requests.empty()) {
        if (auto ok = need(b, backend::Op::commit_checks); !ok) return std::unexpected(ok.error());
    }
    if (!dry_run && page.limit > 0 && items.size() > static_cast<std::size_t>(page.limit)) items.erase(items.begin() + static_cast<long>(page.limit), items.end());
    out.data  = std::move(items);
    out.count = dry_run ? 0 : static_cast<long>(out.data.size());
    return out;
}

// --- the multi-step flows (each composes the same rows) --------------------------------------

// A read through a row, with the dry-run and the error paths every flow shares.
Result<std::optional<backend::HttpResponseLike>> read(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token,
                                                      backend::Op op, const Vars& vars, std::vector<backend::Request>& requests, bool dry_run,
                                                      OpResult& out) {
    auto req = plan(b, op, vars);
    if (!req) return std::unexpected(req.error());
    requests.push_back(*req);
    if (dry_run) return std::optional<backend::HttpResponseLike>{};
    auto resp = net::send_authed(t, token, *req);
    if (!resp) {
        if (resp.error().code == ErrCode::NotFound) {
            out.http = resp.error().http; // the flows' not-found answers keep the status the platform gave
            return std::optional<backend::HttpResponseLike>{};
        }
        return std::unexpected(resp.error());
    }
    out.http = resp->status;
    out.last = *resp;
    return std::optional<backend::HttpResponseLike>{std::move(*resp)};
}

// The release at a tag, as the row reads it; nothing when the platform has none.
Result<std::optional<nlohmann::json>> read_release(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token,
                                                    const Vars& vars, std::vector<backend::Request>& requests, bool dry_run, OpResult& out) {
    auto resp = read(t, b, token, backend::Op::release_get, vars, requests, dry_run, out);
    if (!resp) return std::unexpected(resp.error());
    if (!*resp) return std::optional<nlohmann::json>{};
    auto data = parse(b, backend::Op::release_get, (*resp)->body, vars);
    if (!data) return std::unexpected(data.error());
    return std::optional<nlohmann::json>{std::move(*data)};
}

// The release at a tag, with the draft fallback (design §4.1): the tag read
// first (one GET, the published path); only a 404 falls back to the release
// list, matched by tag, at most ten pages. A fallback that cannot run keeps
// the 404 and records why.
Result<std::optional<nlohmann::json>> resolve_release_once(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token,
                                                            const Vars& vars, std::vector<backend::Request>& requests, bool dry_run,
                                                            OpResult& out) {
    auto found = read_release(t, b, token, vars, requests, dry_run, out);
    if (!found) return std::unexpected(found.error());
    if (*found) return found;
    const auto fallback_failed = [&](const backend::Error& e) {
        out.degradations.push_back(e.http == 0 ? std::format("draft fallback could not run: {}", e.message)
                                               : std::format("draft fallback could not run: HTTP {}", e.http));
        return std::optional<nlohmann::json>{};
    };
    if (dry_run) {
        Vars list_vars = vars;
        list_vars["limit"] = "100";
        list_vars["page"]  = "1";
        auto req = plan(b, backend::Op::releases_list, list_vars);
        if (!req) return std::unexpected(req.error());
        req->purpose = "release.read";
        req->when    = "the tag read is 404";
        requests.push_back(*req);
        return std::optional<nlohmann::json>{};
    }
    for (long page = 1; page <= 10; ++page) {
        Vars list_vars = vars;
        list_vars["limit"] = "100";
        list_vars["page"]  = std::to_string(page);
        auto req = plan(b, backend::Op::releases_list, list_vars);
        if (!req) return std::unexpected(req.error());
        req->purpose = "release.read";
        req->when    = page == 1 ? "the tag read is 404" : std::format("the draft is not on page {}", page - 1);
        requests.push_back(*req);
        auto resp = net::send_authed(t, token, *req);
        if (!resp) {
            if (resp.error().code == ErrCode::NotFound) return std::optional<nlohmann::json>{};
            return fallback_failed(resp.error());
        }
        auto listed = parse(b, backend::Op::releases_list, resp->body, {});
        if (!listed) return fallback_failed(listed.error());
        for (const auto& item : *listed)
            if (backend::jstr(item, "tag") == backend::jstr(vars, "tag")) return std::optional<nlohmann::json>{item};
        if (listed->size() < 100) break;
    }
    return std::optional<nlohmann::json>{};
}

// A RELEASE JUST CREATED SETTLES (gitany#39). The platform answers a create before every read
// shows the release: on GitHub, the draft `release create` had answered was missing from the
// release list when the first of four uploads looked for it, a second later, and there for the
// next three. A caller that names a release it expects to exist --- an upload --- asks `settle`: a
// clean miss is read again `release_settles` times, after the command's backoff (0.5 s, 1 s, 2 s
// and a jitter, by default), each wait named by the retry event. The count is not the transport's
// retries: a pool's job runs with those off because the pool retries a failed connection itself,
// and it never retries a 404. A fallback that could not run is not a clean miss and is not read
// again; every other caller still answers at the first miss.
inline constexpr int release_settles = 3;

Result<std::optional<nlohmann::json>> resolve_release(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token,
                                                       const Vars& vars, std::vector<backend::Request>& requests, bool dry_run, OpResult& out,
                                                       bool settle = false) {
    const auto& policy  = net::retry_policy();
    const int   settles = settle && !dry_run ? release_settles : 0;
    for (int attempt = 0;; ++attempt) {
        const auto sent     = requests.size();
        const auto degraded = out.degradations.size();
        auto       found    = resolve_release_once(t, b, token, vars, requests, dry_run, out);
        if (!found || *found || attempt >= settles || out.degradations.size() != degraded) return found;
        const Error why{ErrCode::NotFound, std::format("no release at {} yet", backend::jstr(vars, "tag")), "", 404};
        const auto  wait = net::detail::backoff_for(policy, attempt, why);
        if (policy.on_retry && requests.size() > sent) policy.on_retry(requests[sent], why, attempt + 1, wait);
        if (!net::pause(wait)) return std::unexpected(net::deadline_error(std::format("the release at {}", backend::jstr(vars, "tag"))));
    }
}

// A repository: ensured (design §3.1) — read first; created only when the
// platform has none. A found repository is never modified.
// --- the flow verbs run rows (design §4.4) -------------------------------------------
// A repository: ensured — read first, created only when the name has none.
Result<OpResult> repo_create(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, std::string_view org,
                             std::string_view name, const Vars& shape, bool dry_run = false) {
    if (auto ok = need(b, backend::Op::repo_create); !ok) return std::unexpected(ok.error());
    OpResult out;
    // shape: what the user asked the new repository to be (--description, --visibility), carried
    // into the create's body; the flow's own keys name where (dropped on the way)
    Vars vars{{"owner", std::string(org)}, {"repo", std::string(name)}, {"name", std::string(name)}};
    for (const auto& [k, v] : shape) vars[k] = v;
    auto post = plan(b, backend::Op::repo_create, vars);
    if (!post) return std::unexpected(post.error());
    // The account's own namespace (no --org): nothing names the owner until the
    // platform answers, so nothing is read first — the create goes as asked, and a name the
    // account already has is the platform's answer. With --org the create is ensured.
    if (org.empty()) {
        out.requests.push_back(*post);
        if (dry_run) return out;
        auto made = detail::checked(net::send_authed(t, token, *post));
        if (!made) return std::unexpected(made.error());
        auto data = parse(b, backend::Op::repo_create, made->body, vars);
        if (!data) return std::unexpected(data.error());
        out.http = made->status;
        out.last = *made;
        out.data = std::move(*data);
        out.data["action"] = "created";
        return out;
    }
    auto get = plan(b, backend::Op::repo_get, vars);
    if (!get) return std::unexpected(get.error());
    out.requests.push_back(*get);
    if (dry_run) {
        out.requests.push_back(*post);
        return out;
    }
    auto resp = net::send_authed(t, token, *get);
    if (resp) {
        auto data = parse(b, backend::Op::repo_get, resp->body, vars);
        if (!data) return std::unexpected(data.error());
        out.http = resp->status;
        out.last = *resp;
        out.data = std::move(*data);
        out.data["action"] = "found";
        return out;
    }
    if (resp.error().code != ErrCode::NotFound) return std::unexpected(resp.error());
    out.requests.push_back(*post);
    auto made = detail::checked(net::send_authed(t, token, *post));
    if (!made) return std::unexpected(made.error());
    auto data = parse(b, backend::Op::repo_create, made->body, vars);
    if (!data) return std::unexpected(data.error());
    out.http = made->status;
    out.last = *made;
    out.data = std::move(*data);
    out.data["action"] = "created";
    return out;
}

Result<OpResult> repo_get(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, std::string_view org,
                          std::string_view name, bool dry_run = false) {
    if (auto ok = need(b, backend::Op::repo_get); !ok) return std::unexpected(ok.error());
    OpResult out;
    Vars     vars{{"owner", std::string(org)}, {"repo", std::string(name)}};
    auto     get = plan(b, backend::Op::repo_get, vars);
    if (!get) return std::unexpected(get.error());
    out.requests.push_back(*get);
    if (dry_run) return out;
    auto resp = detail::checked(net::send_authed(t, token, *get));
    if (!resp) return std::unexpected(resp.error());
    auto data = parse(b, backend::Op::repo_get, resp->body, vars);
    if (!data) return std::unexpected(data.error());
    out.http = resp->status;
    out.last = *resp;
    out.data = std::move(*data);
    return out;
}

Result<OpResult> repo_delete(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, std::string_view org,
                             std::string_view name, bool dry_run = false) {
    if (auto ok = need(b, backend::Op::repo_delete); !ok) return std::unexpected(ok.error());
    OpResult out;
    Vars     vars{{"owner", std::string(org)}, {"repo", std::string(name)}};
    auto     del = plan(b, backend::Op::repo_delete, vars);
    if (!del) return std::unexpected(del.error());
    out.requests.push_back(*del);
    if (dry_run) return out;
    auto resp = detail::checked(net::send_authed(t, token, *del));
    if (!resp) return std::unexpected(resp.error());
    out.http = resp->status;
    out.last = *resp;
    out.data = {{"action", "deleted"}, {"owner", org}, {"name", name}, {"platform", b.id()}};
    return out;
}

// A release: ensured — read first, created only when the tag has none.
Result<OpResult> release_create(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, std::string_view org,
                                std::string_view repo, std::string_view tag, const Vars& shape, bool dry_run = false) {
    OpResult out;
    // shape: what the user asked the new release to be (--name, --body, --draft, --prerelease),
    // carried into the create's body (it was dropped on the way)
    Vars vars{{"owner", std::string(org)}, {"repo", std::string(repo)}, {"tag", std::string(tag)}};
    for (const auto& [k, v] : shape) vars[k] = v;
    // a release without a title is named after its tag, from every caller: GitCode
    // refuses a create with no name (400), which a mirror plan's release sent
    if (backend::var(vars, "title").empty()) vars["title"] = std::string(tag);
    auto found = resolve_release(t, b, token, vars, out.requests, dry_run, out);
    if (!found) return std::unexpected(found.error());
    if (dry_run) {
        auto post = plan(b, backend::Op::release_create, vars);
        if (!post) return std::unexpected(post.error());
        out.requests.push_back(*post);
        return out;
    }
    if (*found) {
        (**found)["action"] = "found";
        out.data = std::move(**found);
        return out;
    }
    auto post = plan(b, backend::Op::release_create, vars);
    if (!post) return std::unexpected(post.error());
    out.requests.push_back(*post);
    auto made = detail::checked(net::send_authed(t, token, *post));
    if (!made) return std::unexpected(made.error());
    auto data = parse(b, backend::Op::release_create, made->body, vars);
    if (!data) return std::unexpected(data.error());
    out.http    = made->status;
    out.last    = *made;
    out.data    = std::move(*data);
    out.data["action"] = "created";
    return out;
}

Result<OpResult> release_get(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, std::string_view org,
                             std::string_view repo, std::string_view tag, bool dry_run = false) {
    OpResult out;
    Vars     vars{{"owner", std::string(org)}, {"repo", std::string(repo)}, {"tag", std::string(tag)}};
    auto     found = resolve_release(t, b, token, vars, out.requests, dry_run, out);
    if (!found) return std::unexpected(found.error());
    if (dry_run) return out;
    if (!*found) return std::unexpected(Error{ErrCode::NotFound, std::format("release '{}' not found on {}/{}", tag, org, repo),
                                              "gitany release list -R " + std::string(org) + "/" + std::string(repo), out.http});
    out.data = std::move(**found);
    return out;
}

// The release at a tag with its id: what the flows that edit or delete by id
// read first.
Result<std::pair<OpResult, nlohmann::json>> fetch_release(net::Transport& t, const backend::Backend& b,
                                                           const auth::ResolvedToken& token, std::string_view org,
                                                           std::string_view repo, std::string_view tag) {
    OpResult out;
    Vars     vars{{"owner", std::string(org)}, {"repo", std::string(repo)}, {"tag", std::string(tag)}};
    auto     found = resolve_release(t, b, token, vars, out.requests, false, out);
    if (!found) return std::unexpected(found.error());
    if (!*found) return std::unexpected(Error{ErrCode::NotFound, std::format("release '{}' not found on {}/{}", tag, org, repo),
                                              "gitany release list -R " + std::string(org) + "/" + std::string(repo), out.http});
    return std::pair{std::move(out), std::move(found->value())};
}

// Fetch first, delete second: a release that does not exist is reported as
// such, and nothing is deleted on the strength of a name alone. The row says
// whether the platform deletes by the id the get read ({id}) or by the tag.
Result<OpResult> release_delete(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token,
                                std::string_view org, std::string_view repo, std::string_view tag, bool dry_run = false) {
    if (auto ok = need(b, backend::Op::release_delete); !ok) return std::unexpected(ok.error());
    Vars vars{{"owner", std::string(org)}, {"repo", std::string(repo)}, {"tag", std::string(tag)}};
    if (dry_run) {
        OpResult out;
        auto     get = plan(b, backend::Op::release_get, vars);
        if (!get) return std::unexpected(get.error());
        out.requests.push_back(*get);
        Vars shown = vars;
        shown["id"] = "<the id release.get reads>";
        auto del = plan(b, backend::Op::release_delete, shown);
        if (!del) return std::unexpected(del.error());
        out.requests.push_back(*del);
        return out;
    }
    auto got = fetch_release(t, b, token, org, repo, tag);
    if (!got) return std::unexpected(got.error());
    OpResult&         out = got->first;
    const std::string id  = backend::jstr(got->second, "id"); // a stated null is no id, not a crash
    const auto*       row = b.row(backend::Op::release_delete, vars);
    if (row && std::string_view(row->path).find("{id}") != std::string_view::npos && id.empty())
        return std::unexpected(Error{ErrCode::Remote, "release answer carried no id to delete", "gitany release get shows what the platform states"});
    vars["id"] = id;
    auto del = plan(b, backend::Op::release_delete, vars);
    if (!del) return std::unexpected(del.error());
    out.requests.push_back(*del);
    auto done = detail::checked(net::send_authed(t, token, *del));
    if (!done) return std::unexpected(done.error());
    out.http = done->status;
    out.last = *done;
    out.data = {{"action", "deleted"}, {"tag", tag}, {"platform", b.id()}, {"owner", org}, {"repo", repo}};
    return out;
}

// --- assets -----------------------------------------------------------------------------

Result<std::string> read_file(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec))
        return std::unexpected(Error{ErrCode::Usage, std::format("{} is not a file", path.string()),
                                     "pass the path of the asset to upload"});
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::unexpected(Error{ErrCode::Usage, std::format("{} cannot be read", path.string())});
    std::ostringstream bytes;
    bytes << in.rdbuf();
    return bytes.str();
}

// A file's size in bytes, asked of the file system before anything is read;
// the usage error names why not.
Result<std::uint64_t> file_bytes(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec))
        return std::unexpected(Error{ErrCode::Usage, std::format("{} is not a file", path.string()), "pass the path of the asset to upload"});
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) return std::unexpected(Error{ErrCode::Usage, std::format("{} cannot be read", path.string())});
    return static_cast<std::uint64_t>(size);
}

// One uploaded asset.
struct Upload {
    std::string   file;
    std::uint64_t bytes = 0;
    std::string   url;     // the download url the platform stated, else ""
    std::string   action;  // uploaded | replaced | unchanged
    std::string   previous_digest;
    std::uint64_t previous_bytes = 0;
};

struct AssetUploadOptions {
    bool replace = false; // --replace: overwrite a same-named asset whose bytes differ
    bool backup  = true;  // --no-backup turns the recovery path off, explicitly
};

struct AssetRef {
    std::string id;
    std::string name;
    std::string digest; // normalized: no "sha256:", lowercase; "" when the platform states none
    std::string url;
    bool        draft = false; // read through the draft fallback: the bytes need the by-id route
};
Result<AssetRef> asset_ref(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, std::string_view org,
                           std::string_view repo, std::string_view tag, std::string_view file);
Result<std::string> asset_url(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, std::string_view org,
                              std::string_view repo, std::string_view tag, std::string_view file);

// One step of a multi-step verb rendered (design §4.4): the row's templates
// with the flow's variables; `{$.prepare.id}` and `url_from`/`headers_from`
// read an earlier step's answer. Described (the plan, before anything was
// asked), what an answer names is said in place: `<prepare.id>`,
// `<prepare./upload_url>`.
Result<std::string> render_described(std::string_view text, const Vars& vars, int kind) {
    std::string out;
    for (std::size_t i = 0; i < text.size();) {
        const auto at   = std::min({text.find("{$.", i), text.find("{#$.", i), text.find("{=$.", i)});
        const auto stop = at == std::string_view::npos ? text.size() : at;
        if (auto piece = backend::render(text.substr(i, stop - i), vars, kind)) out.append(*piece);
        else return std::unexpected(piece.error());
        if (at == std::string_view::npos) break;
        const auto close = text.find('}', at);
        if (close == std::string_view::npos) { // unterminated: render refused the same text elsewhere
            out.append(text.substr(at));
            break;
        }
        // `{$.step.pointer}` is a JSON string literal in a body, `{#$.step.pointer}` the raw
        // text, `{=$.step.pointer}` the literal's inside: one name in the plan, `<put.full_path>`
        const auto skip = text[at + 1] == '$' ? 3 : 4;
        out.append("<").append(text.substr(at + skip, close - at - skip)).append(">");
        i = close + 1;
    }
    return out;
}

Result<backend::Request> plan_step(const backend::Backend& b, const backend::Step& step, const Vars& vars,
                                   const std::map<std::string, nlohmann::json, std::less<>>& answers, bool describe = false) {
    backend::Request r;
    r.method = std::string(step.method);
    // `{$.step.key}`: a member of an earlier step's answer, as text (a number
    // as the platform wrote it); a nested member is a pointer without its
    // slash: `{$.step.commit/sha}`.
    Vars v = vars;
    // The instance's origin (the API base's scheme, host and port): a platform
    // that answers a path relative to the instance states an absolute one with it.
    if (const auto a = backend::url_authority(b.base()); a && !v.contains("origin"))
        v["origin"] = a->scheme + "://" + a->host + (a->port.empty() ? "" : ":" + a->port);
    for (const auto& [name, answer] : answers) {
        std::vector<std::pair<std::string, const nlohmann::json*>> pending{{"", &answer}};
        while (!pending.empty()) {
            auto [prefix, j] = pending.back();
            pending.pop_back();
            if (j->is_object()) {
                for (auto it = j->begin(); it != j->end(); ++it) pending.emplace_back(prefix + "/" + it.key(), &it.value());
            } else if (j->is_string() || j->is_number() || j->is_boolean()) {
                v[std::format("$.{}.{}", name, std::string_view(prefix).substr(1))] = j->is_string() ? j->get<std::string>() : j->dump();
            }
        }
    }
    // the url: named by an earlier answer, or the rendered path
    if (!step.url_from.empty()) {
        if (describe) {
            r.url = "<" + std::string(step.url_from) + ">";
        } else {
            const auto dot = step.url_from.find('.');
            const auto it  = answers.find(std::string(step.url_from.substr(0, dot)));
            if (it == answers.end()) return std::unexpected(Error{ErrCode::Internal, std::format("step '{}' reads {} before it ran", step.name, step.url_from), "this is a bug in the rows"});
            const auto& named = backend::at_pointer(it->second, std::string_view(step.url_from).substr(dot + 1));
            if (!named.is_string() || named.get_ref<const std::string&>().empty())
                return std::unexpected(Error{ErrCode::Remote, std::format("the platform's answer named no {}", step.url_from), "gitany release get -R shows the release as the platform states it"});
            r.url = named.get<std::string>();
            if (!step.url_cut.empty())
                if (const auto cut = r.url.find(step.url_cut.front()); cut != std::string::npos) r.url.resize(cut); // a uri template's parameters go
        }
    } else {
        auto path = describe ? render_described(step.path, v, 0) : backend::render(step.path, v, 0);
        if (!path) return std::unexpected(path.error());
        auto base = std::string(b.base());
        if (!base.ends_with('/')) base += '/';
        r.url = base + (path->starts_with('/') ? path->substr(1) : *path);
    }
    auto query = describe ? render_described(step.query, v, 1) : backend::render(step.query, v, 1);
    if (!query) return std::unexpected(query.error());
    if (!query->empty()) r.url += (r.url.find('?') == std::string::npos ? "?" : "&") + *query;
    for (const auto& h : step.headers) r.headers[std::string(h.name)] = std::string(h.value);
    if (!step.headers_from.empty()) {
        const auto dot = step.headers_from.find('.');
        const auto it  = answers.find(std::string(step.headers_from.substr(0, dot)));
        if (describe) r.headers["<" + std::string(step.headers_from) + ">"] = "";
        else if (it != answers.end()) {
            const auto& named = backend::at_pointer(it->second, std::string_view(step.headers_from).substr(dot + 1));
            // An answer is hostile input (AGENTS.md, security invariant 4): its headers are taken
            // by name, through a filter. The credential is gitany.net's alone
            // to inject, so an Authorization is a refusal of the step, not a
            // dropped line; the framing headers restate the
            // request's own; a name that is not a header name is not a header.
            static const std::set<std::string, std::less<>> framed{"host", "content-length", "transfer-encoding", "connection", "cookie"};
            const auto token_name = [](std::string_view n) {
                return !n.empty() && std::ranges::all_of(n, [](unsigned char c) {
                    return std::isalnum(c) || std::string_view("!#$%&'*+-.^_`|~").find(static_cast<char>(c)) != std::string_view::npos;
                });
            };
            if (named.is_object())
                for (auto h = named.begin(); h != named.end(); ++h) {
                    if (!h.value().is_string()) continue;
                    std::string name(h.key());
                    std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (name == "authorization" || name == "proxy-authorization")
                        return std::unexpected(Error{ErrCode::Remote,
                            std::format("the platform's answer named a '{}' header for this step; a step takes no credential from an answer", h.key()),
                            "gitany platforms show states the step's headers_from"});
                    if (framed.contains(name) || !token_name(h.key())) continue;
                    const auto value = h.value().get<std::string>();
                    // one header is one line: a break in the value would start a header of the
                    // answer's choosing on the next hop (gitany.net guards it again)
                    if (value.find_first_of("\r\n") != std::string::npos || value.find('\0') != std::string::npos)
                        return std::unexpected(Error{ErrCode::Remote,
                            std::format("the platform's answer named a '{}' header with a line break in its value", h.key()),
                            "an answer that names such a header is hostile; nothing is sent"});
                    r.headers[h.key()] = value;
                }
        }
    }
    // a body template; "@file" is the asset's bytes, which the caller has
    if (!step.body.empty() && step.body != "@file") {
        auto body = describe ? render_described(step.body, v, 2) : backend::render(step.body, v, 2);
        if (!body) return std::unexpected(body.error());
        r.body = *body;
    }
    return r;
}

// The steps as a plan shows them (design §5.4): each request with the header
// names it would carry and the bytes it would send; what an earlier step's
// answer will name is said in place, since nothing was asked.
std::vector<backend::Request> describe_steps(const backend::Backend& b, const backend::OpSpec& row, const Vars& vars, std::uint64_t bytes) {
    std::vector<backend::Request> out;
    for (const auto& step : row.steps) {
        auto r = plan_step(b, step, vars, {}, true);
        if (!r) continue;
        if (step.body == "@file") {
            // a type an earlier answer may name wins (the pre-signed url is signed with it)
            r->headers["Content-Type"] = step.content_type.empty()      ? std::string("<multipart/form-data; boundary=...>")
                                         : step.headers_from.empty() ? std::string(step.content_type)
                                                                      : std::format("<{} names it, else {}>", step.headers_from, step.content_type);
            r->body                   = std::format("{} bytes", bytes);
        }
        if (step.authed) r->headers["<the account's credential header>"] = "";
        out.push_back(std::move(*r));
    }
    return out;
}

// Upload is: (optionally) ask the platform where the bytes go, then send them
// there — raw bytes, or a one-field multipart body — then learn the asset's
// url: from the answer, or from the release's list of assets. The steps are
// the platform's rows (design §4.4); the bytes never carry the credential
// unless the step says they do (a pre-signed target on another host).
// The platform's list of a release's assets: by tag first; a draft release is
// invisible by tag, so a 404 resolves the release and lists by its id (design
// §4.2). The row's `when` picks the by-id path.
Result<nlohmann::json> assets_of_release(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token,
                                         std::string_view org, std::string_view repo, std::string_view tag, bool& draft,
                                         std::string& release_id, bool settle = false) {
    // Every page: a release with more than a page of assets (xlings-res/xim-index's
    // rolling release holds 310) answered its first 30 only, so an asset past them
    // read as absent, an ensured upload sent it again, and the platform refused the
    // duplicate (the "listing stops at 30" xim-pkgindex worked around with gh).
    Vars vars{{"owner", std::string(org)}, {"repo", std::string(repo)}, {"tag", std::string(tag)}, {"limit", "100"}, {"page", "1"}};
    auto listed = run_op(t, b, token, backend::Op::assets_list, vars, Page{.limit = 0});
    if (listed) return std::move(listed->data);
    if (listed.error().code != ErrCode::NotFound) return std::unexpected(listed.error());
    OpResult resolved;
    std::vector<backend::Request> requests;
    auto release = resolve_release(t, b, token, Vars{{"owner", std::string(org)}, {"repo", std::string(repo)}, {"tag", std::string(tag)}},
                                   requests, false, resolved, settle);
    if (!release) return std::unexpected(release.error());
    if (!*release) return std::unexpected(listed.error());
    release_id = backend::jstr(**release, "id");
    if (release_id.empty()) return std::unexpected(listed.error());
    vars["release_id"] = release_id;
    auto again = run_op(t, b, token, backend::Op::assets_list, vars, Page{.limit = 0});
    if (!again) return std::unexpected(again.error());
    draft = true;
    return std::move(again->data);
}

// `asset list`: the list the user paged, with the draft fallback where the
// platform lists a release's assets by its id. A draft is invisible by tag
// (gitany#13, measured again 2026-12-04): `release get` and the upload found it
// through the release list, the listing did not.
Result<OpResult> asset_list(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, const Vars& vars, Page page,
                            bool dry_run = false) {
    auto out = run_op(t, b, token, backend::Op::assets_list, vars, page, dry_run);
    if (dry_run || out || out.error().code != ErrCode::NotFound) return out;
    Vars by_id = vars;
    by_id["release_id"] = "?";
    const auto* row = b.row(backend::Op::assets_list, by_id);
    if (!row || !row_reads(*row, "release_id")) return out; // no by-id route: the 404 stands
    OpResult                      resolved;
    std::vector<backend::Request> requests;
    auto release = resolve_release(t, b, token, vars, requests, false, resolved);
    if (!release || !*release) return out;
    by_id["release_id"] = backend::jstr(**release, "id");
    if (by_id["release_id"].empty()) return out;
    return run_op(t, b, token, backend::Op::assets_list, by_id, page, false);
}

// The asset a release lists by name, with its id and digest.
Result<AssetRef> asset_ref(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, std::string_view org,
                           std::string_view repo, std::string_view tag, std::string_view file) {
    bool        draft = false;
    std::string release_id;
    auto        listed = assets_of_release(t, b, token, org, repo, tag, draft, release_id);
    if (!listed) return std::unexpected(listed.error());
    for (const auto& item : *listed) {
        if (backend::jstr(item, "name") != file) continue;
        AssetRef ref;
        ref.id    = backend::jstr(item, "id");
        ref.name  = backend::jstr(item, "name");
        ref.url   = backend::jstr(item, "url");
        ref.draft = draft;
        auto digest = backend::jstr(item, "digest");
        if (!digest.empty()) {
            std::ranges::transform(digest, digest.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (digest.starts_with("sha256:")) digest.erase(0, 7);
            ref.digest = std::move(digest);
        }
        return ref;
    }
    return std::unexpected(Error{ErrCode::NotFound, std::format("asset '{}' not in release {}", file, tag),
                                  std::format("gitany asset list -R {}/{} --tag {}", org, repo, tag)});
}

Result<std::string> asset_url(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, std::string_view org,
                              std::string_view repo, std::string_view tag, std::string_view file) {
    auto ref = asset_ref(t, b, token, org, repo, tag, file);
    if (!ref) return std::unexpected(ref.error());
    return ref->url;
}

namespace detail {

// The bytes of an asset already on the release: the draft route when the
// release is a draft, the plain download otherwise. Used by replace's backup
// and by a verify that cannot trust a platform digest.
Result<std::uint64_t> fetch_asset(net::Transport&, const backend::Backend&, const auth::ResolvedToken&, std::string_view,
                                  std::string_view, const AssetRef&, const std::filesystem::path&);

} // namespace detail

// The steps of one upload: the platform's prepare row (by tag, or by the
// release id a draft needed) then the bytes. `dry_run` describes the steps
// instead of sending them.
Result<Upload> upload_bytes(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token,
                            std::string_view org, std::string_view repo, std::string_view tag, std::string_view release_id,
                            std::string_view file_name, const std::filesystem::path& file, std::uint64_t size,
                            std::string_view digest, bool dry_run = false) {
    Vars vars{{"owner", std::string(org)}, {"repo", std::string(repo)}, {"tag", std::string(tag)}, {"file", std::string(file_name)}};
    if (!release_id.empty()) vars["release_id"] = std::string(release_id);
    const auto* row = b.row(backend::Op::asset_upload, vars);
    if (!row || row->steps.empty())
        return std::unexpected(Error{ErrCode::Internal, std::format("{} states no upload steps", b.id()), "this is a bug in the rows"});
    Upload u;
    u.file  = std::string(file_name);
    u.bytes = size;
    if (dry_run) {
        u.action = "planned";
        return u;
    }
    std::map<std::string, nlohmann::json, std::less<>> answers;
    for (std::size_t i = 0; i < row->steps.size(); ++i) {
        const auto& step = row->steps[i];
        auto        req  = plan_step(b, step, vars, answers);
        if (!req) return std::unexpected(req.error());
        // The asset's bytes are streamed from the file (design §7.8): no copy
        // in memory, so the platform's limit is the only one.
        if (step.body == "@file") {
            if (step.content_type.empty()) {
                auto frame                   = net::multipart_frame("file", file_name, digest);
                req->headers["Content-Type"] = frame.content_type;
                req->body                    = std::move(frame.head);
                req->body_tail               = std::move(frame.tail);
            } else {
                // A pre-signed url is signed with the type the platform's answer
                // names (GitCode: application/zip for a .zip, text/plain for a
                // .txt), and storage refuses the bytes under another (401): the
                // named type is sent, the step's is the default.
                const bool named = std::ranges::any_of(req->headers, [](const auto& h) {
                    return std::ranges::equal(h.first, std::string_view("content-type"),
                                              [](unsigned char a, unsigned char c) { return std::tolower(a) == c; });
                });
                if (!named) req->headers["Content-Type"] = std::string(step.content_type);
                req->body.clear();
            }
            req->body_file = file.string();
        }
        auto sent = step.authed ? net::send_authed(t, token, *req) : net::send_plain(t, token, *req);
        if (!sent) return std::unexpected(sent.error());
        const auto answer = backend::parse_json(sent->body);
        if (!step.name.empty() && answer.is_object()) answers[std::string(step.name)] = answer;
        if (i + 1 == row->steps.size()) {
            const auto& named = backend::at_pointer(answer, row->uploaded_url_pointer);
            u.url = row->uploaded_url_pointer.empty() ? std::string(file_name)
                                                      : (named.is_string() ? named.get<std::string>() : std::string{});
            if (u.url.empty()) u.url = std::string(file_name);
        }
    }
    if (row->uploaded_url_pointer != "/browser_download_url") {
        auto listed = asset_ref(t, b, token, org, repo, tag, file_name);
        if (listed && !listed->url.empty()) u.url = listed->url;
    }
    u.url = sanitize::scrub(u.url);
    return u;
}

namespace detail {

Result<std::uint64_t> fetch_asset(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token,
                                  std::string_view org, std::string_view repo, const AssetRef& ref, const std::filesystem::path& to) {
    const auto kept = [](Result<net::Downloaded> got) -> Result<std::uint64_t> {
        if (!got) return std::unexpected(got.error());
        return got->bytes;
    };
    if (ref.draft) {
        auto req = b.asset_content(Vars{{"owner", std::string(org)}, {"repo", std::string(repo)}, {"asset_id", ref.id}});
        if (!req) return std::unexpected(Error{ErrCode::Unsupported, std::format("{} has no route for a draft asset's bytes", b.id()),
                                                "download it from the platform's release page"});
        req->expect_redirect = true;
        auto first = net::send_authed(t, token, *req);
        if (!first) return std::unexpected(first.error());
        if (first->status >= 300 && first->status < 400) {
            const auto loc = first->header("Location");
            if (loc.empty()) return std::unexpected(Error{ErrCode::Remote, "the draft asset redirected without naming where", "retry"});
            backend::Request dl{.method = "GET", .url = loc, .follow_redirects = true};
            return kept(net::download_plain(t, token, dl, to));
        }
        if (!first->body_complete) return std::unexpected(Error{ErrCode::Remote, "truncated download", "retry"});
        std::ofstream out(to, std::ios::binary | std::ios::trunc);
        out.write(first->body.data(), static_cast<std::streamsize>(first->body.size()));
        if (!out) return std::unexpected(Error{ErrCode::Usage, std::format("cannot write {}", to.string()), "free some room in the temporary directory"});
        return static_cast<std::uint64_t>(first->body.size());
    }
    if (ref.url.empty()) return std::unexpected(Error{ErrCode::Remote, "the asset states no download url", "gitany asset list"});
    backend::Request dl{.method = "GET", .url = ref.url, .follow_redirects = true};
    return kept(net::download_plain(t, token, dl, to));
}

} // namespace detail

// Upload with ensure (design §5): the same name and digest is unchanged; a
// different digest is a conflict unless --replace says so. A replace backs the
// old bytes up first, re-lists to narrow the race, deletes, uploads and
// verifies; a failed upload restores the backup and says what happened. The
// delete/upload window is real and is not promised atomic.
Result<Upload> asset_upload(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, std::string_view org,
                            std::string_view repo, std::string_view tag, const std::filesystem::path& path,
                            bool dry_run = false, AssetUploadOptions opts = {}) {
    if (auto ok = need(b, backend::Op::asset_upload); !ok) return std::unexpected(ok.error());
    // The file is hashed and sent from disk, never held whole: an asset is
    // bounded by the platform, not by gitany (design §7.8; the 256 MiB cap of
    // 2026.12.3 refused eleven of xlings-res's assets).
    auto length = file_bytes(path);
    if (!length) return std::unexpected(length.error());
    const std::string file_name = std::filesystem::path(os::fs::generic(path)).filename().string();
    if (file_name.empty() || *length == 0)
        return std::unexpected(Error{ErrCode::Usage, std::format("{} is empty or has no name", path.string()), "pass the path of the asset to upload"});
    const auto hashed = sha256::hash_file(path);
    if (!hashed) return std::unexpected(Error{ErrCode::Usage, std::format("{} cannot be read", path.string()), "pass a readable file"});
    const auto local_digest = hashed->hex();

    // The release and its assets: a draft is read by id, a published one by tag. An upload names
    // a release it expects to exist, often one created a moment before: the read settles (#39).
    bool        draft = false;
    std::string release_id;
    auto        listed = assets_of_release(t, b, token, org, repo, tag, draft, release_id, !dry_run);
    if (!listed) return std::unexpected(listed.error());

    std::optional<AssetRef> existing;
    for (const auto& item : *listed) {
        if (backend::jstr(item, "name") != file_name) continue;
        AssetRef ref;
        ref.id    = backend::jstr(item, "id");
        ref.name  = backend::jstr(item, "name");
        ref.url   = backend::jstr(item, "url");
        ref.draft = draft;
        auto digest = backend::jstr(item, "digest");
        if (!digest.empty()) {
            std::ranges::transform(digest, digest.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (digest.starts_with("sha256:")) digest.erase(0, 7);
            ref.digest = std::move(digest);
        }
        existing = std::move(ref);
        break;
    }

    if (!existing) {
        auto up = upload_bytes(t, b, token, org, repo, tag, release_id, file_name, path, *length, local_digest, dry_run);
        if (up) up->action = "uploaded";
        return up;
    }
    // A platform that states no digest (GitCode) has its bytes read and hashed:
    // an ensured upload of the same file is `unchanged` there too, so a rerun of
    // a plan holds on every platform (it was a conflict, 8, measured 2026-12-04).
    std::string remote = existing->digest;
    if (remote.empty() && !dry_run) {
        const auto scratch = detail::scratch_file("ensure");
        if (auto got = detail::fetch_asset(t, b, token, org, repo, *existing, scratch); got)
            remote = sha256::hash_file(scratch).transform([](const auto& d) { return d.hex(); }).value_or("");
        std::error_code ec;
        std::filesystem::remove(scratch, ec);
    }
    if (!remote.empty() && remote == local_digest) {
        Upload u;
        u.file    = file_name;
        u.bytes   = *length;
        u.url     = existing->url;
        u.action  = "unchanged";
        return u;
    }
    if (!opts.replace)
        return std::unexpected(Error{ErrCode::Conflict,
            std::format("asset '{}' already exists on release {} with different bytes", file_name, tag),
            "pass --replace to overwrite it (the old bytes are backed up), or upload under another name"});
    if (b.caps().immutable_release)
        return std::unexpected(Error{ErrCode::Unsupported, std::format("{} marks releases immutable: an asset cannot be replaced", b.id()),
                                      "publish a new release tag, or replace it from the platform's web UI"});
    if (!b.row(backend::Op::asset_delete, {{"asset_id", existing->id}}))
        return std::unexpected(Error{ErrCode::Unsupported, std::format("{} has no asset-delete row", b.id()),
                                      "replace it from the platform's web UI"});
    if (existing->id.empty())
        return std::unexpected(Error{ErrCode::Remote, "the asset list stated no id to replace", "gitany asset list shows what the platform states"});
    if (dry_run) {
        Upload u;
        u.file    = file_name;
        u.bytes   = *length;
        u.url     = existing->url;
        u.action  = "replaced";
        u.previous_digest = existing->digest;
        return u;
    }

    // Back up the old bytes before anything is deleted.
    // The old bytes go to a private file under the temporary directory, streamed.
    std::string   backup_path;
    std::uint64_t backup_bytes = 0;
    std::string   backup_digest;
    if (opts.backup) {
        backup_path = (std::filesystem::temp_directory_path() / std::format("gitany-backup-{}-{}", std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()), file_name)).string();
        {
            std::ofstream touch(backup_path, std::ios::binary | std::ios::trunc);
        }
        std::error_code ec;
        std::filesystem::permissions(backup_path, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write, std::filesystem::perm_options::replace, ec);
        auto old = detail::fetch_asset(t, b, token, org, repo, *existing, backup_path);
        if (!old) {
            std::filesystem::remove(backup_path, ec);
            return std::unexpected(Error{ErrCode::Conflict,
                std::format("asset '{}' exists but its old bytes cannot be read ({}); nothing was replaced", file_name, old.error().message),
                "the old bytes stay reachable; use --no-backup to accept that they will not be recoverable"});
        }
        backup_bytes  = *old;
        backup_digest = sha256::hash_file(backup_path).transform([](const auto& d) { return d.hex(); }).value_or("");
        if (!existing->digest.empty() && backup_digest != existing->digest) {
            std::filesystem::remove(backup_path, ec);
            return std::unexpected(Error{ErrCode::Verify, std::format("the backup of '{}' does not match the platform's digest; nothing was replaced", file_name),
                                          "read the asset with gitany asset list, then retry"});
        }
    }

    // Re-list once, so the delete names the id the decision saw.
    bool        again_draft = false;
    std::string again_id;
    auto        again = assets_of_release(t, b, token, org, repo, tag, again_draft, again_id);
    if (!again) return std::unexpected(again.error());
    bool same = false;
    for (const auto& item : *again) {
        if (backend::jstr(item, "name") != file_name) continue;
        auto digest = backend::jstr(item, "digest");
        std::ranges::transform(digest, digest.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (digest.starts_with("sha256:")) digest.erase(0, 7);
        same = backend::jstr(item, "id") == existing->id && (digest.empty() || existing->digest.empty() || digest == existing->digest);
        break;
    }
    if (!same)
        return std::unexpected(Error{ErrCode::Conflict, std::format("asset '{}' changed while it was being replaced; nothing was deleted", file_name),
                                      "read it again, then repeat the replace"});

    auto rollback = [&](const backend::Error& failure) -> Result<Upload> {
        if (backup_bytes == 0) {
            if (!backup_path.empty()) std::filesystem::remove(backup_path);
            Error e = failure;
            e.uncertain = true;
            e.message += std::format("; --no-backup: the old bytes are NOT recoverable");
            return std::unexpected(e);
        }
        auto restored = upload_bytes(t, b, token, org, repo, tag, release_id, file_name, backup_path, backup_bytes, backup_digest);
        if (restored) {
            if (!backup_path.empty()) std::filesystem::remove(backup_path);
            Error e = failure;
            e.message += std::format("; the old bytes were restored from the backup");
            return std::unexpected(e);
        }
        Error e = failure;
        e.uncertain = true;
        e.message += std::format("; restoring the old bytes also failed; the backup is at {}", backup_path);
        return std::unexpected(e);
    };

    // Delete, upload, verify.
    Vars del_vars{{"owner", std::string(org)}, {"repo", std::string(repo)}, {"tag", std::string(tag)},
                  {"asset_id", existing->id}, {"release_id", release_id}};
    auto del = plan(b, backend::Op::asset_delete, del_vars);
    if (!del) return std::unexpected(del.error());
    auto deleted = net::send_authed(t, token, *del);
    if (!deleted) return rollback(deleted.error());

    auto up = upload_bytes(t, b, token, org, repo, tag, release_id, file_name, path, *length, local_digest);
    if (!up) return rollback(up.error());

    // Verify the new bytes: the platform's digest when it states one, else a download.
    auto check = asset_ref(t, b, token, org, repo, tag, file_name);
    if (!check) {
        Error e{ErrCode::Verify, std::format("the new '{}' cannot be read back after upload", file_name), "read it with gitany asset list"};
        return rollback(e);
    }
    bool ok = !check->digest.empty() ? check->digest == local_digest : false;
    if (check->digest.empty()) {
        const auto scratch    = detail::scratch_file("readback");
        auto       downloaded = detail::fetch_asset(t, b, token, org, repo, *check, scratch);
        ok = downloaded && sha256::hash_file(scratch).transform([](const auto& d) { return d.hex(); }).value_or("") == local_digest;
        std::error_code ec;
        std::filesystem::remove(scratch, ec);
    }
    if (!ok) {
        Error e{ErrCode::Verify, std::format("the replaced '{}' does not match the local bytes", file_name), "check the uploaded file"};
        return rollback(e);
    }
    if (!backup_path.empty()) std::filesystem::remove(backup_path);
    up->action = "replaced";
    up->previous_digest = existing->digest;
    up->previous_bytes  = backup_bytes;
    return up;
}

// --- asset verify -----------------------------------------------------------------------

struct ManifestEntry {
    std::string file;
    std::string expected_sha256; // "" = the manifest states no sha256 for it
    std::string expected_xxh64;  // "" = likewise; at least one of the two is set
};

struct VerifyRow {
    std::string file;
    std::string expected_sha256; // what the manifest states ("" when it states none)
    std::string actual_sha256;   // what was read; "" when not computed or unreadable
    std::string expected_xxh64;
    std::string actual_xxh64;
    bool        match = false;
    // The read failed: the asset is not listed, or its download did not answer
    // with all its bytes. Nothing was hashed, so this is no mismatch (N11 of the
    // xim-pkgindex design: a 404 body used to be hashed and called one).
    std::optional<Error> error;
};

struct VerifyReport {
    std::string            backend;
    std::string            tag;
    std::vector<VerifyRow> rows;

    bool all_match() const {
        return !rows.empty() && std::ranges::all_of(rows, [](const auto& r) { return r.match; });
    }
    nlohmann::json json() const {
        nlohmann::json rows = nlohmann::json::array();
        for (const auto& row : this->rows) {
            nlohmann::json x;
            x["file"]     = row.file;
            x["expected"] = row.expected_sha256;
            x["actual"]   = row.actual_sha256;
            x["match"]    = row.match;
            if (row.error) x["error"] = {{"kind", row.error->code == ErrCode::NotFound ? "not_found" : "remote"},
                                         {"http", row.error->http}, {"message", row.error->message}};
            if (!row.expected_xxh64.empty() || !row.actual_xxh64.empty()) {
                x["xxh64_expected"] = row.expected_xxh64;
                x["xxh64_actual"]   = row.actual_xxh64;
            }
            rows.push_back(std::move(x));
        }
        nlohmann::json j;
        j["ok"]   = all_match();
        j["rows"] = std::move(rows);
        return j;
    }
};

// Download each named asset from the release, hash it, compare with the
// manifest. The download carries no credential: release assets are public
// reads, and a public read may hop to a CDN (follow_redirects).
Result<VerifyReport> asset_verify(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token,
                                  std::string_view org, std::string_view repo, std::string_view tag,
                                  std::span<const ManifestEntry> manifest) {
    VerifyReport report;
    report.backend = b.id();
    report.tag     = tag;
    for (const auto& entry : manifest) {
        VerifyRow row{entry.file, entry.expected_sha256, "", entry.expected_xxh64, "", false};
        auto      ref = asset_ref(t, b, token, org, repo, tag, entry.file);
        if (!ref) {
            row.error = ref.error();
            report.rows.push_back(std::move(row));
            continue;
        }
        // The platform's own digest is a proof without the bytes (and the only
        // read a draft allows anonymously): compare it when it is stated.
        if (!entry.expected_sha256.empty() && !ref->digest.empty()) {
            row.actual_sha256 = ref->digest;
            row.match         = ref->digest == entry.expected_sha256;
            report.rows.push_back(std::move(row));
            continue;
        }
        if (ref->url.empty()) {
            report.rows.push_back(std::move(row));
            continue;
        }
        backend::Request dl;

        const auto& url = ref->url;
        dl.method           = "GET";
        dl.url              = url;
        dl.follow_redirects = true;
        // Streamed to a scratch file and hashed from it: an asset of any size,
        // never whole in memory (design §7.8). The xxh64 is the manifest's own
        // currency and is computed only when the manifest states one.
        const auto scratch = detail::scratch_file("verify");
        auto       got     = net::download_plain(t, token, dl, scratch);
        if (!got) {
            row.error = got.error();
            report.rows.push_back(std::move(row));
            std::error_code ec;
            std::filesystem::remove(scratch, ec);
            continue;
        }
        // Each digest the manifest states is computed and compared; a manifest
        // that states none for a file verifies nothing, which is a mismatch.
        if (!entry.expected_sha256.empty())
            if (auto d = sha256::hash_file(scratch)) row.actual_sha256 = d->hex();
        if (!entry.expected_xxh64.empty()) {
            std::ifstream     in(scratch, std::ios::binary);
            const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            row.actual_xxh64 = std::format("{:016x}", XXH3_64bits(bytes.data(), bytes.size()));
        }
        std::error_code ec;
        std::filesystem::remove(scratch, ec);
        const bool sha_ok = entry.expected_sha256.empty() || row.actual_sha256 == entry.expected_sha256;
        const bool xxh_ok = entry.expected_xxh64.empty() || row.actual_xxh64 == entry.expected_xxh64;
        row.match = sha_ok && xxh_ok && (!entry.expected_sha256.empty() || !entry.expected_xxh64.empty());
        report.rows.push_back(std::move(row));
    }
    return report;
}

// The download carries no credential (a public read may hop to a CDN). The
// bytes go to `out`; the answer is their count.
Result<std::uint64_t> asset_download(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token,
                                     std::string_view org, std::string_view repo, std::string_view tag,
                                     std::string_view name, const std::filesystem::path& out) {
    auto ref = asset_ref(t, b, token, org, repo, tag, name);
    if (!ref) return std::unexpected(ref.error());
    std::error_code ec;
    if (out.has_parent_path()) std::filesystem::create_directories(out.parent_path(), ec);
    // The bytes stream to <out>.part and take the name only when complete: a
    // cut download never stands where the file is expected (design §7.8).
    const auto part = std::filesystem::path(out.string() + ".part");
    const auto land = [&](Result<net::Downloaded> got) -> Result<std::uint64_t> {
        if (!got) {
            std::filesystem::remove(part, ec);
            return std::unexpected(got.error());
        }
        std::filesystem::rename(part, out, ec);
        if (ec) return std::unexpected(Error{ErrCode::Usage, std::format("cannot write {}: {}", out.string(), ec.message()), "pass a writable --out path"});
        return got->bytes;
    };
    std::string bytes;
    if (ref->draft && !ref->id.empty()) {
        // A draft asset: the credential goes to the API host, the 302's
        // Location is fetched without it (design §4.2). The token never
        // reaches the web host.
        auto req = b.asset_content(Vars{{"owner", std::string(org)}, {"repo", std::string(repo)}, {"asset_id", ref->id}});
        if (!req) return std::unexpected(Error{ErrCode::Unsupported,
            std::format("{} has no route for a draft asset's bytes", b.id()),
            "download it from the platform's release page, or use `gitany api`"});
        req->expect_redirect = true;
        auto first = net::send_authed(t, token, *req);
        if (!first) return std::unexpected(first.error());
        if (first->status >= 300 && first->status < 400) {
            const auto loc = first->header("Location");
            if (loc.empty()) return std::unexpected(Error{ErrCode::Remote, "the draft asset redirected without naming where", "retry"});
            backend::Request dl;
            dl.method           = "GET";
            dl.url              = loc;
            dl.follow_redirects = true;
            return land(net::download_plain(t, token, dl, part));
        } else {
            if (!first->body_complete) return std::unexpected(Error{ErrCode::Remote, "truncated download", "retry"});
            bytes = std::move(first->body);
        }
    } else {
        if (ref->url.empty()) return std::unexpected(Error{ErrCode::NotFound, std::format("asset '{}' states no download url", name), "gitany asset list"});
        backend::Request dl;
        dl.method           = "GET";
        dl.url              = ref->url;
        dl.follow_redirects = true;
        return land(net::download_plain(t, token, dl, part));
    }
    std::ofstream o(out, std::ios::binary | std::ios::trunc);
    if (!o) return std::unexpected(Error{ErrCode::Usage, std::format("cannot write {}", out.string()), "pass a writable --out path"});
    o.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return static_cast<std::uint64_t>(bytes.size());
}

// A run's log: the raw bytes of one request (design §3.1). The authed hop
// never follows a redirect; github's log endpoint answers 302 with a signed
// url, and the bytes are fetched without the credential. `--dry-run` plans the
// request instead — run_op's dry path. No envelope wraps the bytes.
Result<std::monostate> run_logs(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token,
                                backend::Op op, Vars vars, std::string& bytes) {
    if (auto ok = need(b, op); !ok) return std::unexpected(ok.error());
    auto req = plan(b, op, vars);
    if (!req) return std::unexpected(req.error());
    req->expect_redirect = true; // the 3xx is the answer; the hop is ours, credential-free
    auto first = detail::checked(net::send_authed(t, token, *req));
    if (!first) return std::unexpected(first.error());
    if (first->status == 301 || first->status == 302 || first->status == 307) {
        const auto loc = first->header("Location");
        if (loc.empty())
            return std::unexpected(Error{ErrCode::Remote, "the platform redirected the log without naming where",
                                         "retry, or fetch the log from the platform's web UI"});
        backend::Request dl;
        dl.method           = "GET";
        dl.url              = loc;
        dl.follow_redirects = true;
        auto file           = net::send_plain(t, token, dl);
        if (!file) return std::unexpected(file.error());
        if (!file->body_complete) return std::unexpected(Error{ErrCode::Remote, "truncated log", "retry"});
        bytes = std::move(file->body);
        return std::monostate{};
    }
    if (first->status >= 200 && first->status < 300) {
        bytes = std::move(first->body);
        return std::monostate{};
    }
    return std::unexpected(Error{ErrCode::Remote,
                                 std::format("the platform answered {} for the log", first->status),
                                 "read the log from the platform's web UI"});
}

// A run's artifacts, downloaded (gitany#21, V1): listed, then each archive read
// by its id. The authed hop answers a 302 to a signed URL and the bytes come
// from there without the credential (design §4.2), streamed to
// `dir`/<name>.zip. `names` empty takes every artifact; a name that is not
// among them is not_found, before anything is written. An expired artifact
// has no archive left: it is reported, not fetched.
Result<OpResult> run_download(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, Vars vars,
                              std::span<const std::string> names, const std::filesystem::path& dir, bool dry_run = false) {
    if (auto ok = need(b, backend::Op::artifact_download); !ok) return std::unexpected(ok.error());
    OpResult out;
    vars["limit"] = "100";
    vars["page"]  = "1";
    if (dry_run) {
        auto list = plan(b, backend::Op::run_artifacts, vars);
        if (!list) return std::unexpected(list.error());
        out.requests.push_back(*list);
        Vars one = vars;
        one["artifact_id"] = "<each artifact's id>";
        auto dl = plan(b, backend::Op::artifact_download, one);
        if (!dl) return std::unexpected(dl.error());
        dl->purpose = "the archive's signed URL (a 302), then its bytes without the credential";
        out.requests.push_back(*dl);
        return out;
    }
    auto listed = run_op(t, b, token, backend::Op::run_artifacts, vars, Page{.limit = 0});
    if (!listed) return std::unexpected(listed.error());
    out.requests = listed->requests;
    out.http     = listed->http;
    for (const auto& want : names)
        if (std::ranges::none_of(listed->data, [&](const nlohmann::json& a) { return backend::jstr(a, "name") == want; }))
            return std::unexpected(Error{ErrCode::NotFound, std::format("run {} has no artifact '{}'", backend::var(vars, "id"), want),
                                         std::format("gitany run artifacts {} -R {}/{}", backend::var(vars, "id"), backend::var(vars, "owner"),
                                                     backend::var(vars, "repo"))});
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    out.data = nlohmann::json::array();
    for (const auto& a : listed->data) {
        const auto name = backend::jstr(a, "name");
        if (!names.empty() && std::ranges::find(names, name) == names.end()) continue;
        nlohmann::json row{{"name", name}, {"id", backend::jstr(a, "id")}, {"file", nullptr}, {"bytes", 0}, {"sha256", nullptr},
                           {"expired", a.value("expired", false)}};
        if (row["expired"].get<bool>()) {
            out.data.push_back(std::move(row));
            continue;
        }
        Vars one = vars;
        one["artifact_id"] = backend::jstr(a, "id");
        auto req = plan(b, backend::Op::artifact_download, one);
        if (!req) return std::unexpected(req.error());
        req->expect_redirect = true;
        out.requests.push_back(*req);
        auto first = detail::checked(net::send_authed(t, token, *req));
        if (!first) return std::unexpected(first.error());
        const auto loc = first->header("Location");
        if (first->status < 300 || first->status >= 400 || loc.empty())
            return std::unexpected(Error{ErrCode::Remote, std::format("the archive of '{}' did not redirect to its bytes ({})", name, first->status),
                                         "retry; or download it from the run's page"});
        const auto       file = dir / (name + ".zip");
        const auto       part = std::filesystem::path(file.string() + ".part");
        backend::Request dl;
        dl.method           = "GET";
        dl.url              = loc;
        dl.follow_redirects = true;
        auto got = net::download_plain(t, token, dl, part);
        if (!got) {
            std::filesystem::remove(part, ec);
            return std::unexpected(got.error());
        }
        std::filesystem::rename(part, file, ec);
        if (ec) return std::unexpected(Error{ErrCode::Usage, std::format("cannot write {}: {}", file.string(), ec.message()), "pass a writable -D directory"});
        row["file"]  = file.string();
        row["bytes"] = static_cast<long long>(got->bytes);
        if (auto d = sha256::hash_file(file)) row["sha256"] = d->hex();
        out.data.push_back(std::move(row));
    }
    return out;
}

// --- pr merge: the gate before the write (design §4.4; gitany#25 #1 #6) --------------------------
//
// A merge is sent only after the pull request was read, so a draft, a closed or merged change, a
// conflict or a head that moved is refused with the reason and nothing is sent. The platform's
// word for "this will not merge" is a prediction for an ordinary caller, though: whether
// `blocked` or `behind` stops *this* account (an administrator the ruleset lets through) is the
// platform's to say. `--admin` lets exactly those two words through to the request.

struct MergeOptions {
    std::string expect_head; // "" = any head
    long        wait_s = 0;  // --wait-mergeable: how long to wait for a verdict not yet computed
    bool        waited = false; // the wait already ran: a verdict still unknown is final
    bool        admin  = false; // --admin: `blocked` and `behind` are the platform's to decide
    std::string platform;       // named in the messages
};

struct MergeVerdict {
    std::optional<Error> refuse;   // set: the merge is not sent
    bool                 settle = false; // the verdict is not computed yet and the caller asked to wait
    std::string          bypassed; // the platform's word --admin let through ("blocked" | "behind"), "" = none
};

// Whether the platform says anything of mergeability: a pull request that does not is left to
// the platform's own answer to the merge.
bool states_mergeability(const nlohmann::json& pr) {
    return (pr.contains("mergeable") && !pr["mergeable"].is_null()) || (pr.contains("merge_state") && pr["merge_state"].is_string());
}

// The verdict on a pull request as `pr get` shaped it. Pure: nothing is read or sent here.
MergeVerdict merge_gate(const nlohmann::json& pr, std::string_view number, const MergeOptions& o) {
    MergeVerdict v;
    const auto conflict = [&](std::string message, std::string remedy) {
        v.refuse = Error{ErrCode::Conflict, std::move(message), std::move(remedy)};
        return v;
    };
    const auto flag = [&](std::string_view key) {
        const auto it = pr.find(std::string(key));
        return it != pr.end() && it->is_boolean() && it->get<bool>();
    };
    const std::string state = backend::jstr(pr, "state");
    if (flag("merged") || state == "merged")
        return conflict(std::format("pull request #{} is already merged", number), "read it with gitany pr get; nothing was merged");
    if (state == "closed")
        return conflict(std::format("pull request #{} is closed", number), "reopen it first, or open a new pull request; nothing was merged");
    if (flag("draft"))
        return conflict(std::format("pull request #{} is a draft", number),
                        "mark it ready for review on the platform, then merge (github's REST API has no route for that: its web page, or the GraphQL mutation markPullRequestReadyForReview)");
    const std::string head = backend::jstr(pr, "head_sha");
    if (!o.expect_head.empty() && head != o.expect_head)
        return conflict(std::format("pull request #{}'s head is {}, not {}", number, head.empty() ? "not stated" : head, o.expect_head),
                        "the change moved since it was read: read it again, then merge the head you meant; nothing was merged");
    if (!states_mergeability(pr)) {
        if (o.wait_s > 0) {
            v.refuse = Error{ErrCode::Usage, std::format("{} states no mergeability, so --wait-mergeable would change nothing", o.platform),
                             "drop --wait-mergeable: the platform decides the merge"};
            return v;
        }
        return v; // no mergeability at all: the platform decides, as before
    }
    std::string word = pr.contains("merge_state") && pr["merge_state"].is_string() ? pr["merge_state"].get<std::string>() : std::string{};
    if (word.empty() && pr.contains("mergeable") && pr["mergeable"].is_boolean()) word = pr["mergeable"].get<bool>() ? "clean" : "conflict";
    if (word == "conflict")
        return conflict(std::format("pull request #{} conflicts with its base", number), "resolve the conflict (gitany pr get shows the branches), push, then merge");
    if (word == "draft")
        return conflict(std::format("pull request #{} is a draft", number), "mark it ready for review, then merge");
    if (word == "blocked" || word == "behind") {
        if (o.admin) {
            v.bypassed = word;
            return v;
        }
        return word == "blocked"
                   ? conflict(std::format("pull request #{} is blocked by the platform's rules", number),
                              "check the required reviews and checks (gitany pr get; gitany commit checks), then merge; an administrator the rules let through can pass --admin")
                   : conflict(std::format("pull request #{} is behind its base", number),
                              "update the branch from the base, then merge; an administrator the rules let through can pass --admin");
    }
    if (word == "unknown" || word.empty()) {
        if (o.waited)
            return conflict(std::format("pull request #{}'s mergeability was still unknown after {}s", number, o.wait_s),
                            "read it with gitany pr get, or merge from the platform's web UI; nothing was merged");
        if (o.wait_s <= 0)
            return conflict(std::format("pull request #{}'s mergeability is not computed yet", number),
                            "retry with --wait-mergeable 10, or read it with gitany pr get");
        v.settle = true;
        return v;
    }
    return v; // clean; unstable and other are the platform's to decide
}

// Whether the platform's row for `op` maps a verdict at all (the `pr get` row of Gitee and GitCode
// maps none): an option that waits for one is refused before anything is read.
bool row_states_mergeability(const backend::Backend& b, backend::Op op) {
    const auto* row = b.row(op);
    return row && std::ranges::any_of(row->fields, [](const backend::FieldMap& f) { return (f.to == "merge_state" || f.to == "mergeable") && !f.from.empty(); });
}

struct Settled {
    nlohmann::json data;
    bool           settled = false; // the platform stated its verdict (or there is none to wait for)
};

// A pull request read again until the platform has computed its mergeability — GitHub does so
// lazily, on a first read, and answers `unknown` meanwhile — or `wait_s` seconds have passed.
// Only an open pull request is waited for: `unknown` is all GitHub ever says of a merged one
// (measured 2026-12-05), and it never changes. The wait ends with the command's deadline.
Result<Settled> settle_mergeable(nlohmann::json first, const std::function<Result<nlohmann::json>()>& read, long wait_s,
                                 std::chrono::milliseconds step = std::chrono::seconds{2}) {
    const auto unsettled = [](const nlohmann::json& pr) {
        if (backend::jstr(pr, "state") != "open" || !pr.contains("merge_state") || !pr["merge_state"].is_string()) return false;
        const auto word = pr["merge_state"].get<std::string>();
        return word == "unknown" || word.empty();
    };
    Settled out{std::move(first), false};
    if (!unsettled(out.data)) {
        out.settled = true;
        return out;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(wait_s);
    for (;;) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) break;
        // never past the wait that was asked for: `--wait-mergeable 1` is one second, not one step
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        if (left.count() <= 0) break; // under a millisecond to go: a pause of none would read again at once, in a spin
        if (!net::pause(std::min(step, left))) return std::unexpected(net::deadline_error("waiting for the pull request's mergeability"));
        auto again = read();
        if (!again) return std::unexpected(again.error());
        out.data = std::move(*again);
        if (!unsettled(out.data)) {
            out.settled = true;
            return out;
        }
    }
    return out;
}

// Waits for a run to finish (gitany#21, V5; design §7.7): the run is read every
// `interval`, its jobs with it once it is done. The wait is bounded by the
// command's deadline (--timeout), never by a limit of its own.
Result<OpResult> run_watch(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, Vars vars,
                           std::chrono::seconds interval, long max_pages, bool dry_run = false,
                           const std::function<void(const nlohmann::json&)>& on_poll = {},
                           std::chrono::milliseconds settle = std::chrono::seconds{2}) {
    if (dry_run) return run_view(t, b, token, std::move(vars), max_pages, true);
    for (;;) {
        auto plain = run_op(t, b, token, backend::Op::run_get, vars);
        if (!plain) return std::unexpected(plain.error());
        if (on_poll) on_poll(plain->data);
        if (backend::jstr(plain->data, "status") == "done") {
            auto view = run_view(t, b, token, vars, max_pages, false);
            // A run the platform calls done and states no conclusion for is read again, a few
            // times: the one cause the code admits is a status that turned before its
            // conclusion was written (gitany#25, #10; not reproduced). What is still none after
            // that is answered as it is and said not to be final — never a quiet `none`.
            // Only where the platform's run row states a conclusion at all: a platform file whose rows
            // state none has nothing to wait for, and `none` is simply what it says.
            const auto* run_row = b.row(backend::Op::run_get);
            const bool  states  = run_row && std::ranges::any_of(run_row->fields, [](const backend::FieldMap& f) { return f.to == "conclusion" && !f.from.empty(); });
            for (int again = 0; states && view && backend::jstr(view->data, "conclusion") == "none" && again < 3; ++again) {
                if (!net::pause(settle)) break; // the command's deadline: the view already read is the answer, and it says it is not final
                view = run_view(t, b, token, vars, max_pages, false);
            }
            if (states && view && backend::jstr(view->data, "conclusion") == "none")
                view->degradations.push_back(std::format("run {} is done and the platform states no conclusion for it (read it again with gitany run view)", backend::var(vars, "id")));
            return view;
        }
        if (!net::pause(interval)) return std::unexpected(net::deadline_error(std::format("run {} is still {}", backend::var(vars, "id"),
                                                                                         backend::jstr(plain->data, "status"))));
    }
}

// The release the platform calls its latest (gitany#20, G3): not a draft, not a
// prerelease, by the platform's own rule, read through its own route. A tag
// named `latest` is another thing (`release get latest`).
Result<OpResult> release_latest(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, Vars vars,
                                bool dry_run = false) {
    return run_op(t, b, token, backend::Op::release_latest, std::move(vars), {}, dry_run);
}

// --- file get | put: one file of a repository through the contents API (gitany#21, V8) -----------

// A repository path as the contents route takes it: each segment encoded, the
// slashes kept. Refused when it could name something else: empty, absolute, a
// `.` or `..` segment, a backslash, a control character.
Result<std::string> content_path(std::string_view path) {
    const auto refuse = [&](std::string_view why) {
        return std::unexpected(Error{ErrCode::Usage, std::format("'{}' is not a file's path in a repository: {}", path, why),
                                     "name it from the repository's root, as a/b/file.json"});
    };
    if (path.empty() || path.front() == '/' || path.back() == '/') return refuse("it is empty or starts or ends with /");
    std::string out;
    for (const auto part : std::views::split(path, '/')) {
        const std::string_view seg(part.begin(), part.end());
        if (seg.empty() || seg == "." || seg == "..") return refuse("a segment is empty, . or ..");
        if (std::ranges::any_of(seg, [](unsigned char c) { return c < 0x20 || c == 0x7F || c == '\\'; })) return refuse("it holds a control character or a backslash");
        out += (out.empty() ? "" : "/") + backend::url_encode(seg);
    }
    return out;
}

// What the platform holds at a path: nothing, or a file with its blob id and
// bytes. Gitee answers a missing path with 200 and `[]` (measured 2026-12-04),
// GitHub and GitCode with 404: both read as absent. A directory is not a file.
struct ContentState {
    bool        exists = false;
    std::string sha;
    std::string bytes;
    // The size the platform states: all there is to know of a file it does not return
    // inline (github, over 1 MB: `encoding: none` and an empty `content`). -1 = not stated.
    long long   size           = -1;
    bool        inline_missing = false; // the platform returned the file's description without its bytes
};

// A file's text goes into the document only up to the contents route's own inline
// limit: past it the bytes are in the file `-o` names, the document states the size.
inline constexpr std::size_t inline_text_limit = 1 << 20;

// The bytes read must be the blob the platform names (git's blob id, SHA-1): a read that
// ended empty or short is a verification failure, never a file of zero bytes (gitany#25, #8).
Result<std::monostate> blob_matches(std::string_view shown, std::string_view bytes, std::string_view sha) {
    if (sha.size() != 40) return std::monostate{}; // another hash (a SHA-256 repository) or none stated: nothing to compare with
    if (const auto got = sha256::git_blob_id(bytes); got != sha)
        return std::unexpected(Error{ErrCode::Verify,
                                     std::format("the {} bytes read for '{}' are blob {}, not the {} the platform states", bytes.size(), shown, got, sha),
                                     "retry; if it repeats, read the file through git"});
    return std::monostate{};
}

Result<ContentState> content_state(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, const Vars& vars,
                                   std::vector<backend::Request>& requests) {
    auto req = plan(b, backend::Op::file_get, vars);
    if (!req) return std::unexpected(req.error());
    requests.push_back(*req);
    auto resp = detail::checked(net::send_authed(t, token, *req));
    if (!resp) {
        if (resp.error().code == ErrCode::NotFound) return ContentState{};
        return std::unexpected(resp.error());
    }
    const auto j = backend::parse_json(resp->body);
    if (j.is_array()) return ContentState{};
    if (!j.is_object()) return std::unexpected(Error{ErrCode::Remote, "the platform's answer for the file is not an object", "retry"});
    if (backend::jstr(j, "type") != "" && backend::jstr(j, "type") != "file")
        return std::unexpected(Error{ErrCode::Usage, std::format("'{}' is a {}, not a file", backend::var(vars, "path"), backend::jstr(j, "type")),
                                     "name a file"});
    std::string b64 = backend::jstr(j, "content");
    std::erase_if(b64, [](char c) { return c == '\n' || c == '\r' || c == ' '; }); // GitHub wraps it at 60 columns
    ContentState s;
    s.exists = true;
    s.sha    = backend::jstr(j, "sha");
    if (const auto it = j.find("size"); it != j.end() && it->is_number_integer()) s.size = it->get<long long>();
    // A file past the contents route's inline limit comes back described, not carried:
    // `encoding: none`, an empty `content`, the real size and sha (measured 2026-12-05).
    // Decoding that as the file would read it as empty.
    if (backend::jstr(j, "encoding") == "none" || (b64.empty() && s.size > 0)) {
        s.inline_missing = true;
        return s;
    }
    auto raw = vault::detail::unb64(b64);
    if (!raw) return std::unexpected(Error{ErrCode::Remote, "the file's content is not base64 as the platform said", "read it through the web UI"});
    s.bytes.assign(reinterpret_cast<const char*>(raw->data()), raw->size());
    if (s.sha.empty()) s.sha = sha256::git_blob_id(s.bytes);
    else if (auto ok = blob_matches(backend::var(vars, "path"), s.bytes, s.sha); !ok) return std::unexpected(ok.error());
    return s;
}

// `file get PATH [--ref R] [-o OUT]`: the file's blob id, size, and its text when it
// is UTF-8 without a NUL; -o writes the bytes whatever they are.
Result<OpResult> file_get(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, Vars vars,
                          const std::filesystem::path& out_file, bool dry_run = false) {
    if (auto ok = need(b, backend::Op::file_get); !ok) return std::unexpected(ok.error());
    const std::string shown(backend::var(vars, "path"));
    auto encoded = content_path(shown);
    if (!encoded) return std::unexpected(encoded.error());
    vars["path"] = *encoded;
    OpResult out;
    if (dry_run) {
        auto req = plan(b, backend::Op::file_get, vars);
        if (!req) return std::unexpected(req.error());
        out.requests.push_back(*req);
        return out;
    }
    auto s = content_state(t, b, token, vars, out.requests);
    if (!s) return std::unexpected(s.error());
    if (!s->exists)
        return std::unexpected(Error{ErrCode::NotFound, std::format("no file '{}' in {}/{}{}", shown, backend::var(vars, "owner"), backend::var(vars, "repo"),
                                                                    backend::var(vars, "ref").empty() ? "" : " at " + std::string(backend::var(vars, "ref"))),
                                     "check the path and --ref"});
    // A file the platform describes without carrying (over 1 MB on github): its bytes
    // are read by the raw route, but only when `-o` asks for them — a document does not
    // hold 14 MB of text. Without `-o` the answer is the file's identity, and it says so.
    bool        shown_text = true;
    bool        read_raw   = false; // the bytes came by the raw route: that is where the text limit applies
    std::string bytes      = std::move(s->bytes);
    long long   size       = static_cast<long long>(bytes.size());
    if (s->inline_missing) {
        size = s->size;
        if (out_file.empty()) {
            shown_text = false;
            out.degradations.push_back(std::format("{} bytes: the platform does not return the file inline, so there is no text here; pass -o PATH to write it", size));
        } else {
            Vars raw = vars;
            raw["raw"] = "1";
            const auto* row = b.row(backend::Op::file_get, raw);
            if (!row || row->when != "raw")
                return std::unexpected(Error{ErrCode::Remote,
                                             std::format("{} returned '{}' without its bytes ({} bytes) and has no raw route for them here", b.id(), shown, size),
                                             "read it through git"});
            auto req = plan(b, backend::Op::file_get, raw);
            if (!req) return std::unexpected(req.error());
            out.requests.push_back(*req);
            auto resp = detail::checked(net::send_authed(t, token, *req));
            if (!resp) return std::unexpected(resp.error());
            bytes    = std::move(resp->body);
            size     = static_cast<long long>(bytes.size());
            read_raw = true;
            if (auto ok = blob_matches(shown, bytes, s->sha); !ok) return std::unexpected(ok.error());
        }
    }
    const bool over = read_raw && bytes.size() > inline_text_limit; // a file read whole by the raw route is not put into the document as text
    const bool text = shown_text && !over && bytes.find('\0') == std::string::npos && detail::valid_utf8(bytes);
    out.data = {{"path", shown}, {"ref", backend::var(vars, "ref").empty() ? nlohmann::json(nullptr) : nlohmann::json(std::string(backend::var(vars, "ref")))},
                {"sha", s->sha}, {"size", size}, {"text", text ? nlohmann::json(bytes) : nlohmann::json(nullptr)}};
    if (over)
        out.degradations.push_back(std::format("{} bytes: past the {} bytes a document carries as text; the bytes are in the -o file", bytes.size(), inline_text_limit));
    if (!out_file.empty() && shown_text) {
        std::ofstream o(out_file, std::ios::binary | std::ios::trunc);
        o.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!o) return std::unexpected(Error{ErrCode::Usage, std::format("cannot write {}", out_file.string()), "pass a writable -o path"});
        out.data["out"] = out_file.string();
    }
    return out;
}

// `file put PATH --from FILE -m MSG [--branch B] [--expect-sha SHA]`: one file, one
// commit. Without --expect-sha it only creates: the same bytes already there is
// unchanged, other bytes a conflict (8). With it, it replaces only while the
// file is at that sha: checked here before the write (GitCode and Gitee answer a
// stale sha with a bare 400, GitHub with 409), and read again after a refused
// write, so a race lost to another writer is a conflict, never a guess.
Result<OpResult> file_put(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, Vars vars,
                          const std::filesystem::path& from, std::string_view expect_sha, bool dry_run = false) {
    if (auto ok = need(b, backend::Op::file_put); !ok) return std::unexpected(ok.error());
    const std::string shown(backend::var(vars, "path"));
    auto encoded = content_path(shown);
    if (!encoded) return std::unexpected(encoded.error());
    vars["path"] = *encoded;
    auto bytes = read_file(from);
    if (!bytes) return std::unexpected(bytes.error());
    const auto local = sha256::git_blob_id(*bytes);
    vars["content"] = vault::detail::b64(std::as_bytes(std::span(bytes->data(), bytes->size())));
    // the read is at the branch the write goes to
    if (!backend::var(vars, "branch").empty()) vars["ref"] = std::string(backend::var(vars, "branch"));
    OpResult out;
    const auto conflict = [&](std::string message, std::string remedy) {
        return std::unexpected(Error{ErrCode::Conflict, std::move(message), std::move(remedy)});
    };
    if (dry_run) {
        auto get = plan(b, backend::Op::file_get, vars);
        if (!get) return std::unexpected(get.error());
        get->purpose = "what the file holds now: absent, the same bytes, or the sha --expect-sha names";
        out.requests.push_back(*get);
        Vars w = vars;
        if (!expect_sha.empty()) w["sha"] = std::string(expect_sha);
        auto put = plan(b, backend::Op::file_put, w);
        if (!put) return std::unexpected(put.error());
        put->when = expect_sha.empty() ? "when the file is absent" : "when the file is at --expect-sha";
        out.requests.push_back(*put);
        return out;
    }
    auto now = content_state(t, b, token, vars, out.requests);
    if (!now) return std::unexpected(now.error());
    const auto answer = [&](std::string action, std::string commit) {
        out.data = {{"action", std::move(action)}, {"kind", "file"}, {"path", shown}, {"sha", local},
                    {"commit", commit.empty() ? nlohmann::json(nullptr) : nlohmann::json(commit)},
                    {"branch", backend::var(vars, "branch").empty() ? nlohmann::json(nullptr) : nlohmann::json(std::string(backend::var(vars, "branch")))},
                    {"platform", b.id()}, {"owner", std::string(backend::var(vars, "owner"))}, {"repo", std::string(backend::var(vars, "repo"))}};
        return out;
    };
    if (now->exists && now->sha == local) return answer("unchanged", "");
    if (!now->exists && !expect_sha.empty())
        return conflict(std::format("'{}' does not exist, and --expect-sha names {}", shown, expect_sha), "drop --expect-sha to create it");
    if (now->exists && expect_sha.empty())
        return conflict(std::format("'{}' exists with other bytes (blob {}); a put without --expect-sha only creates", shown, now->sha),
                        std::format("pass --expect-sha {} to replace it", now->sha));
    if (now->exists && now->sha != expect_sha)
        return conflict(std::format("'{}' is at blob {}, not {}: someone else wrote it", shown, now->sha, expect_sha),
                        "read it again (gitany file get), merge, and put with the sha you read");
    Vars w = vars;
    if (now->exists) w["sha"] = now->sha;
    auto req = plan(b, backend::Op::file_put, w);
    if (!req) return std::unexpected(req.error());
    out.requests.push_back(*req);
    auto resp = detail::checked(net::send_authed(t, token, *req));
    if (!resp) {
        // refused: read again, and say conflict when the file moved under us
        std::vector<backend::Request> again_reqs;
        auto again = content_state(t, b, token, vars, again_reqs);
        if (again && ((again->exists && again->sha != now->sha) || (again->exists != now->exists)))
            return conflict(std::format("'{}' changed while it was being written (now blob {})", shown, again->exists ? again->sha : "absent"),
                            "read it again (gitany file get), merge, and put with the sha you read");
        // A 404 on a write is a missing path or a missing right, and the platform says
        // the same words for both. The repository answers which: one that reads is one
        // this account may not write through this route (gitany#25, #14).
        if (resp.error().code == ErrCode::NotFound) {
            Vars repo_vars;
            for (const auto key : {"owner", "repo"}) repo_vars[key] = std::string(backend::var(vars, key));
            if (auto readable = run_op(t, b, token, backend::Op::repo_get, repo_vars); readable) {
                const auto note = b.contents_write_note();
                const auto branch = std::string(backend::var(vars, "branch"));
                // a branch that was named and does not exist answers the same 404: say both, and
                // do not call it a permission
                Error e = branch.empty()
                    ? Error{ErrCode::Auth,
                            std::format("{}/{} is readable, but this account cannot write '{}' there through the contents route (the platform answers 404)",
                                        backend::var(vars, "owner"), backend::var(vars, "repo"), shown),
                            note.empty() ? std::string("use an account with write access to the repository, or change the file through git")
                                         : std::format("{}; gitany pr get <n> shows head_repo and maintainer_can_modify", note)}
                    : Error{ErrCode::NotFound,
                            std::format("{}/{} is readable, but writing '{}' on branch '{}' answered 404: the branch does not exist, or this account may not write there",
                                        backend::var(vars, "owner"), backend::var(vars, "repo"), shown, branch),
                            note.empty() ? std::format("create the branch first (gitany branch create {}), or use an account with write access", branch)
                                         : std::format("create the branch first (gitany branch create {}); {}", branch, note)};
                e.http = resp.error().http;
                return std::unexpected(std::move(e));
            }
        }
        return std::unexpected(resp.error());
    }
    out.http = resp->status;
    out.last = *resp;
    const auto j = backend::parse_json(resp->body);
    std::string commit = j.is_object() ? backend::jstr(backend::at_pointer(j, "/commit"), "sha") : std::string{};
    return answer(now->exists ? "updated" : "created", commit);
}

// --- refs: a name resolves to its commit before anything points at it ---------------------------

// `point` is a commit id or a name (a branch, a tag): a name is resolved to
// the commit it points at first, so the platform never guesses. The answer is
// the commit id.
Result<std::string> resolve_ref(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token,
                                std::string_view org, std::string_view repo, std::string_view point) {
    if (detail::is_commit_id(point)) return std::string(point);
    Vars v{{"owner", std::string(org)}, {"repo", std::string(repo)}, {"ref", std::string(point)}};
    auto got = run_op(t, b, token, backend::Op::commit_get, v);
    if (!got) return std::unexpected(got.error());
    const auto sha = backend::jstr(got->data, "sha");
    if (sha.empty()) return std::unexpected(Error{ErrCode::Remote, std::format("no commit for '{}' in response", point), "check the branch or tag name"});
    return sha;
}

// Create a tag or a branch at `point`. Under --dry-run the plan is the
// lookup (when the point is a name) and the create.
Result<OpResult> ref_create(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, std::string_view org,
                            std::string_view repo, std::string_view name, std::string_view point, bool tag, bool dry_run = false) {
    const auto op = tag ? backend::Op::tag_create : backend::Op::branch_create;
    if (auto ok = need(b, op); !ok) return std::unexpected(ok.error());
    OpResult    out;
    std::string sha(point);
    if (!detail::is_commit_id(point)) {
        Vars v{{"owner", std::string(org)}, {"repo", std::string(repo)}, {"ref", std::string(point)}};
        auto lookup = plan(b, backend::Op::commit_get, v);
        if (!lookup) return std::unexpected(lookup.error());
        out.requests.push_back(*lookup);
        if (!dry_run) {
            auto got = resolve_ref(t, b, token, org, repo, point);
            if (!got) return std::unexpected(got.error());
            sha = *got;
        }
    }
    Vars v{{"owner", std::string(org)}, {"repo", std::string(repo)}, {"name", std::string(name)}, {"tag", std::string(name)}, {"sha", sha}};
    auto create = plan(b, op, v);
    if (!create) return std::unexpected(create.error());
    out.requests.push_back(*create);
    if (dry_run) return out;
    auto resp = detail::checked(net::send_authed(t, token, *create));
    if (!resp) return std::unexpected(resp.error());
    out.http = resp->status;
    out.last = *resp;
    auto data = parse(b, op, resp->body, v);
    if (!data) return std::unexpected(data.error());
    out.data = data->is_object() ? std::move(*data) : nlohmann::json::object();
    out.data["kind"]   = tag ? "tag" : "branch";
    out.data["name"]   = name;
    out.data["sha"]    = sha;
    out.data["action"] = "created";
    out.data["platform"] = b.id();
    return out;
}

// Listed, found by name, then deleted: nothing is deleted on a name alone.
// The rows name what they need: the asset's id where the platform deletes by
// id, the release's id on gitee-like platforms, the name on gitcode.
Result<OpResult> asset_delete(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token,
                              std::string_view org, std::string_view repo, std::string_view tag, std::string_view name,
                              bool dry_run = false) {
    if (auto ok = need(b, backend::Op::asset_delete); !ok) return std::unexpected(ok.error());
    OpResult out;
    Vars     list_vars{{"owner", std::string(org)}, {"repo", std::string(repo)}, {"tag", std::string(tag)}, {"limit", "100"}, {"page", "1"}};
    if (dry_run) {
        // The rehearsal states the steps as the platform takes them: the assets are read, the
        // release is read where the delete path names its id, then the delete --- by the id the
        // list will state for the asset, said in place: nothing was read (gitany#32: the name
        // in the id's place is what GitCode refused)
        auto list = plan(b, backend::Op::assets_list, list_vars);
        if (!list) return std::unexpected(list.error());
        out.requests.push_back(*list);
        const auto* row = b.row(backend::Op::asset_delete, list_vars);
        if (row && row_reads(*row, "release_id")) {
            auto release = plan(b, backend::Op::release_get, list_vars);
            if (!release) return std::unexpected(release.error());
            out.requests.push_back(*release);
        }
        Vars v{{"owner", std::string(org)}, {"repo", std::string(repo)}, {"tag", std::string(tag)}, {"file", std::string(name)},
               {"asset_id", std::format("<the id the list states for {}>", name)}, {"release_id", "<the release's id>"}};
        auto del = plan(b, backend::Op::asset_delete, v);
        if (!del) return std::unexpected(del.error());
        out.requests.push_back(*del);
        return out;
    }
    auto     listed = run_op(t, b, token, backend::Op::assets_list, list_vars, Page{.limit = 0}); // every page, as assets_of_release
    if (!listed) return std::unexpected(listed.error());
    out.requests.insert(out.requests.end(), listed->requests.begin(), listed->requests.end());
    out.last = listed->last;
    out.http = listed->http;
    const nlohmann::json* found = nullptr;
    for (const auto& item : listed->data)
        if (backend::jstr(item, "name") == name) found = &item;
    if (!found)
        return std::unexpected(Error{ErrCode::NotFound, std::format("asset '{}' not in release {}", name, tag),
                                     std::format("gitany asset list -R {}/{} --tag {}", org, repo, tag)});
    std::string release_id;
    if (auto got = fetch_release(t, b, token, org, repo, tag); got) release_id = backend::jstr(got->second, "id");
    const std::string asset_id = backend::jstr(*found, "id").empty() ? std::string(name) : backend::jstr(*found, "id"); // null-safe
    Vars v{{"owner", std::string(org)}, {"repo", std::string(repo)}, {"tag", std::string(tag)}, {"file", std::string(name)},
           {"asset_id", asset_id}, {"release_id", release_id}};
    auto del = plan(b, backend::Op::asset_delete, v);
    if (!del) return std::unexpected(del.error());
    out.requests.push_back(*del);
    if (dry_run) return out;
    auto done = detail::checked(net::send_authed(t, token, *del));
    if (!done) return std::unexpected(done.error());
    out.http = done->status;
    out.last = *done;
    out.data = {{"action", "deleted"}, {"file", name}, {"tag", tag}, {"platform", b.id()}, {"owner", org}, {"repo", repo}};
    return out;
}

// --- mirror plan (the steps; gitany.pool runs them, the CLI drives) -----------------------------

struct MirrorStep {
    std::string backend;
    std::string host;            // optional: a self-managed instance
    std::string org;
    std::string repo;
    std::string tag;
    std::string file;            // asset name in the release
    std::string expected_sha256; // verify when local_path is empty
    std::string expected_xxh64;  // ditto; a manifest may state either or both
    std::string local_path;      // upload when non-empty
    std::string pool;            // v1.1: the pool the step draws from ("" = the scope's default)
    std::string account;         // v1.1: a named account (wins over pool)
    long        after = -1;      // v1.1: the step index this one follows, -1 = none
    bool        verify_only = false; // mirror --verify: read, never write (gitany#21)
    bool        replace = false; // this asset may overwrite a same-named one with different bytes
    bool        replace_set = false; // the plan stated it, so the top-level --replace does not override it
};

// plan.json: [{"platform":"gitcode","org":"o","repo":"r","tag":"v1",
//              "assets":[{"file":"a.tar.gz","sha256":"…","path":"dist/a.tar.gz"}]}, …]
// An asset with `path` is uploaded then verified; one without is verified only.
// v1.1 adds "pool", "account" and "after" per entry (design §7.6), all optional.
Result<std::vector<MirrorStep>> parse_plan(std::string_view text) {
    const auto j = backend::parse_json(text);
    if (!j.is_array()) return std::unexpected(Error{ErrCode::Usage, "plan is not a JSON array", "the plan is a JSON array of entries"});
    std::vector<MirrorStep> steps;
    for (std::size_t index = 0; index < j.size(); ++index) {
        const auto& item = j[index];
        const auto  assets  = item.contains("assets") && item["assets"].is_array() ? item["assets"] : nlohmann::json::array();
        const char* why     = assets.empty() ? "plan entry lacks backend/org/repo/tag" : "plan entry lacks backend/org/repo/tag/file";
        const bool  base_ok = !backend::jstr(item, "platform").empty() && !backend::jstr(item, "org").empty() &&
                              !backend::jstr(item, "repo").empty() && !backend::jstr(item, "tag").empty();
        long        after   = -1;
        if (item.contains("after") && item["after"].is_number_integer()) after = item["after"].get<long>();
        // `after` names a step, and an entry is one step or one per asset: it may
        // not name one of its own (the check compared the entry's index, so a plan
        // whose release entries precede their assets was refused)
        const std::size_t first = steps.size();
        const std::size_t span  = assets.empty() ? 1 : assets.size();
        if (after >= 0 && static_cast<std::size_t>(after) >= first && static_cast<std::size_t>(after) < first + span)
            return std::unexpected(Error{ErrCode::Usage, std::format("step {} follows itself: \"after\" names another step", after),
                                         "drop after, or name the step this one waits for"});
        if (assets.empty()) {
            if (!base_ok) return std::unexpected(Error{ErrCode::Usage, why, "each entry names platform, org, repo and tag"});
            MirrorStep s;
            s.backend     = backend::jstr(item, "platform");
            s.host        = backend::jstr(item, "host");
            s.org         = backend::jstr(item, "org");
            s.repo        = backend::jstr(item, "repo");
            s.tag         = backend::jstr(item, "tag");
            s.pool        = backend::jstr(item, "pool");
            s.account     = backend::jstr(item, "account");
            s.after       = after;
            steps.push_back(std::move(s));
            continue;
        }
        for (const auto& a : assets) {
            if (!base_ok || backend::jstr(a, "file").empty())
                return std::unexpected(Error{ErrCode::Usage, why, "each asset names file, and its entry platform, org, repo and tag"});
            MirrorStep s;
            s.backend         = backend::jstr(item, "platform");
            s.host            = backend::jstr(item, "host");
            s.org             = backend::jstr(item, "org");
            s.repo            = backend::jstr(item, "repo");
            s.tag             = backend::jstr(item, "tag");
            s.pool            = backend::jstr(item, "pool");
            s.account         = backend::jstr(item, "account");
            s.after           = after;
            s.file            = backend::jstr(a, "file");
            s.expected_sha256 = backend::jstr(a, "sha256");
            s.expected_xxh64  = backend::jstr(a, "xxh64");
            s.local_path      = backend::jstr(a, "path");
            if (a.contains("replace") && a["replace"].is_boolean()) {
                s.replace     = a["replace"].get<bool>();
                s.replace_set = true;
            }
            steps.push_back(std::move(s));
        }
    }
    return steps;
}

namespace detail {

// One asset checked against the plan's digest, with the retry a CDN needs: a
// platform can serve the object it held before a fresh upload for a while
// (measured on GitHub by xim-pkgindex's publisher, 2026-12), so a mismatch of
// bytes that were read is read again, five times at most, 5 s apart. A read
// that failed is not a mismatch (N11) and is not retried here.
inline Result<std::string> verify_with_retry(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token,
                                             const MirrorStep& step, std::string_view mismatch) {
    const ManifestEntry e{step.file, step.expected_sha256, step.expected_xxh64};
    for (int attempt = 0;; ++attempt) {
        auto v = asset_verify(t, b, token, step.org, step.repo, step.tag, std::span(&e, 1));
        if (!v) return std::unexpected(v.error());
        if (!v->rows.empty() && v->rows.front().error) return std::unexpected(*v->rows.front().error);
        if (v->all_match()) return std::string(attempt == 0 ? "verified" : "verified after a stale read");
        if (attempt == 4) return std::unexpected(Error{ErrCode::Verify, std::string(mismatch), "check the published asset against the plan's digest"});
        if (!net::pause(std::chrono::seconds{5})) return std::unexpected(net::deadline_error("verify " + step.file));
    }
}

} // namespace detail

// The work of one step on a given account's token: ensure the release, upload
// (then verify), or verify. Used by the pool's jobs. The answer is what the
// summary states; the error is the step's failure with its class. A step of
// `mirror --verify` only reads: the release must exist, the asset must match.
Result<std::string> run_step(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token,
                             const MirrorStep& step) {
    if (step.verify_only) {
        if (step.file.empty()) {
            auto rel = release_get(t, b, token, step.org, step.repo, step.tag);
            if (!rel) return std::unexpected(rel.error());
            return std::string("release exists");
        }
        if (step.expected_sha256.empty() && step.expected_xxh64.empty())
            return std::unexpected(Error{ErrCode::Usage, std::format("the plan states no digest for '{}': nothing to verify", step.file),
                                         "give the asset its sha256 in the plan"});
        return detail::verify_with_retry(t, b, token, step, "sha256 mismatch");
    }
    if (step.file.empty()) {
        auto rel = release_create(t, b, token, step.org, step.repo, step.tag, {}); // a plan's release is named after its tag
        if (!rel) return std::unexpected(rel.error());
        return std::string("release ensured");
    }
    if (!step.local_path.empty()) {
        auto up = asset_upload(t, b, token, step.org, step.repo, step.tag, step.local_path, false,
                               AssetUploadOptions{.replace = step.replace});
        if (!up) return std::unexpected(up.error());
        if (!step.expected_sha256.empty()) {
            auto checked = detail::verify_with_retry(t, b, token, step, "uploaded, verify mismatch");
            if (!checked) {
                auto e = checked.error();
                if (e.code != ErrCode::Verify) e.message = "uploaded, but its read-back failed: " + e.message;
                return std::unexpected(e);
            }
        }
        return up->action.empty() ? "uploaded" : up->action;
    }
    return detail::verify_with_retry(t, b, token, step, "sha256 mismatch");
}

// --- members (gitany#33) ----------------------------------------------------------------------
//
// The people of a repository (-R), an organization (--org) or a team (--team org/slug), with one
// role vocabulary: a repository's read | triage | write | maintain | admin, an organization's
// member | owner, a team's member | maintainer. The rows choose by the variables `team` and `org`
// (a team's rows first, then an organization's, then the repository's) and map gitany's word to
// the platform's; the flows read before they write and say where a role comes from. Measured on
// GitHub 2026-12-06 (a scratch repository of an account and of an organization, a scratch team).

namespace members {

inline constexpr std::string_view repo_roles[]{"read", "triage", "write", "maintain", "admin"};
inline constexpr std::string_view org_roles[]{"member", "owner"};
inline constexpr std::string_view team_roles[]{"member", "maintainer"};

inline std::string_view scope_of(const Vars& v) {
    if (!backend::var(v, "team").empty()) return "team";
    if (!backend::var(v, "org").empty()) return "org";
    return "repo";
}

inline std::span<const std::string_view> roles_of(std::string_view scope) {
    if (scope == "team") return team_roles;
    if (scope == "org") return org_roles;
    return repo_roles;
}

inline std::string joined(std::span<const std::string_view> words) {
    std::string out;
    for (const auto w : words) out += (out.empty() ? "" : "|") + std::string(w);
    return out;
}

inline std::string folded(std::string_view text) {
    std::string out(text);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

inline std::string text_of(const nlohmann::json& j, std::string_view key) {
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// How the scope is named back to a person: `-R o/r`, `--org o`, `--team o/s`.
inline std::string scope_flag(const Vars& v) {
    const auto scope = scope_of(v);
    if (scope == "team") return std::format("--team {}/{}", backend::var(v, "owner"), backend::var(v, "team"));
    if (scope == "org") return std::format("--org {}", backend::var(v, "owner"));
    return std::format("-R {}/{}", backend::var(v, "owner"), backend::var(v, "repo"));
}

// What the scope names: o/r, o, o/slug.
inline std::string target_of(const Vars& v) {
    const auto scope = scope_of(v);
    if (scope == "team") return std::format("{}/{}", backend::var(v, "owner"), backend::var(v, "team"));
    if (scope == "org") return std::string(backend::var(v, "owner"));
    return std::format("{}/{}", backend::var(v, "owner"), backend::var(v, "repo"));
}

inline bool supported(const backend::Backend& b, backend::Op op, const Vars& v) {
    return b.support_of(op).first == backend::Support::supported && b.row(op, v) != nullptr;
}

// The platform serves the op in this scope: a row, else its declared reason, before any request.
inline Result<std::monostate> serves(const backend::Backend& b, backend::Op op, const Vars& v) {
    if (auto ok = need(b, op); !ok) return std::unexpected(ok.error());
    const auto scope = scope_of(v);
    if (scope != "repo")
        if (const auto* d = b.values_of(op, scope); d && d->values.empty())
            return std::unexpected(Error{ErrCode::Usage, std::format("{} carries no --{} for {}: {}", b.id(), scope, backend::to_string(op), d->reason),
                                         std::format("drop --{}, or do it from the platform's web UI", scope)});
    if (!b.row(op, v))
        return std::unexpected(Error{ErrCode::Unsupported,
                                     std::format("{} has no {} rows for {}", b.id(), scope == "repo" ? "repository" : scope, backend::to_string(op)),
                                     std::format("gitany platforms show {}", b.id())});
    return std::monostate{};
}

// Where each person's role in a repository comes from, where the platform says it through other
// reads (github: the direct collaborators, then the repository's teams and theirs, the strongest
// grant first; the rest is the organization's, its owners and its base permission). nullopt: the
// platform says nothing of it, and `source` stays the row's.
inline bool reads_sources(const backend::Backend& b, const Vars& vars) {
    const auto* row = b.row(backend::Op::member_list, vars);
    return row && row_reads(*row, "affiliation") && supported(b, backend::Op::member_teams, vars);
}

inline std::optional<std::map<std::string, std::string>> repo_sources(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token,
                                                                      const Vars& vars, std::vector<backend::Request>& requests,
                                                                      std::vector<std::string>& degradations) {
    if (!reads_sources(b, vars)) return std::nullopt;
    std::map<std::string, std::string> out;
    Vars direct = vars;
    direct["affiliation"] = "direct";
    auto d = run_op(t, b, token, backend::Op::member_list, direct, Page{0, 1, 100});
    if (!d) {
        degradations.push_back("source: the direct grants could not be read (" + d.error().message + "); source is null");
        return std::nullopt;
    }
    requests.insert(requests.end(), d->requests.begin(), d->requests.end());
    for (const auto& m : d->data) out[folded(text_of(m, "login"))] = "direct";
    auto teams = run_op(t, b, token, backend::Op::member_teams, vars, Page{0, 1, 100});
    if (!teams) {
        // an account's repository has no teams (github answers 404): every other grant is the owner's
        if (teams.error().code == ErrCode::NotFound) return out;
        degradations.push_back("source: the repository's teams could not be read (" + teams.error().message + "); a role through a team reads org");
        return out;
    }
    requests.insert(requests.end(), teams->requests.begin(), teams->requests.end());
    static constexpr std::string_view strength[]{"admin", "maintain", "push", "write", "triage", "pull", "read"};
    const auto rank = [](std::string_view word) {
        const auto it = std::ranges::find(strength, word);
        return static_cast<std::size_t>(it - std::ranges::begin(strength));
    };
    std::vector<nlohmann::json> ordered(teams->data.begin(), teams->data.end());
    std::ranges::stable_sort(ordered, {}, [&](const nlohmann::json& team) { return rank(text_of(team, "permission")); });
    for (const auto& team : ordered) {
        const auto slug = text_of(team, "slug");
        if (slug.empty()) continue;
        Vars tv{{"owner", std::string(backend::var(vars, "owner"))}, {"team", slug}};
        auto people = run_op(t, b, token, backend::Op::member_list, tv, Page{0, 1, 100});
        if (!people) {
            degradations.push_back(std::format("source: team {}'s members could not be read ({})", slug, people.error().message));
            continue;
        }
        requests.insert(requests.end(), people->requests.begin(), people->requests.end());
        // the team and the role it grants here: a stronger role than any team's is the organization's
        const auto grants = backend::convert(team.contains("permission") ? team["permission"] : nlohmann::json(), backend::Conv::repo_role);
        for (const auto& m : people->data)
            out.try_emplace(folded(text_of(m, "login")), std::format("team:{}={}", slug, grants.is_string() ? grants.get<std::string>() : std::string()));
    }
    return out;
}

// A role's strength in a repository: read < triage < write < maintain < admin.
inline std::size_t strength_of(std::string_view role) {
    const auto it = std::ranges::find(repo_roles, role);
    return static_cast<std::size_t>(it - std::ranges::begin(repo_roles));
}

// One person as a list shows them: the row's record with what the flow knows filled in.
inline void complete(nlohmann::json& m, std::string_view scope, const std::optional<std::map<std::string, std::string>>& sources) {
    if (m["state"].is_null()) m["state"] = "active";
    if (!m["source"].is_null()) return;
    if (scope != "repo") m["source"] = "direct";
    else if (sources) {
        const auto it = sources->find(folded(text_of(m, "login")));
        m["source"] = std::string("org"); // the owners and the organization's base permission
        if (it == sources->end()) return;
        if (it->second == "direct") {
            m["source"] = "direct";
            return;
        }
        // a team names the role only when the team grants it (an owner in a team is the organization's admin)
        const auto eq    = it->second.find('=');
        const auto grant = it->second.substr(eq + 1);
        const auto role  = text_of(m, "role");
        if (role.empty() || grant.empty() || strength_of(grant) >= strength_of(role)) m["source"] = it->second.substr(0, eq);
    }
}

// One request of a dry run, with what it is for and, where it depends on an answer, when it is sent.
inline void plan_one(const backend::Backend& b, backend::Op op, Vars v, OpResult& out, std::string purpose, std::string when = {}) {
    v.try_emplace("limit", "100");
    v.try_emplace("page", "1");
    if (auto r = plan(b, op, v)) {
        r->purpose = std::move(purpose);
        r->when    = std::move(when);
        out.requests.push_back(std::move(*r));
    }
}

// A dry run's reads of one person, as `current` makes them: the check where the platform has
// one, the record (or the list that names them), and a repository's pending invitation.
inline void plan_current(const backend::Backend& b, const Vars& vars, OpResult& out) {
    const auto user  = std::string(backend::var(vars, "user"));
    const bool check = scope_of(vars) == "repo" && supported(b, backend::Op::member_check, vars);
    if (check) plan_one(b, backend::Op::member_check, vars, out, std::format("whether {} is a collaborator", user));
    if (supported(b, backend::Op::member_get, vars))
        plan_one(b, backend::Op::member_get, vars, out, std::format("{}'s role and state now", user), check ? std::format("when {} is one", user) : std::string());
    else plan_one(b, backend::Op::member_list, vars, out, std::format("{}'s role and state now, from the list", user));
    if (scope_of(vars) == "repo" && reads_sources(b, vars))
        plan_one(b, backend::Op::member_teams, vars, out, "where the role comes from: the repository's teams, then each team's members",
                 std::format("when {} is one", user));
    if (scope_of(vars) == "repo" && supported(b, backend::Op::member_invitations, vars))
        plan_one(b, backend::Op::member_invitations, vars, out, std::format("an invitation to {} still pending", user), std::format("when {} is not one", user));
}

// What a person is now, read before a write and for a get: a member (active, or a membership
// still pending), or not one, with an invitation of the repository's not yet answered.
struct Current {
    bool           member = false;
    nlohmann::json record;
    nlohmann::json invitation; // null: none pending
};

inline Result<Current> current(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, const Vars& vars,
                               std::vector<backend::Request>& requests, std::vector<std::string>& degradations) {
    Current     c;
    const auto  scope = scope_of(vars);
    const auto  user  = std::string(backend::var(vars, "user"));
    bool        absent = false;
    // A repository's collaborator is checked first where the platform has the check: github's
    // permission route answers `read` for anyone on a public repository, and `none` while an
    // invitation is pending.
    if (scope == "repo" && supported(b, backend::Op::member_check, vars)) {
        auto chk = plan(b, backend::Op::member_check, vars);
        if (!chk) return std::unexpected(chk.error());
        requests.push_back(*chk);
        auto r = detail::checked(net::send_authed(t, token, *chk));
        if (!r) {
            if (r.error().code != ErrCode::NotFound) return std::unexpected(r.error());
            absent = true;
        }
    }
    if (!absent) {
        if (supported(b, backend::Op::member_get, vars)) {
            auto got = run_op(t, b, token, backend::Op::member_get, vars, Page{1, 1, 1});
            if (!got) {
                if (got.error().code != ErrCode::NotFound) return std::unexpected(got.error());
            } else {
                requests.insert(requests.end(), got->requests.begin(), got->requests.end());
                c.record = std::move(got->data);
                c.member = true;
            }
        } else {
            // the platform names one person only through its list (gitcode's organization)
            auto listed = run_op(t, b, token, backend::Op::member_list, vars, Page{0, 1, 100});
            if (!listed) return std::unexpected(listed.error());
            requests.insert(requests.end(), listed->requests.begin(), listed->requests.end());
            for (auto& m : listed->data)
                if (folded(text_of(m, "login")) == folded(user)) {
                    c.record = m;
                    c.member = true;
                }
        }
    }
    if (c.member) {
        if (!c.record.is_object()) c.record = nlohmann::json::object();
        if (text_of(c.record, "login").empty()) c.record["login"] = user; // a team's membership names no user
        std::optional<std::map<std::string, std::string>> sources;
        if (scope == "repo" && c.record["source"].is_null()) sources = repo_sources(t, b, token, vars, requests, degradations);
        complete(c.record, scope, sources);
        return c;
    }
    // not a member: an invitation of the repository's not yet answered, where the platform lists them
    if (scope == "repo" && supported(b, backend::Op::member_invitations, vars)) {
        auto inv = run_op(t, b, token, backend::Op::member_invitations, vars, Page{0, 1, 100});
        if (inv) {
            requests.insert(requests.end(), inv->requests.begin(), inv->requests.end());
            for (auto& i : inv->data)
                if (folded(text_of(i, "login")) == folded(user)) c.invitation = i;
        }
    }
    return c;
}

// The answer of a write: the status and, where the platform answers with one, the object.
inline Result<std::pair<int, nlohmann::json>> write(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, backend::Op op,
                                                    const Vars& vars, OpResult& out) {
    auto req = plan(b, op, vars);
    if (!req) return std::unexpected(req.error());
    out.requests.push_back(*req);
    auto resp = detail::checked(net::send_authed(t, token, *req));
    if (!resp) return std::unexpected(resp.error());
    out.http = resp->status;
    out.last = *resp;
    auto body = backend::parse_json(resp->body);
    return std::pair<int, nlohmann::json>{resp->status, body.is_discarded() ? nlohmann::json() : std::move(body)};
}

} // namespace members

// `member list`: the people of the scope with their roles; `source` says where each role comes from.
Result<OpResult> member_list(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, Vars vars, const Page& page,
                             bool dry_run = false) {
    if (auto ok = members::serves(b, backend::Op::member_list, vars); !ok) return std::unexpected(ok.error());
    const auto scope = members::scope_of(vars);
    auto out = run_op(t, b, token, backend::Op::member_list, vars, page, dry_run);
    if (!out) return out;
    // An organization's list that states no role (github lists one role at a time): its owners
    // read apart, and everyone else is a member.
    const auto* row          = b.row(backend::Op::member_list, vars);
    const bool  owners_apart = scope == "org" && row && row_reads(*row, "role_filter");
    if (dry_run) {
        Vars v = vars;
        if (owners_apart) {
            v["role_filter"] = "admin";
            members::plan_one(b, backend::Op::member_list, v, *out, "the organization's owners: the list states no role");
        }
        if (scope == "repo" && members::reads_sources(b, vars)) {
            v["affiliation"] = "direct";
            members::plan_one(b, backend::Op::member_list, v, *out, "where each role comes from: the direct grants");
            members::plan_one(b, backend::Op::member_teams, vars, *out, "where each role comes from: the repository's teams, then each team's members");
        }
        return out;
    }
    std::set<std::string> owners;
    bool owners_read = false;
    if (owners_apart) {
        Vars admins = vars;
        admins["role_filter"] = "admin";
        auto a = run_op(t, b, token, backend::Op::member_list, admins, Page{0, 1, 100});
        if (!a) return std::unexpected(a.error());
        out->requests.insert(out->requests.end(), a->requests.begin(), a->requests.end());
        for (const auto& m : a->data) owners.insert(members::folded(members::text_of(m, "login")));
        owners_read = true;
    }
    std::optional<std::map<std::string, std::string>> sources;
    if (scope == "repo") sources = members::repo_sources(t, b, token, vars, out->requests, out->degradations);
    for (auto& m : out->data) {
        if (owners_read && m["role"].is_null()) {
            const bool owner = owners.contains(members::folded(members::text_of(m, "login")));
            m["role"]        = owner ? "owner" : "member";
            m["native_role"] = owner ? "admin" : "member";
        }
        members::complete(m, scope, sources);
    }
    return out;
}

// `member get <user>`: one person, as the list shows them; not a member is exit 7, naming an
// invitation still pending.
Result<OpResult> member_get(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, Vars vars, bool dry_run = false) {
    if (!b.row(backend::Op::member_get, vars) || !members::supported(b, backend::Op::member_get, vars)) {
        if (auto ok = members::serves(b, backend::Op::member_list, vars); !ok) return std::unexpected(ok.error());
    } else if (auto ok = members::serves(b, backend::Op::member_get, vars); !ok) return std::unexpected(ok.error());
    OpResult out;
    const auto user = std::string(backend::var(vars, "user"));
    if (dry_run) {
        members::plan_current(b, vars, out);
        return out;
    }
    auto cur = members::current(t, b, token, vars, out.requests, out.degradations);
    if (!cur) return std::unexpected(cur.error());
    if (!cur->member) {
        std::string remedy = std::format("gitany member list {} shows who is", members::scope_flag(vars));
        if (!cur->invitation.is_null())
            remedy = std::format("an invitation to {} is pending (id {}): gitany member invitations {}", user, members::text_of(cur->invitation, "id"),
                                 members::scope_flag(vars));
        return std::unexpected(Error{ErrCode::NotFound, std::format("{} is not a member ({})", user, members::scope_flag(vars)), remedy, 404});
    }
    out.data = std::move(cur->record);
    return out;
}

// `member add <user> --role R`: makes the person a member with R. Read first: the same role is
// `unchanged`; another role is changed (`--on-exists update`, the default: the platform's own
// write is a PUT that sets the role), left (`skip`) or refused (`fail`, exit 8); a person without
// access is `invited` or `added`, as the platform answers. GitHub: an invitation still pending is
// changed in place (PATCH), not sent twice; a role through a team or the organization is not the
// direct grant's, which the answer says.
Result<OpResult> member_add(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, Vars vars,
                            std::string_view on_exists, bool dry_run = false) {
    if (auto ok = members::serves(b, backend::Op::member_add, vars); !ok) return std::unexpected(ok.error());
    const auto scope       = members::scope_of(vars);
    const auto user        = std::string(backend::var(vars, "user"));
    const auto role        = std::string(backend::var(vars, "role"));
    const auto native_role = std::string(backend::var(vars, "native_role"));
    const auto words       = members::roles_of(scope);
    if (role.empty() && native_role.empty())
        return std::unexpected(Error{ErrCode::Usage, "member add needs the role", std::format("pass --role {} (or --native-role <the platform's word>)", members::joined(words))});
    if (!role.empty() && !native_role.empty())
        return std::unexpected(Error{ErrCode::Usage, "--role and --native-role name the same thing", "pass one of them"});
    if (!role.empty()) {
        if (std::ranges::find(words, std::string_view(role)) == std::ranges::end(words))
            return std::unexpected(Error{ErrCode::Usage, std::format("'{}' is not a{} role: {}", role, scope == "repo" ? " repository" : scope == "org" ? "n organization" : " team", members::joined(words)),
                                         std::format("pass --role {}", members::joined(words))});
        // a role the platform does not have is refused with its roles, never rounded to the nearest
        if (const auto* d = b.values_of(backend::Op::member_add, "role"); d && std::ranges::find(d->values, std::string_view(role)) == d->values.end()) {
            std::vector<std::string_view> served;
            for (const auto w : words)
                if (std::ranges::find(d->values, w) != d->values.end()) served.push_back(w);
            return std::unexpected(Error{ErrCode::Unsupported, std::format("{} carries no --role for member.add with '{}': {}", b.id(), role, d->reason),
                                         served.empty() ? std::string("pass --native-role <the platform's word>") : std::format("pass --role {}, or --native-role <the platform's word>", members::joined(served))});
        }
    }
    vars["role"] = role.empty() ? native_role : role; // the row maps gitany's word; --native-role travels as it is
    const auto same = [&](const nlohmann::json& rec) {
        if (!role.empty()) return members::text_of(rec, "role") == role;
        return members::folded(members::text_of(rec, "native_role")) == members::folded(native_role);
    };
    OpResult out;
    nlohmann::json data{{"login", user}, {"scope", std::string(scope)}, {"target", members::target_of(vars)}, {"platform", b.id()}};
    const std::string asked = role.empty() ? native_role : role;
    if (dry_run) {
        members::plan_current(b, vars, out);
        auto w = plan(b, backend::Op::member_add, vars);
        if (!w) return std::unexpected(w.error());
        w->when = on_exists == "update" ? std::format("when {} has no role here, or another one", user) : std::format("when {} has no role here", user);
        out.requests.push_back(*w);
        return out;
    }
    auto cur = members::current(t, b, token, vars, out.requests, out.degradations);
    if (!cur) return std::unexpected(cur.error());
    const auto settle_existing = [&](const nlohmann::json& rec, std::string_view state) -> std::optional<Error> {
        data["previous_role"] = rec.contains("role") ? rec["role"] : nlohmann::json();
        data["native_role"]   = rec.contains("native_role") ? rec["native_role"] : nlohmann::json();
        data["state"]         = std::string(state);
        if (same(rec)) {
            data["action"] = "unchanged";
            data["role"]   = rec.contains("role") ? rec["role"] : nlohmann::json(asked);
            return std::nullopt;
        }
        if (on_exists == "skip") {
            data["action"] = "skipped";
            data["role"]   = rec.contains("role") ? rec["role"] : nlohmann::json();
            return std::nullopt;
        }
        if (on_exists == "fail") {
            auto was = members::text_of(rec, "role");
            if (was.empty()) was = members::text_of(rec, "native_role");
            if (was.empty()) was = "another role";
            return Error{ErrCode::Conflict, std::format("{} is {} as {}", user, state == "pending" ? "invited" : "a member", was),
                         std::format("--on-exists update makes the role {}; --on-exists skip leaves it", asked)};
        }
        return std::nullopt;
    };
    if (cur->member) {
        if (auto refused = settle_existing(cur->record, members::text_of(cur->record, "state").empty() ? "active" : members::text_of(cur->record, "state")))
            return std::unexpected(*refused);
        if (data.contains("action")) {
            out.data = std::move(data);
            return out;
        }
        auto w = members::write(t, b, token, backend::Op::member_add, vars, out);
        if (!w) return std::unexpected(w.error());
        data["action"] = "updated";
        data["role"]   = role.empty() ? nlohmann::json() : nlohmann::json(role);
        data["native_role"] = role.empty() ? nlohmann::json(native_role) : nlohmann::json();
        // a repository's role that also comes from a team or the organization stays the stronger of the two
        const auto source = members::text_of(cur->record, "source");
        if (scope == "repo" && !source.empty() && source != "direct")
            out.degradations.push_back(std::format("{}'s role also comes from {}: the direct grant is now {}, the effective role is the stronger of the two",
                                                   user, source, asked));
        if (w->second.is_object() && w->second.contains("state")) data["state"] = w->second["state"];
        out.data = std::move(data);
        return out;
    }
    if (!cur->invitation.is_null()) {
        if (auto refused = settle_existing(cur->invitation, "pending")) return std::unexpected(*refused);
        data["invitation"] = cur->invitation.value("id", nlohmann::json());
        if (data.contains("action")) {
            out.data = std::move(data);
            return out;
        }
        Vars changed = vars;
        changed["invitation"] = members::text_of(cur->invitation, "id");
        if (!b.row(backend::Op::member_add, changed) || !core::row_reads(*b.row(backend::Op::member_add, changed), "invitation"))
            return std::unexpected(Error{ErrCode::Unsupported, std::format("{} changes no pending invitation", b.id()),
                                         std::format("gitany member cancel-invitation {} {}, then add again", members::text_of(cur->invitation, "id"), members::scope_flag(vars))});
        auto w = members::write(t, b, token, backend::Op::member_add, changed, out);
        if (!w) return std::unexpected(w.error());
        data["action"] = "updated";
        data["role"]   = role.empty() ? nlohmann::json() : nlohmann::json(role);
        out.data = std::move(data);
        return out;
    }
    auto w = members::write(t, b, token, backend::Op::member_add, vars, out);
    if (!w) {
        auto e = w.error();
        // a refusal the platform explains by the repository rather than the request (Backend::member_write_note)
        if (scope == "repo" && e.http == 422)
            if (const auto note = b.member_write_note(); !note.empty()) e.remedy = std::format("{}: {}", b.id(), note);
        return std::unexpected(e);
    }
    const auto& [status, answer] = *w;
    const auto state = answer.is_object() ? members::text_of(answer, "state") : std::string();
    const bool invited = status == 201 || state == "pending";
    data["action"]      = invited ? "invited" : "added";
    data["state"]       = invited ? "pending" : "active";
    data["role"]        = role.empty() ? nlohmann::json() : nlohmann::json(role);
    data["native_role"] = role.empty() ? nlohmann::json(native_role) : nlohmann::json();
    if (status == 201 && answer.is_object() && answer.contains("id")) data["invitation"] = backend::convert(answer["id"], backend::Conv::id); // ids are strings
    out.data = std::move(data);
    return out;
}

// `member remove <user>`: the person's own grant goes. Read first: a person who is not a member
// is `absent` (an invitation still pending is named); a repository's role that comes from a team
// or the organization is `inherited`, said with where to remove it, and nothing is sent.
Result<OpResult> member_remove(net::Transport& t, const backend::Backend& b, const auth::ResolvedToken& token, Vars vars, bool dry_run = false) {
    if (auto ok = members::serves(b, backend::Op::member_remove, vars); !ok) return std::unexpected(ok.error());
    const auto scope = members::scope_of(vars);
    const auto user  = std::string(backend::var(vars, "user"));
    OpResult   out;
    nlohmann::json data{{"login", user}, {"scope", std::string(scope)}, {"target", members::target_of(vars)}, {"platform", b.id()}};
    if (dry_run) {
        members::plan_current(b, vars, out);
        auto w = plan(b, backend::Op::member_remove, vars);
        if (!w) return std::unexpected(w.error());
        w->when = scope == "repo" ? std::format("when {} is a collaborator through a direct grant", user) : std::format("when {} is a member", user);
        out.requests.push_back(*w);
        if (scope == "team") {
            const auto owner = std::string(backend::var(vars, "owner"));
            const Vars org{{"owner", owner}, {"org", owner}};
            if (members::supported(b, backend::Op::member_invitations, org))
                members::plan_one(b, backend::Op::member_invitations, org, out, "an invitation to the organization the membership leaves",
                                  std::format("when {}'s membership was pending", user));
        }
        return out;
    }
    auto cur = members::current(t, b, token, vars, out.requests, out.degradations);
    if (!cur) return std::unexpected(cur.error());
    if (!cur->member) {
        data["action"] = "absent";
        if (!cur->invitation.is_null()) {
            const auto id      = members::text_of(cur->invitation, "id");
            data["invitation"] = id;
            out.degradations.push_back(std::format("{} is not a member; an invitation is pending (id {}): gitany member cancel-invitation {} {}", user, id, id,
                                                   members::scope_flag(vars)));
        }
        out.data = std::move(data);
        return out;
    }
    data["role"]   = cur->record.contains("role") ? cur->record["role"] : nlohmann::json();
    data["source"] = cur->record.contains("source") ? cur->record["source"] : nlohmann::json();
    const auto source = members::text_of(cur->record, "source");
    if (scope == "repo" && !source.empty() && source != "direct") {
        data["action"] = "inherited";
        const auto where = source.starts_with("team:") ? std::format("gitany member remove {} --team {}/{}", user, backend::var(vars, "owner"), source.substr(5))
                                                       : std::format("the organization's own settings (gitany member list --org {})", backend::var(vars, "owner"));
        out.degradations.push_back(std::format("{}'s role comes from {}, not a direct grant: nothing was removed; remove it there: {}", user, source, where));
        out.data = std::move(data);
        return out;
    }
    auto w = members::write(t, b, token, backend::Op::member_remove, vars, out);
    if (!w) return std::unexpected(w.error());
    const bool pending = members::text_of(cur->record, "state") == "pending";
    data["action"] = pending ? "uninvited" : "removed";
    // A team's pending membership may be an invitation to the organization too, which the team's
    // removal leaves (github's is: measured 2026-12-06). The organization's invitations are read
    // rather than assumed; where they cannot be, the answer says where to look.
    if (pending && scope == "team") {
        const auto owner = std::string(backend::var(vars, "owner"));
        const Vars org{{"owner", owner}, {"org", owner}};
        std::string note = std::format("{}'s membership was pending: an invitation to the organization may stay (gitany member invitations --org {})", user, owner);
        if (members::supported(b, backend::Op::member_invitations, org))
            if (auto inv = run_op(t, b, token, backend::Op::member_invitations, org, Page{0, 1, 100})) {
                out.requests.insert(out.requests.end(), inv->requests.begin(), inv->requests.end());
                note.clear();
                for (const auto& i : inv->data)
                    if (members::folded(members::text_of(i, "login")) == members::folded(user)) {
                        const auto id = members::text_of(i, "id");
                        note = std::format("the organization's invitation to {} stays (id {}): gitany member cancel-invitation {} --org {}", user, id, id, owner);
                    }
            }
        if (!note.empty()) out.degradations.push_back(std::move(note));
    }
    out.data = std::move(data);
    return out;
}

} // namespace gitany::core
