// vault: the config's token record — obfuscation against reading the file, with
// a generation, a per-record nonce, and a tag that turns a lost key into an
// error instead of garbage (design §6.4).
import std;
import mcpplibs.mtest;

import gitany.auth;
import gitany.config;
import gitany.vault;

using namespace mcpplibs::mtest;

namespace {

using gitany::vault::algo;

gitany::vault::Key key_of(std::byte fill) {
    gitany::vault::Key k{};
    k.fill(fill);
    return k;
}

std::array<std::byte, gitany::vault::nonce_bytes> nonce_of(std::byte fill) {
    std::array<std::byte, gitany::vault::nonce_bytes> n{};
    n.fill(fill);
    return n;
}

constexpr std::array algos{algo::xor_stream, algo::permute_xor, algo::add_rotate, algo::nibble_xor};

// A record with a given nonce and transform, read back with the same key.
bool round_trips(std::string_view plain, std::span<const std::byte> key, std::span<const std::byte> nonce, algo a) {
    const auto record = gitany::vault::encode(plain, key, nonce, a);
    const auto back   = gitany::vault::decode(record, key);
    return back && *back == plain;
}

} // namespace

// A `<<` operand is evaluated before expect() sees the condition, so a message
// must not read `.error()` of a success: on a hardened libc++ (the openkal
// image) that is a trap, not a blank message.
template <class T, class E>
std::string why(const std::expected<T, E>& r) {
    return r ? std::string("<no error>") : r.error().message;
}

