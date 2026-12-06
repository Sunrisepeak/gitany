// gitany.platform — a platform as a file (design §4.5).
//
// Why: a self-hosted or new platform should cost a TOML file, not a partition.
// The built-ins' rows are already data; this module states the same data as
// text — one grammar for the registry facts, the rows (with the primitives)
// and the support declarations — reads it back without the network, and checks
// it against the catalog. The round-trip test (tests/unit/platform.cpp) proves
// the grammar can state every built-in row: a primitive is added only when a
// built-in needs it, never speculatively.
//
// Trust (design §8.4): a platform file decides where a token goes — its
// `auth_header` and its `hosts` — so `validate` refuses anything but the
// header form and https, and the loader (cli) reads files only from the home.

module;

export module gitany.platform;

import std;
import tomlplusplus;
import nlohmann.json;
import gitany.backend;
import gitany.config;
import gitany.schema;

namespace bp = gitany::backend;
namespace fs = std::filesystem;

export namespace gitany::platform {

// An id names a file, <home>/platforms/<id>.toml, so it is one path segment
// of its own: lowercase letters, digits, '-' and '_', two or more.
inline bool valid_id(std::string_view id) {
    return id.size() >= 2 && id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") == std::string_view::npos;
}

inline constexpr std::string_view schema_name = "gitany.platform.v1";

// --- names: the words the file spells the enums with ------------------------------

inline constexpr std::string_view name(bp::PageStyle p) {
    switch (p) {
    case bp::PageStyle::none:        return "none";
    case bp::PageStyle::link_next:   return "link_next";
    case bp::PageStyle::next_header: return "next_header";
    case bp::PageStyle::page_param:  return "page_param";
    }
    return "none";
}
inline bp::PageStyle page_style(std::string_view word, bool& ok) {
    ok = true;
    if (word == "none") return bp::PageStyle::none;
    if (word == "link_next") return bp::PageStyle::link_next;
    if (word == "next_header") return bp::PageStyle::next_header;
    if (word == "page_param") return bp::PageStyle::page_param;
    ok = false;
    return bp::PageStyle::none;
}
inline constexpr std::string_view name(bp::Conv c) {
    switch (c) {
    case bp::Conv::text:       return "text";
    case bp::Conv::id:         return "id";
    case bp::Conv::number:     return "number";
    case bp::Conv::boolean:    return "boolean";
    case bp::Conv::first_line: return "first_line";
    case bp::Conv::state:      return "state";
    case bp::Conv::rfc3339:    return "rfc3339";
    case bp::Conv::size:       return "size";
    case bp::Conv::present:    return "present";
    case bp::Conv::base_name:  return "base_name";
    case bp::Conv::dir_name:   return "dir_name";
    case bp::Conv::web_repo:   return "web_repo";
    case bp::Conv::names:      return "names";
    case bp::Conv::epoch_ms:    return "epoch_ms";
    case bp::Conv::result_word: return "result_word";
    case bp::Conv::merge_state: return "merge_state";
    case bp::Conv::review_state: return "review_state";
    case bp::Conv::change_status: return "change_status";
    case bp::Conv::digest:        return "digest";
    case bp::Conv::repo_role:     return "repo_role";
    case bp::Conv::permissions_role: return "permissions_role";
    case bp::Conv::org_role:      return "org_role";
    case bp::Conv::team_role:     return "team_role";
    }
    return "text";
}
inline bp::Conv conv(std::string_view word, bool& ok) {
    ok = true;
    for (const auto c : {bp::Conv::text, bp::Conv::id, bp::Conv::number, bp::Conv::boolean, bp::Conv::first_line, bp::Conv::state, bp::Conv::rfc3339, bp::Conv::size, bp::Conv::present, bp::Conv::base_name, bp::Conv::dir_name, bp::Conv::web_repo, bp::Conv::names, bp::Conv::epoch_ms, bp::Conv::result_word, bp::Conv::merge_state, bp::Conv::review_state, bp::Conv::change_status, bp::Conv::digest,
                         bp::Conv::repo_role, bp::Conv::permissions_role, bp::Conv::org_role, bp::Conv::team_role})
        if (name(c) == word) return c;
    ok = false;
    return bp::Conv::text;
}
inline constexpr std::string_view name(bp::Post p) {
    return p == bp::Post::pr_state ? "pr_state" : p == bp::Post::run_state ? "run_state" : p == bp::Post::member_source ? "member_source" : "none";
}
inline bp::Post post(std::string_view word, bool& ok) {
    ok = word == "none" || word == "pr_state" || word == "run_state" || word == "member_source";
    return word == "pr_state" ? bp::Post::pr_state : word == "run_state" ? bp::Post::run_state : word == "member_source" ? bp::Post::member_source : bp::Post::none;
}
inline bp::Op op_of(std::string_view verb) {
    for (const auto op : bp::ops_all)
        if (bp::to_string(op) == verb) return op;
    return bp::Op::none;
}
inline constexpr std::string_view name(bp::Support s) { return bp::to_string(s); }
inline bp::Support support_of(std::string_view word, bool& ok) {
    ok = word == "supported" || word == "unsupported" || word == "planned";
    return word == "planned" ? bp::Support::planned : word == "supported" ? bp::Support::supported : bp::Support::unsupported;
}

// --- serialize: the DSL as text ---------------------------------------------------------

namespace detail {

inline std::string quoted(std::string_view text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '\\' || c == '"') out.push_back('\\');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}
// a JSON body template with doubled braces reads better as a TOML literal. A
// single-line one ends at its first apostrophe and cannot hold a newline, so
// a body with either is written as a multi-line basic string, escaped —
// every text `File::parse` reads has a spelling here.
inline std::string literal(std::string_view text) {
    if (text.find_first_of("'\r\n") == std::string_view::npos) return std::string("'").append(text).append("'");
    std::string out = "\"\"\"\n";
    for (const unsigned char c : text) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"':  out += "\\\""; break;
            case '\n': out += "\n"; break;
            case '\r': out += "\\r"; break;
            default:
                if (c < 0x20 || c == 0x7f) out += std::format("\\u{:04X}", c);
                else out.push_back(static_cast<char>(c));
        }
    }
    out += "\"\"\"";
    return out;
}

} // namespace detail

