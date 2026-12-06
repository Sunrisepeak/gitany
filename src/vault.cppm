// gitany.vault — the token in the config file is never the token's bytes (design §6.4).
//
// Why: a 0600 file stops other users, not `grep -r ghp_ ~`, a secret scanner,
// a config pasted into an issue, a dotfiles sync. A record is
//
//     ga<g>.<base64(nonce[12] | tag[2] | body[n])>
//
// g is the generation: it selects a frozen mapping table (readers support every
// generation up to their own; a new transform or derivation is a new
// generation, never an edit of an old one). The nonce is random per record and
// selects one of four length-preserving transforms through a hash seeded with
// the install key, so the file names no algorithm and the same token never
// writes the same bytes twice. The tag is two bytes of xxh32(token): a lost or
// changed key becomes an error here, not garbage sent to a platform. Standard
// base64 has no `_` or `-`, which every well-known token prefix has, so no
// record can match a prefix scanner. This is obfuscation against reading the
// file, not encryption against someone holding the file and this source.

module;

export module gitany.vault;

import std;
import mcpplibs.mwrap.xxhash;
import mcpplibs.os.keyring;
import mcpplibs.os.platform;
import mcpplibs.os.random;
import gitany.backend;
namespace os = mcpplibs::os;

export namespace gitany::vault {

inline constexpr std::string_view marker      = "ga";
inline constexpr int               generation = 1;
inline constexpr std::size_t       key_bytes   = 32;
inline constexpr std::size_t       nonce_bytes = 12;
inline constexpr std::size_t       tag_bytes   = 2;
using Key = std::array<std::byte, key_bytes>;

// Bytes from the operating system's generator, through mcpplibs.os.random:
// BCryptGenRandom on Windows, getrandom(2) on Linux, /dev/urandom on macOS,
// openkal.random in an image. False when none answers — nothing here falls
// back to a clock.
inline bool random_bytes(std::span<std::byte> out) { return static_cast<bool>(os::random::fill(out)); }

// --- base64 (standard alphabet: no `_`, no `-`) ---------------------------------

namespace detail {

inline constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

inline std::string b64(std::span<const std::byte> in) {
    std::string out;
    out.reserve((in.size() + 2) / 3 * 4);
    std::size_t i = 0;
    const auto at = [&](std::size_t k) { return static_cast<unsigned char>(in[k]); };
    while (i + 2 < in.size()) {
        const auto v = (at(i) << 16) | (at(i + 1) << 8) | at(i + 2);
        out.push_back(alphabet[(v >> 18) & 63]);
        out.push_back(alphabet[(v >> 12) & 63]);
        out.push_back(alphabet[(v >> 6) & 63]);
        out.push_back(alphabet[v & 63]);
        i += 3;
    }
    if (i + 1 == in.size()) {
        const auto v = at(i) << 16;
        out.push_back(alphabet[(v >> 18) & 63]);
        out.push_back(alphabet[(v >> 12) & 63]);
        out.append("==");
    } else if (i + 2 == in.size()) {
        const auto v = (at(i) << 16) | (at(i + 1) << 8);
        out.push_back(alphabet[(v >> 18) & 63]);
        out.push_back(alphabet[(v >> 12) & 63]);
        out.push_back(alphabet[(v >> 6) & 63]);
        out.push_back('=');
    }
    return out;
}

inline int b64_value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

inline std::optional<std::vector<std::byte>> unb64(std::string_view in) {
    if (in.size() % 4 != 0) return std::nullopt;
    std::vector<std::byte> out;
    out.reserve(in.size() / 4 * 3);
    for (std::size_t i = 0; i < in.size(); i += 4) {
        int v[4];
        std::size_t pad = 0;
        for (std::size_t k = 0; k < 4; ++k) {
            const char c = in[i + k];
            if (c == '=' && i + 4 == in.size() && k >= 2) {
                v[k] = 0;
                ++pad;
                continue;
            }
            v[k] = b64_value(c);
            if (v[k] < 0) return std::nullopt;
        }
        const auto word = (v[0] << 18) | (v[1] << 12) | (v[2] << 6) | v[3];
        out.push_back(static_cast<std::byte>((word >> 16) & 0xFF));
        if (pad < 2) out.push_back(static_cast<std::byte>((word >> 8) & 0xFF));
        if (pad < 1) out.push_back(static_cast<std::byte>(word & 0xFF));
    }
    return out;
}

// --- the keystream ---------------------------------------------------------------

// One buffer per record: nonce || key || domain, then the block index (8 bytes,
// little-endian) overwritten per word. Every keystream word is xxh64 of that.
class stream {
    std::vector<std::uint8_t> buf_;

public:
    stream(std::span<const std::byte> nonce, std::span<const std::byte> key, std::uint8_t domain) {
        buf_.reserve(nonce.size() + key.size() + 1 + 8);
        for (auto b : nonce) buf_.push_back(std::to_integer<std::uint8_t>(b));
        for (auto b : key) buf_.push_back(std::to_integer<std::uint8_t>(b));
        buf_.push_back(domain);
        buf_.resize(buf_.size() + 8);
    }
    // Word i of the keystream: xxh64 of the buffer with i in its last 8 bytes.
    std::uint64_t word(std::size_t i) {
        for (std::size_t k = 0; k < 8; ++k) buf_[buf_.size() - 8 + k] = static_cast<std::uint8_t>((i >> (8 * k)) & 0xFF);
        return XXH64(buf_.data(), buf_.size(), 0);
    }
    // Byte k of the keystream: byte (k % 8) of word (k / 8).
    std::uint8_t byte(std::size_t k) { return static_cast<std::uint8_t>(word(k / 8) >> (8 * (k % 8))); }
};

inline std::uint64_t seed_hash(std::span<const std::byte> nonce, std::span<const std::byte> key) {
    std::vector<std::uint8_t> buf;
    buf.reserve(nonce.size() + key.size());
    for (auto b : nonce) buf.push_back(std::to_integer<std::uint8_t>(b));
    for (auto b : key) buf.push_back(std::to_integer<std::uint8_t>(b));
    return XXH64(buf.data(), buf.size(), 0);
}

} // namespace detail

// --- the four transforms (length-preserving) --------------------------------------

enum class algo : std::uint8_t { xor_stream = 0, permute_xor = 1, add_rotate = 2, nibble_xor = 3 };
inline constexpr std::size_t algo_count = 4;

// Which transform a record uses: a hash of nonce and key, never written down.
// With the key in the hash the file alone does not reveal it.
inline algo select(std::span<const std::byte> nonce, std::span<const std::byte> key) {
    return static_cast<algo>(detail::seed_hash(nonce, key) % algo_count);
}

namespace detail {

inline std::uint8_t rotl8(std::uint8_t v, unsigned n) { return n == 0 ? v : static_cast<std::uint8_t>((v << n) | (v >> (8 - n))); }
inline std::uint8_t rotr8(std::uint8_t v, unsigned n) { return n == 0 ? v : static_cast<std::uint8_t>((v >> n) | (v << (8 - n))); }
inline std::uint8_t swapnib(std::uint8_t v) { return static_cast<std::uint8_t>((v >> 4) | (v << 4)); }

// Fisher–Yates from a second keystream (domain 1): for i = n-1 … 1, j = ks[i] % (i+1).
inline void permute(std::vector<std::uint8_t>& v, stream& ks, bool forward) {
    const auto n = static_cast<std::size_t>(v.size());
    if (n < 2) return;
    if (forward) {
        for (std::size_t i = n - 1; i >= 1; --i) {
            const auto j = static_cast<std::size_t>(ks.word(i) % (i + 1));
            std::swap(v[i], v[j]);
        }
    } else {
        for (std::size_t i = 1; i < n; ++i) {
            const auto j = static_cast<std::size_t>(ks.word(i) % (i + 1));
            std::swap(v[i], v[j]);
        }
    }
}

inline std::vector<std::uint8_t> forward(std::span<const std::uint8_t> t, std::span<const std::byte> nonce,
                                         std::span<const std::byte> key, algo a) {
    detail::stream ks(nonce, key, 0), ks2(nonce, key, 1);
    std::vector<std::uint8_t> v(t.begin(), t.end());
    switch (a) {
    case algo::xor_stream:
        for (std::size_t i = 0; i < v.size(); ++i) v[i] ^= ks.byte(i);
        break;
    case algo::permute_xor:
        for (std::size_t i = 0; i < v.size(); ++i) v[i] ^= ks.byte(i);
        permute(v, ks2, true);
        break;
    case algo::add_rotate:
        for (std::size_t i = 0; i < v.size(); ++i) v[i] = rotl8(static_cast<std::uint8_t>(v[i] + ks.byte(i)), ks2.byte(i) & 7);
        break;
    case algo::nibble_xor:
        for (std::size_t i = 0; i < v.size(); ++i) v[i] = static_cast<std::uint8_t>(swapnib(static_cast<std::uint8_t>(v[i] ^ ks.byte(i))) ^ 0xA5);
        break;
    }
    return v;
}

inline std::vector<std::uint8_t> inverse(std::span<const std::uint8_t> b, std::span<const std::byte> nonce,
                                         std::span<const std::byte> key, algo a) {
    detail::stream ks(nonce, key, 0), ks2(nonce, key, 1);
    std::vector<std::uint8_t> v(b.begin(), b.end());
    switch (a) {
    case algo::xor_stream:
        for (std::size_t i = 0; i < v.size(); ++i) v[i] ^= ks.byte(i);
        break;
    case algo::permute_xor:
        permute(v, ks2, false);
        for (std::size_t i = 0; i < v.size(); ++i) v[i] ^= ks.byte(i);
        break;
    case algo::add_rotate:
        for (std::size_t i = 0; i < v.size(); ++i) v[i] = static_cast<std::uint8_t>(rotr8(v[i], ks2.byte(i) & 7) - ks.byte(i));
        break;
    case algo::nibble_xor:
        for (std::size_t i = 0; i < v.size(); ++i) v[i] = static_cast<std::uint8_t>(swapnib(static_cast<std::uint8_t>(v[i] ^ 0xA5)) ^ ks.byte(i));
        break;
    }
    return v;
}

inline std::vector<std::uint8_t> to_u8(std::span<const std::byte> v) {
    std::vector<std::uint8_t> out(v.size());
    for (std::size_t i = 0; i < v.size(); ++i) out[i] = std::to_integer<std::uint8_t>(v[i]);
    return out;
}

inline std::uint16_t tag_of(std::string_view plain) {
    static constexpr char empty[1]{};
    const void* p = plain.empty() ? empty : plain.data();
    return static_cast<std::uint16_t>(XXH32(p, plain.size(), 0) >> 16);
}

} // namespace detail

// --- records -------------------------------------------------------------------------

// `ga<g>.` — a vault record of generation g, or nothing.
inline bool is_record(std::string_view value) {
    if (!value.starts_with(marker)) return false;
    const auto dot = value.find('.');
    if (dot == std::string_view::npos || dot == marker.size()) return false;
    for (std::size_t i = marker.size(); i < dot; ++i)
        if (value[i] < '0' || value[i] > '9') return false;
    return true;
}

inline int record_generation(std::string_view record) {
    if (!is_record(record)) return -1;
    const auto dot = record.find('.');
    int g = 0;
    for (std::size_t i = marker.size(); i < dot; ++i) g = g * 10 + (record[i] - '0');
    return g;
}

// The record for `plain` under a given nonce and transform: what the random
// form below picks, and what the pinned vectors of the tests name.
inline std::string encode(std::string_view plain, std::span<const std::byte> key, std::span<const std::byte> nonce,
                          algo which) {
    const auto body = detail::forward(
        detail::to_u8(std::span<const std::byte>(reinterpret_cast<const std::byte*>(plain.data()), plain.size())),
        nonce, key, which);
    std::vector<std::byte> bytes(nonce.begin(), nonce.end());
    const auto tag = detail::tag_of(plain);
    bytes.push_back(static_cast<std::byte>((tag >> 8) & 0xFF));
    bytes.push_back(static_cast<std::byte>(tag & 0xFF));
    for (auto b : body) bytes.push_back(static_cast<std::byte>(b));
    return std::format("{}{}.{}", marker, generation, detail::b64(bytes));
}

// The record for `plain`: a fresh nonce, the transform that nonce selects.
backend::Result<std::string> encode(std::string_view plain, std::span<const std::byte> key) {
    std::array<std::byte, nonce_bytes> nonce{};
    if (!random_bytes(nonce))
        return std::unexpected(backend::Error{backend::ErrCode::Config, "the system gave no random bytes for the token record",
                                              "check the OS entropy source (getrandom / BCryptGenRandom)"});
    return encode(plain, key, nonce, select(nonce, key));
}

// The token behind a record, or why there is none: a generation this build
// does not know, a record too short to hold its header, bytes that are not
// base64, or a tag that does not match — the key file is missing or changed.
backend::Result<std::string> decode(std::string_view record, std::span<const std::byte> key) {
    const int g = record_generation(record);
    if (g < 0)
        return std::unexpected(backend::Error{backend::ErrCode::Config, "not a vault record", "this is a bug: a plain token was handed to the vault"});
    if (g > generation)
        return std::unexpected(backend::Error{backend::ErrCode::Config,
                                              std::format("record 'ga{}.' needs a newer gitany (this build reads ga{})", g, generation),
                                              "upgrade gitany"});
    const auto dot   = record.find('.');
    auto       bytes = detail::unb64(record.substr(dot + 1));
    if (!bytes || bytes->size() < nonce_bytes + tag_bytes)
        return std::unexpected(backend::Error{backend::ErrCode::Config, "record is truncated or not base64",
                                              "run `gitany auth add <name> --token-stdin` again"});
    const std::span<const std::byte> all(bytes->data(), bytes->size());
    const std::span<const std::byte> nonce = all.first(nonce_bytes);
    const std::span<const std::byte> body  = all.subspan(nonce_bytes + tag_bytes);
    const auto want = static_cast<std::uint16_t>((std::to_integer<unsigned>(all[nonce_bytes]) << 8) |
                                                 std::to_integer<unsigned>(all[nonce_bytes + 1]));
    const auto plain = detail::inverse(detail::to_u8(body), nonce, key, select(nonce, key));
    const std::string_view text(reinterpret_cast<const char*>(plain.data()), plain.size());
    if (detail::tag_of(text) != want)
        return std::unexpected(backend::Error{backend::ErrCode::Config,
                                              "record does not decode with this key (the key file is missing or changed)",
                                              "run `gitany auth add <name> --token-stdin` again"});
    return std::string(text);
}

// --- the system's keyring (gitany#26) ------------------------------------------------
//
// A token gitany is given to keep is kept, where the system has one, by the
// system's store of secrets --- the Keychain, Credential Manager, the Secret
// Service --- encrypted at rest and opened with the user's session, which a
// record in the config file is not (a record is obfuscation, above). The config
// then holds a reference, `token-keyring = "<ref>"`: the account part of the
// secret's name under the service "gitany", made of the account's name and
// eight random hexadecimal digits, so that two homes of one user (GITANY_HOME,
// a test's, an agent's) never write over each other's tokens, and a rename
// keeps the reference.
//
// The calls go through this seam: the program's are mcpplibs.os.keyring's
// (openkal.secret beneath: nothing waits for a person), and a unit test gives a
// store of its own in memory. No test reads or writes a real store.

inline constexpr std::string_view keyring_service = "gitany";

struct Keyring {
    std::function<os::result<os::keyring::store>()>                                available;
    std::function<os::result<void>(std::string_view ref, std::string_view token)> put;
    std::function<os::result<os::keyring::secret>(std::string_view ref)>           get;
    std::function<os::result<std::size_t>(std::string_view ref)>                   length;
    std::function<os::result<void>(std::string_view ref)>                          remove;
};

inline Keyring system_keyring() {
    namespace kr = os::keyring;
    return Keyring{
        [] { return kr::available(); },
        [](std::string_view ref, std::string_view token) { return kr::put({keyring_service, ref}, token); },
        [](std::string_view ref) { return kr::get({keyring_service, ref}); },
        [](std::string_view ref) { return kr::length({keyring_service, ref}); },
        [](std::string_view ref) { return kr::remove({keyring_service, ref}); },
    };
}

// The store this system keeps, by its system's name, whether or not it is
// there now: what a sentence about it names.
inline std::string_view keyring_name() {
    switch (os::host()) {
    case os::platform::macos:   return os::keyring::name(os::keyring::store::keychain);
    case os::platform::windows: return os::keyring::name(os::keyring::store::credential_manager);
    case os::platform::linux:   return os::keyring::name(os::keyring::store::secret_service);
    default:                    return "the system's keyring";
    }
}

// A new reference for an account: its name (cut at 200 bytes, on a character's
// boundary), a dot, eight random hexadecimal digits. Empty when the system gave
// no random bytes.
inline std::string new_keyring_ref(std::string_view account) {
    std::array<std::byte, 4> r{};
    if (!random_bytes(r)) return {};
    std::size_t cut = std::min<std::size_t>(account.size(), 200);
    while (cut > 0 && cut < account.size() && (static_cast<unsigned char>(account[cut]) & 0xC0) == 0x80) --cut;
    std::string ref(account.substr(0, cut));
    if (ref.empty()) ref = "account";
    ref += '.';
    constexpr char hex[] = "0123456789abcdef";
    for (auto b : r) {
        const auto v = std::to_integer<unsigned>(b);
        ref += hex[v >> 4];
        ref += hex[v & 15];
    }
    return ref;
}

} // namespace gitany::vault
