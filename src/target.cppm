// gitany.target — where a command acts (design §3.3): the -R spellings, the
// host → platform precedence, and the inference from the clone around the cwd.
// Nothing here talks to a platform or runs git: the repository is read from
// .git/config directly (design §3.3: `insteadOf` is not expanded either), so
// --dry-run stays a promise, and a URL with a credential in it is refused as a
// target before any request is planned (design §8.2).
export module gitany.target;

import std;
import mcpplibs.os.fs;
import gitany.backend;
import gitany.platform;

namespace os = mcpplibs::os;

export namespace gitany::target {

// Where a command acts. `host` is the override backend::make(backend, host)
// takes, under the convention Account.host and make() already share: empty for
// the platform's own host, else the site host lowercased (gitlab.corp.example),
// or an `http://` origin when the target is plain HTTP — the one way a host
// states its scheme, since make() keeps such an origin as written. With it,
// backend::make(backend, host) builds exactly `api_base`.
struct Target {
    std::string backend;
    std::string host;
    std::string owner; // everything before the last '/' of the path (GitLab groups/subgroups, Gitee multi-segment namespaces)
    std::string repo;
    std::string api_base;
    std::string spelling() const { // "owner/repo", or "host/owner/repo" when the host is not the platform's own
        return host.empty() ? owner + "/" + repo : host + "/" + owner + "/" + repo;
    }
};

// One [host."<host>"] table of the config: a self-managed instance.
struct HostRule {
    std::string host;
    std::string backend;
    std::string api_path;
};

struct Options {
    std::string backend_override;                                   // --platform
    std::vector<HostRule> hosts;                                    // config [host.*]
    std::vector<std::pair<std::string, std::string>> account_hosts; // (backend, host) of every configured account with a host override: each is a host→platform fact
    std::string default_backend;                                    // when set, a bare owner/repo means this platform
    std::filesystem::path cwd;                                      // for git remote inference; empty = std::filesystem::current_path()
};

// Parse one -R spelling into (host, owner, repo) with no platform resolution; host is "" for the bare form.
backend::Result<std::tuple<std::string, std::string, std::string>> split(std::string_view repo_arg);
// One -R spelling, resolved to a platform and an api base.
backend::Result<Target> resolve(std::string_view repo_arg, const Options& opts);

struct Remote {
    std::string name;
    std::string url;
};
// The remotes of the repository containing `cwd`: .git/config read directly (following a `gitdir: <path>` file in a worktree/submodule), in file order; no process is spawned. Empty when cwd is not in a repository.
std::vector<Remote> remotes(const std::filesystem::path& cwd);
// The target of the repository at cwd: the `gitany.default-repo` git config key first (what set_default wrote), then upstream → origin → the first remote whose host resolves to a platform. ErrCode::Usage with a remedy naming the remotes seen when none resolves.
backend::Result<Target> from_cwd(const Options& opts);
// The file `repo set-default` would write, once the spelling would read back as a target and cwd is inside a repository: the rehearsal's answer.
backend::Result<std::filesystem::path> default_target_file(const std::filesystem::path& cwd, std::string_view repo_arg); // defined after :private;
// `repo set-default`: writes gitany.default-repo=<spelling> into the nearest .git/config (local scope), keeping everything else in the file as written; creates nothing outside an existing repository (ErrCode::Usage with a remedy when cwd is not a repository).
backend::Result<std::monostate> set_default(const std::filesystem::path& cwd, std::string_view repo_arg);
std::optional<std::string> default_repo(const std::filesystem::path& cwd);

} // namespace gitany::target

module :private;