// The grammar `File::parse` reads: the facts, the declarations, then every row
// in order. `hosts` is written when the platform states the allow-list itself
// (a file platform); a built-in's hosts are its api_base's.
inline std::string serialize(const bp::BackendDesc& desc, std::span<const bp::OpSpec> rows, std::span<const bp::SupportDecl> support,
                             const std::vector<std::string>& hosts = {}, std::span<const bp::ValuesDecl> option_values = {}) {
    // one character, as a TOML basic string spells it
    const auto one_char = [](char c) { return c == '\n' ? std::string("\"\\n\"") : c == '\t' ? std::string("\"\\t\"") : detail::quoted(std::string(1, c)); };
    std::string out;
    out += std::format("# {}: {} — written by gitany from the platform's rows\n", schema_name, desc.id);
    out += std::format("schema      = {}\n", detail::quoted(schema_name));
    out += std::format("id          = {}\n", detail::quoted(desc.id));
    out += std::format("api_base    = {}\n", detail::quoted(desc.api_base));
    out += std::format("api_path    = {}\n", detail::quoted(desc.api_path));
    out += std::format("auth_header = {}\n", detail::quoted(desc.caps.auth_header));
    out += std::format("header_auth = {}\n", desc.caps.header_auth ? "true" : "false");
    out += std::format("web_host    = {}\n", detail::quoted(desc.web_host));
    if (!desc.permissions_header.empty()) out += std::format("permissions_header = {}\n", detail::quoted(desc.permissions_header));
    if (!hosts.empty()) {
        out += "hosts       = [";
        for (std::size_t i = 0; i < hosts.size(); ++i) out += std::format("{}{}", i ? ", " : "", detail::quoted(hosts[i]));
        out += "]\n";
    }
    out += "caps        = [";
    {
        std::vector<std::string_view> caps;
        if (desc.caps.create_repo) caps.push_back("repo.create");
        if (desc.caps.delete_repo) caps.push_back("repo.delete");
        if (desc.caps.release_delete) caps.push_back("release.delete");
        if (desc.caps.immutable_release) caps.push_back("immutable_release");
        if (desc.caps.asset_sha256_remote) caps.push_back("asset_sha256_remote");
        for (std::size_t i = 0; i < caps.size(); ++i) out += std::format("{}{}", i ? ", " : "", detail::quoted(caps[i]));
    }
    out += "]\n";
    out += "\n[rate_limit]\n";
    out += std::format("remaining = {}\n", detail::quoted(desc.rate_limit.remaining_header));
    out += std::format("reset     = {}\n", detail::quoted(desc.rate_limit.reset_header));
    out += std::format("limit     = {}\n", detail::quoted(desc.rate_limit.limit_header));
    // fixed notation: a TOML float needs its point, whatever the value
    out += std::format("rps       = {:.1f}\nburst     = {:.1f}\n", desc.rate_limit.default_rps, desc.rate_limit.burst);
    if (desc.paging.next_header.size() || desc.paging.total_header.size() || desc.paging.page_header.size()) {
        out += "\n[paging]\n";
        out += std::format("next  = {}\n", detail::quoted(desc.paging.next_header));
        out += std::format("total = {}\n", detail::quoted(desc.paging.total_header));
        out += std::format("page  = {}\n", detail::quoted(desc.paging.page_header));
    }
    if (!support.empty()) {
        out += "\n[support]\n";
        for (const auto& d : support) out += std::format("{} = {}\n", detail::quoted(bp::to_string(d.op)), detail::quoted(name(d.state)));
        out += "\n[support.reasons]\n";
        for (const auto& d : support) out += std::format("{} = {}\n", detail::quoted(bp::to_string(d.op)), detail::quoted(d.reason));
    }
    for (const auto& d : option_values) {
        out += "\n[[option_values]]\n";
        out += std::format("op     = {}\n", detail::quoted(bp::to_string(d.op)));
        out += std::format("option = {}\n", detail::quoted(d.option));
        out += "values = [";
        for (std::size_t i = 0; i < d.values.size(); ++i) out += std::format("{}{}", i ? ", " : "", detail::quoted(d.values[i]));
        out += "]\n";
        out += std::format("reason = {}\n", detail::quoted(d.reason));
    }
    for (const auto& r : rows) {
        out += "\n[[rows]]\n";
        out += std::format("op     = {}\n", detail::quoted(bp::to_string(r.op)));
        out += std::format("method = {}\n", detail::quoted(r.method));
        out += std::format("path   = {}\n", detail::quoted(r.path));
        if (!r.query.empty()) out += std::format("query  = {}\n", detail::quoted(r.query));
        if (!r.body.empty()) out += std::format("body   = {}\n", detail::literal(r.body));
        if (r.page != bp::PageStyle::none) out += std::format("page   = {}\n", detail::quoted(name(r.page)));
        if (!r.items.empty()) out += std::format("items  = {}\n", detail::quoted(r.items));
        if (r.post != bp::Post::none) out += std::format("post   = {}\n", detail::quoted(name(r.post)));
        if (!r.skip_when_present.empty()) out += std::format("skip_when_present = {}\n", detail::quoted(r.skip_when_present));
        if (!r.nested_to.empty()) out += std::format("nested_to   = {}\n", detail::quoted(r.nested_to));
        if (!r.nested_from.empty()) out += std::format("nested_from = {}\n", detail::quoted(r.nested_from));
        if (!r.when.empty()) out += std::format("when   = {}\n", detail::quoted(r.when));
        if (!r.headers.empty()) {
            out += "headers = [";
            for (std::size_t i = 0; i < r.headers.size(); ++i) out += std::format("{}{}", i ? ", " : "", detail::quoted(std::string(r.headers[i].name) + ": " + std::string(r.headers[i].value)));
            out += "]\n";
        }
        // the sub-tables as arrays of inline tables, one line each: the form a person writes
        const auto fields = [&](std::string_view key, std::span<const bp::FieldMap> fs) {
            if (fs.empty()) return;
            out += std::format("{} = [", key);
            for (std::size_t i = 0; i < fs.size(); ++i)
                out += std::format("{}{{ to = {}, from = {}, conv = {} }}", i ? ", " : "", detail::quoted(fs[i].to), detail::quoted(fs[i].from), detail::quoted(name(fs[i].conv)));
            out += "]\n";
        };
        fields("fields", r.fields);
        fields("nested_fields", r.nested_fields);
        if (!r.vars.empty()) {
            out += "vars = [";
            for (std::size_t i = 0; i < r.vars.size(); ++i) {
                const auto& v = r.vars[i];
                out += std::format("{}{{ name = {}, tmpl = {}", i ? ", " : "", detail::quoted(v.name), detail::quoted(v.tmpl));
                if (!v.map.empty()) {
                    out += ", map = { ";
                    for (std::size_t k = 0; k < v.map.size(); ++k) out += std::format("{}{} = {}", k ? ", " : "", detail::quoted(v.map[k].first), detail::quoted(v.map[k].second));
                    out += " }";
                }
                out += " }";
            }
            out += "]\n";
        }
        if (!r.body_fields.empty()) {
            out += "body_fields = [";
            for (std::size_t i = 0; i < r.body_fields.size(); ++i) {
                const auto& f = r.body_fields[i];
                out += std::format("{}{{ name = {}, from = {}, type = {}{}, required = {} }}", i ? ", " : "", detail::quoted(f.name), detail::quoted(f.from),
                                   detail::quoted(f.type), f.truth.empty() ? "" : std::format(", truth = {}", detail::quoted(f.truth)), f.required ? "true" : "false");
            }
            out += "]\n";
        }
        if (!r.steps.empty()) {
            out += "steps = [";
            for (std::size_t i = 0; i < r.steps.size(); ++i) {
                const auto& t = r.steps[i];
                out += std::format("{}{{ name = {}, method = {}", i ? ", " : "", detail::quoted(t.name), detail::quoted(t.method));
                if (!t.path.empty()) out += std::format(", path = {}", detail::quoted(t.path));
                if (!t.query.empty()) out += std::format(", query = {}", detail::quoted(t.query));
                if (!t.body.empty()) out += std::format(", body = {}", detail::quoted(t.body));
                if (!t.content_type.empty()) out += std::format(", content_type = {}", detail::quoted(t.content_type));
                if (!t.url_from.empty()) out += std::format(", url_from = {}", detail::quoted(t.url_from));
                if (!t.url_cut.empty()) out += std::format(", url_cut = {}", detail::quoted(t.url_cut));
                if (!t.headers_from.empty()) out += std::format(", headers_from = {}", detail::quoted(t.headers_from));
                if (!t.authed) out += ", authed = false";
                if (!t.headers.empty()) {
                    out += ", headers = [";
                    for (std::size_t k = 0; k < t.headers.size(); ++k) out += std::format("{}{}", k ? ", " : "", detail::quoted(std::string(t.headers[k].name) + ": " + std::string(t.headers[k].value)));
                    out += "]";
                }
                out += " }";
            }
            out += "]\n";
        }
        if (!r.uploaded_url_pointer.empty()) out += std::format("uploaded_url_pointer = {}\n", detail::quoted(r.uploaded_url_pointer));
        if (!r.stamp.empty()) out += std::format("stamp = {}\n", detail::quoted(r.stamp));
        if (r.page_size > 0) out += std::format("page_size = {}\n", r.page_size);
        if (!r.body_arrays.empty()) {
            out += "body_arrays = [";
            for (std::size_t i = 0; i < r.body_arrays.size(); ++i)
                out += std::format("{}{{ name = {}, from = {}, split = {} }}", i ? ", " : "", detail::quoted(r.body_arrays[i].name), detail::quoted(r.body_arrays[i].from), detail::quoted(r.body_arrays[i].split));
            out += "]\n";
        }
        if (!r.body_pairs.empty()) {
            out += "body_pairs = [";
            for (std::size_t i = 0; i < r.body_pairs.size(); ++i)
                out += std::format("{}{{ name = {}, from = {}, item_sep = {}, kv_sep = {} }}", i ? ", " : "", detail::quoted(r.body_pairs[i].name),
                                   detail::quoted(r.body_pairs[i].from), one_char(r.body_pairs[i].item_sep), one_char(r.body_pairs[i].kv_sep));
            out += "]\n";
        }
    }
    return out;
}

