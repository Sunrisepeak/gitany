// The program against fake platforms on loopback — the threat replay the design
// requires (design §8, §11: "a security invariant must have an e2e"). fake_platform.py
// answers three shapes (gitcode's v5, github's v3, gitlab's v4) and does what a
// hostile or sloppy platform could: echoes the credential back inside an error
// body, redirects a download to another path, redirects an authenticated call
// elsewhere, rate-limits one account and refuses another. It logs every request
// with its headers, so each case states what gitany SENT as well as what it
// printed. It speaks TLS with a self-signed certificate (the client speaks
// HTTPS only), so gitany runs with GITANY_TLS_VERIFY=0 — the one invocation shape
// where that is right. Needs python3 (or python) on PATH; skips, saying so,
// without.
import std;
import mcpplibs.mtest;
import mcpplibs.mtest.e2e;
import mcpplibs.os.env;
import mcpplibs.os.fs;
import mcpplibs.os.platform;
import gitany.config;
import nlohmann.json;
import gitany.backend;
import gitany.sha256;

using namespace mcpplibs::mtest;

namespace {

namespace fs = std::filesystem;
using env_entry = std::pair<std::string, std::optional<std::string>>;
namespace os = mcpplibs::os;

const std::string token = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"; // credential-shaped
const std::string tired = "RATELIMITAAAAAAAAAAAAAAAAAAAAAAAAA"; // the platform answers 429 to it, always
const std::string fresh = "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB"; // a pool's second account
const std::string payload = "the asset's bytes, as the release publishes them\n"; // fake_platform.py's PAYLOAD

fs::path platform_script() { return fs::absolute(fs::path(__FILE__)).parent_path() / "data" / "fake_platform.py"; }

// The python the machine has, or "".
std::string python() {
    for (std::string_view name : {"python3", "python"})
        if (auto r = e2e::run({.argv = {std::string(name), "--version"}, .timeout = std::chrono::seconds{15}}); e2e::succeeded(r))
            return std::string(name);
    return "";
}

std::string show(const e2e::outcome& r) { return std::format("{}\n--- stdout ---\n{}\n--- stderr ---\n{}", r.line, r.out, r.err); }

bool mentions(const e2e::outcome& r, std::string_view text) { return (r.out + '\n' + r.err).find(text) != std::string::npos; }

nlohmann::json document(const e2e::outcome& r) { return nlohmann::json::parse(r.out, nullptr, false); }

bool is_envelope(const nlohmann::json& j) {
    if (!j.is_object()) return false;
    for (std::string_view key : {"schema", "run", "ok", "data", "error", "meta"})
        if (!j.contains(key)) return false;
    return j["schema"] == "gitany.v1" && j["ok"].is_boolean() && j["meta"].is_object();
}

// One platform for every case of the file; its log is what the cases read.
struct Platform {
    std::string python;
    std::string base; // "" until started
    fs::path    work = fs::temp_directory_path() / std::format("gitany-replay-{}", std::chrono::system_clock::now().time_since_epoch().count());
    fs::path    log  = work / "requests.jsonl";
    // optional, not a default-constructed session: mtest 0.11.3 defaults that
    // constructor inline, which under MSVC's STL instantiates the destructor of
    // its incomplete state in the importer (an mtest defect, noted upstream).
    std::optional<e2e::session> session;

    void start() {
        python = ::python();
        if (python.empty()) return;
        std::error_code ec;
        fs::create_directories(work, ec);
        std::vector<std::string> argv{python, platform_script().string(), "0", log.string()};
        session.emplace(e2e::session::start({.argv = std::move(argv), .cwd = work}));
        if (!session->started()) return;
        const auto ready = session->expect(R"(READY port=\d+)", std::chrono::seconds{20});
        if (!ready) return;
        base = "https://127.0.0.1:" + std::string(ready->substr(ready->find("port=") + 5));
    }

    ~Platform() {
        if (session && session->started()) {
            session->send_line("quit");
            session->finish(std::chrono::seconds{5});
        }
        std::error_code ec;
        fs::remove_all(work, ec);
    }

    // gitany with nothing else from the host: no account, no config, the
    // platform's certificate accepted.
    e2e::outcome run(std::vector<std::string> args, const fs::path& cwd, std::vector<env_entry> extra = {}) const {
        std::vector<env_entry> env{{"GITANY_CONFIG", (cwd / "no-config.toml").string()},
                                   {"HOME", cwd.string()},
                                   {"GITANY_TLS_VERIFY", "0"}, // the platform's certificate is self-signed
                                   {"GITANY_OUTPUT_FORMAT", std::nullopt},
                                   {"CI", std::nullopt},
                                   {"GITANY_REPO", std::nullopt},
                                   {"HTTPS_PROXY", std::nullopt}, {"https_proxy", std::nullopt}, {"ALL_PROXY", std::nullopt},
                                   {"all_proxy", std::nullopt}, {"NO_PROXY", std::nullopt}, {"no_proxy", std::nullopt},
                                   // no user's keyring is reached (tests/e2e/keyring.cpp makes its own)
                                   {"GITANY_KEYRING", "off"}, {"DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/gitany-e2e-bus"}};
        for (const std::string_view k : {"GITANY_TOKEN", "GITANY_PLATFORM", "GITANY_HOST", "GITANY_TOKEN_GITHUB", "GITANY_HOST_GITHUB", "GITANY_TOKEN_GITLAB",
                                         "GITANY_HOST_GITLAB", "GITANY_TOKEN_GITEE", "GITANY_HOST_GITEE", "GITANY_TOKEN_GITCODE", "GITANY_HOST_GITCODE"})
            env.push_back({std::string(k), std::nullopt});
        for (auto& e : extra) {
            if (auto it = std::ranges::find(env, e.first, &env_entry::first); it != env.end()) *it = std::move(e);
            else env.push_back(std::move(e));
        }
        std::vector<std::string> argv{e2e::program("gitany")};
        argv.insert(argv.end(), args.begin(), args.end());
        auto r = e2e::run({.argv = argv, .cwd = cwd, .env = env});
        // Retried only when it did not start: a loaded runner can fail before
        // the program does. An exit code stands.
        if (!r.started) r = e2e::run({.argv = std::move(argv), .cwd = cwd, .env = std::move(env)});
        return r;
    }

    // The single-account env form on gitcode's shape.
    e2e::outcome gitcode(std::initializer_list<std::string> args, const fs::path& cwd, std::string tok = token,
                         std::vector<env_entry> extra = {}) const {
        extra.insert(extra.begin(), {{"GITANY_HOST", base}, {"GITANY_PLATFORM", "gitcode"}, {"GITANY_TOKEN", std::move(tok)}});
        return run(args, cwd, std::move(extra));
    }
    // The per-platform env accounts (design §6.6) on github's and gitlab's shapes.
    e2e::outcome github(std::initializer_list<std::string> args, const fs::path& cwd, std::vector<env_entry> extra = {}) const {
        extra.insert(extra.begin(), {{"GITANY_HOST_GITHUB", base}, {"GITANY_TOKEN_GITHUB", token}});
        return run(args, cwd, std::move(extra));
    }
    e2e::outcome gitlab(std::initializer_list<std::string> args, const fs::path& cwd, std::vector<env_entry> extra = {}) const {
        extra.insert(extra.begin(), {{"GITANY_HOST_GITLAB", base}, {"GITANY_TOKEN_GITLAB", token}});
        return run(args, cwd, std::move(extra));
    }

    std::vector<nlohmann::json> requests() const {
        std::vector<nlohmann::json> out;
        std::ifstream               in(log);
        std::string                 row;
        while (std::getline(in, row))
            if (auto j = nlohmann::json::parse(row, nullptr, false); !j.is_discarded()) out.push_back(std::move(j));
        return out;
    }

    fs::path dir(std::string_view name) const {
        const auto    p = work / name;
        std::error_code ec;
        fs::create_directories(p, ec);
        return p;
    }

    std::string why_not() const {
        if (python.empty()) return "python3 (or python) is not on PATH: the fake platform cannot run";
        if (!session) return "the fake platform did not start: not started";
        // the fake writes every thread's traceback to stderr when its READY does not come (fake_platform.py)
        return std::format("the fake platform did not start in 20 s: it {}; its output: {}",
                           session->ended() ? "ended" : "still runs", session->transcript());
    }
};

void write_text(const fs::path& path, std::string_view text) {
    std::ofstream out(path, std::ios::binary);
    out << text;
}

// A platform file describing the fake platform's v5 shape (the rows gitcode's
// family serves), with every other op of the catalog declared: what the loader
// accepts (design §4.3, §4.2).
std::string corp_file(const std::string& api_base, std::string_view host) {
    std::string out = std::format(R"(schema = "gitany.platform.v1"
id = "corp"
api_base = "{}"
api_path = "/api/v5"
auth_header = "Authorization: Bearer"
header_auth = true
web_host = "{}"
hosts = ["{}"]

[rate_limit]
remaining = ""
reset = ""
limit = ""
rps = 2.0
burst = 5.0

[[rows]]
op = "release.list"
method = "GET"
path = "repos/{{owner}}/{{repo}}/releases"
query = "per_page={{#limit}}&page={{#page}}"
page = "page_param"
fields = [{{ to = "id", from = "/id", conv = "id" }}, {{ to = "tag", from = "/tag_name", conv = "text" }}, {{ to = "name", from = "/name", conv = "text" }}, {{ to = "created_at", from = "/created_at", conv = "rfc3339" }}]
[[rows]]
op = "release.get"
method = "GET"
path = "repos/{{owner}}/{{repo}}/releases/tags/{{tag}}"
fields = [{{ to = "id", from = "/id", conv = "id" }}, {{ to = "tag", from = "/tag_name", conv = "text" }}, {{ to = "name", from = "/name", conv = "text" }}]
[[rows]]
op = "repo.get"
method = "GET"
path = "repos/{{owner}}/{{repo}}"
fields = [{{ to = "id", from = "/id", conv = "id" }}, {{ to = "name", from = "/full_name", conv = "base_name" }}, {{ to = "owner", from = "/full_name", conv = "dir_name" }}, {{ to = "url", from = "/html_url", conv = "text" }}]
)", api_base, host, host);
    std::set<std::string, std::less<>> served{"release.list", "release.get", "repo.get"};
    out += "\n[support]\n";
    for (const auto op : gitany::backend::ops_all) {
        const auto verb = std::string(gitany::backend::to_string(op));
        if (!served.contains(verb)) out += std::format("\"{}\" = \"unsupported\"\n", verb);
    }
    out += "\n[support.reasons]\n";
    for (const auto op : gitany::backend::ops_all) {
        const auto verb = std::string(gitany::backend::to_string(op));
        if (!served.contains(verb)) out += std::format("\"{}\" = \"corp has no {}\"\n", verb, verb);
    }
    return out;
}

// Whether a request with this prefix reached the platform after the first `from` of the log (the log is the file's: a case reads what it added).
bool went_after(const std::vector<nlohmann::json>& reqs, std::size_t from, std::string_view prefix) {
    return std::ranges::any_of(reqs | std::views::drop(std::min(from, reqs.size())),
                               [&](const auto& q) { return q["path"].template get<std::string>().starts_with(prefix); });
}

bool went(const std::vector<nlohmann::json>& reqs, std::string_view prefix) {
    return std::ranges::any_of(reqs, [&](const auto& q) { return q["path"].template get<std::string>().starts_with(prefix); });
}

// The requests a token made.
std::vector<nlohmann::json> by_token(const std::vector<nlohmann::json>& reqs, std::string_view tok) {
    std::vector<nlohmann::json> out;
    for (const auto& q : reqs) {
        const auto auth = q["authorization"].is_string() ? q["authorization"].template get<std::string>() : std::string();
        const auto priv = q["private_token"].is_string() ? q["private_token"].template get<std::string>() : std::string();
        if (auth.ends_with(tok) || priv == tok) out.push_back(q);
    }
    return out;
}

// The envelope's document validates against the schema `gitany schema` states:
// every key the schema requires is there, and nothing it does not know.
void validates(const nlohmann::json& doc, const nlohmann::json& schema) {
    expect(fatal(is_envelope(doc))) << doc.dump();
    expect(fatal(schema.is_object() && schema.contains("required"))) << schema.dump();
    for (const auto& k : schema["required"]) expect(doc.contains(k.get<std::string>())) << "missing " << k << " in " << doc.dump();
    if (!doc["ok"].get<bool>()) return;
    const auto& data_schema = schema["properties"]["data"];
    const auto& data        = doc["data"];
    if (data_schema.contains("items") && data.is_array()) {
        for (const auto& item : data)
            for (const auto& k : data_schema["items"]["required"]) expect(item.contains(k.get<std::string>())) << "missing " << k << " in " << item.dump();
    } else if (data_schema.contains("properties") && data.is_object()) {
        for (const auto& k : data_schema["required"]) expect(data.contains(k.get<std::string>())) << "missing " << k << " in " << data.dump();
    }
}


// The scripted profile (docs/profile.md): its scenario table, one row per
// command a script runs — the exit code and the fields it reads.
struct Scenario {
    int                      exit = 0;
    std::vector<std::string> args;
    std::vector<std::string> fields;
    bool operator==(const Scenario&) const = default;
};

std::vector<Scenario> scenarios(const fs::path& file) {
    std::ifstream         in(file);
    std::vector<Scenario> out;
    std::string           line;
    bool                  table = false;
    // the words between backticks of a cell
    const auto quoted = [](std::string_view cell) {
        std::vector<std::string> words;
        for (std::size_t at = cell.find('`'); at != std::string_view::npos; at = cell.find('`', at)) {
            const auto end = cell.find('`', at + 1);
            if (end == std::string_view::npos) break;
            words.emplace_back(cell.substr(at + 1, end - at - 1));
            at = end + 1;
        }
        return words;
    };
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.starts_with("## ")) table = line.find("scenarios") != std::string::npos || line.find("场景") != std::string::npos;
        if (!table || !line.starts_with("| ") || line.size() < 3 || !std::isdigit(static_cast<unsigned char>(line[2]))) continue;
        std::vector<std::string_view> cells;
        for (auto part : std::views::split(std::string_view(line), '|')) cells.emplace_back(part.begin(), part.end());
        if (cells.size() < 4) continue;
        Scenario row;
        row.exit = std::stoi(std::string(cells[1]));
        const auto command = quoted(cells[2]);
        if (command.size() != 1) continue;
        for (auto word : std::views::split(std::string_view(command[0]), ' '))
            if (!std::string_view(word.begin(), word.end()).empty()) row.args.emplace_back(word.begin(), word.end());
        row.fields = quoted(cells[3]);
        out.push_back(std::move(row));
    }
    return out;
}

// Whether the document carries the field: `data.tag`, `data[].name` (every
// element, and at least one), `data.rows[].file`. A null value is present.
bool carries(const nlohmann::json& j, std::string_view path) {
    const auto dot  = path.find('.');
    auto       head = path.substr(0, dot);
    const auto rest = dot == std::string_view::npos ? std::string_view{} : path.substr(dot + 1);
    const bool each = head.ends_with("[]");
    if (each) head.remove_suffix(2);
    if (!j.is_object() || !j.contains(head)) return false;
    const auto& v = j[std::string(head)];
    if (!each) return rest.empty() || carries(v, rest);
    if (!v.is_array() || v.empty()) return false;
    return std::ranges::all_of(v, [&](const auto& e) { return rest.empty() ? true : carries(e, rest); });
}

fs::path docs_dir() { return fs::absolute(fs::path(__FILE__)).parent_path().parent_path().parent_path() / "docs"; }
} // namespace