namespace gitany::target {

namespace {

constexpr std::string_view whitespace = " \t\r\n\f\v";

std::string lower(std::string_view text) {
    std::string out(text);
    std::ranges::transform(out, out.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return out;
}

std::string_view trim(std::string_view text) {
    const auto first = text.find_first_not_of(whitespace);
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(whitespace) - first + 1);
}

backend::Error usage(std::string message, std::string remedy) {
    return backend::Error{backend::ErrCode::Usage, std::move(message), std::move(remedy)};
}

// The refusal never repeats the argument: it may carry the credential itself,
// and an error is printed (design §8.2: no URL with a credential is echoed).
backend::Error credential_shaped() {
    return usage("the repository argument carries a user or a password in its URL, which is credential-shaped",
                 "give the host without userinfo; the token comes from a configured account (auth add)");
}

// An argument with a user@ part is quoted as that and nothing more.
std::string shown(std::string_view text) { return text.contains('@') ? std::string("a URL with a user@ part") : std::format("-R '{}'", text); }

backend::Error malformed(std::string_view text, std::string_view problem) {
    return usage(std::format("{}: {}", shown(text), problem), "want owner/repo, host/owner/repo or a clone URL (owner is everything before the last '/')");
}

// "a", "a or b", "a, b or c".
std::string join_or(std::span<const std::string_view> items) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out += i + 1 == items.size() ? " or " : ", ";
        out += items[i];
    }
    return out;
}

std::vector<std::string_view> registry_ids() {
    std::vector<std::string_view> ids;
    for (const auto& d : backend::registry()) ids.push_back(d.id);
    return ids;
}

const backend::BackendDesc* by_web_host(std::string_view host) {
    for (const auto& d : backend::registry())
        if (d.web_host == host) return &d;
    return nullptr;
}

// The key a host is compared by: lowercase, no scheme, no trailing slash. A
// HostRule or an account may state its host as a full origin ("http://127.0.0.1:8080",
// the shape backend::make documents).
std::string host_key(std::string_view host) {
    host = trim(host);
    const auto sep = host.find("://");
    if (sep != std::string_view::npos) host = host.substr(sep + 3);
    while (host.ends_with('/')) host.remove_suffix(1);
    return lower(host);
}

// "" | "http" | "https": the scheme a declared host states, when it states one.
std::string origin_scheme(std::string_view host) {
    const auto sep = host.find("://");
    if (sep == std::string_view::npos || sep > 5) return {};
    return lower(trim(host.substr(0, sep)));
}

// `www.github.com` is `github.com`: a leading www. is dropped where the
// registry knows the bare name, so the platform's own host is one spelling.
std::string normalize_host(std::string_view host) {
    std::string key = host_key(host);
    if (!by_web_host(key) && key.starts_with("www.") && by_web_host(key.substr(4))) key.erase(0, 4);
    return key;
}

// Is `first` — the first '/'-free segment of the bare form — a host? The
// registry's sites, the declared hosts and the hosts of configured accounts
// are the facts; without Options (split) only the registry is known.
bool known_host(std::string_view first, const Options* opts) {
    const std::string key = host_key(first);
    if (by_web_host(key) || normalize_host(key) != key) return true;
    if (!opts) return false;
    for (const auto& rule : opts->hosts)
        if (host_key(rule.host) == key) return true;
    for (const auto& [backend, host] : opts->account_hosts)
        if (host_key(host) == key) return true;
    return false;
}

bool is_scheme(std::string_view text) {
    if (text.empty() || !std::isalpha(static_cast<unsigned char>(text.front()))) return false;
    return std::ranges::all_of(text, [](unsigned char ch) { return std::isalnum(ch) || ch == '+' || ch == '-' || ch == '.'; });
}

// One spelling, before any platform is chosen.
struct Parsed {
    std::string host;   // the comparison key; "" for the bare form
    std::string owner;
    std::string repo;
    std::string scheme; // "" | "http" | "https" | "ssh": what the spelling stated
};

// The host as Target spells it: bare, or the http:// origin for plain HTTP.
std::string display_host(const Parsed& p) { return p.scheme == "http" ? "http://" + p.host : p.host; }

