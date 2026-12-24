// ccm.hpp - CCM mode of operation (NIST SP 800-38C) on top of aes.hpp and
// ctr.hpp, header-only.
//
// Companion code for aes-ccm.md. Each function is one object of SP 800-38C,
// with the formatting and counter generation functions of its Appendix A:
//
//   params_ok(n, t)                 length conditions of Appendix A.1
//   p_fits(n, p)                    p < 2^(8q), Appendix A.1
//   b0(nonce, n, a, p, t)           the first block B0, Appendix A.2.1
//   a_encoding(a)                   the 2, 6 or 10 octets that encode a, A.2.2
//   format(nonce, n, a, ..., t)     B0 B1 ... Br, Appendix A.2
//   counter(nonce, n, i)            the counter block Ctr_i, Appendix A.3
//   cbc_mac(k, b)                   Y_r, steps 2-3 of section 6.1
//   ctr_crypt(k, nonce, n, ...)     XOR with S_1 S_2 ..., steps 5-8 of 6.1
//   encrypt(...)                    generation-encryption, section 6.1
//   decrypt(...)                    decryption-verification, section 6.2
//
// Lengths are in octets: n of the nonce N, a of the associated data A, p of
// the payload P, t of the MAC T, and q = 15 - n of the length field Q.
//
//   aes k(key, 16);
//   ccm::encrypt(k, nonce, 12, a, na, p, np, c, 16);     // c: np + 16 bytes
//   bool ok = ccm::decrypt(k, nonce, 12, a, na, c, np + 16, 16, p);
//
// Teaching code: aes.hpp is not constant-time (aes.md section 11). Real
// programs use OpenSSL.

#pragma once

#include "../../aes-gcm/code/gcm.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <vector>

