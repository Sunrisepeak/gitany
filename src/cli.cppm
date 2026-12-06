// gitany.cli — the command tree, generated from the catalog (gitany.schema), the
// precedence synthesis (flag > env > config, design §3.2) and the ONE place a
// result becomes text: the envelope (gitany.output) for --output-format json,
// records for ndjson, lines rendered from the same data for humans.
//
// Streams (design §5.3): stdout carries the document or the records and
// nothing else; stderr carries diagnostics — `gitany: …` lines, or ndjson
// events with --log-format ndjson. Every byte of human text passes the
// sanitizer boundary (gitany.sanitize, fail-closed); the envelope sanitizes per
// field so one bad field never breaks the document.
//
// Exit codes are the contract (design §5.2): 0 ok, 1 internal, 2 usage/config,
// 3 auth, 4 rate limit, 5 remote, 6 verify, 7 not found, 8 conflict.

export module gitany.cli;

import std;
import mcpplibs.cmdline;
import mcpplibs.os.env;
import mcpplibs.os.error;
import mcpplibs.os.fs;
import mcpplibs.os.platform;
import mcpplibs.os.terminal;
import nlohmann.json;
import gitany.agent_skills;
import gitany.auth;
import gitany.backend;
import gitany.config;
import gitany.core;
import gitany.net;
import gitany.output;
import gitany.platform;
import gitany.sanitize;
import gitany.history;
import gitany.vault;
import gitany.schema;
import gitany.target;
import gitany.pool;
import gitany.query;
namespace os = mcpplibs::os;

namespace cl = mcpplibs::cmdline;

export namespace gitany::cli {

// The one copy of the version beside mcpp.toml's: tests/e2e/cli.cpp holds the
// two together (the program states what the manifest declares).
inline constexpr std::string_view version = "2026.12.6.3";

// --- the invocation ----------------------------------------------------------------------

struct Invocation {
    output::Format format = output::Format::human;
    bool           pretty = true;  // json: indent on a terminal unless --compact
    bool           compact  = false;
    bool           verbose  = false;
    bool           quiet    = false;
    bool           log_ndjson = false;
    std::string    time_format = "relative";
    bool           color    = true;
    bool           debug_tokens = false;
    bool           ci       = false;
    bool           silent   = false; // api --silent: nothing printed, the exit code is the answer
    bool           include  = false; // api --include: the status line and the headers before the body
    bool           raw_answer = false; // a byte stream was the answer (run logs, auth token): no envelope follows it
    long           deadline_s = 0;     // the whole command's bound, seconds; 0 = none (design §7.4)
    bool           deadline_stated = false; // --timeout, GITANY_TIMEOUT or the config named one, 0 included
    std::filesystem::path home; // the tool's directory (GITANY_HOME / ~/.gitany), for what is kept
    std::vector<std::string> secrets;

    std::string          run = history::new_run_id();
    output::Meta         meta;
    std::string          shape = "none";   // the command's output shape (catalog)
    std::string          resource;          // the resource a list/get answers ("" for special shapes)
    nlohmann::json       data;              // the command's data, projected
    bool                 has_data = false;
    std::optional<output::ErrorOut> error;
    int                  exit_code = 0;
    std::string          human_override;    // a human line a flow wrote itself
    bool                 human_rendered = false; // a flow wrote the human lines itself
    bool                 fields_given = false;   // --fields named the columns
    std::optional<query::Program> jq;        // --jq, compiled once; the envelope (or each record) is its input

    std::vector<std::string> out_lines;     // stdout: human lines or raw bytes
    std::vector<std::string> err_lines;     // stderr: diagnostics
    std::vector<std::string> records;       // stdout: ndjson records already written (items, steps)
    std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
};

void err(Invocation& inv, std::string_view text);

// Text through the boundary (AGENTS.md, security invariant 2): masked by value, scrubbed, and a
// credential-shaped residue left after that is quarantined under
// <home>/quarantine/ (a private file) and said so, never printed;
// --debug-tokens releases it, never in CI. Every byte of human output passes
// here, stdout lines, stderr lines and the confirmation prompt alike (review
// m2). With no home there is nowhere to keep a quarantined text: it is refused
// and said so, not kept under the working directory.
std::string sink_line(Invocation& inv, std::string_view raw) {
    auto s = sanitize::safe_output(sanitize::mask(raw, inv.secrets));
    if (!s.quarantined) return s.text;
    namespace fs = std::filesystem;
    std::error_code ec;
    std::string    kept;
    // under the tool's directory, never the working one (design §6.2)
    if (!inv.home.empty()) {
        const fs::path dir = inv.home / "quarantine";
        fs::create_directories(dir, ec);
        if (config::private_mode_applies()) fs::permissions(dir, fs::perms::owner_all, fs::perm_options::replace, ec);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        const fs::path file = dir / std::format("{}.txt", ms);
        std::string problem;
        if (config::write_private_file(file, s.quarantine, problem)) kept = file.string();
    }
    if (inv.debug_tokens && !inv.ci) return s.quarantine;
    // The note is fixed text and a path; it is written as it is, so a
    // quarantined note cannot quarantine itself.
    const auto note = std::format("quarantined: credential-shaped text refused{}", kept.empty() ? " (not kept: no home for it)" : "; kept in " + kept);
    if (inv.log_ndjson) inv.err_lines.push_back(output::event("diagnostic", {{"message", note}}, {}).dump());
    else inv.err_lines.push_back(std::format("gitany: {}", note));
    return "<quarantined: credential-shaped text refused>";
}

// A diagnostic on stderr: `gitany: <text>`, through the boundary like every
// other byte (a diagnostic that echoes argv is where a pasted token surfaces).
void err(Invocation& inv, std::string_view text) {
    const auto line = sink_line(inv, text);
    if (inv.log_ndjson) inv.err_lines.push_back(output::event("diagnostic", {{"message", line}}, {}).dump());
    else inv.err_lines.push_back(std::format("gitany: {}", line));
}

// An event (design §5.3): stderr, only when asked (-v or --log-format ndjson).
void event(Invocation& inv, std::string_view name, const nlohmann::json& fields) {
    if (!inv.verbose && !inv.log_ndjson) return;
    auto e = output::event(name, fields, inv.secrets);
    if (inv.log_ndjson) inv.err_lines.push_back(e.dump());
    else {
        std::string text;
        for (auto it = e.begin(); it != e.end(); ++it)
            if (it.key() != "event")
                text += std::format(" {}={}", it.key(), it.value().is_string() ? it.value().get<std::string>() : it.value().dump());
        err(inv, std::format("{}{}", name, text));
    }
}

void warn(Invocation& inv, std::string_view text) {
    if (!inv.quiet) err(inv, text);
}

// One failure, one report (design §5.2): the class, the exit, the message and the
// remedy; the envelope carries it, a human reads it on stderr.
void report(Invocation& inv, const backend::Error& e) {
    if (inv.error) return; // the first failure is the one explained
    const int exit = core::exit_code(e);
    inv.error     = output::error_out(e, exit);
    inv.exit_code = exit;
    if (inv.format == output::Format::human) {
        err(inv, e.message);
        if (!e.remedy.empty()) err(inv, std::format("remedy: {}", e.remedy));
    } else {
        err(inv, e.message);
    }
}

// The result: its shape, its resource, its data.
void set_data(Invocation& inv, std::string_view shape, nlohmann::json data) {
    inv.shape    = std::string(shape);
    inv.resource = std::string(schema::shape_resource(shape));
    inv.data     = std::move(data);
    inv.has_data = true;
}

// One operation's history record (design §9.2): opened where the command starts,
// written where it ends — whatever the exit code, whatever the error.
struct Scoped {
    history::Entry e;
    history::Log&  log;
    Invocation&    inv;
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();

