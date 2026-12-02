// target: the -R spellings, host → platform, and the inference from the clone
// around the cwd. .git/config is read directly, so every case builds a
// throwaway repository instead of running git.
import std;
import mcpplibs.mtest;

import gitany.backend;
import gitany.core;
import gitany.target;

using namespace mcpplibs::mtest;
namespace {

using gitany::backend::ErrCode;
using gitany::target::Options;
using gitany::target::Target;
namespace fs = std::filesystem;

std::atomic<unsigned> sequence{0};

// A throwaway directory per case, removed on every exit — the failing ones included.
struct Scratch {
    fs::path dir;
    Scratch() {
        dir = fs::temp_directory_path() / std::format("gitany-target-test-{}-{}", std::chrono::steady_clock::now().time_since_epoch().count(),
                                                      sequence.fetch_add(1));
        fs::create_directories(dir);
    }
    ~Scratch() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

void write(const fs::path& file, std::string_view text) {
    fs::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    expect(fatal(static_cast<bool>(out))) << "could not write " << file.string();
}

std::string read(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    expect(fatal(static_cast<bool>(in))) << "could not read " << file.string();
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A repository whose .git/config is `text`; its work tree is the path returned.
fs::path repo(const Scratch& s, std::string_view text) {
    write(s.dir / "repo" / ".git" / "config", text);
    return s.dir / "repo";
}

using Parts = std::tuple<std::string, std::string, std::string>;
// A `<<` operand is evaluated before expect() sees the condition, so a message
// must not read `.error()` of a success: on a hardened libc++ (the openkal
// image) that is a trap, not a blank message.
template <class T, class E>
std::string why(const std::expected<T, E>& r) {
    return r ? std::string("<no error>") : r.error().message;
}


Parts splitted(std::string_view arg) {
    auto r = gitany::target::split(arg);
    expect(fatal(r.has_value())) << arg << ": " << why(r);
    return *r;
}

Target resolved(std::string_view arg, const Options& opts = {}) {
    auto r = gitany::target::resolve(arg, opts);
    expect(fatal(r.has_value())) << arg << ": " << why(r);
    return *r;
}

// Every refusal is a Usage error, and every Usage error carries a remedy.
gitany::backend::Error refused(std::string_view arg, const Options& opts = {}) {
    auto r = gitany::target::resolve(arg, opts);
    expect(fatal(!r.has_value())) << arg << " was accepted";
    expect(eq(r.error().code, ErrCode::Usage)) << arg << ": " << r.error().message;
    expect(!r.error().remedy.empty()) << arg;
    return r.error();
}

// backend::make(backend, host) must build the target's api_base: a planned
// request is that base followed by the request's own path.
void make_agrees(const Target& t, std::string_view arg) {
    const auto b = gitany::backend::make(t.backend, t.host);
    expect(fatal(b != nullptr)) << arg;
    const auto plan = gitany::core::plan(*b, gitany::backend::Op::repo_get, {{"owner", t.owner}, {"repo", t.repo}});
    expect(fatal(plan.has_value())) << arg;
    expect(plan->url.starts_with(t.api_base)) << arg << ": make builds " << plan->url << ", the target says " << t.api_base;
    expect(plan->url.size() > t.api_base.size() && plan->url[t.api_base.size()] == '/') << arg << ": " << plan->url;
}

std::size_t entries(const fs::path& dir) {
    std::error_code ec;
    return static_cast<std::size_t>(std::ranges::distance(fs::recursive_directory_iterator(dir, ec)));
}

const std::string two_remotes = R"([core]
	repositoryformatversion = 0
	bare = false
[remote "fork"]
	url = https://gitlab.corp.example/g/s/r.git
	fetch = +refs/heads/*:refs/remotes/fork/*
# the user's own clone
[remote "origin"]
	url = git@github.com:o/r.git
	fetch = +refs/heads/*:refs/remotes/origin/*
[branch "main"]
	remote = origin
	merge = refs/heads/main
)";

// A linked worktree of the repository at repo(): .git is a file naming a git
// directory whose commondir file names the main one, as `git worktree add` writes them.
fs::path worktree_of(const Scratch& s) {
    const auto git_dir = s.dir / "repo" / ".git" / "worktrees" / "wt";
    write(git_dir / "commondir", "../..\n");
    write(s.dir / "wt" / ".git", std::format("gitdir: {}\n", git_dir.string()));
    return s.dir / "wt";
}

} // namespace

UTest target_suite{"target", [] {
    "owner/repo splits into a bare target with no host"_test = [] {
        const auto [host, owner, repo] = splitted("openxlings/xim-pkgindex");
        expect(eq(host, std::string{}));
        expect(eq(owner, std::string("openxlings")));
        expect(eq(repo, std::string("xim-pkgindex")));
    };

    "a first segment nobody declared is part of the owner"_test = [] {
        const auto [host, owner, repo] = splitted("a/b/c");
        expect(eq(host, std::string{}));
        expect(eq(owner, std::string("a/b")));
        expect(eq(repo, std::string("c")));
        const auto [h, o, r] = splitted("gitlab.corp.example/g/s/r");
        expect(eq(h, std::string{}));
        expect(eq(o, std::string("gitlab.corp.example/g/s")));
        expect(eq(r, std::string("r")));
    };

    "host/owner/repo names a registry host and keeps the slashes of the owner"_test = [] {
        const auto [host, owner, repo] = splitted("gitlab.com/g/s/r");
        expect(eq(host, std::string("gitlab.com")));
        expect(eq(owner, std::string("g/s")));
        expect(eq(repo, std::string("r")));
    };

    "a declared host is the host of host/owner/repo"_test = [] {
        Options opts;
        opts.hosts         = {{"gitlab.corp.example", "gitlab", ""}};
        opts.account_hosts = {{"gitee", "gitee.corp.example"}};
        const auto rule    = resolved("gitlab.corp.example/g/s/r", opts);
        expect(eq(rule.backend, std::string("gitlab")));
        expect(eq(rule.host, std::string("gitlab.corp.example")));
        expect(eq(rule.owner, std::string("g/s")));
        const auto account = resolved("gitee.corp.example/o/r", opts);
        expect(eq(account.backend, std::string("gitee")));
        expect(eq(account.owner, std::string("o")));
        expect(eq(account.repo, std::string("r")));
    };

    "an https URL names its host, owner and repo"_test = [] {
        const auto [host, owner, repo] = splitted("https://gitcode.com/g/s/r");
        expect(eq(host, std::string("gitcode.com")));
        expect(eq(owner, std::string("g/s")));
        expect(eq(repo, std::string("r")));
    };

    "an http URL keeps http in its host"_test = [] {
        const auto [host, owner, repo] = splitted("http://gl.corp.example/g/s/r");
        expect(eq(host, std::string("http://gl.corp.example")));
        expect(eq(owner, std::string("g/s")));
        expect(eq(repo, std::string("r")));
    };

    "a .git suffix and trailing slashes are not part of the repo"_test = [] {
        for (const auto arg : {"https://gitcode.com/o/r.git", "https://gitcode.com/o/r///", "https://gitcode.com/o/r.git/", "gitcode.com/o/r.git", "git@github.com:o/r.git/"}) {
            const auto [host, owner, repo] = splitted(arg);
            expect(eq(owner, std::string("o"))) << arg;
            expect(eq(repo, std::string("r"))) << arg;
        }
        const auto [h, o, r] = splitted("owner/repo/");
        expect(eq(h, std::string{}));
        expect(eq(o, std::string("owner")));
        expect(eq(r, std::string("repo")));
    };

    "git@host:owner/repo.git names its host"_test = [] {
        const auto [host, owner, repo] = splitted("git@github.com:o/r.git");
        expect(eq(host, std::string("github.com")));
        expect(eq(owner, std::string("o")));
        expect(eq(repo, std::string("r")));
    };

    "ssh://git@host/owner/repo.git names its host and keeps the user out"_test = [] {
        const auto [host, owner, repo] = splitted("ssh://git@gitlab.com/g/s/r.git");
        expect(eq(host, std::string("gitlab.com")));
        expect(eq(owner, std::string("g/s")));
        expect(eq(repo, std::string("r")));
    };

    "www. and case fold a registry host"_test = [] {
        for (const auto arg : {"https://WWW.GitHub.com/o/r", "www.github.com/o/r", "GitHub.COM/o/r", "git@WWW.GitHub.com:o/r.git"}) {
            const auto [host, owner, repo] = splitted(arg);
            expect(eq(host, std::string("github.com"))) << arg;
            expect(eq(owner, std::string("o")));
            expect(eq(repo, std::string("r")));
        }
    };

    "a URL with userinfo is refused as credential-shaped"_test = [] {
        for (const auto arg : {"https://user:pass@github.com/o/r", "https://token@github.com/o/r", "http://user:pass@gl.corp.example/o/r",
                               "ssh://u:p@github.com/o/r", "user:pass@github.com:o/r"}) {
            const auto e = refused(arg);
            expect(e.message.contains("credential")) << e.message;
            expect(!e.message.contains("user:pass") && !e.message.contains("token@")) << e.message; // the error never repeats the credential
            expect(!e.remedy.contains("user:pass")) << e.remedy;
            auto s = gitany::target::split(arg);
            expect(fatal(!s.has_value())) << arg;
            expect(eq(s.error().code, ErrCode::Usage));
        }
    };

    "a scheme other than http, https or ssh is refused"_test = [] {
        for (const auto arg : {"ftp://github.com/o/r", "git://github.com/o/r", "file:///o/r"}) {
            const auto e = refused(arg);
            expect(e.message.contains("scheme")) << e.message;
        }
    };

    "an empty argument, owner, repo or host is refused"_test = [] {
        for (const auto arg : {"", "   ", "/", "owner/", "/repo", "https://github.com/o", "https://github.com//r", "https:///o/r", "git@github.com:r", "github.com/o"}) {
            const auto e = refused(arg);
            expect(!e.message.empty()) << arg;
        }
    };

    "a dotted first segment nobody declared is refused with the host remedy"_test = [] {
        const auto e = refused("gitlab.corp.example/g/s/r");
        expect(e.message.contains("gitlab.corp.example")) << e.message;
        expect(e.remedy.contains("[host.\"gitlab.corp.example\"]")) << e.remedy;
        expect(e.remedy.contains("--platform")) << e.remedy;
    };

    "a dotted host is taken when --platform declares the platform"_test = [] {
        Options opts;
        opts.backend_override = "gitlab";
        const auto t = resolved("gitlab.corp.example/g/s/r", opts);
        expect(eq(t.backend, std::string("gitlab")));
        expect(eq(t.host, std::string("gitlab.corp.example")));
        expect(eq(t.owner, std::string("g/s")));
        expect(eq(t.api_base, std::string("https://gitlab.corp.example/api/v4")));
    };

    "--platform decides the platform of a known host too"_test = [] {
        Options opts;
        opts.backend_override = "github";
        const auto t = resolved("gitlab.com/g/s/r", opts);
        expect(eq(t.backend, std::string("github")));
        expect(eq(t.host, std::string("gitlab.com")));
        expect(eq(t.api_base, std::string("https://gitlab.com/api/v3")));
    };

    "an unknown --platform is refused with the platforms listed"_test = [] {
        Options opts;
        opts.backend_override = "gitea";
        const auto e = refused("o/r", opts);
        expect(e.remedy.contains("github")) << e.remedy;
        expect(e.remedy.contains("gitlab")) << e.remedy;
    };

    "a HostRule maps its host to a platform and its api_path to the api base"_test = [] {
        Options opts;
        opts.hosts = {{"gitlab.corp.example", "gitlab", "/gl/api/v4"}};
        const auto t = resolved("gitlab.corp.example/g/s/r", opts);
        expect(eq(t.backend, std::string("gitlab")));
        expect(eq(t.host, std::string("gitlab.corp.example")));
        expect(eq(t.api_base, std::string("https://gitlab.corp.example/gl/api/v4")));
        opts.hosts[0].api_path.clear();
        expect(eq(resolved("gitlab.corp.example/g/s/r", opts).api_base, std::string("https://gitlab.corp.example/api/v4")));
    };

    "an account's host maps to the account's platform"_test = [] {
        Options opts;
        opts.account_hosts = {{"gitee", "gitee.corp.example"}};
        const auto t = resolved("gitee.corp.example/o/r", opts);
        expect(eq(t.backend, std::string("gitee")));
        expect(eq(t.host, std::string("gitee.corp.example")));
        expect(eq(t.api_base, std::string("https://gitee.corp.example/api/v5")));
    };

    "a HostRule outranks an account for the same host"_test = [] {
        Options opts;
        opts.hosts         = {{"gl.corp.example", "gitlab", ""}};
        opts.account_hosts = {{"gitee", "gl.corp.example"}};
        expect(eq(resolved("gl.corp.example/o/r", opts).backend, std::string("gitlab")));
    };

    "the registry's web hosts map to their platforms"_test = [] {
        for (const auto& d : gitany::backend::registry()) {
            const auto t = resolved(std::format("{}/o/r", d.web_host));
            expect(eq(t.backend, std::string(d.id)));
            expect(eq(t.host, std::string{})); // the platform's own: backend::make(backend, {}) builds the registry's base
            expect(eq(t.api_base, std::string(d.api_base)));
            expect(eq(t.spelling(), std::string("o/r")));
        }
    };

    "an unknown host is refused with the host remedy"_test = [] {
        const auto e = refused("https://nowhere.example/o/r");
        expect(e.message.contains("nowhere.example")) << e.message;
        expect(e.remedy.contains("[host.\"nowhere.example\"]")) << e.remedy;
        expect(e.remedy.contains("--platform")) << e.remedy;
    };

    "a bare owner/repo needs --platform or a default backend"_test = [] {
        const auto e = refused("o/r");
        expect(eq(e.remedy, std::string("pass --platform github, gitcode, gitee or gitlab, or -R host/owner/repo"))) << e.remedy;
        Options two;
        two.account_hosts = {{"gitlab", "gl.corp.example"}, {"github", ""}, {"github", "gh.corp.example"}};
        expect(eq(refused("o/r", two).remedy, std::string("pass --platform github or gitlab, or -R host/owner/repo")));
    };

    "a bare owner/repo with --platform lands on the platform's own host"_test = [] {
        Options opts;
        opts.backend_override = "github";
        const auto t = resolved("o/r", opts);
        expect(eq(t.backend, std::string("github")));
        expect(eq(t.host, std::string{}));
        expect(eq(t.owner, std::string("o")));
        expect(eq(t.repo, std::string("r")));
        expect(eq(t.api_base, std::string("https://api.github.com")));
        expect(eq(t.spelling(), std::string("o/r")));
    };

    "a bare owner/repo with a default backend lands on that platform, under --platform it does not"_test = [] {
        Options opts;
        opts.default_backend = "gitee";
        const auto t = resolved("g/s/r", opts);
        expect(eq(t.backend, std::string("gitee")));
        expect(eq(t.host, std::string{}));
        expect(eq(t.owner, std::string("g/s")));
        expect(eq(t.api_base, std::string("https://gitee.com/api/v5")));
        opts.backend_override = "gitlab";
        expect(eq(resolved("g/s/r", opts).backend, std::string("gitlab")));
    };

    "an http spelling keeps http for an overridden host"_test = [] {
        Options opts;
        opts.hosts = {{"gitlab.corp.example", "gitlab", ""}};
        const auto t = resolved("http://gitlab.corp.example/g/s/r", opts);
        expect(eq(t.host, std::string("http://gitlab.corp.example")));
        expect(eq(t.api_base, std::string("http://gitlab.corp.example/api/v4")));
        expect(eq(t.spelling(), std::string("http://gitlab.corp.example/g/s/r")));
    };

    "an account host written as an http origin keeps http"_test = [] {
        Options opts;
        opts.account_hosts = {{"gitlab", "http://127.0.0.1:8080"}};
        const auto t = resolved("127.0.0.1:8080/o/r", opts);
        expect(eq(t.backend, std::string("gitlab")));
        expect(eq(t.host, std::string("http://127.0.0.1:8080")));
        expect(eq(t.api_base, std::string("http://127.0.0.1:8080/api/v4")));
    };

    "a case-folded declared host matches its rule"_test = [] {
        Options opts;
        opts.hosts = {{"GitLab.Corp.Example", "gitlab", ""}};
        const auto t = resolved("https://GITLAB.CORP.EXAMPLE/g/s/r", opts);
        expect(eq(t.backend, std::string("gitlab")));
        expect(eq(t.host, std::string("gitlab.corp.example")));
        expect(eq(t.api_base, std::string("https://gitlab.corp.example/api/v4")));
    };

    "api_base is the base backend::make builds for the same (backend, host)"_test = [] {
        Options opts;
        opts.hosts         = {{"gitlab.corp.example", "gitlab", ""}};
        opts.account_hosts = {{"gitee", "http://127.0.0.1:8080"}};
        for (const auto arg : {"gitlab.corp.example/g/s/r", "https://gitlab.corp.example/g/s/r", "git@gitlab.corp.example:g/s/r.git",
                               "http://gitlab.corp.example/g/s/r", "127.0.0.1:8080/o/r", "github.com/o/r", "ssh://git@gitcode.com/o/r.git"}) {
            make_agrees(resolved(arg, opts), arg);
        }
    };

    "spelling() adds the host only when it is not the platform's own, and resolves back"_test = [] {
        Options opts;
        opts.hosts           = {{"gitlab.corp.example", "gitlab", ""}};
        opts.default_backend = "github";
        expect(eq(resolved("https://github.com/o/r", opts).spelling(), std::string("o/r")));
        for (const auto arg : {"gitlab.corp.example/g/s/r", "http://gitlab.corp.example/g/s/r", "git@github.com:o/r.git"}) {
            const auto t    = resolved(arg, opts);
            const auto back = resolved(t.spelling(), opts);
            expect(eq(back.host, t.host)) << arg;
            expect(eq(back.owner, t.owner)) << arg;
            expect(eq(back.repo, t.repo)) << arg;
            expect(eq(back.api_base, t.api_base)) << arg;
        }
        expect(eq(resolved("gitlab.corp.example/g/s/r", opts).spelling(), std::string("gitlab.corp.example/g/s/r")));
        expect(eq(resolved("http://gitlab.corp.example/g/s/r", opts).spelling(), std::string("http://gitlab.corp.example/g/s/r")));
    };

    // --- .git/config --------------------------------------------------------------------

    "remotes() reads the remotes in file order and ignores other sections"_test = [] {
        Scratch s;
        const auto all = gitany::target::remotes(repo(s, two_remotes));
        std::string names;
        for (const auto& r : all) names += r.name + " ";
        std::error_code ec;
        expect(fatal(eq(all.size(), std::size_t{2})))
            << "scratch " << s.dir.string() << "; cwd " << fs::current_path(ec).string() << "; temp " << fs::temp_directory_path(ec).string()
            << "; absolute " << fs::absolute(s.dir / "repo", ec).string() << "; .git a directory: " << fs::is_directory(s.dir / "repo" / ".git", ec)
            << "; config there: " << fs::exists(s.dir / "repo" / ".git" / "config", ec) << "; remotes seen: " << names;
        expect(eq(all[1].name, std::string("origin")));
        expect(eq(all[1].url, std::string("git@github.com:o/r.git")));
    };

    "remotes() reads the syntax git writes: quoted values with escapes, comments, dotted names"_test = [] {
        Scratch s;
        const auto all = gitany::target::remotes(repo(s, R"([remote]
	url = not-a-remote
[remote.origin]
	url = "https://github.com/o/r" ; a trailing comment
[REMOTE "quoted"]
	url = "https://gitlab.corp.example/o/r\"x"
	fetch = +refs/heads/*:refs/remotes/quoted/*
; a full-line comment
[remote "again"]
	url = old
[remote "again"]
	url = new
)"));
        expect(fatal(eq(all.size(), std::size_t{3})));
        expect(eq(all[0].name, std::string("origin")));
        expect(eq(all[0].url, std::string("https://github.com/o/r")));
        expect(eq(all[1].name, std::string("quoted")));
        expect(eq(all[1].url, std::string("https://gitlab.corp.example/o/r\"x")));
        expect(eq(all[2].name, std::string("again")));
        expect(eq(all[2].url, std::string("new"))); // the last value wins, as in git
    };

    "remotes() follows a gitdir: file to the real git directory"_test = [] {
        Scratch s;
        repo(s, two_remotes);
        write(s.dir / "sub" / ".git", "gitdir: ../repo/.git\n");
        const auto here = gitany::target::remotes(s.dir / "sub"); // the directory holding the file
        expect(fatal(eq(here.size(), std::size_t{2}))) << "from the directory holding the file: " << here.size();
        const auto all = gitany::target::remotes(s.dir / "sub" / "deep"); // from below it, as git's discovery walks up
        expect(fatal(eq(all.size(), std::size_t{2}))) << "from a directory below it: " << all.size();
        expect(eq(all[0].name, std::string("fork")));
        expect(eq(all[1].url, std::string("git@github.com:o/r.git")));
    };

    "remotes() follows commondir to the main repository's config"_test = [] {
        Scratch s;
        repo(s, two_remotes);
        const auto all = gitany::target::remotes(worktree_of(s));
        expect(fatal(eq(all.size(), std::size_t{2})));
        expect(eq(all[0].name, std::string("fork")));
        expect(eq(all[1].name, std::string("origin")));
    };

    "remotes() finds the repository above the cwd and is empty outside one"_test = [] {
        Scratch s;
        const auto r = repo(s, two_remotes);
        fs::create_directories(r / "deep" / "deeper");
        expect(eq(gitany::target::remotes(r / "deep" / "deeper").size(), std::size_t{2}));
        expect(eq(gitany::target::remotes(s.dir / "elsewhere").size(), std::size_t{0}));
        expect(!gitany::target::default_repo(r).has_value());
    };

    // --- from_cwd ------------------------------------------------------------------------

    "from_cwd prefers gitany.default-repo over every remote"_test = [] {
        Scratch s;
        repo(s, "[gitany]\n\tdefault-repo = gitee.com/o/r\n" + two_remotes);
        Options opts;
        opts.cwd = s.dir / "repo";
        const auto t = gitany::target::from_cwd(opts);
        expect(fatal(t.has_value())) << why(t);
        expect(eq(t->backend, std::string("gitee")));
        expect(eq(t->owner, std::string("o")));
        expect(eq(t->repo, std::string("r")));
    };

    "from_cwd prefers upstream over origin"_test = [] {
        Scratch s;
        repo(s, "[remote \"origin\"]\n\turl = git@github.com:o/r.git\n[remote \"upstream\"]\n\turl = https://gitlab.com/g/s/r.git\n");
        Options opts;
        opts.cwd = s.dir / "repo";
        const auto t = gitany::target::from_cwd(opts);
        expect(fatal(t.has_value())) << why(t);
        expect(eq(t->backend, std::string("gitlab")));
        expect(eq(t->owner, std::string("g/s")));
    };

    "from_cwd takes origin when there is no upstream"_test = [] {
        Scratch s;
        repo(s, two_remotes);
        Options opts;
        opts.cwd = s.dir / "repo";
        const auto t = gitany::target::from_cwd(opts);
        expect(fatal(t.has_value())) << why(t);
        expect(eq(t->backend, std::string("github")));
        expect(eq(t->spelling(), std::string("o/r")));
    };

    "from_cwd takes the first remote that resolves, with the config's hosts"_test = [] {
        Scratch s;
        repo(s, "[remote \"fork\"]\n\turl = https://gitlab.corp.example/g/s/r.git\n[remote \"other\"]\n\turl = https://nowhere.example/x/y\n");
        Options opts;
        opts.cwd   = s.dir / "repo";
        opts.hosts = {{"gitlab.corp.example", "gitlab", ""}};
        const auto t = gitany::target::from_cwd(opts);
        expect(fatal(t.has_value())) << why(t);
        expect(eq(t->backend, std::string("gitlab")));
        expect(eq(t->host, std::string("gitlab.corp.example")));
        expect(eq(t->owner, std::string("g/s")));
        opts.hosts.clear();
        const auto none = gitany::target::from_cwd(opts);
        expect(fatal(!none.has_value()));
        expect(none.error().message.contains("fork")) << none.error().message;
        expect(none.error().message.contains("other")) << none.error().message;
    };

    "from_cwd names the remotes seen when none resolves, without their credentials"_test = [] {
        Scratch s;
        repo(s, "[remote \"upstream\"]\n\turl = https://gitlab.corp.example/g/s/r.git\n[remote \"origin\"]\n\turl = https://user:secret@nowhere.example/o/r\n");
        Options opts;
        opts.cwd = s.dir / "repo";
        const auto t = gitany::target::from_cwd(opts);
        expect(fatal(!t.has_value()));
        expect(eq(t.error().code, ErrCode::Usage));
        expect(t.error().message.contains("upstream")) << t.error().message;
        expect(t.error().message.contains("gitlab.corp.example")) << t.error().message;
        expect(t.error().message.contains("origin")) << t.error().message;
        expect(!t.error().message.contains("secret")) << t.error().message;
        expect(t.error().remedy.contains("upstream") && t.error().remedy.contains("origin")) << t.error().remedy;
        expect(!t.error().remedy.contains("secret")) << t.error().remedy;
    };

    "from_cwd says so when the repository has no remotes"_test = [] {
        Scratch s;
        repo(s, "[core]\n\tbare = false\n");
        Options opts;
        opts.cwd = s.dir / "repo";
        const auto t = gitany::target::from_cwd(opts);
        expect(fatal(!t.has_value()));
        expect(eq(t.error().code, ErrCode::Usage));
        expect(t.error().message.contains("no remotes")) << t.error().message;
    };

    "from_cwd is a Usage error outside a repository"_test = [] {
        Scratch s;
        fs::create_directories(s.dir / "plain");
        Options opts;
        opts.cwd = s.dir / "plain";
        const auto t = gitany::target::from_cwd(opts);
        expect(fatal(!t.has_value()));
        expect(eq(t.error().code, ErrCode::Usage));
        expect(t.error().remedy.contains("-R")) << t.error().remedy;
    };

    "a default repo that does not resolve is reported, never skipped to the remotes"_test = [] {
        Scratch s;
        repo(s, "[gitany]\n\tdefault-repo = o/r\n" + two_remotes);
        Options opts;
        opts.cwd = s.dir / "repo";
        const auto t = gitany::target::from_cwd(opts);
        expect(fatal(!t.has_value()));
        expect(t.error().message.contains("which platform")) << t.error().message;
    };

    // --- set_default ---------------------------------------------------------------------

    "set_default appends an [gitany] table and default_repo reads it back"_test = [] {
        Scratch s;
        const auto r   = repo(s, "[core]\n\tbare = false\n");
        const auto cfg = r / ".git" / "config";
        const auto set = gitany::target::set_default(r, "https://gitlab.corp.example/g/s/r");
        expect(fatal(set.has_value())) << why(set);
        const auto after = read(cfg);
        expect(eq(after, std::string("[core]\n\tbare = false\n\n[gitany]\n\tdefault-repo = https://gitlab.corp.example/g/s/r\n")));
        expect(eq(gitany::target::default_repo(r), std::string("https://gitlab.corp.example/g/s/r")));
    };

    "set_default replaces an existing value and keeps every other byte"_test = [] {
        Scratch s;
        const auto r   = repo(s, "[gitany]\n\tdefault-repo = a/b\n\tother = 1\n\n[remote \"origin\"]\n\turl = git@github.com:o/r.git\n[gitany \"sub\"]\n\tdefault-repo = untouched\n");
        const auto cfg = r / ".git" / "config";
        const auto set = gitany::target::set_default(r, "g/s/r");
        expect(fatal(set.has_value())) << why(set);
        expect(eq(read(cfg), std::string("[gitany]\n\tdefault-repo = g/s/r\n\tother = 1\n\n[remote \"origin\"]\n\turl = git@github.com:o/r.git\n[gitany \"sub\"]\n\tdefault-repo = untouched\n")));
        expect(eq(gitany::target::default_repo(r), std::string("g/s/r")));
        // setting again replaces the one key; the spelling is stored as given
        expect(fatal(gitany::target::set_default(r, "o/r.git/").has_value()));
        expect(eq(read(cfg), std::string("[gitany]\n\tdefault-repo = o/r.git/\n\tother = 1\n\n[remote \"origin\"]\n\turl = git@github.com:o/r.git\n[gitany \"sub\"]\n\tdefault-repo = untouched\n")));
        expect(eq(gitany::target::default_repo(r), std::string("o/r.git/")));
    };

    "set_default adds the key to an existing [gitany] table before the lines that end it"_test = [] {
        Scratch s;
        const auto r   = repo(s, "[gitany]\n\tfoo = 1\n\n# about the next table\n[other]\n\tk = v\n");
        const auto cfg = r / ".git" / "config";
        const auto set = gitany::target::set_default(r, "o/r");
        expect(fatal(set.has_value())) << why(set);
        expect(eq(read(cfg), std::string("[gitany]\n\tfoo = 1\n\tdefault-repo = o/r\n\n# about the next table\n[other]\n\tk = v\n")));
        expect(eq(gitany::target::default_repo(r), std::string("o/r")));
    };

    "set_default adds the key under an empty [gitany] header and keeps a missing final newline"_test = [] {
        Scratch s;
        const auto r   = repo(s, "[gitany]\n[other]\n\tk = v");
        const auto cfg = r / ".git" / "config";
        const auto set = gitany::target::set_default(r, "o/r");
        expect(fatal(set.has_value())) << why(set);
        expect(eq(read(cfg), std::string("[gitany]\n\tdefault-repo = o/r\n[other]\n\tk = v")));
    };

    "set_default quotes a spelling that needs it and reads it back"_test = [] {
        Scratch s;
        const auto r = repo(s, "[core]\n");
        const auto set = gitany::target::set_default(r, "o/r #1");
        expect(fatal(set.has_value())) << why(set);
        expect(eq(read(r / ".git" / "config"), std::string("[core]\n\n[gitany]\n\tdefault-repo = \"o/r #1\"\n")));
        expect(eq(gitany::target::default_repo(r), std::string("o/r #1")));
    };

    "set_default refuses outside a repository and creates nothing"_test = [] {
        Scratch s;
        fs::create_directories(s.dir / "plain" / "sub");
        const auto set = gitany::target::set_default(s.dir / "plain" / "sub", "o/r");
        expect(fatal(!set.has_value()));
        expect(eq(set.error().code, ErrCode::Usage));
        expect(!set.error().remedy.empty());
        expect(eq(entries(s.dir / "plain"), std::size_t{1})); // the `sub` directory itself, no file
        const auto none = gitany::target::set_default(s.dir / "plain", "");
        expect(fatal(!none.has_value()));
        expect(eq(none.error().code, ErrCode::Usage));
    };

    "set_default refuses a credential-shaped spelling and writes nothing"_test = [] {
        Scratch s;
        const std::string before = "[gitany]\n\tdefault-repo = o/r\n";
        const auto r   = repo(s, before);
        const auto cfg = r / ".git" / "config";
        const auto set = gitany::target::set_default(r, "https://user:secret@github.com/o/r");
        expect(fatal(!set.has_value()));
        expect(eq(set.error().code, ErrCode::Usage));
        expect(!set.error().message.contains("secret")) << set.error().message;
        expect(eq(read(cfg), before));
        expect(eq(gitany::target::default_repo(r), std::string("o/r")));
    };

    "set_default writes into the common dir of a linked worktree"_test = [] {
        Scratch s;
        repo(s, two_remotes);
        const auto wt = worktree_of(s);
        const auto set = gitany::target::set_default(wt, "o/r");
        expect(fatal(set.has_value())) << why(set);
        expect(eq(gitany::target::default_repo(wt), std::string("o/r")));
        expect(eq(gitany::target::default_repo(s.dir / "repo"), std::string("o/r")));
        expect(!fs::exists(s.dir / "repo" / ".git" / "worktrees" / "wt" / "config"));
    };

    "set_default leaves no temporary file behind and the remotes whole"_test = [] {
        Scratch s;
        const auto r = repo(s, two_remotes);
        expect(fatal(gitany::target::set_default(r, "o/r").has_value()));
        expect(eq(gitany::target::remotes(r).size(), std::size_t{2}));
        expect(eq(entries(r / ".git"), std::size_t{1}));
    };
}};