// --- File: the text read back -------------------------------------------------------------

// A platform read from text. Every string it states lives here, and the facts,
// the rows and the declarations are views into it — the same shapes a built-in
// hands out from its static literals. Parsing never throws; `problems` says
// what is wrong, and `validate` adds what the catalog and the trust model say.
class File {
public:
    // Parses without exceptions: `problems` says what is wrong. The returned
    // file owns every string it states — move it, never copy it.
    static File parse(std::string_view text, std::string_view source) {
        File f;
        f.parse_into(text, source);
        return f;
    }
    // The same, held by a shared_ptr: what a registered platform file is (the
    // registry's desc names the file's strings, which must outlive it).
    static std::shared_ptr<const File> read(std::string_view text, std::string_view source) {
        auto f = std::shared_ptr<File>(new File);
        f->parse_into(text, source);
        return f;
    }

private:
    void parse_into(std::string_view text, std::string_view source) {
        this->source_ = source;
        toml::table t;
        try {
            t = toml::parse(text);
        } catch (const toml::parse_error& e) {
            const auto where = e.source().begin;
            this->problems_.push_back(std::format("{}:{}:{}: {}", source, where.line, where.column, e.description()));
            return;
        }
        const auto str = [&](const toml::node& n) -> std::string_view { return this->keep(n.as_string()->get()); };
        const auto get = [&](std::string_view key) -> const toml::node* { return t.get(key); };
        const auto need_str = [&](std::string_view key, std::string_view& into, bool optional = false) {
            const auto* n = get(key);
            if (!n) {
                if (!optional) this->problems_.push_back(std::format("{}: '{}' is missing", source, key));
                return;
            }
            if (!n->as_string()) {
                this->problems_.push_back(std::format("{}: '{}' is not a string", source, key));
                return;
            }
            into = str(*n);
        };
        std::string_view schema;
        need_str("schema", schema);
        if (schema != schema_name) this->problems_.push_back(std::format("{}: schema is '{}', not {}", source, schema, schema_name));
        this->desc_ = bp::BackendDesc{};
        need_str("id", this->desc_.id);
        need_str("api_base", this->desc_.api_base);
        need_str("api_path", this->desc_.api_path, true);
        need_str("auth_header", this->desc_.auth_header);
        this->desc_.caps.auth_header = this->desc_.auth_header;
        need_str("web_host", this->desc_.web_host, true);
        need_str("permissions_header", this->desc_.permissions_header, true);
        if (const auto* n = get("header_auth")) {
            if (n->as_boolean()) this->desc_.caps.header_auth = n->as_boolean()->get();
            else this->problems_.push_back(std::format("{}: 'header_auth' is not a boolean", source));
        }
        if (const auto* arr = t.get_as<toml::array>("caps")) {
            for (const auto& c : *arr) {
                const auto s = c.as_string() ? c.as_string()->get() : std::string_view{};
                if (s == "repo.create") this->desc_.caps.create_repo = true;
                else if (s == "repo.delete") this->desc_.caps.delete_repo = true;
                else if (s == "release.delete") this->desc_.caps.release_delete = true;
                else if (s == "immutable_release") this->desc_.caps.immutable_release = true;
                else if (s == "asset_sha256_remote") this->desc_.caps.asset_sha256_remote = true;
                else this->problems_.push_back(std::format("{}: caps: unknown '{}'", source, s));
            }
        }
        if (const auto* arr = t.get_as<toml::array>("hosts"))
            for (const auto& h : *arr) {
                if (h.as_string()) this->host_views_.push_back(this->host(h.as_string()->get()));
                else this->problems_.push_back(std::format("{}: hosts: not a string", source));
            }
        this->desc_.hosts = this->host_views_;
        if (const auto* rl = t.get_as<toml::table>("rate_limit")) {
            if (const auto* s = rl->get_as<std::string>("remaining")) this->desc_.rate_limit.remaining_header = this->keep(s->get());
            if (const auto* s = rl->get_as<std::string>("reset")) this->desc_.rate_limit.reset_header = this->keep(s->get());
            if (const auto* s = rl->get_as<std::string>("limit")) this->desc_.rate_limit.limit_header = this->keep(s->get());
            if (const auto* d = rl->get_as<double>("rps")) this->desc_.rate_limit.default_rps = d->get();
            if (const auto* d = rl->get_as<double>("burst")) this->desc_.rate_limit.burst = d->get();
        }
        if (const auto* pg = t.get_as<toml::table>("paging")) {
            if (const auto* s = pg->get_as<std::string>("next")) this->desc_.paging.next_header = this->keep(s->get());
            if (const auto* s = pg->get_as<std::string>("total")) this->desc_.paging.total_header = this->keep(s->get());
            if (const auto* s = pg->get_as<std::string>("page")) this->desc_.paging.page_header = this->keep(s->get());
            // a row that pages by header asks with all three names
            const auto& p = this->desc_.paging;
            if ((p.next_header.size() + p.total_header.size() + p.page_header.size() != 0) &&
                !(p.next_header.size() && p.total_header.size() && p.page_header.size()))
                this->problems_.push_back(std::format("{}: paging: next, total and page name three headers; give all three", source));
        }
        if (const auto* sup = t.get_as<toml::table>("support")) {
            const auto* reasons = sup->get_as<toml::table>("reasons");
            for (const auto& [k, v] : *sup) {
                if (!v.as_string()) continue; // the reasons table
                const auto  word = v.as_string()->get();
                bool       ok    = false;
                const auto state = support_of(word, ok);
                const auto op    = op_of(k.str());
                if (!ok) this->problems_.push_back(std::format("{}: support: '{}' is not supported | unsupported | planned", source, word));
                if (op == bp::Op::none) this->problems_.push_back(std::format("{}: support: '{}' is not a verb of the catalog", source, k.str()));
                if (!ok || op == bp::Op::none) continue;
                std::string_view reason;
                if (reasons)
                    if (const auto* s = reasons->get_as<std::string>(k.str())) reason = this->keep(s->get());
                if (state != bp::Support::supported && reason.empty())
                    this->problems_.push_back(std::format("{}: support: '{}' is {} and says no reason ([support.reasons])", source, k.str(), word));
                this->support_.push_back({op, state, reason});
            }
        }
        if (const auto* ovs = t.get_as<toml::array>("option_values")) {
            for (std::size_t i = 0; i < ovs->size(); ++i) {
                const auto* ot = (*ovs)[i].as_table();
                if (!ot) {
                    this->problems_.push_back(std::format("{}: option_values[{}] is not a table", source, i));
                    continue;
                }
                const auto* op_word = ot->get_as<std::string>("op");
                const auto* option  = ot->get_as<std::string>("option");
                const auto* reason  = ot->get_as<std::string>("reason");
                const auto* values  = ot->get_as<toml::array>("values");
                // an empty list is a statement: the platform serves no word of this option, so it is
                // refused by name with the reason (a flag such as --admin has no word to give)
                if (!op_word || !option || !reason || !values) {
                    this->problems_.push_back(std::format("{}: option_values[{}] names op, option, values and reason", source, i));
                    continue;
                }
                const auto op = op_of(op_word->get());
                if (op == bp::Op::none) {
                    this->problems_.push_back(std::format("{}: option_values[{}]: '{}' is not a verb of the catalog", source, i, op_word->get()));
                    continue;
                }
                std::vector<std::string_view> words;
                for (const auto& e : *values)
                    if (const auto* s = e.as_string(); s && !s->get().empty()) words.push_back(this->keep(s->get()));
                value_words_.emplace_back(std::move(words));
                option_values_.push_back({op, this->keep(option->get()), value_words_.back(), this->keep(reason->get())});
            }
        }
        if (const auto* rows = t.get_as<toml::array>("rows")) {
            for (std::size_t i = 0; i < rows->size(); ++i) {
                const auto* row = (*rows)[i].as_table();
                if (!row) {
                    this->problems_.push_back(std::format("{}: rows[{}] is not a table", source, i));
                    continue;
                }
                this->row(*row, std::format("{}: rows[{}]", source, i));
            }
        }
    }

public:

