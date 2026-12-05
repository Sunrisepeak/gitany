// gitany.platform — the platform-file grammar (design §4.5).
//
// The proof the design asks for: every built-in platform can be written as a
// platform file and read back as the same rows — so the grammar is complete
// for what exists, and a self-hosted or new platform costs a file. Then what
// `validate` refuses, each rule once.

import std;
import mcpplibs.mtest;
import gitany.auth;
import gitany.backend;
import gitany.config;
import gitany.core;
import gitany.platform;

using namespace mcpplibs::mtest;
using namespace gitany::backend;
namespace gp = gitany::platform;

// A file that states the facts, two declarations and five rows (every primitive once).
const std::string minimal = R"(schema = "gitany.platform.v1"
id = "corp"
api_base = "https://git.corp.example"
api_path = "/api/v1"
auth_header = "Authorization: Bearer"
header_auth = true
web_host = "git.corp.example"
hosts = ["git.corp.example", "git.corp.example:8443"]

[rate_limit]
remaining = ""
reset = ""
limit = ""
rps = 2.0
burst = 5.0

[support]
"repo.archive" = "unsupported"
"pr.merge" = "planned"
[support.reasons]
"repo.archive" = "the instance has its API read-only"
"pr.merge" = "announced for the 1.23 release"

[[rows]]
op = "tag.list"
method = "GET"
path = "repos/{owner}/{repo}/tags"
query = "limit={#limit}&page={#page}"
page = "page_param"
headers = ["Accept: application/json"]
fields = [{ to = "tag", from = "/name", conv = "text" }, { to = "sha", from = "/commit/sha", conv = "text" }]

[[rows]]
op = "repo.list"
method = "GET"
path = "orgs/{owner}/repos"
query = "limit={#limit}&page={#page}"
when = "owner"
[[rows]]
op = "repo.list"
method = "GET"
path = "user/repos"
query = "limit={#limit}&page={#page}"
when = "!owner"

[[rows]]
op = "tag.create"
method = "POST"
path = "repos/{owner}/{repo}/git/refs"
body = '{{"ref":{ref},"sha":{sha}}}' 
vars = [{ name = "ref", tmpl = "refs/tags/{name}" }]

[[rows]]
op = "pr.labels"
method = "POST"
path = "repos/{owner}/{repo}/pulls/{number}/labels"
body_arrays = [{ name = "labels", from = "labels", split = "," }]

[[rows]]
op = "pr.list"
method = "GET"
path = "repos/{owner}/{repo}/pulls"
query = "state={state}&limit={#limit}&page={#page}"
vars = [{ name = "state", tmpl = "{state}", map = { open = "opened" } }]
)";

// A platform file the loader accepts: `minimal` with every other op of the
// catalog declared (the support model, design §4.3: served or declared, never
// neither).
std::string complete(std::string_view text) {
    std::string served;
    for (std::string_view v : {"tag.list", "repo.list", "tag.create", "pr.labels", "pr.list", "repo.archive", "pr.merge"}) served += std::string(v) + " ";
    std::string block = "\n[support]\n\"repo.archive\" = \"unsupported\"\n\"pr.merge\" = \"planned\"\n";
    std::string why   = "[support.reasons]\n\"repo.archive\" = \"the instance has its API read-only\"\n\"pr.merge\" = \"announced for the 1.23 release\"\n";
    for (const auto op : ops_all) {
        const auto verb = std::string(to_string(op));
        if (served.contains(verb + " ")) continue;
        block += std::format("\"{}\" = \"unsupported\"\n", verb);
        why   += std::format("\"{}\" = \"the instance has no {}\"\n", verb, verb);
    }
    std::string out(text);
    const auto  a = out.find("\n[support]\n"), b = out.find("[[rows]]");
    return out.replace(a, b - a, block + why);
}

