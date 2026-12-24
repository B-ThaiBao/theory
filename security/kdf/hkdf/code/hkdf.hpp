// hkdf.hpp - HKDF (RFC 5869 section 2), header-only.
//
// Companion code for hkdf.md. HKDF is two HMAC steps, so it is built on
// ../../../hash/hmac/code/hmac.hpp and runs on the hash classes of the SHA
// notes (sha1, sha256, sha384, sha512):
//
//     #include "../../hash/sha/sha256/code/sha256.hpp"
//     #include "code/hkdf.hpp"
//     const hkdf_hash sha = hkdf_hash_of<sha256>();
//     const bytes prk = hkdf_extract(sha, salt, ikm);
//     const auto okm = hkdf_expand(sha, prk, info, 42);
//
//     PRK  = HMAC(salt, IKM)
//     T(i) = HMAC(PRK, T(i-1) | info | i), T(0) empty, i one octet
//     OKM  = first L octets of T(1) | T(2) | ... | T(N), N = ceil(L / HashLen)
//
// hkdf_expand_steps() keeps the message and the output of every HMAC call.

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "../../../hash/hmac/code/hmac.hpp"

// HMAC needs the block size of the hash, HKDF needs its output length.
struct hkdf_hash {
    hash_func h;
    std::size_t block_size;
    std::size_t hash_len;
};

template <class Hash>
hkdf_hash hkdf_hash_of() {
    return {hash_of<Hash>(), Hash::block_size, Hash::digest_size};
}

// Section 2.2: the salt is the HMAC key, IKM the message. An empty salt
// stands for "not provided", which the RFC replaces by HashLen zero octets.
inline bytes hkdf_extract(const hkdf_hash& hf, const bytes& salt, const bytes& ikm) {
    const bytes key = salt.empty() ? bytes(hf.hash_len, 0x00) : salt;
    return hmac(hf.h, hf.block_size, key, ikm);
}

// One HMAC call of HKDF-Expand: msg = T(i-1) | info | i, t = T(i).
struct expand_block {
    bytes msg;
    bytes t;
};

// Section 2.3. The counter i is one octet, so N <= 255, and PRK must be at
// least HashLen octets; otherwise there is no output.
inline std::optional<std::vector<expand_block>> hkdf_expand_steps(const hkdf_hash& hf, const bytes& prk,
                                                                  const bytes& info, std::size_t len) {
    const std::size_t n = (len + hf.hash_len - 1) / hf.hash_len;
    if (n > 255 || prk.size() < hf.hash_len)
        return std::nullopt;
    std::vector<expand_block> blocks;
    bytes prev;
    for (std::size_t i = 1; i <= n; ++i) {
        expand_block b;
        b.msg = prev;
        b.msg.insert(b.msg.end(), info.begin(), info.end());
        b.msg.push_back(static_cast<std::uint8_t>(i));
        b.t = hmac(hf.h, hf.block_size, prk, b.msg);
        prev = b.t;
        blocks.push_back(b);
    }
    return blocks;
}

inline std::optional<bytes> hkdf_expand(const hkdf_hash& hf, const bytes& prk, const bytes& info,
                                        std::size_t len) {
    const auto blocks = hkdf_expand_steps(hf, prk, info, len);
    if (!blocks)
        return std::nullopt;
    bytes okm;
    for (const expand_block& b : *blocks)
        okm.insert(okm.end(), b.t.begin(), b.t.end());
    okm.resize(len);
    return okm;
}

// Extract, then Expand.
inline std::optional<bytes> hkdf(const hkdf_hash& hf, const bytes& salt, const bytes& ikm, const bytes& info,
                                 std::size_t len) {
    return hkdf_expand(hf, hkdf_extract(hf, salt, ikm), info, len);
}