backend::Result<Parsed> parse_spelling(std::string_view repo_arg, const Options* opts) {
    std::string text(trim(repo_arg));
    if (text.empty()) return std::unexpected(usage("the repository argument is empty", "pass -R owner/repo, -R host/owner/repo or a clone URL"));
    while (text.ends_with('/')) text.pop_back();
    if (text.empty()) return std::unexpected(usage("the repository argument is empty", "pass -R owner/repo, -R host/owner/repo or a clone URL"));

    Parsed           p;
    std::string_view rest; // the path after the host: owner/repo
    const std::string_view view = text;
    const auto scheme_end = text.find("://");
    if (scheme_end != std::string::npos && is_scheme(view.substr(0, scheme_end))) {
        p.scheme = lower(view.substr(0, scheme_end));
        if (p.scheme != "http" && p.scheme != "https" && p.scheme != "ssh")
            return std::unexpected(usage(std::format("the repository argument's scheme '{}' is not one gitany accepts", p.scheme),
                                         "use https://host/owner/repo, ssh://git@host/owner/repo.git or git@host:owner/repo.git"));
        const auto path_start = text.find('/', scheme_end + 3);
        const auto authority  = view.substr(scheme_end + 3, path_start == std::string::npos ? std::string_view::npos : path_start - scheme_end - 3);
        const auto at         = authority.rfind('@');
        if (at != std::string_view::npos) {
            // ssh names its user in the userinfo (git@); a password there is a credential whatever the scheme
            if (p.scheme != "ssh" || authority.substr(0, at).contains(':')) return std::unexpected(credential_shaped());
            p.host = normalize_host(authority.substr(at + 1));
        } else {
            p.host = normalize_host(authority);
        }
        if (p.host.empty()) return std::unexpected(malformed(text, "the URL names no host"));
        rest = path_start == std::string::npos ? std::string_view{} : view.substr(path_start + 1);
    } else if (const auto head = view.substr(0, text.find('/')); head.contains('@')) {
        // git@host:path — the scp-like form: a user, a host, a colon, then the path
        const auto at   = head.rfind('@');
        const auto colon = head.find(':', at + 1);
        if (colon == std::string_view::npos || head.substr(0, at).contains(':')) return std::unexpected(credential_shaped());
        p.host   = normalize_host(head.substr(at + 1, colon - at - 1));
        p.scheme = "ssh";
        if (p.host.empty()) return std::unexpected(malformed(text, "the URL names no host"));
        rest = view.substr(colon + 1);
    } else {
        rest = view;
    }

    if (rest.ends_with(".git")) rest.remove_suffix(4);
    if (rest.empty() || rest.starts_with('/') || rest.ends_with('/') || rest.contains("//"))
        return std::unexpected(malformed(text, "owner and repo must both be non-empty"));

    std::vector<std::string_view> parts;
    for (std::size_t i = 0; i < rest.size();) {
        const auto slash = rest.find('/', i);
        parts.push_back(rest.substr(i, slash == std::string_view::npos ? std::string_view::npos : slash - i));
        if (slash == std::string_view::npos) break;
        i = slash + 1;
    }

    // The bare form is ambiguous: a/b/c is owner a/b unless the first segment is a host
    // the config, an account or the registry knows. A dotted first segment nobody knows
    // reads as a host nobody declared, so it is refused rather than sent as an owner —
    // unless --platform declares the platform here and now.
    if (p.host.empty()) {
        const std::string first(parts.front());
        if (known_host(first, opts) || (opts && !opts->backend_override.empty() && first.contains('.'))) {
            p.host = normalize_host(first);
            parts.erase(parts.begin());
        } else if (opts && first.contains('.')) {
            // only resolve() knows the declared hosts; split() keeps it as an owner
            return std::unexpected(usage(std::format("-R '{}': '{}' looks like a host nobody declared", text, first),
                                         std::format("declare it under [host.\"{}\"] in the config, or pass --platform", first)));
        }
    }
    if (parts.size() < 2) return std::unexpected(malformed(text, p.host.empty() ? "want owner/repo" : "want owner/repo after the host"));
    p.repo = std::string(parts.back());
    parts.pop_back();
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) p.owner.push_back('/');
        p.owner.append(parts[i]);
    }
    return p;
}

