// gitany.sha256 — the digest gitany verifies assets with, by Mbed TLS.
//
// The arithmetic is `compat.mbedtls` through `mcpplibs.mwrap.mbedtls` (the wrap
// opened from this work); this module is the shape gitany uses it in: one call,
// a 32-byte array, lowercase hex.

export module gitany.sha256;

import std;
import mcpplibs.mwrap.mbedtls.sha1;
import mcpplibs.mwrap.mbedtls.sha256;

export namespace gitany::sha256 {

struct Digest {
    std::array<std::uint8_t, 32> bytes;

    std::string hex() const {
        static constexpr char digits[] = "0123456789abcdef";
        std::string out;
        out.reserve(64);
        for (auto b : bytes) {
            out.push_back(digits[b >> 4]);
            out.push_back(digits[b & 0x0F]);
        }
        return out;
    }
};

// FIPS 180-4 SHA-256 of `data`. Throws `std::runtime_error` with Mbed TLS's
// code should the library refuse the input (it does not, for any size).
inline Digest hash(std::string_view data) {
    // Mbed TLS reads through the pointer even for an empty input, and a
    // default-constructed string_view has none: give it one.
    static constexpr unsigned char empty[1]{};
    const auto* input = data.empty() ? empty : reinterpret_cast<const unsigned char*>(data.data());
    Digest d{};
    if (const int rc = ::mbedtls_sha256(input, data.size(), d.bytes.data(), 0); rc != 0) {
        throw std::runtime_error(std::format("mbedtls_sha256: {}", rc));
    }
    return d;
}

// The digest of a file, read 1 MiB at a time: an asset of any size is hashed
// without holding it. Empty when the file cannot be read to its end.
inline std::optional<Digest> hash_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    ::mbedtls_sha256_context ctx;
    ::mbedtls_sha256_init(&ctx);
    Digest d{};
    bool   ok = ::mbedtls_sha256_starts(&ctx, 0) == 0;
    std::vector<char> slice(1 << 20);
    while (ok && in) {
        in.read(slice.data(), static_cast<std::streamsize>(slice.size()));
        const auto got = in.gcount();
        if (got > 0) ok = ::mbedtls_sha256_update(&ctx, reinterpret_cast<const unsigned char*>(slice.data()), static_cast<std::size_t>(got)) == 0;
    }
    ok = ok && in.eof() && ::mbedtls_sha256_finish(&ctx, d.bytes.data()) == 0;
    ::mbedtls_sha256_free(&ctx);
    if (!ok) return std::nullopt;
    return d;
}

// The id git gives a file's bytes (a blob): SHA-1 of "blob <size>\0" and the
// bytes, lowercase hex. What the platforms' contents APIs call a file's `sha`
// (measured 2026-12-04 on GitHub, GitCode and Gitee): a put compares with it
// and sends nothing when the bytes are already there.
inline std::string git_blob_id(std::string_view bytes) {
    std::string framed = std::format("blob {}", bytes.size());
    framed.push_back('\0');
    framed.append(bytes);
    std::array<std::uint8_t, 20> out{};
    if (::mbedtls_sha1(reinterpret_cast<const unsigned char*>(framed.data()), framed.size(), out.data()) != 0)
        throw std::runtime_error("mbedtls_sha1 failed");
    static constexpr char digits[] = "0123456789abcdef";
    std::string hex;
    for (auto b : out) {
        hex.push_back(digits[b >> 4]);
        hex.push_back(digits[b & 0x0F]);
    }
    return hex;
}

} // namespace gitany::sha256
