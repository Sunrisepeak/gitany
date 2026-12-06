// keyring: a token gitany keeps in the system's keyring (gitany#26), through the
// seam gitany.vault gives (vault::Keyring) --- a store in memory here, so no case
// reads or writes a real one. Where a token is placed, how it is read back and
// in what order, what an account that cannot be read says, and the config row
// that names the entry.
import std;
import mcpplibs.mtest;
import mcpplibs.os.error;
import mcpplibs.os.keyring;

import gitany.auth;
import gitany.backend;
import gitany.config;
import gitany.vault;

using namespace mcpplibs::mtest;
namespace os = mcpplibs::os;

namespace {

const auto no_env = [](std::string_view) -> std::optional<std::string> { return std::nullopt; };

// A store in memory: its entries, and the condition every call answers while
// `down' is set (as a locked keyring, or a session without one, answers). One
// store at a time, reached by plain functions: the seam's std::function is
// made from them.
struct fake_store {
    std::map<std::string, std::string, std::less<>> entries;
    std::optional<os::errc>                         down;
    std::optional<os::errc>                         refuse_put;
    int                                             puts = 0;
};

fake_store* g_store = nullptr;

os::error failure(os::errc c) { return os::error{c, "the fake store", 0}; }

os::result<os::keyring::store> fake_available() {
    if (g_store->down) return std::unexpected(failure(*g_store->down));
    return os::keyring::store::secret_service;
}
os::result<void> fake_put(std::string_view ref, std::string_view token) {
    if (g_store->down) return std::unexpected(failure(*g_store->down));
    if (g_store->refuse_put) return std::unexpected(failure(*g_store->refuse_put));
    ++g_store->puts;
    g_store->entries.insert_or_assign(std::string(ref), std::string(token));
    return {};
}
os::result<os::keyring::secret> fake_get(std::string_view ref) {
    if (g_store->down) return std::unexpected(failure(*g_store->down));
    const auto it = g_store->entries.find(ref);
    if (it == g_store->entries.end()) return std::unexpected(failure(os::errc::not_found));
    char* bytes = new char[it->second.size() + 1];
    std::ranges::copy(it->second, bytes);
    return os::keyring::secret(bytes, it->second.size());
}
os::result<std::size_t> fake_length(std::string_view ref) {
    if (g_store->down) return std::unexpected(failure(*g_store->down));
    const auto it = g_store->entries.find(ref);
    if (it == g_store->entries.end()) return std::unexpected(failure(os::errc::not_found));
    return it->second.size();
}
os::result<void> fake_remove(std::string_view ref) {
    if (g_store->down) return std::unexpected(failure(*g_store->down));
    if (g_store->entries.erase(std::string(ref)) == 0) return std::unexpected(failure(os::errc::not_found));
    return {};
}

// The seam over `store', which stays the current one until the next.
gitany::vault::Keyring seam(fake_store& store) {
    g_store = &store;
    gitany::vault::Keyring k;
    k.available = &fake_available;
    k.put       = &fake_put;
    k.get       = &fake_get;
    k.length    = &fake_length;
    k.remove    = &fake_remove;
    return k;
}

gitany::config::Account kept(std::string ref) {
    gitany::config::Account a{.name = "work", .backend = "github"};
    a.token_keyring = std::move(ref);
    return a;
}

} // namespace