    const std::vector<std::string>& problems() const { return problems_; }
    const bp::BackendDesc&          desc() const { return desc_; }
    std::span<const bp::OpSpec>     rows() const { return rows_; }
    std::span<const bp::SupportDecl> support() const { return support_; }
    std::span<const bp::ValuesDecl>  option_values() const { return option_values_; }
    const std::deque<std::string>&    hosts() const { return hosts_; }
    const std::string&              source() const { return source_; }

    // Everything beyond syntax (design §4.5): the catalog's verbs and arguments,
    // the template variables closed over them, JSON pointers for fields, the
    // enumerated words, https, the header form, a host allow-list without
    // wildcards, and every op of the catalog served or declared.
    // `every_op` false: the loader's reading. A file written for an older release does not
    // declare an op a newer one added (gitany#25 added two); it still loads, and that op reads as
    // undeclared — refused by name, pointing at `gitany platforms show` — instead of the whole
    // platform being refused after an upgrade. `platforms validate` and `add` stay strict.
    std::vector<std::string> validate(bool every_op = true) const {
        std::vector<std::string> out = problems_;
        const auto               bad  = [&](std::string m) { out.push_back(std::format("{}: {}", source_, m)); };
        if (!valid_id(desc_.id)) bad(std::format("id '{}' is not [a-z0-9][a-z0-9_-]* (two or more)", desc_.id));
        // api_base through the one parser every send reads a URL by, and its
        // host one of the allow-list's: a base the hosts do not name is a host
        // the token reaches that the file did not declare
        if (desc_.api_base.find('?') != std::string_view::npos || desc_.api_base.find('*') != std::string_view::npos) bad("api_base carries a query or a wildcard");
        if (const auto a = bp::url_authority(desc_.api_base)) {
            if (a->scheme != "https") bad(std::format("api_base '{}' is not https", desc_.api_base));
            // over hosts that are hosts: an entry that is not one is said below, by its own rule
            const auto host_ok = [](std::string_view h) {
                return h.find_first_of("*/?#@ ") == std::string_view::npos && !h.starts_with("http://") && !h.starts_with("https://");
            };
            const auto names = [&](const std::string& h) {
                const auto named = bp::url_authority("https://" + h);
                return named && named->host == a->host;
            };
            if (std::ranges::all_of(hosts_, host_ok) && !std::ranges::any_of(hosts_, names))
                bad(std::format("api_base's host '{}' is not one of hosts", a->host));
        } else
            bad(std::format("api_base '{}': {}", desc_.api_base, a.error()));
        // the header form: "Name: prefix" or a bare "Name" (gitlab's PRIVATE-TOKEN
        // takes the token alone) — there is no other token path to declare. The
        // scheme after the colon is one word or nothing: a CR or LF there is a
        // second header line by another route.
        {
            const auto colon = desc_.auth_header.find(':');
            const auto name  = colon == std::string_view::npos ? desc_.auth_header : desc_.auth_header.substr(0, colon);
            if (name.empty() || name.find(' ') != std::string_view::npos) bad(std::format("auth_header '{}' is not 'Name: prefix' or 'Name'", desc_.auth_header));
            for (const char c : name)
                if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-')) bad(std::format("auth_header's name '{}' has a character a header name cannot carry", name));
            if (colon != std::string_view::npos) {
                auto scheme = std::string_view(desc_.auth_header).substr(colon + 1);
                const auto lead = scheme.find_first_not_of(' ');
                scheme          = lead == std::string_view::npos ? std::string_view{} : scheme.substr(lead);
                while (scheme.ends_with(' ')) scheme.remove_suffix(1);
                const bool word = scheme.empty() || (std::isalpha(static_cast<unsigned char>(scheme.front())) &&
                                    scheme.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-") == std::string_view::npos);
                if (!word) bad(std::format("auth_header's scheme '{}' is not one word", scheme));
            }
        }
        if (hosts_.empty()) bad("hosts is empty: a platform file states the hosts its token may go to");
        for (const auto& h : hosts_) {
            if (h.find_first_of("*/?#@ ") != std::string::npos) bad(std::format("host '{}' carries a wildcard, a query, a userinfo or a space", h));
            if (h.starts_with("http://") || h.starts_with("https://")) bad(std::format("host '{}' is a bare host, not a URL", h));
        }
        // every op of the catalog served or declared
        std::map<bp::Op, std::size_t, std::less<>> served;
        for (const auto& r : rows_) ++served[r.op];
        for (const auto& d : support_) served[d.op] += 0;
        if (every_op)
            for (const auto op : bp::ops_all) {
                std::size_t n = 0;
                if (auto it = served.find(op); it != served.end()) n = it->second;
                const bool declared = std::ranges::any_of(support_, [&](const auto& d) { return d.op == op; });
                if (n == 0 && !declared) bad(std::format("{} is neither served (a row) nor declared ([support])", bp::to_string(op)));
            }
        for (const auto& d : support_) {
            std::size_t n = 0;
            if (auto it = served.find(d.op); it != served.end()) n = it->second;
            if (n != 0 && d.state != bp::Support::supported) bad(std::format("{} has a row and is declared {}: one of the two", bp::to_string(d.op), name(d.state)));
        }
        // the rows against the catalog
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            const auto& r = rows_[i];
            const auto  where = std::format("rows[{}] ({}): ", i, bp::to_string(r.op));
            const auto* v = catalog_verb(r.op);
            if (!v) {
                bad(where + "the verb is not in the catalog");
                continue;
            }
            // a row of steps carries no method of its own: its steps do
            if (r.steps.empty() && r.method != "GET" && r.method != "POST" && r.method != "PUT" && r.method != "PATCH" && r.method != "DELETE" && r.method != "HEAD")
                bad(where + std::format("method '{}' is not GET | POST | PUT | PATCH | DELETE | HEAD", r.method));
            // what the templates may name: the verb's arguments and options, the
            // flow's own (owner, repo, limit, page, project), the derived variables
            std::set<std::string, std::less<>> allowed{"owner", "repo", "limit", "page", "project"};
            for (const auto& a : v->args) allowed.insert(std::string(a.name));
            for (const auto& o : v->opts) {
                std::string n(o.name);
                std::ranges::replace(n, '-', '_');
                allowed.insert(n);
            }
            for (const auto& d : r.vars) allowed.insert(std::string(d.name));
            for (const auto& [op, name] : gitany::schema::flow_vars)
                if (op == r.op) allowed.insert(std::string(name));
            const auto check = [&](std::string_view text, std::string_view what) {
                for (std::size_t k = 0; k < text.size(); ++k) {
                    if (text[k] != '{') continue;
                    if (k + 1 < text.size() && text[k + 1] == '{') {
                        ++k; // `{{` is a literal brace, both characters
                        continue;
                    }
                    const auto close = text.find('}', k + 1);
                    if (close == std::string_view::npos) {
                        bad(where + std::string(what) + " has an unterminated placeholder");
                        break;
                    }
                    auto var = text.substr(k + 1, close - k - 1);
                    if (!var.empty() && var.front() == '#') var.remove_prefix(1); // `{#name}`: the raw spelling of a value
                    if (!var.empty() && var.front() == '=') var.remove_prefix(1); // `{=name}`: the value as the inside of a JSON string literal
                    if (!var.empty() && var.front() == '?') var = var.substr(var.find('=') + 1); // `{?key=name}`: a query part, sent only when name is given
                    if (!var.empty() && var.front() == '$') continue;             // `{$.step.pointer}`: an earlier step's answer, raw or quoted
                    if (!allowed.contains(var)) bad(where + std::format("{} names {{{}}}, which is not an argument of {}", what, var, bp::to_string(r.op)));
                    k = close;
                }
            };
            check(r.path, "path");
            check(r.query, "query");
            check(r.body, "body");
            for (const auto& d : r.vars) check(d.tmpl, std::string("vars.") + std::string(d.name));
            if (!r.when.empty()) {
                auto w = std::string_view(r.when);
                if (w.front() == '!') w.remove_prefix(1);
                if (const auto eq = w.find('='); eq != std::string_view::npos) w = w.substr(0, eq); // "method=squash": the word is the plan's to compare
                if (!allowed.contains(w)) bad(where + std::format("when names '{}', which is not an argument of {}", w, bp::to_string(r.op)));
            }
            const auto pointer = [&](std::string_view p) { return p.empty() || (p.front() == '/' && p.find('~') == std::string_view::npos); };
            for (const auto& m : r.fields)
                for (const auto one : std::views::split(m.from, '|'))
                    if (!pointer(std::string_view(one))) bad(where + std::format("fields: '{}' is not a JSON pointer", std::string_view(one)));
            for (const auto& m : r.nested_fields)
                for (const auto one : std::views::split(m.from, '|'))
                    if (!pointer(std::string_view(one))) bad(where + std::format("nested_fields: '{}' is not a JSON pointer", std::string_view(one)));
            if (!pointer(r.items) || !pointer(r.nested_from) || !pointer(r.skip_when_present))
                bad(where + "items, nested_from and skip_when_present are JSON pointers");
            for (const auto& m : r.body_fields) {
                if (!allowed.contains(std::string(m.from))) bad(where + std::format("body_fields: '{}' is not an argument of {}", m.from, bp::to_string(r.op)));
                if (m.type != "" && m.type != "string" && m.type != "bool" && m.type != "number") bad(where + std::format("body_fields: type '{}' is not string | bool | number", m.type));
                if (m.type == "bool" && m.truth.empty()) bad(where + "body_fields: a bool names the value that means true (truth)");
            }
            for (const auto& a : r.body_arrays)
                if (!allowed.contains(std::string(a.from)) || a.split.size() != 1)
                    bad(where + std::format("body_arrays: '{}' is not an argument of {} or split is not one character", a.from, bp::to_string(r.op)));
            for (const auto& p : r.body_pairs)
                if (!allowed.contains(std::string(p.from))) bad(where + std::format("body_pairs: '{}' is not an argument of {}", p.from, bp::to_string(r.op)));
            // the steps: each names an earlier step when it reads an answer; the pointers are pointers
            std::set<std::string, std::less<>> before;
            for (const auto& st : r.steps) {
                const auto reads = [&](std::string_view from) {
                    if (from.empty()) return;
                    const auto dot = from.find('.');
                    const auto who = from.substr(0, dot);
                    if (!before.contains(who)) bad(where + std::format("step '{}' reads '{}' before that step ran", st.name, from));
                    if (!pointer(from.substr(dot + 1))) bad(where + std::format("'{}' does not end in a JSON pointer", from));
                };
                reads(st.url_from);
                reads(st.headers_from);
                if (st.method.empty()) bad(where + "a step has no method");
                if (st.path.empty() && st.url_from.empty()) bad(where + "a step has a path, or url_from");
                if (!st.body.empty() && st.body != "@file") check(st.body, "steps.body");
                if (!st.path.empty()) check(st.path, "steps.path");
                check(st.query, "steps.query");
                before.insert(std::string(st.name));
            }
            if (!r.steps.empty() && r.steps.front().path.empty())
                bad(where + "the first step cannot read an answer: give it a path");
            if (!pointer(r.uploaded_url_pointer)) bad(where + "uploaded_url_pointer is a JSON pointer");
        if (!r.stamp.empty() && r.stamp.find_first_of("\" #\t\n") != std::string_view::npos) bad(where + "stamp is one word");
        if (r.page_size < 0 || r.page_size > 100) bad(where + "page_size is a page the route serves: 1 to 100");
        }
        return out;
    }

private:
    File() = default;

