// gcm.hpp - GCM mode of operation (NIST SP 800-38D) on top of aes.hpp and
// ctr.hpp, header-only.
//
// Companion code for aes-gcm.md. Each function is one numbered object of
// SP 800-38D, written the way the standard writes it:
//
//   mul(x, y)                 X * Y in GF(2^128), Algorithm 1 (section 6.3)
//   ghash                     GHASH_H, Algorithm 2 (section 6.4), fed block by
//                             block; update() pads the last partial block
//                             with zero bits
//   gctr(k, icb, in, out, n)  GCTR_K, Algorithm 3 (section 6.5): CTR with inc_32
//   hash_subkey(k)            H = E_K(0^128), Algorithm 4 step 1
//   j0(h, iv, n)              the pre-counter block J0, Algorithm 4 step 2
//   s_value(h, a, na, c, nc)  S = GHASH_H(A || 0^v || C || 0^u ||
//                             [len(A)]_64 || [len(C)]_64), Algorithm 4 step 5
//   encrypt(...)              GCM-AE_K, Algorithm 4 (section 7.1)
//   decrypt(...)              GCM-AD_K, Algorithm 5 (section 7.2)
//
// Bit order: bit i of a block, i = 0..127, is bit 7 - i % 8 of byte i / 8,
// so the leftmost bit is the most significant bit of byte 0. GCM reads bit i
// as the coefficient of x^i, so byte 0 = 0x80 is the polynomial 1 and
// byte 15 = 0x01 is x^127.
//
//   aes k(key, 16);
//   gcm::encrypt(k, iv, 12, a, na, p, np, c, tag);        // 16-byte tag
//   bool ok = gcm::decrypt(k, iv, 12, a, na, c, np, tag, 16, p);
//
// Teaching code: mul() branches on bits of its operands, and in GHASH those
// depend on H, so the running time depends on the key (as for aes.hpp, see
// aes.md section 11). Real programs use OpenSSL.

#pragma once

#include "../../aes-ctr/code/ctr.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <stdexcept>

namespace gcm {

using block = aes::block;

// R = 11100001 || 0^120: x^128 = 1 + x + x^2 + x^7 modulo the GCM polynomial.
constexpr block r = {0xe1};

// len(P) <= 2^39 - 256 bits (section 5.2.1.1), so the 32-bit counter
// that starts at inc32(J0) never wraps back to J0.
constexpr std::uint64_t max_p_bytes = (std::uint64_t{1} << 36) - 32;

inline int bit(const block& b, int i) { return (b[i / 8] >> (7 - i % 8)) & 1; }

// V >> 1 moves bit i to bit i + 1: towards the end of the block.
inline void shift_right(block& v) {
    for (int i = 15; i > 0; --i)
        v[i] = static_cast<std::uint8_t>((v[i] >> 1) | (v[i - 1] << 7));
    v[0] >>= 1;
}

// Algorithm 1: Z_0 = 0, V_0 = Y; for i = 0..127, Z_(i+1) = Z_i ^ V_i when
// x_i = 1, and V_(i+1) = V_i >> 1, XORed with R when bit 127 of V_i is 1.
inline block mul(const block& x, const block& y) {
    block z{};
    block v = y;
    for (int i = 0; i < 128; ++i) {
        if (bit(x, i))
            for (int j = 0; j < 16; ++j)
                z[j] ^= v[j];
        const bool carry = bit(v, 127);
        shift_right(v);
        if (carry)
            for (int j = 0; j < 16; ++j)
                v[j] ^= r[j];
    }
    return z;
}

// [len(A)]_64 || [len(C)]_64: both lengths in bits, big-endian.
inline block lengths(std::uint64_t a_bytes, std::uint64_t c_bytes) {
    block b{};
    for (int i = 0; i < 8; ++i) {
        b[7 - i] = static_cast<std::uint8_t>((a_bytes * 8) >> (8 * i));
        b[15 - i] = static_cast<std::uint8_t>((c_bytes * 8) >> (8 * i));
    }
    return b;
}

// Algorithm 2: Y_0 = 0^128, Y_i = (Y_(i-1) ^ X_i) * H. on_block, when set,
// sees each input block X_i and the new state Y_i.
struct ghash {
    block h{};
    block y{};
    std::function<void(const block& x, const block& y)> on_block;

    explicit ghash(const block& hash_subkey) : h(hash_subkey) {}

    void block_in(const block& x) {
        for (int j = 0; j < 16; ++j)
            y[j] ^= x[j];
        y = mul(y, h);
        if (on_block)
            on_block(x, y);
    }