// The platforms named by configured accounts, in registry order; the whole
// registry when no account says — the remedy must list something passable.
std::string platforms_with_accounts(const Options& opts) {
    std::vector<std::string_view> ids;
    for (const auto& d : backend::registry())
        if (std::ranges::any_of(opts.account_hosts, [&](const auto& a) { return a.first == d.id; })) ids.push_back(d.id);
    if (ids.empty()) return join_or(registry_ids());
    return join_or(ids);
}

// --- .git/config: a reader for the syntax git writes --------------------------------

// A quoted value from text[pos] == '"': the escapes git writes (\" \\ \n \t \b),
// and the offset just past the closing quote.
std::pair<std::string, std::size_t> read_quoted(std::string_view text, std::size_t pos) {
    std::string out;
    for (++pos; pos < text.size(); ++pos) {
        const char c = text[pos];
        if (c == '\\' && pos + 1 < text.size()) {
            const char e = text[++pos];
            out.push_back(e == 'n' ? '\n' : e == 't' ? '\t' : e == 'b' ? '\b' : e);
            continue;
        }
        if (c == '"') return {std::move(out), pos + 1};
        out.push_back(c);
    }
    return {std::move(out), pos}; // unterminated: git refuses the file; gitany reads what is there
}

// The value after '=': quoted, or bare up to a '#'/';' that stands alone.
std::string parse_value(std::string_view text) {
    std::size_t i = 0;
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
    if (i < text.size() && text[i] == '"') return read_quoted(text, i).first;
    std::size_t end = text.size();
    for (std::size_t k = i; k < text.size(); ++k)
        if ((text[k] == '#' || text[k] == ';') && (k == i || whitespace.contains(text[k - 1]))) {
            end = k;
            break;
        }
    return std::string(trim(text.substr(i, end - i)));
}

// `[remote "origin"]`, `[remote.origin]` (the dotted form) or `[core]`: the
// section lowercased (git compares it case-insensitively) and the subsection
// as written; nullopt for any other line.
std::optional<std::pair<std::string, std::string>> section_header(std::string_view line) {
    line = trim(line);
    if (!line.starts_with('[')) return std::nullopt;
    const auto close = line.rfind(']');
    if (close == std::string_view::npos) return std::nullopt;
    const std::string_view inner = line.substr(1, close - 1);
    const auto quote = inner.find('"');
    if (quote == std::string_view::npos) {
        const std::string_view name = trim(inner);
        const auto dot = name.find('.');
        if (dot == std::string_view::npos) return std::pair{lower(name), std::string{}};
        return std::pair{lower(name.substr(0, dot)), std::string(trim(name.substr(dot + 1)))};
    }
    return std::pair{lower(trim(inner.substr(0, quote))), read_quoted(inner, quote).first};
}

struct GitEntry {
    std::string section;    // lowercase
    std::string subsection; // as written; "" for a bare section
    std::string key;        // lowercase
    std::string value;
};

// Every key of the file in file order; a key without '=' reads as "".
std::vector<GitEntry> parse_git_config(std::string_view text) {
    std::vector<GitEntry> out;
    std::string          section, subsection;
    std::size_t          i = 0;
    while (i < text.size()) {
        const auto nl = text.find('\n', i);
        std::string_view line = text.substr(i, nl == std::string_view::npos ? std::string_view::npos : nl - i);
        if (line.ends_with('\r')) line.remove_suffix(1);
        i = nl == std::string_view::npos ? text.size() : nl + 1;
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (auto h = section_header(line)) {
            section    = h->first;
            subsection = h->second;
            continue;
        }
        if (section.empty()) continue; // a key before any section: git refuses it, nothing here needs it
        const auto eq = line.find('=');
        const std::string key = lower(trim(line.substr(0, eq)));
        if (key.empty()) continue;
        out.push_back({section, subsection, key, eq == std::string_view::npos ? std::string{} : parse_value(line.substr(eq + 1))});
    }
    return out;
}