UTest platform_suite{"platform", [] {
    "every built-in platform is expressible as a platform file: written, read back, the same rows, facts and declarations"_test = [] {
        for (const auto& d : registry()) {
            auto b = make(d.id);
            expect(fatal(static_cast<bool>(b))) << std::string(d.id);
            // the built-in's hosts: its API host
            const std::string api(d.api_base);
            std::string       host = api.substr(api.find("//") + 2);
            if (const auto slash = host.find('/'); slash != std::string::npos) host.resize(slash);
            const auto text = gp::serialize(d, b->ops(), b->support(), {host}, b->option_values());
            auto       f    = gp::File::parse(text, d.id);
            for (const auto& p : f.problems()) expect(false) << p;
            for (const auto& p : f.validate()) expect(false) << p;
            expect(fatal(eq(f.rows().size(), b->ops().size()))) << std::string(d.id) << ": " << f.rows().size() << " rows read, " << b->ops().size() << " written";
            for (std::size_t i = 0; i < b->ops().size(); ++i)
                expect(gp::same_row(f.rows()[i], b->ops()[i])) << std::format("{}: row {} ({})", d.id, i, to_string(b->ops()[i].op));
            // the declarations of an option's values, word by word
            expect(eq(f.option_values().size(), b->option_values().size())) << std::string(d.id);
            for (std::size_t i = 0; i < b->option_values().size(); ++i) {
                const auto& w = f.option_values()[i];
                const auto& o = b->option_values()[i];
                expect(w.op == o.op && w.option == o.option && w.reason == o.reason && std::ranges::equal(w.values, o.values))
                    << std::format("{}: option_values {}", d.id, i);
            }
            // the facts
            const auto& r = f.desc();
            expect(eq(r.id, d.id)) << d.id;
            expect(eq(r.api_base, d.api_base));
            expect(eq(r.api_path, d.api_path));
            expect(eq(r.auth_header, d.auth_header));
            expect(eq(r.web_host, d.web_host));
            expect(eq(r.caps.header_auth, d.caps.header_auth));
            expect(eq(r.caps.create_repo, d.caps.create_repo));
            expect(eq(r.caps.delete_repo, d.caps.delete_repo));
            expect(eq(r.caps.release_delete, d.caps.release_delete));
            expect(eq(r.rate_limit.remaining_header, d.rate_limit.remaining_header));
            expect(eq(r.rate_limit.reset_header, d.rate_limit.reset_header));
            expect(eq(r.rate_limit.limit_header, d.rate_limit.limit_header));
            expect(eq(r.rate_limit.default_rps, d.rate_limit.default_rps));
            expect(eq(r.rate_limit.burst, d.rate_limit.burst));
            expect(eq(r.paging.next_header, d.paging.next_header));
            expect(eq(r.paging.total_header, d.paging.total_header));
            expect(eq(r.paging.page_header, d.paging.page_header));
            // the declarations
            // a TOML table's order is its own: the declarations compared as sets, by op
            expect(fatal(eq(f.support().size(), b->support().size()))) << d.id;
            auto read = std::vector<SupportDecl>{f.support().begin(), f.support().end()};
            auto written = std::vector<SupportDecl>{b->support().begin(), b->support().end()};
            const auto by_op = [](const auto& l, const auto& r) { return static_cast<std::size_t>(l.op) < static_cast<std::size_t>(r.op); };
            std::ranges::sort(read, by_op);
            std::ranges::sort(written, by_op);
            for (std::size_t i = 0; i < read.size(); ++i) {
                expect(eq(read[i].op, written[i].op)) << d.id;
                expect(eq(read[i].state, written[i].state)) << d.id;
                expect(eq(read[i].reason, written[i].reason)) << d.id;
            }
        }
    };

    "a minimal file parses with every primitive read back, and validate's only complaint is the ops it leaves out"_test = [] {
        auto f = gp::File::parse(minimal, "minimal");
        for (const auto& p : f.problems()) expect(false) << p;
        expect(fatal(eq(f.rows().size(), std::size_t{6}))) << "repo.list is two rows, by `when`";
        expect(eq(std::string(f.desc().id), std::string("corp")));
        expect(eq(f.hosts().size(), std::size_t{2}));
        expect(eq(f.rows()[0].page, PageStyle::page_param));
        expect(eq(f.rows()[0].fields.size(), std::size_t{2}));
        expect(eq(f.rows()[0].fields[1].from, std::string_view("/commit/sha")));
        expect(eq(f.rows()[0].headers.size(), std::size_t{1}));
        expect(eq(f.rows()[0].headers[0].name, std::string_view("Accept")));
        expect(eq(f.rows()[1].when, std::string_view("owner")));
        expect(eq(f.rows()[2].when, std::string_view("!owner")));
        expect(eq(f.rows()[3].vars.size(), std::size_t{1}));
        expect(eq(f.rows()[3].vars[0].tmpl, std::string_view("refs/tags/{name}")));
        expect(eq(f.rows()[4].body_arrays.size(), std::size_t{1}));
        expect(eq(f.rows()[4].body_arrays[0].split, std::string_view(",")));
        expect(eq(f.rows()[5].vars[0].map.size(), std::size_t{1}));
        expect(eq(f.rows()[5].vars[0].map[0].second, std::string_view("opened")));
        expect(fatal(eq(f.support().size(), std::size_t{2})));
        // a TOML table's order is its own: read each declaration by its verb
        const auto decl = [&](Op op) -> const SupportDecl& {
            for (const auto& d : f.support())
                if (d.op == op) return d;
            static const SupportDecl none{Op::none, Support::supported, ""};
            return none;
        };
        expect(eq(decl(Op::repo_archive).state, Support::unsupported));
        expect(eq(std::string(decl(Op::repo_archive).reason), std::string("the instance has its API read-only")));
        expect(eq(decl(Op::pr_merge).state, Support::planned));
        expect(eq(std::string(decl(Op::pr_merge).reason), std::string("announced for the 1.23 release")));
        // five ops served (repo.list twice), two declared: the other 33 are the whole complaint
        std::size_t undeclared = 0;
        for (const auto& p : f.validate()) {
            expect(p.find("neither served") != std::string::npos) << p;
            ++undeclared;
        }
        expect(eq(undeclared, ops_all.size() - 7)) << undeclared;
    };

    "validate refuses what the trust model and the catalog refuse, each rule once"_test = [] {
        const auto problems_of = [](const std::string& text) {
            auto f = gp::File::parse(text, "t");
            auto p = f.problems();
            const auto v = f.validate();
            p.insert(p.end(), v.begin(), v.end());
            return p;
        };
        const auto has = [](const std::vector<std::string>& v, std::string_view needle) {
            return std::ranges::any_of(v, [&](const std::string& s) { return s.find(needle) != std::string::npos; });
        };
        // the minimal file with one span replaced; an anchor that is not there yields a text that says so (and fails every has)
        const auto with = [&](std::string_view from, std::string_view to) {
            std::string t = minimal;
            const auto   at = t.find(from);
            if (at == std::string::npos) return std::format("anchor not found: {}", from);
            t.replace(at, from.size(), to);
            return t;
        };
        const auto refused = [&](std::string_view from, std::string_view to, std::string_view needle) {
            const auto p = problems_of(with(from, to));
            return has(p, needle);
        };
        expect(fatal(eq(with("schema = ", "schema = ").find("anchor not found"), std::string::npos))) << "the anchors below are all spelled as the file has them";
        constexpr std::string_view hosts_line = R"(hosts = ["git.corp.example", "git.corp.example:8443"])";
        expect(refused("api_base = \"https://", "api_base = \"http://", "is not https"));
        // api_base through the one URL parser, its host one of the hosts
        expect(refused("api_base = \"https://git.corp.example\"", "api_base = \"https://other.corp.example\"", "is not one of hosts"));
        expect(refused("api_base = \"https://git.corp.example\"", "api_base = \"https://user@git.corp.example\"", "userinfo"));
        expect(refused("api_base = \"https://git.corp.example\"", "api_base = \"https://git.corp.example:8443x\"", "port is not a number"));
        expect(!has(problems_of(with("api_base = \"https://git.corp.example\"", "api_base = \"https://GIT.CORP.example:8443/api/v4\"")), "api_base"))
            << "a port, a path and a case are a base: the host is compared as a host";
        expect(refused(hosts_line, R"(hosts = ["*"])", "wildcard"));
        expect(refused(hosts_line, R"(hosts = ["https://git.corp.example"])", "not a URL"));
        expect(refused(hosts_line, "hosts = []", "hosts is empty"));
        // a bare name is a header form (gitlab's PRIVATE-TOKEN); a query-shaped one is not
        expect(refused("auth_header = \"Authorization: Bearer\"", "auth_header = \"token=abc\"", "cannot carry"));
        expect(refused("auth_header = \"Authorization: Bearer\"", "auth_header = \"\"", "is not 'Name: prefix' or 'Name'"));
        expect(refused("id = \"corp\"", "id = \"Corp\"", "is not [a-z0-9]"));
        expect(refused("id = \"corp\"", "id = \"\"", "is not [a-z0-9]")) << "an empty id is no id";
        // the scheme after the colon is one word: a CR or LF there would be a second header line
        expect(refused("auth_header = \"Authorization: Bearer\"", "auth_header = \"Authorization: Bearer\\r\\nX-Evil: 1\"", "scheme"));
        expect(refused("auth_header = \"Authorization: Bearer\"", "auth_header = \"Authorization: two words\"", "scheme"));
        expect(refused("auth_header = \"Authorization: Bearer\"", "auth_header = \"Authorization: Bearer 1\"", "scheme"));
        expect(!refused("auth_header = \"Authorization: Bearer\"", "auth_header = \"Authorization:\"", "scheme")) << "a bare value in a named header is a form";
        expect(!refused("auth_header = \"Authorization: Bearer\"", "auth_header = \"Authorization:  token \"", "scheme")) << "spaces around the scheme are not part of it";
        expect(refused("schema = \"gitany.platform.v1\"", "schema = \"gitany.platform.v0\"", "schema is"));
        expect(refused("op = \"tag.list\"", "op = \"tag.zz\"", "not a verb of the catalog"));
        expect(refused("page = \"page_param\"", "page = \"maybe\"", "is not none | link_next | next_header | page_param"));
        expect(refused("conv = \"text\"", "conv = \"html\"", "conv 'html' is unknown"));
        expect(refused("from = \"/name\"", "from = \"name\"", "not a JSON pointer"));
        expect(refused("method = \"GET\"\npath = \"repos/{owner}/{repo}/tags\"", "method = \"FETCH\"\npath = \"repos/{owner}/{repo}/tags\"", "method 'FETCH'"));
        expect(refused("query = \"limit={#limit}&page={#page}\"\npage", "query = \"limit={#limit}&page={#page}&x={nope}\"\npage", "{nope}"));
        expect(refused("path = \"repos/{owner}/{repo}/tags\"", "path = \"repos/{owner}/{repo}/{secret}\"", "{secret}"));
        expect(refused("\"pr.merge\" = \"planned\"", "\"pr.merge\" = \"someday\"", "not supported | unsupported | planned"));
        expect(refused("\"repo.archive\" = \"the instance has its API read-only\"\n", "", "says no reason"));
        expect(refused("\"pr.merge\" = \"planned\"", "\"tag.list\" = \"planned\"", "one of the two"));
        expect(has(problems_of("schema = \"gitany.platform.v1\"\nid = ["), "t:")) << "a TOML error is a problem too";
        expect(refused("when = \"!owner\"", "when = \"!nope\"", "when names 'nope'"));
        expect(refused("from = \"labels\", split", "from = \"nope\", split", "body_arrays: 'nope'"));
    };
    // --- a file as a platform (design §4.5, §8.4) ---------------------------------------

    "a file is a Backend: the core plans, parses and refuses through its rows and declarations"_test = [] {
        const auto file = gp::File::read(minimal, "corp.toml");
        expect(fatal(file->problems().empty())) << (file->problems().empty() ? "" : file->problems().front());
        const gp::FileBackend b(file, "https://git.corp.example");
        expect(eq(b.id(), std::string_view("corp")));
        expect(eq(b.caps().auth_header, std::string_view("Authorization: Bearer")));
        expect(eq(b.file().desc().hosts.size(), std::size_t{2}));
        auto q = gitany::core::plan(b, Op::tags_list, {{"owner", "o"}, {"repo", "r"}, {"limit", "5"}, {"page", "1"}});
        expect(fatal(q.has_value())) << "tag.list plans through the file's row";
        expect(eq(q->url, std::string("https://git.corp.example/repos/o/r/tags?limit=5&page=1")));
        expect(eq(q->headers.at("Accept"), std::string("application/json")));
        auto listed = gitany::core::parse(b, Op::tags_list, R"([{"name":"v1","commit":{"sha":"abc"}}])", {});
        expect(fatal(listed.has_value())) << (listed ? "" : listed.error().message);
        expect(fatal(eq(listed->size(), std::size_t{1})));
        expect(eq(listed->at(0).at("tag"), std::string("v1")));
        expect(eq(listed->at(0).at("sha"), std::string("abc")));
        // the `when` rows: with an owner the orgs path, without it the user's
        auto with    = gitany::core::plan(b, Op::repo_list, {{"owner", "o"}, {"repo", "r"}, {"limit", "10"}, {"page", "1"}});
        auto without = gitany::core::plan(b, Op::repo_list, {{"repo", "r"}, {"limit", "10"}, {"page", "1"}});
        expect(fatal(with.has_value() && without.has_value()));
        expect(eq(with->url, std::string("https://git.corp.example/orgs/o/repos?limit=10&page=1")));
        expect(eq(without->url, std::string("https://git.corp.example/user/repos?limit=10&page=1")));
        // declared: refused with the platform's own reason, before any request
        auto merge = gitany::core::need(b, Op::pr_merge);
        expect(!merge);
        expect(eq(merge.error().code, ErrCode::Unsupported));
        expect(merge.error().message.find("announced for the 1.23 release") != std::string::npos) << merge.error().message;
        expect(gitany::core::need(b, Op::repo_archive).error().message.find("read-only") != std::string::npos);
        // the document `platforms show` prints carries the same facts
        const auto j = gp::to_json(*file, "file:corp.toml");
        expect(eq(j["source"], std::string("file:corp.toml")));
        expect(eq(j["hosts"].size(), std::size_t{2}));
        expect(eq(j["rows"].size(), file->rows().size()));
        expect(eq(j["support"].size(), std::size_t{2}));
    };

    "a platform file written before an op existed still loads, and that op is refused by name; validate and add stay strict (gitany#25 added two ops)"_test = [] {
        gp::unload();
        namespace fs = std::filesystem;
        const auto home = fs::temp_directory_path() / std::format("gitany-oldfile-{}", std::chrono::steady_clock::now().time_since_epoch().count());
        fs::create_directories(home / "platforms");
        struct Cleanup {
            fs::path p;
            ~Cleanup() {
                std::error_code ec;
                fs::remove_all(p, ec);
                gp::unload();
            }
        } cleanup{home};
        // the file a 2026.12.4.1 user wrote: every op but the two this release added
        std::string old;
        {
            std::istringstream in(complete(minimal));
            for (std::string line; std::getline(in, line);)
                if (line.find("\"pr.update-branch\"") == std::string::npos && line.find("\"run.job-logs\"") == std::string::npos) old += line + "\n";
        }
        const auto file = home / "platforms" / "corp.toml";
        {
            std::ofstream out(file, std::ios::binary);
            out << old;
        }
        std::error_code ec;
        fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
        // validate (and add) say what is missing
        const auto strict = gp::check(file);
        expect(fatal(!strict.problems.empty())) << "validate is strict";
        expect(strict.problems[0].find("pr.update-branch is neither served") != std::string::npos) << strict.problems[0];
        // the loader loads it
        const gitany::config::Env env{{"GITANY_HOME", home.string()}};
        const auto& l = gp::load(env);
        expect(fatal(find("corp") != nullptr)) << "the platform still registers after an upgrade";
        expect(eq(l.refused.size(), std::size_t{0}));
        auto b = make("corp");
        expect(fatal(static_cast<bool>(b)));
        expect(eq(b->support_of(Op::pr_update_branch).first, gitany::backend::Support::undeclared)) << "the new op reads as undeclared, and is refused when used";
        expect(eq(b->support_of(Op::job_logs).first, gitany::backend::Support::undeclared));
        expect(eq(b->support_of(Op::pr_list).first, gitany::backend::Support::supported)) << "what it did declare is unchanged";
    };

    "the loader reads only GITANY_HOME/platforms: a private, well-named, valid file registers; a built-in's id, a misnamed file and a loose file are refused; a file elsewhere is never seen"_test = [] {
        gp::unload();
        namespace fs = std::filesystem;
        const auto home = fs::temp_directory_path() / std::format("gitany-platforms-{}", std::chrono::steady_clock::now().time_since_epoch().count());
        fs::create_directories(home / "platforms");
        fs::create_directories(home / "repo");
        struct Cleanup {
            fs::path p;
            ~Cleanup() {
                std::error_code ec;
                fs::remove_all(p, ec);
                gp::unload();
            }
        } cleanup{home};
        const gitany::config::Env env{{"GITANY_HOME", home.string()}};
        const auto write = [](const fs::path& p, std::string_view text, fs::perms mode) {
            {
                std::ofstream out(p, std::ios::binary);
                out << text;
            }
            std::error_code ec;
            fs::permissions(p, mode, fs::perm_options::replace, ec);
        };
        const auto as = [](std::string_view id) {
            std::string text(complete(minimal));
            text.replace(text.find("id = \"corp\""), sizeof("id = \"corp\"") - 1, std::format("id = \"{}\"", id));
            return text;
        };
        const fs::perms priv  = fs::perms::owner_read | fs::perms::owner_write;
        const fs::perms loose = fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read;
        write(home / "platforms" / "corp.toml", complete(minimal), priv);
        write(home / "platforms" / "github.toml", as("github"), priv);  // a built-in's id
        write(home / "platforms" / "misnamed.toml", as("other"), priv); // not the file's name
        write(home / "platforms" / "loose.toml", as("loose"), loose);   // readable by others, where that can be told
        write(home / "platforms" / "notes.txt", as("noted"), priv);     // not a .toml
        write(home / "repo" / "corp2.toml", as("corp2"), priv);         // not under platforms/
        const auto& l = gp::load(env);
        expect(fatal(find("corp") != nullptr)) << "the valid file registers";
        expect(eq(l.source_of("corp"), "file:" + (home / "platforms" / "corp.toml").string()));
        const bool loose_ok = find("loose") != nullptr;
        expect(eq(l.ids.size(), std::size_t{1} + (loose_ok ? 1 : 0))) << "corp, and the loose file only where no mode can be private";
        auto b = make("corp", "https://127.0.0.1:1");
        expect(fatal(static_cast<bool>(b)));
        expect(eq(b->base(), std::string("https://127.0.0.1:1/api/v1"))) << "an account's host builds the base, the path stays the file's";
        expect(eq(make("corp")->base(), std::string("https://git.corp.example")));
        expect(find("corp2") == nullptr) << "a file outside platforms/ is never read";
        expect(find("noted") == nullptr) << "only .toml files";
        expect(find("github") != nullptr) << "the built-in stays";
        expect(eq(find("github")->api_base, find_builtin("github")->api_base));
        expect(l.refusal_of("github").find("already a platform") != std::string::npos) << l.refusal_of("github");
        expect(l.refusal_of("other").find("not the file's name") != std::string::npos) << l.refusal_of("other");
        expect(eq(l.refused.size(), std::size_t{2} + (loose_ok ? 0 : 1)));
        if (!loose_ok) expect(l.refusal_of("loose").find("group/others") != std::string::npos) << l.refusal_of("loose");
        expect(eq(registry().size(), std::size_t{4} + l.ids.size()));
        // an explicit file loads from anywhere, for tests and CI
        gp::unload();
        const std::vector<std::string> explicit_files{(home / "repo" / "corp2.toml").string()};
        const auto& again = gp::load(env, explicit_files);
        expect(fatal(find("corp2") != nullptr));
        expect(eq(again.ids.size(), std::size_t{2} + (find("loose") ? 1 : 0))) << "the home's files load first, then the explicit one";
        expect(again.source_of("corp2").starts_with("file:")) << again.source_of("corp2");
    };

    "an account's host must be on the platform file's allow-list; elsewhere the token is refused before any request"_test = [] {
        const auto file = gp::File::read(minimal, "corp.toml");
        const auto& desc = file->desc();
        gitany::config::Account a;
        a.name   = "ci";
        a.backend = "corp";
        a.token  = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
        a.host   = "git.corp.example";
        const gitany::auth::EnvLookup none = [](std::string_view) -> std::optional<std::string> { return std::nullopt; };
        auto ok = gitany::auth::resolve_header(desc, a, none, false);
        expect(fatal(ok.has_value())) << (ok ? "" : ok.error().message);
        expect(eq(ok->host, std::string("git.corp.example")));
        expect(eq(ok->allowed_hosts, std::vector<std::string>{"git.corp.example"}));
        expect(eq(ok->header_name, std::string("Authorization")));
        a.host = "gitea.example.com";
        auto no = gitany::auth::resolve_header(desc, a, none, false);
        expect(!no);
        expect(eq(no.error().code, ErrCode::Auth));
        expect(no.error().message.find("git.corp.example") != std::string::npos) << no.error().message;
        expect(no.error().remedy.find("--host") != std::string::npos) << no.error().remedy;
        // a built-in states no list: its host is whatever the account names
        a.backend = "gitlab";
        a.host    = "gitlab.example.com";
        expect(gitany::auth::resolve_header(*find_builtin("gitlab"), a, none, false).has_value());
    };

    "every body a row can carry has a spelling: one with an apostrophe, a quote or a newline round-trips"_test = [] {
        const std::string body = "it's\na \"body\"\r\nwith \\ a tab\t and ''' in it";
        const OpSpec      row{.op = Op::issue_comment, .method = "POST", .path = "repos/{owner}/{repo}/issues/{number}/comments", .body = body};
        const auto        text = gp::serialize(*find_builtin("gitlab"), {&row, 1}, {});
        const auto        file = gp::File::read(text, "t");
        expect(fatal(file->problems().empty())) << (file->problems().empty() ? "" : file->problems().front());
        expect(fatal(eq(file->rows().size(), std::size_t{1})));
        expect(eq(std::string(file->rows()[0].body), body));
    };

    "remove names an id, never a path; the loader reads files, not links to them"_test = [] {
        namespace fs = std::filesystem;
        const auto  home = fs::temp_directory_path() / "gitany-platform-remove-test";
        std::error_code ec;
        fs::remove_all(home, ec);
        fs::create_directories(home / "platforms");
        struct Cleanup {
            fs::path p;
            ~Cleanup() {
                std::error_code e;
                fs::remove_all(p, e);
                gp::unload();
            }
        } cleanup{home};
        const gitany::config::Env env{{"GITANY_HOME", home.string()}, {"HOME", home.string()}};
        const fs::path config = home / "config.toml";
        { std::ofstream out(config, std::ios::binary); out << "[accounts]\n"; }
        // `../config` reached the config file and --yes removed it
        for (const std::string id : {"../config", "..", "a/b", "corp.toml", "", "c", "X", "../platforms/corp"}) {
            auto refused = gp::remove(env, id);
            expect(fatal(!refused)) << "remove('" << id << "')";
            expect(eq(refused.error().code, ErrCode::Usage)) << refused.error().message;
        }
        expect(fatal(fs::exists(config))) << "the config file is where it was";
        // a file gitany installed is removed by its id, and nothing else is
        const fs::path file = home / "platforms" / "corp.toml";
        { std::ofstream out(file, std::ios::binary); out << complete(minimal); }
        expect(fatal(static_cast<bool>(gp::remove(env, "corp")))) << "an installed file is removed by its id";
        expect(fatal(!fs::exists(file)));
        expect(fatal(fs::exists(config)));
        // a link under platforms/ is refused by name: it is read wherever it points
        const fs::path elsewhere = home / "elsewhere.toml";
        { std::ofstream out(elsewhere, std::ios::binary); out << complete(minimal); }
        fs::permissions(elsewhere, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
        fs::create_symlink(elsewhere, file, ec);
        if (ec) skip("this machine makes no symbolic links");
        const auto& l = gp::load(env);
        expect(find("corp") == nullptr) << "a link is not loaded";
        expect(l.refusal_of("corp").find("symbolic link") != std::string::npos) << l.refusal_of("corp");
    };
}};