UTest vault_suite{"vault", [] {
    "a record carries the marker, its generation, and base64 only"_test = [] {
        const auto record = gitany::vault::encode("ghp_" + std::string(36, 'A'), key_of(std::byte{1}), nonce_of(std::byte{2}), algo::xor_stream);
        expect(eq(record.starts_with("ga1."), true)) << record;
        expect(eq(gitany::vault::is_record(record), true));
        expect(eq(gitany::vault::record_generation(record), 1));
        expect(eq(record.find('_'), std::string::npos)) << "standard base64 has no underscore: a prefix scanner cannot match";
        expect(eq(record.find('-'), std::string::npos));
        expect(eq(record.find("ghp_"), std::string::npos)) << "no prefix survives";
    };

    "every transform round-trips, for short, typical and long tokens"_test = [] {
        const auto key = key_of(std::byte{1});
        for (const auto a : algos) {
            // decode reads the transform off the nonce, so the nonce must select `a`
            auto nonce = nonce_of(std::byte{2});
            for (int i = 0; i < 256 && gitany::vault::select(nonce, key) != a; ++i)
                nonce[11] = static_cast<std::byte>(i);
            expect(eq(gitany::vault::select(nonce, key), a)) << "no nonce selects this transform";
            for (const std::string plain : {std::string("x"), std::string("ghp_"), std::string(40, 'B'),
                                            "github_pat_" + std::string(82, 'z'), std::string(255, '7')}) {
                expect(round_trips(plain, key, nonce, a))
                    << std::format("algo {} length {}", static_cast<int>(a), plain.size());
            }
        }
    };

    "the record is as long as the token plus its 14-byte header, before base64"_test = [] {
        const std::string token(40, 'k');
        const auto record = gitany::vault::encode(token, key_of(std::byte{9}), nonce_of(std::byte{3}), algo::add_rotate);
        // 40 + 14 = 54 bytes -> 72 base64 characters, no padding
        expect(eq(record.size(), std::size_t{4} + 72)) << record.size();
    };

    "the same token never writes the same bytes twice"_test = [] {
        std::array<std::byte, 1> probe{};
        if (!gitany::vault::random_bytes(probe)) skip("this platform's runner declines a source of random bytes (openkal.random)");
        const std::string token(40, 'k');
        const auto        key = key_of(std::byte{5});
        const auto        a = gitany::vault::encode(token, key), b = gitany::vault::encode(token, key);
        expect(fatal(a && b)) << why(a) << " | " << why(b);
        expect(eq(*a != *b, true));
        expect(eq(*gitany::vault::decode(*a, key), token));
        expect(eq(*gitany::vault::decode(*b, key), token));
    };

    "the selector spreads over the transforms"_test = [] {
        const auto key = key_of(std::byte{7});
        int       seen[gitany::vault::algo_count]{};
        for (int i = 0; i < 64; ++i) {
            auto n = nonce_of(std::byte{0});
            n[0]   = static_cast<std::byte>(i);
            ++seen[static_cast<std::size_t>(gitany::vault::select(n, key))];
        }
        for (const auto n : seen) expect(n > 0) << "every transform is reachable";
    };

    "a wrong key is an error, not garbage"_test = [] {
        const auto record = gitany::vault::encode("token1234567890", key_of(std::byte{1}), nonce_of(std::byte{2}), algo::nibble_xor);
        const auto other  = gitany::vault::decode(record, key_of(std::byte{2}));
        expect(fatal(eq(other.has_value(), false))) << why(other);
        expect(other.error().message.find("key file is missing or changed") != std::string::npos) << other.error().message;
        gitany::vault::Key empty{};
        expect(eq(gitany::vault::decode(record, empty).has_value(), false));
    };

    "a truncated record, and one that is not base64, are errors"_test = [] {
        const auto key    = key_of(std::byte{1});
        const auto record = gitany::vault::encode("token1234567890", key, nonce_of(std::byte{2}), algo::xor_stream);
        const auto short_ = gitany::vault::decode(record.substr(0, 4 + 8), key);
        expect(fatal(eq(short_.has_value(), false))) << why(short_);
        expect(short_.error().message.find("truncated") != std::string::npos) << short_.error().message;
        auto bad = record;
        bad[10] = '!';
        expect(eq(gitany::vault::decode(bad, key).has_value(), false));
    };

    "a record of a newer generation names the upgrade, and a plain token is no record"_test = [] {
        const auto key = key_of(std::byte{1});
        expect(eq(gitany::vault::is_record("ghp_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"), false));
        expect(eq(gitany::vault::is_record("ga."), false));
        expect(eq(gitany::vault::is_record("ga1"), false));
        expect(eq(gitany::vault::is_record("gax.AAAA"), false));
        expect(eq(gitany::vault::record_generation("ga9.AAAA"), 9));
        const auto newer = gitany::vault::decode("ga9.AAAA", key);
        expect(fatal(eq(newer.has_value(), false))) << why(newer);
        expect(newer.error().message.find("newer gitany") != std::string::npos) << newer.error().message;
        expect(newer.error().remedy.find("upgrade") != std::string::npos);
    };

    "the system gives random bytes, and they differ"_test = [] {
        std::array<std::byte, 32> a{}, b{};
        if (!gitany::vault::random_bytes(a)) skip("this platform's runner declines a source of random bytes (openkal.random)");
        expect(gitany::vault::random_bytes(a));
        expect(gitany::vault::random_bytes(b));
        expect(eq(a == b, false));
        expect(gitany::vault::random_bytes({})) << "an empty span is fine";
    };

    "pinned vectors of generation 1: key 32x01, nonce 12x02, token abc"_test = [] {
        const auto key = key_of(std::byte{1});
        const auto nonce = nonce_of(std::byte{2});
        expect(eq(gitany::vault::encode("abc", key, nonce, algo::xor_stream), std::string("ga1.AgICAgICAgICAgICMtGAlOQ=")));
        expect(eq(gitany::vault::encode("abc", key, nonce, algo::permute_xor), std::string("ga1.AgICAgICAgICAgICMtHklIA=")));
        expect(eq(gitany::vault::encode("abc", key, nonce, algo::add_rotate), std::string("ga1.AgICAgICAgICAgICMtFChas=")));
        expect(eq(gitany::vault::encode("abc", key, nonce, algo::nibble_xor), std::string("ga1.AgICAgICAgICAgICMtGt7Os=")));
    };

    "a thousand records in and out well under the budget"_test = [] {
        const auto        key = key_of(std::byte{4});
        const std::string token(93, 't');
        const auto        start = std::chrono::steady_clock::now();
        for (int i = 0; i < 1000; ++i) {
            const auto record = gitany::vault::encode(token, key);
            expect(fatal(record.has_value()));
            expect(*gitany::vault::decode(*record, key) == token);
        }
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        expect(ms < 2000) << ms << "ms for 1000 records (design §6.4: under 50 ms; generous for a debug build)";
    };

    "a file written through the config never holds the token, and loads it back"_test = [] {
        const auto dir  = std::filesystem::temp_directory_path() / "gitany-vault-test";
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
        const auto cfg = dir / "config.toml", keyfile = dir / "key";
        const auto key = key_of(std::byte{0x5A});
        std::string problem;
        expect(gitany::config::write_key(keyfile, key, problem)) << problem;

        gitany::config::Account a;
        a.name    = "gh";
        a.backend = "github";
        a.token   = "ghp_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
        a.store   = gitany::config::TokenStore::record;
        const auto text = gitany::config::add_account("", a, problem, key);
        expect(eq(problem, std::string{})) << problem;
        expect(eq(text.find(a.token), std::string::npos)) << "the file has no plaintext";
        expect(eq(text.find("ghp_"), std::string::npos)) << "no token prefix either";
        expect(gitany::config::write_config(cfg, text, problem)) << problem;

        const gitany::config::Env env{{"GITANY_CONFIG", cfg.string()}};
        const auto accounts = gitany::config::load(text, env);
        expect(fatal(accounts.size() == 1));
        expect(eq(accounts[0].store, gitany::config::TokenStore::record));
        expect(eq(accounts[0].token, a.token)) << "in memory it is the token again";

        // the key gone: the account says so, and auth refuses with the remedy
        std::filesystem::remove(keyfile, ec);
        const auto lost = gitany::config::load(text, env);
        expect(lost.size() == 1);
        expect(eq(lost[0].store, gitany::config::TokenStore::key_missing));
        expect(eq(lost[0].token, std::string{}));
        const auto refused = gitany::auth::resolve_token(lost[0], [](std::string_view) -> std::optional<std::string> { return std::nullopt; });
        expect(fatal(eq(refused.has_value(), false))) << why(refused);
        expect(refused.error().message.find("key file missing") != std::string::npos) << refused.error().message;
        expect(refused.error().remedy.find("auth add gh --token-stdin") != std::string::npos) << refused.error().remedy;
        std::filesystem::remove_all(dir, ec);
    };

    "a plaintext token is read as it was written, and migrate turns it into a record"_test = [] {
        const std::string token = "ghp_BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB";
        const std::string legacy = "[[account]]\nname = \"gh\"\nplatform = \"github\"\ntoken = \"" + token + "\"\n";
        const auto         parsed = gitany::config::parse(legacy);
        expect(parsed.accounts.size() == 1);
        expect(eq(parsed.accounts[0].store, gitany::config::TokenStore::plain));
        expect(eq(parsed.accounts[0].token, token));
        const gitany::config::Env env{};
        expect(eq(gitany::config::load(legacy, env)[0].token, token)) << "a legacy file still works";

        std::string problem;
        const auto [moved, count] = gitany::config::migrate_tokens(legacy, key_of(std::byte{1}), problem);
        expect(eq(count, std::size_t{1}));
        expect(eq(moved.find(token), std::string::npos));
        const auto after = gitany::config::parse(moved);
        expect(fatal(after.accounts.size() == 1));
        expect(eq(after.accounts[0].name, std::string("gh"))) << "the rest of the table survives";
        expect(eq(after.accounts[0].backend, std::string("github")));
        expect(eq(after.accounts[0].store, gitany::config::TokenStore::record));
        expect(eq(after.accounts[0].token_hint, std::string("BBBB"))) << "the migrated token keeps its last four for `auth list`";
        const auto again = gitany::config::migrate_tokens(moved, key_of(std::byte{1}), problem);
        expect(eq(again.first, moved)) << "idempotent: a record is left alone";
        std::error_code ec;
        std::filesystem::remove_all(std::filesystem::temp_directory_path() / "gitany-vault-test", ec);
    };
}};