    Scoped(history::Log& l, Invocation& i, std::string_view op) : log(l), inv(i) {
        e.ts      = history::now_iso();
        e.run     = i.run;
        e.op      = std::string(op);
        e.version = std::string(version);
        if (i.meta.command.empty()) i.meta.command = std::string(op);
    }
    ~Scoped() {
        e.exit        = inv.exit_code;
        e.ok          = inv.exit_code == 0;
        e.duration_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        e.backend     = inv.meta.backend;
        e.account     = inv.meta.account;
        e.dry_run     = inv.meta.dry_run;
        if (inv.meta.target.is_object()) {
            e.target.owner = inv.meta.target.value("owner", "");
            e.target.repo  = inv.meta.target.value("repo", "");
            e.target.tag   = inv.meta.target.value("tag", "");
        }
        if (inv.error) {
            e.has_error    = true;
            e.error_code   = inv.error->kind;
            e.error_message = inv.error->error.message;
            e.error_remedy  = inv.error->error.remedy;
        }
        log.append(e, inv.secrets);
    }
};

// --- the context every command runs in ------------------------------------------------------

struct Context {
    config::Env                    env;
    std::string                    config_text;
    bool                           have_config = false;
    net::Transport&                transport;
    history::Log&                  log;
    config::Settings               settings;
    std::vector<config::HostRule>  hosts;
    std::vector<config::Pool>      pools;
    std::vector<config::Account>  accounts;
    std::vector<config::Alias>   aliases;
    // The system's keyring (gitany#26), through the seam a unit test replaces.
    vault::Keyring                 keyring = vault::system_keyring();
};

// GITANY_KEYRING=off: the user's word that gitany keeps no token in the keyring
// (gitany#26). It governs where a token is written; an account that already
// names a keyring entry is still read from it.
bool keyring_off(const Context& ctx) {
    const auto it = ctx.env.find("GITANY_KEYRING");
    return it != ctx.env.end() && it->second == "off";
}

// The platforms gitany knows, as a remedy names them: the built-ins, then the files.
std::string platform_ids() {
    std::string out;
    for (const auto& d : backend::registry()) out += (out.empty() ? "" : ", ") + std::string(d.id);
    return "platforms are: " + out;
}
// Why a platform file that declared `id` was not loaded; "" when none did.
std::string refusal_hint(std::string_view id) {
    const auto why = gitany::platform::loaded().refusal_of(id);
    return why;
}
backend::Error unknown_platform(std::string_view id, std::string_view what) {
    return {backend::ErrCode::Usage, std::format("unknown platform '{}'", id), platform_ids() + refusal_hint(id) + (what.empty() ? "" : "; " + std::string(what))};
}

// A resolved account on a resolved platform: what every flow receives.
struct Resolved {
    const backend::BackendDesc*    desc = nullptr;
    auth::ResolvedToken            token;
    target::Target                 tgt;
    std::unique_ptr<backend::Backend> backend_;
    const backend::Backend& b() const { return *backend_; }
};

// The platform and host a command acts on: --platform, else the target's.
struct Scope {
    std::string backend;
    std::string host; // the site host, "" = any
};

// The manifest: JSON lines or a JSON array of {file, sha256|xxh64}.
std::vector<core::ManifestEntry> read_manifest(const std::string& path, backend::Error& error) {
    auto text = core::read_file(path);
    if (!text) {
        error = text.error();
        return {};
    }
    std::vector<core::ManifestEntry> out;
    const auto                       add = [&](const nlohmann::json& j) {
        const auto f = backend::jstr(j, "file"), h = backend::jstr(j, "sha256"), x = backend::jstr(j, "xxh64");
        if (!f.empty() && (!h.empty() || !x.empty())) out.push_back({f, h, x});
    };
    const auto whole = backend::parse_json(*text);
    if (whole.is_array())
        for (const auto& e : whole) add(e);
    else {
        std::istringstream lines(*text);
        std::string        row;
        while (std::getline(lines, row))
            if (const auto j = backend::parse_json(row); !j.is_discarded()) add(j);
    }
    if (out.empty()) error = {backend::ErrCode::Usage, std::format("{} names no {{file, sha256|xxh64}} entry", path), "pass a manifest with one entry per line"};
    return out;
}

// The rehearsal of a verb that downloads (verify, download): the request that
// lists the release's assets — each file is found there by name — then one
// credential-free GET per file. The asset's url is the platform's to state, so
// it is said in place; nothing is asked (--dry-run sends nothing).
backend::Result<nlohmann::json> asset_plan(const Resolved& res, const target::Target& tgt, std::string_view tag,
                                           std::span<const core::ManifestEntry> files) {
    backend::Vars vars{{"owner", tgt.owner}, {"repo", tgt.repo}, {"tag", std::string(tag)}, {"limit", "100"}, {"page", "1"}};
    auto          listed = core::plan(res.b(), backend::Op::assets_list, vars);
    if (!listed) return std::unexpected(listed.error());
    auto reqs = core::dry_run_data({*listed}, res.token);
    for (const auto& f : files)
        reqs.push_back({{"method", "GET"}, {"url", std::format("<the download url of {}>", f.file)}, {"header_names", nlohmann::json::array()}, {"body_bytes", 0}});
    return reqs;
}

// `--fields` for a shape: the selection, or the listing (the listing IS the
// answer: the caller sees `has_data` and stops).
backend::Result<std::vector<std::string>> select_fields(Invocation& inv, const cl::ParsedArgs& p) {
    std::vector<std::string> requested;
    if (auto v = p.option("fields"))
        for (const auto& value : v->get().values)          // `--fields a,b`: one option, the names comma-separated
            for (const auto part : std::views::split(value, ',')) {
                std::string name(part.begin(), part.end());
                if (!name.empty()) requested.push_back(std::move(name));
            }
    if (requested.size() == 1 && requested[0] == "list") {
        nlohmann::json rows = nlohmann::json::array();
        for (const auto& f : output::fields_of(inv.resource))
            rows.push_back({{"name", f.name}, {"type", f.type}, {"class", f.cls == output::Class::base ? "base" : "expand"}, {"doc", f.doc}});
        set_data(inv, "raw", {{"resource", inv.resource}, {"fields", std::move(rows)}});
        if (inv.format == output::Format::human) {
            std::vector<std::vector<std::string>> table_rows;
            for (const auto& f : output::fields_of(inv.resource))
                table_rows.push_back({std::string(f.name), std::string(f.type), f.cls == output::Class::base ? "base" : "expand", std::string(f.doc)});
            for (auto& line : output::table(std::array<std::string, 4>{"name", "type", "class", "doc"}, table_rows, output::stdout_is_tty()))
                inv.out_lines.push_back(sink_line(inv, line));
            inv.human_rendered = true;
        }
        return std::unexpected(backend::Error{backend::ErrCode::Internal, "", ""});
    }
    return output::select_fields(inv.resource, requested);
}

// --- targets and accounts (design §3.3, §6.1) ---------------------------------------------

target::Options target_options(const Context& ctx, const cl::ParsedArgs& p) {
    target::Options o;
    if (auto b = p.value("platform")) o.backend_override = *b;
    for (const auto& h : ctx.hosts) o.hosts.push_back(target::HostRule{h.host, h.backend, h.api_path});
    for (const auto& a : ctx.accounts) {
        const auto* desc = backend::find(a.backend);
        o.account_hosts.emplace_back(a.backend, desc ? auth::effective_host(*desc, a) : a.host);
        if (a.is_default && o.default_backend.empty()) o.default_backend = a.backend;
    }
    return o;
}

// Where the command acts: -R > GITANY_REPO > the checkout's default/remote.
backend::Result<target::Target> resolve_target(Invocation& inv, const Context& ctx, const cl::ParsedArgs& p, bool needed) {
    std::vector<std::string> given;
    if (auto v = p.option("repo")) given = v->get().values;
    if (given.empty())
        if (auto e = ctx.env.find("GITANY_REPO"); e != ctx.env.end() && !e->second.empty()) given.push_back(e->second);
    const auto opts = target_options(ctx, p);
    if (given.empty()) {
        auto t = target::from_cwd(opts);
        if (!t) {
            if (!needed) {
                // no repository: the platform is --platform's, else whichever
                // the default account is of (`repo list`, `repo create`)
                target::Target bare;
                bare.backend = opts.backend_override;
                if (!bare.backend.empty()) {
                    const auto* d = backend::find(bare.backend);
                    if (!d) return std::unexpected(unknown_platform(bare.backend, ""));
                    bare.host     = ""; // any host of the platform: the account's names the API
                    bare.api_base = std::string(d->api_base);
                }
                return bare;
            }
            return std::unexpected(t.error());
        }
        return *t;
    }
    return target::resolve(given.front(), opts);
}

// The account for a scope (design §6.1) and its header. The scope's host is
// the target's spelling of it: "" for a platform's own host, an override for
// a self-managed instance; an account matches when its host matches that.
backend::Result<Resolved> resolve_anonymous(Invocation& inv, const Scope& scope, const target::Target* tgt);

backend::Result<Resolved> resolve_account(Invocation& inv, Context& ctx, const Scope& scope, std::string_view name,
                                          const cl::ParsedArgs& p, const target::Target* tgt) {
    if (p.is_flag_set("anonymous")) return resolve_anonymous(inv, scope, tgt);
    auto acc = auth::pick(ctx.accounts, name, scope.backend, scope.host);
    if (!acc) return std::unexpected(acc.error());
    const auto* desc = backend::find((*acc)->backend);
    if (!desc) return std::unexpected(backend::Error{backend::ErrCode::Config, std::format("unknown platform '{}'", (*acc)->backend),
                                                     platform_ids() + refusal_hint((*acc)->backend) + " (see `gitany platforms`)"});
    auto tok = auth::resolve_header(
        *desc, **acc,
        [&ctx, process = auth::process_env()](std::string_view k) -> std::optional<std::string> {
                if (auto it = ctx.env.find(k); it != ctx.env.end() && !it->second.empty()) return it->second;
                return process(k); // a token-env names any variable of the process
            },
        p.is_flag_set("allow-query-auth") && !inv.ci, ctx.keyring); // CI is the variable or --ci
    if (!tok) return std::unexpected(tok.error());
    // the host's own roots win over GITANY_CA_FILE for a self-managed instance (design §8.5)
    for (const auto& h : ctx.hosts)
        if (h.host == (*acc)->host && !h.ca_file.empty()) tok->ca_file = h.ca_file;
    Resolved r;
    r.desc   = desc;
    r.token  = std::move(*tok);
    // The account's host names the API ("" = the platform's own): a target that
    // named no host is served through the account's, which is how the loopback
    // fake and a self-managed instance work.
    r.tgt.backend  = desc->id;
    r.tgt.host     = (*acc)->host;
    r.tgt.api_base = auth::api_base(*desc, (*acc)->host);
    if (tgt) {
        r.tgt.owner = tgt->owner;
        r.tgt.repo  = tgt->repo;
    }
    r.backend_ = backend::make(desc->id, (*acc)->host);
    if (r.token.degraded) {
        inv.meta.degradations.push_back(r.token.degradation);
        warn(inv, r.token.degradation);
    }
    inv.secrets.push_back(r.token.secret);
    inv.meta.backend = desc->id;
    inv.meta.account = (*acc)->name;
    inv.meta.host    = r.tgt.host.empty() ? std::string(desc->web_host) : r.tgt.host;
    return r;
}

// --anonymous (gitany#21, U2): the platform's own API with no credential, said
// as a degradation with the unauthenticated limit the platform states.
backend::Result<Resolved> resolve_anonymous(Invocation& inv, const Scope& scope, const target::Target* tgt) {
    const auto* desc = backend::find(scope.backend.empty() ? std::string_view{"github"} : std::string_view{scope.backend});
    if (!desc) return std::unexpected(unknown_platform(scope.backend, ""));
    Resolved r;
    r.desc            = desc;
    r.token.anonymous = true;
    r.token.backend   = desc->id;
    r.token.account   = "anonymous";
    if (tgt) r.tgt = *tgt;
    r.tgt.backend  = desc->id;
    r.tgt.api_base = auth::api_base(*desc, scope.host);
    r.backend_     = backend::make(desc->id, scope.host);
    const auto note = std::format("anonymous: no credential is sent; {}'s limit for an unauthenticated client applies{}", desc->id,
                                  desc->id == std::string_view{"github"} ? " (60 requests an hour per address)" : "");
    inv.meta.degradations.push_back(note);
    warn(inv, note);
    inv.meta.backend = desc->id;
    inv.meta.account = "anonymous";
    inv.meta.host    = std::string(desc->web_host);
    return r;
}

// --dry-run without an account: the platform's own API, header names only.
backend::Result<Resolved> resolve_without_account(Invocation& inv, const target::Target& tgt, std::string_view backend_id) {
    const auto* desc = backend::find(backend_id);
    if (!desc)
        return std::unexpected(backend::Error{backend::ErrCode::Config,
                                               "no account configured, and no platform named",
                                               "pass -R host/owner/repo or --platform to say which platform's requests to show"});
    Resolved r;
    r.desc             = desc;
    const std::string form(desc->caps.auth_header);
    r.token.header_name = form.substr(0, form.find(':'));
    r.token.backend     = desc->id;
    r.token.permissions_header = std::string(desc->permissions_header);
    r.tgt               = tgt;
    r.tgt.backend       = desc->id;
    r.tgt.host.clear(); // the platform's own API: no account names another
    r.tgt.api_base      = auth::api_base(*desc, "");
    r.backend_          = backend::make(desc->id, "");
    inv.meta.backend    = desc->id;
    inv.meta.host       = desc->web_host;
    return r;
}

// Destructive verbs: --yes off a terminal; a one-line confirmation on one. The
// prompt names argv (a tag, an account), so it crosses the boundary too.
bool confirm(Invocation& inv, const cl::ParsedArgs& p, std::string_view what) {
    if (p.is_flag_set("yes")) return true;
    if (!output::stdin_is_tty() || inv.format != output::Format::human) {
        report(inv, backend::Error{backend::ErrCode::Usage, std::format("{} is destructive and stdin is not a terminal", what),
                                   "pass --yes (what --dry-run shows is what --yes does)"});
        return false;
    }
    std::print(std::cerr, "gitany: {}? [y/N] ", sink_line(inv, what));
    std::string answer;
    if (!std::getline(std::cin, answer) || (answer != "y" && answer != "yes")) {
        report(inv, backend::Error{backend::ErrCode::Usage, "not confirmed", "pass --yes to skip the question"});
        return false;
    }
    return true;
}

// A --body-file's content (or stdin with -).
backend::Result<std::string> body_file(Invocation& inv, const cl::ParsedArgs& p) {
    const auto path = p.value("body-file").value_or("");
    if (path.empty()) return std::string();
    if (path == "-") {
        std::ostringstream all;
        all << std::cin.rdbuf();
        return all.str();
    }
    return core::read_file(path);
}

// --- the generic verbs ------------------------------------------------------------------------

backend::Vars vars_for(const schema::Noun& noun, const schema::Verb& verb, const Resolved& r, const cl::ParsedArgs& p,
                       const std::vector<std::string>& positionals, const std::string& body) {
    backend::Vars v{{"owner", r.tgt.owner}, {"repo", r.tgt.repo}};
    const auto    put = [&](std::string_view key, std::string_view value) {
        if (!value.empty()) v[std::string(key)] = std::string(value);
    };
    const std::string n(noun.name);
    const std::string first = positionals.empty() ? std::string() : positionals[0];
    if (n == "tag" || n == "branch") {
        put("name", first);
        put("tag", first);
    } else if (n == "commit") {
        put("sha", first);
        put("ref", first.empty() ? p.value("ref").value_or("") : first); // commit get: the positional; commit list: --ref
        put("base", p.value("base").value_or(""));
        put("head", p.value("head").value_or(""));
    } else if (n == "release") {
        put("tag", first);
        // a release's name is its title; a create with no --name is named after its tag (what
        // every platform does with it), an edit with no --name leaves the name alone
        put("title", p.value("name").value_or(verb.name == "create" ? first : ""));
    } else if (n == "asset") {
        put("tag", p.value("tag").value_or(""));
        put("file", first);
    } else if (n == "pr" || n == "issue") {
        put("number", first);
        put("head", p.value("head").value_or(""));
        put("base", p.value("base").value_or(""));
        put("labels", p.value("labels").value_or(""));
        put("label", p.value("label").value_or("")); // issue list's filter, where the platform takes it
    } else if (n == "repo") {
        put("name", p.value("name").value_or(first)); // update's --name; create's positional
        // the rows read --org as `owner`: an organization's repositories, or the create in it;
        // a create without --org is the account's own namespace, which no owner names
        if (const auto o = p.value("org"); o && !o->empty()) v["owner"] = v["org"] = *o;
        else if (verb.name == "create") v["owner"].clear();
        put("visibility", p.value("visibility").value_or(""));
    } else if (n == "label") {
        put("name", first);
        put("color", p.value("color").value_or(""));
    } else if (n == "member") {
        // gitany#33: the person (add | get | remove) or the invitation (cancel-invitation); the
        // scope is --team org/slug, --org org, else the repository. The rows read the organization
        // as `owner`, and choose by `team` and `org`.
        if (verb.name == "cancel-invitation") put("id", first);
        else put("user", first);
        if (const auto tm = p.value("team"); tm && !tm->empty()) {
            const auto slash = tm->find('/');
            v["owner"] = tm->substr(0, slash);
            v["team"]  = slash == std::string::npos ? std::string() : tm->substr(slash + 1);
        } else if (const auto o = p.value("org"); o && !o->empty()) v["owner"] = v["org"] = *o;
        put("role", p.value("role").value_or(""));
        put("native_role", p.value("native-role").value_or(""));
    } else if (n == "search") {
        put("query", first);
    } else if (n == "run" || n == "workflow") {
        put("id", first);
        put("workflow", p.value("workflow").value_or("")); // run list's filters, where the platform takes them
        put("branch", p.value("branch").value_or(""));
        put("sha", p.value("sha").value_or(""));
        put("event", p.value("event").value_or(""));
        v["failed"] = p.is_flag_set("failed") ? "true" : ""; // run retry --failed: the jobs that did not pass
    }
    if (n != "commit") put("ref", p.value("ref").value_or(""));
    if (n == "pr" || n == "issue") put("state", p.value("state").value_or("open"));
    if (n != "release") put("title", p.value("title").value_or(""));
    put("description", p.value("description").value_or(""));
    v["body"] = body.empty() ? p.value("body").value_or("") : body; // an issue without a body is an issue with an empty one
    put("draft", p.value("draft").value_or(""));
    put("prerelease", p.value("prerelease").value_or(""));
    put("method", p.value("method").value_or(""));
    put("subject", p.value("subject").value_or(""));
    put("latest", p.value("latest").value_or(""));
    put("target", p.value("target").value_or(""));
    put("expect_head", p.value("expect-head").value_or(""));
    if (p.is_flag_set("admin")) v["admin"] = "true"; // pr merge: let the platform decide a `blocked` or `behind` verdict
    if (n == "workflow" && positionals.size() > 1) { // `workflow start <id> key=value…`: the inputs, one per line
        std::string inputs;
        for (std::size_t i = 1; i < positionals.size(); ++i) inputs += (i > 1 ? "\n" : "") + positionals[i];
        v["inputs"] = std::move(inputs);
    }
    return v;
}

// The meta a flow's answer states: pagination and the rate limit.
void learn(Invocation& inv, const Resolved& r, const core::OpResult& res, long limit) {
    for (const auto& note : res.degradations) {
        inv.meta.degradations.push_back(note);
        warn(inv, "degraded: " + note);
    }
    if (inv.shape.ends_with("[]") && res.data.is_array())
        inv.meta.pagination = output::Pagination{limit, res.page, res.count, res.has_more};
    const auto rl = net::rate_limit_state(*r.desc, res.last);
    if (rl.remaining || rl.reset_epoch || rl.limit) {
        output::RateLimit out;
        out.limit     = rl.limit;
        out.remaining = rl.remaining;
        if (rl.reset_epoch) out.reset_at = backend::format_epoch(*rl.reset_epoch);
        inv.meta.rate_limit = std::move(out);
    }
    if (res.http) {
        nlohmann::json f;
        f["status"]  = res.http;
        f["account"] = r.token.account;
        f["platform"] = r.token.backend;
        event(inv, "request", f);
    }
}

// Runs one resource verb: target, account, fields, the confirmation, the
// flow, the data.
void run_verb(Invocation& inv, Context& ctx, const schema::Noun& noun, const schema::Verb& verb, const cl::ParsedArgs& p) {
    inv.meta.command = schema::command_name(noun.name, verb.name);
    // A CI run that states no bound gets one, unless the verb moves a file or
    // waits by design: a stalled platform then costs two minutes, not the job.
    if (inv.ci && !inv.deadline_stated && !verb.long_running) net::arm_deadline(std::chrono::seconds{120});
    Scoped           h(ctx.log, inv, inv.meta.command);
    const auto       positionals = p.positionals;
    // a required option, refused before the account and before any request
    for (const auto& o : verb.opts)
        if (o.required && p.value(o.name).value_or("").empty())
            return report(inv, backend::Error{backend::ErrCode::Usage, std::format("required option --{} missing", o.name),
                                              std::format("pass --{} <{}>", o.name, o.value_name)});
    const bool       dry_run     = p.is_flag_set("dry-run");
    inv.meta.dry_run = dry_run;
    inv.shape        = std::string(verb.shape);
    inv.resource     = std::string(schema::shape_resource(verb.shape));

    if (verb.flow == schema::Flow::repo_set_default) {
        if (positionals.empty()) return report(inv, backend::Error{backend::ErrCode::Usage, "required argument 'target' missing", "pass owner/repo"});
        auto file = target::default_target_file(std::filesystem::current_path(), positionals[0]);
        if (!file) return report(inv, file.error());
        if (dry_run) {
            // --dry-run changes nothing on disk (it wrote .git/config); the run's
            // history record is still written — it is the audit of what was asked
            set_data(inv, "action", {{"action", "would set"}, {"key", "gitany.default-repo"}, {"value", positionals[0]}, {"file", file->string()}, {"dry_run", true}});
            inv.human_override = std::format("would write gitany.default-repo={} into {}; --dry-run changed nothing but the history record", positionals[0], file->string());
            return;
        }
        auto done = target::set_default(std::filesystem::current_path(), positionals[0]);
        if (!done) return report(inv, done.error());
        set_data(inv, "none", nullptr);
        inv.human_override = std::format("default repository is now {}", positionals[0]);
        return;
    }

    // the platform and the account
    // a scope option given (member --org, --team: gitany#33) names the target instead of -R; one at a time
    const auto       scope_given = [&](const schema::Opt& o) { return o.scope && !p.value(o.name).value_or("").empty(); };
    if (std::ranges::count_if(verb.opts, scope_given) > 1)
        return report(inv, backend::Error{backend::ErrCode::Usage, "--org and --team each name the target", "pass one of them"});
    const bool       needs_repo = verb.needs_repo && std::ranges::none_of(verb.opts, scope_given);
    if (noun.name == "member")
        if (const auto tm = p.value("team"); tm && !tm->empty() && (tm->find('/') == std::string::npos || tm->front() == '/' || tm->back() == '/'))
            return report(inv, backend::Error{backend::ErrCode::Usage, std::format("--team takes org/slug, not '{}'", *tm), "pass --team <org>/<team-slug>"});
    target::Target   tgt;
    if (auto t = resolve_target(inv, ctx, p, needs_repo); !t) return report(inv, t.error());
    else tgt = std::move(*t);
    Scope scope{tgt.backend, tgt.host};
    auto  r = resolve_account(inv, ctx, scope, p.value("account").value_or(""), p, &tgt);
    if (!r) {
        // --dry-run needs the platform, not the credential: the requests are
        // planned and printed with header names only, so a missing account or
        // token is no obstacle; a wrong one still is.
        const auto code = r.error().code;
        if (!dry_run || (code != backend::ErrCode::Config && code != backend::ErrCode::Auth)) return report(inv, r.error());
        auto d = resolve_without_account(inv, tgt, scope.backend);
        if (!d) return report(inv, d.error());
        r = std::move(d);
    }
    Resolved res = std::move(*r);
    if (!needs_repo) inv.meta.target = nullptr;

    // --fields: a subset, or the listing
    std::vector<std::string> fields;
    if (!inv.resource.empty()) {
        auto f = select_fields(inv, p);
        if (!f) {
            if (inv.has_data) return; // the listing was the answer
            return report(inv, f.error());
        }
        fields = std::move(*f);
        inv.fields_given = p.option("fields").has_value(); // the columns as --fields named them
    }

    // destructive verbs
    if (verb.destructive && !dry_run && !confirm(inv, p, std::format("{} {}{}", noun.name, verb.name, positionals.empty() ? "" : " " + positionals[0]))) return;

    std::string body;
    if (auto b = body_file(inv, p); !b) return report(inv, b.error());
    else body = std::move(*b);
    auto vars = vars_for(noun, verb, res, p, positionals, body);
    // An edit or an update with nothing to change is refused: the rows would
    // carry the empty strings, and the platform would do just that.
    if (verb.name == "edit" || verb.name == "update") {
        bool anything = false;
        for (const auto& o : verb.opts)
            if (!p.value(o.name).value_or("").empty() || p.is_flag_set(o.name)) anything = true;
        if (!anything)
            return report(inv, backend::Error{backend::ErrCode::Usage, std::format("{} changes nothing: no option was given", inv.meta.command),
                "pass what should change (--help names the options); an edit with nothing to change is refused, not sent"});
    }
    // An option the user passed either changes the request or the command refuses it (review
    // B3): a variable the chosen row does not read would be dropped on the way to the platform —
    // `--draft` on a platform with no drafts, `--org` on a row that never looked at it.
    for (const auto& o : verb.opts) {
        std::string from(o.name);
        std::ranges::replace(from, '-', '_');
        if (from == "body_file") from = "body";                                 // --body-file feeds --body's variable
        if (from == "name" && noun.name == "release") from = "title";           // a release's --name is its title
        if (from == "org") from = "owner";                                      // the rows read --org as owner
        if (from == "on_exists" || from == "limit" || from == "page" || from == "max_pages") continue; // the CLI's own knobs
        if (from == "ref" && verb.flow == schema::Flow::ref_create) continue;                       // the flow resolves --ref to a commit id first
        // given on argv is what the user asked for; a variable no map carries from there
        // is the drop itself (`milestone list --state` reached no row
        // and no refusal)
        if (!p.is_flag_set(o.name) && p.value(o.name).value_or("").empty()) continue;
        backend::Op op = verb.op;
        if (verb.flow == schema::Flow::release_create) op = backend::Op::release_create;
        if (verb.flow == schema::Flow::release_edit) op = backend::Op::release_edit;
        if (op == backend::Op::none) continue; // a flow the core drives step by step: nothing is assembled here
        if (from == "expect_head" && verb.op == backend::Op::pr_merge) continue; // the flow reads the pull request first, then merges
        if (from == "admin" && verb.op == backend::Op::pr_merge) { // a flag that lets a verdict through: no field of the request
            if (const auto* d = res.b().values_of(op, from))       // the platforms it is not measured on say so, by name
                return report(inv, backend::Error{backend::ErrCode::Usage,
                    std::format("{} carries no --admin for {}: {}", res.b().id(), inv.meta.command, d->reason), "drop --admin: the platform decides the merge"});
            continue;
        }
        if (from == "wait_mergeable" && (verb.op == backend::Op::pr_merge || verb.op == backend::Op::pr_get)) continue; // read by the flow, not by a row
        if (const auto* words = res.b().values_of(op, from); words && words->values.empty()) // an option it serves no word of (a scope, a flag)
            return report(inv, backend::Error{backend::ErrCode::Usage, std::format("{} carries no --{} for {}: {}", res.b().id(), o.name, inv.meta.command, words->reason),
                                              std::format("drop --{}", o.name)});
        if (const auto* words = res.b().values_of(op, from)) { // the platform names the words of this option it serves
            const std::string word = p.value(o.name).value_or("");
            if (std::ranges::find(words->values, std::string_view(word)) == words->values.end()) {
                std::string served;
                for (std::string_view w : words->values) served += (served.empty() ? "" : "|") + std::string(w);
                return report(inv, backend::Error{backend::ErrCode::Usage,
                    std::format("{} carries no --{} for {} with '{}': {}", res.b().id(), o.name, inv.meta.command, word, words->reason),
                    std::format("drop --{}, or pass {}", o.name, served)});
            }
        }
        const auto  it   = vars.find(from);
        const bool  read = it != vars.end() && !it->second.empty();
        const auto* row  = res.b().row(op, vars);
        if (row && !(read && core::row_reads(*row, from)))
            return report(inv, backend::Error{backend::ErrCode::Usage,
                std::format("{} carries no --{} for {}: the platform's request has no such field", res.b().id(), o.name, inv.meta.command),
                std::format("drop --{}, or name the platform's own field through `gitany api`", o.name)});
    }

    const long limit = p.value_as<long>("limit").value_or(ctx.settings.limit);
    backend::Result<core::OpResult> out = std::unexpected(backend::Error{backend::ErrCode::Internal, "no flow ran", "this is a bug"});

    // A raw byte stream (run logs, design §3.1): the rehearsal is the plan,
    // the answer is the bytes — no envelope wraps them. The bytes still cross
    // the sanitizer boundary (a log is exactly where a platform echoes a
    // credential back); a quarantine refuses them as any output would.
    if (verb.shape == "raw" && !dry_run) {
        if (inv.jq) return report(inv, backend::Error{backend::ErrCode::Usage, "--jq filters a document, and a byte stream is not one", "drop --jq: the bytes are the answer"});
        std::string bytes;
        auto got = core::run_logs(ctx.transport, res.b(), res.token, verb.op, vars, bytes);
        if (!got) return report(inv, got.error());
        const auto text = sink_line(inv, bytes);
        output::write_stdout(text);
        if (!text.ends_with('\n')) output::write_stdout("\n");
        // The bytes are the whole answer, whatever --output-format said: a
        // second document after them would break "exactly one document"
        // (design §1.3).
        inv.raw_answer = true;
        return;
    }
    switch (verb.flow) {
    case schema::Flow::op: {
        core::Page page{limit, p.value_as<long>("page").value_or(1), p.value_as<long>("max-pages").value_or(ctx.settings.max_pages)};
        // `pr merge` reads the pull request before it writes: a draft, a closed
        // or merged change, a conflict, or a head that moved is refused before
        // the merge (design §6.4). A platform that states no mergeability is
        // left to decide; --wait-mergeable is refused there by name.
        // --wait-mergeable is a number of seconds: a word is a mistake, not a wait of none
        if (const auto w = p.value("wait-mergeable"); w && !w->empty()) {
            long seconds = -1;
            const auto [end, ec] = std::from_chars(w->data(), w->data() + w->size(), seconds);
            if (ec != std::errc{} || end != w->data() + w->size() || seconds < 0)
                return report(inv, backend::Error{backend::ErrCode::Usage, std::format("--wait-mergeable takes a number of seconds, not '{}'", *w), "pass --wait-mergeable 10, or leave it out for one read"});
            // a wait for a verdict the platform's row does not map is refused by name, before the read
            if (seconds > 0 && verb.op == backend::Op::pr_get && !core::row_states_mergeability(res.b(), backend::Op::pr_get))
                return report(inv, backend::Error{backend::ErrCode::Usage,
                    std::format("{} states no mergeability, so --wait-mergeable would change nothing", res.b().id()), "drop --wait-mergeable: the platform states what it states"});
        }
        const auto read_pr = [&]() -> backend::Result<nlohmann::json> {
            backend::Vars read_vars = vars;
            read_vars.erase("expect_head");
            auto got = core::run_op(ctx.transport, res.b(), res.token, backend::Op::pr_get, read_vars, core::Page{1, 1, 1}, false);
            if (!got) return std::unexpected(got.error());
            return std::move(got->data);
        };
        if (verb.op == backend::Op::pr_merge && !dry_run) {
            core::MergeOptions gate{.expect_head = vars["expect_head"], .wait_s = p.value_as<long>("wait-mergeable").value_or(0),
                                    .admin = p.is_flag_set("admin"), .platform = std::string(res.b().id())};
            auto current = read_pr();
            if (!current) return report(inv, current.error());
            auto verdict = core::merge_gate(*current, vars["number"], gate);
            if (verdict.settle) {
                auto settled = core::settle_mergeable(*current, read_pr, gate.wait_s);
                if (!settled) return report(inv, settled.error());
                gate.waited = true;
                verdict     = core::merge_gate(settled->data, vars["number"], gate);
            }
            if (verdict.refuse) return report(inv, *verdict.refuse);
            if (!verdict.bypassed.empty()) { // a safety let go is said, as every degradation is
                const auto note = std::format("admin: merging past the platform's '{}' verdict for #{}; the platform decides for this account", verdict.bypassed, vars["number"]);
                inv.meta.degradations.push_back(note);
                warn(inv, "degraded: " + note);
            }
        }
        out = verb.op == backend::Op::assets_list ? core::asset_list(ctx.transport, res.b(), res.token, vars, page, dry_run)
                                                  : core::run_op(ctx.transport, res.b(), res.token, verb.op, vars, page, dry_run);
        // `pr get --wait-mergeable`: GitHub computes mergeability on a first read and answers
        // `unknown` meanwhile (gitany#25, #6). The same wait as the merge's; a wait that runs out is
        // not an error — the last read is the answer, and the degradation says it is not final.
        if (out && verb.op == backend::Op::pr_get && !dry_run) {
            if (const long wait_s = p.value_as<long>("wait-mergeable").value_or(0); wait_s > 0) {
                auto settled = core::settle_mergeable(out->data, read_pr, wait_s);
                if (!settled) return report(inv, settled.error());
                out->data = std::move(settled->data);
                if (!settled->settled)
                    out->degradations.push_back(std::format("merge_state is still unknown after {}s: the platform has not computed it yet (read again later)", wait_s));
            }
        }
        break;
    }
    case schema::Flow::repo_create: {
        const std::string name = positionals.empty() ? tgt.repo : positionals[0];
        const std::string org = p.value("org").value_or(""); // --org alone: the checkout's owner is no longer assumed
        out = core::repo_create(ctx.transport, res.b(), res.token, org, name, vars, dry_run); // vars: what the new repository should be
        if (out && !dry_run && out->data.value("action", "") == "found" && p.value("on-exists").value_or("skip") == "fail")
            out = std::unexpected(backend::Error{backend::ErrCode::Conflict, std::format("repository {}/{} exists", org, name),
                                                 "gitany repo get -R " + org + "/" + name});
        break;
    }
    case schema::Flow::repo_get: out = core::repo_get(ctx.transport, res.b(), res.token, tgt.owner, tgt.repo, dry_run); break;
    case schema::Flow::member_list:
        out = core::member_list(ctx.transport, res.b(), res.token, vars,
                                core::Page{limit, p.value_as<long>("page").value_or(1), p.value_as<long>("max-pages").value_or(ctx.settings.max_pages)}, dry_run);
        break;
    case schema::Flow::member_get: out = core::member_get(ctx.transport, res.b(), res.token, vars, dry_run); break;
    case schema::Flow::member_add: out = core::member_add(ctx.transport, res.b(), res.token, vars, p.value("on-exists").value_or("update"), dry_run); break;
    case schema::Flow::member_remove: out = core::member_remove(ctx.transport, res.b(), res.token, vars, dry_run); break;
    case schema::Flow::repo_delete: out = core::repo_delete(ctx.transport, res.b(), res.token, tgt.owner, tgt.repo, dry_run); break;
    case schema::Flow::ref_create:
        out = core::ref_create(ctx.transport, res.b(), res.token, tgt.owner, tgt.repo, positionals.empty() ? "" : positionals[0],
                               p.value("ref").value_or(""), noun.name == "tag", dry_run);
        break;
    case schema::Flow::asset_upload: {
        if (positionals.empty()) return report(inv, backend::Error{backend::ErrCode::Usage, "required argument 'file' missing", "pass the files to upload"});
        if (dry_run) {
            // The plan: the platform's steps as it states them (design §4.4) — the
            // prepare request where the platform names a target, then the hop the
            // bytes take, with the bytes they would carry.
            if (auto ok = core::need(res.b(), backend::Op::asset_upload); !ok) return report(inv, ok.error());
            const auto* row = res.b().row(backend::Op::asset_upload, {});
            nlohmann::json reqs = nlohmann::json::array();
            for (const auto& f : positionals) {
                auto size = core::file_bytes(f);
                if (!size) return report(inv, size.error());
                const std::string file_name = std::filesystem::path(os::fs::generic(f)).filename().string(); // the host's separators, read as such
                backend::Vars vars{{"owner", tgt.owner}, {"repo", tgt.repo}, {"tag", p.value("tag").value_or("")}, {"file", file_name}};
                for (auto& r : core::describe_steps(res.b(), *row, vars, *size)) {
                    // a step that carries the file is described as "<n> bytes"; any other step's body is its rendered size
                    const bool carries_file = r.body == std::format("{} bytes", *size);
                    nlohmann::json x{{"method", r.method}, {"url", sanitize::redact_url(r.url)},
                                     {"header_names", nlohmann::json::array()}, {"body_bytes", static_cast<long>(carries_file ? *size : r.body.size())}};
                    for (const auto& [k, _] : r.headers) x["header_names"].push_back(k == "<the account's credential header>" ? res.token.header_name : k);
                    reqs.push_back(std::move(x));
                }
            }
            set_data(inv, "requests", std::move(reqs));
            return;
        }
        const bool replace = p.is_flag_set("replace");
        if (p.is_flag_set("no-backup") && !replace)
            return report(inv, backend::Error{backend::ErrCode::Usage, "--no-backup is only meaningful with --replace",
                                              "pass --replace, or drop --no-backup"});
        nlohmann::json items = nlohmann::json::array();
        for (const auto& f : positionals) {
            auto u = core::asset_upload(ctx.transport, res.b(), res.token, tgt.owner, tgt.repo, p.value("tag").value_or(""), f, false,
                                        core::AssetUploadOptions{.replace = replace, .backup = !p.is_flag_set("no-backup")});
            nlohmann::json x;
            x["file"] = std::filesystem::path(os::fs::generic(f)).filename().string();
            if (!u) {
                x["bytes"] = 0;
                x["url"]   = nullptr;
                x["ok"]    = false;
                x["error"] = u.error().message;
                if (inv.exit_code == 0) report(inv, u.error());
                else err(inv, std::format("{}: {}", x["file"].get<std::string>(), u.error().message));
            } else {
                x["bytes"]  = static_cast<long>(u->bytes);
                x["url"]    = u->url;
                x["ok"]     = true;
                x["action"] = u->action.empty() ? "uploaded" : u->action;
                if (!u->previous_digest.empty()) {
                    x["previous_digest"] = u->previous_digest;
                    x["previous_size"]   = static_cast<long>(u->previous_bytes);
                }
            }
            items.push_back(std::move(x));
        }
        set_data(inv, "upload", std::move(items));
        inv.meta.target = {{"owner", tgt.owner}, {"repo", tgt.repo}, {"tag", p.value("tag").value_or("")}};
        return;
    }
    case schema::Flow::asset_verify: {
        const auto manifest_path = p.value("manifest").value_or("");
        if (manifest_path.empty()) return report(inv, backend::Error{backend::ErrCode::Usage, "required option --manifest missing", "pass --manifest <file>"});
        backend::Error                       error;
        const std::vector<core::ManifestEntry> manifest = read_manifest(manifest_path, error);
        if (manifest.empty()) return report(inv, error);
        if (dry_run) { // the list and the downloads, planned: nothing is asked
            auto plan = asset_plan(res, tgt, p.value("tag").value_or(""), manifest);
            if (!plan) return report(inv, plan.error());
            return set_data(inv, "requests", std::move(*plan));
        }
        auto v = core::asset_verify(ctx.transport, res.b(), res.token, tgt.owner, tgt.repo, p.value("tag").value_or(""), manifest);
        if (!v) return report(inv, v.error());
        set_data(inv, "verify", v->json());
        inv.meta.target = {{"owner", tgt.owner}, {"repo", tgt.repo}, {"tag", p.value("tag").value_or("")}};
        // A mismatch is 6; a row that could not be read was not compared, and
        // its class decides (7 for a missing asset, 5 for a failed download),
        // unless a real mismatch is in the same report (design §5.2's order).
        if (!v->all_match()) {
            const bool mismatch = std::ranges::any_of(v->rows, [](const auto& r) { return !r.match && !r.error; });
            const auto failed   = std::ranges::find_if(v->rows, [](const auto& r) { return r.error.has_value(); });
            inv.exit_code = mismatch || failed == v->rows.end() ? 6 : core::exit_code(*failed->error);
        }
        return;
    }
    case schema::Flow::asset_download: {
        if (positionals.empty()) return report(inv, backend::Error{backend::ErrCode::Usage, "required argument 'file' missing", "pass the asset's name"});
        const auto out_path = std::filesystem::path(p.value("out").value_or(positionals[0]));
        if (dry_run) { // the list and the one download, planned: nothing is asked, nothing is written but the history record
            const core::ManifestEntry one{positionals[0], "", ""};
            auto                   plan = asset_plan(res, tgt, p.value("tag").value_or(""), std::span(&one, 1));
            if (!plan) return report(inv, plan.error());
            (*plan)[1]["out"] = out_path.string();
            return set_data(inv, "requests", std::move(*plan));
        }
        auto bytes = core::asset_download(ctx.transport, res.b(), res.token, tgt.owner, tgt.repo, p.value("tag").value_or(""), positionals[0], out_path);
        if (!bytes) return report(inv, bytes.error());
        nlohmann::json d{{"action", "downloaded"}, {"file", positionals[0]}, {"bytes", static_cast<long>(*bytes)}, {"out", out_path.string()},
                          {"platform", tgt.backend}, {"owner", tgt.owner}, {"repo", tgt.repo}, {"tag", p.value("tag").value_or("")}};
        set_data(inv, "action", std::move(d));
        inv.meta.target = {{"owner", tgt.owner}, {"repo", tgt.repo}, {"tag", p.value("tag").value_or("")}};
        return;
    }
    case schema::Flow::asset_delete:
        if (positionals.empty()) return report(inv, backend::Error{backend::ErrCode::Usage, "required argument 'file' missing", "pass the asset's name"});
        out = core::asset_delete(ctx.transport, res.b(), res.token, tgt.owner, tgt.repo, p.value("tag").value_or(""), positionals[0], dry_run);
        break;
    case schema::Flow::release_create: {
        if (positionals.empty()) return report(inv, backend::Error{backend::ErrCode::Usage, "required argument 'tag' missing", "pass the release's tag"});
        out = core::release_create(ctx.transport, res.b(), res.token, tgt.owner, tgt.repo, positionals[0], vars, dry_run); // vars: --name, --body, --draft, --prerelease
        if (out && !dry_run && out->data.value("action", "") == "found" && p.value("on-exists").value_or("skip") == "fail")
            out = std::unexpected(backend::Error{backend::ErrCode::Conflict, std::format("release {} exists", positionals[0]),
                                                 "gitany release get " + positionals[0] + " -R " + tgt.spelling()});
        break;
    }
    case schema::Flow::release_get:
        // --latest is the platform's own latest release; a tag named `latest` is
        // `release get latest` (a repository can have both)
        if (p.is_flag_set("latest")) {
            if (!positionals.empty())
                return report(inv, backend::Error{backend::ErrCode::Usage, "--latest names the release itself: drop the tag, or drop --latest",
                                                  "gitany release get --latest, or gitany release get <tag>"});
            out = core::release_latest(ctx.transport, res.b(), res.token, vars, dry_run);
            break;
        }
        if (positionals.empty()) return report(inv, backend::Error{backend::ErrCode::Usage, "required argument 'tag' missing", "pass the release's tag, or --latest"});
        out = core::release_get(ctx.transport, res.b(), res.token, tgt.owner, tgt.repo, positionals[0], dry_run);
        break;
    case schema::Flow::release_edit: {
        if (positionals.empty()) return report(inv, backend::Error{backend::ErrCode::Usage, "required argument 'tag' missing", "pass the release's tag"});
        if (dry_run) {
            // --dry-run sends nothing, not even the lookup (it went
            // to the platform for the id): the get is planned and the id the
            // edit needs is said in place, as release delete's rehearsal does
            core::OpResult shown;
            auto get = core::plan(res.b(), backend::Op::release_get, vars);
            if (!get) return report(inv, get.error());
            shown.requests.push_back(*get);
            vars["id"] = "<the id release.get reads>";
            out = core::run_op(ctx.transport, res.b(), res.token, backend::Op::release_edit, vars, {}, true);
            if (out) out->requests.insert(out->requests.begin(), shown.requests.begin(), shown.requests.end());
            break;
        }
        // read first: the platforms that edit by id need the id
        auto got = core::fetch_release(ctx.transport, res.b(), res.token, tgt.owner, tgt.repo, positionals[0]);
        if (!got) { out = std::unexpected(got.error()); break; }
        // jstr, not value(): a platform that names no id (gitcode) answers null, and value()
        // throws on a null member (gitcode's `release edit` aborted on it until 2026.12.4.1)
        vars["id"] = backend::jstr(got->second, "id");
        // An edit names what it changes; the name and the notes it leaves alone are
        // sent as they are, because GitCode refuses an edit with no name ("name must
        // not be empty", measured 2026-12-04) and would blank what is not sent.
        if (backend::var(vars, "title").empty()) vars["title"] = backend::jstr(got->second, "name");
        if (backend::var(vars, "body").empty() && !backend::jstr(got->second, "body").empty()) vars["body"] = backend::jstr(got->second, "body");
        out = core::run_op(ctx.transport, res.b(), res.token, backend::Op::release_edit, vars, {}, dry_run);
        if (out) out->requests.insert(out->requests.begin(), got->first.requests.begin(), got->first.requests.end());
        break;
    }
    case schema::Flow::release_delete:
        if (positionals.empty()) return report(inv, backend::Error{backend::ErrCode::Usage, "required argument 'tag' missing", "pass the release's tag"});
        out = core::release_delete(ctx.transport, res.b(), res.token, tgt.owner, tgt.repo, positionals[0], dry_run);
        break;
    case schema::Flow::repo_set_default: break;
    case schema::Flow::run_view:
        out = core::run_view(ctx.transport, res.b(), res.token, vars, p.value_as<long>("max-pages").value_or(ctx.settings.max_pages), dry_run);
        break;
    case schema::Flow::run_retry:
        out = core::run_retry(ctx.transport, res.b(), res.token, vars, p.value_as<long>("max-pages").value_or(ctx.settings.max_pages), dry_run);
        break;
    case schema::Flow::commit_checks: {
        core::Page page{limit, p.value_as<long>("page").value_or(1), p.value_as<long>("max-pages").value_or(ctx.settings.max_pages)};
        out = core::commit_checks(ctx.transport, res.b(), res.token, vars, page, dry_run);
        break;
    }
    case schema::Flow::file_get:
        if (positionals.empty()) return report(inv, backend::Error{backend::ErrCode::Usage, "required argument 'path' missing", "pass the file's path"});
        vars["path"] = positionals[0];
        if (auto r = p.value("ref"); r && !r->empty()) vars["ref"] = *r;
        out = core::file_get(ctx.transport, res.b(), res.token, vars, std::filesystem::path(p.value("out").value_or("")), dry_run);
        break;
    case schema::Flow::file_put:
        if (positionals.empty()) return report(inv, backend::Error{backend::ErrCode::Usage, "required argument 'path' missing", "pass the file's path"});
        vars["path"]    = positionals[0];
        vars["message"] = p.value("message").value_or("");
        if (auto br = p.value("branch"); br && !br->empty()) vars["branch"] = *br;
        out = core::file_put(ctx.transport, res.b(), res.token, vars, std::filesystem::path(p.value("from").value_or("")),
                             p.value("expect-sha").value_or(""), dry_run);
        if (out && !dry_run && out->data.value("action", "") == "unchanged") inv.human_override = std::format("unchanged: {} is already those bytes", positionals[0]);
        break;
    case schema::Flow::run_watch: {
        long every = p.value_as<long>("interval").value_or(10);
        if (every < 1) every = 1;
        out = core::run_watch(ctx.transport, res.b(), res.token, vars, std::chrono::seconds{every},
                              p.value_as<long>("max-pages").value_or(ctx.settings.max_pages), dry_run, [&inv](const nlohmann::json& run) {
                                  event(inv, "run.poll", {{"id", backend::jstr(run, "id")}, {"status", backend::jstr(run, "status")}});
                              });
        if (out && !dry_run && p.is_flag_set("exit-status")) {
            const auto word = backend::jstr(out->data, "conclusion");
            if (word != "success" && word != "skipped") {
                err(inv, std::format("run {} concluded {}", positionals.empty() ? "" : positionals[0], word.empty() ? "none" : word));
                inv.exit_code = 5;
            }
        }
        break;
    }
    case schema::Flow::run_download: {
        std::vector<std::string> names;
        for (const auto part : std::views::split(p.value("name").value_or(""), ','))
            if (std::string one(part.begin(), part.end()); !one.empty()) names.push_back(std::move(one));
        out = core::run_download(ctx.transport, res.b(), res.token, vars, names, std::filesystem::path(p.value("dir").value_or(".")), dry_run);
        break;
    }
    }
    if (!out) return report(inv, out.error());
    learn(inv, res, *out, limit);
    // a verb whose answer is the status (a delete, a merge, a close through a
    // row) says what it did: the action, the kind, the name, the platform
    if (verb.shape == "action" && out->data.is_object() && !out->data.contains("action")) {
        const std::string v(verb.name);
        out->data["action"] = std::string(schema::outcome_of(v)); // every action verb has its word (unit/schema)
        out->data["kind"]   = v == "cancel-invitation" ? std::string("invitation") : std::string(noun.name);
        if (!positionals.empty()) {
            if (noun.name == "pr" || noun.name == "issue") out->data["number"] = positionals[0];
            else out->data["name"] = positionals[0];
        }
        if (!p.value("tag").value_or("").empty()) out->data["tag"] = p.value("tag").value_or("");
        out->data["platform"] = res.b().id();
        if (!tgt.owner.empty()) {
            out->data["owner"] = tgt.owner;
            out->data["repo"]  = tgt.repo;
        }
    }
    if (dry_run) return set_data(inv, "requests", core::dry_run_data(out->requests, res.token));
    inv.meta.target = {{"owner", tgt.owner}, {"repo", tgt.repo}};
    if (!inv.resource.empty()) {
        nlohmann::json projected;
        if (out->data.is_array()) {
            projected = nlohmann::json::array();
            for (const auto& item : out->data) projected.push_back(output::project(item, fields));
        } else projected = output::project(out->data, fields);
        set_data(inv, verb.shape, std::move(projected));
    } else {
        set_data(inv, verb.shape, out->data);
        if (verb.shape == "action" && out->data.value("action", "") == "found" && p.value("on-exists").value_or("skip") == "fail") inv.exit_code = 8;
    }
}

// --- human rendering (NOT a contract) --------------------------------------------------------

std::vector<std::string> text_lines(std::string_view text);

std::string cell(Invocation& inv, const nlohmann::json& v, std::string_view name, const std::string& resource) {
    if (v.is_null()) return "-";
    if (v.is_array()) { // the labels' names: "bug, cli", not compact JSON
        std::string joined;
        for (const auto& one : v) {
            if (!one.is_string()) continue;
            joined += (joined.empty() ? "" : ", ") + output::human_value(one);
        }
        return joined.empty() ? "-" : joined;
    }
    if (inv.time_format == "relative" && name.ends_with("_at") && v.is_string())
        return output::relative_time(v.get<std::string>(), std::chrono::system_clock::now());
    if (resource == "commit" && name == "sha" && v.is_string() && v.get<std::string>().size() > 10) return v.get<std::string>().substr(0, 10);
    return output::human_value(v);
}

// The human lines of an answer: a table for a list, key/value for an object,
// a sentence for an action, lines for the special shapes.
std::vector<std::string> human_lines(Invocation& inv) {
    std::vector<std::string> out;
    if (!inv.human_override.empty()) return {inv.human_override};
    const std::string& shape = inv.shape;
    const std::string& res   = inv.resource;
    if (shape.ends_with("[]") && inv.data.is_array()) {
        const auto* r = output::resource(res);
        if (!r) return out;
        if (inv.data.empty()) return {std::format("no {}s", res)};
        // the columns: the ones --fields named, else the resource's own, in the
        // table's order
        std::vector<std::string> present;
        for (const auto& item : inv.data.front().items()) present.push_back(item.key());
        std::vector<std::string> ordered;
        if (inv.fields_given) ordered = present;
        else {
            for (std::string_view c : r->columns)
                if (std::ranges::find(present, std::string(c)) != present.end()) ordered.emplace_back(c);
            for (const auto& c : present)
                if (std::ranges::find(ordered, c) == ordered.end()) ordered.push_back(c);
        }
        std::vector<std::vector<std::string>> rows;
        for (const auto& item : inv.data) {
            std::vector<std::string> row;
            for (const auto& c : ordered) row.push_back(item.contains(c) ? cell(inv, item[c], c, res) : "-");
            rows.push_back(std::move(row));
        }
        for (auto& line : output::table(ordered, rows, output::stdout_is_tty() && inv.color)) out.push_back(line);
        if (inv.meta.pagination && inv.meta.pagination->has_more)
            out.push_back(std::format("-- limit {} reached with more pages; --limit 0 reads them all", inv.meta.pagination->limit));
        return out;
    }
    if (!res.empty() && inv.data.is_object()) {
        // A record reads as a page does: what names it first — a title, a
        // summary, a name — with its number where it has one; then what it is,
        // in its table's order; then its text. The first suite printed the keys
        // alphabetically, one per line, and an issue read "body, created_at, id,
        // number, state, …, title": the one line a reader wants was in the middle.
        std::string naming; // the key that names the record
        for (std::string_view k : {"title", "summary", "name", "tag"}) {
            const std::string key(k);
            if (inv.data.contains(key) && inv.data[key].is_string() && !inv.data[key].get_ref<const std::string&>().empty()) {
                naming = key;
                break;
            }
        }
        std::vector<std::string> order; // the keys present, the table's order first
        for (const auto& f : output::fields_of(res))
            if (inv.data.contains(f.name)) order.emplace_back(f.name);
        for (auto it = inv.data.begin(); it != inv.data.end(); ++it)
            if (std::ranges::find(order, it.key()) == order.end()) order.push_back(it.key());
        if (!naming.empty()) {
            std::string line;
            if (inv.data.contains("number") && !inv.data["number"].is_null()) line = "#" + cell(inv, inv.data["number"], "number", res) + " ";
            out.push_back(line + cell(inv, inv.data[std::string(naming)], naming, res));
        }
        for (const auto& k : order) {
            if (k == "action" || k == "body" || k == naming || k == "jobs") continue; // jobs have their table below
            if (inv.data[k].is_null()) continue;
            out.push_back(std::format("{}: {}", k, cell(inv, inv.data[k], k, res)));
        }
        if (inv.data.contains("action")) out.push_back(std::format("action: {}", inv.data["action"].get<std::string>()));
        if (inv.data.contains("body") && inv.data["body"].is_string()) {
            out.push_back("");
            for (auto& line : text_lines(inv.data["body"].get<std::string>())) out.push_back(line);
        }
        if (res == "compare" && inv.data.contains("commits") && inv.data["commits"].is_array())
            for (const auto& c : inv.data["commits"])
                out.push_back(std::format("  {}  {}  {}", cell(inv, c["sha"], "sha", "commit"), c.value("date", "-"), c.value("summary", "-")));
        // A run's jobs, each a line: which job did not pass is the question a
        // failed run asks (the first suite answered at the run's grain alone).
        if (res == "run" && inv.data.contains("jobs") && inv.data["jobs"].is_array() && !inv.data["jobs"].empty()) {
            std::vector<std::vector<std::string>> rows;
            for (const auto& j : inv.data["jobs"])
                rows.push_back({cell(inv, j["id"], "id", "job"), cell(inv, j["name"], "name", "job"), cell(inv, j["status"], "status", "job"),
                                cell(inv, j["conclusion"], "conclusion", "job")});
            out.push_back("");
            static const std::string columns[]{"id", "name", "status", "conclusion"};
            for (auto& line : output::table(columns, rows, output::stdout_is_tty() && inv.color)) out.push_back("  " + line);
        }
        return out;
    }
    if (shape == "action") {
        const auto s = [&](std::string_view k) {
            const auto it = inv.data.find(k);
            if (it == inv.data.end() || it->is_null()) return std::string();
            return it->is_string() ? it->get<std::string>() : it->dump();
        };
        if (!s("login").empty() && !s("scope").empty()) { // member add | remove (gitany#33)
            const std::string role = !s("role").empty() ? s("role") : s("native_role");
            std::string line = std::format("{} {}", s("action"), s("login"));
            if (!role.empty() && s("action") != "removed" && s("action") != "absent") line += " as " + role;
            if (!s("previous_role").empty() && s("previous_role") != role) line += " (was " + s("previous_role") + ")";
            if (!s("source").empty() && s("action") == "inherited") line += " through " + s("source");
            line += std::format(" — {} {} ({})", s("scope") == "repo" ? "repository" : s("scope") == "org" ? "organization" : "team", s("target"), s("platform"));
            if (!s("invitation").empty()) line += " — invitation " + s("invitation");
            return {line};
        }
        std::string what;
        if (!s("tag").empty()) what = s("tag");
        else if (!s("file").empty()) what = s("file");
        else if (!s("number").empty()) what = "#" + s("number");
        else if (!s("name").empty()) what = s("name");
        const std::string kind = s("kind");
        const std::string where = s("owner").empty() ? std::string() : std::format(" on {}/{}", s("owner"), s("repo"));
        std::string line = std::format("{} {}{}{}{}", s("action"), kind.empty() ? "" : kind + " ", what, where, s("platform").empty() ? "" : " (" + s("platform") + ")");
        if (!s("url").empty()) line += " " + s("url");
        if (!s("bytes").empty() && s("action") == "downloaded") line = std::format("downloaded {} ({} bytes) to {}", s("file"), s("bytes"), s("out"));
        return {line};
    }
    if (shape == "requests") {
        for (const auto& r : inv.data) {
            std::string headers;
            for (const auto& h : r.value("header_names", nlohmann::json::array())) headers += (headers.empty() ? "" : ", ") + h.get<std::string>();
            out.push_back(std::format("{} {}  [{}] {} bytes", r["method"].get<std::string>(), r["url"].get<std::string>(), headers,
                                      r.value("body_bytes", 0L)));
        }
        return out;
    }
    if (shape == "download") {
        for (const auto& d : inv.data) {
            if (d.value("expired", false)) out.push_back(std::format("{}: expired, nothing to download", d["name"].get<std::string>()));
            else out.push_back(std::format("downloaded {} ({} bytes) -> {}", d["name"].get<std::string>(), output::human_value(d["bytes"]),
                                           d["file"].is_string() ? d["file"].get<std::string>() : std::string("-")));
        }
        return out;
    }
    if (shape == "upload") {
        // The line says what was done in the answer's word: `unchanged` sent nothing, `replaced` sent the bytes over
        // the old ones. It said `uploaded` for every file, so a rerun of a release's uploads claimed to send again the
        // files it had left alone.
        for (const auto& u : inv.data) {
            if (u.value("ok", true)) out.push_back(std::format("{} {} ({} bytes){}", u.value("action", std::string("uploaded")), u["file"].get<std::string>(),
                                                               output::human_value(u["bytes"]),
                                                               u["url"].is_string() ? " -> " + u["url"].get<std::string>() : std::string()));
            else out.push_back(std::format("{}: {}", u["file"].get<std::string>(), u.value("error", std::string())));
        }
        return out;
    }
    if (shape == "verify") {
        const auto t = inv.meta.target;
        out.push_back(std::format("verify {}/{}@{}: {} assets {}", t.value("owner", ""), t.value("repo", ""), t.value("tag", ""),
                                  inv.data["rows"].size(), inv.data.value("ok", false) ? "OK" : "MISMATCH"));
        for (const auto& row : inv.data["rows"]) {
            if (row.value("match", false)) continue;
            out.push_back(std::format("{}: expected {} actual {}", row["file"].get<std::string>(), row.value("expected", "-"),
                                      row.value("actual", "").empty() ? "<unreadable>" : row.value("actual", "")));
        }
        return out;
    }
    if (shape == "steps") {
        for (const auto& s : inv.data["steps"])
            out.push_back(std::format("[{}] {} {}/{}@{}{}: {}", s.value("status", ""), s.value("platform", ""), s.value("target", nlohmann::json::object()).value("owner", ""),
                                      s.value("target", nlohmann::json::object()).value("repo", ""), s.value("target", nlohmann::json::object()).value("tag", ""),
                                      s.value("file", "").empty() ? "" : " " + s.value("file", ""), s.value("detail", "")));
        return out;
    }
    if (shape == "none") return out;
    // raw: whatever the object holds, one line per key
    if (inv.data.is_object())
        for (auto it = inv.data.begin(); it != inv.data.end(); ++it)
            out.push_back(it.value().is_string() ? std::format("{}: {}", it.key(), it.value().get<std::string>()) : std::format("{}: {}", it.key(), it.value().dump()));
    else if (inv.data.is_array())
        for (const auto& v : inv.data) out.push_back(v.is_object() ? v.dump() : output::human_value(v));
    return out;
}

// --- the document ----------------------------------------------------------------------------

// The lines of a text that ends each line with '\n' (query::dump's form).
std::vector<std::string> text_lines(std::string_view text) {
    std::vector<std::string> out;
    for (const auto part : std::views::split(text, '\n')) {
        std::string line(part.begin(), part.end());
        if (!line.empty() || !out.empty() || !text.empty()) out.push_back(std::move(line));
    }
    if (!out.empty() && out.back().empty()) out.pop_back(); // the trailing newline is not a line
    return out;
}

void finish(Invocation& inv) {
    if (inv.raw_answer) return; // the bytes were written; the envelope would be a second document
    inv.meta.duration_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - inv.began).count();
    nlohmann::json data = inv.has_data ? inv.data : nlohmann::json(nullptr);
    if (inv.error && !inv.has_data) data = nullptr;
    if (inv.format == output::Format::json) {
        auto doc = output::envelope(inv.run, !inv.error, std::move(data), inv.error, inv.meta, inv.secrets);
        // --jq (design §5.1): the expression sees the whole envelope and its
        // outputs replace the document. A failure at run time is reported the
        // way every failure is: an error envelope.
        if (inv.jq) {
            auto outs = query::eval(*inv.jq, doc);
            if (!outs) {
                // A command that failed keeps its class and its exit: a --jq
                // that cannot read the error envelope is said on stderr, not
                // put over it (a 7 became a 2).
                if (inv.error) {
                    err(inv, std::format("--jq: {}", outs.error().message));
                } else {
                    inv.exit_code = core::exit_code(outs.error());
                    inv.error     = output::error_out(outs.error(), inv.exit_code);
                    doc           = output::envelope(inv.run, false, nullptr, inv.error, inv.meta, inv.secrets);
                }
            } else {
                for (auto& line : text_lines(query::dump(*outs))) inv.out_lines.push_back(sink_line(inv, line));
                return;
            }
        }
        inv.out_lines.push_back(output::dump(doc, inv.pretty && !inv.compact));
    }
    if (inv.format == output::Format::ndjson) {
        // records first, then exactly one end record (design §5.1). With --jq
        // the expression filters each record where it was produced; the end
        // record — the terminator carrying ok/error/meta — is left as written.
        // a list read whole (not streamed by a flow) still answers as records:
        // one per item, through the boundary, before the end record
        if (inv.records.empty() && inv.shape.ends_with("[]") && inv.data.is_array())
            for (const auto& item : inv.data) {
                auto rec = output::item_record(item);
                output::sanitize(rec, inv.secrets);
                inv.records.push_back(rec.dump());
            }
        for (auto& record : inv.records) {
            if (!inv.jq) {
                inv.out_lines.push_back(std::move(record));
                continue;
            }
            auto outs = query::eval(*inv.jq, nlohmann::json::parse(record, nullptr, false));
            if (!outs) {
                if (inv.error) err(inv, std::format("--jq: {}", outs.error().message)); // the command's own failure stands
                else {
                    inv.exit_code = core::exit_code(outs.error());
                    inv.error     = output::error_out(outs.error(), inv.exit_code);
                }
                inv.records.clear();
                break;
            }
            for (auto& line : text_lines(query::dump(*outs))) inv.out_lines.push_back(sink_line(inv, line));
        }
        const bool ok = !inv.error;
        auto doc = output::envelope(inv.run, ok, ok ? std::move(data) : nlohmann::json(nullptr), inv.error, inv.meta, inv.secrets);
        inv.out_lines.push_back(output::end_record(doc).dump());
    }
    if (inv.format == output::Format::human && inv.has_data && !inv.human_rendered)
        for (auto& line : human_lines(inv)) inv.out_lines.push_back(sink_line(inv, line));
}

