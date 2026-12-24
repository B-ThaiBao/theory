// hmac.hpp - HMAC (RFC 2104 section 2, FIPS 198-1 section 4), header-only.
//
// Companion code for hmac.md. The hash function is a parameter, so the same
// code computes HMAC-SHA-1, HMAC-SHA-256, HMAC-SHA-384 and HMAC-SHA-512 with
// the classes sha1, sha256, sha384 and sha512 in ../../sha/:
//
//     #include "../sha/sha256/code/sha256.hpp"
//     #include "code/hmac.hpp"
//     const bytes tag = hmac(hash_of<sha256>(), sha256::block_size, key, msg);
//
//     HMAC(K, m) = H((K0 ^ opad) || H((K0 ^ ipad) || m))
//
// hmac_steps() keeps every intermediate value. hmac_precomputed compresses the
// two key blocks once per key, as OpenSSL's HMAC_CTX does with i_ctx and o_ctx.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

using bytes = std::vector<std::uint8_t>;

// A hash is "bytes in, digest out".
using hash_func = std::function<bytes(const bytes&)>;

// hash_func for a class with a static hash(data, len), such as sha256.
template <class Hash>
hash_func hash_of() {
    return [](const bytes& data) {
        const auto d = Hash::hash(data.data(), data.size());
        return bytes(d.begin(), d.end());
    };
}

constexpr std::uint8_t ipad = 0x36;
constexpr std::uint8_t opad = 0x5c;

// K0, the key as exactly one block (FIPS 198-1 section 4, steps 1-3): a key
// longer than the block is replaced by its hash, then zeros are appended.
inline bytes hmac_k0(const hash_func& h, std::size_t block_size, const bytes& key) {
    bytes k0 = key.size() > block_size ? h(key) : key;
    k0.resize(block_size, 0x00);
    return k0;
}

// K0 ^ pad: the first block of the inner (ipad) or the outer (opad) hash.
inline bytes key_block(const bytes& k0, std::uint8_t pad) {
    bytes block = k0;
    for (auto& b : block)
        b ^= pad;
    return block;
}

struct hmac_trace {
    bytes k0;     // the key as one block
    bytes inner;  // H((K0 ^ ipad) || msg), never sent
    bytes tag;    // H((K0 ^ opad) || inner)
};

inline hmac_trace hmac_steps(const hash_func& h, std::size_t block_size, const bytes& key,
                             const bytes& msg) {
    hmac_trace t;
    t.k0 = hmac_k0(h, block_size, key);
    bytes inner_in = key_block(t.k0, ipad);
    inner_in.insert(inner_in.end(), msg.begin(), msg.end());
    t.inner = h(inner_in);
    bytes outer_in = key_block(t.k0, opad);
    outer_in.insert(outer_in.end(), t.inner.begin(), t.inner.end());
    t.tag = h(outer_in);
    return t;
}

inline bytes hmac(const hash_func& h, std::size_t block_size, const bytes& key, const bytes& msg) {
    return hmac_steps(h, block_size, key, msg).tag;
}

// HMAC for one key and many messages. The constructor compresses the two key
// blocks. tag() starts from copies of those states, so a message costs only
// the blocks of msg and of the inner digest. Hash needs update(), finish()
// and a copy constructor, as sha1, sha256, sha384 and sha512 have.
template <class Hash>
class hmac_precomputed {
public:
    explicit hmac_precomputed(const bytes& key) {
        const bytes k0 = hmac_k0(hash_of<Hash>(), Hash::block_size, key);
        const bytes in = key_block(k0, ipad), out = key_block(k0, opad);
        inner_start.update(in.data(), in.size());
        outer_start.update(out.data(), out.size());
    }

    bytes tag(const bytes& msg) const {
        Hash inner = inner_start;
        inner.update(msg.data(), msg.size());
        const auto d = inner.finish();
        Hash outer = outer_start;
        outer.update(d.data(), d.size());
        const auto t = outer.finish();
        return bytes(t.begin(), t.end());
    }

    Hash inner_start;  // state after the block K0 ^ ipad
    Hash outer_start;  // state after the block K0 ^ opad
};

// Tag comparison whose running time does not depend on where the tags
// differ: every byte pair is read, the differences are ORed together and
// tested once at the end. The volatile reads stop the compiler from turning
// the loop into an early exit, as in the C version of OpenSSL's CRYPTO_memcmp.
inline bool tags_equal(const bytes& a, const bytes& b) {
    if (a.size() != b.size())
        return false;
    const volatile std::uint8_t* x = a.data();
    const volatile std::uint8_t* y = b.data();
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        diff |= x[i] ^ y[i];
    return diff == 0;
}
