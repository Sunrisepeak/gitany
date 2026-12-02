// gitany.sha256 — the digest gitany verifies assets with, by Mbed TLS.
//
// The arithmetic is `compat.mbedtls` through `mcpplibs.mwrap.mbedtls` (the wrap
// opened from this work); this module is the shape gitany uses it in: one call,
// a 32-byte array, lowercase hex.

export module gitany.sha256;

import std;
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

} // namespace gitany::sha256