UTest keyring_suite{"keyring", [] {
    "a reference is the account's name, a dot and eight hexadecimal digits, new every time"_test = [] {
        const auto a = gitany::vault::new_keyring_ref("work");
        const auto b = gitany::vault::new_keyring_ref("work");
        expect(a.size() == 13 && a.starts_with("work.")) << a;
        expect(std::ranges::all_of(a.substr(5), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; })) << a;
        expect(a != b) << "two homes of one user never name one entry";
        const auto cut = gitany::vault::new_keyring_ref(std::string(300, 'n'));
        expect(cut.size() == 209) << "a long name is cut to 200 bytes before its suffix";
    };

    "auto keeps a token in the keyring when it is there, under a new reference"_test = [] {
        fake_store store;
        auto k = seam(store);
        auto p = gitany::auth::place_token("work", "ghp_secret", gitany::auth::Storage::automatic, false, k);
        expect(fatal(p.has_value())) << (p ? "" : p.error().message);
        expect(p->in_keyring && p->why_not.empty() && p->store == "Secret Service");
        expect(store.entries.contains(p->ref) && store.entries[p->ref] == "ghp_secret");
    };

    "auto keeps a vault record, with the reason, when the keyring is not there or refuses"_test = [] {
        for (const auto c : {os::errc::not_found, os::errc::again, os::errc::not_supported, os::errc::permission}) {
            fake_store store;
            store.down = c;
            auto k = seam(store);
            auto p = gitany::auth::place_token("work", "ghp_secret", gitany::auth::Storage::automatic, false, k);
            expect(fatal(p.has_value()));
            expect(!p->in_keyring && !p->why_not.empty()) << p->why_not;
            expect(store.entries.empty());
        }
        fake_store store;
        store.refuse_put = os::errc::no_space;
        auto k = seam(store);
        auto p = gitany::auth::place_token("work", "ghp_secret", gitany::auth::Storage::automatic, false, k);
        expect(p && !p->in_keyring && p->why_not.find("did not keep it") != std::string::npos) << (p ? p->why_not : "");
        fake_store old_runner;
        old_runner.down = os::errc::not_supported;
        auto ko = seam(old_runner);
        auto q = gitany::auth::place_token("work", "t", gitany::auth::Storage::automatic, false, ko);
        expect(q && q->why_not.find("okrun") != std::string::npos) << "a runner older than openkal 0.26.2 is named";
    };

    "keyring is strict: no keyring is an auth error that writes nothing, and names --storage vault"_test = [] {
        fake_store store;
        store.down = os::errc::again;
        auto k = seam(store);
        auto p = gitany::auth::place_token("work", "ghp_secret", gitany::auth::Storage::keyring, false, k);
        expect(fatal(!p.has_value()));
        expect(p.error().code == gitany::backend::ErrCode::Auth);
        expect(p.error().remedy.find("--storage vault") != std::string::npos) << p.error().remedy;
        expect(p.error().remedy.find("unlock") != std::string::npos) << p.error().remedy;
        expect(store.entries.empty() && store.puts == 0);
    };

    "GITANY_KEYRING=off: auto keeps a vault record and says so; keyring is refused; the store is not asked"_test = [] {
        fake_store store;
        auto k = seam(store);
        auto a = gitany::auth::place_token("work", "t", gitany::auth::Storage::automatic, true, k);
        expect(a && !a->in_keyring && a->why_not == "GITANY_KEYRING=off");
        auto b = gitany::auth::place_token("work", "t", gitany::auth::Storage::keyring, true, k);
        expect(!b && b.error().message.find("GITANY_KEYRING=off") != std::string::npos);
        expect(store.puts == 0 && store.entries.empty());
    };

    "vault is a vault record and asks the keyring nothing"_test = [] {
        fake_store store;
        store.down = os::errc::io;   // it would fail if it were asked
        auto k = seam(store);
        auto p = gitany::auth::place_token("work", "t", gitany::auth::Storage::vault, false, k);
        expect(p && !p->in_keyring && p->why_not.empty());
    };

    "a token is read from the env, then the file, then the keyring, then the config"_test = [] {
        fake_store store;
        store.entries["work.0000abcd"] = "from-keyring";
        auto k = seam(store);
        auto a = kept("work.0000abcd");
        a.token_env = "T";
        auto from_env = gitany::auth::resolve_token(a, [](std::string_view n) { return n == "T" ? std::optional<std::string>("from-env") : std::nullopt; }, k);
        expect(from_env && *from_env == "from-env");
        a.token_env.clear();
        auto from_keyring = gitany::auth::resolve_token(a, no_env, k);
        expect(from_keyring && *from_keyring == "from-keyring");
    };

    "a keyring that cannot be read is an auth error naming why and what to do, never another token"_test = [] {
        for (const auto c : {os::errc::again, os::errc::not_supported, os::errc::not_found}) {
            fake_store store;
            store.down = c;
            auto k = seam(store);
            auto t = gitany::auth::resolve_token(kept("work.0000abcd"), no_env, k);
            expect(fatal(!t.has_value()));
            expect(t.error().code == gitany::backend::ErrCode::Auth);
            expect(t.error().message.find("cannot be read now") != std::string::npos) << t.error().message;
            expect(t.error().remedy.find("GITANY_TOKEN_GITHUB") != std::string::npos) << t.error().remedy;
            expect(t.error().remedy.find("auth migrate --to vault") != std::string::npos) << t.error().remedy;
        }
    };

    "an entry the keyring does not have is the entry's problem: rotate puts one back"_test = [] {
        fake_store store;
        auto k = seam(store);
        auto t = gitany::auth::resolve_token(kept("work.0000abcd"), no_env, k);
        expect(fatal(!t.has_value()));
        expect(t.error().message.find("is not in the Secret Service (gitany/work.0000abcd)") != std::string::npos) << t.error().message;
        expect(t.error().remedy.find("gitany auth rotate work") != std::string::npos) << t.error().remedy;
    };

    "the config names the entry, not the token; a file that names both is refused, never guessed"_test = [] {
        gitany::config::Account a{.name = "work", .backend = "github", .token = "ghp_0123456789abcdef"};
        a.token_keyring = "work.0000abcd";
        std::string error;
        const auto text = gitany::config::add_account("", a, error);
        expect(error.empty()) << error;
        expect(text.find("token-keyring = 'work.0000abcd'") != std::string::npos) << text;
        expect(text.find("ghp_") == std::string::npos) << "the token's bytes are not in the file";
        expect(text.find("token-hint = 'cdef'") != std::string::npos) << text;
        const auto parsed = gitany::config::parse(text);
        expect(parsed.errors.empty() && parsed.accounts.size() == 1 && parsed.accounts[0].token_keyring == "work.0000abcd");

        const std::string both = "[[account]]\nname = 'w'\nplatform = 'github'\ntoken = 'ghp_x'\ntoken-keyring = 'w.00000000'\n";
        expect(!gitany::config::parse(both).errors.empty()) << "both lines are an error the reader states";
        const auto loaded = gitany::config::load(both, {});
        const auto it = std::ranges::find(loaded, std::string("w"), &gitany::config::Account::name);
        expect(fatal(it != loaded.end()));
        expect(it->store == gitany::config::TokenStore::ambiguous && it->token.empty());
        auto t = gitany::auth::resolve_token(*it, no_env);
        expect(!t && t.error().remedy.find("remove one of the two lines") != std::string::npos);
    };

    "naming the keyring's entry removes whatever named the token before"_test = [] {
        const std::string before = "[[account]]\nname = 'w'\nplatform = 'github'\ntoken = 'ga1.AAAA'\ntoken-hint = 'abcd'\nuser = 'me'\n";
        std::string error;
        const auto after = gitany::config::set_token_keyring(before, "w", "w.1234abcd", "", error, "wxyz");
        expect(error.empty()) << error;
        const auto parsed = gitany::config::parse(after);
        expect(fatal(parsed.accounts.size() == 1));
        expect(parsed.accounts[0].token_keyring == "w.1234abcd" && parsed.accounts[0].token.empty());
        expect(parsed.accounts[0].token_hint == "wxyz" && parsed.accounts[0].user == "me");
        const auto back = gitany::config::replace_token(after, "w", "ga1.BBBB", "", error, "wxyz");
        const auto again = gitany::config::parse(back);
        expect(again.accounts[0].token_keyring.empty() && again.accounts[0].token == "ga1.BBBB")
            << "a record replaces the reference";
    };
}};