void print(const Invocation& inv) {
    if (inv.silent) return; // api --silent: the exit code is the answer
    // one write per stream, as bytes: the lines end in "\n" on every platform
    std::string out;
    for (const auto& l : inv.out_lines) {
        out += l;
        out += '\n';
    }
    std::string err;
    for (const auto& l : inv.err_lines) {
        err += l;
        err += '\n';
    }
    if (!err.empty()) output::write_stderr(err);
    if (!out.empty()) output::write_stdout(out);
}

// --- the transport that reports what it sends -------------------------------------------------

// Wraps the real transport: each request becomes a `request` event
// (design §5.3) — method, the url without its query, the status, how long.
struct EventTransport final : net::Transport {
    net::Transport& inner;
    Invocation&     inv;
    explicit EventTransport(net::Transport& i, Invocation& in) : inner(i), inv(in) {}
    bool streams_body_file() const override { return inner.streams_body_file(); }
    backend::Result<net::Downloaded> download(const backend::Request& r, const std::filesystem::path& to) override {
        // timed here, like send: a download that fails has spent its time too
        const auto     began = std::chrono::steady_clock::now();
        auto           out   = inner.download(r, to);
        nlohmann::json f;
        f["method"] = "GET";
        f["url"]    = sanitize::redact_url(r.url);
        f["status"] = out ? out->status : out.error().http;
        f["ms"]     = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
        if (out) f["bytes"] = static_cast<long long>(out->bytes);
        event(inv, "request", f);
        return out;
    }
    backend::Result<backend::HttpResponseLike> send(const backend::Request& r) override {
        const auto began = std::chrono::steady_clock::now();
        auto       out   = inner.send(r);
        const auto ms    = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
        nlohmann::json f;
        f["method"] = r.method;
        f["url"]    = sanitize::redact_url(r.url);
        f["status"] = out ? out->status : out.error().http;
        f["ms"]     = ms;
        event(inv, "request", f);
        return out;
    }
    std::vector<std::string> extra_header_names() const override { return inner.extra_header_names(); }
};

// --- global options → the invocation -------------------------------------------------------------

// Global options → the invocation. False when the options themselves are
// refused — a --jq that does not compile, a number flag that is not one, raw
// outside the byte streams (api, auth token), an unknown output format, --dry-run
// on a command that rehearses nothing: the failure is reported and nothing runs.
bool begin(Invocation& inv, const Context& ctx, const cl::ParsedArgs& p, bool raw_ok = false, bool rehearses = false) {
    inv.home = config::home_dir(ctx.env).value_or(std::filesystem::path{});
    // the retry policy of this command (design §7.4): the config's, with the event
    net::retry_policy() = net::RetryPolicy{static_cast<int>(ctx.settings.retries), std::chrono::milliseconds{500},
                                           [&inv](const backend::Request& r, const backend::Error& e, int attempt, std::chrono::milliseconds after) {
                                               nlohmann::json f;
                                               f["method"]  = r.method;
                                               f["url"]     = sanitize::redact_url(r.url);
                                               f["status"]  = e.http;
                                               f["reason"]  = e.message; // why it is read again: a status, a cut-short body and how much arrived
                                               f["attempt"] = attempt;
                                               f["after_ms"] = static_cast<long>(after.count());
                                               event(inv, "retry", f);
                                           }};
    inv.verbose      = p.is_flag_set("verbose");
    inv.quiet        = p.is_flag_set("quiet");
    inv.silent       = p.is_flag_set("silent");
    inv.include      = p.is_flag_set("include") && inv.format != output::Format::json && inv.format != output::Format::ndjson;
    inv.ci           = inv.ci || p.is_flag_set("ci");
    // The whole command's bound (design §7.4): --timeout > GITANY_TIMEOUT >
    // [defaults] timeout; a CI run's default is armed by the verb (run_verb),
    // which knows whether it moves a file.
    if (auto t = p.value("timeout")) {
        if (t->empty() || t->find_first_not_of("0123456789") != std::string::npos) {
            report(inv, {backend::ErrCode::Usage, std::format("--timeout takes a number of seconds, not '{}'", *t), "pass --timeout N (0: no bound)"});
            return false;
        }
        inv.deadline_s = std::stol(*t);
        inv.deadline_stated = true;
    }
    if (inv.deadline_s > 0) net::arm_deadline(std::chrono::seconds{inv.deadline_s});
    inv.log_ndjson   = p.value("log-format").value_or("human") == "ndjson";
    inv.time_format  = p.value("time-format").value_or(ctx.settings.time_format);
    inv.color        = ctx.settings.color == "always" || (ctx.settings.color == "auto" && output::stdout_is_tty() && !ctx.env.contains("NO_COLOR") && !p.is_flag_set("no-color"));
    const auto word  = p.value("output-format").value_or(p.is_flag_set("json") ? "json" : ctx.env.count("GITANY_OUTPUT_FORMAT") ? ctx.env.at("GITANY_OUTPUT_FORMAT") : ctx.settings.output_format);
    auto       fmt   = output::parse_format(word);
    const auto refused = [&](backend::Error e) {
        report(inv, e);
        return false;
    };
    // --dry-run plans requests; a tool command's work is its own (a file, a token, a
    // test) and went on regardless — auth test --all --dry-run sent its requests
    // Refused by name, before anything runs.
    if (p.is_flag_set("dry-run") && !rehearses)
        return refused({backend::ErrCode::Usage, "--dry-run plans the requests a command would send, and this command's work is not a request to plan: nothing ran",
                        "run it without --dry-run; --dry-run belongs to the verbs, api and mirror"});
    if (!fmt) return refused({backend::ErrCode::Usage, std::format("unknown output format '{}'", word), "human | json | ndjson | raw"});
    inv.format       = *fmt;
    if (inv.format == output::Format::raw && !raw_ok)
        return refused({backend::ErrCode::Usage, "raw is the platform's own bytes: it belongs to `api` and `auth token`",
                        "pass --output-format json (or ndjson) for a command's document"});
    for (const std::string_view numeric : {"limit", "page", "max-pages", "parallel"})
        if (auto v = p.value(numeric); v && (v->empty() || v->find_first_not_of("0123456789") != std::string::npos))
            return refused({backend::ErrCode::Usage, std::format("--{} takes a number, not '{}'", numeric, *v), std::format("pass --{} N", numeric)});
    inv.compact      = p.is_flag_set("compact");
    inv.pretty       = output::stdout_is_tty() && !inv.compact;
    if (auto j = p.option("jq")) {
        if (inv.format != output::Format::json && inv.format != output::Format::ndjson)
            return refused({backend::ErrCode::Usage, "--jq filters a document: it needs --output-format json or ndjson",
                            "pass --json, or --output-format ndjson"});
        auto program = query::compile(j->get().values.empty() ? std::string() : j->get().values.front());
        if (!program) return refused(program.error());
        inv.jq.emplace(std::move(*program));
    }
    return true;
}
// --- auth -----------------------------------------------------------------------------------------