    // one string, kept for the life of the file; a deque keeps it where it is
    std::string_view keep(std::string s) {
        arena_.emplace_back(std::move(s));
        return arena_.back();
    }
    // a host of the allow-list, kept where a view can name it
    std::string_view host(std::string s) {
        hosts_.emplace_back(std::move(s));
        return hosts_.back();
    }
    static const gitany::schema::Verb* catalog_verb(bp::Op op) { return gitany::schema::verb_of(op); }

    template <class T>
    std::span<const T> span_of(std::deque<std::vector<T>>& store, std::vector<T> v) {
        if (v.empty()) return {};
        store.emplace_back(std::move(v));
        return store.back();
    }

    void row(const toml::table& t, std::string where) {
        const auto bad = [&](std::string m) { problems_.push_back(std::format("{}: {}", where, m)); };
        const auto str = [&](const toml::node& n) -> std::string_view { return keep(n.as_string()->get()); };
        bp::OpSpec r;
        if (const auto* s = t.get_as<std::string>("op")) {
            r.op = op_of(s->get());
            if (r.op == bp::Op::none) bad(std::format("'{}' is not a verb of the catalog", s->get()));
        } else bad("'op' is missing");
        if (const auto* s = t.get_as<std::string>("method")) r.method = str(*s);
        else bad("'method' is missing");
        if (const auto* s = t.get_as<std::string>("path")) r.path = str(*s);
        else bad("'path' is missing");
        if (const auto* s = t.get_as<std::string>("query")) r.query = str(*s);
        if (const auto* s = t.get_as<std::string>("body")) r.body = str(*s);
        if (const auto* s = t.get_as<std::string>("page")) {
            bool ok = false;
            r.page = page_style(s->get(), ok);
            if (!ok) bad(std::format("page '{}' is not none | link_next | next_header | page_param", s->get()));
        }
        if (const auto* s = t.get_as<std::string>("items")) r.items = str(*s);
        if (const auto* s = t.get_as<std::string>("post")) {
            bool ok = false;
            r.post = post(s->get(), ok);
            if (!ok) bad(std::format("post '{}' is not none | pr_state", s->get()));
        }
        if (const auto* s = t.get_as<std::string>("skip_when_present")) r.skip_when_present = str(*s);
        if (const auto* s = t.get_as<std::string>("nested_to")) r.nested_to = str(*s);
        if (const auto* s = t.get_as<std::string>("nested_from")) r.nested_from = str(*s);
        if (const auto* s = t.get_as<std::string>("when")) r.when = str(*s);
        if (const auto* arr = t.get_as<toml::array>("headers")) {
            std::vector<bp::Header> hs;
            for (const auto& h : *arr) {
                if (!h.as_string()) {
                    bad("headers: not a string");
                    continue;
                }
                const auto text = h.as_string()->get();
                const auto colon = text.find(": ");
                if (colon == std::string::npos) {
                    bad(std::format("headers: '{}' is not 'Name: value'", text));
                    continue;
                }
                hs.push_back({keep(text.substr(0, colon)), keep(text.substr(colon + 2))});
            }
            r.headers = span_of(headers_, std::move(hs));
        }
        const auto field_maps = [&](std::string_view key, std::deque<std::vector<bp::FieldMap>>& store) {
            std::vector<bp::FieldMap> fs;
            if (const auto* arr = t.get_as<toml::array>(key))
                for (const auto& e : *arr) {
                    const auto* et = e.as_table();
                    if (!et) {
                        bad(std::format("{}: an entry is not a table", key));
                        continue;
                    }
                    bp::FieldMap m;
                    if (const auto* s = et->get_as<std::string>("to")) m.to = str(*s);
                    else bad(std::format("{}: 'to' is missing", key));
                    if (const auto* s = et->get_as<std::string>("from")) m.from = str(*s);
                    else bad(std::format("{}: 'from' is missing", key));
                    if (const auto* s = et->get_as<std::string>("conv")) {
                        bool ok = false;
                        m.conv = conv(s->get(), ok);
                        if (!ok) bad(std::format("{}: conv '{}' is unknown", key, s->get()));
                    }
                    fs.push_back(m);
                }
            return span_of(store, std::move(fs));
        };
        r.fields        = field_maps("fields", fields_);
        r.nested_fields = field_maps("nested_fields", fields_);
        if (const auto* arr = t.get_as<toml::array>("vars")) {
            std::vector<bp::Var> vs;
            for (const auto& e : *arr) {
                const auto* et = e.as_table();
                if (!et) {
                    bad("vars: an entry is not a table");
                    continue;
                }
                bp::Var v;
                if (const auto* s = et->get_as<std::string>("name")) v.name = str(*s);
                else bad("vars: 'name' is missing");
                if (const auto* s = et->get_as<std::string>("tmpl")) v.tmpl = str(*s);
                else bad("vars: 'tmpl' is missing");
                if (const auto* mp = et->get_as<toml::table>("map")) {
                    std::vector<std::pair<std::string_view, std::string_view>> pairs;
                    for (const auto& [k, val] : *mp)
                        if (val.as_string()) pairs.emplace_back(keep(std::string(k.str())), keep(val.as_string()->get()));
                    v.map = span_of(maps_, std::move(pairs));
                }
                vs.push_back(v);
            }
            r.vars = span_of(vars_, std::move(vs));
        }
        if (const auto* arr = t.get_as<toml::array>("body_fields")) {
            std::vector<bp::BodyField> fs;
            for (const auto& e : *arr) {
                const auto* et = e.as_table();
                if (!et) {
                    bad("body_fields: an entry is not a table");
                    continue;
                }
                bp::BodyField f;
                if (const auto* s = et->get_as<std::string>("name")) f.name = str(*s);
                else bad("body_fields: 'name' is missing");
                if (const auto* s = et->get_as<std::string>("from")) f.from = str(*s);
                else bad("body_fields: 'from' is missing");
                if (const auto* s = et->get_as<std::string>("type")) f.type = str(*s);
                if (const auto* s = et->get_as<std::string>("truth")) f.truth = str(*s);
                if (const auto* b = et->get_as<bool>("required")) f.required = b->get();
                fs.push_back(f);
            }
            r.body_fields = span_of(body_fields_, std::move(fs));
        }
        if (const auto* arr = t.get_as<toml::array>("steps")) {
            std::vector<bp::Step> ss;
            for (const auto& e : *arr) {
                const auto* et = e.as_table();
                if (!et) {
                    bad("steps: an entry is not a table");
                    continue;
                }
                bp::Step st;
                if (const auto* s2 = et->get_as<std::string>("name")) st.name = str(*s2);
                if (const auto* s2 = et->get_as<std::string>("method")) st.method = str(*s2);
                else bad("steps: 'method' is missing");
                if (const auto* s2 = et->get_as<std::string>("path")) st.path = str(*s2);
                if (const auto* s2 = et->get_as<std::string>("query")) st.query = str(*s2);
                if (const auto* s2 = et->get_as<std::string>("body")) st.body = str(*s2);
                if (const auto* s2 = et->get_as<std::string>("content_type")) st.content_type = str(*s2);
                if (const auto* s2 = et->get_as<std::string>("url_from")) st.url_from = str(*s2);
                if (const auto* s2 = et->get_as<std::string>("url_cut")) st.url_cut = str(*s2);
                if (const auto* s2 = et->get_as<std::string>("headers_from")) st.headers_from = str(*s2);
                if (const auto* b2 = et->get_as<bool>("authed")) st.authed = b2->get();
                if (const auto* hs = et->get_as<toml::array>("headers")) {
                    std::vector<bp::Header> hv;
                    for (const auto& h : *hs) {
                        if (!h.as_string()) continue;
                        const auto text = h.as_string()->get();
                        const auto colon = text.find(": ");
                        if (colon == std::string::npos) {
                            bad(std::format("steps: headers: '{}' is not 'Name: value'", text));
                            continue;
                        }
                        hv.push_back({keep(text.substr(0, colon)), keep(text.substr(colon + 2))});
                    }
                    st.headers = span_of(headers_, std::move(hv));
                }
                if (st.url_from.empty() && st.path.empty()) bad("steps: a step has a path, or url_from naming an earlier step's answer");
                ss.push_back(st);
            }
            r.steps = span_of(steps_, std::move(ss));
        }
        if (const auto* s2 = t.get_as<std::string>("uploaded_url_pointer")) r.uploaded_url_pointer = str(*s2);
        if (const auto* s2 = t.get_as<std::string>("stamp")) r.stamp = str(*s2);
        if (const auto* n = t.get_as<std::int64_t>("page_size")) r.page_size = static_cast<long>(n->get());
        if (const auto* arr = t.get_as<toml::array>("body_arrays")) {
            std::vector<bp::BodyArray> as;
            for (const auto& e : *arr) {
                const auto* et = e.as_table();
                if (!et) {
                    bad("body_arrays: an entry is not a table");
                    continue;
                }
                bp::BodyArray a;
                if (const auto* s = et->get_as<std::string>("name")) a.name = str(*s);
                if (const auto* s = et->get_as<std::string>("from")) a.from = str(*s);
                else bad("body_arrays: 'from' is missing");
                if (const auto* s = et->get_as<std::string>("split")) a.split = str(*s);
                else bad("body_arrays: 'split' is missing");
                as.push_back(a);
            }
            r.body_arrays = span_of(body_arrays_, std::move(as));
        }
        if (const auto* arr = t.get_as<toml::array>("body_pairs")) {
            std::vector<bp::BodyPair> ps;
            for (const auto& e : *arr) {
                const auto* et = e.as_table();
                if (!et) {
                    bad("body_pairs: an entry is not a table");
                    continue;
                }
                bp::BodyPair p;
                if (const auto* s = et->get_as<std::string>("name")) p.name = str(*s);
                if (const auto* s = et->get_as<std::string>("from")) p.from = str(*s);
                else bad("body_pairs: 'from' is missing");
                if (const auto* s = et->get_as<std::string>("item_sep"); s && !s->get().empty()) p.item_sep = s->get().front();
                if (const auto* s = et->get_as<std::string>("kv_sep"); s && !s->get().empty()) p.kv_sep = s->get().front();
                ps.push_back(p);
            }
            r.body_pairs = span_of(body_pairs_, std::move(ps));
        }
        rows_.push_back(r);
    }

