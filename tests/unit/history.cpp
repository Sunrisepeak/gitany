// history: the operation record is typed, token-free by construction, and
// shaped by its level (design §9.1). The free text goes through a sanitizer,
// the finished record is re-scanned, and the file stays whole under writers.
import std;
import mcpplibs.mtest;
import nlohmann.json;

import gitany.config;
import gitany.history;

using namespace mcpplibs::mtest;

namespace {

const std::string token = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"; // credential-shaped, 32 chars

std::filesystem::path scratch() {
    const auto dir = std::filesystem::temp_directory_path() / "gitany-history-test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

gitany::history::Entry sample(std::string_view op, long seq = 1) {
    gitany::history::Entry e;
    e.ts      = "2026-12-01T05:40:12Z";
    e.run     = "r7f3a9c1";
    e.seq     = seq;
    e.op      = op;
    e.backend = "github";
    e.account = "gh-release";
    e.target  = {"openxlings", "xim-pkgindex", "v1.2.3", "REL_kwDQ"};
    e.exit    = 0;
    e.version = "0.1.0";
    return e;
}

std::vector<std::string> lines_of(const std::filesystem::path& file) {
    std::ifstream               in(file, std::ios::binary);
    std::vector<std::string>    out;
    std::string                 row;
    while (std::getline(in, row)) out.push_back(row);
    return out;
}

} // namespace

UTest history_suite{"history", [] {
    "a record is written, read back, and holds what the allowlist names — nothing else"_test = [] {
        const auto dir  = scratch();
        const auto file = dir / "history.jsonl";
        gitany::config::HistorySettings s;
        gitany::history::Log log(s, file, "/home/who");
        log.append(sample("release.create"), {});
        log.append(sample("release.create", 2), {});
        const auto all = gitany::history::read(file);
        expect(all.size() == 2);
        expect(eq(all[1].op, std::string("release.create")));
        expect(eq(all[1].seq, 2));
        expect(eq(all[1].target.repo, std::string("xim-pkgindex")));
        expect(eq(all[1].account, std::string("gh-release")));
        expect(eq(all[1].ts, std::string("2026-12-01T05:40:12Z")));
        const auto j = nlohmann::json::parse(lines_of(file)[0]);
        for (std::string_view key : {"ts", "run", "seq", "op", "platform", "account", "target", "ok", "exit", "duration_ms", "dry_run", "version"})
            expect(j.contains(key)) << key;
        for (std::string_view key : {"header", "url", "body", "query", "token", "env"})
            expect(eq(j.contains(key), false)) << "never a " << std::string(key) << " field";
    };

    "the level shapes the target: named, hashed, or gone"_test = [] {
        const auto e = sample("release.delete");
        const auto ops = gitany::history::to_json(e, gitany::config::HistoryLevel::ops);
        expect(eq(ops["target"]["repo"], std::string("xim-pkgindex")));
        const auto names = gitany::history::to_json(e, gitany::config::HistoryLevel::names);
        expect(eq(names["target"]["repo"].get<std::string>().starts_with("h:"), true));
        expect(eq(names["target"].contains("id"), false)) << "a remote id is dropped at names";
        expect(eq(names["target"]["repo"].get<std::string>().size(), std::size_t{10}));
        expect(eq(names["target"]["repo"], gitany::history::to_json(e, gitany::config::HistoryLevel::names)["target"]["repo"]))
            << "the same name hashes the same, for correlating records";
        const auto minimal = gitany::history::to_json(e, gitany::config::HistoryLevel::minimal);
        expect(eq(minimal.contains("target"), false));
        expect(eq(minimal["op"], std::string("release.delete")));
        expect(gitany::history::line(e, gitany::config::HistoryLevel::ops).find("openxlings/xim-pkgindex@v1.2.3 #REL_kwDQ") != std::string::npos);
        expect(gitany::history::line(e, gitany::config::HistoryLevel::minimal).find("xim-pkgindex") == std::string::npos);
    };

    "the sanitizer: home becomes ~, the token by value, the credential shapes, the query, the e-mail"_test = [] {
        using gitany::history::sanitize_free_text;
        const std::vector<std::string> secrets{token};
        expect(eq(sanitize_free_text("cannot read /home/who/.gitany/config.toml", secrets, "/home/who"),
                  std::string("cannot read ~/.gitany/config.toml")));
        expect(eq(sanitize_free_text("the platform said: " + token + " is bad", secrets, ""), std::string("the platform said: <redacted> is bad")));
        expect(eq(sanitize_free_text("token=BBBBBBBBBBBBBBBBBBBBBBBB failed", secrets, "").find("<redacted>") != std::string::npos, true));
        expect(eq(sanitize_free_text("Authorization: Bearer CCCCCCCCCCCCCCCCCCCCCCCC", secrets, "").find("<redacted>") != std::string::npos, true));
        expect(eq(sanitize_free_text("see https://api.github.com/repos/o/r/releases?access_token=" + token, secrets, ""),
                  std::string("see https://api.github.com/repos/o/r/releases")));
        expect(eq(sanitize_free_text("e-mail who@example.com is not verified", secrets, ""), std::string("e-mail ***@example.com is not verified")));
        expect(eq(sanitize_free_text("plain words, a tag v1.2.3 and an id REL_kwDQ", secrets, "/home/who"),
                  std::string("plain words, a tag v1.2.3 and an id REL_kwDQ")))
            << "an ordinary message is left as it is";
    };

    "the finished record is re-scanned: a secret anywhere becomes [redacted], and the record says so"_test = [] {
        const auto dir  = scratch();
        const auto file = dir / "history.jsonl";
        gitany::history::Log log(gitany::config::HistorySettings{}, file, "");
        // a platform that put the credential into the message, and a target that
        // carried it: neither reaches the file
        auto e          = sample("repo.create");
        e.has_error     = true;
        e.error_message = "create failed for " + token;
        e.error_remedy  = "token=" + token;
        e.target.repo   = "r-" + token;
        const std::vector<std::string> secrets{token};
        log.append(e, secrets);
        const auto row = lines_of(file)[0];
        expect(eq(row.find(token), std::string::npos)) << row;
        const auto j = nlohmann::json::parse(row);
        expect(eq(j["redacted"].get<bool>(), true));
        expect(eq(j["target"]["repo"], std::string("[redacted]")));
        expect(eq(j["error"]["message"].get<std::string>().find("<redacted>") != std::string::npos, true));
        // a value with a credential shape but no known secret is caught by the shapes
        auto shaped   = sample("auth.add");
        shaped.account = "token=DDDDDDDDDDDDDDDDDDDD";
        log.append(shaped, {});
        const auto j2 = nlohmann::json::parse(lines_of(file)[1]);
        expect(eq(j2["account"], std::string("[redacted]")));
        expect(eq(j2["redacted"].get<bool>(), true));
    };

    "past max_entries the oldest steps go"_test = [] {
        const auto dir  = scratch();
        const auto file = dir / "history.jsonl";
        gitany::config::HistorySettings s;
        s.max_entries    = 5;
        gitany::history::Log log(s, file, "");
        for (int i = 0; i < 12; ++i) {
            auto e  = sample("release.get");
            e.seq   = i;
            e.ts    = std::format("2026-12-01T05:40:{:02d}Z", i);
            log.append(e, {});
        }
        const auto rows = lines_of(file);
        expect(rows.size() == 5) << rows.size();
        const auto kept = gitany::history::read(file);
        expect(eq(kept.front().seq, 7)) << "the newest five stay, oldest first";
    };

    "two writers never interleave a line"_test = [] {
        const auto dir  = scratch();
        const auto file = dir / "history.jsonl";
        gitany::history::Log log(gitany::config::HistorySettings{}, file, "");
        const auto worker = [&](int id) {
            for (int i = 0; i < 200; ++i) {
                auto e  = sample("asset.upload");
                e.run   = std::format("w{}-{}", id, i);
                e.account = std::string(200, static_cast<char>('a' + id)); // long enough to split a write
                log.append(e, {});
            }
        };
        {
            std::jthread a(worker, 0), b(worker, 1); // joined at the block's end
        }
        const auto kept = gitany::history::read(file);
        expect(kept.size() == 400) << kept.size() << " whole lines";
        for (const auto& e : kept) expect(eq(e.op, std::string("asset.upload"))) << e.op;
        // private from its first byte, where mode bits apply (the config's 0600
        // rule), and nothing left beside it from the making
        std::error_code ec;
        if (gitany::config::private_mode_applies()) {
            using P           = std::filesystem::perms;
            const auto loose  = P::group_read | P::group_write | P::others_read | P::others_write;
            expect(eq((std::filesystem::status(file, ec).permissions() & loose) == P::none, true))
                << "the history file is readable or writable by group/others";
        }
        std::size_t entries = 0;
        for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
            (void)e;
            ++entries;
        }
        expect(fatal(!ec)) << ec.message();
        expect(eq(entries, std::size_t{1})) << "only the log is in the directory";
    };

    "disabled, or without a config directory, nothing is written"_test = [] {
        const auto dir  = scratch();
        gitany::config::HistorySettings off;
        off.enabled      = false;
        gitany::history::Log log(off, dir / "history.jsonl", "");
        log.append(sample("repo.get"), {});
        expect(eq(std::filesystem::exists(dir / "history.jsonl"), false));
        const auto nowhere = dir / "no-such-dir" / "history.jsonl";
        gitany::history::Log stray(gitany::config::HistorySettings{}, nowhere, "");
        stray.append(sample("repo.get"), {});
        expect(eq(std::filesystem::exists(dir / "no-such-dir"), false)) << "no directory is created for a record";
        expect(eq(log.enabled(), false));
    };

    "the filter keeps by op, noun, backend, account, run and since, then the last N"_test = [] {
        std::vector<gitany::history::Entry> all;
        for (int i = 0; i < 6; ++i) {
            auto e    = sample(i % 2 ? "release.create" : "repo.get");
            e.run     = std::format("r{}", i);
            e.ts      = std::format("2026-12-0{}T05:40:12Z", i + 1);
            e.backend = i < 3 ? "github" : "gitcode";
            all.push_back(e);
        }
        gitany::history::Filter f;
        f.noun = "release";
        expect(gitany::history::apply(all, f).size() == 3);
        f      = {};
        f.op   = "repo.get";
        f.backend = "gitcode";
        expect(gitany::history::apply(all, f).size() == 1);
        f      = {};
        f.since = "2026-12-04";
        expect(gitany::history::apply(all, f).size() == 3) << "an ISO prefix compares as text";
        f      = {};
        f.run  = "r4";
        expect(gitany::history::apply(all, f).size() == 1);
        f      = {};
        f.last = 2;
        const auto two = gitany::history::apply(all, f);
        expect(two.size() == 2);
        expect(eq(two[0].run, std::string("r4"))) << "the newest two, oldest first";
        const auto rel = gitany::history::since_cutoff("2d");
        expect(fatal(rel.has_value()));
        expect(eq(rel->size(), std::size_t{20})) << *rel << " (2026-12-01T05:40:12Z is 20 characters)";
        expect(eq(gitany::history::since_cutoff("2026-12-01T05").value(), std::string("2026-12-01T05")));
        expect(eq(gitany::history::since_cutoff("yesterday").has_value(), false));
    };

    "purge removes the file"_test = [] {
        const auto dir  = scratch();
        const auto file = dir / "history.jsonl";
        gitany::history::Log log(gitany::config::HistorySettings{}, file, "");
        log.append(sample("repo.get"), {});
        expect(std::filesystem::exists(file));
        expect(gitany::history::purge(file));
        expect(eq(std::filesystem::exists(file), false));
        expect(gitany::history::purge(file)) << "purging what is not there is fine";
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    };

    "the config's [history] table is read, and its mistakes are reported"_test = [] {
        const auto p = gitany::config::parse(R"(
[history]
enabled = false
level = "names"
max-entries = 50
)");
        expect(p.errors.empty());
        expect(eq(p.history.enabled, false));
        expect(eq(p.history.level, gitany::config::HistoryLevel::names));
        expect(eq(p.history.max_entries, 50));
        const auto defaults = gitany::config::parse("").history;
        expect(defaults.enabled && defaults.level == gitany::config::HistoryLevel::ops && defaults.max_entries == 2000);
        const auto bad = gitany::config::parse("[history]\nlevel = \"everything\"\ncolour = \"red\"\nmax-entries = 0\n");
        expect(bad.errors.size() == 3) << bad.errors.size();
        expect(bad.history.max_entries == 2000) << "a bad value leaves the default";
    };
}};