std::optional<std::string> read_file(const std::filesystem::path& file) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) return std::nullopt;
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    std::string out;
    const auto size = std::filesystem::file_size(file, ec);
    if (!ec) {
        out.resize(static_cast<std::size_t>(size));
        in.read(out.data(), static_cast<std::streamsize>(out.size()));
        out.resize(static_cast<std::size_t>(in.gcount()));
        return out;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

std::filesystem::path cwd_of(const std::filesystem::path& cwd) {
    if (!cwd.empty()) return cwd;
    std::error_code ec;
    const auto current = std::filesystem::current_path(ec);
    return ec ? std::filesystem::path{} : current;
}

// The directory a `.git` names: the directory itself, or the target of the
// `gitdir:` line when `.git` is a file (a linked worktree, a submodule) — the
// path is relative to the file's directory, as git resolves it. The search
// walks up from cwd as git's discovery does; nullopt outside a repository.
std::optional<std::filesystem::path> git_dir(const std::filesystem::path& cwd) {
    std::error_code ec;
    // absolute, in the generic spelling (mcpplibs.os.fs), not through the
    // standard library: in an ok image the library's path grammar is POSIX's
    // whatever system the image runs upon, so `C:\x\y` is a bare name there
    // and std::filesystem::absolute prepends the working directory (measured
    // on windows-openkal, 2026-12-01); `C:/x/y` walks, under either grammar.
    auto dir = cwd.empty() ? std::filesystem::path{} : std::filesystem::path(os::fs::generic(os::fs::absolute(cwd)));
    if (dir.empty()) return std::nullopt;
    for (;;) {
        const auto dot = dir / ".git";
        if (std::filesystem::is_directory(dot, ec)) return dot;
        if (std::filesystem::is_regular_file(dot, ec)) {
            const auto text = read_file(dot);
            if (!text) return std::nullopt;
            const std::string_view target = trim(*text);
            if (!target.starts_with("gitdir:")) return std::nullopt;
            // the generic spelling and the host's notion of absolute (the same
            // image grammar as above): git writes `C:/x`, a tool may write `C:\x`
            auto real = std::filesystem::path(os::fs::generic(std::filesystem::path(std::string(trim(target.substr(7))))));
            if (!os::fs::is_absolute(real)) real = dir / real;
            real = real.lexically_normal();
            if (!std::filesystem::is_directory(real, ec)) return std::nullopt; // a dangling pointer is no repository
            return real;
        }
        const auto parent = dir.parent_path();
        if (parent.empty() || parent == dir) return std::nullopt;
        dir = parent;
    }
}

// The file `git config --local` reads and writes for the repository at cwd.
// A linked worktree's own git directory holds no config: its `commondir` file
// names the main one.
std::optional<std::filesystem::path> local_config(const std::filesystem::path& cwd) {
    auto dir = git_dir(cwd);
    if (!dir) return std::nullopt;
    if (const auto common = read_file(*dir / "commondir")) {
        auto main = std::filesystem::path(os::fs::generic(std::filesystem::path(std::string(trim(*common)))));
        if (!os::fs::is_absolute(main)) main = *dir / main;
        dir = main.lexically_normal();
    }
    return *dir / "config";
}

// Git quotes a value only when it must; a spelling needs no quotes and the
// reader takes either form.
std::string quote_git_value(std::string_view value) {
    const bool plain = std::ranges::all_of(value, [](unsigned char c) {
        return std::isalnum(c) || std::string_view("-._~/:@+").contains(static_cast<char>(c));
    });
    if (plain) return std::string(value);
    std::string out = "\"";
    for (const char c : value) {
        if (c == '"' || c == '\\') out.push_back('\\');
        if (c == '\n') out += "\\n";
        else if (c == '\t') out += "\\t";
        else out.push_back(c);
    }
    out.push_back('"');
    return out;
}

// The one edit set_default makes: `key = value` under the bare `[section]`,
// nothing else. Present → its line is replaced (the last occurrence is the one
// git reads); absent in the table → the line goes after the table's last key,
// before the blank or comment lines that separate it from the next table; no
// table → `[section]` is appended. Everything else stays byte-for-byte.
std::string upsert_key(std::string_view text, std::string_view section, std::string_view key, std::string_view value) {
    struct Line {
        std::size_t start;
        std::size_t len; // without the '\n'
    };
    std::vector<Line> lines;
    for (std::size_t i = 0; i < text.size();) {
        const auto nl = text.find('\n', i);
        lines.push_back({i, (nl == std::string_view::npos ? text.size() : nl) - i});
        i = nl == std::string_view::npos ? text.size() : nl + 1;
    }
    const std::string sect = lower(section), k = lower(key);
    const std::size_t none = std::numeric_limits<std::size_t>::max();
    std::size_t begin = none, last_content = none, last_key = none;
    bool in_section = false;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::string_view line = text.substr(lines[i].start, lines[i].len);
        if (auto h = section_header(line)) {
            if (in_section) break; // the table ends at the next header
            in_section = h->first == sect && h->second.empty();
            if (in_section) begin = i;
            continue;
        }
        if (!in_section) continue;
        const std::string_view body = trim(line);
        if (body.empty() || body[0] == '#' || body[0] == ';') continue;
        last_content = i;
        const auto eq = body.find('=');
        if (lower(trim(body.substr(0, eq))) == k) last_key = i;
    }
    const auto key_line = [&](std::string_view indent) { return std::format("{}{} = {}\n", indent, key, quote_git_value(value)); };
    std::string out(text);
    if (begin == none) {
        if (!out.empty() && !out.ends_with('\n')) out.push_back('\n');
        if (!out.empty() && !out.ends_with("\n\n")) out.push_back('\n');
        out += std::format("[{}]\n", section);
        out += key_line("\t");
        return out;
    }
    if (last_key != none) {
        const std::string_view old = text.substr(lines[last_key].start, lines[last_key].len);
        const auto indent = old.substr(0, old.find_first_not_of(" \t"));
        out.replace(lines[last_key].start, lines[last_key].len, std::format("{}{} = {}", indent, key, quote_git_value(value)));
        return out;
    }
    const Line& anchor = lines[last_content != none ? last_content : begin];
    const std::size_t at = anchor.start + anchor.len; // the '\n' after the anchor, or the end of the text
    if (at < text.size()) out.insert(at + 1, key_line("\t"));
    else out.insert(at, "\n" + key_line("\t"));
    return out;
}