    std::string                                                    source_;
    std::deque<std::string>                                        arena_;
    std::deque<std::vector<bp::FieldMap>>                          fields_;
    std::deque<std::vector<bp::Header>>                            headers_;
    std::deque<std::vector<bp::Var>>                               vars_;
    std::deque<std::vector<std::pair<std::string_view, std::string_view>>> maps_;
    std::deque<std::vector<bp::BodyField>>                         body_fields_;
    std::deque<std::vector<bp::BodyArray>>                         body_arrays_;
    std::deque<std::vector<bp::BodyPair>>                          body_pairs_;
    std::vector<bp::ValuesDecl>                                   option_values_;
    std::deque<std::vector<std::string_view>>                     value_words_; // the words of each declaration, kept where its span names them
    std::deque<std::vector<bp::Step>>                              steps_;
    bp::BackendDesc                                                desc_;
    std::vector<bp::OpSpec>                                        rows_;
    std::vector<bp::SupportDecl>                                   support_;
    std::deque<std::string>                                        hosts_;
    std::vector<std::string_view>                                 host_views_;
    std::vector<std::string>                                       problems_;
};

// Equality of two rows, field by field: what the round-trip test asserts.
inline bool same_row(const bp::OpSpec& a, const bp::OpSpec& b) {
    const auto fields_eq = [](std::span<const bp::FieldMap> x, std::span<const bp::FieldMap> y) {
        return std::ranges::equal(x, y, [](const bp::FieldMap& l, const bp::FieldMap& r) { return l.to == r.to && l.from == r.from && l.conv == r.conv; });
    };
    const auto headers_eq = [](std::span<const bp::Header> x, std::span<const bp::Header> y) {
        return std::ranges::equal(x, y, [](const bp::Header& l, const bp::Header& r) { return l.name == r.name && l.value == r.value; });
    };
    return a.op == b.op && a.method == b.method && a.path == b.path && a.query == b.query && a.body == b.body && a.page == b.page && a.items == b.items &&
           a.post == b.post && a.skip_when_present == b.skip_when_present && a.nested_to == b.nested_to && a.nested_from == b.nested_from && a.when == b.when &&
           fields_eq(a.fields, b.fields) && fields_eq(a.nested_fields, b.nested_fields) && headers_eq(a.headers, b.headers) &&
           std::ranges::equal(a.vars, b.vars, [&](const bp::Var& l, const bp::Var& r) {
               // a vocabulary is looked up by word: a set of pairs, whatever order the file lists them in
               const auto vocabulary_eq = [](std::span<const std::pair<std::string_view, std::string_view>> x,
                                             std::span<const std::pair<std::string_view, std::string_view>> y) {
                   return x.size() == y.size() &&
                          std::ranges::all_of(x, [&](const auto& p) { return std::ranges::find(y, p) != y.end(); });
               };
               return l.name == r.name && l.tmpl == r.tmpl && vocabulary_eq(l.map, r.map);
           }) &&
           std::ranges::equal(a.body_fields, b.body_fields,
                              [](const bp::BodyField& l, const bp::BodyField& r) { return l.name == r.name && l.from == r.from && l.type == r.type && l.truth == r.truth && l.required == r.required; }) &&
           std::ranges::equal(a.body_arrays, b.body_arrays, [](const bp::BodyArray& l, const bp::BodyArray& r) { return l.name == r.name && l.from == r.from && l.split == r.split; }) &&
           std::ranges::equal(a.body_pairs, b.body_pairs, [](const bp::BodyPair& l, const bp::BodyPair& r) { return l.name == r.name && l.from == r.from && l.item_sep == r.item_sep && l.kv_sep == r.kv_sep; }) &&
           a.uploaded_url_pointer == b.uploaded_url_pointer && a.stamp == b.stamp && a.page_size == b.page_size &&
           std::ranges::equal(a.steps, b.steps, [](const bp::Step& l, const bp::Step& r) {
               return l.name == r.name && l.method == r.method && l.path == r.path && l.query == r.query && l.body == r.body && l.content_type == r.content_type &&
                      l.url_from == r.url_from && l.url_cut == r.url_cut && l.headers_from == r.headers_from && l.authed == r.authed &&
                      std::ranges::equal(l.headers, r.headers, [](const bp::Header& x, const bp::Header& y) { return x.name == y.name && x.value == y.value; });
           });
}