std::string token_state(const config::Account& a) {
    if (!a.token_env.empty()) return "env";
    if (!a.token_file.empty()) return "file";
    if (a.store == config::TokenStore::ambiguous) return "ambiguous";
    if (!a.token_keyring.empty()) return "keyring";
    switch (a.store) {
    case config::TokenStore::plain:      return "plaintext";
    case config::TokenStore::record:     return std::format("ga{}", vault::generation);
    case config::TokenStore::key_missing: return "key missing";
    case config::TokenStore::unreadable: return "unreadable";
    case config::TokenStore::ambiguous:  return "ambiguous";
    }
    return "plaintext";
}

// Where an account's token lives (gitany#26): `keyring', `vault', `env',
// `file' or `plain' --- what `auth list' and `self doctor' say, never the token.
std::string token_storage(const config::Account& a) {
    if (a.source == config::Source::env || !a.token_env.empty()) return "env";
    if (!a.token_file.empty()) return "file";
    if (!a.token_keyring.empty()) return "keyring";
    return a.store == config::TokenStore::plain ? "plain" : "vault";
}

nlohmann::json account_json(const config::Account& a) {
    nlohmann::json x;
    x["name"]    = a.name;
    x["platform"] = a.backend;
    const auto* desc = backend::find(a.backend);
    x["host"]    = desc ? auth::effective_host(*desc, a) : a.host;
    x["source"]  = a.source == config::Source::env ? "env" : "config";
    x["default"] = a.is_default;
    x["token"]   = token_state(a);
    x["storage"] = token_storage(a);
    // the keyring's own name for a token kept there, and its reference
    x["store"]   = a.token_keyring.empty() ? nlohmann::json(nullptr) : nlohmann::json(std::string(vault::keyring_name()));
    x["keyring"] = a.token_keyring.empty() ? nlohmann::json(nullptr) : nlohmann::json(std::format("{}/{}", vault::keyring_service, a.token_keyring));
    x["user"]    = a.user.empty() ? nlohmann::json(nullptr) : nlohmann::json(a.user);
    return x;
}

// `GET /user` on the account's platform: who the token is, what the platform
// states about its budget. The probe every auth verb shares.
struct Probe {
    int                        status = 0;
    long                       ms = 0;
    std::string                login;
    std::string                error;
    backend::Error             failure; // the class of a refused probe: auth (401/403), rate limit, no answer
    std::string                scopes;
    std::optional<output::RateLimit> rate_limit;
};

Probe probe(Invocation& inv, net::Transport& t, const backend::BackendDesc& desc, const auth::ResolvedToken& tok,
            const config::Account& a) {
    backend::Request r;
    r.method = "GET";
    r.url    = auth::api_base(desc, a.host) + "/user";
    const auto began = std::chrono::steady_clock::now();
    auto       resp  = net::send_authed(t, tok, r);
    Probe      out;
    out.ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
    if (!resp) {
        out.error   = resp.error().message;
        out.failure = resp.error();
        out.status  = resp.error().http;
        return out;
    }
    out.status = resp->status;
    const auto j = backend::parse_json(resp->body);
    out.login    = backend::jstr(j, "login");
    if (out.login.empty()) out.login = backend::jstr(j, "username");
    out.scopes    = resp->header("X-OAuth-Scopes");
    const auto rl = net::rate_limit_state(desc, *resp);
    if (rl.remaining || rl.limit || rl.reset_epoch) {
        output::RateLimit x;
        x.limit     = rl.limit;
        x.remaining = rl.remaining;
        if (rl.reset_epoch) x.reset_at = backend::format_epoch(*rl.reset_epoch);
        out.rate_limit = std::move(x);
    }
    return out;
}

// The install key beside the config (design §6.4): read when it exists, made and
// written (0600) when it does not. Nothing when neither works, and `problem`
// says which.
std::optional<vault::Key> ensure_key(const std::optional<std::filesystem::path>& path, std::string& problem) {
    if (!path) {
        problem = "no config location for the key file";
        return std::nullopt;
    }
    if (auto key = config::read_key(path, &problem)) return key;
    if (!problem.empty()) return std::nullopt;
    vault::Key key{};
    if (!vault::random_bytes(key)) {
        problem = "the system gave no random bytes for the key file";
        return std::nullopt;
    }
    if (!config::write_key(*path, key, problem)) return std::nullopt;
    return key;
}

// The config file's text, or a report; `text` is engaged only on success.
bool load_config_text(Invocation& inv, const Context& ctx, std::optional<std::string>& text) {
    const auto path = config::config_path(ctx.env);
    if (!path) return report(inv, backend::Error{backend::ErrCode::Config, "no config location", "set GITANY_CONFIG, or HOME"}), false;
    std::string problem;
    auto        t = config::read_config(*path, problem);
    if (!t && !problem.empty()) return report(inv, backend::Error{backend::ErrCode::Config, problem, "chmod 600 the file, or point GITANY_CONFIG elsewhere"}), false;
    text = t.value_or("");
    return true;
}

bool write_config_text(Invocation& inv, const Context& ctx, std::string_view text) {
    const auto path = config::config_path(ctx.env);
    std::string problem;
    if (!path || !config::write_config(*path, text, problem))
        return report(inv, backend::Error{backend::ErrCode::Config, problem.empty() ? "no config location" : problem, "check the config directory's permissions"}), false;
    return true;
}

std::string read_stdin_line() {
    std::string line;
    std::getline(std::cin, line);
    return line;
}

// ` (***7KxQ)`, to put after a token's mention; nothing for a token too short
// to hint.
std::string shown_hint(std::string_view token) {
    const auto hint = config::token_hint_of(token);
    return hint.empty() ? std::string() : std::format(" (***{})", hint);
}

// A token from stdin. A pipe is one line, as before. A person at a terminal
// is asked: the prompt goes to stderr (stdout stays the document's), the
// keystrokes are not echoed (mcpplibs.os.terminal's raw mode, where this
// program may change the terminal's mode), Enter ends the line, Backspace
// edits it, and Ctrl-C leaves — nothing, with an error already reported.
// The line under the prompt is the token's shadow and nothing else: `***` from
// the first character, then `***` with the last four from the twelfth — the
// hint `auth list` already shows — because the first suite showed nothing at
// all, and a person could not tell whether the paste had landed (2026-12-03).
// The scrollback keeps those four; the rest of the token never reaches it.
std::optional<std::string> read_token(Invocation& inv, std::string_view platform, std::string_view name) {
    if (!output::stdin_is_tty()) return read_stdin_line();
    std::print(std::cerr, "{}", sink_line(inv, std::format("token for {} ({}): paste, then Enter\n", platform, name)));
    std::string line;
    if (!os::terminal::foreground()) {
        line = read_stdin_line(); // the mode could not be changed: echoed, still one line
    } else if (auto raw = os::terminal::raw_mode::enter(); !raw) {
        line = read_stdin_line();
    } else {
        // Redrawn with a carriage return and blanks to the previous width: no
        // escape sequence, and a line of its own — a prompt that wraps under a
        // narrow terminal is redrawn wrongly by a carriage return.
        std::string shown;
        const auto draw = [&](std::string now) {
            std::print(std::cerr, "\r{:<{}}", now, shown.size());
            shown = std::move(now);
        };
        const auto show = [&] {
            const auto hint = config::token_hint_of(line);
            draw(line.empty() ? std::string() : "***" + hint);
        };
        for (int c = std::cin.get(); c != std::char_traits<char>::eof(); c = std::cin.get()) {
            if (c == '\n' || c == '\r') break;
            if (c == 0x03) { // Ctrl-C: in raw mode the interrupt is this program's keystroke
                std::print(std::cerr, "\n");
                report(inv, backend::Error{backend::ErrCode::Usage, "interrupted", "run the command again"});
                return std::nullopt;
            }
            if ((c == '\b' || c == 0x7f) && !line.empty()) {
                line.pop_back();
                show();
            } else if (c >= 0x20 && c != 0x7f) {
                line.push_back(static_cast<char>(c));
                show();
            }
        }
    }
    std::print(std::cerr, "\n");
    return line;
}

void flow_auth_list(Invocation& inv, Context& ctx) {
    nlohmann::json rows = nlohmann::json::array();
    for (const auto& a : ctx.accounts) rows.push_back(account_json(a));
    set_data(inv, "raw", std::move(rows));
    if (inv.format == output::Format::human) {
        inv.human_rendered = true;
        if (ctx.accounts.empty()) {
            inv.out_lines.push_back(sink_line(inv, "no accounts configured"));
            inv.out_lines.push_back(sink_line(inv, "remedy: set GITANY_TOKEN_<PLATFORM>, or run `gitany auth add <name> --platform <b> --token-stdin`"));
            return;
        }
        std::vector<std::vector<std::string>> table;
        for (const auto& a : ctx.accounts) {
            const auto* desc = backend::find(a.backend);
            table.push_back({a.name, a.source == config::Source::env ? "env" : "config", a.backend,
                             desc ? auth::effective_host(*desc, a) : a.host, a.user.empty() ? "-" : a.user,
                             a.is_default ? "true" : "false", a.token_hint.empty() ? token_state(a) : std::format("{} ***{}", token_state(a), a.token_hint)});
            if (!a.problem.empty()) warn(inv, a.problem);
        }
        for (auto& l : output::table(std::array<std::string, 7>{"name", "source", "platform", "host", "user", "default", "token"}, table, output::stdout_is_tty()))
            inv.out_lines.push_back(sink_line(inv, l));
    }
}

// `auth add <name> --platform B (--token-env VAR | --token-file PATH | --token-stdin) [--storage auto|keyring|vault]
// [--host H] [--default] [--verify]` — a terminal that names no source is asked for the token (read_token); a pipe must
// name one. A token gitany is given is kept where --storage says (gitany#26): by default in the system's keyring when it
// is there, else as a vault record, with the reason said.
void flow_auth_add(Invocation& inv, Context& ctx, const cl::ParsedArgs& p) {
    const auto name        = p.positional(0);
    const auto backend_id  = p.value("platform").value_or("");
    if (backend_id.empty())
        return report(inv, backend::Error{backend::ErrCode::Usage, "an account needs its platform: --platform " + platform_ids().substr(sizeof("platforms are: ") - 1),
                                          "pass --platform <platform>"});
    if (!backend::find(backend_id))
        return report(inv, unknown_platform(backend_id, ""));
    const auto  token_env   = p.value("token-env").value_or("");
    const auto  token_file  = p.value("token-file").value_or("");
    const bool  stdin_token = p.is_flag_set("token-stdin") || (token_env.empty() && token_file.empty() && output::stdin_is_tty());
    if (token_env.empty() && token_file.empty() && !stdin_token)
        return report(inv, backend::Error{backend::ErrCode::Usage, "no token source",
                                          "pass --token-env <VAR>, --token-file <PATH> or --token-stdin; a token on the command line is never accepted"});
    const auto storage_word = p.value("storage");
    const auto storage      = auth::storage_of(storage_word.value_or("auto"));
    if (!storage)
        return report(inv, backend::Error{backend::ErrCode::Usage, std::format("--storage '{}' is not auto, keyring or vault", *storage_word),
                                          "pass --storage auto (the keyring when it is there), keyring or vault"});
    if (storage_word && !stdin_token)
        return report(inv, backend::Error{backend::ErrCode::Usage, "--storage says where gitany keeps a token it is given; --token-env and --token-file name where the token already is",
                                          "drop --storage, or give the token with --token-stdin"});
    config::Account a;
    a.name       = name;
    a.backend    = backend_id;
    a.host       = p.value("host").value_or("");
    a.is_default = p.is_flag_set("default");
    if (stdin_token) {
        auto token = read_token(inv, backend_id, name);
        if (!token) return;
        a.token = std::move(*token);
        a.store = config::TokenStore::record;
        if (a.token.empty())
            return report(inv, backend::Error{backend::ErrCode::Usage, "stdin gave no token",
                                              output::stdin_is_tty() ? "paste the token after the prompt, then Enter" : "pipe the token into stdin"});
        inv.secrets.push_back(a.token);
    } else if (!token_env.empty()) a.token_env = token_env;
    else a.token_file = token_file;
    std::optional<std::string> text;
    if (!load_config_text(inv, ctx, text)) return;
    for (const auto& existing : config::parse(text.value_or("")).accounts)
        if (existing.name == name)
            return report(inv, backend::Error{backend::ErrCode::Config, std::format("account '{}' exists", name), "another name, or `gitany auth remove <name>`"});
    // --verify: who the token is, now; the login is remembered on the account
    std::string user;
    if (p.is_flag_set("verify")) {
        const auto* desc = backend::find(backend_id);
        auto header = auth::resolve_header(*desc, a, [&, process = auth::process_env()](std::string_view k) -> std::optional<std::string> {
            if (auto it = ctx.env.find(k); it != ctx.env.end() && !it->second.empty()) return it->second;
            return process(k); // a token-env names any variable of the process
        }, false, ctx.keyring);
        if (!header) return report(inv, header.error());
        auto pr = probe(inv, ctx.transport, *desc, *header, a);
        if (!pr.error.empty()) return report(inv, backend::Error{backend::ErrCode::Auth, std::format("the platform refused the token: {}", pr.error), "check the token, then run gitany auth add again"});
        user = pr.login;
        a.user = user;
    }
    // Where the token is kept: the keyring is written first, the config after,
    // and the entry is removed again if the config is not written.
    vault::Key  key{};
    auth::Placement placed;
    if (stdin_token) {
        auto where = auth::place_token(name, a.token, *storage, keyring_off(ctx), ctx.keyring);
        if (!where) return report(inv, where.error());
        placed = std::move(*where);
        if (placed.in_keyring) {
            a.token_keyring = placed.ref;
        } else {
            std::string problem;
            auto        made = ensure_key(config::key_path(ctx.env), problem);
            if (!made) return report(inv, backend::Error{backend::ErrCode::Config, problem, "check the config directory's permissions"});
            key = *made;
        }
        if (!placed.why_not.empty()) {
            const auto note = std::format("keyring: the token of '{}' is a vault record, not in the keyring — {} (`gitany auth migrate --to keyring` moves it there later)",
                                          name, placed.why_not);
            inv.meta.degradations.push_back(note);
            warn(inv, note);
        }
    }
    const auto forget = [&] {
        if (placed.in_keyring) (void)ctx.keyring.remove(placed.ref);
    };
    std::string problem;
    auto        updated = config::add_account(text.value_or(""), a, problem, key);
    if (!problem.empty()) {
        forget();
        return report(inv, backend::Error{backend::ErrCode::Config, problem, "another name, or `gitany auth remove <name>`"});
    }
    if (a.is_default) {
        const auto* desc = backend::find(backend_id);
        updated = config::set_default_account(updated, name, a.backend, a.host.empty() ? std::string(desc->web_host) : a.host, problem);
        if (!problem.empty()) {
            forget();
            return report(inv, backend::Error{backend::ErrCode::Config, problem, "run `gitany auth list`"});
        }
    }
    if (!write_config_text(inv, ctx, updated)) return forget();
    const std::string storage_now = !stdin_token ? (token_env.empty() ? "file" : "env") : placed.in_keyring ? "keyring" : "vault";
    set_data(inv, "raw", {{"name", name}, {"platform", backend_id}, {"host", a.host.empty() ? std::string(backend::find(backend_id)->web_host) : a.host},
                          {"user", user.empty() ? nlohmann::json(nullptr) : nlohmann::json(user)},
                          {"token", !stdin_token ? (token_env.empty() ? "file" : "env") : placed.in_keyring ? "keyring" : std::format("ga{}", vault::generation)},
                          {"storage", storage_now},
                          {"store", placed.in_keyring ? nlohmann::json(placed.store) : nlohmann::json(nullptr)}});
    inv.human_override = std::format("added account '{}' ({}){}{} — the token goes to https://{}/ with header '{}'", name, backend_id,
                                     !stdin_token ? "" : placed.in_keyring ? std::format(", the token in the {}{}", placed.store, shown_hint(a.token))
                                                                           : std::format(", the token as a vault record{}", shown_hint(a.token)),
                                     user.empty() ? "" : std::format(" — {}", user),
                                     auth::api_host(*backend::find(backend_id), a), auth::header_name_of(*backend::find(backend_id)));
}

void flow_auth_test(Invocation& inv, Context& ctx, const cl::ParsedArgs& p) {
    const bool all = p.is_flag_set("all");
    const auto name = p.positional(0).empty() ? p.value("account").value_or("") : p.positional(0);
    std::vector<const config::Account*> targets;
    if (all) for (const auto& a : ctx.accounts) targets.push_back(&a);
    else {
        auto one = auth::pick(ctx.accounts, name, "", "");
        if (!one) return report(inv, one.error());
        targets.push_back(*one);
    }
    nlohmann::json rows = nlohmann::json::array();
    bool            failed = false;
    backend::Error failure;        // the first failure's class is the one explained
    bool            unresolved = false; // it never reached the platform: the token itself is the problem
    for (const auto* a : targets) {
        const auto* desc = backend::find(a->backend);
        if (!desc) continue;
        auto tok = auth::resolve_header(*desc, *a, [&, process = auth::process_env()](std::string_view k) -> std::optional<std::string> {
            if (auto it = ctx.env.find(k); it != ctx.env.end() && !it->second.empty()) return it->second;
            return process(k); // a token-env names any variable of the process
        }, p.is_flag_set("allow-query-auth") && !inv.ci, ctx.keyring); // CI is the variable or --ci
        nlohmann::json x = account_json(*a);
        x["header"] = auth::header_name_of(*desc);
        if (!tok) {
            failed     = true;
            failure    = tok.error();
            unresolved = true;
            x["status"] = 0; x["error"] = tok.error().message;
            rows.push_back(std::move(x));
            continue;
        }
        inv.secrets.push_back(tok->secret);
        auto pr = probe(inv, ctx.transport, *desc, *tok, *a);
        x["status"] = pr.status;
        x["latency_ms"] = pr.ms;
        x["user"] = pr.login.empty() ? x["user"] : nlohmann::json(pr.login);
        x["scopes"] = pr.scopes.empty() ? nlohmann::json(nullptr) : nlohmann::json(pr.scopes);
        if (pr.rate_limit) { x["rate_limit"] = {{"limit", pr.rate_limit->limit ? nlohmann::json(*pr.rate_limit->limit) : nlohmann::json(nullptr)}, {"remaining", pr.rate_limit->remaining ? nlohmann::json(*pr.rate_limit->remaining) : nlohmann::json(nullptr)}, {"reset_at", pr.rate_limit->reset_at ? nlohmann::json(*pr.rate_limit->reset_at) : nlohmann::json(nullptr)}}; }
        else x["rate_limit"] = nullptr;
        if (!pr.error.empty()) { failed = true; x["error"] = pr.error; }
        if (!pr.error.empty()) failure = pr.failure;
        rows.push_back(std::move(x));
        // the login the platform stated is remembered on the file's account
        if (pr.error.empty() && !pr.login.empty() && a->source == config::Source::file) {
            std::optional<std::string> text;
            if (load_config_text(inv, ctx, text)) {
                std::string problem;
                auto updated = config::set_account_user(text.value_or(""), a->name, pr.login, problem);
                if (problem.empty()) write_config_text(inv, ctx, updated);
            }
        }
    }
    set_data(inv, "raw", std::move(rows));
    if (failed && failure.code == backend::ErrCode::Remote && failure.message.empty()) failure.message = "no answer";
    if (failed) {
        // the class is the platform's: a refused token is auth (3), a silent
        // host is remote (5) — never "auth" for a connection that never opened
        if (!inv.error)
            report(inv, unresolved ? failure
                                   : backend::Error{failure.code,
                                                    failure.code == backend::ErrCode::Auth      ? "a token was refused"
                                                    : failure.code == backend::ErrCode::RateLimit ? "the platform's rate limit answered"
                                                                                                   : "the platform did not answer",
                                                    "gitany auth test <name> shows the platform's answer"});
    }
    if (inv.format == output::Format::human) {
        inv.human_rendered = true;
        for (const auto& row : inv.data) {
            std::string line = std::format("{} {} {}: {}", row["name"].get<std::string>(), row["platform"].get<std::string>(), row["host"].get<std::string>(),
                                           row.value("status", 0) == 200 ? std::format("ok ({} ms, {})", row.value("latency_ms", 0), row["user"].is_string() ? row["user"].get<std::string>() : std::string()) : row.value("error", std::string()));
            inv.out_lines.push_back(sink_line(inv, line));
        }
    }
}

void flow_auth_use(Invocation& inv, Context& ctx, const std::string& name) {
    std::optional<std::string> text;
    if (!load_config_text(inv, ctx, text)) return;
    const config::Account* found = nullptr;
    for (const auto& a : ctx.accounts) if (a.name == name) found = &a;
    if (!found || found->source == config::Source::env) return report(inv, backend::Error{backend::ErrCode::Config, std::format("no account named '{}'", name), "run `gitany auth list`"});
    const auto* desc = backend::find(found->backend);
    const std::string host = found->host.empty() ? std::string(desc->web_host) : found->host;
    std::string problem;
    auto updated = config::set_default_account(text.value_or(""), name, found->backend, host, problem);
    if (!problem.empty()) return report(inv, backend::Error{backend::ErrCode::Config, problem, "run `gitany auth list`"});
    if (!write_config_text(inv, ctx, updated)) return;
    set_data(inv, "raw", {{"name", name}, {"platform", found->backend}, {"host", host}, {"default", true}});
    inv.human_override = std::format("default account for {} is now '{}' ({})", host, name, found->backend);
}

// The command a person runs to remove a keyring entry gitany could not: the
// system's own tool, for the system gitany runs upon (an image knows it when
// it is loaded).
std::string keyring_cleanup(std::string_view ref) {
    switch (os::host()) {
    case os::platform::windows: return std::format("cmdkey /delete:{}:{}", vault::keyring_service, ref);
    case os::platform::macos:   return std::format("security delete-generic-password -s {} -a {}", vault::keyring_service, ref);
    default:                    return std::format("secret-tool clear service {} username {}", vault::keyring_service, ref);
    }
}

void flow_auth_remove(Invocation& inv, Context& ctx, const cl::ParsedArgs& p) {
    const auto name = p.positional(0);
    if (!confirm(inv, p, std::format("remove account '{}'", name))) return;
    std::optional<std::string> text;
    if (!load_config_text(inv, ctx, text)) return;
    // the keyring's entry goes with the account (gitany#26)
    std::string ref;
    for (const auto& a : config::parse(text.value_or("")).accounts)
        if (a.name == name) ref = a.token_keyring;
    std::string problem;
    auto updated = config::remove_account(text.value_or(""), name, problem);
    if (!problem.empty()) return report(inv, backend::Error{backend::ErrCode::Config, problem, "run `gitany auth list`"});
    if (!write_config_text(inv, ctx, updated)) return;
    bool left = false;
    if (!ref.empty()) {
        if (const auto gone = ctx.keyring.remove(ref); !gone && gone.error().code != os::errc::not_found) {
            left = true;
            const auto note = std::format("keyring: the {} still holds {}/{} ({}); remove it with `{}`", vault::keyring_name(), vault::keyring_service, ref,
                                          gone.error().message(), keyring_cleanup(ref));
            inv.meta.degradations.push_back(note);
            warn(inv, note);
        }
    }
    set_data(inv, "raw", {{"name", name}, {"removed", true},
                          {"keyring", ref.empty() ? nlohmann::json(nullptr) : nlohmann::json({{"entry", std::format("{}/{}", vault::keyring_service, ref)}, {"removed", !left}})}});
    inv.human_override = std::format("removed account '{}'{}", name, ref.empty() ? "" : left ? " (its keyring entry is still there, see above)" : " and its keyring entry");
}

void flow_auth_rename(Invocation& inv, Context& ctx, const std::string& from, const std::string& to) {
    std::optional<std::string> text;
    if (!load_config_text(inv, ctx, text)) return;
    std::string problem;
    auto updated = config::rename_account(text.value_or(""), from, to, problem);
    if (!problem.empty()) return report(inv, backend::Error{backend::ErrCode::Config, problem, "run `gitany auth list`"});
    if (!write_config_text(inv, ctx, updated)) return;
    set_data(inv, "raw", {{"from", from}, {"to", to}});
    inv.human_override = std::format("account '{}' is now '{}'", from, to);
}