backend::Error write_error(const std::filesystem::path& file, std::string_view why) {
    return backend::Error{backend::ErrCode::Config, std::format("could not write '{}': {}", file.string(), why),
                          "check that the repository's .git directory is writable, or pass -R owner/repo instead of repo set-default"};
}

// Through a temporary file in the same directory and rename(2): a reader
// sees either the old file or the new one, never a half-written key.
backend::Result<std::monostate> write_atomically(const std::filesystem::path& file, std::string_view content) {
    std::error_code ec;
    static std::atomic<std::uint64_t> sequence{0};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto tmp   = file.parent_path() / std::format("{}.gitany-{}.{}.tmp", file.filename().string(), stamp, sequence.fetch_add(1));
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        if (!out) {
            std::filesystem::remove(tmp, ec);
            return std::unexpected(write_error(file, "the temporary file could not be written"));
        }
    }
    // rename installs the temporary file's mode unless the old one is copied over
    const auto status = std::filesystem::status(file, ec);
    if (status.type() == std::filesystem::file_type::regular) std::filesystem::permissions(tmp, status.permissions(), ec);
    std::filesystem::rename(tmp, file, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return std::unexpected(write_error(file, ec.message()));
    }
    return std::monostate{};
}

} // namespace

backend::Result<std::tuple<std::string, std::string, std::string>> split(std::string_view repo_arg) {
    auto parsed = parse_spelling(repo_arg, nullptr);
    if (!parsed) return std::unexpected(parsed.error());
    return std::tuple{display_host(*parsed), std::move(parsed->owner), std::move(parsed->repo)};
}