namespace ccm {

using block = aes::block;
using bytes = std::vector<std::uint8_t>;

// t in {4, 6, ..., 16} and n in {7, ..., 13}, so q = 15 - n is in {2, ..., 8}.
inline bool params_ok(std::size_t n, std::size_t t) {
    return n >= 7 && n <= 13 && t >= 4 && t <= 16 && t % 2 == 0;
}

// p must fit in the q octets of Q.
inline bool p_fits(std::size_t n, std::uint64_t p) {
    const std::size_t q = 15 - n;
    return q >= 8 || p < (std::uint64_t{1} << (8 * q));
}

// Flags = 0 | Adata | [(t-2)/2]_3 | [q-1]_3, then N, then Q = [p]_8q.
inline block b0(const std::uint8_t* nonce, std::size_t n, std::uint64_t a, std::uint64_t p,
                std::size_t t) {
    const std::size_t q = 15 - n;
    block b{};
    b[0] = static_cast<std::uint8_t>((a > 0 ? 0x40 : 0) | ((t - 2) / 2) << 3 | (q - 1));
    std::copy(nonce, nonce + n, b.begin() + 1);
    for (std::size_t i = 0; i < q; ++i)
        b[15 - i] = static_cast<std::uint8_t>(p >> (8 * i));
    return b;
}

// [a]_16 when 0 < a < 2^16 - 2^8, 0xff 0xfe [a]_32 when a < 2^32,
// 0xff 0xff [a]_64 otherwise.
inline bytes a_encoding(std::uint64_t a) {
    bytes e;
    int octets = 2;
    if (a >= 0xff00 && a < (std::uint64_t{1} << 32)) {
        e = {0xff, 0xfe};
        octets = 4;
    } else if (a >= (std::uint64_t{1} << 32)) {
        e = {0xff, 0xff};
        octets = 8;
    }
    for (int i = octets - 1; i >= 0; --i)
        e.push_back(static_cast<std::uint8_t>(a >> (8 * i)));
    return e;
}

// Appends x as 16-octet blocks, the last one completed with zero octets.
inline void append_padded(std::vector<block>& out, const bytes& x) {
    for (std::size_t i = 0; i < x.size(); i += 16) {
        block b{};
        std::copy(x.begin() + i, x.begin() + std::min(x.size(), i + 16), b.begin());
        out.push_back(b);
    }
}

// B0, then [a] || A padded when a > 0 (u blocks), then P padded:
// r = u + ceil(p/16).
inline std::vector<block> format(const std::uint8_t* nonce, std::size_t n,
                                 const std::uint8_t* a, std::size_t a_len,
                                 const std::uint8_t* p, std::size_t p_len, std::size_t t) {
    std::vector<block> b{b0(nonce, n, a_len, p_len, t)};
    if (a_len > 0) {
        bytes x = a_encoding(a_len);
        x.insert(x.end(), a, a + a_len);
        append_padded(b, x);
    }
    append_padded(b, bytes(p, p + p_len));
    return b;
}

// Ctr_i = Flags || N || [i]_8q, Flags = [q-1]_3 with bits 3-7 zero.
inline block counter(const std::uint8_t* nonce, std::size_t n, std::uint64_t i) {
    const std::size_t q = 15 - n;
    block c{};
    c[0] = static_cast<std::uint8_t>(q - 1);
    std::copy(nonce, nonce + n, c.begin() + 1);
    for (std::size_t j = 0; j < q; ++j)
        c[15 - j] = static_cast<std::uint8_t>(i >> (8 * j));
    return c;
}

// Y0 = E_K(B0), Y_i = E_K(B_i ^ Y_(i-1)): CBC with a zero IV, keeping only
// the last block Y_r. on_y(i, Y_i) sees every chaining value when set.
inline block cbc_mac(const aes& k, const std::vector<block>& b,
                     const std::function<void(std::size_t, const block&)>& on_y = {}) {
    block y{};
    for (std::size_t i = 0; i < b.size(); ++i) {
        block x;
        for (int j = 0; j < 16; ++j)
            x[j] = b[i][j] ^ y[j];
        y = k.encrypt(x);
        if (on_y)
            on_y(i, y);
    }
    return y;
}

// out = in XOR MSB_len(S_1 || S_2 || ...), S_j = E_K(Ctr_j). Ctr_j and Ctr_1
// differ only in [j]_8q, and j <= ceil(p/16) < 2^(8q) - 1, so adding 1 to the
// whole block (ctr::inc128) never carries out of Q and gives Ctr_(j+1).
inline void ctr_crypt(const aes& k, const std::uint8_t* nonce, std::size_t n,
                      const std::uint8_t* in, std::uint8_t* out, std::size_t len) {
    ctr::xor_stream(k, counter(nonce, n, 1), in, out, len);
}

// Section 6.1: out = (P XOR MSB_p(S)) || (T XOR MSB_t(S0)), p + t octets,
// T = MSB_t(Y_r).
inline void encrypt(const aes& k, const std::uint8_t* nonce, std::size_t n,
                    const std::uint8_t* a, std::size_t a_len, const std::uint8_t* p,
                    std::size_t p_len, std::uint8_t* out, std::size_t t) {
    if (!params_ok(n, t) || !p_fits(n, p_len))
        throw std::invalid_argument("ccm: lengths not valid under SP 800-38C Appendix A.1");
    const block y = cbc_mac(k, format(nonce, n, a, a_len, p, p_len, t));
    ctr_crypt(k, nonce, n, p, out, p_len);
    const block s0 = k.encrypt(counter(nonce, n, 0));
    for (std::size_t i = 0; i < t; ++i)
        out[p_len + i] = y[i] ^ s0[i];
}

// Section 6.2: false (INVALID), or true with the payload in p. c holds the
// whole ciphertext C, c_len = p + t octets. Step 1 says INVALID when
// c_len <= t, but section 5.3 allows an empty payload and so do the CAVP
// vectors: only c_len < t is rejected here. p is written only after the
// MAC matched.
inline bool decrypt(const aes& k, const std::uint8_t* nonce, std::size_t n,
                    const std::uint8_t* a, std::size_t a_len, const std::uint8_t* c,
                    std::size_t c_len, std::size_t t, std::uint8_t* p) {
    if (!params_ok(n, t) || c_len < t || !p_fits(n, c_len - t))
        return false;
    const std::size_t p_len = c_len - t;
    bytes plain(p_len);
    ctr_crypt(k, nonce, n, c, plain.data(), p_len);
    const block s0 = k.encrypt(counter(nonce, n, 0));
    std::uint8_t tag[16];
    for (std::size_t i = 0; i < t; ++i)
        tag[i] = c[p_len + i] ^ s0[i];
    const block y = cbc_mac(k, format(nonce, n, a, a_len, plain.data(), p_len, t));
    if (!gcm::tags_equal(tag, y.data(), t))
        return false;
    std::copy(plain.begin(), plain.end(), p);
    return true;
}

}  // namespace ccm