// --- a file as a platform (design §4.5, §8.4) ---------------------------------------

// The adapter a registered file builds: the rows, the declarations and the
// facts as parsed — the interface the four built-ins implement.
class FileBackend final : public bp::Backend {
public:
    FileBackend(std::shared_ptr<const File> file, std::string base) : file_(std::move(file)), base_(std::move(base)) {}
    std::string_view                 id() const override { return file_->desc().id; }
    bp::Capabilities                 caps() const override { return file_->desc().caps; }
    const std::string&               base() const override { return base_; }
    std::span<const bp::OpSpec>      ops() const override { return file_->rows(); }
    std::span<const bp::SupportDecl> support() const override { return file_->support(); }
    std::span<const bp::ValuesDecl>  option_values() const override { return file_->option_values(); }
    bp::PagingFacts                  paging() const override { return file_->desc().paging; }
    const File&                      file() const { return *file_; }
private:
    std::shared_ptr<const File> file_; // the arena: every string the rows and the facts name
    std::string                  base_;
};

// A row as one JSON object, keyed as the grammar spells it (`platforms show`).
inline nlohmann::json row_json(const bp::OpSpec& r) {
    nlohmann::json j;
    j["op"]     = bp::to_string(r.op);
    j["method"] = r.method;
    j["path"]   = r.path;
    if (!r.query.empty()) j["query"] = r.query;
    if (!r.body.empty()) j["body"] = r.body;
    if (r.page != bp::PageStyle::none) j["page"] = name(r.page);
    if (!r.items.empty()) j["items"] = r.items;
    if (r.post != bp::Post::none) j["post"] = name(r.post);
    if (!r.skip_when_present.empty()) j["skip_when_present"] = r.skip_when_present;
    if (!r.nested_to.empty()) {
        j["nested_to"]   = r.nested_to;
        j["nested_from"] = r.nested_from;
    }
    if (!r.when.empty()) j["when"] = r.when;
    const auto fields = [](std::span<const bp::FieldMap> fs) {
        nlohmann::json out = nlohmann::json::array();
        for (const auto& f : fs) out.push_back({{"to", f.to}, {"from", f.from}, {"conv", name(f.conv)}});
        return out;
    };
    j["fields"] = fields(r.fields);
    if (!r.nested_fields.empty()) j["nested_fields"] = fields(r.nested_fields);
    j["headers"] = nlohmann::json::array();
    for (const auto& h : r.headers) j["headers"].push_back({{"name", h.name}, {"value", h.value}});
    if (!r.vars.empty()) {
        j["vars"] = nlohmann::json::array();
        for (const auto& v : r.vars) {
            nlohmann::json x{{"name", v.name}, {"tmpl", v.tmpl}};
            if (!v.map.empty()) {
                x["map"] = nlohmann::json::object();
                for (const auto& [k, w] : v.map) x["map"][std::string(k)] = w;
            }
            j["vars"].push_back(std::move(x));
        }
    }
    if (!r.body_fields.empty()) {
        j["body_fields"] = nlohmann::json::array();
        for (const auto& f : r.body_fields) {
            nlohmann::json x{{"name", f.name}, {"from", f.from}};
            if (!f.type.empty()) x["type"] = f.type;
            if (!f.truth.empty()) x["truth"] = f.truth;
            if (f.required) x["required"] = true;
            j["body_fields"].push_back(std::move(x));
        }
    }
    if (!r.body_arrays.empty()) {
        j["body_arrays"] = nlohmann::json::array();
        for (const auto& a : r.body_arrays) j["body_arrays"].push_back({{"name", a.name}, {"from", a.from}, {"split", a.split}});
    }
    if (!r.body_pairs.empty()) {
        j["body_pairs"] = nlohmann::json::array();
        for (const auto& p : r.body_pairs)
            j["body_pairs"].push_back({{"name", p.name}, {"from", p.from}, {"item_sep", std::string(1, p.item_sep)}, {"kv_sep", std::string(1, p.kv_sep)}});
    }
    if (!r.steps.empty()) {
        j["steps"] = nlohmann::json::array();
        for (const auto& t : r.steps) {
            nlohmann::json x{{"name", t.name}, {"method", t.method}};
            if (!t.path.empty()) x["path"] = t.path;
            if (!t.query.empty()) x["query"] = t.query;
            if (!t.body.empty()) x["body"] = t.body;
            if (!t.content_type.empty()) x["content_type"] = t.content_type;
            if (!t.url_from.empty()) x["url_from"] = t.url_from;
            if (!t.url_cut.empty()) x["url_cut"] = t.url_cut;
            if (!t.headers_from.empty()) x["headers_from"] = t.headers_from;
            x["authed"] = t.authed;
            x["headers"] = nlohmann::json::array();
            for (const auto& h : t.headers) x["headers"].push_back({{"name", h.name}, {"value", h.value}});
            j["steps"].push_back(std::move(x));
        }
    }
    if (!r.uploaded_url_pointer.empty()) j["uploaded_url_pointer"] = r.uploaded_url_pointer;
    if (!r.stamp.empty()) j["stamp"] = r.stamp;
    if (r.page_size > 0) j["page_size"] = r.page_size;
    return j;
}

// The platform as one JSON document (`platforms show`): the facts, the
// declarations, then the rows.
inline nlohmann::json to_json(const File& f, std::string_view source) {
    const auto&     d = f.desc();
    nlohmann::json j;
    j["schema"]      = schema_name;
    j["source"]      = source;
    j["id"]          = d.id;
    j["api_base"]    = d.api_base;
    j["api_path"]    = d.api_path;
    j["auth_header"] = d.caps.auth_header;
    j["header_auth"] = d.caps.header_auth;
    j["web_host"]    = d.web_host;
    j["permissions_header"] = d.permissions_header;
    j["hosts"]       = f.hosts();
    j["caps"]        = nlohmann::json::array();
    if (d.caps.create_repo) j["caps"].push_back("repo.create");
    if (d.caps.delete_repo) j["caps"].push_back("repo.delete");
    if (d.caps.release_delete) j["caps"].push_back("release.delete");
    if (d.caps.immutable_release) j["caps"].push_back("immutable_release");
    if (d.caps.asset_sha256_remote) j["caps"].push_back("asset_sha256_remote");
    j["rate_limit"] = {{"remaining", d.rate_limit.remaining_header}, {"reset", d.rate_limit.reset_header}, {"limit", d.rate_limit.limit_header},
                       {"rps", d.rate_limit.default_rps},          {"burst", d.rate_limit.burst}};
    j["paging"]      = {{"next", d.paging.next_header}, {"total", d.paging.total_header}, {"page", d.paging.page_header}};
    j["support"] = nlohmann::json::array();
    for (const auto& x : f.support()) j["support"].push_back({{"verb", bp::to_string(x.op)}, {"state", name(x.state)}, {"reason", x.reason}});
    j["rows"] = nlohmann::json::array();
    for (const auto& r : f.rows()) j["rows"].push_back(row_json(r));
    return j;
}