// `auth rotate <name> --token-stdin`: a new token for the same name — the
// default and the pool membership stay; the login is verified again.
void flow_auth_rotate(Invocation& inv, Context& ctx, const cl::ParsedArgs& p) {
    const auto name = p.positional(0);
    if (!p.is_flag_set("token-stdin") && !output::stdin_is_tty()) return report(inv, backend::Error{backend::ErrCode::Usage, "no token source", "pass --token-stdin"});
    const config::Account* found = nullptr;
    for (const auto& a : ctx.accounts)
        if (a.name == name) found = &a;
    if (!found || found->source == config::Source::env)
        return report(inv, backend::Error{backend::ErrCode::Config, std::format("no account named '{}'", name), "run `gitany auth list`"});
    auto given = read_token(inv, found->backend, name);
    if (!given) return;
    const std::string token = std::move(*given);
    if (token.empty()) return report(inv, backend::Error{backend::ErrCode::Usage, "stdin gave no token", "pipe the token into stdin"});
    inv.secrets.push_back(token);
    std::optional<std::string> text;
    if (!load_config_text(inv, ctx, text)) return;
    std::string problem;
    // A token kept in the keyring is written back there, under its reference;
    // any other becomes a vault record (gitany#26).
    const bool in_keyring = !found->token_keyring.empty();
    std::string record;
    if (!in_keyring) {
        auto key = ensure_key(config::key_path(ctx.env), problem);
        if (!key) return report(inv, backend::Error{backend::ErrCode::Config, problem, "check the config directory's permissions"});
        auto made = vault::encode(token, *key);
        if (!made) return report(inv, backend::Error{backend::ErrCode::Config, made.error().message, "check the key file"});
        record = std::move(*made);
    }
    // who the new token is, before it replaces the old one
    const auto*      desc = backend::find(found->backend);
    config::Account  fresh = *found;
    fresh.token       = token;
    fresh.token_env.clear();
    fresh.token_file.clear();
    fresh.store       = config::TokenStore::plain;
    auto header = auth::resolve_header(*desc, fresh, [](std::string_view) -> std::optional<std::string> { return std::nullopt; }, false);
    std::string user;
    if (!header) return report(inv, header.error());
    auto pr = probe(inv, ctx.transport, *desc, *header, fresh);
    if (!pr.error.empty()) return report(inv, backend::Error{backend::ErrCode::Auth, std::format("the platform refused the new token: {}", pr.error), "check the token, then rotate again"});
    user = pr.login;
    if (in_keyring)
        if (const auto put = ctx.keyring.put(found->token_keyring, token); !put)
            return report(inv, backend::Error{backend::ErrCode::Auth,
                                              std::format("the {} did not keep the new token of '{}': {}", vault::keyring_name(), name, auth::why_no_keyring(put.error())),
                                              auth::keyring_remedy(put.error()) + "; the old token is still the account's"});
    auto updated = in_keyring ? config::set_token_keyring(text.value_or(""), name, found->token_keyring, user, problem, config::token_hint_of(token))
                              : config::replace_token(text.value_or(""), name, record, user, problem, config::token_hint_of(token));
    if (!problem.empty()) return report(inv, backend::Error{backend::ErrCode::Config, problem, "run `gitany auth list`"});
    if (!write_config_text(inv, ctx, updated)) return;
    set_data(inv, "raw", {{"name", name}, {"user", user.empty() ? nlohmann::json(nullptr) : nlohmann::json(user)}});
    inv.human_override = std::format("rotated the token of '{}'{}{}", name, shown_hint(token), user.empty() ? "" : std::format(" ({})", user));
}

// `auth migrate` rewrites every plaintext token as a vault record (design §6.4).
// `auth migrate --to keyring|vault` moves the tokens gitany keeps, one account
// at a time (gitany#26): the new place is written first, the config after, and
// the old place is removed last; an account whose step fails stays as it was
// and is reported, and the others move. A token named by a variable or a file
// is not gitany's to move.
void flow_auth_migrate(Invocation& inv, Context& ctx, const cl::ParsedArgs& p) {
    std::optional<std::string> text;
    if (!load_config_text(inv, ctx, text)) return;
    if (!text) return report(inv, backend::Error{backend::ErrCode::Config, "no config file", "run `gitany auth add <name>` first"});
    std::string problem;
    const auto  to = p.value("to");
    if (!to) {
        auto key = ensure_key(config::key_path(ctx.env), problem);
        if (!key) return report(inv, backend::Error{backend::ErrCode::Config, problem, "check the config directory's permissions"});
        const auto [updated, moved] = config::migrate_tokens(*text, *key, problem);
        if (!problem.empty()) return report(inv, backend::Error{backend::ErrCode::Config, problem, "the file was left as it was"});
        if (moved == 0) {
            set_data(inv, "raw", {{"moved", 0}});
            inv.human_override = "nothing to migrate: no plaintext token in the file";
            return;
        }
        if (!write_config_text(inv, ctx, updated)) return;
        set_data(inv, "raw", {{"moved", static_cast<long>(moved)}});
        inv.human_override = std::format("{} token(s) rewritten as vault records", moved);
        return;
    }
    if (*to != "keyring" && *to != "vault")
        return report(inv, backend::Error{backend::ErrCode::Usage, std::format("--to '{}' is not keyring or vault", *to), "pass --to keyring or --to vault"});
    const bool to_keyring = *to == "keyring";
    std::optional<vault::Key> key;
    if (!to_keyring) {
        key = ensure_key(config::key_path(ctx.env), problem);
        if (!key) return report(inv, backend::Error{backend::ErrCode::Config, problem, "check the config directory's permissions"});
    }
    std::string updated = *text;
    nlohmann::json rows = nlohmann::json::array();
    std::vector<std::string> written;   // keyring entries this run wrote: removed again if the config is not written
    std::vector<std::string> leaving;   // keyring entries to remove once the config no longer names them
    std::vector<std::string> failed;
    for (const auto& a : ctx.accounts) {
        if (a.source != config::Source::file || !a.token_env.empty() || !a.token_file.empty()) continue;
        const bool there = !a.token_keyring.empty();
        if (there == to_keyring) continue;   // already where it is asked to be
        nlohmann::json row{{"name", a.name}, {"from", token_storage(a)}, {"to", *to}};
        std::string step_problem;
        if (to_keyring) {
            if (a.token.empty()) {
                row["moved"] = false;
                row["error"] = a.problem.empty() ? "no token to move" : a.problem;
                failed.push_back(a.name);
                rows.push_back(std::move(row));
                continue;
            }
            auto placed = auth::place_token(a.name, a.token, auth::Storage::keyring, keyring_off(ctx), ctx.keyring);
            if (!placed) {
                row["moved"] = false;
                row["error"] = placed.error().message;
                failed.push_back(a.name);
                rows.push_back(std::move(row));
                continue;
            }
            written.push_back(placed->ref);
            updated = config::set_token_keyring(updated, a.name, placed->ref, "", step_problem, config::token_hint_of(a.token));
        } else {
            auto secret = ctx.keyring.get(a.token_keyring);
            if (!secret) {
                row["moved"] = false;
                row["error"] = auth::keyring_unreadable(a, secret.error(), ctx.keyring).message;
                failed.push_back(a.name);
                rows.push_back(std::move(row));
                continue;
            }
            const std::string token(secret->view());
            inv.secrets.push_back(token);
            auto record = vault::encode(token, *key);
            if (!record) return report(inv, backend::Error{backend::ErrCode::Config, record.error().message, "check the key file"});
            leaving.push_back(a.token_keyring);
            updated = config::replace_token(updated, a.name, *record, "", step_problem, config::token_hint_of(token));
        }
        if (!step_problem.empty()) {
            for (const auto& ref : written) (void)ctx.keyring.remove(ref);
            return report(inv, backend::Error{backend::ErrCode::Config, step_problem, "the file was left as it was"});
        }
        row["moved"] = true;
        rows.push_back(std::move(row));
    }
    long moved = 0;
    for (const auto& r : rows) moved += r.value("moved", false) ? 1 : 0;
    if (moved > 0 && !write_config_text(inv, ctx, updated)) {
        for (const auto& ref : written) (void)ctx.keyring.remove(ref);
        return;
    }
    // the old places, once the config no longer names them
    for (const auto& ref : leaving)
        if (const auto gone = ctx.keyring.remove(ref); !gone && gone.error().code != os::errc::not_found) {
            const auto note = std::format("keyring: the {} still holds {}/{} ({}); remove it with `{}`", vault::keyring_name(), vault::keyring_service, ref,
                                          gone.error().message(), keyring_cleanup(ref));
            inv.meta.degradations.push_back(note);
            warn(inv, note);
        }
    set_data(inv, "raw", {{"to", *to}, {"moved", moved}, {"accounts", rows}});
    if (!failed.empty()) {
        std::string names;
        for (const auto& n : failed) names += (names.empty() ? "" : ", ") + n;
        const bool off = to_keyring && keyring_off(ctx);
        return report(inv, backend::Error{backend::ErrCode::Auth,
                                          std::format("{} account(s) stayed where they were: {} ({} moved)", failed.size(), names, moved),
                                          off ? "unset GITANY_KEYRING to use the keyring" : "the error of each is in the data (--output-format json); fix it and run the command again"});
    }
    inv.human_override = moved == 0 ? std::format("nothing to migrate: every token gitany keeps is in the {} already", to_keyring ? "keyring" : "vault")
                                    : std::format("{} token(s) moved to the {}", moved, to_keyring ? vault::keyring_name() : "vault");
}

// `auth token [--account A] [--show-token]`: the token itself, for a credential
// helper. A terminal that reads it is the common leak (scrollback, screen
// sharing), so a terminal needs --show-token; a pipe does not.
void flow_auth_token(Invocation& inv, Context& ctx, const cl::ParsedArgs& p) {
    if (output::stdout_is_tty() && !p.is_flag_set("show-token"))
        return report(inv, backend::Error{backend::ErrCode::Usage, "stdout is a terminal", "pipe the token into its consumer, or pass --show-token to print it anyway"});
    const auto name = p.positional(0).empty() ? p.value("account").value_or("") : p.positional(0); // `auth token <name>`, as `auth test <name>` takes it
    auto acc = auth::pick(ctx.accounts, name, "", "");
    if (!acc) return report(inv, acc.error());
    auto tok = auth::resolve_token(**acc, [&, process = auth::process_env()](std::string_view k) -> std::optional<std::string> {
        if (auto it = ctx.env.find(k); it != ctx.env.end() && !it->second.empty()) return it->second;
        return process(k); // a token-env names any variable of the process
    }, ctx.keyring);
    if (!tok) return report(inv, tok.error());
    if (inv.jq) return report(inv, backend::Error{backend::ErrCode::Usage, "--jq filters a document, and the token is not one", "drop --jq: the token is the answer"});
    output::write_stdout(*tok + "\n");
    // The token is the whole answer (a credential helper pipes it): no
    // envelope follows it, whatever --output-format said.
    inv.raw_answer = true;
}

// --- config ---------------------------------------------------------------------------------------

void flow_config_list(Invocation& inv, const Context& ctx) {
    nlohmann::json rows = nlohmann::json::array();
    // environment > config > default: what decided the value, as `config get` reads it
    const auto add = [&](std::string_view table, std::string_view key, std::string value, std::string_view env) {
        nlohmann::json x;
        const auto     name = std::format("{}.{}", table, key);
        x["key"]    = name;
        x["value"]  = std::move(value);
        x["source"] = !env.empty() && ctx.env.contains(std::string(env)) ? "environment"
                      : ctx.settings.stated.contains(name)              ? "config"
                                                                         : "default";
        rows.push_back(std::move(x));
    };
    const auto& s = ctx.settings;
    add("output", "format", s.output_format, "GITANY_OUTPUT_FORMAT");
    add("output", "time_format", s.time_format, "");
    add("output", "color", s.color, "NO_COLOR");
    add("defaults", "limit", std::to_string(s.limit), "");
    add("defaults", "max_pages", std::to_string(s.max_pages), "");
    add("defaults", "parallel", std::to_string(s.parallel), "GITANY_PARALLEL");
    add("defaults", "timeout", std::to_string(s.deadline_s), "GITANY_TIMEOUT");
    add("http", "timeout", std::to_string(s.timeout_s), "GITANY_HTTP_TIMEOUT");
    add("http", "retries", std::to_string(s.retries), "GITANY_HTTP_RETRIES");
    add("http", "tls_verify", s.tls_verify ? "true" : "false", "GITANY_TLS_VERIFY");
    set_data(inv, "raw", std::move(rows));
    if (inv.format == output::Format::human) {
        inv.human_rendered = true;
        std::vector<std::vector<std::string>> table;
        for (const auto& row : inv.data) table.push_back({row["key"].get<std::string>(), row["value"].get<std::string>(), row["source"].get<std::string>()});
        for (auto& l : output::table(std::array<std::string, 3>{"key", "value", "source"}, table, output::stdout_is_tty())) inv.out_lines.push_back(sink_line(inv, l));
    }
}

void flow_config_get(Invocation& inv, const Context& ctx, const std::string& key) {
    const auto dot = key.find('.');
    if (dot == std::string::npos) return report(inv, backend::Error{backend::ErrCode::Usage, std::format("'{}' is not <table>.<key>", key), "gitany config list shows the keys"});
    const auto table = key.substr(0, dot), name = key.substr(dot + 1);
    if (!config::key_info(table, name)) return report(inv, backend::Error{backend::ErrCode::Usage, std::format("unknown key '{}'", key), "gitany config list shows the keys"});
    std::string value;
    const auto& s = ctx.settings;
    if (table == "output" && name == "format") value = s.output_format;
    else if (table == "output" && name == "time_format") value = s.time_format;
    else if (table == "output" && name == "color") value = s.color;
    else if (table == "defaults" && name == "limit") value = std::to_string(s.limit);
    else if (table == "defaults" && name == "max_pages") value = std::to_string(s.max_pages);
    else if (table == "defaults" && name == "parallel") value = std::to_string(s.parallel);
    else if (table == "defaults" && name == "timeout") value = std::to_string(s.deadline_s);
    else if (table == "http" && name == "timeout") value = std::to_string(s.timeout_s);
    else if (table == "http" && name == "retries") value = std::to_string(s.retries);
    else if (table == "http" && name == "tls_verify") value = s.tls_verify ? "true" : "false";
    else return report(inv, backend::Error{backend::ErrCode::Usage, std::format("'{}' is read from [{}] directly", key, table), "gitany config list shows the keys"}); 
    set_data(inv, "raw", {{"key", key}, {"value", value}});
    inv.human_override = value;
}

void flow_config_set(Invocation& inv, Context& ctx, const std::string& key, const std::string& value) {
    const auto dot = key.find('.');
    if (dot == std::string::npos) return report(inv, backend::Error{backend::ErrCode::Usage, std::format("'{}' is not <table>.<key>", key), "gitany config list shows the keys"});
    const auto table = key.substr(0, dot), name = key.substr(dot + 1);
    const auto* info = config::key_info(table, name);
    if (!info) return report(inv, backend::Error{backend::ErrCode::Usage, std::format("unknown key '{}'", key), "gitany config list shows the keys"});
    const std::string type(info->type);
    if (type.starts_with("enum:")) {
        const std::string list(type.substr(5));
        bool ok = false;
        for (const auto part : std::views::split(list, ',')) ok = ok || value == std::string_view(part);
        if (!ok) return report(inv, backend::Error{backend::ErrCode::Usage, std::format("'{}' is not one of {}", value, list), std::format("gitany config set {} <{}>", key, list)}); 
    } else if (type == "integer") {
        if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos) return report(inv, backend::Error{backend::ErrCode::Usage, std::format("'{}' is not an integer", value), std::format("gitany config set {} N", key)}); 
    } else if (type == "boolean" && value != "true" && value != "false") return report(inv, backend::Error{backend::ErrCode::Usage, std::format("'{}' is not true or false", value), std::format("gitany config set {} true|false", key)}); 
    std::optional<std::string> text;
    if (!load_config_text(inv, ctx, text)) return;
    std::string problem;
    auto updated = config::set_setting(text.value_or(""), table, name, value, problem);
    if (!problem.empty()) return report(inv, backend::Error{backend::ErrCode::Config, problem, "the file was left as it was"});
    if (!write_config_text(inv, ctx, updated)) return;
    set_data(inv, "raw", {{"key", key}, {"value", value}});
    inv.human_override = std::format("{} = {}", key, value);
}

// --- backends -------------------------------------------------------------------------------------

void flow_platforms(Invocation& inv) {
    nlohmann::json rows = nlohmann::json::array();
    const auto&    l    = gitany::platform::loaded();
    for (const auto& d : backend::registry()) {
        nlohmann::json x;
        x["id"]          = d.id;
        x["source"]      = std::string(l.source_of(d.id));
        x["host"]        = d.web_host;
        x["auth_header"] = d.caps.auth_header;
        x["header_auth"] = d.caps.header_auth;
        x["hosts"]       = nlohmann::json::array();
        for (const auto h : d.hosts) x["hosts"].push_back(h);
        x["create_repo"] = d.caps.create_repo;
        x["delete_repo"] = d.caps.delete_repo;
        x["release_delete"] = d.caps.release_delete;
        auto b = backend::make(d.id);
        // what the platform serves and what it says it does not (design §4.3)
        x["verbs"]       = nlohmann::json::array();
        x["unsupported"] = nlohmann::json::array();
        x["planned"]     = nlohmann::json::array();
        for (const auto op : backend::ops_all) {
            const auto [state, reason] = b->support_of(op);
            const auto verb            = backend::to_string(op);
            if (state == backend::Support::supported) x["verbs"].push_back(verb);
            else {
                nlohmann::json d2;
                d2["verb"]   = verb;
                d2["reason"] = reason;
                (state == backend::Support::planned ? x["planned"] : x["unsupported"]).push_back(std::move(d2));
            }
        }
        x["page_styles"] = nlohmann::json::object();
        for (const auto& row : b->ops()) x["page_styles"][backend::to_string(row.op)] = static_cast<int>(row.page);
        x["rate_limit"]  = {{"remaining_header", d.rate_limit.remaining_header}, {"reset_header", d.rate_limit.reset_header}, {"default_rps", d.rate_limit.default_rps}};
        rows.push_back(std::move(x));
    }
    // the files that did not load (design §4.5): said here, nowhere else
    for (std::size_t i = 0; i < l.refused.size(); ++i) {
        nlohmann::json x;
        x["id"]     = l.refused_ids[i];
        x["source"] = "refused";
        x["problem"] = l.refused[i];
        rows.push_back(std::move(x));
    }
    set_data(inv, "raw", std::move(rows));
    if (inv.format == output::Format::human) {
        inv.human_rendered = true;
        for (const auto& row : inv.data) {
            if (row["source"] == "refused") {
                inv.out_lines.push_back(sink_line(inv, std::format("refused  {}: {}", row["id"].get<std::string>().empty() ? "(no id)" : row["id"].get<std::string>(), row["problem"].get<std::string>())));
                continue;
            }
            std::string verbs;
            for (const auto& v : row["verbs"]) verbs += (verbs.empty() ? "" : " ") + v.get<std::string>();
            inv.out_lines.push_back(sink_line(inv, std::format("{:<8} {}  header auth: {}  {}", row["id"].get<std::string>(), row["source"].get<std::string>(),
                                                               row["header_auth"].get<bool>() ? "verified" : "UNVERIFIED ('" + row["auth_header"].get<std::string>() + "', needs --allow-query-auth)", verbs)));
            for (const auto& u : row["unsupported"])
                inv.out_lines.push_back(sink_line(inv, std::format("{:<8} not served: {} — {}", "", u["verb"].get<std::string>(), u["reason"].get<std::string>())));
            for (const auto& u : row["planned"])
                inv.out_lines.push_back(sink_line(inv, std::format("{:<8} planned:   {} — {}", "", u["verb"].get<std::string>(), u["reason"].get<std::string>())));
        }
    }
}

// `platforms show <id>`: one platform as data — a built-in through the same
// grammar a file states (its text is what `serialize` writes), so the two
// kinds read alike.
void flow_platforms_show(Invocation& inv, const std::string& id) {
    std::string                              text;
    std::shared_ptr<const gitany::platform::File>    file;
    std::string                              source;
    if (backend::builtin(id)) {
        const auto  d = backend::find_builtin(id);
        const auto  b = backend::make(id);
        text   = gitany::platform::serialize(*d, b->ops(), b->support());
        file   = gitany::platform::File::read(text, id);
        source = "built-in";
    } else {
        for (const auto& e : backend::extensions())
            if (e.desc->id == id) {
                const auto b = e.make(e.desc->api_base); // the rows and the declarations as the file states them
                std::vector<std::string> hosts;
                for (const auto h : e.desc->hosts) hosts.emplace_back(h);
                file   = gitany::platform::File::read(gitany::platform::serialize(*e.desc, b->ops(), b->support(), hosts), id);
                source = gitany::platform::loaded().source_of(id);
            }
        if (!file) return report(inv, unknown_platform(id, ""));
        text = gitany::platform::serialize(file->desc(), file->rows(), file->support(), {file->hosts().begin(), file->hosts().end()});
    }
    set_data(inv, "raw", gitany::platform::to_json(*file, source));
    if (inv.format == output::Format::human) {
        inv.human_override = text;
    }
}

// `platforms validate <file>`: every rule, no network (design §4.5); exit 2 names the problems.
void flow_platforms_validate(Invocation& inv, const std::string& path) {
    const auto checked = gitany::platform::check(path);
    const auto& problems = checked.problems;
    nlohmann::json x{{"file", path}, {"problems", nlohmann::json::array()}};
    for (const auto& p : problems) x["problems"].push_back(p);
    if (problems.empty()) {
        x["id"] = checked.id;
        set_data(inv, "raw", std::move(x));
        inv.human_override = std::format("{}: ok (platform '{}'; gitany platforms add {} installs it)", path, checked.id, path);
        return;
    }
    set_data(inv, "raw", std::move(x));
    std::string joined;
    for (const auto& p : problems) joined += (joined.empty() ? "" : "; ") + p;
    report(inv, {backend::ErrCode::Usage, std::format("{}: {} problem{}", path, problems.size(), problems.size() == 1 ? "" : "s"), joined});
}

// `platforms add <file>`: checked, then installed as <home>/platforms/<id>.toml (0600).
void flow_platforms_add(Invocation& inv, const Context& ctx, const std::string& path) {
    auto to = gitany::platform::install(ctx.env, path);
    if (!to) return report(inv, to.error());
    set_data(inv, "raw", {{"file", path}, {"installed", to->string()}});
    inv.human_override = std::format("installed {} as {}", path, to->string());
}

// `platforms remove <id>`: the installed file; a built-in has none.
void flow_platforms_remove(Invocation& inv, Context& ctx, const cl::ParsedArgs& p, const std::string& id) {
    if (!confirm(inv, p, std::format("remove the platform file of '{}'", id))) return;
    auto done = gitany::platform::remove(ctx.env, id);
    if (!done) return report(inv, done.error());
    set_data(inv, "raw", {{"id", id}, {"removed", true}});
    inv.human_override = std::format("removed the platform file of '{}'", id);
}

// --- schema ---------------------------------------------------------------------------------------

void flow_schema(Invocation& inv, const cl::App& root, const std::string& command) {
    if (!command.empty()) {
        const auto dot = command.find('.');
        const auto* v  = dot == std::string::npos ? nullptr : schema::verb(command.substr(0, dot), command.substr(dot + 1));
        if (!v) return report(inv, backend::Error{backend::ErrCode::Usage, std::format("'{}' is not a resource command", command), "gitany schema lists them"});
        auto s = schema::output_schema(command);
        // the platforms that serve the verb: support is data, a file platform too (design §4.5)
        const backend::Op op = v->op != backend::Op::none ? v->op : schema::op_of(v->flow);
        nlohmann::json ids = nlohmann::json::array();
        for (const auto& d : backend::registry())
            if (auto b = backend::make(d.id); b->support_of(op).first == backend::Support::supported) ids.push_back(std::string(d.id));
        s["platforms"] = std::move(ids);
        set_data(inv, "raw", std::move(s));
        if (inv.format == output::Format::human) {
            // a human reads the field table, not the schema
            inv.human_rendered = true;
            const auto res = std::string(schema::shape_resource(v->shape));
            std::vector<std::vector<std::string>> table;
            for (const auto& f : output::fields_of(res))
                table.push_back({std::string(f.name), std::string(f.type), f.cls == output::Class::base ? "base" : "expand", std::string(f.doc)});
            for (auto& l : output::table(std::array<std::string, 4>{"name", "type", "class", "doc"}, table, output::stdout_is_tty()))
                inv.out_lines.push_back(sink_line(inv, l));
            if (res.empty()) inv.out_lines.push_back(sink_line(inv, std::format("{} answers: {}", command, v->shape)));
        }
        return;
    }
    auto tree = schema::command_tree(root, version);
    set_data(inv, "raw", std::move(tree));
    if (inv.format == output::Format::human) {
        inv.human_rendered = true;
        std::vector<std::vector<std::string>> table;
        for (const auto& noun : schema::catalog)
            for (const auto& v : noun.verbs)
                table.push_back({std::string(noun.name), std::string(v.name), std::string(v.shape), v.destructive ? "yes" : "-", v.dry_run ? "yes" : "-", std::string(v.doc)});
        for (auto& l : output::table(std::array<std::string, 6>{"noun", "verb", "shape", "--yes", "--dry-run", "what"}, table, output::stdout_is_tty()))
            inv.out_lines.push_back(sink_line(inv, l));
        inv.out_lines.push_back(sink_line(inv, "tool commands: alias, auth, config, platforms, schema, api, mirror, history, version, completion"));
    }
}

// --- api (design §3.4) ------------------------------------------------------------------------------