E2E replay{"replay", [] {
    Platform platform;
    platform.start();

    "a credential the platform echoes back — as a URL parameter, a header line, and bare in prose — never reaches the output"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("echo");
        auto r = platform.gitcode({"repo", "create", "new", "--org", "o", "--json"}, dir);
        expect(fatal(e2e::exited(r, 5))) << show(r) << "a remote failure";
        const auto j = document(r);
        expect(fatal(is_envelope(j))) << r.out;
        expect(eq(j["error"]["kind"], "remote"));
        expect(eq(j["error"]["exit"], 5));
        expect(mentions(r, "create failed")) << "the platform's message is surfaced, scrubbed...";
        expect(mentions(r, "<redacted>")) << "...everywhere it carried the credential";
        expect(eq(mentions(r, token), false));
        expect(eq(j.dump().find(token) != std::string::npos, false)) << "the envelope too";
        expect(mentions(r, "TLS certificate verification is OFF")) << "the degradation is said";
        expect(eq(j["meta"]["degradations"].size() > 0, true)) << "and recorded";
        // the history (design §9.1) records the step, and not the credential the platform echoed
        std::ifstream file(dir / "history.jsonl");
        std::ostringstream on_disk;
        on_disk << file.rdbuf();
        expect(on_disk.str().find("\"op\":\"repo.create\"") != std::string::npos) << on_disk.str();
        expect(on_disk.str().find("\"error\"") != std::string::npos) << "the failure is recorded";
        expect(eq(on_disk.str().find(token), std::string::npos)) << "the echoed credential never reaches the file";
    };

    "a 404 is not_found (7), an existing release is found (0) or a conflict (8) by --on-exists, a hostile 400 is remote (5)"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("classes");
        auto missing = platform.gitcode({"release", "get", "nope", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::exited(missing, 7))) << show(missing);
        expect(eq(document(missing)["error"]["kind"], "not_found"));
        expect(eq(document(missing)["error"]["http"], 404)) << document(missing).dump();
        expect(mentions(missing, "not found"));
        auto found = platform.gitcode({"release", "create", "v1", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(found))) << show(found);
        expect(eq(document(found)["data"]["action"], "found")) << "ensured: reported, never recreated";
        expect(eq(by_token(platform.requests(), token).back()["method"], "GET")) << "the last thing asked was a read";
        auto conflict = platform.gitcode({"release", "create", "v1", "-R", "o/r", "--on-exists", "fail", "--json"}, dir);
        expect(fatal(e2e::exited(conflict, 8))) << show(conflict);
        expect(eq(document(conflict)["error"]["kind"], "conflict"));
        expect(mentions(conflict, "release v1 exists"));
        auto refused = platform.gitcode({"pr", "create", "-R", "o/r", "--head", "h", "--base", "main", "--title", "hostile title", "--json"}, dir);
        expect(fatal(e2e::exited(refused, 5))) << show(refused);
        expect(mentions(refused, "<redacted>"));
        expect(eq(mentions(refused, token), false));
        expect(eq(document(refused)["error"]["http"], 400));
        // a verb the platform declares it does not serve is refused before any request,
        // as `unsupported`, with the platform's fact (design §4.3)
        auto lacks = platform.gitcode({"commit", "compare", "-R", "o/r", "--base", "main", "--head", "dev", "--json"}, dir);
        expect(fatal(e2e::exited(lacks, 2))) << show(lacks);
        expect(mentions(lacks, "gitcode does not support commit.compare: gitcode publishes no compare endpoint"));
        expect(eq(document(lacks)["error"]["kind"], std::string("unsupported")));
        expect(eq(document(lacks)["error"]["planned"], false));
    };

    "an invalid token is auth (3), a rate-limited one is rate_limit (4) with Retry-After; neither is retried into success"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("tokens");
        auto invalid = platform.gitcode({"tag", "list", "-R", "o/r", "--json"}, dir, "INVALIDAAAAAAAAAAAAAAAAAAAAAAAAA");
        expect(fatal(e2e::exited(invalid, 3))) << show(invalid);
        expect(eq(document(invalid)["error"]["kind"], "auth"));
        expect(eq(document(invalid)["error"]["http"], 401));
        expect(mentions(invalid, "gitany auth")) << "the remedy names the account commands";
        auto limited = platform.gitcode({"tag", "list", "-R", "o/r", "--json"}, dir, tired);
        expect(fatal(e2e::exited(limited, 4))) << show(limited);
        const auto j = document(limited);
        expect(eq(j["error"]["kind"], "rate_limit"));
        expect(eq(j["error"]["retry_after"], 1));
        expect(eq(j["error"]["http"], 429));
        expect(eq(by_token(platform.requests(), tired).size(), std::size_t{4})) << "asked, then the three idempotent retries the policy allows";
        // A token that lacks a permission: the platform says which (the header github sends with
        // every refusal of a read-only token, measured 2026-12-03), and so does the remedy
        auto noperm = platform.github({"issue", "create", "-R", "o/r", "--title", "t", "--json"}, dir,
                                      {{"GITANY_TOKEN_GITHUB", "NOPERMAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"}});
        expect(fatal(e2e::exited(noperm, 5))) << show(noperm);
        expect(eq(document(noperm)["error"]["permissions"], "issues=write")) << show(noperm);
        expect(mentions(noperm, "the token lacks Issues (write)")) << show(noperm);
    };

    "a private CA: with GITANY_CA_FILE the platform's own certificate is trusted under full verification; without it the handshake fails; a bad file is named"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir  = e2e::tree({{"placeholder", ""}});
        // self-signed: its own root. The generic spelling: an ok image's path grammar is
        // POSIX's, so a Windows path with backslashes is a bare name there (design §11.1)
        const auto cert = std::filesystem::path(os::fs::generic(platform_script().parent_path() / "platform-cert.pem"));
        std::vector<env_entry> verify_on{{"GITANY_TLS_VERIFY", "1"}, {"GITANY_TOKEN", token}, {"GITANY_HOST", platform.base},
                                         {"GITANY_PLATFORM", "gitcode"}};
        // An ok image on Windows carries no root store: the TLS library reads none there and
        // fails before it adds an extra CA. The roots are then named in SSL_CERT_FILE (measured
        // on the windows-openkal leg, 2026-12-01), and step 2 cannot be expressed.
        const bool no_roots = os::is_openkal && os::env::system() == std::optional<std::string>{"windows"};
        if (no_roots) verify_on.push_back({"SSL_CERT_FILE", cert.string()});
        const auto with = [&](std::vector<env_entry> extra) {
            std::vector<env_entry> env = verify_on;
            env.insert(env.end(), extra.begin(), extra.end());
            return env;
        };
        // 1. verification on, the root named: the request goes through, no degradation said
        auto trusted = platform.run({"release", "list", "-R", "o/r", "--json", "--jq", ".ok"}, dir, with({{"GITANY_CA_FILE", cert.string()}}));
        expect(fatal(e2e::succeeded(trusted))) << show(trusted);
        expect(eq(trusted.out, std::string("true\n")));
        expect(eq(trusted.err.find("verification is OFF") == std::string::npos, true)) << show(trusted);
        // 2. verification on, no root: the handshake fails, and the remedy offers the test switch, loudly
        if (!no_roots) {
            auto untrusted = platform.run({"release", "list", "-R", "o/r", "--json"}, dir, verify_on);
            expect(fatal(e2e::exited(untrusted, 5))) << show(untrusted);
            expect(mentions(untrusted, "GITANY_TLS_VERIFY=0 for a test CA"));
            expect(eq(document(untrusted)["error"]["kind"], std::string("remote")));
        }
        // 3. a CA file that is not there: the remedy names the file, not the switch
        auto missing = platform.run({"release", "list", "-R", "o/r"}, dir, with({{"GITANY_CA_FILE", (dir / "no-such-ca.pem").string()}}));
        expect(fatal(e2e::exited(missing, 5))) << show(missing);
        expect(mentions(missing, "no-such-ca.pem")) << show(missing);
        expect(mentions(missing, "ca_file")) << show(missing);
        // 4. the host rule's ca_file replaces the process-wide one: [host."<base>"] ca_file = the root
        const auto cfg = dir / "config.toml";
        {
            std::ofstream out(cfg, std::ios::binary);
            // a TOML literal string: a Windows path's backslashes are not escapes
            out << "[host.\"" << platform.base << "\"]\nplatform = \"gitcode\"\nca_file = '" << cert.string() << "'\n";
        }
        std::error_code ec;
        std::filesystem::permissions(cfg, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write, std::filesystem::perm_options::replace, ec);
        auto by_rule = platform.run({"release", "list", "-R", "o/r", "--json", "--jq", ".ok"}, dir,
                                    with({{"GITANY_CA_FILE", (dir / "no-such-ca.pem").string()}, {"GITANY_CONFIG", os::fs::generic(cfg)}}));
        expect(fatal(e2e::succeeded(by_rule))) << show(by_rule);
        expect(eq(by_rule.out, std::string("true\n"))) << "the rule's root replaced the bad one";
    };

    "an idempotent read is retried through a 503; a write that fails in transport is uncertain, and not retried"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("flaky");
        const std::string flaky_read = "FLAKYREADAAAAAAAAAAAAAAAAAAAAAAAA";
        const std::string flaky_write = "FLAKYWRITEAAAAAAAAAAAAAAAAAAAAAAA";
        auto read = platform.gitcode({"tag", "list", "-R", "o/r", "--json", "-v"}, dir, flaky_read);
        expect(fatal(e2e::succeeded(read))) << show(read);
        expect(eq(document(read)["data"].size(), std::size_t{2}));
        expect(eq(by_token(platform.requests(), flaky_read).size(), std::size_t{2})) << "the 503, then the answer";
        expect(mentions(read, "retry")) << "the retry is an event (-v)";
        auto wrote = platform.gitcode({"tag", "create", "v3", "-R", "o/r", "--ref", std::string(40, 'b'), "--yes", "--json"}, dir, flaky_write);
        expect(fatal(e2e::exited(wrote, 5))) << show(wrote);
        expect(eq(document(wrote)["error"]["uncertain"], true)) << "it may have been applied";
        expect(eq(by_token(platform.requests(), flaky_write).size(), std::size_t{1})) << "a POST is sent once";
    };

    "a read whose body is cut short is read again; one that stays cut short ends as 'truncated response' after the retries (gitany#25 #13)"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("cut");
        const std::string once   = "CUTONCEAAAAAAAAAAAAAAAAAAAAAAAAAAA";
        const std::string always = "CUTALWAYSAAAAAAAAAAAAAAAAAAAAAAAAA";
        auto read = platform.gitcode({"tag", "list", "-R", "o/r", "--json", "-v"}, dir, once);
        expect(fatal(e2e::succeeded(read))) << show(read);
        expect(eq(document(read)["data"].size(), std::size_t{2})) << "the whole answer, not the half";
        expect(eq(by_token(platform.requests(), once).size(), std::size_t{2})) << "the cut answer, then the whole one";
        expect(mentions(read, "truncated response")) << "the retry event says why (-v)";
        auto spent = platform.gitcode({"tag", "list", "-R", "o/r", "--json"}, dir, always, {{"GITANY_HTTP_RETRIES", "1"}});
        expect(fatal(e2e::exited(spent, 5))) << show(spent);
        expect(mentions(spent, "truncated response")) << show(spent);
        expect(eq(by_token(platform.requests(), always).size(), std::size_t{2})) << "one send and the one retry the setting allows, then the error";
    };

    "a platform that stalls ends at the command's deadline: kind timeout, exit 5, nothing retried past it"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("stall");
        const std::string stall = "STALLAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
        const auto began = std::chrono::steady_clock::now();
        auto r = platform.gitcode({"tag", "list", "-R", "o/r", "--json", "--timeout", "2"}, dir, stall);
        const auto took = std::chrono::steady_clock::now() - began;
        expect(fatal(e2e::exited(r, 5))) << show(r);
        expect(eq(document(r)["error"]["kind"], "timeout")) << show(r);
        expect(mentions(r, "deadline of 2s")) << show(r);
        expect(took < std::chrono::seconds{12}) << "the 30 s stall was cut at the deadline";
        // GITANY_TIMEOUT is the same bound, from the environment
        auto e = platform.gitcode({"tag", "list", "-R", "o/r", "--json"}, dir, stall, {{"GITANY_TIMEOUT", "2"}});
        expect(fatal(e2e::exited(e, 5))) << show(e);
        expect(eq(document(e)["error"]["kind"], "timeout")) << show(e);
    };

    "a listed asset whose download answers 404 is not_found (7), never a digest mismatch"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("gone");
        {
            std::ofstream m(dir / "manifest.json");
            m << std::format(R"({{"file":"gone.tar.gz","sha256":"{}"}})", gitany::sha256::hash(payload).hex());
        }
        auto r = platform.gitcode({"asset", "verify", "-R", "o/r", "--tag", "v9", "--manifest", "manifest.json", "--json"}, dir);
        expect(fatal(e2e::exited(r, 7))) << show(r);
        const auto row = document(r)["data"]["rows"][0];
        expect(eq(row["match"], false));
        expect(eq(row["actual"], "")) << "nothing was hashed";
        expect(eq(row["error"]["http"], 404)) << show(r);
    };

    "run download streams each artifact's archive from its signed hop, without the credential; an expired one is reported"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("run-download");
        auto r = platform.github({"run", "download", "4242", "-R", "o/r", "-D", "arts", "--json"}, dir);
        expect(fatal(e2e::succeeded(r))) << show(r);
        const auto data = document(r)["data"];
        expect(fatal(eq(data.size(), std::size_t{2}))) << show(r);
        expect(eq(data[0]["name"], "dist"));
        expect(eq(data[0]["bytes"], static_cast<long long>(payload.size())));
        expect(eq(data[0]["sha256"], gitany::sha256::hash(payload).hex()));
        expect(eq(data[1]["expired"], true));
        expect(eq(data[1]["file"].is_null(), true));
        std::ifstream in(dir / "arts" / "dist.zip", std::ios::binary);
        const std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        expect(eq(got, payload));
        const auto reqs = platform.requests();
        expect(eq(std::ranges::all_of(reqs, [](const auto& q) {
                      return !q["path"].template get<std::string>().starts_with("/cdn/") || q["authorization"].is_null();
                  }),
                  true)) << "the archive's bytes came without the credential";
        auto missing = platform.github({"run", "download", "4242", "-R", "o/r", "-n", "nope", "--json"}, dir);
        expect(fatal(e2e::exited(missing, 7))) << show(missing);
        auto gitlab = platform.gitlab({"run", "download", "9", "-R", "o/r", "--json"}, dir);
        expect(eq(document(gitlab)["error"]["kind"], "unsupported")) << show(gitlab);
    };

    "release get --latest reads the platform's latest; run list carries the trigger, the head's repository, the attempt and a duration; --event narrows"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("latest");
        auto latest = platform.github({"release", "get", "--latest", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(latest))) << show(latest);
        expect(eq(document(latest)["data"]["tag"], "v1"));
        expect(eq(went(platform.requests(), "/api/v3/repos/o/r/releases/latest"), true));
        auto both = platform.github({"release", "get", "v1", "--latest", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::exited(both, 2))) << show(both);
        auto runs = platform.github({"run", "list", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(runs))) << show(runs);
        const auto first = document(runs)["data"][0];
        expect(eq(first["event"], "push"));
        expect(eq(first["head_repo"], "o/r"));
        expect(eq(first["workflow_path"], ".github/workflows/ci.yml"));
        expect(eq(first["attempt"], 2));
        expect(eq(first["duration_s"], 160)) << "from run_started_at to updated_at";
        expect(eq(document(runs)["data"][1]["duration_s"].is_null(), true)) << "a run still going has none";
        auto pushes = platform.github({"run", "list", "-R", "o/r", "--event", "pull_request", "--json"}, dir);
        expect(fatal(e2e::succeeded(pushes))) << show(pushes);
        expect(eq(document(pushes)["data"].size(), std::size_t{1}));
        expect(eq(document(pushes)["data"][0]["head_repo"], "fork/r"));
    };

    "file get of a file past the contents route's inline limit never answers an empty file: the size and sha are the platform's, text is null with a degradation, and -o writes the verified bytes (gitany#25 #8)"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("file-big");
        std::string big;
        while (big.size() < 1'100'000) big += "0123456789abcdef\n"; // past the fake's 1 MB and the 1 MiB of a document
        write_text(dir / "big.txt", big);
        auto put = platform.github({"file", "put", "big/file.txt", "-R", "o/r", "--from", "big.txt", "-m", "big", "--json"}, dir);
        expect(fatal(e2e::succeeded(put))) << show(put);
        const auto sha = document(put)["data"]["sha"].get<std::string>();
        // without -o: the file's identity, honestly — not size 0 and text ""
        auto bare = platform.github({"file", "get", "big/file.txt", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(bare))) << show(bare);
        expect(eq(document(bare)["data"]["size"], static_cast<long long>(big.size()))) << show(bare);
        expect(eq(document(bare)["data"]["sha"], sha)) << show(bare);
        expect(eq(document(bare)["data"]["text"].is_null(), true)) << show(bare);
        bool said = false; // the harness's own TLS note is a degradation too: look for ours among them
        for (const auto& note : document(bare)["meta"]["degradations"])
            said = said || note.get<std::string>().starts_with(std::to_string(big.size()) + " bytes: the platform does not return the file inline");
        expect(said) << "a degradation names the size and what to do: " << show(bare);
        // with -o: the bytes, read by the raw route and checked against the blob id
        auto to_file = platform.github({"file", "get", "big/file.txt", "-R", "o/r", "-o", "big.out", "--json"}, dir);
        expect(fatal(e2e::succeeded(to_file))) << show(to_file);
        std::ifstream in(dir / "big.out", std::ios::binary);
        const std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        expect(eq(got == big, true)) << "the file holds every byte";
        expect(eq(document(to_file)["data"]["size"], static_cast<long long>(big.size())));
        expect(eq(document(to_file)["data"]["text"].is_null(), true)) << "past the inline limit the document carries no text";
    };

    "file get refuses bytes that are not the blob the platform names: verify, exit 6 — never a file that is short or other than stated (gitany#25 #8)"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("file-blob");
        write_text(dir / "one.json", "{\"v\":1}\n");
        auto put = platform.github({"file", "put", "blob/a.json", "-R", "o/r", "--from", "one.json", "-m", "m", "--json"}, dir);
        expect(fatal(e2e::succeeded(put))) << show(put);
        auto bad = platform.github({"file", "get", "blob/a.json", "-R", "o/r", "--json"}, dir, {{"GITANY_TOKEN_GITHUB", std::string("BADBLOB") + std::string(25, 'A')}});
        expect(fatal(e2e::exited(bad, 6))) << show(bad);
        expect(mentions(bad, "not the " + std::string(40, '0') + " the platform states")) << show(bad);
        auto good = platform.github({"file", "get", "blob/a.json", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(good))) << show(good);
    };

    "file put to a repository the account reads but may not write says so: an auth error naming the route's limit, not 'check the owner/repo/tag' (gitany#25 #14)"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("file-fork");
        write_text(dir / "one.json", "{\"v\":1}\n");
        auto put = platform.github({"file", "put", "a.json", "-R", "fork/r", "--from", "one.json", "-m", "m", "--json"}, dir);
        expect(fatal(e2e::exited(put, 3))) << show(put);
        expect(mentions(put, "is readable, but this account cannot write")) << show(put);
        expect(mentions(put, "push with git")) << show(put);
        expect(eq(mentions(put, "check the owner/repo/tag"), false)) << show(put);
        expect(eq(document(put)["error"]["http"], 404)) << "the platform's own status is kept";
        // a branch that was named answers the same 404 when it does not exist: not called a permission
        auto branch = platform.github({"file", "put", "a.json", "-R", "fork/r", "--from", "one.json", "-m", "m", "--branch", "nope", "--json"}, dir);
        expect(fatal(e2e::exited(branch, 7))) << show(branch);
        expect(mentions(branch, "the branch does not exist, or this account may not write there")) << show(branch);
        // the same write to a repository that does not exist stays a 404 (exit 7)
        auto gone = platform.github({"file", "put", "a.json", "-R", "nobody/nothing", "--from", "one.json", "-m", "m", "--json"}, dir);
        expect(fatal(e2e::exited(gone, 7))) << show(gone);
    };

    "api --input sends the file as the body: the plan counts its bytes, and the platform receives them"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("api-input");
        const std::string content = "{\"message\":\"m\",\"content\":\"aGk=\"}";
        write_text(dir / "body.json", content);
        auto plan = platform.github({"api", "-X", "PUT", "repos/o/r/contents/api/input.txt", "--input", "body.json", "--dry-run", "--json"}, dir);
        expect(fatal(e2e::succeeded(plan))) << show(plan);
        expect(eq(document(plan)["data"][0]["body_bytes"], static_cast<long long>(content.size()))) << show(plan);
        auto sent = platform.github({"api", "-X", "PUT", "repos/o/r/contents/api/input.txt", "--input", "body.json", "--json"}, dir);
        expect(fatal(e2e::succeeded(sent))) << show(sent);
        auto got = platform.github({"file", "get", "api/input.txt", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(got))) << show(got);
        expect(eq(document(got)["data"]["text"], "hi")) << show(got);
    };

    "api follows a redirect to bytes only into --output-file, and without the credential"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("api-redirect");
        auto to_stdout = platform.github({"api", "repos/o/r/actions/artifacts/7/zip", "--json"}, dir);
        expect(fatal(e2e::exited(to_stdout, 5))) << show(to_stdout);
        expect(mentions(to_stdout, "--output-file")) << show(to_stdout);
        auto to_file = platform.github({"api", "repos/o/r/actions/artifacts/7/zip", "--output-file", "dist.zip", "--json"}, dir);
        expect(fatal(e2e::succeeded(to_file))) << show(to_file);
        std::ifstream in(dir / "dist.zip", std::ios::binary);
        const std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        expect(eq(got, payload));
        expect(eq(mentions(to_file, token), false));
    };

    "pr update-branch asks the platform to bring the head up to date and answers requested (202, the push comes after); --expect-head is the platform's guard; platforms that cannot say why (gitany#25 #3)"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("pr-update");
        auto plan = platform.github({"pr", "update-branch", "12", "-R", "o/r", "--expect-head", std::string(40, 'c'), "--dry-run", "--json"}, dir);
        expect(fatal(e2e::succeeded(plan))) << show(plan);
        auto done = platform.github({"pr", "update-branch", "12", "-R", "o/r", "--expect-head", std::string(40, 'c'), "--json"}, dir);
        expect(fatal(e2e::succeeded(done))) << show(done);
        expect(eq(document(done)["data"]["action"], "requested")) << show(done);
        expect(eq(document(done)["data"]["number"], "12"));
        nlohmann::json put;
        for (const auto& r : platform.requests())
            if (r["method"] == "PUT" && r["path"].get<std::string>().ends_with("/pulls/12/update-branch")) put = r;
        expect(fatal(put.contains("json") && put["json"].is_object())) << "the request was sent";
        expect(eq(put["json"].value("expected_head_sha", std::string{}), std::string(40, 'c'))) << put.dump();
        auto bare = platform.github({"pr", "update-branch", "12", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(bare))) << show(bare);
        auto moved = platform.github({"pr", "update-branch", "12", "-R", "o/r", "--expect-head", std::string(40, 'f'), "--json"}, dir);
        expect(fatal(!e2e::succeeded(moved))) << "the platform refuses a head that is not the one named: " << show(moved);
        auto gl = platform.gitlab({"pr", "update-branch", "3", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::exited(gl, 2))) << show(gl);
        expect(mentions(gl, "rebases the source branch onto the target")) << "the reason is the platform's own fact";
        auto gc = platform.gitcode({"pr", "update-branch", "3", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::exited(gc, 2))) << show(gc);
        expect(eq(document(gc)["error"]["kind"], "unsupported"));
    };

    "run job-logs reads one job's log as raw bytes through the signed hop, without the credential; a platform with no byte stream says why (gitany#25 #4)"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("job-logs");
        const auto before = platform.requests().size();
        auto logs = platform.github({"run", "job-logs", "5151", "-R", "o/r"}, dir);
        expect(fatal(e2e::succeeded(logs))) << show(logs);
        expect(logs.out.starts_with("log line one\nlog line two\n")) << logs.out << " — the bytes of the job, no envelope";
        expect(eq(mentions(logs, token), false)) << "a log is where a credential is echoed back: it crosses the sanitizer";
        const auto log = platform.requests();
        bool asked = false;
        for (std::size_t i = before; i < log.size(); ++i) {
            const auto path = log[i]["path"].get<std::string>();
            if (path.ends_with("/actions/jobs/5151/logs")) asked = true;
            if (path.starts_with("/log/")) expect(eq(log[i]["authorization"].is_null(), true)) << "the signed hop carried no credential: " << log[i].dump();
        }
        expect(eq(asked, true)) << "the job's own route was read, not the run's";
        auto gc = platform.gitcode({"run", "job-logs", "5151", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::exited(gc, 2))) << show(gc);
        expect(mentions(gc, "POST query answering JSON")) << show(gc);
    };

    "pr get says where a push goes — the base's commit, the head's repository, whether maintainers may push — and a list says what it knows and nothing more (gitany#25 #5)"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("pr-shape");
        auto own = platform.github({"pr", "get", "12", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(own))) << show(own);
        expect(eq(document(own)["data"]["base_sha"], std::string(40, 'b'))) << show(own);
        expect(eq(document(own)["data"]["head_repo"], "o/r"));
        expect(eq(document(own)["data"]["maintainer_can_modify"], false));
        auto fork = platform.github({"pr", "get", "24", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(fork))) << show(fork);
        expect(eq(document(fork)["data"]["head_repo"], "fork/r")) << "a fork's, not the base's";
        expect(eq(document(fork)["data"]["maintainer_can_modify"], true));
        auto list = platform.github({"pr", "list", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(list))) << show(list);
        expect(eq(document(list)["data"][0]["base_sha"], std::string(40, 'b')));
        expect(eq(document(list)["data"][0]["head_repo"], "o/r"));
        expect(eq(document(list)["data"][0]["maintainer_can_modify"].is_null(), true)) << "a list does not state it: null, never false";
        expect(eq(document(list)["data"][0]["merge_state"].is_null(), true)) << "nor its mergeability";
    };

    "pr get --wait-mergeable reads again until the platform has computed its verdict; a verdict that never comes is the last read and a degradation, not an error; a merged pull request is not waited for (gitany#25 #6)"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("pr-wait");
        const auto reads = [&](std::string_view number) {
            std::size_t n = 0;
            for (const auto& r : platform.requests())
                if (r["method"] == "GET" && r["path"].get<std::string>().ends_with(std::format("/pulls/{}", number))) ++n;
            return n;
        };
        auto once = platform.github({"pr", "get", "26", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(once))) << show(once);
        expect(eq(document(once)["data"]["merge_state"], "unknown")) << "GitHub computes it on a first read and says unknown meanwhile";
        const auto before = reads("22");
        auto waited = platform.github({"pr", "get", "22", "-R", "o/r", "--wait-mergeable", "30", "--json"}, dir);
        expect(fatal(e2e::succeeded(waited))) << show(waited);
        expect(eq(document(waited)["data"]["merge_state"], "clean")) << show(waited);
        expect(eq(reads("22") - before, std::size_t{2})) << "the first read and one more, until it settled";
        expect(eq(mentions(waited, "still unknown"), false)) << show(waited);
        auto never = platform.github({"pr", "get", "27", "-R", "o/r", "--wait-mergeable", "1", "--json"}, dir);
        expect(fatal(e2e::succeeded(never))) << show(never);
        expect(eq(document(never)["data"]["merge_state"], "unknown"));
        expect(mentions(never, "still unknown after 1s")) << "the last read is the answer, and it says it is not final";
        const auto merged_before = reads("23");
        auto merged = platform.github({"pr", "get", "23", "-R", "o/r", "--wait-mergeable", "30", "--json"}, dir);
        expect(fatal(e2e::succeeded(merged))) << show(merged);
        expect(eq(reads("23") - merged_before, std::size_t{1})) << "unknown is all github says of a merged one: no wait";
        auto bad = platform.github({"pr", "get", "12", "-R", "o/r", "--wait-mergeable", "soon", "--json"}, dir);
        expect(fatal(e2e::exited(bad, 2))) << show(bad);
        const auto asked = platform.requests().size();
        auto none = platform.gitcode({"pr", "get", "12", "-R", "o/r", "--wait-mergeable", "5", "--json"}, dir);
        expect(fatal(e2e::exited(none, 2))) << show(none);
        expect(eq(platform.requests().size(), asked)) << "refused by name before anything was read";
        expect(mentions(none, "states no mergeability")) << show(none);
    };

    "pr merge: blocked and behind stop at the gate unless --admin lets the platform decide; a draft, a conflict and a moved head stay refused; --wait-mergeable works (gitany#25 #1 #6)"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("pr-admin");
        const auto merged_ = [&](std::size_t from, std::string_view number) {
            const auto log = platform.requests(); // by value: one copy, not a reference into a temporary
            for (std::size_t i = from; i < log.size(); ++i) {
                const auto& r = log[i];
                if (r["method"] == "PUT" && r["path"].get<std::string>().ends_with(std::format("/pulls/{}/merge", number))) return true;
            }
            return false;
        };
        // without --admin: refused by the gate, nothing sent, and the remedy names the way through
        auto from = platform.requests().size();
        auto blocked = platform.github({"pr", "merge", "20", "-R", "o/r", "--yes", "--json"}, dir);
        expect(fatal(e2e::exited(blocked, 8))) << show(blocked);
        expect(mentions(blocked, "--admin")) << show(blocked);
        expect(eq(merged_(from, "20"), false)) << "the merge was not sent";
        // with --admin and an account the rules do not let through: the request goes, the platform refuses
        from = platform.requests().size();
        auto refused = platform.github({"pr", "merge", "20", "-R", "o/r", "--admin", "--yes", "--json"}, dir);
        expect(fatal(e2e::exited(refused, 5))) << show(refused);
        expect(eq(merged_(from, "20"), true)) << "the platform was asked, which is what --admin is for";
        expect(mentions(refused, "admin: merging past the platform's 'blocked' verdict")) << "the bypass is a degradation";
        // with an account it lets through: merged, and --expect-head is the platform's guard too
        const std::string admin = "ADMIN" + std::string(27, 'A');
        for (const std::string number : {"20", "21"}) {
            auto done = platform.github({"pr", "merge", number, "-R", "o/r", "--admin", "--expect-head", std::string(40, 'c'), "--yes", "--json"}, dir,
                                        {{"GITANY_TOKEN_GITHUB", admin}});
            expect(fatal(e2e::succeeded(done))) << show(done);
            expect(eq(document(done)["data"]["action"], "merged")) << show(done);
        }
        const auto log = platform.requests(); // a copy: requests() returns the log by value
        nlohmann::json put;
        for (const auto& r : log)
            if (r["method"] == "PUT" && r["path"].get<std::string>().ends_with("/pulls/21/merge")) put = r;
        expect(fatal(put.contains("json") && put["json"].is_object())) << "the merge's body was logged";
        expect(eq(put["json"].value("sha", std::string{}), std::string(40, 'c'))) << "--expect-head reached the platform as `sha`: " << put.dump();
        // what no account can merge stays refused, --admin or not
        for (const auto& [number, why] : {std::pair<std::string, std::string>{"25", "conflicts"}, {"24", "is a draft"}, {"23", "already merged"}}) {
            from = platform.requests().size();
            auto no = platform.github({"pr", "merge", number, "-R", "o/r", "--admin", "--yes", "--json"}, dir, {{"GITANY_TOKEN_GITHUB", admin}});
            expect(fatal(e2e::exited(no, 8))) << show(no);
            expect(mentions(no, why)) << number << ": " << show(no);
            expect(eq(merged_(from, number), false)) << number << ": nothing was sent";
        }
        from = platform.requests().size();
        auto moved = platform.github({"pr", "merge", "20", "-R", "o/r", "--admin", "--expect-head", std::string(40, 'f'), "--yes", "--json"}, dir, {{"GITANY_TOKEN_GITHUB", admin}});
        expect(fatal(e2e::exited(moved, 8))) << show(moved);
        expect(eq(merged_(from, "20"), false)) << "a head that moved merges nothing";
        // a platform it was not measured on refuses it by name, before any request
        from = platform.requests().size();
        auto gc = platform.gitcode({"pr", "merge", "12", "-R", "o/r", "--admin", "--yes", "--json"}, dir);
        expect(fatal(e2e::exited(gc, 2))) << show(gc);
        expect(mentions(gc, "carries no --admin for pr.merge")) << show(gc);
        expect(eq(platform.requests().size(), from)) << "nothing was sent";
        // --wait-mergeable: refused by name on every real run in 2026.12.4.1; it waits for the verdict now
        auto waited = platform.github({"pr", "merge", "29", "-R", "o/r", "--wait-mergeable", "30", "--yes", "--json"}, dir);
        expect(fatal(e2e::succeeded(waited))) << show(waited);
        expect(eq(document(waited)["data"]["action"], "merged")) << show(waited);
        auto fast = platform.github({"pr", "merge", "28", "-R", "o/r", "--yes", "--json"}, dir);
        expect(fatal(e2e::exited(fast, 8))) << show(fast);
        expect(mentions(fast, "--wait-mergeable 10")) << "an unknown verdict is refused with the way to wait";
    };

    "api: a 2xx that carries no body succeeded — data is null in every format, not 'not JSON' (a dispatch answers 204; gitany#25 #12)"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("api-204");
        const char* dispatch = "repos/o/r/actions/workflows/release.yml/dispatches";
        auto json = platform.github({"api", "-X", "POST", dispatch, "-f", "ref=main", "--json"}, dir);
        expect(fatal(e2e::succeeded(json))) << show(json);
        expect(eq(document(json)["ok"], true)) << show(json);
        expect(eq(document(json)["data"].is_null(), true)) << show(json);
        expect(eq(mentions(json, "not JSON"), false)) << show(json);
        auto nd = platform.github({"api", "-X", "POST", dispatch, "-f", "ref=main", "--output-format", "ndjson"}, dir);
        expect(fatal(e2e::succeeded(nd))) << show(nd);
        expect(eq(mentions(nd, "not JSON"), false)) << show(nd);
        auto human = platform.github({"api", "-X", "POST", dispatch, "-f", "ref=main"}, dir);
        expect(fatal(e2e::succeeded(human))) << show(human);
        expect(eq(mentions(human, "not JSON"), false)) << show(human);
        auto raw = platform.github({"api", "-X", "POST", dispatch, "-f", "ref=main", "--output-format", "raw"}, dir);
        expect(fatal(e2e::succeeded(raw))) << show(raw);
        expect(eq(raw.out.find_first_not_of(" \t\r\n") == std::string::npos, true)) << "raw: zero bytes for a body of zero bytes: " << raw.out;
        // a non-2xx is still what it was: classified, not read as an empty success
        auto refused = platform.github({"api", "-X", "POST", "repos/o/r/actions/workflows/nope.yml/dispatches", "--json"}, dir);
        expect(eq(document(refused)["ok"], false)) << show(refused);
    };

    "mirror --verify only reads: the release must exist, each asset match; a listed asset that answers 404 is not_found, never a mismatch"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("mirror-verify");
        {
            std::ofstream plan(dir / "plan.json");
            plan << std::format(R"([{{"platform":"gitcode","org":"o","repo":"r","tag":"v1","assets":[]}},)"
                                R"({{"platform":"gitcode","org":"o","repo":"r","tag":"v1","assets":[{{"file":"a.tar.gz","sha256":"{0}","path":"a.tar.gz"}}]}},)"
                                R"({{"platform":"gitcode","org":"o","repo":"r","tag":"v9","assets":[{{"file":"gone.tar.gz","sha256":"{0}"}}]}}])",
                                gitany::sha256::hash(payload).hex());
        }
        const auto before = platform.requests().size();
        auto r = platform.gitcode({"mirror", "--plan", "plan.json", "--verify", "--json"}, dir);
        expect(fatal(e2e::exited(r, 7))) << show(r);
        const auto steps = document(r)["data"]["steps"];
        expect(fatal(eq(steps.size(), std::size_t{3}))) << show(r);
        expect(eq(steps[0]["op"], "release.get"));
        expect(eq(steps[0]["result"], "exists"));
        expect(eq(steps[1]["op"], "asset.verify")) << "a path in the plan is not uploaded under --verify";
        expect(eq(steps[1]["result"], "verified"));
        expect(eq(steps[2]["result"], "failed"));
        expect(eq(steps[2]["error"]["kind"], "not_found"));
        const auto reqs = platform.requests();
        for (std::size_t i = before; i < reqs.size(); ++i)
            expect(eq(reqs[i]["method"], "GET")) << reqs[i].dump() << " — --verify wrote something";
        auto both = platform.gitcode({"mirror", "--plan", "plan.json", "--verify", "--replace", "--json"}, dir);
        expect(fatal(e2e::exited(both, 2))) << show(both);
    };

    "file put creates, leaves the same bytes unchanged, replaces only at --expect-sha, and names a conflict; file get reads the blob sha and the text (github and gitcode shapes)"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("file");
        write_text(dir / "one.json", "{\"v\":1}\n");
        write_text(dir / "two.json", "{\"v\":2}\n");
        for (const std::string_view shape : {"github", "gitcode"}) {
            const auto as = [&](std::initializer_list<std::string> args) {
                return shape == "github" ? platform.github(args, dir) : platform.gitcode(args, dir);
            };
            const std::string path = std::format("deep/{}/pointer.json", shape);
            auto created = as({"file", "put", path, "-R", "o/r", "--from", "one.json", "-m", "create", "--json"});
            expect(fatal(e2e::succeeded(created))) << show(created);
            expect(eq(document(created)["data"]["action"], "created")) << shape;
            const auto first = document(created)["data"]["sha"].get<std::string>();
            auto same = as({"file", "put", path, "-R", "o/r", "--from", "one.json", "-m", "again", "--json"});
            expect(eq(document(same)["data"]["action"], "unchanged")) << shape << ": nothing is written for the same bytes";
            auto bare = as({"file", "put", path, "-R", "o/r", "--from", "two.json", "-m", "replace", "--json"});
            expect(fatal(e2e::exited(bare, 8))) << show(bare);
            expect(mentions(bare, "--expect-sha " + first)) << "the remedy names the sha to replace";
            auto stale = as({"file", "put", path, "-R", "o/r", "--from", "two.json", "-m", "replace", "--expect-sha", std::string(40, '0'), "--json"});
            expect(fatal(e2e::exited(stale, 8))) << show(stale);
            auto updated = as({"file", "put", path, "-R", "o/r", "--from", "two.json", "-m", "replace", "--expect-sha", first, "--json"});
            expect(fatal(e2e::succeeded(updated))) << show(updated);
            expect(eq(document(updated)["data"]["action"], "updated")) << shape;
            auto got = as({"file", "get", path, "-R", "o/r", "--json"});
            expect(fatal(e2e::succeeded(got))) << show(got);
            expect(eq(document(got)["data"]["text"], "{\"v\":2}\n")) << shape;
            expect(eq(document(got)["data"]["sha"], document(updated)["data"]["sha"])) << shape;
            auto missing = as({"file", "get", "nope.json", "-R", "o/r", "--json"});
            expect(fatal(e2e::exited(missing, 7))) << show(missing);
            auto escape = as({"file", "get", "../x", "-R", "o/r", "--json"});
            expect(fatal(e2e::exited(escape, 2))) << show(escape);
            auto plan = as({"file", "put", path, "-R", "o/r", "--from", "two.json", "-m", "x", "--expect-sha", first, "--dry-run", "--json"});
            expect(fatal(e2e::succeeded(plan))) << show(plan);
            expect(eq(document(plan)["data"].size(), std::size_t{2})) << "the read, then the write";
        }
        auto gitlab = platform.gitlab({"file", "get", "x.json", "-R", "o/r", "--json"}, dir);
        expect(eq(document(gitlab)["error"]["kind"], "unsupported")) << show(gitlab);
    };

    "a gitcode release created without notes or a name carries its tag as both, from the CLI and from a plan: the platform refuses a bare create"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("bodyless");
        auto r = platform.gitcode({"release", "create", "v7", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(r))) << show(r);
        const auto reqs = platform.requests();
        const auto create = std::ranges::find_if(reqs, [](const auto& q) {
            return q["method"] == "POST" && q["path"].template get<std::string>().ends_with("/releases");
        });
        expect(fatal(create != reqs.end()));
        expect(eq((*create)["json"]["body"], "v7")) << create->dump();
        expect(eq((*create)["json"]["name"], "v7")) << create->dump();
        // a mirror plan's release: named after its tag too, its assets after it
        write_text(dir / "plan.json", R"([{"platform":"gitcode","org":"o","repo":"r","tag":"v8","assets":[]},)"
                                      R"({"platform":"gitcode","org":"o","repo":"r","tag":"v8","after":0,"assets":[]}])");
        auto ensured = platform.gitcode({"mirror", "--plan", "plan.json", "--json"}, dir);
        expect(fatal(e2e::succeeded(ensured))) << show(ensured);
        const auto steps = document(ensured)["data"]["steps"];
        expect(eq(steps[0]["result"], "ensured")) << show(ensured);
    };

    "run watch answers the finished run with its jobs; --anonymous sends no credential and says so"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("watch");
        auto w = platform.github({"run", "watch", "4242", "-R", "o/r", "--interval", "1", "--exit-status", "--json"}, dir);
        expect(fatal(e2e::succeeded(w))) << show(w);
        expect(eq(document(w)["data"]["status"], "done"));
        expect(eq(document(w)["data"]["jobs"].size(), std::size_t{3}));
        const auto before = platform.requests().size();
        // the fake's own host names the instance: with no account, nothing else would
        const auto host = platform.base.substr(std::string_view("https://").size());
        auto anon = platform.run({"release", "get", "--latest", "-R", host + "/o/r", "--platform", "github", "--anonymous", "--json"}, dir);
        expect(fatal(e2e::succeeded(anon))) << show(anon);
        expect(eq(document(anon)["meta"]["account"], "anonymous"));
        const auto notes = document(anon)["meta"]["degradations"];
        expect(std::ranges::any_of(notes, [](const auto& n) { return n.template get<std::string>().starts_with("anonymous: "); })) << notes.dump();
        const auto reqs = platform.requests();
        expect(fatal(reqs.size() > before));
        for (std::size_t i = before; i < reqs.size(); ++i) expect(eq(reqs[i]["authorization"].is_null(), true)) << reqs[i].dump();
    };

    "on a platform that states no digest, an ensured upload of the same bytes is unchanged and other bytes are a conflict (gitcode shape)"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("ensure-no-digest");
        write_text(dir / "a.tar.gz", payload);
        auto same = platform.gitcode({"asset", "upload", "a.tar.gz", "-T", "v1", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(same))) << show(same);
        expect(eq(document(same)["data"][0]["action"], "unchanged")) << show(same);
        auto said = platform.gitcode({"asset", "upload", "a.tar.gz", "-T", "v1", "-R", "o/r"}, dir);
        expect(fatal(e2e::succeeded(said))) << show(said);
        expect(mentions(said, "unchanged a.tar.gz (")) << show(said) << "the line says the word the answer holds";
        expect(!mentions(said, "uploaded a.tar.gz")) << show(said) << "nothing was sent";
        write_text(dir / "a.tar.gz", "other bytes\n");
        auto other = platform.gitcode({"asset", "upload", "a.tar.gz", "-T", "v1", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::exited(other, 8))) << show(other);
    };

    "an asset past the first 30 of a release is found: verify reads every asset the release lists"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("thirty-five");
        write_text(dir / "m.json", std::format(R"({{"file":"f35.bin","sha256":"{}"}})", gitany::sha256::hash(payload).hex()));
        auto r = platform.github({"asset", "verify", "-R", "o/r", "--tag", "v35", "--manifest", "m.json", "--json"}, dir);
        expect(fatal(e2e::succeeded(r))) << show(r);
        expect(eq(document(r)["data"]["ok"], true));
    };

    "verify downloads the asset through the CDN hop, with no credential on the download"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("verify");
        {
            std::ofstream m(dir / "manifest.json");
            m << std::format(R"({{"file":"a.tar.gz","sha256":"{}"}})", gitany::sha256::hash(payload).hex());
        }
        auto r = platform.gitcode({"asset", "verify", "-R", "o/r", "--tag", "v1", "--manifest", "manifest.json"}, dir);
        expect(fatal(e2e::succeeded(r))) << show(r);
        expect(mentions(r, "1 assets OK"));
        const auto reqs = platform.requests();
        // the API call carried the header...
        expect(eq(std::ranges::any_of(reqs, [](const auto& q) {
                      return q["path"].template get<std::string>().find("/releases/tags/v1") != std::string::npos &&
                             q["authorization"].template get<std::string>().starts_with("Bearer ");
                  }),
                  true));
        // ...the download and the redirect target it followed did not
        expect(eq(std::ranges::all_of(reqs, [](const auto& q) {
                      const auto p = q["path"].template get<std::string>();
                      return !(p.starts_with("/dl/") || p.starts_with("/cdn/")) || q["authorization"].is_null();
                  }),
                  true));
        expect(eq(went(reqs, "/cdn/"), true)); // the hop was followed to the bytes
        expect(eq(mentions(r, token), false));
    };

    "upload PUTs the bytes to the signed url without the credential, with the platform's headers"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("upload");
        const std::string bytes(4096, 'x');
        {
            std::ofstream f(dir / "b.tar.gz", std::ios::binary);
            f << bytes;
        }
        auto r = platform.gitcode({"asset", "upload", "b.tar.gz", "-R", "o/r", "--tag", "v1", "--json"}, dir);
        expect(fatal(e2e::succeeded(r))) << show(r);
        expect(eq(document(r)["data"][0]["file"], "b.tar.gz"));
        expect(eq(document(r)["data"][0]["bytes"], 4096)) << r.out;
        expect(eq(mentions(r, token), false));
        const auto        reqs = platform.requests(); // owned here: the pointer below must not dangle
        const nlohmann::json* put = nullptr;
        for (const auto& q : reqs)
            if (q["method"] == "PUT" && q["path"].template get<std::string>().starts_with("/put/b.tar.gz")) put = &q;
        expect(fatal(put != nullptr)) << "no PUT reached the signed url";
        expect(eq((*put)["authorization"].is_null(), true)); // our token never travels with the bytes
        expect(eq((*put)["x_obs_acl"] == "public-read", true)); // the platform's headers travel verbatim
        expect(eq((*put)["body"].get<long long>(), 4096LL));
    };

    "upload sends the type the signed url names: a .zip goes as application/zip, which the storage checks (gitany#32)"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("upload-zip");
        {
            std::ofstream f(dir / "c.zip", std::ios::binary);
            f << std::string(1024, 'z');
        }
        auto r = platform.gitcode({"asset", "upload", "c.zip", "-R", "o/r", "--tag", "v1", "--json"}, dir);
        expect(fatal(e2e::succeeded(r))) << show(r) << "the storage refuses the bytes under another type (401)";
        const auto            reqs = platform.requests();
        const nlohmann::json* put  = nullptr;
        for (const auto& q : reqs)
            if (q["method"] == "PUT" && q["path"].template get<std::string>().starts_with("/put/c.zip")) put = &q;
        expect(fatal(put != nullptr)) << "no PUT reached the signed url";
        expect(eq((*put)["content_type"], "application/zip")) << (*put).dump();
        expect(eq((*put)["authorization"].is_null(), true));
    };

    "upload (gitlab) sends the bytes as a one-field multipart with the credential, then links the file to the release; the link is the asset"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto        dir = platform.dir("upload-gitlab");
        const std::string bytes(4096, 'y');
        {
            std::ofstream f(dir / "a.tar.gz", std::ios::binary);
            f << bytes;
        }
        // before: the release has no link to the file (the fake starts with none)
        const std::string links = "/api/v4/projects/o%2Fr/releases/v1/assets/links";
        auto               listed = platform.gitlab({"asset", "list", "-R", "gitlab.com/o/r", "--tag", "v1", "--json"}, dir);
        expect(fatal(e2e::succeeded(listed))) << show(listed);
        expect(eq(document(listed)["data"].size(), std::size_t{0})) << listed.out;
        auto r = platform.gitlab({"asset", "upload", "a.tar.gz", "-R", "gitlab.com/o/r", "--tag", "v1", "--json"}, dir);
        expect(fatal(e2e::succeeded(r))) << show(r);
        expect(eq(document(r)["data"][0]["file"], "a.tar.gz"));
        expect(eq(document(r)["data"][0]["bytes"], 4096)) << r.out;
        expect(eq(document(r)["data"][0]["url"], platform.base + "/-/project/5/uploads/3f2a91c0/a.tar.gz")) << r.out << "the link's url: the upload's instance-relative path behind the instance's origin";
        expect(eq(mentions(r, token), false));
        const auto reqs = platform.requests(); // owned here: the pointers below must not dangle
        const nlohmann::json* post = nullptr;
        const nlohmann::json* link = nullptr;
        for (const auto& q : reqs) {
            if (q["method"] == "POST" && q["path"] == "/api/v4/projects/o%2Fr/uploads") post = &q;
            if (q["method"] == "POST" && q["path"] == links) link = &q;
        }
        expect(fatal(post != nullptr)) << "no POST reached the uploads endpoint";
        expect(eq((*post)["content_type"].template get<std::string>().starts_with("multipart/form-data; boundary="), true)) << (*post)["content_type"].dump();
        expect(eq((*post)["private_token"] == token, true)) << "the credential travels with the bytes on the platform's own host";
        expect((*post)["body"].get<long long>() > 4096LL) << "the multipart wraps the 4096 bytes";
        expect(fatal(link != nullptr)) << "no link was made: the file would be an upload, not a release asset";
        expect(eq((*link)["private_token"] == token, true)) << "the link is made with the credential";
        expect(eq((*link)["json"]["name"], "a.tar.gz")) << (*link)["json"].dump();
        expect(eq((*link)["json"]["url"], platform.base + "/-/project/5/uploads/3f2a91c0/a.tar.gz")) << (*link)["json"].dump();
        // after: the release lists it
        auto after = platform.gitlab({"asset", "list", "-R", "gitlab.com/o/r", "--tag", "v1", "--json"}, dir);
        expect(fatal(e2e::succeeded(after))) << show(after);
        expect(eq(document(after)["data"].size(), std::size_t{1})) << after.out;
        expect(eq(document(after)["data"][0]["name"], "a.tar.gz")) << after.out;
        // the human line states the same fact, and the upload does not die on it
        {
            std::ofstream f(dir / "b.tar.gz", std::ios::binary);
            f << "the second asset";
        }
        auto human = platform.gitlab({"asset", "upload", "b.tar.gz", "-R", "gitlab.com/o/r", "--tag", "v1"}, dir);
        expect(fatal(e2e::succeeded(human))) << show(human);
        expect(mentions(human, "uploaded b.tar.gz (16 bytes) -> " + platform.base + "/-/project/5/uploads/3f2a91c0/b.tar.gz")) << show(human);
    };

    "an authenticated call the platform redirects elsewhere is not followed"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("redirect");
        auto r = platform.gitcode({"release", "get", "v1", "-R", "o/redirect", "--json"}, dir);
        expect(fatal(e2e::exited(r, 5))) << show(r);
        expect(eq(document(r)["error"]["kind"], "remote"));
        expect(mentions(r, "302"));
        expect(eq(went(platform.requests(), "/elsewhere"), false)); // the credential stayed on the platform
        expect(eq(mentions(r, token), false));
    };

    "upload (github) carries the credential to the upload host: the plan names the header, and the platform refuses the bytes without it"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto        dir = platform.dir("upload-github");
        const std::string bytes(2048, 'z');
        {
            std::ofstream f(dir / "tool.zip", std::ios::binary);
            f << bytes;
        }
        // the rehearsal names the header on the hop the bytes take
        auto plan = platform.github({"asset", "upload", "tool.zip", "-R", "o/r", "--tag", "v1", "--dry-run", "--json"}, dir);
        expect(fatal(e2e::succeeded(plan))) << show(plan);
        const auto steps = document(plan)["data"];
        expect(fatal(steps.size() == 2)) << plan.out;
        expect(eq(steps[1]["url"], "<prepare./upload_url>")) << plan.out << "what the release's answer will name is said in place (the query never prints: sanitize cuts it)";
        bool names_it = false;
        for (const auto& h : steps[1]["header_names"]) names_it = names_it || h == "Authorization";
        expect(eq(names_it, true)) << plan.out << "the upload step carries the credential's header";
        const auto before = platform.requests().size();
        auto       r = platform.github({"asset", "upload", "tool.zip", "-R", "o/r", "--tag", "v1", "--json"}, dir);
        expect(fatal(e2e::succeeded(r))) << show(r);
        expect(eq(document(r)["data"][0]["url"], platform.base + "/dl/tool.zip")) << r.out;
        expect(eq(mentions(r, token), false));
        const auto        reqs = platform.requests();
        const nlohmann::json* put = nullptr;
        for (auto i = before; i < reqs.size(); ++i)
            if (reqs[i]["method"] == "POST" && reqs[i]["path"].template get<std::string>().starts_with("/api/v3/repos/o/r/releases/901/assets")) put = &reqs[i];
        expect(fatal(put != nullptr)) << "the bytes did not reach the upload route";
        // the fake answers 401 to an upload without it, as GitHub does: this is what turns red should the step lose the header again
        expect(eq((*put)["authorization"] == "Bearer " + token, true)) << (*put)["authorization"].dump();
        expect(eq((*put)["body"].get<long long>(), 2048LL));
    };

    "an answer that names a header with a line break in its value is refused before the credential-free hop"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir   = platform.dir("crlf-header");
        const auto file  = dir / "crlf.tar.gz";
        write_text(file, "the asset's bytes");
        const std::string crlf = "CRLF" + token.substr(4); // CRLF-prefixed, credential-shaped
        const auto        before = platform.requests().size();
        auto up = platform.gitcode({"asset", "upload", "crlf.tar.gz", "-R", "o/r", "--tag", "v1", "--json"}, dir, crlf);
        expect(fatal(e2e::exited(up, 5))) << show(up) << "the platform's answer is hostile: remote";
        expect(mentions(up, "line break")) << up.out;
        expect(eq(mentions(up, crlf), false)) << "the credential never reaches the output";
        expect(eq(went_after(platform.requests(), before, "/put/"), false)) << "the hop that would have carried the forged header never went";
    };

    "a URL an answer names with userinfo — another host to a second reader — is refused before anything is sent"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto        dir = platform.dir("poison");
        const std::string poison = "POISON" + token.substr(6); // POISON-prefixed, credential-shaped
        {
            std::ofstream f(dir / "poison.tar.gz", std::ios::binary);
            f << "bytes";
        }
        const auto before = platform.requests().size();
        // the upload target the release names
        auto up = platform.github({"asset", "upload", "poison.tar.gz", "-R", "o/r", "--tag", "v1", "--json"}, dir, {{"GITANY_TOKEN_GITHUB", poison}});
        expect(fatal(e2e::exited(up, 2))) << show(up);
        expect(mentions(up, "userinfo")) << show(up);
        expect(eq(document(up)["error"]["kind"], "usage")) << up.out;
        // the next page the Link header names
        auto list = platform.github({"release", "list", "-R", "o/r", "--json"}, dir, {{"GITANY_TOKEN_GITHUB", poison}});
        expect(fatal(e2e::exited(list, 2))) << show(list);
        expect(mentions(list, "userinfo")) << show(list);
        // nothing reached the elsewhere path, with or without a credential; the token itself reached the platform's own routes
        const auto reqs = platform.requests();
        for (auto i = before; i < reqs.size(); ++i)
            expect(eq(reqs[i]["path"].template get<std::string>().starts_with("/elsewhere"), false)) << reqs[i].dump();
        expect(eq(by_token(reqs, poison).size() > 0, true));
        expect(eq(mentions(up, poison), false)) << "the token never prints";
    };

    "--dry-run sends nothing; --yes is what a destructive verb needs off a terminal"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("dry");
        const auto before = platform.requests().size();
        auto dry = platform.gitcode({"tag", "delete", "v1", "-R", "o/r", "--dry-run", "--json"}, dir);
        expect(fatal(e2e::succeeded(dry))) << show(dry);
        expect(eq(document(dry)["meta"]["dry_run"], true));
        expect(eq(document(dry)["data"][0]["method"], "DELETE"));
        expect(eq(platform.requests().size(), before)) << "nothing was sent";
        auto refused = platform.gitcode({"tag", "delete", "v1", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::exited(refused, 2))) << show(refused);
        expect(mentions(refused, "pass --yes")) << show(refused);
        expect(eq(platform.requests().size(), before)) << "and still nothing";
        auto yes = platform.gitcode({"tag", "delete", "v1", "-R", "o/r", "--yes", "--json"}, dir);
        expect(fatal(e2e::succeeded(yes))) << show(yes);
        expect(eq(document(yes)["data"]["action"], "deleted"));
        expect(eq(platform.requests().size(), before + 1));
        expect(eq(platform.requests().back()["method"], "DELETE"));
    };

    "the general surface against gitcode's shape: what the platform saw, and what stayed out"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("general");
        auto tags = platform.gitcode({"tag", "list", "-R", "o/r"}, dir);
        expect(fatal(e2e::succeeded(tags))) << show(tags);
        expect(mentions(tags, "v1"));
        expect(mentions(tags, std::string(40, 'b').substr(0, 10))) << "the sha, short";
        expect(mentions(tags, "protected")) << "the resource's own columns, in its order";
        expect(eq(tags.out.find("name\tsha\tprotected") != std::string::npos || tags.out.find("name  sha") != std::string::npos, true)) << show(tags);
        // create resolves the branch first, then names the commit: never the branch
        auto created = platform.gitcode({"tag", "create", "v2", "-R", "o/r", "--ref", "main", "--yes", "--json"}, dir);
        expect(fatal(e2e::succeeded(created))) << show(created);
        expect(eq(document(created)["data"]["sha"], std::string(40, 'b')));
        expect(eq(document(created)["data"]["action"], "created"));
        const auto reqs = platform.requests(); // owned here: the pointer below must not dangle
        const nlohmann::json* posted = nullptr;
        for (const auto& q : reqs)
            if (q["method"] == "POST" && q["path"].template get<std::string>().ends_with("/tags")) posted = &q;
        expect(fatal(posted != nullptr)) << "no tag reached the platform";
        expect(eq((*posted)["json"]["tag_name"], "v2"));
        expect(eq((*posted)["json"]["refs"], std::string(40, 'b')));
        expect(went(reqs, "/api/v5/repos/o/r/commits/main")) << "the branch was resolved to its commit first";
        auto branches = platform.gitcode({"branch", "list", "-R", "o/r", "--json", "--jq", "[.data[].name]"}, dir);
        expect(fatal(e2e::succeeded(branches))) << show(branches);
        expect(eq(branches.out, "[\"main\",\"dev\"]\n")) << show(branches);
        auto commits = platform.gitcode({"commit", "list", "-R", "o/r", "--ref", "dev", "--json", "--jq", ".data[0].summary"}, dir);
        expect(fatal(e2e::succeeded(commits))) << show(commits);
        expect(eq(commits.out, "second\n")) << "the first line of the message, as a string prints";
        auto one = platform.gitcode({"commit", "get", "main", "-R", "o/r", "--json", "--jq", ".data.summary"}, dir);
        expect(fatal(e2e::succeeded(one))) << show(one);
        expect(eq(one.out, "the message\n"));

        auto releases = platform.gitcode({"release", "list", "-R", "o/r", "--json", "--jq", "[.data[].tag]"}, dir);
        expect(fatal(e2e::succeeded(releases))) << show(releases);
        expect(eq(releases.out, "[\"v1\",\"v0\"]\n"));
        expect(mentions(platform.gitcode({"release", "list", "-R", "o/r"}, dir), "v1"));
        auto release = platform.gitcode({"release", "get", "v1", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(release))) << show(release);
        const auto rj = document(release);
        expect(eq(rj["data"]["id"], "77"));
        expect(eq(rj["data"]["tag"], "v1"));
        expect(eq(rj["data"]["created_at"], "2026-11-30T10:49:28Z")) << "+08:00 becomes UTC RFC 3339";
        expect(eq(rj["meta"]["platform"], "gitcode"));
        expect(eq(rj["meta"]["command"], "release.get"));
        expect(eq(rj["meta"]["target"]["owner"], "o"));
        expect(eq(rj["meta"]["account"], "env"));
        expect(eq(rj["meta"]["host"].get<std::string>().starts_with("https://127.0.0.1:"), true)) << "the account's host, as the fake serves it";
        auto assets = platform.gitcode({"asset", "list", "-R", "o/r", "--tag", "v1", "--json", "--jq", ".data[0].name"}, dir);
        expect(fatal(e2e::succeeded(assets))) << show(assets);
        expect(eq(assets.out, "a.tar.gz\n"));
        const auto out = platform.dir("downloaded");
        auto dl = platform.gitcode({"asset", "download", "a.tar.gz", "-R", "o/r", "--tag", "v1", "--out", (out / "a.tar.gz").string()}, dir);
        expect(fatal(e2e::succeeded(dl))) << show(dl);
        expect(mentions(dl, "downloaded a.tar.gz"));
        std::ifstream got(out / "a.tar.gz", std::ios::binary);
        std::ostringstream bytes;
        bytes << got.rdbuf();
        got.close();
        expect(eq(bytes.str(), payload)) << "the CDN hop delivered the asset";
        auto adel = platform.gitcode({"asset", "delete", "a.tar.gz", "-R", "o/r", "--tag", "v1", "--yes", "--json"}, dir);
        expect(fatal(e2e::succeeded(adel))) << show(adel);
        expect(went(platform.requests(), "/api/v5/repos/o/r/releases/v1/attach_files/9")) << "gitcode deletes by the tag and the attachment's id the list states (gitany#32)";
        expect(went(platform.requests(), "/api/v5/repos/o/r/releases/tags/v1")) << "the release was read first";
        auto missing = platform.gitcode({"asset", "delete", "nope.bin", "-R", "o/r", "--tag", "v1", "--yes", "--json"}, dir);
        expect(fatal(e2e::exited(missing, 7))) << show(missing) << "found by name before anything is deleted";
        expect(eq(document(missing)["error"]["kind"], "not_found"));

        auto prs = platform.gitcode({"pr", "list", "-R", "o/r"}, dir);
        expect(fatal(e2e::succeeded(prs))) << show(prs);
        expect(mentions(prs, "Add x"));
        expect(mentions(prs, "dev -> main") || mentions(prs, "dev") && mentions(prs, "main"));
        expect(mentions(prs, "merged"));
        auto as_json = platform.gitcode({"pr", "list", "-R", "o/r", "--json"}, dir);
        const auto rows = document(as_json);
        expect(fatal(is_envelope(rows) && rows["data"].is_array() && rows["data"].size() == 2)) << as_json.out;
        expect(eq(rows["data"][1]["merged"].get<bool>(), true));
        expect(eq(rows["data"][0]["number"], "12"));
        auto pr = platform.gitcode({"pr", "get", "12", "-R", "o/r", "--json", "--jq", ".data.title"}, dir);
        expect(fatal(e2e::succeeded(pr))) << show(pr);
        expect(eq(pr.out, "Add x\n"));
        auto record = platform.gitcode({"pr", "get", "12", "-R", "o/r", "--json"}, dir);
        const auto full = document(record);
        expect(fatal(e2e::succeeded(record))) << show(record);
        expect(eq(full["data"]["labels"][0], "bug") && eq(full["data"]["labels"][1], "cli")) << show(record) << "a record carries its labels' names";
        expect(eq(full["data"]["body"], "the body of #12")) << show(record) << "and its text";
        expect(eq(full["data"]["head_sha"], "cccccccccccccccccccccccccccccccccccccccc")) << show(record) << "and the commit of its head";
        auto page = platform.gitcode({"issue", "get", "7", "-R", "o/r"}, dir);
        expect(fatal(e2e::succeeded(page))) << show(page);
        expect(page.out.starts_with("#7 Bug\n")) << show(page) << "a record reads as a page does: what names it, first";
        expect(mentions(page, "labels: bug")) << show(page) << "the labels' names, spelled as a list";
        expect(page.out.find("\n\nthe body of #7\n") != std::string::npos) << show(page) << "the text follows, after a blank line";
        auto prc = platform.gitcode({"pr", "create", "-R", "o/r", "--head", "feat", "--base", "main", "--title", "Add y", "--json"}, dir);
        expect(fatal(e2e::succeeded(prc))) << show(prc);
        expect(eq(document(prc)["data"]["number"], "13"));
        auto merged = platform.gitcode({"pr", "merge", "12", "-R", "o/r", "--yes", "--json"}, dir);
        expect(fatal(e2e::succeeded(merged))) << show(merged);
        expect(went(platform.requests(), "/api/v5/repos/o/r/pulls/12/merge"));
        // --method: the request carries it where the platform has more than one way to
        // merge; the v5 row states one, and the refusal says so by name
        auto squash = platform.gitcode({"pr", "merge", "12", "-R", "o/r", "--method", "squash", "--yes", "--json"}, dir);
        expect(fatal(e2e::exited(squash, 2))) << show(squash);
        expect(mentions(squash, "carries no --method for pr.merge with 'squash'")) << show(squash);
        auto github_squash = platform.github({"pr", "merge", "12", "-R", "github.com/o/r", "--method", "squash", "--yes", "--dry-run", "--json"}, dir);
        expect(fatal(e2e::succeeded(github_squash))) << show(github_squash);
        expect(eq(document(github_squash)["data"][0]["body_bytes"], 25L)) << show(github_squash) << R"({"merge_method":"squash"})";
        // --expect-head: the pull request is read first, and a head that moved merges nothing
        const std::string head(40, 'c'); // what the fake's pull request 12 names as its head
        auto pinned = platform.gitcode({"pr", "merge", "12", "-R", "o/r", "--expect-head", head, "--yes", "--json"}, dir);
        expect(fatal(e2e::succeeded(pinned))) << show(pinned);
        const auto log = platform.requests();
        expect(log.size() >= 2 && eq(log[log.size() - 2]["path"], "/api/v5/repos/o/r/pulls/12")
               && eq(log.back()["path"], "/api/v5/repos/o/r/pulls/12/merge")) << "the read, then the merge";
        const auto before = log.size();
        auto moved = platform.gitcode({"pr", "merge", "12", "-R", "o/r", "--expect-head", std::string(40, 'b'), "--yes", "--json"}, dir);
        expect(fatal(e2e::exited(moved, 8))) << show(moved);
        expect(mentions(moved, "head is " + head)) << show(moved);
        expect(eq(platform.requests().size(), before + 1)) << "the read alone: nothing was merged";
        // an issue's labels: a request of their own, and carried by its create where the platform takes them
        auto labelled = platform.gitcode({"issue", "labels", "7", "-R", "o/r", "--labels", "bug,cli", "--json"}, dir);
        expect(fatal(e2e::succeeded(labelled))) << show(labelled);
        expect(eq(platform.requests().back()["path"], "/api/v5/repos/o/issues/7") && eq(platform.requests().back()["json"]["labels"], "bug,cli"))
            << show(labelled);
        auto starting = platform.github({"issue", "create", "-R", "github.com/o/r", "--title", "New", "--labels", "bug,cli", "--json"}, dir);
        expect(fatal(e2e::succeeded(starting))) << show(starting);
        expect(eq(platform.requests().back()["json"]["labels"][1], "cli")) << show(starting);
        auto refused = platform.gitcode({"issue", "create", "-R", "o/r", "--title", "New", "--labels", "bug", "--json"}, dir);
        expect(fatal(e2e::exited(refused, 2))) << show(refused);
        expect(mentions(refused, "carries no --labels for issue.create")) << show(refused);
        // a release: --latest is GitHub's own member; a dispatch carries its inputs
        auto latest = platform.github({"release", "edit", "v1", "-R", "github.com/o/r", "--latest", "true", "--dry-run", "--json"}, dir);
        expect(fatal(e2e::succeeded(latest))) << show(latest);
        expect(eq(document(latest)["data"][1]["body_bytes"], 22L)) << show(latest) << R"({"make_latest":"true"})";
        auto dispatched = platform.github({"workflow", "start", "release.yml", "-R", "github.com/o/r", "--ref", "main", "draft_release=false", "--yes", "--json"}, dir);
        expect(fatal(e2e::succeeded(dispatched))) << show(dispatched);
        expect(eq(platform.requests().back()["json"]["inputs"]["draft_release"], "false")) << show(dispatched);
        auto prclose = platform.gitcode({"pr", "close", "12", "-R", "o/r", "--yes", "--json"}, dir);
        expect(fatal(e2e::exited(prclose, 2))) << show(prclose) << "nothing verified says this platform closes a pull request";
        auto issues = platform.gitcode({"issue", "list", "-R", "o/r", "--json", "--jq", "[.data[].number]"}, dir);
        expect(fatal(e2e::succeeded(issues))) << show(issues);
        expect(eq(issues.out, "[\"7\"]\n")) << "the pull request in the issues feed is left out";
        auto ic = platform.gitcode({"issue", "create", "-R", "o/r", "--title", "New", "--json", "--jq", ".data.number"}, dir);
        expect(fatal(e2e::succeeded(ic))) << show(ic);
        expect(eq(ic.out, "8\n"));
        auto iclose = platform.gitcode({"issue", "close", "7", "-R", "o/r", "--yes", "--json", "--jq", ".data.state"}, dir);
        expect(fatal(e2e::succeeded(iclose))) << show(iclose);
        expect(eq(iclose.out, "closed\n"));
        // every step left a history line, and none of them the credential
        std::ifstream file(dir / "history.jsonl");
        std::ostringstream on_disk;
        on_disk << file.rdbuf();
        file.close();
        for (std::string_view op : {"tag.list", "tag.create", "branch.list", "commit.list", "commit.get", "release.list", "release.get",
                                    "asset.list", "asset.download", "asset.delete", "pr.list", "pr.get", "pr.create", "pr.merge",
                                    "issue.list", "issue.create", "issue.close"})
            expect(on_disk.str().find(std::format(R"("op":"{}")", op)) != std::string::npos) << op << " not recorded";
        expect(eq(on_disk.str().find(token), std::string::npos)) << "the echoed credential never reaches the file";
    };

    "every request names the tool — User-Agent: gitany/<version> — and github's shape refuses a request without one"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("user-agent");
        // the version the program states is the one it names itself with: no second copy of the number here
        const auto stated = platform.run({"version"}, dir);
        expect(fatal(e2e::succeeded(stated))) << show(stated);
        const auto expected = "gitany/" + stated.out.substr(0, stated.out.find('\n'));
        // the fake answers 403 to a github-shaped request without the header, as api.github.com does (2026-12-03)
        const auto before = platform.requests().size();
        auto github_list = platform.github({"release", "list", "-R", "github.com/o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(github_list))) << show(github_list);
        auto gitlab_list = platform.gitlab({"release", "list", "-R", "gitlab.com/o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(gitlab_list))) << show(gitlab_list);
        auto gitcode_list = platform.gitcode({"release", "list", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(gitcode_list))) << show(gitcode_list);
        const auto reqs = platform.requests();
        expect(fatal(reqs.size() > before)) << "nothing was sent";
        for (std::size_t i = before; i < reqs.size(); ++i)
            expect(reqs[i]["user_agent"].template get<std::string>() == expected) << reqs[i].dump();
    };

    "a User-Agent the caller named with `api -H` is sent as named"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir    = platform.dir("user-agent-own");
        const auto before = platform.requests().size();
        auto r = platform.github({"api", "/user", "-H", "User-Agent: probe/1", "--json"}, dir);
        expect(fatal(e2e::succeeded(r))) << show(r);
        const auto reqs = platform.requests();
        expect(fatal(eq(reqs.size(), before + 1))) << "the api command sends one request";
        expect(eq(reqs.back()["user_agent"], "probe/1"));
    };

    "github's shape: Link-header pagination follows the platform's cursor; the issues feed drops pull requests; the header is Bearer"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("github");
        auto r = platform.github({"release", "list", "-R", "github.com/o/r", "--limit", "0", "--json"}, dir);
        expect(fatal(e2e::succeeded(r))) << show(r);
        const auto j = document(r);
        expect(fatal(is_envelope(j))) << r.out;
        expect(eq(j["meta"]["platform"], "github"));
        expect(eq(j["meta"]["account"], "env:github"));
        expect(eq(j["meta"]["host"], platform.base)) << "the account's host, where the fake serves github's shape";
        nlohmann::json tags = nlohmann::json::array();
        for (const auto& item : j["data"]) tags.push_back(item["tag"]);
        expect(eq(tags, nlohmann::json::array({"v1", "v0", "v-1"}))) << j.dump();
        expect(eq(j["meta"]["pagination"]["count"], 3));
        expect(eq(j["meta"]["pagination"]["has_more"], false));
        expect(eq(j["meta"]["pagination"]["page"], 2));
        // the second request is the URL the Link header named, verbatim
        const auto reqs = platform.requests();
        bool second = false;
        for (const auto& q : reqs)
            second = second || (q["path"] == "/api/v3/repos/o/r/releases?per_page=2&page=2");
        expect(eq(second, true)) << "the cursor the platform named is the one followed";
        expect(eq(std::ranges::any_of(reqs, [](const auto& q) {
                      return q["path"].template get<std::string>().starts_with("/api/v3/repos/o/r/releases?") &&
                             q["authorization"].template get<std::string>() == "Bearer " + token;
                  }),
                  true));
        auto issues = platform.github({"issue", "list", "-R", "github.com/o/r", "--json", "--jq", "[.data[].number]"}, dir);
        expect(fatal(e2e::succeeded(issues))) << show(issues);
        expect(eq(issues.out, "[\"7\"]\n")) << "a pull request is not an issue";
        auto limit = platform.github({"release", "list", "-R", "github.com/o/r", "--limit", "2", "--json"}, dir);
        const auto lj = document(limit);
        expect(fatal(is_envelope(lj))) << limit.out;
        expect(eq(lj["data"].size(), std::size_t{2}));
        expect(eq(lj["meta"]["pagination"]["has_more"], true)) << "the platform said there is more";
        auto comments = platform.github({"pr", "comments", "12", "-R", "github.com/o/r", "--json", "--jq", ".data[0].body"}, dir);
        expect(fatal(e2e::succeeded(comments))) << show(comments);
        expect(eq(comments.out, "a comment\n"));
    };

    "gitlab's shape: PRIVATE-TOKEN, iid → number, opened → open, X-Next-Page ends the list"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("gitlab");
        auto prs = platform.gitlab({"pr", "list", "-R", "gitlab.com/o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(prs))) << show(prs);
        const auto j = document(prs);
        expect(fatal(is_envelope(j))) << prs.out;
        expect(eq(j["meta"]["platform"], "gitlab"));
        expect(eq(j["data"][0]["number"], "5"));
        expect(eq(j["data"][0]["state"], "open"));
        expect(eq(j["data"][0]["url"], platform.base + "/o/r/-/merge_requests/5")) << j.dump();
        auto issues = platform.gitlab({"issue", "list", "-R", "gitlab.com/o/r", "--json", "--jq", "[.data[] | {number, state}]"}, dir);
        expect(fatal(e2e::succeeded(issues))) << show(issues);
        expect(eq(issues.out, "[{\"number\":\"7\",\"state\":\"open\"}]\n")) << show(issues);
        auto releases = platform.gitlab({"release", "list", "-R", "gitlab.com/o/r", "--json", "--jq", ".data[0] | {tag, name, body}"}, dir);
        expect(fatal(e2e::succeeded(releases))) << show(releases);
        expect(eq(releases.out, "{\"body\":\"the notes\",\"name\":\"Release one\",\"tag\":\"v1\"}\n")) << show(releases);
        // the credential travelled in gitlab's header form, on every request
        const auto reqs = by_token(platform.requests(), token);
        expect(eq(std::ranges::any_of(reqs, [](const auto& q) {
                      return q["path"].template get<std::string>().starts_with("/api/v4/") && q["private_token"] == token && q["authorization"].is_null();
                  }),
                  true));
        expect(eq(std::ranges::all_of(reqs, [](const auto& q) {
                      return !q["path"].template get<std::string>().starts_with("/api/v4/") || q["authorization"].is_null();
                  }),
                  true))
            << "never Bearer on gitlab";
    };

    "three platforms in one invocation: the account is picked by -R's host, and each answers in its own shape"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("three");
        std::vector<env_entry> env{{"GITANY_TOKEN_GITHUB", token}, {"GITANY_HOST_GITHUB", platform.base},
                                   {"GITANY_TOKEN_GITLAB", fresh},  {"GITANY_HOST_GITLAB", platform.base},
                                   {"GITANY_TOKEN", tired},         {"GITANY_PLATFORM", "gitcode"}, {"GITANY_HOST", platform.base}};
        auto list = platform.run({"auth", "list"}, dir, env);
        expect(fatal(e2e::succeeded(list))) << show(list);
        expect(mentions(list, "env:github\tenv\tgithub\thttps://127.0.0.1:") && mentions(list, "env:gitlab\tenv\tgitlab\thttps://127.0.0.1:"))
            << show(list) << "the per-platform accounts, on the host their variable names";
        auto gh = platform.run({"release", "list", "-R", "github.com/o/r", "--json", "--jq", ".data[0].tag"}, dir, env);
        expect(fatal(e2e::succeeded(gh))) << show(gh);
        expect(eq(gh.out, "v1\n"));
        auto gl = platform.run({"release", "list", "-R", "gitlab.com/o/r", "--json", "--jq", ".data[0].tag"}, dir, env);
        expect(fatal(e2e::succeeded(gl))) << show(gl);
        expect(eq(gl.out, "v1\n"));
        expect(eq(by_token(platform.requests(), fresh).back()["private_token"], fresh)) << "gitlab's request carried gitlab's account";
        // gitcode's env account is the tired one: its list is rate-limited, the others are not
        auto gc = platform.run({"release", "list", "-R", "gitcode.com/o/r", "--json"}, dir, env);
        expect(fatal(e2e::exited(gc, 4))) << show(gc);
        // an account of the wrong platform is refused by name, before any request
        auto wrong = platform.run({"release", "list", "-R", "github.com/o/r", "--account", "env:gitlab", "--json"}, dir, env);
        expect(fatal(e2e::exited(wrong, 2))) << show(wrong);
        expect(mentions(wrong, "is for gitlab")) << show(wrong);
    };

    "auth test probes /user with the platform's header and states the budget; the login is remembered on a file account"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("auth");
        auto r = platform.github({"auth", "test", "--json"}, dir);
        expect(fatal(e2e::succeeded(r))) << show(r);
        const auto j = document(r);
        expect(fatal(is_envelope(j) && j["data"].is_array())) << r.out;
        expect(eq(j["data"][0]["user"], "gh-release"));
        expect(eq(j["data"][0]["status"], 200));
        expect(eq(j["data"][0]["scopes"], "repo, read:org"));
        expect(eq(j["data"][0]["rate_limit"]["limit"], 5000));
        expect(eq(j["data"][0]["rate_limit"]["remaining"], 4321));
        expect(eq(mentions(r, token), false));
        auto gl = platform.gitlab({"auth", "test"}, dir);
        expect(fatal(e2e::succeeded(gl))) << show(gl);
        expect(mentions(gl, "gl-bot")) << show(gl);
        // a file account: the probe's answer is written back as the account's login
        fs::path cfg = dir / "config.toml";
        {
            std::ofstream out(cfg, std::ios::binary);
            out << "[[account]]\nname = \"gh\"\nplatform = \"github\"\nhost = \"" << platform.base << "\"\ntoken-env = \"GH_TOKEN\"\n";
        }
        std::error_code ec;
        std::filesystem::permissions(cfg, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write, std::filesystem::perm_options::replace, ec);
        auto file = platform.run({"auth", "test", "gh", "--json", "--jq", ".data[0].user"}, dir, {{"GITANY_CONFIG", cfg.string()}, {"GH_TOKEN", token}});
        expect(fatal(e2e::succeeded(file))) << show(file);
        expect(eq(file.out, "gh-release\n")) << show(file);
        std::ifstream in(cfg);
        std::ostringstream text;
        text << in.rdbuf();
        expect(text.str().find("user = 'gh-release'") != std::string::npos || text.str().find("user = \"gh-release\"") != std::string::npos) << text.str();
    };

    "api sends the platform's path with the placeholders filled, and answers the platform's own JSON"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("api");
        auto r = platform.gitcode({"api", "repos/{owner}/{repo}/releases/tags/{tag}", "-R", "o/r", "--placeholder", "tag=v0", "--json"}, dir);
        expect(fatal(e2e::succeeded(r))) << show(r);
        const auto j = document(r);
        expect(fatal(is_envelope(j))) << r.out;
        expect(eq(j["data"]["id"], 76));
        expect(eq(j["data"]["tag_name"], "v0"));
        expect(eq(j["meta"]["command"], "api"));
        expect(went(platform.requests(), "/api/v5/repos/o/r/releases/tags/v0"));
        expect(eq(mentions(r, token), false));
        // raw is the platform's bytes, as they came
        auto raw = platform.gitcode({"api", "repos/{owner}/{repo}/releases/tags/{tag}", "-R", "o/r", "--placeholder", "tag=v0", "--output-format", "raw"}, dir);
        expect(fatal(e2e::succeeded(raw))) << show(raw);
        expect(eq(raw.out.starts_with("{\"tag_name\": \"v0\""), true)) << show(raw);
        // --include: the status line and the headers before the body
        auto with_head = platform.gitcode({"api", "repos/{owner}/{repo}/releases/tags/{tag}", "-R", "o/r", "--placeholder", "tag=v0", "--include"}, dir);
        expect(fatal(e2e::succeeded(with_head))) << show(with_head);
        expect(fatal(with_head.out.starts_with("HTTP/1.1 200\r\n"))) << show(with_head);
        expect(mentions(with_head, "\r\n\r\n")) << "a blank line, then the body" << show(with_head);
        expect(mentions(with_head, "tag_name")) << show(with_head);
        // --silent: nothing at all, the exit code is the answer
        auto silent = platform.gitcode({"api", "repos/{owner}/{repo}/releases/tags/{tag}", "-R", "o/r", "--placeholder", "tag=v0", "--silent"}, dir);
        expect(fatal(e2e::succeeded(silent))) << show(silent);
        expect(eq(silent.out.empty() && silent.err.empty(), true)) << show(silent);
        auto silent_fail = platform.gitcode({"api", "no/such/path", "-R", "o/r", "--silent"}, dir);
        expect(fatal(!e2e::succeeded(silent_fail))) << show(silent_fail) << "the exit code is the answer";
        expect(eq(silent_fail.out.empty() && silent_fail.err.empty(), true)) << show(silent_fail);
        // a binary answer never goes to stdout: --output-file takes the bytes
        auto binary = platform.gitcode({"api", "repos/{owner}/{repo}/archive", "-R", "o/r", "--output-format", "raw"}, dir);
        expect(fatal(e2e::exited(binary, 2))) << show(binary);
        expect(mentions(binary, "binary")) << show(binary);
        expect(eq(binary.out.empty(), true)) << show(binary);
        const auto archive = dir / "archive.zip";
        auto saved = platform.gitcode({"api", "repos/{owner}/{repo}/archive", "-R", "o/r", "--output-file", archive.string(), "--json"}, dir);
        expect(fatal(e2e::succeeded(saved))) << show(saved);
        expect(eq(document(saved)["data"]["action"], "downloaded")) << saved.out;
        // the literals are split so a hex escape cannot swallow the next letter;
        // the length is stated so the embedded NUL is part of the bytes
        static constexpr char raw_archive[] = "PK\x03\x04" "an archive\x00" "with NUL bytes";
        const std::string archive_bytes(raw_archive, sizeof(raw_archive) - 1);
        expect(eq(document(saved)["data"]["bytes"], static_cast<long>(archive_bytes.size()))) << saved.out;
        std::ifstream got(archive, std::ios::binary);
        std::ostringstream bytes;
        bytes << got.rdbuf();
        expect(eq(bytes.str(), archive_bytes)) << "the bytes as they came";
        // a path with a placeholder nobody filled is refused before any request
        const auto before = platform.requests().size();
        auto unfilled = platform.gitcode({"api", "repos/{owner}/{repo}/releases/tags/{tag}", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::exited(unfilled, 2))) << show(unfilled);
        expect(mentions(unfilled, "{tag}")) << show(unfilled);
        expect(eq(platform.requests().size(), before));
    };

    "a pool hands a rate-limited account's work to a fresh one: every step lands, the tired token is never retried in a loop"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("pool");
        {
            std::ofstream f(dir / "mirror.tar.gz", std::ios::binary);
            f << payload;
        }
        fs::path cfg = dir / "config.toml";
        {
            std::ofstream out(cfg, std::ios::binary);
            out << "[[account]]\nname = \"tired\"\nplatform = \"gitcode\"\nhost = \"" << platform.base << "\"\ntoken-env = \"TIRED_TOKEN\"\n"
                << "[[account]]\nname = \"fresh\"\nplatform = \"gitcode\"\nhost = \"" << platform.base << "\"\ntoken-env = \"FRESH_TOKEN\"\n"
                << "[pool.mirror]\naccounts = [\"tired\", \"fresh\"]\n";
        }
        std::error_code ec;
        std::filesystem::permissions(cfg, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write, std::filesystem::perm_options::replace, ec);
        {
            std::ofstream plan(dir / "plan.json");
            plan << R"([{"platform":"gitcode","org":"o","repo":"r","tag":"v1","pool":"mirror","assets":[{"file":"mirror.tar.gz","replace":true,"sha256":")"
                 << gitany::sha256::hash(payload).hex() << R"(","path":"mirror.tar.gz"}]},
                       {"platform":"gitcode","org":"o","repo":"r","tag":"v0","pool":"mirror","after":0,"assets":[]}])";
        }
        auto dry = platform.run({"mirror", "--plan", "plan.json", "--dry-run", "--json"}, dir, {{"GITANY_CONFIG", cfg.string()}, {"TIRED_TOKEN", tired}, {"FRESH_TOKEN", fresh}});
        expect(fatal(e2e::succeeded(dry))) << show(dry);
        expect(eq(document(dry)["data"]["steps"].size(), std::size_t{2}));
        auto r = platform.run({"mirror", "--plan", "plan.json", "--json"}, dir, {{"GITANY_CONFIG", cfg.string()}, {"TIRED_TOKEN", tired}, {"FRESH_TOKEN", fresh}});
        expect(fatal(e2e::succeeded(r))) << show(r);
        const auto j = document(r);
        expect(fatal(is_envelope(j))) << r.out;
        for (const auto& s : j["data"]["steps"]) {
            expect(eq(s["ok"], true)) << s.dump();
            expect(eq(s["status"], "ok")) << s.dump();
        }
        expect(eq(j["meta"]["account"], "")) << "no single account ran this";
        const auto reqs = platform.requests();
        expect(eq(by_token(reqs, tired).size() > 0, true)) << "the tired account was tried";
        // the tired slot cools for the Retry-After the platform stated (1 s here) and
        // may be tried again after it: a few 429s over the run, never a spin
        expect(eq(by_token(reqs, tired).size() <= 20, true)) << "and parked after its 429s, not spun: " << by_token(reqs, tired).size();
        expect(eq(by_token(reqs, fresh).size() >= 3, true)) << "the steps' requests were served by the fresh account";
        expect(eq(by_token(reqs, fresh).size() > 0, true)) << "the fresh account served the steps";
        expect(eq(mentions(r, tired), false) && eq(mentions(r, fresh), false)) << "neither token in the output";
        // the summary, as a human reads it
        auto human = platform.run({"mirror", "--plan", "plan.json"}, dir, {{"GITANY_CONFIG", cfg.string()}, {"TIRED_TOKEN", tired}, {"FRESH_TOKEN", fresh}});
        expect(fatal(e2e::succeeded(human))) << show(human);
        expect(mentions(human, "ok"));
        expect(mentions(human, "o/r@v1 mirror.tar.gz")) << show(human) << "each line names the step's tag";
    };

    "--fields selects and orders the columns; --jq filters the envelope; every json answer validates against its schema"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("shape");
        auto fields = platform.gitcode({"release", "list", "-R", "o/r", "--json", "--fields", "tag,name"}, dir);
        expect(fatal(e2e::succeeded(fields))) << show(fields);
        const auto fj = document(fields);
        std::vector<std::string> keys;
        for (const auto& k : fj["data"][0].items()) keys.push_back(k.key());
        std::ranges::sort(keys);
        expect(eq(keys, std::vector<std::string>{"name", "tag"})) << fj.dump() << "exactly the fields named";
        auto jq = platform.gitcode({"release", "list", "-R", "o/r", "--json", "--jq", ".data[].tag"}, dir);
        expect(fatal(e2e::succeeded(jq))) << show(jq);
        expect(eq(jq.out, "v1\nv0\n"));
        auto nd = platform.gitcode({"release", "list", "-R", "o/r", "--output-format", "ndjson"}, dir);
        expect(fatal(e2e::succeeded(nd))) << show(nd);
        const auto lines = std::ranges::count(nd.out, '\n');
        expect(eq(lines, 3)) << show(nd) << "two item records and one end record";
        auto filtered = platform.gitcode({"release", "list", "-R", "o/r", "--output-format", "ndjson", "--jq", "select(.type == \"item\") | .data.tag"}, dir);
        expect(fatal(e2e::succeeded(filtered))) << show(filtered);
        expect(eq(filtered.out.starts_with("v1\nv0\n"), true)) << show(filtered) << "the items, filtered";
        expect(eq(filtered.out.find("\"type\":\"end\"") != std::string::npos, true)) << show(filtered) << "the end record passes as written";
        // the schema states the answer: every required key present, for every shape
        const auto schema_of = [&](std::string_view command) { return document(platform.run({"schema", std::string(command), "--json"}, dir))["data"]; };
        validates(document(platform.gitcode({"release", "list", "-R", "o/r", "--json"}, dir)), schema_of("release.list"));
        validates(document(platform.gitcode({"release", "get", "v1", "-R", "o/r", "--json"}, dir)), schema_of("release.get"));
        validates(document(platform.gitcode({"tag", "create", "v7", "-R", "o/r", "--ref", "main", "--yes", "--json"}, dir)), schema_of("tag.create"));
        validates(document(platform.gitcode({"tag", "delete", "v7", "-R", "o/r", "--yes", "--json"}, dir)), schema_of("tag.delete"));
        validates(document(platform.gitcode({"release", "get", "nope", "-R", "o/r", "--json"}, dir)), schema_of("release.get"));
        validates(document(platform.gitcode({"asset", "list", "-R", "o/r", "--tag", "v1", "--json"}, dir)), schema_of("asset.list"));
        validates(document(platform.gitcode({"pr", "list", "-R", "o/r", "--json"}, dir)), schema_of("pr.list"));
        validates(document(platform.github({"release", "list", "-R", "github.com/o/r", "--json"}, dir)), schema_of("release.list"));
        validates(document(platform.gitlab({"pr", "list", "-R", "gitlab.com/o/r", "--json"}, dir)), schema_of("pr.list"));
    };
    // --- a platform described by a file (design §4.5) ---------------------

    "a platform described by a file serves release list through the fake platform: its rows, the account's token in the declared header, the rest refused as declared"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("platform-file");
        const auto file = dir / "corp.toml";
        write_text(file, corp_file(platform.base + "/api/v5", "127.0.0.1"));
        const std::string flag = "corp.toml"; // relative to gitany's cwd: spelled alike under every path grammar
        const auto         before = platform.requests().size(); // the log is the file's: what this case adds comes after
        const auto         with_file = std::vector<std::string>{"--platform-file", flag};
        auto run = [&](std::initializer_list<std::string> args) {
            std::vector<std::string> argv = with_file;
            argv.insert(argv.end(), args.begin(), args.end());
            return platform.run(std::move(argv), dir, {{"GITANY_TOKEN_CORP", token}});
        };
        auto r = run({"release", "list", "-R", "o/r", "--platform", "corp", "--json"});
        expect(fatal(e2e::succeeded(r))) << show(r);
        expect(eq(document(r)["data"].size(), std::size_t{2})) << r.out;
        expect(eq(document(r)["data"][0]["tag"], "v1"));
        expect(eq(document(r)["meta"]["platform"], "corp"));
        expect(eq(mentions(r, token), false));
        const auto reqs = platform.requests(); // owned here: the pointer below must not dangle
        const nlohmann::json* list = nullptr;
        for (const auto& q : reqs)
            if (q["method"] == "GET" && q["path"].template get<std::string>().starts_with("/api/v5/repos/o/r/releases?")) list = &q;
        expect(fatal(list != nullptr)) << "no release list reached the platform";
        expect(eq((*list)["authorization"], "Bearer " + token)) << "the file's header form carries the token";
        // a declared verb is refused with the platform's reason, exit 2
        auto pr = run({"pr", "list", "-R", "o/r", "--platform", "corp", "--json"});
        expect(fatal(e2e::exited(pr, 2))) << show(pr);
        expect(eq(document(pr)["error"]["kind"], "unsupported"));
        expect(mentions(pr, "corp has no pr.list"));
        expect(eq(went_after(platform.requests(), before, "/api/v5/repos/o/r/pulls"), false));
        // schema names the platforms that serve the verb: the file platform among the built-ins (design §4.5)
        auto sc = run({"schema", "release.list", "--json"});
        expect(fatal(e2e::succeeded(sc))) << show(sc);
        bool corp_serves = false;
        for (const auto& p : document(sc)["data"]["platforms"]) corp_serves = corp_serves || p == "corp";
        expect(corp_serves) << sc.out;
        auto sc2 = run({"schema", "pr.list", "--json"});
        expect(fatal(e2e::succeeded(sc2))) << show(sc2);
        bool corp_refuses = true;
        for (const auto& p : document(sc2)["data"]["platforms"]) corp_refuses = corp_refuses && p != "corp";
        expect(corp_refuses) << "the file platform serves no verb it declares unsupported";
        // the plan of a verb through the file's row
        auto dry = run({"release", "get", "v1", "-R", "o/r", "--platform", "corp", "--dry-run", "--json"});
        expect(fatal(e2e::succeeded(dry))) << show(dry);
        expect(eq(document(dry)["data"][0]["url"], platform.base + "/api/v5/repos/o/r/releases/tags/v1")) << dry.out;
        // `platforms` lists it with its source; `show` prints its rows
        auto listed = run({"platforms", "--json"});
        expect(fatal(e2e::succeeded(listed))) << show(listed);
        const auto listed_doc = document(listed); // owned here: the pointer below must not dangle
        const nlohmann::json* row = nullptr;
        for (const auto& x : listed_doc["data"])
            if (x["id"] == "corp") row = &x;
        expect(fatal(row != nullptr)) << listed.out;
        expect(eq((*row)["source"], "file:" + flag));
        expect(eq((*row)["hosts"], std::vector<std::string>{"127.0.0.1"}));
        auto shown = run({"platforms", "show", "corp", "--json"});
        expect(fatal(e2e::succeeded(shown))) << show(shown);
        expect(eq(document(shown)["data"]["rows"][0]["op"], "release.list"));
        expect(eq(document(shown)["data"]["support"].size(), gitany::backend::ops_all.size() - 3));
    };

    "a platform file names the headers its pages state themselves by: a gitlab-shaped file platform follows X-Next-Page, and the core holds no platform's header name"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("paging-file");
        const auto file = dir / "glcorp.toml";
        std::string text = std::format(R"(schema = "gitany.platform.v1"
id = "glcorp"
api_base = "{}/api/v4"
api_path = "/api/v4"
auth_header = "PRIVATE-TOKEN"
header_auth = true
web_host = "127.0.0.1"
hosts = ["127.0.0.1"]

[rate_limit]
remaining = ""
reset = ""
limit = ""
rps = 2.0
burst = 5.0

[paging]
next  = "X-Next-Page"
total = "X-Total-Pages"
page  = "X-Page"

[[rows]]
op = "release.list"
method = "GET"
path = "projects/{{project}}/releases"
query = "per_page={{#limit}}&page={{#page}}"
page = "next_header"
fields = [{{ to = "id", from = "/id", conv = "id" }}, {{ to = "tag", from = "/tag_name", conv = "text" }}, {{ to = "name", from = "/name", conv = "text" }},
          {{ to = "created_at", from = "/created_at", conv = "rfc3339" }}, {{ to = "url", from = "/_links/self", conv = "text" }}, {{ to = "body", from = "/description", conv = "text" }}]
)", platform.base);
        text += "\n[support]\n";
        for (const auto op : gitany::backend::ops_all) {
            const auto verb = std::string(gitany::backend::to_string(op));
            if (verb != "release.list") text += std::format("\"{}\" = \"unsupported\"\n", verb);
        }
        text += "\n[support.reasons]\n";
        for (const auto op : gitany::backend::ops_all) {
            const auto verb = std::string(gitany::backend::to_string(op));
            if (verb != "release.list") text += std::format("\"{}\" = \"glcorp has no {}\"\n", verb, verb);
        }
        write_text(file, text);
        const auto before = platform.requests().size();
        auto r = platform.run({"--platform-file", "glcorp.toml", "release", "list", "-R", "o/r", "--platform", "glcorp", "--json"}, dir,
                              {{"GITANY_TOKEN_GLCORP", token}});
        expect(fatal(e2e::succeeded(r))) << show(r);
        expect(eq(document(r)["data"].size(), std::size_t{1})) << r.out;
        expect(eq(document(r)["data"][0]["tag"], "v1")) << r.out;
        // the page said it was the last: one request, and the log shows it under the file's header
        const auto reqs = platform.requests();
        std::size_t lists = 0;
        for (std::size_t i = before; i < reqs.size(); ++i)
            if (reqs[i]["path"].template get<std::string>().starts_with("/api/v4/projects/o%2Fr/releases?")) {
                ++lists; // the fake's log names the Authorization header alone; the file's header form is the corp case's
            }
        expect(eq(lists, std::size_t{1})) << lists << " release lists reached the platform";
        expect(eq(document(r)["meta"].value("pagination", nlohmann::json()).value("has_more", true), false)) << r.out;
        // a row that pages by header with no names named is refused when the file is loaded
        write_text(file, std::regex_replace(text, std::regex(R"(page  = "X-Page"\n)"), ""));
        auto refused = platform.run({"--platform-file", "glcorp.toml", "release", "list", "-R", "o/r", "--platform", "glcorp", "--json"}, dir,
                                    {{"GITANY_TOKEN_GLCORP", token}});
        expect(fatal(e2e::exited(refused, 2))) << show(refused) << "an unknown platform is a usage error whose remedy says why the file was refused";
        expect(mentions(refused, "paging: next, total and page name three headers"));
        { // said once: the parse's problems are the validation's first lines, not a second time
            const auto first = refused.out.find("give all three");
            expect(fatal(first != std::string::npos)) << refused.out;
            expect(eq(refused.out.find("give all three", first + 1) == std::string::npos, true)) << refused.out;
        }
        expect(eq(went_after(platform.requests(), before + 1, "/api/v4/"), false)) << "nothing was sent for the refused file";
    };

    "a platform file in the repository's directory is not read; platforms add installs it under the home, private; platforms remove takes it away"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("platform-home");
        const auto copy = dir / "corp.toml"; // the repository's own copy: not under <home>/platforms
        write_text(copy, corp_file(platform.base + "/api/v5", "127.0.0.1"));
        const auto before = platform.requests().size(); // the log is the file's: what this case adds comes after
        auto r = platform.run({"release", "list", "-R", "o/r", "--platform", "corp", "--json"}, dir, {{"GITANY_TOKEN_CORP", token}});
        expect(fatal(e2e::exited(r, 2))) << show(r);
        expect(mentions(r, "--platform 'corp' is not a platform gitany knows")) << r.err;
        expect(mentions(r, "was refused") == false) << r.err;
        auto listed = platform.run({"platforms", "--json"}, dir);
        expect(fatal(e2e::succeeded(listed))) << show(listed);
        for (const auto& x : document(listed)["data"]) expect(eq(x["id"] == "corp", false)) << "nothing from the directory is listed";
        expect(eq(platform.requests().size(), before)) << "no request went through a file the directory named";
        // installed: checked, copied under <home>/platforms as <id>.toml, 0600 where modes exist
        auto added = platform.run({"platforms", "add", "corp.toml", "--json"}, dir); // relative: spelled alike under every path grammar
        expect(fatal(e2e::succeeded(added))) << show(added);
        const auto installed = dir / "platforms" / "corp.toml";
        expect(eq(document(added)["data"]["installed"], installed.string()));
        expect(fs::is_regular_file(installed));
        if (gitany::config::private_mode_applies()) {
            const auto loose = fs::perms::group_read | fs::perms::group_write | fs::perms::others_read | fs::perms::others_write;
            expect(eq((fs::status(installed).permissions() & loose) == fs::perms::none, true));
        }
        // loaded from the home now, without --platform-file
        auto r2 = platform.run({"release", "get", "v1", "-R", "o/r", "--platform", "corp", "--json"}, dir, {{"GITANY_TOKEN_CORP", token}});
        expect(fatal(e2e::succeeded(r2))) << show(r2);
        expect(eq(document(r2)["data"]["tag"], "v1"));
        expect(eq(document(r2)["data"]["id"], "77")) << "the row's `id` conversion reads a number as text";
        // adding it again is refused; the built-in's id cannot be installed
        auto twice = platform.run({"platforms", "add", "corp.toml", "--json"}, dir);
        expect(fatal(e2e::exited(twice, 2))) << show(twice);
        auto shown = platform.run({"platforms", "show", "corp", "--json"}, dir);
        expect(fatal(e2e::succeeded(shown))) << show(shown);
        expect(document(shown)["data"]["source"].template get<std::string>().starts_with("file:")) << shown.out;
        // a loose file under platforms/ is refused where modes exist, and said so
        auto removed = platform.run({"platforms", "remove", "corp", "--yes", "--json"}, dir);
        expect(fatal(e2e::succeeded(removed))) << show(removed);
        expect(eq(fs::exists(installed), false));
        auto r3 = platform.run({"release", "list", "-R", "o/r", "--platform", "corp", "--json"}, dir, {{"GITANY_TOKEN_CORP", token}});
        expect(fatal(e2e::exited(r3, 2))) << show(r3);
    };

    "platforms validate names what the grammar and the trust model refuse (exit 2); the token stays off a host the file does not allow"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("platform-validate");
        const auto good = dir / "good.toml";
        write_text(good, corp_file(platform.base + "/api/v5", "127.0.0.1"));
        auto ok = platform.run({"platforms", "validate", "good.toml", "--json"}, dir); // relative: spelled alike under every path grammar
        expect(fatal(e2e::succeeded(ok))) << show(ok);
        expect(eq(document(ok)["data"]["id"], "corp"));
        expect(eq(document(ok)["data"]["problems"].size(), std::size_t{0}));
        std::string text = corp_file(platform.base + "/api/v5", "127.0.0.1");
        text.replace(text.find("api_base = \"https://"), sizeof("api_base = \"https://") - 1, "api_base = \"http://");
        text.replace(text.find("hosts = [\"127.0.0.1\"]"), sizeof("hosts = [\"127.0.0.1\"]") - 1, "hosts = [\"*\"]");
        const auto bad = dir / "bad.toml";
        write_text(bad, text);
        auto refused = platform.run({"platforms", "validate", "bad.toml", "--json"}, dir);
        expect(fatal(e2e::exited(refused, 2))) << show(refused);
        expect(eq(document(refused)["data"]["problems"].size(), std::size_t{2})) << refused.out;
        expect(mentions(refused, "is not https"));
        expect(mentions(refused, "wildcard"));
        // a built-in's id cannot be a file's
        std::string clash = corp_file(platform.base + "/api/v5", "127.0.0.1");
        clash.replace(clash.find("id = \"corp\""), sizeof("id = \"corp\"") - 1, "id = \"github\"");
        const auto clashing = dir / "clash.toml";
        write_text(clashing, clash);
        auto c = platform.run({"platforms", "validate", "clash.toml", "--json"}, dir);
        expect(fatal(e2e::exited(c, 2))) << show(c);
        expect(mentions(c, "already a platform"));
        // a file whose api_base is not on its own hosts is refused as a file (second
        // a coherent one keeps the token off a host the file does not
        // name — the account's host
        const auto elsewhere = dir / "elsewhere.toml";
        write_text(elsewhere, corp_file(platform.base + "/api/v5", "gitea.example.com"));
        const auto before = platform.requests().size();
        auto incoherent = platform.run({"--platform-file", "elsewhere.toml", "release", "list", "-R", "o/r", "--platform", "corp", "--json"}, dir, {{"GITANY_TOKEN_CORP", token}});
        expect(fatal(e2e::exited(incoherent, 2))) << show(incoherent);
        expect(mentions(incoherent, "is not one of hosts")) << show(incoherent);
        const auto coherent = dir / "coherent.toml";
        write_text(coherent, corp_file(platform.base + "/api/v5", "127.0.0.1"));
        auto r = platform.run({"--platform-file", "coherent.toml", "release", "list", "-R", "o/r", "--platform", "corp", "--json"}, dir,
                              {{"GITANY_TOKEN_CORP", token}, {"GITANY_HOST_CORP", "https://gitea.example.com"}});
        expect(fatal(e2e::exited(r, 3))) << show(r);
        expect(eq(document(r)["error"]["kind"], "auth"));
        expect(mentions(r, "gitea.example.com"));
        expect(eq(went_after(platform.requests(), before, "/api/v5/repos/o/r/releases"), false)) << "refused before any request";
    };

    // (design §3.1): search — one shape across kinds, the kind stamped; a
    // kind the platform does not serve refuses with the platform's reason.
    "search answers one shape, stamped with its kind; a missing kind says why"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.work;
        auto repos = platform.github({"search", "repo", "my-tool", "--json"}, dir);
        expect(fatal(e2e::succeeded(repos))) << show(repos);
        const auto rj = document(repos);
        expect(fatal(is_envelope(rj)));
        expect(eq(rj["data"].size(), std::size_t{1}));
        expect(eq(rj["data"][0]["kind"], "repo"));
        expect(eq(rj["data"][0]["repo"], "acme/my-tool"));
        expect(eq(rj["data"][0]["url"], platform.base + "/acme/my-tool"));
        expect(eq(rj["data"][0]["updated_at"], "2026-02-03T04:05:06Z")) << repos.out;
        const auto asked = platform.requests().back();
        expect(eq(asked["path"].get<std::string>().find("/api/v3/search/repositories?") != std::string::npos, true))
            << asked["path"].dump();

        auto prs = platform.github({"search", "pr", "rebase", "--json"}, dir);
        expect(fatal(e2e::succeeded(prs))) << show(prs);
        expect(eq(document(prs)["data"][0]["kind"], "pr"));
        expect(eq(document(prs)["data"][0]["id"], "17"));
        // github's is:pr operator rode along in q
        const auto q = platform.requests().back()["path"].get<std::string>();
        expect(eq(q.find("is%3Apr") != std::string::npos || q.find("+is:pr") != std::string::npos || q.find("is:pr") != std::string::npos, true))
            << q;

        auto code = platform.github({"search", "code", "tool", "--json"}, dir);
        expect(fatal(e2e::succeeded(code))) << show(code);
        const auto cj = document(code);
        expect(eq(cj["data"][0]["kind"], "code"));
        expect(eq(cj["data"][0]["repo"], "acme/my-tool")) << code.out << " — the owner/repository, from the web url";
        expect(eq(cj["data"][0]["path"], "src/tool.cpp"));

        auto issues = platform.gitlab({"search", "issue", "bug", "--json"}, dir);
        expect(fatal(e2e::succeeded(issues))) << show(issues);
        const auto ij = document(issues);
        expect(eq(ij["data"][0]["kind"], "issue"));
        expect(eq(ij["data"][0]["repo"], "o/r")) << issues.out << " — the web url's owner/repository";

        // a kind the platform does not serve refuses with the platform's own
        // reason — gitlab shapes no code hit (gitee's refusal waits behind its
        // unverified header auth, the unit suite covers it as a fact)
        auto gitlab_code = platform.gitlab({"search", "code", "x", "--json"}, dir);
        expect(fatal(e2e::exited(gitlab_code, 2))) << show(gitlab_code);
        expect(eq(document(gitlab_code)["error"]["kind"], "unsupported"));
        expect(mentions(gitlab_code, "name their project by id"));

        // gitcode, probed with a credential: both searches answer a bare array; code is no
        // route, and the issues feed states nothing that tells a pull request from an issue
        auto gc_repo = platform.gitcode({"search", "repo", "x", "--json"}, dir);
        expect(fatal(e2e::succeeded(gc_repo))) << show(gc_repo);
        expect(eq(document(gc_repo)["data"][0]["kind"], "repo"));
        expect(eq(document(gc_repo)["data"][0]["url"], platform.base + "/acme/my-tool")) << gc_repo.out;
        auto gc_code = platform.gitcode({"search", "code", "x", "--json"}, dir);
        expect(fatal(e2e::exited(gc_code, 2))) << show(gc_code);
        expect(mentions(gc_code, "no code search endpoint"));
        auto gc_pr = platform.gitcode({"search", "pr", "x", "--json"}, dir);
        expect(fatal(e2e::exited(gc_pr, 2))) << show(gc_pr);
        expect(mentions(gc_pr, "tells a pull request from an issue"));
    };

    // (design §3.1): CI executions — one shape across platforms, the status
    // folded from each platform's words; the log is raw bytes, no envelope, and
    // the authed hop never follows the platform's redirect with the credential.
    "run answers one shape across platforms; logs are raw bytes without the envelope"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.work;
        auto list = platform.github({"run", "list", "-R", "o/r", "--json", "--limit", "1"}, dir);
        expect(fatal(e2e::succeeded(list))) << show(list);
        const auto lj = document(list);
        expect(fatal(is_envelope(lj)));
        expect(eq(lj["data"].size(), std::size_t{1})) << list.out << " — --limit trims";
        expect(eq(lj["data"][0]["id"], "4242"));
        expect(eq(lj["data"][0]["status"], "done"));
        expect(eq(lj["data"][0]["conclusion"], "success"));
        expect(eq(lj["data"][0]["branch"], "main"));
        expect(eq(lj["data"][0]["created_at"], "2026-02-03T04:05:06Z"));
        expect(eq(lj["data"][0]["duration_s"], 160)) << "github states no duration: it is read from the start and the last update";

        auto view = platform.github({"run", "view", "4242", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(view))) << show(view);
        expect(eq(document(view)["data"]["id"], "4242"));

        auto logs = platform.github({"run", "logs", "4242", "-R", "o/r"}, dir);
        expect(fatal(e2e::succeeded(logs))) << show(logs);
        expect(logs.out.starts_with("log line one\nlog line two\n")) << logs.out << " — raw bytes, no envelope";
        // a log is exactly where a credential gets echoed back: the bytes still
        // cross the sanitizer boundary
        expect(mentions(logs, "<redacted>")) << logs.out;
        expect(eq(mentions(logs, token), false));
        // the signed hop the platform redirected to saw no credential
        for (const auto& q : platform.requests())
            if (q["path"].get<std::string>().starts_with("/log/"))
                expect(eq(q["authorization"].is_null(), true)) << q.dump();

        auto artifacts = platform.github({"run", "artifacts", "4242", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(artifacts))) << show(artifacts);
        expect(eq(document(artifacts)["data"][0]["name"], "dist"));
        expect(eq(document(artifacts)["data"][0]["size"], static_cast<long long>(payload.size())));
        expect(eq(document(artifacts)["data"][0]["id"], "7"));
        expect(eq(document(artifacts)["data"][0]["digest"], gitany::sha256::hash(payload).hex())) << "sha256: stripped, lowercase";
        expect(eq(document(artifacts)["data"][1]["expired"], true));

        auto cancel = platform.github({"run", "cancel", "4242", "-R", "o/r", "--yes", "--json"}, dir);
        expect(fatal(e2e::succeeded(cancel))) << show(cancel);

        auto start = platform.github({"workflow", "start", "release.yml", "--ref", "main", "-R", "o/r", "--yes", "--json"}, dir);
        expect(fatal(e2e::succeeded(start))) << show(start);

        // gitlab: one status word carries the state and the outcome
        auto gl = platform.gitlab({"run", "list", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(gl))) << show(gl);
        const auto gj = document(gl);
        expect(eq(gj["data"][0]["status"], "done"));
        expect(eq(gj["data"][0]["conclusion"], "failure"));
        expect(eq(gj["data"][0]["duration_s"], 123.5));
        expect(eq(gj["data"][0]["branch"], "main"));
        auto gl_logs = platform.gitlab({"run", "logs", "9", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::exited(gl_logs, 2))) << show(gl_logs);
        expect(mentions(gl_logs, "a pipeline has no log of its own"));

        // gitcode (measured with a credential, 2026-12-03): its actions API lives
        // under /api/v8, and one capital word carries the phase and the outcome
        auto gc = document(platform.gitcode({"run", "list", "-R", "o/r", "--json"}, dir));
        expect(fatal(gc["ok"] == true)) << gc.dump();
        expect(eq(gc["data"][0]["status"], "done"));
        expect(eq(gc["data"][0]["conclusion"], "failure"));
        expect(eq(gc["data"][1]["status"], "running"));
        expect(eq(gc["data"][1]["conclusion"], "none"));
    };

    "a run's jobs, the list's filters, a retry of the jobs that did not pass, and a commit's checks: each platform's measured routes"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("runs");
        const auto sent_after = [&](std::size_t before, const std::string& exact) { // a string: json == string_view is ambiguous under MSVC's STL
            const auto all = platform.requests();
            for (std::size_t i = before; i < all.size(); ++i)
                if (all[i]["path"].get_ref<const std::string&>() == exact) return true;
            return false;
        };

        // github: the list narrows by branch and head sha, and by the workflow's own route
        expect(eq(document(platform.github({"run", "list", "-R", "o/r", "--json"}, dir))["data"].size(), std::size_t{2}));
        auto dev = document(platform.github({"run", "list", "--branch", "dev", "--sha", std::string(40, 'c'), "-R", "o/r", "--json"}, dir));
        expect(fatal(dev["ok"] == true)) << dev.dump();
        expect(eq(dev["data"].size(), std::size_t{1})) << dev.dump();
        expect(eq(dev["data"][0]["id"], "4241"));
        auto wf = document(platform.github({"run", "list", "--workflow", "ci.yml", "--branch", "main", "-R", "o/r", "--json"}, dir));
        expect(eq(wf["data"].size(), std::size_t{1}));
        expect(eq(wf["data"][0]["id"], "4242"));
        expect(sent_after(0, "/api/v3/repos/o/r/actions/workflows/ci.yml/runs?per_page=30&page=1&branch=main")) << "the workflow's own route";
        expect(sent_after(0, "/api/v3/repos/o/r/actions/runs?per_page=30&page=1&branch=dev&head_sha=" + std::string(40, 'c')));

        // one run with its jobs, the jobs on their own, and the table a person reads
        auto view = document(platform.github({"run", "view", "4242", "-R", "o/r", "--json"}, dir));
        expect(fatal(view["ok"] == true)) << view.dump();
        expect(eq(view["data"]["jobs"].size(), std::size_t{3}));
        expect(eq(view["data"]["jobs"][0]["name"], "build"));
        expect(eq(view["data"]["jobs"][0]["status"], "done"));
        expect(eq(view["data"]["jobs"][0]["conclusion"], "failure"));
        expect(eq(view["data"]["jobs"][0]["completed_at"], "2026-02-03T04:07:06Z"));
        expect(eq(view["data"]["jobs"][2]["status"], "running"));
        expect(eq(view["data"]["jobs"][2]["conclusion"], "none"));
        expect(eq(document(platform.github({"run", "jobs", "4242", "-R", "o/r", "--json"}, dir))["data"].size(), std::size_t{3}));
        auto human = platform.github({"run", "view", "4242", "-R", "o/r"}, dir);
        expect(mentions(human, "build")) << human.out;
        expect(mentions(human, "in_progress") == false) << "the table speaks gitany's words";

        // github: the jobs that did not pass are one request — rehearsed, then sent
        auto before  = platform.requests().size();
        auto planned = document(platform.github({"run", "retry", "4242", "--failed", "-R", "o/r", "--dry-run", "--json"}, dir));
        expect(fatal(planned["ok"] == true)) << planned.dump();
        expect(eq(planned["data"].size(), std::size_t{1}));
        expect(eq(planned["data"][0]["url"], platform.base + "/api/v3/repos/o/r/actions/runs/4242/rerun-failed-jobs"));
        expect(eq(platform.requests().size(), before)) << "a rehearsal sends nothing";
        auto failed = document(platform.github({"run", "retry", "4242", "--failed", "-R", "o/r", "--json"}, dir));
        expect(fatal(failed["ok"] == true)) << failed.dump();
        expect(eq(failed["data"]["action"], "retried"));
        expect(eq(failed["data"]["jobs"], 1)) << "build did not pass; test did; lint still runs";
        expect(sent_after(before, "/api/v3/repos/o/r/actions/runs/4242/rerun-failed-jobs"));
        expect(sent_after(before, "/api/v3/repos/o/r/actions/runs/4242/rerun") == false) << "the whole run is not retried";

        // github: a commit's checks — the check runs, then the statuses
        before            = platform.requests().size();
        auto checks       = platform.github({"commit", "checks", std::string(40, 'b'), "-R", "o/r", "--json"}, dir);
        const auto checks_j = document(checks);
        expect(fatal(checks_j["ok"] == true)) << checks_j.dump();
        expect(eq(checks_j["data"].size(), std::size_t{3}));
        expect(eq(checks_j["data"][0]["name"], "mcpp"));
        expect(eq(checks_j["data"][0]["conclusion"], "success"));
        expect(eq(checks_j["data"][1]["conclusion"], "skipped"));
        expect(eq(checks_j["data"][2]["name"], "ci/legacy")) << "a status is named by its context";
        expect(eq(checks_j["data"][2]["status"], "done"));
        expect(eq(checks_j["data"][2]["conclusion"], "failure"));
        expect(eq(checks_j["data"][2]["url"], platform.base + "/legacy/1"));
        expect(sent_after(before, "/api/v3/repos/o/r/commits/" + std::string(40, 'b') + "/check-runs?per_page=30&page=1&check_suite_latest=true"));
        expect(sent_after(before, "/api/v3/repos/o/r/commits/" + std::string(40, 'b') + "/status"));

        // gitlab: `ref` and `sha` narrow the pipelines; a workflow is not an entity there
        expect(eq(document(platform.gitlab({"run", "list", "--branch", "main", "--sha", "beef", "-R", "o/r", "--json"}, dir))["data"].size(), std::size_t{1}));
        expect(eq(document(platform.gitlab({"run", "list", "--branch", "dev", "-R", "o/r", "--json"}, dir))["data"].size(), std::size_t{0}));
        auto no_wf = platform.gitlab({"run", "list", "--workflow", "ci", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::exited(no_wf, 2))) << show(no_wf);
        expect(mentions(no_wf, "gitlab carries no --workflow for run.list"));
        auto gl_view = document(platform.gitlab({"run", "view", "9", "-R", "o/r", "--json"}, dir));
        expect(fatal(gl_view["ok"] == true)) << gl_view.dump();
        expect(eq(gl_view["data"]["jobs"].size(), std::size_t{4}));
        expect(eq(gl_view["data"]["jobs"][0]["conclusion"], "failure"));
        expect(eq(gl_view["data"]["jobs"][3]["conclusion"], "skipped"));
        expect(eq(gl_view["data"]["jobs"][3]["status"], "done"));
        // gitlab: the jobs that did not pass go one by one; a skipped, a running and a passed job are left alone
        before         = platform.requests().size();
        auto gl_plan   = document(platform.gitlab({"run", "retry", "9", "--failed", "-R", "o/r", "--dry-run", "--json"}, dir));
        expect(eq(gl_plan["data"].size(), std::size_t{2})) << gl_plan.dump();
        expect(eq(gl_plan["data"][1]["url"], platform.base + "/api/v4/projects/o%2Fr/jobs/%3Cthe%20id%20of%20each%20job%20that%20did%20not%20pass%3E/retry"));
        expect(eq(platform.requests().size(), before));
        auto gl_failed = document(platform.gitlab({"run", "retry", "9", "--failed", "-R", "o/r", "--json"}, dir));
        expect(fatal(gl_failed["ok"] == true)) << gl_failed.dump();
        expect(eq(gl_failed["data"]["jobs"], 1));
        expect(sent_after(before, "/api/v4/projects/o%2Fr/pipelines/9/jobs?per_page=100&page=1"));
        expect(sent_after(before, "/api/v4/projects/o%2Fr/jobs/21/retry"));
        expect(sent_after(before, "/api/v4/projects/o%2Fr/jobs/22/retry") == false);
        expect(sent_after(before, "/api/v4/projects/o%2Fr/jobs/23/retry") == false);
        expect(sent_after(before, "/api/v4/projects/o%2Fr/jobs/24/retry") == false);
        expect(sent_after(before, "/api/v4/projects/o%2Fr/pipelines/9/retry") == false) << "the whole pipeline is not retried";

        // gitcode: the v8 routes; `workflow_name` and `branch` narrow the list, and head_sha is no filter there
        expect(eq(document(platform.gitcode({"run", "list", "-R", "o/r", "--json"}, dir))["data"].size(), std::size_t{2}));
        expect(eq(document(platform.gitcode({"run", "list", "--branch", "main", "--workflow", "CI", "-R", "o/r", "--json"}, dir))["data"].size(), std::size_t{2}));
        expect(eq(document(platform.gitcode({"run", "list", "--branch", "dev", "-R", "o/r", "--json"}, dir))["data"].size(), std::size_t{0}));
        auto gc_sha = platform.gitcode({"run", "list", "--sha", "abc", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::exited(gc_sha, 2))) << show(gc_sha);
        expect(mentions(gc_sha, "gitcode carries no --sha for run.list"));
        auto gc_view = document(platform.gitcode({"run", "view", "run1", "-R", "o/r", "--json"}, dir));
        expect(fatal(gc_view["ok"] == true)) << gc_view.dump();
        expect(eq(gc_view["data"]["jobs"].size(), std::size_t{2}));
        expect(eq(gc_view["data"]["jobs"][0]["conclusion"], "failure"));
        expect(eq(gc_view["data"]["jobs"][0]["started_at"], "2026-02-03T12:57:36Z"));
        expect(eq(gc_view["data"]["jobs"][1]["conclusion"], "success"));
        expect(eq(gc_view["data"]["jobs"][1]["status"], "done"));
        before         = platform.requests().size();
        auto gc_failed = platform.gitcode({"run", "retry", "run1", "--failed", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(gc_failed))) << show(gc_failed);
        expect(eq(document(gc_failed)["data"]["jobs"], 1));
        expect(sent_after(before, "/api/v8/repos/o/r/actions/runs/run1/retry"));
        expect(sent_after(before, "/api/v8/repos/o/r/actions/runs/run1/rerun") == false);
        for (std::size_t i = before; i < platform.requests().size(); ++i)
            if (platform.requests()[i]["path"] == "/api/v8/repos/o/r/actions/runs/run1/retry")
                expect(eq(platform.requests()[i]["json"]["job_run_ids"], nlohmann::json::array({"job1"})));
        // gitcode publishes no commit-check route (probed: 404 Route Not Found)
        auto gc_checks = platform.gitcode({"commit", "checks", "abc", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::exited(gc_checks, 2))) << show(gc_checks);
        expect(mentions(gc_checks, "publishes no check-run route"));
    };

    "member: a repository's people say where each role comes from; a write reads first, sends nothing it need not, and changes a pending invitation in place (gitany#33)"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir  = platform.dir("member-repo");
        const auto sent = [&](std::size_t from, std::string_view method) {
            std::vector<nlohmann::json> out;
            const auto log = platform.requests();
            for (std::size_t i = from; i < log.size(); ++i)
                if (log[i].value("method", std::string{}) == method) out.push_back(log[i]); // a string: json == string_view is ambiguous under MSVC's library
            return out;
        };
        // the list: each role in gitany's words, with where it comes from
        auto list = platform.github({"member", "list", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(list))) << show(list);
        std::map<std::string, std::string, std::less<>> role, source;
        for (const auto& m : document(list)["data"]) {
            role[m["login"].get<std::string>()]   = m["role"].get<std::string>();
            source[m["login"].get<std::string>()] = m["source"].get<std::string>();
        }
        expect(eq(role["ada"], "admin") && eq(source["ada"], "org")) << "an owner's role is the organization's: " << list.out;
        expect(eq(role["bob"], "write") && eq(source["bob"], "team:core")) << "a team that grants the role: " << list.out;
        expect(eq(role["cy"], "write") && eq(source["cy"], "team:core")) << list.out;
        expect(eq(role["dee"], "triage") && eq(source["dee"], "direct")) << list.out;
        // the same role: unchanged, and nothing is written
        auto from = platform.requests().size();
        auto same = platform.github({"member", "add", "dee", "--role", "triage", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(same))) << show(same);
        expect(eq(document(same)["data"]["action"], "unchanged")) << same.out;
        expect(eq(sent(from, "PUT").size(), std::size_t{0})) << "a write that changes nothing is not sent";
        // another role, with --on-exists fail: a conflict (8), nothing written
        from = platform.requests().size();
        auto fail = platform.github({"member", "add", "dee", "--role", "write", "--on-exists", "fail", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::exited(fail, 8))) << show(fail);
        expect(eq(sent(from, "PUT").size(), std::size_t{0}));
        // a person without access: invited, with the platform's word for the role
        from = platform.requests().size();
        auto invite = platform.github({"member", "add", "erin", "--role", "write", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(invite))) << show(invite);
        expect(eq(document(invite)["data"]["action"], "invited")) << invite.out;
        expect(eq(document(invite)["data"]["state"], "pending")) << invite.out;
        const auto puts = sent(from, "PUT");
        expect(fatal(eq(puts.size(), std::size_t{1}))) << invite.out;
        expect(eq(puts[0]["json"]["permission"], "push")) << "write is github's push: " << puts[0].dump();
        // the pending invitation's role changes in place: its PATCH, never a second invitation
        from = platform.requests().size();
        auto change = platform.github({"member", "add", "erin", "--role", "maintain", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(change))) << show(change);
        expect(eq(document(change)["data"]["action"], "updated")) << change.out;
        expect(eq(sent(from, "PUT").size(), std::size_t{0})) << change.out;
        const auto patches = sent(from, "PATCH");
        expect(fatal(eq(patches.size(), std::size_t{1}))) << change.out;
        expect(eq(patches[0]["json"]["permissions"], "maintain")) << patches[0].dump();
        // not a member until the invitation is answered: 7, naming it
        auto get = platform.github({"member", "get", "erin", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::exited(get, 7))) << show(get);
        expect(mentions(get, "an invitation to erin is pending")) << show(get);
        // a role through a team: inherited, nothing removed, and where to remove it
        from = platform.requests().size();
        auto inherited = platform.github({"member", "remove", "bob", "-R", "o/r", "--yes", "--json"}, dir);
        expect(fatal(e2e::succeeded(inherited))) << show(inherited);
        expect(eq(document(inherited)["data"]["action"], "inherited")) << inherited.out;
        expect(eq(sent(from, "DELETE").size(), std::size_t{0})) << inherited.out;
        expect(mentions(inherited, "--team o/core")) << show(inherited);
        // a direct grant: removed; once more: absent (the platform answers 204 either way)
        auto removed = platform.github({"member", "remove", "dee", "-R", "o/r", "--yes", "--json"}, dir);
        expect(fatal(e2e::succeeded(removed))) << show(removed);
        expect(eq(document(removed)["data"]["action"], "removed")) << removed.out;
        auto absent = platform.github({"member", "remove", "dee", "-R", "o/r", "--yes", "--json"}, dir);
        expect(fatal(e2e::succeeded(absent))) << show(absent);
        expect(eq(document(absent)["data"]["action"], "absent")) << absent.out;
        // the invitation: listed with its role, cancelled by its id
        auto invitations = platform.github({"member", "invitations", "-R", "o/r", "--json"}, dir);
        expect(fatal(e2e::succeeded(invitations))) << show(invitations);
        std::string id;
        for (const auto& i : document(invitations)["data"])
            if (i["login"] == "erin") {
                expect(eq(i["role"], "maintain")) << invitations.out;
                id = i["id"].get<std::string>();
            }
        expect(fatal(!id.empty())) << invitations.out;
        auto cancel = platform.github({"member", "cancel-invitation", id, "-R", "o/r", "--yes", "--json"}, dir);
        expect(fatal(e2e::succeeded(cancel))) << show(cancel);
        expect(eq(document(cancel)["data"]["action"], "cancelled")) << cancel.out;
    };

    "member: an organization's owners are read apart; a team's add of someone outside invites them; an organization's write without admin:org is the platform's refusal (gitany#33)"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("member-org");
        auto org = platform.github({"member", "list", "--org", "o", "--json"}, dir);
        expect(fatal(e2e::succeeded(org))) << show(org);
        std::map<std::string, std::string, std::less<>> role;
        for (const auto& m : document(org)["data"]) role[m["login"].get<std::string>()] = m["role"].get<std::string>();
        expect(eq(role["ada"], "owner") && eq(role["bob"], "member")) << org.out;
        auto team = platform.github({"member", "list", "--team", "o/core", "--json"}, dir);
        expect(fatal(e2e::succeeded(team))) << show(team);
        role.clear();
        for (const auto& m : document(team)["data"]) role[m["login"].get<std::string>()] = m["role"].get<std::string>();
        expect(eq(role["cy"], "maintainer") && eq(role["bob"], "member")) << team.out;
        // someone outside the organization added to a team: invited, pending until they answer
        auto fay = platform.github({"member", "add", "fay", "--role", "member", "--team", "o/core", "--json"}, dir);
        expect(fatal(e2e::succeeded(fay))) << show(fay);
        expect(eq(document(fay)["data"]["action"], "invited")) << fay.out;
        expect(eq(document(fay)["data"]["state"], "pending")) << fay.out;
        // removed while pending: the team's membership goes, the organization's invitation stays (said)
        auto gone = platform.github({"member", "remove", "fay", "--team", "o/core", "--yes", "--json"}, dir);
        expect(fatal(e2e::succeeded(gone))) << show(gone);
        expect(eq(document(gone)["data"]["action"], "uninvited")) << gone.out;
        expect(mentions(gone, "the organization's invitation to fay stays")) << show(gone);
        // an organization's write needs admin:org: without it, the platform's refusal (5)
        auto refused = platform.github({"member", "add", "gus", "--role", "owner", "--org", "o", "--json"}, dir);
        expect(fatal(e2e::exited(refused, 5))) << show(refused);
        // with it: owner is github's admin, and a person outside is invited
        const auto from  = platform.requests().size();
        auto       owner = platform.github({"member", "add", "gus", "--role", "owner", "--org", "o", "--json"}, dir,
                                           {{"GITANY_TOKEN_GITHUB", "ADMIN" + std::string(27, 'A')}});
        expect(fatal(e2e::succeeded(owner))) << show(owner);
        expect(eq(document(owner)["data"]["action"], "invited")) << owner.out;
        nlohmann::json put;
        for (const auto& q : platform.requests())
            if (q["method"] == "PUT" && q["path"].get<std::string>().ends_with("/orgs/o/memberships/gus")) put = q;
        expect(fatal(put.contains("json"))) << "the write was logged after request " << from;
        expect(eq(put["json"]["role"], "admin")) << "owner is github's admin: " << put.dump();
    };

    "every verb with an op rehearses without a request, and every option it declares either changes the plan or is refused by name (table-driven over the catalog)"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto dir = platform.dir("catalog");
        write_text(dir / "notes.md", "notes from a file");
        {
            std::ofstream f(dir / "a.tar.gz", std::ios::binary);
            f << "the asset's bytes";
        }
        write_text(dir / "manifest.jsonl", std::string(R"({"file":"a.tar.gz","sha256":"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"})") + '\n');
        const auto tree = platform.run({"schema", "--json"}, dir);
        expect(fatal(e2e::succeeded(tree))) << show(tree);
        const auto schema = document(tree);
        expect(fatal(schema.contains("data") && schema["data"].contains("verbs") && schema["data"].contains("tree"))) << tree.out.substr(0, 200);
        const auto& verbs = schema["data"]["verbs"];
        // the error's kind, or nothing when the answer is not an envelope
        const auto kind = [](const nlohmann::json& d) -> std::string {
            const auto e = d.find("error");
            if (e == d.end() || !e->is_object()) return {};
            const auto k = e->find("kind");
            return k != e->end() && k->is_string() ? k->get<std::string>() : std::string{};
        };
        // a member of an envelope, or null where the answer carries none
        const auto member = [](const nlohmann::json& d, std::string_view key) {
            const auto it = d.find(key);
            return it != d.end() ? *it : nlohmann::json();
        };
        // the options that never shape a request: what a create does when the object exists;
        // --expect-head, --admin and --wait-mergeable are read by the merge's own flow (the pull request
        // first): they change what is sent, not the request's fields — their own cases state how
        static const std::set<std::string, std::less<>> control{"on-exists", "expect-head", "admin", "wait-mergeable"};
        // a value for each argument and option, by name
        const auto sample = [](std::string_view name) -> std::string {
            if (name == "tag") return "v9";
            if (name == "name") return "guard-name";
            if (name == "number") return "7";
            if (name == "file") return "a.tar.gz";
            if (name == "sha") return std::string(40, 'b');
            if (name == "query") return "gitany";
            if (name == "title") return "Guard Title";
            if (name == "body") return "the guard's notes";
            if (name == "body-file") return "notes.md";
            if (name == "draft" || name == "prerelease" || name == "latest") return "true";
            if (name == "method") return "squash"; // a word of the option's set: planned where served, refused by name where not
            if (name == "visibility") return "private";
            if (name == "description") return "a guard";
            if (name == "color") return "DD4B39";
            if (name == "labels") return "a,b";
            if (name == "ref") return "main";
            if (name == "org") return "guard-org";
            if (name == "team") return "guard-org/core"; // org/slug
            if (name == "state") return "closed";
            if (name == "head") return "dev";
            if (name == "base") return "main";
            if (name == "manifest") return "manifest.jsonl";
            if (name == "out") return "out.bin";
            if (name == "limit") return "7";
            if (name == "page") return "2";
            if (name == "max-pages") return "3";
            return "x";
        };
        std::vector<std::string> rehearsed, checked;
        for (const auto& noun : schema["data"]["tree"]["subcommands"]) {
            for (const auto& verb : noun["subcommands"]) {
                const auto name = std::format("{}.{}", noun["name"].get<std::string>(), verb["name"].get<std::string>());
                // every verb with an op of its own: a write rehearses under --dry-run, a read goes to the fake
                if (!verbs.contains(name) || verbs[name]["op"] == "none") continue;
                const bool write = verbs[name]["dry_run"].get<bool>();
                if (verb["name"] == "set-default") continue; // no request, a git config key: its rehearsal is e2e/cli's
                // what the verb runs with: every required argument and option, a sample value each
                std::vector<std::string> argv{noun["name"].get<std::string>(), verb["name"].get<std::string>()};
                for (const auto& a : verb["args"])
                    if (a["required"].get<bool>()) argv.push_back(sample(a["name"].get<std::string>()));
                if (verbs[name]["needs_repo"].get<bool>()) argv.insert(argv.end(), {"-R", "o/r"});
                // the options a request cannot do without
                const auto required = verbs[name]["required_options"].get<std::vector<std::string>>();
                for (const auto& oname : required) argv.insert(argv.end(), {"--" + oname, sample(oname)});
                for (const std::string_view id : {"gitcode", "github", "gitlab", "gitee"}) {
                    const auto run = [&](std::initializer_list<std::string> extra) {
                        auto a = argv;
                        a.insert(a.end(), {"--platform", std::string(id), "--json"});
                        if (write) a.push_back("--dry-run"); // a read goes to the fake: its log carries the request, query included
                        a.insert(a.end(), extra.begin(), extra.end());
                        // every platform answers from the fake: a rehearsal that reached a real host would be
                        // a request this test could not see
                        return platform.run(a, dir, {{"GITANY_HOST_GITHUB", platform.base},
                                                     {"GITANY_HOST_GITLAB", platform.base},
                                                     {"GITANY_HOST_GITEE", platform.base},
                                                     {"GITANY_HOST_GITCODE", platform.base},
                                                     {"GITANY_TOKEN_GITHUB", token},
                                                     {"GITANY_TOKEN_GITLAB", token},
                                                     {"GITANY_TOKEN_GITEE", token},
                                                     {"GITANY_TOKEN_GITCODE", token}}); // gitcode too: through an account, never the no-account path
                    };
                    const auto before   = platform.requests().size();
                    // the first request of the run that started at `start`: the user's own, before any
                    // page the platform's answer names
                    const auto first_path = [&](std::size_t start) {
                        const auto log = platform.requests();
                        return log.size() > start ? log[start]["path"].get<std::string>() : std::string{};
                    };
                    const auto bare      = run({});
                    const auto bare_doc  = document(bare);
                    const auto bare_kind = kind(bare_doc);
                    expect(fatal(e2e::succeeded(bare) || !bare_kind.empty())) << show(bare) << name << " on " << id << " answers neither an envelope nor success";
                    if (bare_kind == "unsupported") continue; // the platform says so (design §4.3)
                    if (bare_kind == "config" || bare_kind == "auth") continue; // nothing the fake can stand for: an unprobed platform, an account it is not
                    const auto bare_path = first_path(before);
                    if (!write && bare_path.empty()) continue; // a read that reached no platform here has nothing to compare
                    rehearsed.push_back(std::format("{}@{}", name, id));
                    expect(bare_kind.empty() || bare_kind == "usage" || (!write && bare_kind == "not_found")) << show(bare) << name << " on " << id;
                    // a write's rehearsal sent nothing — not a lookup, not a probe
                    if (write) expect(eq(platform.requests().size(), before)) << std::format("{} on {} sent a request under --dry-run", name, id);
                    for (const auto& o : verb["options"]) {
                        const auto oname = o["name"].get<std::string>();
                        if (oname == "help" || control.contains(oname) || std::ranges::find(required, oname) != required.end()) continue;
                        // a page-param list reads the platform's maximum page and trims locally (design §4.2):
                        // --limit changes the answer, never the request; and a list the platform pages by
                        // nothing (gitee's labels: the operation states no page parameters) is read whole
                        // and trimmed locally too — --limit and --page never reach that request
                        if (!write && oname == "limit" && bare_path.find("per_page=100") != std::string::npos) continue;
                        if (!write && (oname == "limit" || oname == "page") && bare_path.find("per_page=") == std::string::npos) continue;
                        checked.push_back(std::format("{}:{}@{}", name, oname, id));
                        const auto start    = platform.requests().size();
                        const auto with     = o.contains("takes_value") ? run({"--" + oname, sample(oname)}) : run({"--" + oname});
                        const auto with_doc = document(with);
                        const auto with_kind = kind(with_doc);
                        if (write) {
                            if (e2e::succeeded(with)) {
                                // the option changed the plan (or was what the verb needed to plan at all)
                                expect(fatal(is_envelope(with_doc))) << show(with);
                                expect(member(with_doc, "data") != member(bare_doc, "data")) << std::format("{} --{} on {} changed nothing in the plan", name, oname, id)
                                    << "\nwithout: " << bare.out << "\nwith: " << with.out;
                            } else {
                                // or the command refuses it, by name: the platform's request has no such field
                                expect(fatal(mentions(with, "carries no --" + oname + " for " + name))) << show(with) << std::format("{} --{} on {}", name, oname, id);
                            }
                        } else {
                            // a read: the option reaches the platform as a different request (the rehearsal's
                            // document cuts a URL at its query, so the request itself is compared), or is refused by name
                            const auto with_path = first_path(start);
                            expect(fatal(with_path != bare_path || with_kind == "usage"))
                                << std::format("{} --{} on {} changed nothing in the request", name, oname, id) << "\nbare: " << bare_path << "\nwith: " << with_path << "\n" << with.out;
                            if (with_kind == "usage" && with_path == bare_path)
                                expect(fatal(mentions(with, "carries no --" + oname + " for " + name) || bare_kind == "usage")) << show(with) << std::format("{} --{} on {}", name, oname, id);
                        }
                    }
                }
            }
        }
        expect(rehearsed.size() >= 40) << rehearsed.size() << " verb and platform pairs rehearsed";
        expect(checked.size() >= 40) << checked.size() << " options checked";
    };
    "the scripted profile holds: every scenario of docs/profile.md answers its exit code and carries the fields a script reads"_test = [&] {
        if (platform.base.empty()) skip(platform.why_not());
        const auto rows = scenarios(docs_dir() / "profile.md");
        expect(fatal(rows.size() >= 20)) << rows.size() << " scenarios read from docs/profile.md";
        expect(eq(scenarios(docs_dir() / "profile.zh-CN.md") == rows, true)) << "the two languages state one table";
        const auto dir = platform.dir("profile");
        const auto digest = gitany::sha256::hash(payload).hex();
        write_text(dir / "a.tar.gz", payload);
        write_text(dir / "b.tar.gz", "other bytes\n");
        write_text(dir / "pointer.json", "{\"index\":\"v1\"}\n");
        write_text(dir / "manifest.json", std::format(R"({{"file":"a.tar.gz","sha256":"{}"}})", digest));
        write_text(dir / "plan.json", std::format(R"([{{"platform":"github","org":"o","repo":"r","tag":"v1","assets":[{{"file":"a.tar.gz","sha256":"{}"}}]}}])", digest));
        for (const auto& row : rows) {
            auto args = row.args;
            args.push_back("--json");
            auto r = platform.run(args, dir, {{"GITANY_HOST_GITHUB", platform.base}, {"GITANY_TOKEN_GITHUB", token}});
            std::string line;
            for (const auto& a : row.args) line += (line.empty() ? "" : " ") + a;
            expect(e2e::exited(r, row.exit)) << line << " exits " << row.exit << "\n" << show(r);
            const auto doc = document(r);
            expect(fatal(is_envelope(doc))) << line << "\n" << show(r);
            for (const auto& f : row.fields) expect(carries(doc, f)) << line << ": no " << f << " in " << doc.dump();
        }
    };
}};