    // The bytes as whole blocks; a partial last block gets zero bits up to
    // 128, the 0^v and 0^u of Algorithm 4 step 5.
    void update(const std::uint8_t* data, std::size_t len) {
        for (std::size_t done = 0; done < len; done += 16) {
            block x{};
            for (std::size_t j = 0; j < 16 && done + j < len; ++j)
                x[j] = data[done + j];
            block_in(x);
        }
    }
};

inline block hash_subkey(const aes& k) { return k.encrypt(block{}); }

// Algorithm 3: GCTR_K(ICB, X) is CTR from ICB with inc_32 (aes-ctr.md).
inline void gctr(const aes& k, const block& icb, const std::uint8_t* in, std::uint8_t* out,
                 std::size_t len) {
    ctr::xor_stream(k, icb, in, out, len, ctr::inc32);
}

// Algorithm 4 step 2: IV || 0^31 || 1 for a 96-bit IV, otherwise
// GHASH_H(IV || 0^(s+64) || [len(IV)]_64).
inline block j0(const block& h, const std::uint8_t* iv, std::size_t iv_len) {
    if (iv_len == 0)
        throw std::invalid_argument("gcm: the IV must be at least 1 byte");
    block j{};
    if (iv_len == 12) {
        for (int i = 0; i < 12; ++i)
            j[i] = iv[i];
        j[15] = 1;
        return j;
    }
    ghash g(h);
    g.update(iv, iv_len);
    g.block_in(lengths(0, iv_len));
    return g.y;
}

// Algorithm 4 step 5.
inline block s_value(const block& h, const std::uint8_t* a, std::size_t a_len,
                     const std::uint8_t* c, std::size_t c_len) {
    ghash g(h);
    g.update(a, a_len);
    g.update(c, c_len);
    g.block_in(lengths(a_len, c_len));
    return g.y;
}

// Section 5.2.1.2: t is 128, 120, 112, 104 or 96 bits, or 64 or 32 bits
// for the applications of Appendix C.
inline bool tag_len_allowed(std::size_t t_bytes) {
    return (t_bytes >= 12 && t_bytes <= 16) || t_bytes == 8 || t_bytes == 4;
}

// Compares all n bytes whatever the first difference is (hmac.md section 7).
inline bool tags_equal(const std::uint8_t* a, const std::uint8_t* b, std::size_t n) {
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < n; ++i)
        diff |= a[i] ^ b[i];
    return diff == 0;
}

// T = MSB_t(GCTR_K(J0, S)) = MSB_t(E_K(J0) ^ S): steps 5-6 of Algorithm 4.
inline void make_tag(const aes& k, const block& j, const block& h, const std::uint8_t* a,
                     std::size_t a_len, const std::uint8_t* c, std::size_t c_len,
                     std::uint8_t* tag, std::size_t t_len) {
    const block s = s_value(h, a, a_len, c, c_len);
    block full{};
    gctr(k, j, s.data(), full.data(), 16);
    for (std::size_t i = 0; i < t_len; ++i)
        tag[i] = full[i];
}

// Algorithm 4: C = GCTR_K(inc_32(J0), P), then the tag over A and C.
inline void encrypt(const aes& k, const std::uint8_t* iv, std::size_t iv_len,
                    const std::uint8_t* a, std::size_t a_len, const std::uint8_t* p,
                    std::size_t p_len, std::uint8_t* c, std::uint8_t* tag,
                    std::size_t t_len = 16) {
    if (!tag_len_allowed(t_len))
        throw std::invalid_argument("gcm: tag length not allowed by SP 800-38D 5.2.1.2");
    if (p_len > max_p_bytes)
        throw std::invalid_argument("gcm: plaintext longer than 2^39 - 256 bits");
    const block h = hash_subkey(k);
    const block j = j0(h, iv, iv_len);
    block icb = j;
    ctr::inc32(icb);
    gctr(k, icb, p, c, p_len);
    make_tag(k, j, h, a, a_len, c, p_len, tag, t_len);
}

// Algorithm 5: FAIL (false) when a length is not supported or the tag
// differs. t_len is the tag length t fixed for the key, not a length read
// from the message. The plaintext is written only after the tag matched.
inline bool decrypt(const aes& k, const std::uint8_t* iv, std::size_t iv_len,
                    const std::uint8_t* a, std::size_t a_len, const std::uint8_t* c,
                    std::size_t c_len, const std::uint8_t* tag, std::size_t t_len,
                    std::uint8_t* p) {
    if (iv_len == 0 || !tag_len_allowed(t_len) || c_len > max_p_bytes)
        return false;
    const block h = hash_subkey(k);
    const block j = j0(h, iv, iv_len);
    std::uint8_t expected[16];
    make_tag(k, j, h, a, a_len, c, c_len, expected, t_len);
    if (!tags_equal(expected, tag, t_len))
        return false;
    block icb = j;
    ctr::inc32(icb);
    gctr(k, icb, c, p, c_len);
    return true;
}

}  // namespace gcm