void flow_api(Invocation& inv, Context& ctx, const cl::ParsedArgs& p) {
    inv.meta.command = "api";
    Scoped           h(ctx.log, inv, "api");
    const auto       endpoint = p.positional(0);
    if (endpoint.empty()) return report(inv, backend::Error{backend::ErrCode::Usage, "required argument 'endpoint' missing", "pass a platform path: repos/{owner}/{repo}/releases"});

    // the platform and the account: -R's, else --platform's, else the default
    // account's
    target::Target tgt;
    bool           have_target = false;
    auto           t = resolve_target(inv, ctx, p, false);
    if (t && !t->owner.empty()) {
        tgt         = std::move(*t);
        have_target = true;
    } else if (p.option("repo") && !p.option("repo")->get().values.empty()) {
        return report(inv, t.error());
    } else if (const auto b = p.value("platform"); b && !b->empty()) {
        const auto* d = backend::find(*b);
        if (!d) return report(inv, unknown_platform(*b, ""));
        tgt.backend = *b;
        have_target = true;
    }
    Scope scope{have_target ? tgt.backend : "", have_target ? tgt.host : ""};
    auto r = resolve_account(inv, ctx, scope, p.value("account").value_or(""), p, have_target ? &tgt : nullptr);
    if (!r) {
        // --dry-run plans with header names and no credential (design §5.4): a missing
        // account or token is no obstacle when a target names the api_base —
        // the same rule the resource verbs run under.
        const auto code = r.error().code;
        if (!p.is_flag_set("dry-run") || !have_target ||
            (code != backend::ErrCode::Config && code != backend::ErrCode::Auth))
            return report(inv, r.error());
        auto d = resolve_without_account(inv, tgt, scope.backend);
        if (!d) return report(inv, d.error());
        r = std::move(d);
    }
    Resolved res = std::move(*r);
    if (!have_target) tgt = res.tgt; // the default account's platform
    tgt.api_base = res.tgt.api_base;

    // placeholders: the target's, then --placeholder name=value
    std::map<std::string, std::string, std::less<>> ph{{"owner", tgt.owner}, {"repo", tgt.repo}, {"fullpath", tgt.owner.empty() ? "" : backend::url_encode(tgt.owner + "/" + tgt.repo)},
                                                        {"branch", p.value("branch").value_or("")}, {"user", p.value("user").value_or("")}, {"id", p.value("id").value_or("")}};
    if (auto v = p.option("placeholder")) {
        for (const auto& spec : v->get().values) {
            const auto eq = spec.find('=');
            if (eq == std::string::npos) return report(inv, backend::Error{backend::ErrCode::Usage, std::format("--placeholder '{}' is not name=value", spec), "pass --placeholder name=value"}); 
            ph[spec.substr(0, eq)] = spec.substr(eq + 1);
        }
    }
    std::string path(endpoint);
    for (std::size_t i = 0; i < path.size();) {
        const auto open = path.find('{', i);
        if (open == std::string::npos) break;
        const auto close = path.find('}', open);
        if (close == std::string::npos) return report(inv, backend::Error{backend::ErrCode::Usage, std::format("'{}' has an unterminated placeholder", endpoint), "write {name}"}); 
        const std::string name = path.substr(open + 1, close - open - 1);
        const auto        it = ph.find(name);
        if (it == ph.end()) return report(inv, backend::Error{backend::ErrCode::Usage, std::format("unknown placeholder {{{}}}", name), "built-ins: {owner} {repo} {fullpath} {branch} {user} {id}; add --placeholder name=value"}); 
        path.replace(open, close - open + 1, name == "fullpath" ? it->second : backend::url_encode(it->second));
        i = open + it->second.size();
    }

    // fields: -F typed, -f raw, in the order given
    std::vector<std::pair<std::string, std::string>> fields; // name, json-encoded value (raw: a JSON string)
    bool raw_body_given = false;
    std::string body;
    if (auto v = p.option("field")) for (const auto& spec : v->get().values) fields.emplace_back(spec, "typed");
    if (auto v = p.option("raw-field")) for (const auto& spec : v->get().values) fields.emplace_back(spec, "raw");
    auto split_field = [](const std::string& spec) -> std::pair<std::string, std::string> {
        const auto eq = spec.find('=');
        return eq == std::string::npos ? std::pair{spec, ""} : std::pair{spec.substr(0, eq), spec.substr(eq + 1)};
    };
    std::string method = p.value("method").value_or(fields.empty() && !p.value("input") ? "GET" : "POST");
    std::string query;
    nlohmann::json json_body = nlohmann::json::object();
    bool           have_json = false;
    const bool     to_query = method == "GET" || method == "DELETE";
    for (const auto& [spec, kind] : fields) {
        auto [key, value] = split_field(spec);
        if (key.ends_with("[]")) key.resize(key.size() - 2);
        if (to_query) {
            if (!query.empty()) query += "&";
            query += backend::url_encode(key) + "=" + backend::url_encode(value);
            continue;
        }
        nlohmann::json v;
        if (kind == "raw") v = value;
        else {
            auto parsed = backend::parse_json(value);
            if (!parsed.is_discarded()) v = parsed;
            else if (value == "true") v = true;
            else if (value == "false") v = false;
            else if (value.starts_with('@')) {
                std::string text;
                if (value == "@-") { std::ostringstream all; all << std::cin.rdbuf(); text = all.str(); }
                else { auto t = core::read_file(value.substr(1)); if (!t) return report(inv, t.error()); text = *t; }
                v = text;
            } else v = value;
        }
        if (key.empty()) return report(inv, backend::Error{backend::ErrCode::Usage, std::format("field '{}' has no name", spec), "pass -f name=value"}); 
        if (!json_body.contains(key) || !json_body[key].is_array()) json_body[key] = json_body.contains(key) ? nlohmann::json::array({json_body[key]}) : nlohmann::json::array();
        if (json_body[key].is_array() && have_json && false) json_body[key].push_back(v);
        else json_body[key] = v;
        have_json = true;
    }
    if (const auto input = p.value("input")) {
        if (*input == "-") { std::ostringstream all; all << std::cin.rdbuf(); body = all.str(); }
        else { auto t = core::read_file(*input); if (!t) return report(inv, t.error()); body = *t; }
        raw_body_given = true;
    }
    backend::Request req;
    req.method = method;
    // The endpoint is relative to the platform's API base; starting with `//`,
    // it is from the host's root — a route under another version of the API
    // (gitcode's actions are /api/v8 beside a /api/v5 base) was out of reach.
    const auto authority = backend::url_authority(res.tgt.api_base);
    req.url    = path.starts_with("//") && authority
                     ? authority->scheme + "://" + authority->host + (authority->port.empty() ? std::string() : ":" + authority->port) + path.substr(1)
                     : res.tgt.api_base + (path.starts_with("/") ? path : "/" + path);
    if (!query.empty()) req.url += "?" + query;
    if (!raw_body_given && !have_json && !to_query) req.headers["Content-Type"] = "application/json";
    if (!raw_body_given && have_json) { req.body = json_body.dump(); req.headers["Content-Type"] = "application/json"; }
    else if (raw_body_given) {
        // the body --input read is the request's body (it was read and dropped: a PATCH
        // with --input reached the platform empty, "data cannot be null")
        req.body = std::move(body);
        if (!p.option("header")) req.headers["Content-Type"] = "application/json";
    }
    if (auto v = p.option("header")) {
        for (const auto& spec : v->get().values) {
            const auto colon = spec.find(':');
            if (colon == std::string::npos) return report(inv, backend::Error{backend::ErrCode::Usage, std::format("--header '{}' is not 'Name: value'", spec), "pass --header 'Name: value'"}); 
            std::string value = spec.substr(colon + 1);
            const auto first = value.find_first_not_of(' ');
            value            = first == std::string::npos ? "" : value.substr(first);
            if (std::ranges::equal(value, "")) return report(inv, backend::Error{backend::ErrCode::Usage, std::format("--header '{}' has an empty value", spec), "pass --header 'Name: value'"}); 
            req.headers[spec.substr(0, colon)] = value;
        }
    }
    // an absolute url reaches only the account's hosts (design §8.2)
    if (endpoint.starts_with("http://") || endpoint.starts_with("https://")) req.url = endpoint;
    if (p.is_flag_set("dry-run")) {
        set_data(inv, "requests", core::dry_run_data({req}, res.token));
        return;
    }
    const bool        paginate = p.is_flag_set("paginate") && method == "GET";
    const long        limit    = p.value_as<long>("limit").value_or(0);
    const std::string out_file = p.value("output-file").value_or("");
    nlohmann::json all = nlohmann::json::array();
    nlohmann::json single;
    bool           array_answer = false;
    long           count = 0;
    // A GET the platform answers with a redirect to its bytes (an artifact's
    // archive, a release asset by id, a log) is followed without the
    // credential (gitany#20, G2; design §4.2): the 3xx is the answer of the
    // authed hop, and the bytes come from the Location to --output-file.
    if (method == "GET") req.expect_redirect = true;
    for (long page = 0; ; ++page) {
        auto resp = net::send_authed(ctx.transport, res.token, req);
        if (!resp) return report(inv, resp.error());
        if (resp->status >= 300 && resp->status < 400) {
            const auto loc = resp->header("Location");
            if (loc.empty() || out_file.empty()) {
                // not followed with the credential; with --output-file the bytes are fetched without it
                auto e = net::classify(req, *resp);
                if (!loc.empty()) e.remedy = "a redirect is not followed with a credential: pass --output-file PATH to fetch what it names without it";
                return report(inv, e);
            }
            backend::Request dl;
            dl.method           = "GET";
            dl.url              = loc;
            dl.follow_redirects = true;
            const auto part = std::filesystem::path(out_file + ".part");
            auto       got  = net::download_plain(ctx.transport, res.token, dl, part);
            std::error_code ec;
            if (!got) {
                std::filesystem::remove(part, ec);
                return report(inv, got.error());
            }
            std::filesystem::rename(part, out_file, ec);
            if (ec) return report(inv, backend::Error{backend::ErrCode::Usage, std::format("cannot write {}: {}", out_file, ec.message()), "pass a writable path"});
            set_data(inv, "action", {{"action", "downloaded"}, {"file", out_file}, {"out", out_file}, {"bytes", static_cast<long long>(got->bytes)}, {"platform", res.b().id()}});
            return;
        }
        // an answer that stopped short of its body is not an answer (a GET was already read again for it)
        if (!resp->body_complete) return report(inv, backend::Error{backend::ErrCode::Remote, "truncated response", "retry"});
        const auto note_rate_limit = [&] {
            const auto rl = net::rate_limit_state(*res.desc, *resp);
            if (rl.remaining || rl.reset_epoch || rl.limit) {
                output::RateLimit x; x.limit = rl.limit; x.remaining = rl.remaining; if (rl.reset_epoch) x.reset_at = backend::format_epoch(*rl.reset_epoch);
                inv.meta.rate_limit = std::move(x);
            }
        };
        // --include: the status line and the headers as the platform sent
        // them, before the body — through the boundary like every other byte
        if (inv.include) {
            std::string head = std::format("HTTP/1.1 {}\r\n", resp->status);
            for (const auto& [k, v] : resp->headers) head += std::format("{}: {}\r\n", k, v);
            head += "\r\n";
            output::write_stdout(sink_line(inv, head));
        }
        // an archive, an image: the bytes go to a file, never through the text
        // boundary on stdout (design §3.4)
        const bool binary = resp->body.find('\0') != std::string::npos;
        if (!out_file.empty()) {
            std::ofstream out(out_file, std::ios::binary | std::ios::trunc);
            if (!out) return report(inv, backend::Error{backend::ErrCode::Usage, std::format("cannot write {}", out_file), "pass a writable path"});
            out.write(resp->body.data(), static_cast<std::streamsize>(resp->body.size()));
            out.close();
            if (!out) return report(inv, backend::Error{backend::ErrCode::Remote, std::format("writing {} failed", out_file), "check the disk"});
            set_data(inv, "action", {{"action", "downloaded"}, {"file", out_file}, {"out", out_file}, {"bytes", static_cast<long>(resp->body.size())}, {"platform", res.b().id()}});
            return;
        }
        if (binary)
            return report(inv, backend::Error{backend::ErrCode::Usage, "the answer is binary: it does not go to stdout",
                                              "pass --output-file PATH, or use `gitany asset download`"});
        // a 2xx that carries no body at all (a repository dispatch answers 204) succeeded:
        // the status is the whole answer, and `data` is null — not "not JSON" (gitany#25, #12).
        // The typed verbs have always read an empty acknowledgement this way (core::parse).
        if (resp->body.find_first_not_of(" \t\r\n") == std::string::npos) {
            note_rate_limit();
            single = nlohmann::json();
            break;
        }
        auto j = backend::parse_json(resp->body);
        if (j.is_discarded()) {
            // not JSON: the bytes, through the boundary, as raw
            if (inv.format != output::Format::raw && inv.format != output::Format::human) return report(inv, backend::Error{backend::ErrCode::Remote, "the platform's answer is not JSON", "--output-format raw prints it"}); 
            inv.out_lines.push_back(sink_line(inv, resp->body));
            return;
        }
        if (inv.format == output::Format::raw) { inv.out_lines.push_back(sink_line(inv, resp->body)); return; }
        note_rate_limit();
        if (j.is_array()) {
            array_answer = true;
            for (auto& item : j) {
                if (inv.format == output::Format::ndjson) {
                    auto rec = output::item_record(item);
                    output::sanitize(rec, inv.secrets);
                    inv.records.push_back(rec.dump());
                }
                all.push_back(std::move(item));
                ++count;
            }
        } else {
            single = std::move(j);
            if (inv.format == output::Format::ndjson) { auto rec = output::item_record(single); output::sanitize(rec, inv.secrets); inv.records.push_back(rec.dump()); }
            break;
        }
        if (!paginate) break;
        const auto link = resp->header("Link");
        if (link.find("rel=\"next\"") == std::string::npos) break;
        if (limit > 0 && count >= limit) break;
        // the next page: the Link header names it; the credential stays on this host
        const auto next = link.find("<");
        const auto end = link.find(">", next);
        if (next == std::string::npos || end == std::string::npos) break;
        std::string url = link.substr(next + 1, end - next - 1);
        if (net::host_of(url) != net::host_of(req.url)) break;
        req.url = url;
    }
    if (array_answer && limit > 0 && all.size() > static_cast<std::size_t>(limit)) all.erase(all.begin() + static_cast<long>(limit), all.end());
    inv.meta.target = have_target ? nlohmann::json{{"owner", tgt.owner}, {"repo", tgt.repo}} : nlohmann::json(nullptr);
    set_data(inv, "raw", array_answer ? std::move(all) : std::move(single));
    if (inv.format == output::Format::human && inv.data.is_array()) {
        for (const auto& item : inv.data) inv.out_lines.push_back(sink_line(inv, item.is_object() ? item.dump() : output::human_value(item)));
        inv.human_rendered = true;
    }
}

// --- mirror ---------------------------------------------------------------------------------------

// The step's fixed part, as the summary states it.
nlohmann::json step_json(const core::MirrorStep& step, std::size_t index) {
    nlohmann::json s;
    s["index"]   = static_cast<long>(index);
    s["op"]      = step.verify_only ? (step.file.empty() ? "release.get" : "asset.verify")
                   : step.file.empty() ? "release.create" : step.local_path.empty() ? "asset.verify" : "asset.upload";
    s["platform"] = step.backend;
    s["target"]  = {{"owner", step.org}, {"repo", step.repo}, {"tag", step.tag}};
    if (!step.file.empty()) s["file"] = step.file;
    return s;
}

// The exit of a failed step by its class name, and the precedence the batch's
// exit follows (design §5.2): 6 > 3 > 4 > 2 > 5 > 7 > 8, internal last.
int class_exit(const std::string& kind) {
    if (kind == "auth") return 3;
    if (kind == "rate_limit") return 4;
    if (kind == "not_found") return 7;
    if (kind == "conflict") return 8;
    if (kind == "verify") return 6;
    if (kind == "usage" || kind == "config") return 2;
    if (kind == "internal") return 1;
    return 5;
}
int rank(int exit) {
    switch (exit) {
    case 6: return 7;
    case 3: return 6;
    case 4: return 5;
    case 2: return 4;
    case 5: return 3;
    case 7: return 2;
    case 8: return 1;
    case 1: return 0;
    }
    return 0;
}

// The plan's steps run on the pool (design §7): every step names a platform,
// maybe a host, an account or a pool; the accounts become slots with a token
// bucket each and the steps become jobs — a 429 on one account moves its
// steps to another, a 401 retires it for the run, and every step lands in the
// summary whatever its outcome. `after` orders steps that must wait for
// others (a release before its assets); steps without it start together.
void flow_mirror(Invocation& inv, Context& ctx, const cl::ParsedArgs& p) {
    Scoped h(ctx.log, inv, "mirror");
    const auto plan_path = p.value("plan").value_or("");
    if (plan_path.empty()) return report(inv, backend::Error{backend::ErrCode::Usage, "required option --plan missing", "pass --plan plan.json"});
    auto text = core::read_file(plan_path);
    if (!text) return report(inv, text.error());
    auto steps = core::parse_plan(*text);
    if (!steps) return report(inv, steps.error());
    const bool replace_all = p.is_flag_set("replace");
    const bool verify_only = p.is_flag_set("verify");
    if (verify_only && replace_all)
        return report(inv, backend::Error{backend::ErrCode::Usage, "--verify only reads: it replaces nothing", "drop --replace, or drop --verify"});
    for (auto& step : *steps) {
        if (!step.replace_set) step.replace = replace_all;
        step.verify_only = verify_only;
    }
    const bool dry_run = p.is_flag_set("dry-run");
    inv.meta.dry_run   = dry_run;
    if (steps->empty()) return report(inv, backend::Error{backend::ErrCode::Usage, "the plan names no step", "a plan entry names platform, org, repo and tag"});
    const auto        pool_name = p.value("pool").value_or("");
    const std::size_t parallel  = static_cast<std::size_t>(std::max<long>(1, p.value_as<long>("parallel").value_or(ctx.settings.parallel)));
    const bool        fail_fast = p.is_flag_set("fail-fast");

    // One resolved account per name, built before the pool starts: the secrets
    // the boundary masks by value must all be known by then.
    std::map<std::string, Resolved, std::less<>>             resolved;
    std::vector<std::vector<std::string>>                    eligible(steps->size());
    std::vector<std::optional<std::string>>                  refused(steps->size()); // why a step cannot run at all
    for (std::size_t i = 0; i < steps->size(); ++i) {
        const auto& step = (*steps)[i];
        if (!backend::find(step.backend)) {
            refused[i] = std::format("unknown platform '{}'{}", step.backend, refusal_hint(step.backend));
            continue;
        }
        // the scope: the step's platform and its host when it names one
        backend::Result<std::vector<const config::Account*>> names = std::unexpected(backend::Error{});
        if (!step.account.empty()) {
            auto one = auth::pick(ctx.accounts, step.account, step.backend, step.host);
            if (!one) names = std::unexpected(one.error());
            else names = std::vector{static_cast<const config::Account*>(*one)};
        } else if (!step.pool.empty() || !pool_name.empty()) {
            // a pool: its accounts of the scope (design §6.1), never a silent fallback
            names = auth::pool(ctx.accounts, ctx.pools, step.pool.empty() ? pool_name : step.pool, step.backend, step.host);
        } else {
            auto one = auth::pick(ctx.accounts, "", step.backend, step.host); // the scope's default
            if (!one) names = std::unexpected(one.error());
            else names = std::vector{static_cast<const config::Account*>(*one)};
        }
        if (!names) {
            refused[i] = names.error().message;
            continue;
        }
        for (const auto* acc : *names) {
            eligible[i].push_back(acc->name);
            if (resolved.contains(acc->name)) continue;
            auto r = resolve_account(inv, ctx, Scope{acc->backend, acc->host}, acc->name, p, nullptr);
            if (!r) return report(inv, r.error());
            resolved.emplace(acc->name, std::move(*r));
        }
    }
    // the summary names each step's account; the envelope's meta names no single one
    inv.meta.account.clear();
    inv.meta.backend.clear();
    inv.meta.host.clear();
    nlohmann::json out = nlohmann::json::array();
    bool            any_refused = false;
    for (std::size_t i = 0; i < steps->size(); ++i) {
        nlohmann::json s = step_json((*steps)[i], i);
        if (refused[i]) {
            // A step that cannot run is refused under --dry-run too: calling
            // it planned would hide why, and the rehearsal
            // would say ok of a plan that cannot run.
            any_refused   = true;
            s["ok"]       = false;
            s["status"]   = "failed";
            s["detail"]   = *refused[i];
            s["result"]   = "failed";
            s["account"]  = "";
            s["error"]    = {{"kind", "config"}, {"message", *refused[i]}};
        } else if (dry_run) {
            s["ok"] = true; s["status"] = "ok"; s["detail"] = "planned"; s["result"] = "planned";
            s["account"] = eligible[i].empty() ? "" : eligible[i].front();
        } else {
            s["status"] = "pending";
        }
        out.push_back(std::move(s));
    }
    if (dry_run) {
        if (any_refused)
            report(inv, backend::Error{backend::ErrCode::Config, "a step of the plan cannot run", "each refused step's detail says why"});
        return set_data(inv, "steps", {{"steps", std::move(out)}});
    }

    // The slots: one per resolved account, its bucket from the platform's facts.
    std::vector<pool::Slot> slots;
    for (const auto& [name, r] : resolved) {
        pool::Slot slot;
        slot.id    = name;
        slot.scope = r.token.backend + "/" + name;
        slot.rps   = r.desc->rate_limit.default_rps;
        slot.burst = r.desc->rate_limit.burst;
        slots.push_back(std::move(slot));
    }
    // A job may use any account eligible for its step: the pool matches a job
    // to slots by scope, so a step's eligible set becomes its job's scope
    // through one slot per (account, eligible set) — the same account in two
    // sets is two slots with two buckets, which admits a little more than one.
    std::map<std::string, std::string, std::less<>> scope_of; // joined eligible set -> scope id
    for (const auto& names : eligible) {
        std::string key;
        for (const auto& n : names) key += (key.empty() ? "" : ",") + n;
        if (!scope_of.contains(key)) scope_of[key] = "set:" + std::to_string(scope_of.size());
    }
    std::vector<pool::Slot> all_slots = slots;
    for (const auto& [key, scope] : scope_of) {
        std::vector<std::string> names;
        for (const auto& part : std::views::split(key, ',')) names.emplace_back(part.begin(), part.end());
        for (const auto& n : names) {
            const auto& r = resolved.at(n);
            pool::Slot copy;
            copy.id    = n;
            copy.scope = scope;
            copy.rps   = r.desc->rate_limit.default_rps;
            copy.burst = r.desc->rate_limit.burst;
            all_slots.push_back(std::move(copy));
        }
    }

    std::vector<std::string> detail(steps->size());
    std::vector<char>        done(steps->size(), 0);
    bool                     any_failed = false;
    std::mutex               guard; // the pool's callbacks come from worker threads
    pool::Options            opts;
    opts.parallel = parallel;
    opts.retries  = 0; // a step creates, uploads or verifies: the pool never repeats one
    opts.on_event = [&](const pool::Event& e) {
        std::lock_guard lock(guard);
        nlohmann::json f;
        f["job"]      = e.job;
        f["account"]  = e.slot;
        f["attempt"]  = e.attempt;
        f["reason"]   = e.reason;
        f["after_ms"] = static_cast<long>(e.after.count());
        const char* name = e.kind == pool::Event::Kind::retry        ? "retry"
                         : e.kind == pool::Event::Kind::cooldown     ? "account.cooldown"
                         : e.kind == pool::Event::Kind::invalid      ? "account.invalid"
                         : e.kind == pool::Event::Kind::requeue      ? "account.requeue"
                         : e.kind == pool::Event::Kind::start        ? "step.start"
                                                                       : "step.done";
        event(inv, name, f);
    };
    // Steps run in waves: a step with `after` waits for that step, the others
    // start at once. Under --fail-fast a failed wave stops the next; without
    // it every wave runs and every step is reported.
    for (std::size_t wave = 0; wave <= steps->size(); ++wave) {
        std::vector<std::size_t> ready;
        for (std::size_t i = 0; i < steps->size(); ++i) {
            if (done[i] || out[i]["status"] != "pending") continue;
            const long after = (*steps)[i].after;
            if (after >= 0 && (static_cast<std::size_t>(after) >= steps->size() || !done[static_cast<std::size_t>(after)])) continue;
            ready.push_back(i);
        }
        if (ready.empty()) break;
        std::vector<pool::Job> jobs;
        for (const auto i : ready) {
            std::string key;
            for (const auto& n : eligible[i]) key += (key.empty() ? "" : ",") + n;
            pool::Job j;
            j.id         = static_cast<int>(i);
            j.scope      = scope_of.at(key);
            j.idempotent = false;
            const auto&  step = (*steps)[i];
            j.run = [&, step, i](const pool::Slot& slot) -> backend::Result<std::monostate> {
                net::RetryPolicy none{}; // the pool owns a job's retries: none inside the job
                none.retries = 0;
                net::retry_policy() = none;
                const auto it = resolved.find(slot.id);
                if (it == resolved.end()) return std::unexpected(backend::Error{backend::ErrCode::Internal, "a slot without an account", "this is a bug"});
                auto run = core::run_step(ctx.transport, it->second.b(), it->second.token, step);
                std::lock_guard lock(guard);
                if (!run) {
                    detail[i] = run.error().message;
                    return std::unexpected(run.error());
                }
                detail[i] = *run;
                return std::monostate{};
            };
            jobs.push_back(std::move(j));
        }
        auto report = pool::run(all_slots, std::move(jobs), opts);
        std::lock_guard lock(guard);
        for (const auto& st : report.steps) {
            const auto i = static_cast<std::size_t>(st.id);
            done[i]         = 1;
            out[i]["account"] = st.slot;
            out[i]["ok"]      = st.outcome.has_value();
            out[i]["status"]  = st.outcome ? "ok" : "failed";
            out[i]["detail"]  = st.outcome ? detail[i] : detail[i].empty() ? st.outcome.error().message : detail[i];
            // what happened to the asset, one word (gitany#21): uploaded | unchanged | replaced |
            // verified | ensured | exists on success; conflict | failed otherwise
            out[i]["result"]  = !st.outcome                                     ? (st.outcome.error().code == backend::ErrCode::Conflict ? "conflict" : "failed")
                                : detail[i].starts_with("verified")            ? "verified"
                                : detail[i] == "release ensured"               ? "ensured"
                                : detail[i] == "release exists"                ? "exists"
                                                                               : detail[i];
            if (!st.outcome) {
                out[i]["error"] = {{"kind", output::kind_name(st.outcome.error().code)}, {"message", st.outcome.error().message}, {"http", st.outcome.error().http}};
                any_failed = true;
                err(inv, std::format("step {}: {}", i, out[i]["detail"].get<std::string>()));
            }
        }
        if (any_failed && fail_fast) break;
    }
    int worst = 0;
    for (std::size_t i = 0; i < steps->size(); ++i) {
        if (out[i]["status"] == "pending") {
            out[i]["ok"] = false; out[i]["status"] = "skipped"; out[i]["detail"] = "not run: --fail-fast, or the step it follows failed"; out[i]["account"] = "";
            out[i]["result"] = "skipped";
            continue;
        }
        if (out[i]["status"] == "failed") {
            const int exit = out[i].contains("error") ? class_exit(out[i]["error"]["kind"].get<std::string>()) : 5;
            if (rank(exit) > rank(worst)) worst = exit;
        }
    }
    set_data(inv, "steps", {{"steps", std::move(out)}});
    inv.exit_code = worst;
}

// --- doctor (gitany#21, U4) ------------------------------------------------------------------------