// What one load found: <home>/platforms/*.toml, then the explicit
// `--platform-file`s. A file that does not read and validate is not registered;
// it is remembered with its problems, so `platforms` can say why and a command
// naming its id can point at the file. Nothing else on disk is ever read: not
// the working directory, not a repository (design §8.4).
struct Loaded {
    std::vector<std::string> ids;          // registered, in load order
    std::vector<std::string> paths;        // where each came from
    std::vector<std::string> refused;      // one entry per refused file: "<path>: <problem>; <problem>"
    std::vector<std::string> refused_ids;  // the id each refused file declared ("" when it declared none)

    std::string source_of(std::string_view id) const {
        for (std::size_t i = 0; i < ids.size(); ++i)
            if (ids[i] == id) return "file:" + paths[i];
        return "built-in";
    }
    // Why a refused file that declared `id` was not loaded, as a remedy's
    // tail: "; a platform file declaring it was refused: <problems> (gitany
    // platforms lists every file)"; "" when no file did.
    std::string refusal_of(std::string_view id) const {
        for (std::size_t i = 0; i < refused_ids.size(); ++i)
            if (refused_ids[i] == id)
                return "; a platform file declaring it was refused: " + refused[i] + " (gitany platforms lists every file)";
        return {};
    }
};

// A text checked as a platform file, nothing registered: every problem of it
// in the grammar's words (empty when it would load), the id it declared (""
// when it declared none or did not parse) and the file itself, for the loader.
struct Checked {
    std::vector<std::string>    problems;
    std::string                 id;
    std::shared_ptr<const File> file;
};
inline Checked check_text(std::string_view text, std::string_view source, bool every_op = true) {
    Checked out;
    out.file     = File::read(text, source);
    for (auto& p : out.file->validate(every_op)) out.problems.push_back(std::move(p)); // validate() begins with the parse's own problems
    out.id = std::string(out.file->desc().id);
    if (!out.id.empty() && bp::find(out.id))
        out.problems.push_back(std::format("{}: '{}' is already a platform: a file cannot override it", source, out.id));
    return out;
}

namespace detail {
inline Loaded& loaded() {
    static Loaded l;
    return l;
}
inline bool& load_done() {
    static bool done = false;
    return done;
}
// one file's text read through: checked, remembered or registered
inline void accept(const fs::path& path, std::string_view text, bool named_by_id, Loaded& l) {
    auto       checked = check_text(text, path.string(), false); // the loader: an op a newer release added reads as undeclared
    const auto id      = checked.id;
    if (named_by_id && !id.empty() && path.stem() != id)
        checked.problems.push_back(std::format("{}: id '{}' is not the file's name ({}.toml)", path.string(), id, id));
    if (!checked.problems.empty()) {
        std::string joined;
        for (const auto& p : checked.problems) joined += (joined.empty() ? "" : "; ") + p;
        l.refused.push_back(std::move(joined));
        l.refused_ids.push_back(id);
        return;
    }
    const auto& file = checked.file;
    std::shared_ptr<const bp::BackendDesc> desc(file, &file->desc()); // aliasing: the registry's desc names the file's strings
    bp::register_extension({desc, [file](std::string_view base) { return std::make_unique<FileBackend>(file, std::string(base)); }});
    l.ids.push_back(id);
    l.paths.push_back(path.string());
}
inline std::optional<std::string> read_text(const fs::path& path, std::string& problem) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        problem = std::format("{} cannot be read", path.string());
        return std::nullopt;
    }
    std::ostringstream bytes;
    bytes << in.rdbuf();
    return bytes.str();
}
} // namespace detail

// Reads every platform file once per process and registers the valid ones
// (design §4.5). The home's files are private (0600) and named `<id>.toml`; an
// explicit file is read as given, for tests and CI. Later calls return what
// the first found.
inline const Loaded& load(const config::Env& env, std::span<const std::string> explicit_files = {}) {
    Loaded& l = detail::loaded();
    if (detail::load_done()) return l;
    detail::load_done() = true;
    if (const auto dir = config::platforms_dir(env)) {
        std::error_code          ec;
        std::vector<fs::path>    files;
        for (const auto& e : fs::directory_iterator(*dir, ec)) {
            std::error_code why;
            if (e.path().extension() != ".toml") continue;
            // A link is read wherever it points, and the 0600 rule is of the
            // file gitany reads by name: a platform file is a file of its own
            //.
            if (e.is_symlink(why)) {
                l.refused.push_back(std::format("{} is a symbolic link: a platform file is a file of its own", e.path().string()));
                l.refused_ids.push_back(e.path().stem().string());
                continue;
            }
            if (e.is_regular_file(why)) files.push_back(e.path());
        }
        std::ranges::sort(files);
        for (const auto& f : files) {
            std::string problem;
            auto        text = config::read_private_file(f, "platform file", problem);
            if (!text) {
                if (!problem.empty()) l.refused.push_back(problem), l.refused_ids.push_back(f.stem().string());
                continue;
            }
            detail::accept(f, *text, true, l);
        }
    }
    for (const auto& f : explicit_files) {
        std::string problem;
        auto        text = detail::read_text(f, problem);
        if (!text) {
            l.refused.push_back(problem);
            l.refused_ids.push_back(fs::path(f).stem().string());
            continue;
        }
        detail::accept(f, *text, false, l);
    }
    return l;
}
// What the load found (empty before one).
inline const Loaded& loaded() { return detail::loaded(); }
// For tests: forget what was loaded.
inline void unload() {
    bp::clear_extensions();
    detail::loaded() = Loaded{};
    detail::load_done() = false;
}

// `platforms validate`: a file read and checked, nothing registered.
inline Checked check(const fs::path& path) {
    std::string problem;
    auto        text = detail::read_text(path, problem);
    if (!text) return {{problem}, {}};
    return check_text(*text, path.string());
}

// `platforms add`: a file checked, then installed as <home>/platforms/<id>.toml
// with mode 0600. Refused when it would not load, or when that id is taken.
inline bp::Result<fs::path> install(const config::Env& env, const fs::path& from) {
    std::string problem;
    auto        text = detail::read_text(from, problem);
    if (!text) return std::unexpected(bp::Error{bp::ErrCode::Config, problem, ""});
    // The text that was checked is the text that is written: read once, not
    // once to check and again to install.
    const auto checked = check_text(*text, from.string());
    if (!checked.problems.empty()) {
        std::string joined;
        for (const auto& p : checked.problems) joined += (joined.empty() ? "" : "; ") + p;
        return std::unexpected(bp::Error{bp::ErrCode::Config, joined, "gitany platforms validate <file> lists each rule"});
    }
    const auto home = config::home_dir(env);
    if (!home) return std::unexpected(bp::Error{bp::ErrCode::Config, "no home for platform files", "set GITANY_HOME, or HOME"});
    const auto& id   = checked.id;
    const auto  to   = *home / "platforms" / (id + ".toml");
    std::error_code ec;
    if (fs::exists(to, ec))
        return std::unexpected(bp::Error{bp::ErrCode::Usage, std::format("{} is already installed", to.string()), "gitany platforms remove " + id + " first"});
    if (!config::write_private_file(to, *text, problem))
        return std::unexpected(bp::Error{bp::ErrCode::Config, problem, ""});
    return to;
}

// `platforms remove`: <home>/platforms/<id>.toml. A built-in has no file.
inline bp::Result<std::monostate> remove(const config::Env& env, std::string_view id) {
    // The id is made a path, so it is checked as one first: `../config`
    // reached the config file and --yes removed it.
    if (!valid_id(id))
        return std::unexpected(bp::Error{bp::ErrCode::Usage, std::format("'{}' is not a platform id ([a-z0-9][a-z0-9_-]*)", id),
                                         "gitany platforms lists the files and the built-ins"});
    const auto home = config::home_dir(env);
    const auto path = home ? *home / "platforms" / (std::string(id) + ".toml") : fs::path{};
    std::error_code ec;
    if (!home || !fs::is_regular_file(path, ec))
        return std::unexpected(bp::Error{bp::ErrCode::Usage, std::format("no platform file '{}' is installed", id), "gitany platforms lists the files and the built-ins"});
    if (!fs::remove(path, ec)) return std::unexpected(bp::Error{bp::ErrCode::Config, std::format("{} was not removed", path.string()), ""});
    return std::monostate{};
}

} // namespace gitany::platform