backend::Result<Target> resolve(std::string_view repo_arg, const Options& opts) {
    const backend::BackendDesc* override_desc = nullptr;
    if (!opts.backend_override.empty()) {
        override_desc = backend::find(opts.backend_override);
        if (!override_desc)
            return std::unexpected(usage(std::format("--platform '{}' is not a platform gitany knows", opts.backend_override),
                                         "pass --platform " + join_or(registry_ids()) + gitany::platform::loaded().refusal_of(opts.backend_override)));
    }
    auto parsed = parse_spelling(repo_arg, &opts);
    if (!parsed) return std::unexpected(parsed.error());

    Target t;
    t.owner = std::move(parsed->owner);
    t.repo  = std::move(parsed->repo);
    if (parsed->host.empty()) {
        // owner/repo: the platform comes from --platform, then the default the accounts imply
        const backend::BackendDesc* desc = override_desc;
        if (!desc && !opts.default_backend.empty()) {
            desc = backend::find(opts.default_backend);
            if (!desc) return std::unexpected(usage(std::format("the default backend '{}' is not a platform gitany knows", opts.default_backend),
                                                    "pass --platform " + join_or(registry_ids()) + gitany::platform::loaded().refusal_of(opts.default_backend)));
        }
        if (!desc)
            return std::unexpected(usage(std::format("-R '{}': owner/repo does not say which platform it is on", trim(repo_arg)),
                                         "pass --platform " + platforms_with_accounts(opts) + ", or -R host/owner/repo"));
        t.backend  = std::string(desc->id);
        t.host     = {}; // the platform's own: make(backend, {}) builds the registry's api_base
        t.api_base = std::string(desc->api_base);
        return t;
    }

    // host → platform (design §3.3): --platform > [host.<host>] > an account's (backend, host) > the registry's web host
    const std::string& key = parsed->host;
    const HostRule* rule = nullptr;
    for (const auto& r : opts.hosts)
        if (host_key(r.host) == key) rule = &r;
    const std::pair<std::string, std::string>* account = nullptr; // (backend, host) as configured
    for (const auto& a : opts.account_hosts)
        if (host_key(a.second) == key) account = &a;
    const backend::BackendDesc* desc = override_desc;
    if (!desc && rule) {
        desc = backend::find(rule->backend);
        if (!desc)
            return std::unexpected(usage(std::format("host '{}' is declared with backend '{}', which is not a platform gitany knows", key, rule->backend),
                                         "fix [host.\"{}\"] in the config" + gitany::platform::loaded().refusal_of(rule->backend)));
    }
    if (!desc && account) {
        desc = backend::find(account->first);
        if (!desc)
            return std::unexpected(usage(std::format("an account says host '{}' is on '{}', which is not a platform gitany knows", key, account->first),
                                         "fix the account's backend in the config"));
    }
    if (!desc) desc = by_web_host(key);
    if (!desc)
        return std::unexpected(usage(std::format("-R '{}': host '{}' is not a platform gitany knows", trim(repo_arg), key),
                                     std::format("declare the host under [host.\"{}\"] in the config, or pass --platform", key)));
    t.backend = std::string(desc->id);
    if (key == desc->web_host) {
        // the platform's own host: the registry states the API's origin (api.github.com is not github.com)
        t.host     = {}; // the platform's own: make(backend, {}) builds the registry's api_base
        t.api_base = std::string(desc->api_base);
        return t;
    }
    std::string api_path = rule && !rule->api_path.empty() ? rule->api_path : std::string(desc->api_path);
    if (!api_path.starts_with('/')) api_path.insert(api_path.begin(), '/');
    // https is the rule; http only when the spelling says so or the declared host is an http origin
    const bool http = parsed->scheme == "http" ||
                      (parsed->scheme.empty() && (rule ? origin_scheme(rule->host) : account ? origin_scheme(account->second) : std::string{}) == "http");
    t.host     = http ? "http://" + key : key;
    t.api_base = std::format("{}://{}{}", http ? "http" : "https", key, api_path);
    return t;
}