// What a first diagnosis needs, on any system: the version, the home and its
// config (and whether a reader other than the owner can open it), the accounts
// by name and source (never a token), the proxy as it is displayed, the roots,
// the system's keyring (gitany#26), and a timed credential-free GET of each
// built-in platform's API.
void flow_doctor(Invocation& inv, Context& ctx) {
    nlohmann::json d;
    d["version"] = std::string(version);
    d["home"]    = config::home_dir(ctx.env).value_or(std::filesystem::path{}).string();
    if (const auto path = config::config_path(ctx.env)) {
        std::error_code ec;
        const bool exists = std::filesystem::exists(*path, ec);
        nlohmann::json c{{"path", path->string()}, {"exists", exists}};
        if (exists) {
            const auto perms = std::filesystem::status(*path, ec).permissions();
            using std::filesystem::perms;
            c["private"] = (perms & (perms::group_all | perms::others_all)) == perms::none;
        }
        d["config"] = std::move(c);
    }
    nlohmann::json accounts = nlohmann::json::array();
    for (const auto& a : ctx.accounts)
        accounts.push_back({{"name", a.name}, {"platform", a.backend}, {"source", a.source == config::Source::env ? "env" : "config"}, {"default", a.is_default}});
    d["accounts"] = std::move(accounts);
    std::string proxy;
    for (const std::string_view name : {"HTTPS_PROXY", "https_proxy", "ALL_PROXY", "all_proxy"})
        if (const auto it = ctx.env.find(std::string(name)); it != ctx.env.end() && !it->second.empty()) {
            proxy = std::format("{} (from {})", sanitize::redact_url(it->second), name);
            break;
        }
    if (proxy.empty() && !ctx.settings.proxy.empty()) proxy = sanitize::redact_url(ctx.settings.proxy) + " (from [http] proxy)";
    d["proxy"] = proxy.empty() ? nlohmann::json(nullptr) : nlohmann::json(proxy);
    const auto roots = os::env::get("SSL_CERT_FILE");
    d["roots"] = roots && !roots->empty() ? nlohmann::json(std::format("SSL_CERT_FILE={}", *roots)) : nlohmann::json("the system's");
    d["timeout"] = {{"idle_s", ctx.settings.timeout_s}, {"command_s", inv.deadline_s}};
    // Each platform's API root, read once (a diagnostic says what happens now, so no retry) and all
    // at once: the slowest host bounds the wait, not the sum of every host's retries. Measured
    // 2026-12-06 on a Windows runner, where no name resolved for the ok image: four hosts, each tried
    // four times to the 30 s idle bound, held `self doctor` for nine minutes.
    const auto platforms = backend::builtins();
    std::vector<nlohmann::json> rows(std::ranges::size(platforms));
    {
        std::vector<std::jthread> probes;
        std::size_t i = 0;
        for (const auto& desc : platforms) {
            probes.emplace_back([&ctx, &rows, i, base = std::string(desc.api_base), id = std::string(desc.id)] {
                backend::Request r;
                r.method = "GET";
                r.url    = base + (base.ends_with('/') ? "" : "/");
                const auto began = std::chrono::steady_clock::now();
                auto       got   = ctx.transport.send(r);
                const auto ms    = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
                // any answer is reach: the platform's API root may answer 404 or 401 to a bare GET
                const int status = got ? got->status : got.error().http;
                rows[i] = {{"platform", id}, {"url", r.url}, {"reached", status != 0}, {"status", status}, {"ms", static_cast<long>(ms)},
                           {"error", got || status != 0 ? nlohmann::json(nullptr) : nlohmann::json(got.error().message)},
                           {"remedy", got || status != 0 || got.error().remedy.empty() ? nlohmann::json(nullptr) : nlohmann::json(got.error().remedy)}};
            });
            ++i;
        }
    }
    nlohmann::json reach = nlohmann::json::array();
    for (auto& row : rows) reach.push_back(std::move(row));
    // An ok image reads the name servers from /etc/resolv.conf and the roots from /etc/ssl. On
    // Windows the runner supplies them from okrun 0.7.5 (openkal-windows 0.23.4, written from the
    // system's own); under an older runner there is no /etc, the C library's resolver asks a name
    // server at 127.0.0.1 and the TLS client finds no roots (mcpplibs/openkal#73). Said when nothing
    // was reached and the image has no /etc/resolv.conf: with one, the rows' reasons are the answer.
    d["reach_note"] = nullptr;
    if constexpr (os::is_openkal)
        if (os::host() == os::platform::windows && std::ranges::none_of(reach, [](const nlohmann::json& x) { return x["reached"].get<bool>(); })) {
            std::error_code ec;
            if (!std::filesystem::is_regular_file("/etc/resolv.conf", ec))
                d["reach_note"] = "this ok image reads the name servers from /etc/resolv.conf and the roots from /etc/ssl, which the "
                                  "runner supplies on Windows from okrun 0.7.5 (mcpplibs/openkal#73): update it with `xlings install okrun`";
        }
    d["reach"] = std::move(reach);
    // The system's keyring (gitany#26): which, whether gitany can use it now and
    // why not, and whether each account that keeps its token there has its
    // entry --- its length asked, never its bytes.
    {
        nlohmann::json k{{"store", std::string(vault::keyring_name())}, {"switched_off", keyring_off(ctx)}};
        const auto there = ctx.keyring.available();
        k["available"] = there.has_value();
        k["why"]       = there ? nlohmann::json(nullptr) : nlohmann::json(auth::why_no_keyring(there.error()));
        nlohmann::json entries = nlohmann::json::array();
        for (const auto& a : ctx.accounts) {
            if (a.token_keyring.empty()) continue;
            nlohmann::json e{{"account", a.name}, {"entry", std::format("{}/{}", vault::keyring_service, a.token_keyring)}};
            if (!there) e["present"] = nullptr;
            else if (const auto n = ctx.keyring.length(a.token_keyring)) e["present"] = true;
            else {
                e["present"] = n.error().code == os::errc::not_found ? nlohmann::json(false) : nlohmann::json(nullptr);
                if (n.error().code != os::errc::not_found) e["error"] = n.error().message();
            }
            entries.push_back(std::move(e));
        }
        k["entries"] = std::move(entries);
        d["keyring"] = std::move(k);
    }
    set_data(inv, "raw", d);
    if (inv.format == output::Format::human) {
        inv.human_rendered = true;
        inv.out_lines.push_back(sink_line(inv, std::format("gitany {}  home {}", version, d["home"].get<std::string>())));
        if (d.contains("config"))
            inv.out_lines.push_back(sink_line(inv, std::format("config {} {}{}", d["config"]["path"].get<std::string>(),
                                                               d["config"]["exists"].get<bool>() ? "exists" : "absent",
                                                               d["config"].value("private", true) ? "" : " — readable by others: chmod 600 it")));
        inv.out_lines.push_back(sink_line(inv, std::format("accounts {}  proxy {}  roots {}", d["accounts"].size(),
                                                           proxy.empty() ? "none" : proxy, d["roots"].get<std::string>())));
        const auto& k = d["keyring"];
        inv.out_lines.push_back(sink_line(inv, std::format("keyring {} {}{}", k["store"].get<std::string>(),
                                                           k["available"].get<bool>() ? "available" : "unavailable: " + k["why"].get<std::string>(),
                                                           k["switched_off"].get<bool>() ? " (GITANY_KEYRING=off: new tokens go to the vault)" : "")));
        for (const auto& e : k["entries"])
            inv.out_lines.push_back(sink_line(inv, std::format("  {} {} {}", e["account"].get<std::string>(), e["entry"].get<std::string>(),
                                                               e["present"].is_null() ? "unknown" : e["present"].get<bool>() ? "present" : "ABSENT")));
        for (const auto& x : d["reach"])
            inv.out_lines.push_back(sink_line(inv, std::format("{:<8} {}  {} ms{}", x["platform"].get<std::string>(),
                                                               x["reached"].get<bool>() ? "reached" : "UNREACHED", x["ms"].get<long>(),
                                                               x["error"].is_string() ? "  " + x["error"].get<std::string>() : std::string())));
        if (d["reach_note"].is_string()) inv.out_lines.push_back(sink_line(inv, "note: " + d["reach_note"].get<std::string>()));
    }
}

// --- history --------------------------------------------------------------------------------------

void flow_history(Invocation& inv, Context& ctx, const cl::ParsedArgs& p) {
    const auto path = config::history_path(ctx.env);
    if (!path) return report(inv, backend::Error{backend::ErrCode::Config, "no config location", "set GITANY_CONFIG, or HOME"}); 
    if (p.is_flag_set("purge")) {
        if (!p.is_flag_set("yes")) return report(inv, backend::Error{backend::ErrCode::Usage, "--purge needs --yes", "pass --purge --yes to delete the history file"}); 
        if (!history::purge(*path)) return report(inv, backend::Error{backend::ErrCode::Config, std::format("cannot remove {}", path->string()), "check the directory's permissions"}); 
        set_data(inv, "raw", {{"purged", true}});
        inv.human_override = std::format("history removed ({})", path->string());
        return;
    }
    history::Filter f;
    f.last  = p.value_as<long>("last").value_or(20);
    f.op    = p.value("op").value_or("");
    f.noun  = p.value("noun").value_or("");
    f.backend = p.value("platform").value_or("");
    f.account = p.value("account").value_or("");
    f.since  = p.value("since").value_or("");
    f.run    = p.value("run").value_or("");
    if (!f.since.empty() && !history::since_cutoff(f.since))
        return report(inv, backend::Error{backend::ErrCode::Usage, std::format("--since '{}' is neither a date nor Nd/Nh/Nm", f.since), "pass --since 2026-12-01, --since 2026-12-01T05, or --since 2d"}); 
    std::string why;
    const auto settings = config::parse(config::read_config(config::config_path(ctx.env).value_or(""), why).value_or("")).history;
    std::optional<config::HistoryLevel> level;
    if (const auto l = p.value("level")) {
        level = config::history_level(*l);
        if (!level) return report(inv, backend::Error{backend::ErrCode::Usage, std::format("--level '{}' is not ops, names or minimal", *l), "pass --level ops, names or minimal"}); 
    }
    const bool redact = p.is_flag_set("redact");
    const auto show = level ? *level : redact ? config::HistoryLevel::names : settings.level;
    const auto entries = history::apply(history::read(*path), f);
    nlohmann::json rows = nlohmann::json::array();
    for (const auto& e : entries) rows.push_back(history::to_json(e, show));
    set_data(inv, "raw", std::move(rows));
    if (inv.format == output::Format::human) {
        inv.human_rendered = true;
        if (entries.empty()) return inv.out_lines.push_back(sink_line(inv, std::format("no history ({})", path->string())));
        for (const auto& e : entries) inv.out_lines.push_back(sink_line(inv, history::line(e, show)));
        if (redact) warn(inv, "names shown as hashes (--redact); the file itself names them");
    }
}

// --- the command tree -----------------------------------------------------------------------------

cl::Option takes(std::string_view name, std::string_view value_name, std::string_view help) {
    cl::Option o(name);
    o.takes_value(true).value_name(value_name).help(help);
    return o;
}

// A value option every subcommand sees (the root's).
cl::Option gtakes(std::string_view name, std::string_view value_name, std::string_view help) {
    cl::Option o = takes(name, value_name, help);
    o.global(true);
    return o;
}

inline const cl::App* schema_root = nullptr; // the tree as built; `gitany schema` reads it
const std::set<std::string, std::less<>>& builtin_commands(); // defined with the aliases, below

cl::App build_app(Invocation& inv, Context& ctx) {
    cl::App root("gitany");
    root.version(std::string(version))
        .description("One static CLI for GitHub, GitLab, Gitee, GitCode and your own platform: releases, assets, issues, pull requests, CI runs and members.")
        // The completion command is a real command now (`gitany completion bash`), so
        // the built-in one is off; the hidden entry a shell calls stays.
        .completion(cl::CompletionOptions{.command = "", .entry = "__complete"})
        // Two sections, no second level: SUBCOMMANDS and SELF MANAGEMENT. One table
        // (schema::root_commands) is what the help, the bare run, the root skill's index
        // and completion all read.
        .help_options(cl::HelpOptions{.order = cl::HelpOrder::alphabetical, .groups_as_sections = true})
        .help_epilogue(
            "EXAMPLES:\n"
            "    gitany auth add work --platform github --token-stdin     the first step: an account\n"
            "    gitany issue list -R github.com/owner/repo                 what is open\n"
            "    gitany pr get 12 -R github.com/owner/repo                  a change, read as a page\n"
            "    gitany release list -R owner/repo                          what was shipped\n"
            "\n"
            "LEARN MORE:\n"
            "    gitany <command> --help               a command's verbs and their options\n"
            "    gitany <command> --agent-skill-doc    a command's skill for agents\n"
            "    gitany platforms                      the platforms and what each serves\n")
        .option(cl::Option("output-format").global(true).takes_value().value_name("FMT").values({"human", "json", "ndjson", "raw"})
                    .help("human | json | ndjson | raw (env GITANY_OUTPUT_FORMAT, config [output] format)"))
        .option(cl::Option("json").global(true).help("the same as --output-format json"))
        .option(cl::Option("fields").global(true).takes_value().value_name("a,b").help("the fields of the output, comma-separated (a subset of the resource's; `list` shows them)"))
        .option(cl::Option("jq").global(true).takes_value().value_name("EXPR").help("filter the envelope with a jq subset (paths, pipes, select, map, length, keys, //, @text, @json); needs json or ndjson"))
        .option(cl::Option("repo").short_name('R').global(true).takes_value().value_name("TARGET").help("owner/repo, host/owner/repo, https://host/owner/repo or git@host:owner/repo"))
        .option(gtakes("platform", "B", "the platform (github, gitcode, gitee, gitlab, or a file's id) when -R names no host"))
        .option(cl::Option("platform-file").global(true).takes_value().multiple(true).value_name("PATH").help("a platform file to load besides GITANY_HOME/platforms (for tests and CI); may be given more than once"))
        .option(gtakes("account", "NAME", "the account to act with (default: the scope's)"))
        .option(gtakes("pool", "NAME", "the pool the steps of a plan draw from"))
        .option(cl::Option("parallel").short_name('P').global(true).takes_value().value_type<long>().value_name("N").help("how many steps run at once (default 4)"))
        .option(cl::Option("limit").short_name('L').global(true).takes_value().value_type<long>().value_name("N").help("the most items a list shows (0 = every page)"))
        .option(cl::Option("page").global(true).takes_value().value_type<long>().value_name("N").help("the first page a list reads"))
        .option(cl::Option("max-pages").global(true).takes_value().value_type<long>().value_name("N").help("the most pages a list reads"))
        .option(cl::Option("dry-run").global(true).help("print the requests a write verb would send (no credentials), send nothing"))
        .option(cl::Option("yes").short_name('y').global(true).help("skip the confirmation of a destructive verb"))
        .option(cl::Option("allow-query-auth").global(true).help("accept the unverified-header downgrade of a platform whose header form is unverified (refused in CI)"))
        .option(cl::Option("fail-fast").global(true).help("mirror: start no step after the first failure"))
        .option(cl::Option("compact").global(true).help("json without indentation"))
        .option(cl::Option("log-format").global(true).takes_value().values({"human", "ndjson"}).value_name("FMT").help("stderr diagnostics: human | ndjson events"))
        .option(cl::Option("time-format").global(true).takes_value().values({"relative", "absolute"}).value_name("FMT").help("human lines: relative | absolute"))
        .option(cl::Option("verbose").short_name('v').global(true).help("every request on stderr"))
        .option(cl::Option("quiet").short_name('q').global(true).help("warnings off (errors stay)"))
        .option(cl::Option("no-color").global(true).help("no colour in human output"))
        .option(cl::Option("debug-tokens").global(true).help("release quarantined output instead of refusing it (refused in CI)"))
        .option(cl::Option("anonymous").global(true).help("send no credential: a public read on a machine with no account (the platform's unauthenticated limit applies)"))
        .option(cl::Option("timeout").global(true).takes_value().value_name("SECONDS").help("the whole command's bound (GITANY_TIMEOUT; 0: none; under CI 120 for a command that moves no file)"))
        .option(cl::Option("ci").global(true).help("state that this run is in CI: what a runner's logged output forbids is refused here too (--token, --debug-tokens, --allow-query-auth, GITANY_TLS_VERIFY=0)"));

    cl::App self_cmd("self");
    self_cmd.description("manage gitany itself: accounts, config, platforms, schema, aliases, completion, history, version");
    self_cmd.group("SELF MANAGEMENT");
    self_cmd.help_options(cl::HelpOptions{.order = cl::HelpOrder::alphabetical});

    cl::App auth_cmd("auth");
    auth_cmd.description("accounts (tokens never travel on argv)");
    auth_cmd.group(schema::group_of("auth"));
    auth_cmd.subcommand("list").description("the accounts, their scope and their token's state").action([&](const cl::ParsedArgs& p) {
                if (!begin(inv, ctx, p)) return;
        Scoped h(ctx.log, inv, "auth.list");
        flow_auth_list(inv, ctx);
    });
    auth_cmd.subcommand("add")
        .description("add an account: <name> --platform B [--token-env VAR | --token-file PATH | --token-stdin [--storage auto|keyring|vault]] [--host H] [--default] [--verify]; a terminal that names no source is asked for the token")
        .arg(cl::Arg("name").required())
        .option(takes("platform", "B", "github | gitcode | gitee | gitlab | a file's id"))
        .option(takes("token-env", "VAR", "the env var holding the token (preferred for CI)"))
        .option(takes("token-file", "PATH", "a 0600 file holding the token (a mounted secret)"))
        .option(cl::Option("token-stdin").help("read the token from stdin (a terminal asks, unechoed); it is kept where --storage says"))
        .option(takes("storage", "WHERE", "auto (the keyring when it is there, else a vault record, said), keyring, or vault; for a token on stdin"))
        .option(takes("host", "HOST", "a self-managed instance's host"))
        .option(cl::Option("default").help("the default for its platform and host"))
        .option(cl::Option("verify").help("ask the platform who the token is, now; the login is remembered"))
        .action([&](const cl::ParsedArgs& p) {
                        if (!begin(inv, ctx, p)) return;
            Scoped h(ctx.log, inv, "auth.add");
            flow_auth_add(inv, ctx, p);
        });
    auth_cmd.subcommand("test")
        .description("a real probe (GET /user): status, latency, the login, the remaining budget")
        .arg(cl::Arg("name"))
        .option(cl::Option("all").help("every account"))
        .option(cl::Option("allow-query-auth").help("accept the unverified-header downgrade (refused in CI)"))
        .action([&](const cl::ParsedArgs& p) {
                        if (!begin(inv, ctx, p)) return;
            Scoped h(ctx.log, inv, "auth.test");
            flow_auth_test(inv, ctx, p);
        });
    auth_cmd.subcommand("use").description("the default account for its platform and host").arg(cl::Arg("name").required()).action([&](const cl::ParsedArgs& p) {
                if (!begin(inv, ctx, p)) return;
        Scoped h(ctx.log, inv, "auth.use");
        flow_auth_use(inv, ctx, p.positional(0));
    });
    auth_cmd.subcommand("remove").description("remove an account (--yes off a terminal)").arg(cl::Arg("name").required()).action([&](const cl::ParsedArgs& p) {
                if (!begin(inv, ctx, p)) return;
        Scoped h(ctx.log, inv, "auth.remove");
        flow_auth_remove(inv, ctx, p);
    });
    auth_cmd.subcommand("rename").description("rename an account").arg(cl::Arg("from").required()).arg(cl::Arg("to").required()).action([&](const cl::ParsedArgs& p) {
                if (!begin(inv, ctx, p)) return;
        Scoped h(ctx.log, inv, "auth.rename");
        flow_auth_rename(inv, ctx, p.positional(0), p.positional(1));
    });
    auth_cmd.subcommand("rotate").description("a new token for the same account (from stdin; a terminal is asked); the default and the pool membership stay")
        .arg(cl::Arg("name").required()).option(cl::Option("token-stdin").help("read the token from stdin (a terminal asks, unechoed)"))
        .action([&](const cl::ParsedArgs& p) {
                        if (!begin(inv, ctx, p)) return;
            Scoped h(ctx.log, inv, "auth.rotate");
            flow_auth_rotate(inv, ctx, p);
        });
    auth_cmd.subcommand("migrate").description("rewrite every plaintext token as a vault record; --to keyring|vault moves the tokens gitany keeps, one account at a time")
        .option(takes("to", "WHERE", "keyring (the system's) or vault (a record in the config)"))
        .action([&](const cl::ParsedArgs& p) {
                if (!begin(inv, ctx, p)) return;
        Scoped h(ctx.log, inv, "auth.migrate");
        flow_auth_migrate(inv, ctx, p);
    });
    auth_cmd.subcommand("token").description("print an account's token for a credential helper: [<name> | --account NAME] (a terminal needs --show-token)")
        .arg(cl::Arg("name"))
        .option(takes("account", "NAME", "the account"))
        .option(cl::Option("show-token").help("print it even on a terminal"))
        .action([&](const cl::ParsedArgs& p) {
                        if (!begin(inv, ctx, p, true)) return; // raw is the token's own form
            Scoped h(ctx.log, inv, "auth.token");
            flow_auth_token(inv, ctx, p);
        });
    // The verbs of a command built by hand (not a catalog noun), as its own tree
    // lists them: a bare `gitany auth` answers with them, as a bare noun does.
    std::map<std::string, std::string, std::less<>> own_verbs;
    const auto own = [&](const cl::App& app) {
        const auto  tree = cl::snapshot(app);
        std::string names;
        for (const auto& s : tree.subcommands) names += (names.empty() ? "" : ", ") + s.name;
        own_verbs[tree.name] = std::move(names);
    };
    own(auth_cmd);
    root.subcommand(auth_cmd);
    auto self_auth_cmd = auth_cmd;
    self_auth_cmd.group("");
    self_cmd.subcommand(std::move(self_auth_cmd));

    cl::App config_cmd("config");
    config_cmd.description("the settings (flag > env > config > default)");
    config_cmd.group(schema::group_of("config"));
    config_cmd.subcommand("get").description("a setting's effective value").arg(cl::Arg("key").required()).action([&](const cl::ParsedArgs& p) {
                if (!begin(inv, ctx, p)) return;
        Scoped h(ctx.log, inv, "config.get");
        flow_config_get(inv, ctx, p.positional(0));
    });
    config_cmd.subcommand("set").description("write a setting into the config").arg(cl::Arg("key").required()).arg(cl::Arg("value").required()).action([&](const cl::ParsedArgs& p) {
                if (!begin(inv, ctx, p)) return;
        Scoped h(ctx.log, inv, "config.set");
        flow_config_set(inv, ctx, p.positional(0), p.positional(1));
    });
    config_cmd.subcommand("list").description("every setting with its source").action([&](const cl::ParsedArgs& p) {
                if (!begin(inv, ctx, p)) return;
        Scoped h(ctx.log, inv, "config.list");
        flow_config_list(inv, ctx);
    });
    own(config_cmd);
    root.subcommand(config_cmd);
    auto self_config_cmd = config_cmd;
    self_config_cmd.group("");
    self_cmd.subcommand(std::move(self_config_cmd));
    // every resource noun: its verbs from the catalog. Declared after auth and
    // config: a group takes the place of its first command, and the first step
    // comes before the everyday nouns.
    for (const auto& noun : schema::catalog) {
        cl::App noun_app(std::string(noun.name));
        noun_app.description(std::string(noun.doc)).group(schema::group_of(noun.name));
        for (const auto& verb : noun.verbs) {
            cl::App v(std::string(verb.name));
            v.description(std::string(verb.doc) + (verb.destructive ? " (--yes off a terminal)" : "") + (verb.dry_run ? " (--dry-run)" : ""));
            for (const auto& a : verb.args) {
                cl::Arg arg(a.name);
                arg.help(a.help).required(a.required).repeatable(a.repeatable);
                v.arg(std::move(arg));
            }
            for (const auto& o : verb.opts) {
                cl::Option opt(o.name);
                opt.help(std::string(o.help) + (o.required ? " (required)" : ""));
                if (o.short_name) opt.short_name(o.short_name);
                opt.takes_value(!o.flag);
                if (!o.value_name.empty()) opt.value_name(o.value_name);
                if (!o.values.empty()) opt.values({o.values.begin(), o.values.end()});
                v.option(std::move(opt));
            }
            const schema::Noun* n = &noun;
            const schema::Verb* vb = &verb;
            v.action([&inv, &ctx, n, vb](const cl::ParsedArgs& p) {
                if (!begin(inv, ctx, p, false, true)) return; // a verb rehearses: --dry-run plans it
                run_verb(inv, ctx, *n, *vb, p);
            });
            noun_app.subcommand(std::move(v));
        }
        root.subcommand(std::move(noun_app));
    }

    cl::App platforms_cmd("platforms");
    platforms_cmd.group(schema::group_of("platforms"));
    platforms_cmd.description("the platforms gitany knows: the built-ins and the files under GITANY_HOME/platforms, what each serves, and the files refused").action([&](const cl::ParsedArgs& p) {
                if (!begin(inv, ctx, p)) return;
        Scoped h(ctx.log, inv, "platforms");
        flow_platforms(inv);
    });
    platforms_cmd.subcommand("show").description("one platform as data: its facts, declarations and rows (a built-in too, in the grammar a file states)").arg(cl::Arg("id").required()).action([&](const cl::ParsedArgs& p) {
                if (!begin(inv, ctx, p)) return;
        Scoped h(ctx.log, inv, "platforms.show");
        flow_platforms_show(inv, p.positional(0));
    });
    platforms_cmd.subcommand("validate").description("check a platform file against the grammar and the trust model (no network); exit 2 names the problems").arg(cl::Arg("file").required()).action([&](const cl::ParsedArgs& p) {
                if (!begin(inv, ctx, p)) return;
        Scoped h(ctx.log, inv, "platforms.validate");
        flow_platforms_validate(inv, p.positional(0));
    });
    platforms_cmd.subcommand("add").description("check a platform file, then install it as GITANY_HOME/platforms/<id>.toml (mode 0600)").arg(cl::Arg("file").required()).action([&](const cl::ParsedArgs& p) {
                if (!begin(inv, ctx, p)) return;
        Scoped h(ctx.log, inv, "platforms.add");
        flow_platforms_add(inv, ctx, p.positional(0));
    });
    platforms_cmd.subcommand("remove").description("remove an installed platform file (--yes off a terminal)").arg(cl::Arg("id").required()).action([&](const cl::ParsedArgs& p) {
                if (!begin(inv, ctx, p)) return;
        Scoped h(ctx.log, inv, "platforms.remove");
        flow_platforms_remove(inv, ctx, p, p.positional(0));
    });
    own(platforms_cmd);
    root.subcommand(platforms_cmd);
    auto self_platforms_cmd = platforms_cmd;
    self_platforms_cmd.group("");
    self_cmd.subcommand(std::move(self_platforms_cmd));

    // `schema [command]`: the command tree as data; a resource command names its envelope schema
    cl::App schema_cmd("schema");
    schema_cmd.group(schema::group_of("schema"));
    schema_cmd.description("the command tree as data (gitany schema), or a command's output schema (gitany schema release.list)")
        .arg(cl::Arg("command"))
        .action([&](const cl::ParsedArgs& p) {
                        if (!begin(inv, ctx, p)) return;
            Scoped h(ctx.log, inv, "schema");
            flow_schema(inv, *schema_root, p.positional(0));
        });
    root.subcommand(schema_cmd);
    auto self_schema_cmd = schema_cmd;
    self_schema_cmd.group("");
    self_cmd.subcommand(std::move(self_schema_cmd));

    cl::App api_cmd("api");
    api_cmd.group(schema::group_of("api"));
    api_cmd.description("an authenticated request to the platform's API: <endpoint> [-X METHOD] [-F k=v] [-f k=v] [-H 'K: v'] [--input FILE] [--paginate]; the endpoint is relative to the API base, or from the host's root when it starts with //")
        // Not `required()` at the parser: the root's index says `gitany api --agent-skill-doc`, and an
        // agent that copies it must get the sheet, not "required argument 'endpoint' missing". The flow
        // refuses a missing endpoint with the same words, after the sheet had its chance.
        .arg(cl::Arg("endpoint"))
        .option(cl::Option("method").short_name('X').takes_value().values({"GET", "POST", "PUT", "PATCH", "DELETE", "HEAD"}).value_name("METHOD").help("GET (default) | POST | PUT | PATCH | DELETE | HEAD"))
        .option(cl::Option("field").short_name('F').takes_value().multiple(true).value_name("k=v").help("a typed parameter: true/false/null/number/JSON, @file, @-"))
        .option(cl::Option("raw-field").short_name('f').takes_value().multiple(true).value_name("k=v").help("a string parameter"))
        .option(cl::Option("header").short_name('H').takes_value().multiple(true).value_name("'K: v'").help("a request header"))
        .option(takes("input", "FILE|-", "the raw body from a file, or stdin (then -F/-f go to the query)"))
        .option(takes("output-file", "PATH", "write the answer's bytes to a file (an archive, an image); a binary answer never goes to stdout"))
        .option(cl::Option("paginate").help("GET: follow Link rel=next while the pages last"))
        .option(cl::Option("silent").help("print nothing, not the answer and not a diagnostic: the exit code is the answer"))
        .option(cl::Option("include").help("print the status line and the response headers before the body (not with json or ndjson)"))
        .option(cl::Option("placeholder").takes_value().multiple(true).value_name("name=value").help("a custom {name}"))
        .option(takes("branch", "B", "the {branch} placeholder"))
        .option(takes("user", "U", "the {user} placeholder"))
        .option(takes("id", "ID", "the {id} placeholder"))
        .action([&](const cl::ParsedArgs& p) {
                        if (!begin(inv, ctx, p, true, true)) return; // raw is the platform's answer; --dry-run plans the request
            flow_api(inv, ctx, p);
        });
    root.subcommand(std::move(api_cmd));

    cl::App mirror_cmd("mirror");
    mirror_cmd.group(schema::group_of("mirror"));
    mirror_cmd.description("run a plan: ensure releases, upload and verify assets, across platforms and accounts")
        .option(takes("plan", "FILE", "the plan: a JSON array of entries"))
        .option(cl::Option("replace").help("replace a same-named asset with different bytes (a plan entry's \"replace\": false still wins)"))
        .option(cl::Option("verify").help("only read: every release must exist and every asset match its digest (a stale CDN read is retried); nothing is written"))
        .action([&](const cl::ParsedArgs& p) {
                        if (!begin(inv, ctx, p, false, true)) return; // --dry-run plans the steps
            flow_mirror(inv, ctx, p);
        });
    root.subcommand(std::move(mirror_cmd));

    cl::App history_cmd("history");
    history_cmd.group(schema::group_of("history"));
    history_cmd.description("what gitany did, with which account, and how it went")
        .option(cl::Option("last").takes_value().value_type<long>().value_name("N").help("the last N (default 20)"))
        .option(takes("op", "noun.verb", "only this operation"))
        .option(takes("noun", "noun", "only this noun"))
        .option(takes("platform", "B", "only this platform"))
        .option(takes("account", "A", "only this account"))
        .option(takes("since", "T", "ISO date, or Nd/Nh/Nm"))
        .option(takes("run", "rXXXX", "one invocation"))
        .option(cl::Option("redact").help("names as hashes"))
        .option(cl::Option("level").takes_value().values({"ops", "names", "minimal"}).value_name("L").help("how much of a target to name"))
        .option(cl::Option("purge").help("delete the history file (--yes)"))
        .option(cl::Option("yes").help("confirm --purge"))
        .action([&](const cl::ParsedArgs& p) {
                        if (!begin(inv, ctx, p)) return;
            flow_history(inv, ctx, p);
        });
    self_cmd.subcommand(history_cmd);
    root.subcommand(history_cmd.hidden());

    cl::App alias_cmd("alias");
    alias_cmd.description("names that expand to gitany arguments — never a shell (config [alias])");
    alias_cmd.group(schema::group_of("alias"));
    alias_cmd.subcommand("list").description("the aliases and what they expand to").action([&](const cl::ParsedArgs& p) {
                if (!begin(inv, ctx, p)) return;
        Scoped h(ctx.log, inv, "alias.list");
        nlohmann::json rows = nlohmann::json::array();
        for (const auto& a : ctx.aliases) rows.push_back({{"name", a.name}, {"command", a.args}});
        set_data(inv, "raw", {{"resource", "alias"}, {"fields", std::move(rows)}});
        if (inv.format == output::Format::human) {
            inv.human_rendered = true;
            std::vector<std::vector<std::string>> table;
            for (const auto& a : ctx.aliases) table.push_back({a.name, a.args});
            for (auto& l : output::table(std::array<std::string, 2>{"name", "command"}, table, output::stdout_is_tty()))
                inv.out_lines.push_back(sink_line(inv, l));
        }
    });
    alias_cmd.subcommand("set")
        .description("gitany alias set NAME \"ARGUMENTS…\": the name expands to gitany arguments (never a shell)")
        .arg(cl::Arg("name").required())
        .arg(cl::Arg("arguments").required().repeatable())
        .action([&](const cl::ParsedArgs& p) {
                        if (!begin(inv, ctx, p)) return;
            Scoped h(ctx.log, inv, "alias.set");
            const auto& words = p.positionals;
            if (words.size() < 2)
                return report(inv, backend::Error{backend::ErrCode::Usage, "required argument 'arguments' missing", "gitany alias set NAME \"ARGUMENTS…\""});
            std::string args;
            for (std::size_t i = 1; i < words.size(); ++i) args += (i > 1 ? " " : "") + words[i];
            if (builtin_commands().contains(words[0]))
                return report(inv, backend::Error{backend::ErrCode::Usage, std::format("'{}' is a command of gitany; an alias does not shadow it", words[0]),
                                                   "gitany alias set <another name> \"ARGUMENTS…\""});
            std::optional<std::string> text;
            if (!load_config_text(inv, ctx, text)) return;
            std::string problem;
            auto        updated = config::set_alias(text.value_or(""), words[0], args, problem);
            if (!problem.empty()) return report(inv, backend::Error{backend::ErrCode::Usage, problem, "the file was left as it was"});
            if (!write_config_text(inv, ctx, updated)) return;
            set_data(inv, "raw", {{"name", words[0]}, {"command", args}});
            inv.human_override = std::format("{} = {}", words[0], args);
        });
    alias_cmd.subcommand("remove").description("remove an alias").arg(cl::Arg("name").required()).action([&](const cl::ParsedArgs& p) {
                if (!begin(inv, ctx, p)) return;
        Scoped h(ctx.log, inv, "alias.remove");
        std::optional<std::string> text;
        if (!load_config_text(inv, ctx, text)) return;
        std::string problem;
        auto        updated = config::remove_alias(text.value_or(""), p.positional(0), problem);
        if (!problem.empty()) return report(inv, backend::Error{backend::ErrCode::Config, problem, "gitany alias list shows the names"});
        if (!write_config_text(inv, ctx, updated)) return;
        set_data(inv, "raw", {{"name", p.positional(0)}});
        inv.human_override = std::format("alias {} removed", p.positional(0));
    });
    own(alias_cmd);
    self_cmd.subcommand(alias_cmd);
    root.subcommand(alias_cmd.hidden());

    cl::App completion_cmd("completion");
    completion_cmd.description("print the shell completion script for bash, zsh, fish or powershell");
    completion_cmd.arg(cl::Arg("shell").values({"bash", "zsh", "fish", "powershell"}).default_value("bash"));
    completion_cmd.action([&](const cl::ParsedArgs& p) {
        const auto shell = cl::shell_from_string(p.positional(0));
        if (!shell)
            return report(inv, backend::Error{backend::ErrCode::Usage, std::format("completion: '{}' is not a shell", p.positional(0)),
                                              "pass bash, zsh, fish or powershell"});
        if (!begin(inv, ctx, p)) return;
        output::write_stdout(cl::completions::adapter(*shell, "gitany", "__complete"));
        inv.human_rendered = true;
    });
    self_cmd.subcommand(completion_cmd);
    root.subcommand(completion_cmd.hidden());

    cl::App doctor_cmd("doctor");
    doctor_cmd.description("what this gitany sees: its version, home, config, accounts, proxy and roots, the keyring and each entry, and how fast each platform answers").action(
        [&](const cl::ParsedArgs& p) {
            if (!begin(inv, ctx, p)) return;
            Scoped h(ctx.log, inv, "doctor");
            flow_doctor(inv, ctx);
        });
    self_cmd.subcommand(doctor_cmd);

    cl::App version_cmd("version");
    version_cmd.group(schema::group_of("version"));
    version_cmd.description("the version").action([&](const cl::ParsedArgs& p) {
                if (!begin(inv, ctx, p)) return;
        Scoped h(ctx.log, inv, "version");
        set_data(inv, "raw", {{"version", version}, {"schema", output::schema_version}});
        inv.human_override = std::string(version);
    });
    self_cmd.subcommand(version_cmd);
    root.subcommand(version_cmd.hidden());
    // A bare tree keeps the parser's answer for a commandless run and adds where
    // an agent goes next. (The root's skill is answered by cmdline's flag hook
    // before this action, so the two never race.)
    // A bare noun reaches the root's action too (it has none of its own), and so
    // does a word after a noun that is not one of its verbs: the answer names
    // that noun's own verbs. The first suite printed the root's commands there,
    // whatever was asked, and never named the word that was not a verb.
    root.action([&inv, own = std::move(own_verbs)](const cl::ParsedArgs& p) {
        const std::string command(p.subcommand_name());
        // the command's own verbs: a catalog noun's, or the tree's for one built by hand
        std::string verbs;
        for (const auto& n : schema::catalog)
            if (n.name == command)
                for (const auto& v : n.verbs) verbs += (verbs.empty() ? "" : ", ") + std::string(v.name);
        if (verbs.empty() && own.contains(command)) verbs = own.at(command);
        const bool named = !command.empty() && !verbs.empty(); // a command with verbs of its own, and none given
        // the words after a bare command are that command's to read: it declares no argument, so they stay as typed
        const std::vector<std::string>& extra = p.subcommand_matches ? p.subcommand_matches->positionals : p.positionals;
        if (named && !extra.empty()) {
            std::println(std::cerr, "gitany: '{}' is not a verb of {}: its verbs are {}", extra[0], command, verbs);
        } else if (named) {
            std::println(std::cerr, "gitany: {} needs one of its verbs: {}", command, verbs);
        } else {
            std::println(std::cerr, "gitany: a subcommand is required:");
            for (const auto group : schema::group_order()) {
                std::string names;
                for (const auto& [name, g] : schema::root_commands)
                    if (g == group) names += (names.empty() ? "" : ", ") + std::string(name);
                std::println(std::cerr, "  {:<22} {}", std::string(group) + ":", names);
            }
        }
        std::println(std::cerr, "gitany: see 'gitany {}--help'", named ? command + " " : std::string());
        std::println(std::cerr, "gitany: a command's skill for agents: gitany <command> --agent-skill-doc");
        inv.exit_code = 2;
    });
    root.subcommand(self_cmd);
    gitany::agent_skills::install(root);
    return root;
}