std::vector<Remote> remotes(const std::filesystem::path& cwd) {
    std::vector<Remote> out;
    const auto file = local_config(cwd_of(cwd));
    const auto text = file ? read_file(*file) : std::nullopt;
    if (!text) return out;
    for (const auto& e : parse_git_config(*text)) {
        if (e.section != "remote" || e.subsection.empty() || e.key != "url" || e.value.empty()) continue;
        const auto it = std::ranges::find(out, e.subsection, &Remote::name);
        if (it == out.end()) out.push_back({e.subsection, e.value});
        else it->url = e.value; // the last value of a key wins, as in git
    }
    return out;
}

std::optional<std::string> default_repo(const std::filesystem::path& cwd) {
    const auto file = local_config(cwd_of(cwd));
    const auto text = file ? read_file(*file) : std::nullopt;
    if (!text) return std::nullopt;
    std::optional<std::string> found;
    for (const auto& e : parse_git_config(*text)) {
        if (e.section == "gitany" && e.subsection.empty() && e.key == "default-repo" && !trim(e.value).empty()) found = std::string(trim(e.value));
    }
    return found;
}

backend::Result<Target> from_cwd(const Options& opts) {
    const auto cwd = cwd_of(opts.cwd);
    if (const auto set = default_repo(cwd)) return resolve(*set, opts); // an explicit default that fails is reported, never skipped
    if (!local_config(cwd))
        return std::unexpected(usage(std::format("'{}' is not inside a git repository", cwd.string()), "run gitany from a clone, or pass -R owner/repo"));
    const auto all = remotes(cwd);
    // upstream → origin → file order: a fork's upstream names the project, origin may be the user's own fork
    for (const std::string_view preferred : {"upstream", "origin"})
        for (const auto& r : all)
            if (r.name == preferred) {
                if (auto t = resolve(r.url, opts)) return *t;
            }
    for (const auto& r : all)
        if (auto t = resolve(r.url, opts)) return *t;

    // Names and hosts only: a remote URL may carry a credential, and an error is printed as is
    std::string names, seen;
    for (const auto& r : all) {
        if (!names.empty()) names += ", ";
        names += r.name;
        if (!seen.empty()) seen += ", ";
        seen += r.name;
        if (const auto s = split(r.url); s && !std::get<0>(*s).empty()) seen += " (" + std::get<0>(*s) + ")";
    }
    if (all.empty())
        return std::unexpected(usage(std::format("the repository at '{}' has no remotes and no default", cwd.string()),
                                     "add one (git remote add origin <url>), pass -R owner/repo, or run repo set-default"));
    return std::unexpected(usage(std::format("no remote of this repository names a platform gitany knows (saw: {})", seen),
                                 std::format("declare the host of {} under [host.<name>] in the config, pass -R owner/repo, or run repo set-default", names)));
}

// The file `repo set-default` would write, once the spelling it would store
// is one that reads back as a target (a credential-shaped URL never reaches a
// file) and the directory is inside a repository. The write is set_default's;
// a rehearsal (--dry-run) stops here (it wrote the file anyway).
backend::Result<std::filesystem::path> default_target_file(const std::filesystem::path& cwd, std::string_view repo_arg) {
    if (auto checked = split(repo_arg); !checked) return std::unexpected(checked.error());
    const auto file = local_config(cwd_of(cwd));
    if (!file)
        return std::unexpected(usage(std::format("'{}' is not inside a git repository", cwd_of(cwd).string()),
                                     "run gitany from a clone, or pass -R owner/repo"));
    return *file;
}

backend::Result<std::monostate> set_default(const std::filesystem::path& cwd, std::string_view repo_arg) {
    auto file = default_target_file(cwd, repo_arg);
    if (!file) return std::unexpected(file.error());
    const std::string text = read_file(*file).value_or("");
    return write_atomically(*file, upsert_key(text, "gitany", "default-repo", trim(repo_arg)));
}

} // namespace gitany::target