// --- aliases (design §3.5) ----------------------------------------------------------------------

// The words of an alias's text, split the way a shell splits words:
// whitespace separates, quotes group, a backslash escapes the next character.
std::vector<std::string> split_words(std::string_view text) {
    std::vector<std::string> out;
    std::string              word;
    char                     quote = 0;
    bool                     any   = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quote) {
            if (c == quote) quote = 0;
            else word += c;
            continue;
        }
        if (c == '\'' || c == '"') {
            quote = c;
            any   = true;
            continue;
        }
        if (c == '\\' && i + 1 < text.size()) {
            word += text[++i];
            any   = true;
            continue;
        }
        if (c == ' ' || c == '\t') {
            if (any) {
                out.push_back(std::exchange(word, {}));
                any = false;
            }
            continue;
        }
        word += c;
        any = true;
    }
    if (any) out.push_back(std::move(word));
    return out;
}

// The commands gitany defines: an alias never shadows one.
const std::set<std::string, std::less<>>& builtin_commands() {
    static const auto names = [] {
        std::set<std::string, std::less<>> out{"alias", "api", "auth", "platforms", "completion", "config",
                                               "help", "history", "mirror", "schema", "version"};
        for (const auto& noun : schema::catalog) out.insert(std::string(noun.name));
        return out;
    }();
    return names;
}

// argv[1] that names an alias becomes the alias's words — again while the first
// word is an alias, at most ten times; a cycle is refused, never spun. gitany
// runs no external program: an alias is arguments, nothing else.
backend::Result<std::vector<std::string>> expand_aliases(std::vector<std::string> args, const std::vector<config::Alias>& aliases) {
    const auto by_name = [](const config::Alias& a) { return a.name; };
    for (int depth = 0; depth < 10 && args.size() > 1 && !builtin_commands().contains(args[1]) &&
                          std::ranges::find(aliases, args[1], by_name) != aliases.end();
         ++depth) {
        const auto&   a     = *std::ranges::find(aliases, args[1], by_name);
        const auto    words = split_words(a.args);
        if (words.empty())
            return std::unexpected(backend::Error{backend::ErrCode::Usage, std::format("alias '{}' expands to nothing", a.name),
                                                  "gitany alias set NAME \"ARGUMENTS…\""});
        args.erase(args.begin() + 1);
        args.insert(args.begin() + 1, words.begin(), words.end());
    }
    if (args.size() > 1 && !builtin_commands().contains(args[1]) && std::ranges::find(aliases, args[1], by_name) != aliases.end())
        return std::unexpected(backend::Error{backend::ErrCode::Usage, std::format("alias '{}' expands to itself", args[1]),
                                              "a chain of aliases must end in a command (gitany alias list)"});
    return args;
}

// Production entry: process environment, config file, real transport.
int run(int argc, char* argv[]) {
    Invocation inv;
    config::Env env;
    // the variables every command may read; the account pools name theirs per
    // platform and by number, a bounded set (design §6.6)
    std::vector<std::string> keys{"GITANY_TOKEN", "GITANY_PLATFORM", "GITANY_HOST", "GITANY_CONFIG", "GITANY_HOME", "HOME", "USERPROFILE", "CI",
                                  "GITANY_TLS_VERIFY", "GITANY_CA_FILE", "GITANY_NO_HISTORY", "GITANY_REPO", "GITANY_OUTPUT_FORMAT", "GITANY_PARALLEL", "NO_COLOR",
                                  "GITANY_TIMEOUT", "GITANY_HTTP_TIMEOUT", "GITANY_HTTP_RETRIES", "GITANY_KEYRING",
                                  "HTTPS_PROXY", "https_proxy", "ALL_PROXY", "all_proxy", "NO_PROXY", "no_proxy"};
    for (const auto& key : keys)
        if (auto v = os::env::get(key); v && (!v->empty() || key == "CI")) env[key] = *v; // CI= (empty) is a CI too: the variable is what a runner sets
    inv.ci = env.contains("CI");

    std::vector<std::string> args;
    for (int i = 0; i < argc; ++i) args.emplace_back(argv[i]);

    // the platform files (design §4.5): <home>/platforms/*.toml, then the
    // explicit --platform-file of argv — read before the accounts, so a file's
    // platform has its GITANY_TOKEN_<ID> account like a built-in. The home
    // needs GITANY_HOME | GITANY_CONFIG | HOME, which `keys` already holds.
    std::vector<std::string> platform_files;
    for (std::size_t i = 1; i < args.size(); ++i)
        if (args[i] == "--platform-file" && i + 1 < args.size()) platform_files.push_back(args[++i]);
        else if (args[i].starts_with("--platform-file=")) platform_files.push_back(args[i].substr(16));
    const auto& loaded = gitany::platform::load(env, platform_files);
    for (const auto& why : loaded.refused) warn(inv, "platform file refused: " + why);

    // the account pools name their variables per platform and by number, a
    // bounded set (design §6.6); a file's platform has the same two
    for (const auto& row : backend::registry()) {
        std::string upper(row.id);
        std::ranges::transform(upper, upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        keys.push_back("GITANY_TOKEN_" + upper);
        keys.push_back("GITANY_HOST_" + upper);
        for (long n = 2; n <= 32; ++n) keys.push_back(std::format("GITANY_TOKEN_{}_{}", upper, n));
    }
    for (const auto& key : keys)
        if (auto v = os::env::get(key); v && !v->empty()) env[key] = *v;

    // argv credential refusal — before any parse, so a stray --token never
    // reaches the parser. Acknowledged with --i-know-argv-is-visible it is
    // taken as the env account's token; in CI it is refused regardless, because
    // the runner logs argv (design §6.3).
    bool        sees_token = false, acknowledged = false, query_auth = false;
    std::string argv_token;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a == "--token") {
            sees_token = true;
            if (i + 1 < args.size()) argv_token = args[++i];
        } else if (a.starts_with("--token=")) {
            sees_token = true;
            argv_token = a.substr(8);
        } else if (a == "--i-know-argv-is-visible") acknowledged = true;
        else if (a == "--debug-tokens") inv.debug_tokens = true;
        else if (a == "--allow-query-auth") query_auth = true;
        else if (a == "--ci") inv.ci = true; // stated by hand, before any parse: --debug-tokens is decided below
    }
    if (sees_token) {
        if (!acknowledged) {
            report(inv, backend::Error{backend::ErrCode::Usage, "--token refused: argv is readable from the process list",
                                       "set the token env for the account, or pass --i-know-argv-is-visible if you accept the exposure"});
            finish(inv);
            print(inv);
            return inv.exit_code;
        }
        if (inv.ci) {
            report(inv, backend::Error{backend::ErrCode::Usage, "--token refused in CI: the runner logs argv", "use GITANY_TOKEN_<PLATFORM> (a masked secret) instead"});
            finish(inv);
            print(inv);
            return inv.exit_code;
        }
        if (argv_token.empty()) {
            report(inv, backend::Error{backend::ErrCode::Usage, "--token given without a value", "pass --token <value>"});
            finish(inv);
            print(inv);
            return inv.exit_code;
        }
        env["GITANY_TOKEN"] = argv_token;
    }
    if (inv.debug_tokens && inv.ci) {
        report(inv, backend::Error{backend::ErrCode::Usage, "--debug-tokens refused in CI: output is logged", "run locally, or read the quarantine file the warning names"});
        finish(inv);
        print(inv);
        return inv.exit_code;
    }
    if (query_auth && inv.ci) { // the variable or --ci: a runner's logged output may carry the token
        report(inv, backend::Error{backend::ErrCode::Usage, "--allow-query-auth refused in CI: the header form is unverified and the output is logged",
                                   "run locally, or verify the platform's header form first (gitany platforms says which are)"});
        finish(inv);
        print(inv);
        return inv.exit_code;
    }
    std::vector<std::string> kept;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--token") { ++i; continue; }
        if (args[i].starts_with("--token=") || args[i] == "--i-know-argv-is-visible") continue;
        kept.push_back(args[i]);
    }

    // the config: its text, its settings, its accounts
    std::string config_text;
    if (const auto path = config::config_path(env)) {
        std::string problem;
        auto        text = config::read_config(*path, problem);
        if (!text && !problem.empty()) {
            report(inv, backend::Error{backend::ErrCode::Config, problem, "chmod 600 the file, or point GITANY_CONFIG elsewhere"});
            finish(inv);
            print(inv);
            return inv.exit_code;
        }
        config_text = text.value_or("");
    }
    auto parsed = config::parse(config_text);
    // Every [http] and [defaults] number has an environment name, read here
    // (flag > env > config > default): a CI job sets them without a file.
    for (const auto& [name, slot] : {std::pair<std::string_view, long*>{"GITANY_HTTP_TIMEOUT", &parsed.settings.timeout_s},
                                     {"GITANY_HTTP_RETRIES", &parsed.settings.retries},
                                     {"GITANY_TIMEOUT", &parsed.settings.deadline_s}}) {
        const auto it = env.find(std::string(name));
        if (it == env.end()) continue;
        if (it->second.empty() || it->second.find_first_not_of("0123456789") != std::string::npos) {
            err(inv, std::format("{}: '{}' is not a number of seconds; the config's value stays", name, it->second));
            continue;
        }
        *slot = std::stol(it->second);
    }
    inv.deadline_s      = parsed.settings.deadline_s;
    inv.deadline_stated = env.contains("GITANY_TIMEOUT") || parsed.settings.stated.contains("defaults.timeout");
    // an alias expands to gitany arguments only (design §3.5)
    auto expanded = expand_aliases(kept, parsed.aliases);
    if (!expanded) {
        report(inv, expanded.error());
        finish(inv);
        print(inv);
        return inv.exit_code;
    }
    std::vector<char*> cargv;
    for (auto& a : *expanded) cargv.push_back(a.data());
    cargv.push_back(nullptr);

    // TLS verification off is explicit, and said: a degradation record, not a
    // silent downgrade (design §1.3). Values that turn it off: 0, false, no, off.
    const auto  tls    = env.find("GITANY_TLS_VERIFY");
    const bool  verify = (tls == env.end() || !(tls->second == "0" || tls->second == "false" || tls->second == "no" || tls->second == "off")) &&
                        parsed.settings.tls_verify;
    // [http] timeout: one read's bound. The transport names itself on every request (User-Agent: gitany/<version>):
    // GitHub's API refuses a request without one (src/net.cppm, detail::add_user_agent).
    // The proxy: HTTPS_PROXY, then ALL_PROXY (either spelling), then the
    // config; NO_PROXY the same way. It is never a flag (a proxy URL may carry
    // user:password, and argv is visible). A URL that cannot be parsed is
    // refused by the transport before the first request; NO_PROXY exempts a
    // target per request.
    std::string proxy_url = parsed.settings.proxy;
    std::string proxy_source = "[http] proxy";
    for (const std::string_view name : {"HTTPS_PROXY", "https_proxy"}) {
        const auto it = env.find(std::string(name));
        if (it != env.end() && !it->second.empty()) {
            proxy_url = it->second;
            proxy_source = std::string(name);
            break;
        }
    }
    if (proxy_url.empty())
        for (const std::string_view name : {"ALL_PROXY", "all_proxy"}) {
            const auto it = env.find(std::string(name));
            if (it != env.end() && !it->second.empty()) {
                proxy_url = it->second;
                proxy_source = std::string(name);
                break;
            }
        }
    std::string no_proxy = parsed.settings.no_proxy;
    for (const std::string_view name : {"NO_PROXY", "no_proxy"}) {
        const auto it = env.find(std::string(name));
        if (it != env.end()) {
            no_proxy = it->second;
            break;
        }
    }
    net::TinyTransport inner(verify, std::chrono::seconds{parsed.settings.timeout_s}, std::format("gitany/{}", version),
                             proxy_url, no_proxy, proxy_source);
    EventTransport     transport(inner, inv);
    auto               settings = parsed.history;
    if (env.contains("GITANY_NO_HISTORY")) settings.enabled = false;
    const auto home = env.find("HOME");
    const auto prof = env.find("USERPROFILE");
    history::Log log{settings, config::history_path(env).value_or(std::filesystem::path{}),
                     home != env.end() ? home->second : prof != env.end() ? prof->second : std::string{}};

    Context ctx{env, config_text, true, transport, log};
    ctx.settings = parsed.settings;
    if (auto p = env.find("GITANY_PARALLEL"); p != env.end()) {
        try {
            if (const long n = std::stol(p->second); n > 0) ctx.settings.parallel = n;
        } catch (...) {
        }
    }
    ctx.hosts    = parsed.hosts;
    ctx.pools    = parsed.pools;
    ctx.aliases  = parsed.aliases;
    std::vector<std::string_view> file_ids;
    for (const auto& e : backend::extensions()) file_ids.push_back(e.desc->id);
    ctx.accounts = config::load(config_text, env, file_ids);
    // an account of a platform the registry does not know is not an account:
    // said on stderr, and never picked
    std::erase_if(ctx.accounts, [&](const config::Account& a) {
        if (backend::find(a.backend)) return false;
        err(inv, std::format("config: account '{}': unknown platform '{}'{}", a.name, a.backend, refusal_hint(a.backend)));
        return true;
    });
    if (!parsed.errors.empty())
        for (const auto& e : parsed.errors) err(inv, std::format("config: {}", e));
    if (!verify && inv.ci) {
        // docs/contract.md says CI refuses both degradations
        report(inv, backend::Error{backend::ErrCode::Usage, "GITANY_TLS_VERIFY=0 refused in CI: certificate verification is not turned off on a runner",
                                   "a private CA: [host.<name>] ca_file / GITANY_CA_FILE; run locally otherwise"});
        finish(inv);
        print(inv);
        return inv.exit_code;
    }
    if (!verify) {
        inv.meta.degradations.push_back("tls-verify=off: GITANY_TLS_VERIFY=0, certificate verification is OFF");
        err(inv, "degraded: TLS certificate verification is OFF (GITANY_TLS_VERIFY=0); anyone on the path can read and alter the connection — for a test or a private CA only");
    }

    auto app = build_app(inv, ctx);
    schema_root = &app;
    const int code = app.run(static_cast<int>(cargv.size()) - 1, cargv.data());
    net::disarm_deadline();
    finish(inv);
    print(inv);
    return inv.exit_code != 0 ? inv.exit_code : code;
}

} // namespace gitany::cli
