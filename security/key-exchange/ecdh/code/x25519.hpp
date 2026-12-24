// x25519.hpp - the X25519 function of RFC 7748 section 5, header-only.
// Companion code for ecdh.md, also used by ../../ecdhe/ecdhe.md.
//
//   x25519::bytes k = x25519::from_hex("77076d0a...");   // 32-byte private key
//   x25519::bytes pub = x25519::scalarmult(k, x25519::basepoint);  // X25519(k, 9)
//   x25519::bytes z = x25519::scalarmult(k, peer_pub);   // shared secret
//   if (x25519::all_zero(z)) ...                         // small-order peer key
//
// Strings are little-endian as in RFC 7748. Elements of GF(2^255 - 19) are five
// 51-bit limbs, v[0] + v[1] 2^51 + v[2] 2^102 + v[3] 2^153 + v[4] 2^204, with
// products in unsigned __int128. Since 2^255 = 19 mod p, a carry out of the top
// limb comes back into v[0] multiplied by 19.
//
// The ladder is the pseudo-code of RFC 7748 section 5, step by step, with a
// masked cswap: without a callback, the operations and memory accesses do not
// depend on the private key.
//
// The labs watch the ladder through an optional callback:
//   on_rung(t, bit, x2, z2, x3, z3)  after the step for bit t of the clamped
//                                    scalar k; (x2 : z2) is [k >> t]P and
//                                    (x3 : z3) is [(k >> t) + 1]P, as
//                                    projective u-coordinates. ratio(x, z)
//                                    gives u = x / z.

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>

namespace x25519 {

using bytes = std::array<uint8_t, 32>;
using u128 = unsigned __int128;

struct fe {
    uint64_t v[5];
};

constexpr uint64_t mask51 = (uint64_t(1) << 51) - 1;

inline const bytes basepoint = {9};

inline fe fe_small(uint64_t x) { return fe{{x & mask51, x >> 51, 0, 0, 0}}; }

// Bring every limb back to 51 bits without changing the value mod p.
inline void carry(uint64_t t[5]) {
    t[1] += t[0] >> 51;
    t[0] &= mask51;
    t[2] += t[1] >> 51;
    t[1] &= mask51;
    t[3] += t[2] >> 51;
    t[2] &= mask51;
    t[4] += t[3] >> 51;
    t[3] &= mask51;
    t[0] += 19 * (t[4] >> 51);
    t[4] &= mask51;
}

inline fe add(const fe& a, const fe& b) {
    fe r;
    for (int i = 0; i < 5; ++i) r.v[i] = a.v[i] + b.v[i];
    carry(r.v);
    return r;
}

// a + 2p - b, so that no limb goes below zero.
inline fe sub(const fe& a, const fe& b) {
    fe r;
    r.v[0] = a.v[0] + 0xfffffffffffdaULL - b.v[0];
    for (int i = 1; i < 5; ++i) r.v[i] = a.v[i] + 0xffffffffffffeULL - b.v[i];
    carry(r.v);
    return r;
}

inline fe mul(const fe& a, const fe& b) {
    const uint64_t* x = a.v;
    const uint64_t* y = b.v;
    const uint64_t y1 = 19 * y[1], y2 = 19 * y[2], y3 = 19 * y[3], y4 = 19 * y[4];
    u128 r0 = u128(x[0]) * y[0] + u128(x[1]) * y4 + u128(x[2]) * y3 + u128(x[3]) * y2 + u128(x[4]) * y1;
    u128 r1 = u128(x[0]) * y[1] + u128(x[1]) * y[0] + u128(x[2]) * y4 + u128(x[3]) * y3 + u128(x[4]) * y2;
    u128 r2 = u128(x[0]) * y[2] + u128(x[1]) * y[1] + u128(x[2]) * y[0] + u128(x[3]) * y4 + u128(x[4]) * y3;
    u128 r3 = u128(x[0]) * y[3] + u128(x[1]) * y[2] + u128(x[2]) * y[1] + u128(x[3]) * y[0] + u128(x[4]) * y4;
    u128 r4 = u128(x[0]) * y[4] + u128(x[1]) * y[3] + u128(x[2]) * y[2] + u128(x[3]) * y[1] + u128(x[4]) * y[0];
    fe r;
    r1 += uint64_t(r0 >> 51);
    r.v[0] = uint64_t(r0) & mask51;
    r2 += uint64_t(r1 >> 51);
    r.v[1] = uint64_t(r1) & mask51;
    r3 += uint64_t(r2 >> 51);
    r.v[2] = uint64_t(r2) & mask51;
    r4 += uint64_t(r3 >> 51);
    r.v[3] = uint64_t(r3) & mask51;
    u128 top = u128(r.v[0]) + u128(uint64_t(r4 >> 51)) * 19;
    r.v[4] = uint64_t(r4) & mask51;
    r.v[0] = uint64_t(top) & mask51;
    r.v[1] += uint64_t(top >> 51);
    return r;
}

inline fe sqr(const fe& a) { return mul(a, a); }

// z^(p-2) = z^-1 by square-and-multiply over the public exponent
// p - 2 = 2^255 - 21; z = 0 gives 0.
inline fe invert(const fe& z) {
    fe r = fe_small(1);
    for (int i = 254; i >= 0; --i) {
        r = sqr(r);
        if (i >= 5 || i == 3 || i == 1 || i == 0) r = mul(r, z);
    }
    return r;
}

// decodeUCoordinate: little-endian, bit 255 masked. Values from p to 2^255 - 1
// are kept as they are and act as u - p.
inline fe from_bytes(const bytes& s) {
    uint64_t w[4];
    for (int i = 0; i < 4; ++i) {
        w[i] = 0;
        for (int j = 7; j >= 0; --j) w[i] = w[i] << 8 | s[8 * i + j];
    }
    fe r;
    r.v[0] = w[0] & mask51;
    r.v[1] = (w[0] >> 51 | w[1] << 13) & mask51;
    r.v[2] = (w[1] >> 38 | w[2] << 26) & mask51;
    r.v[3] = (w[2] >> 25 | w[3] << 39) & mask51;
    r.v[4] = (w[3] >> 12) & mask51;
    return r;
}

// encodeUCoordinate: the unique value in [0, p), 32 bytes little-endian.
inline bytes to_bytes(const fe& a) {
    uint64_t t[5] = {a.v[0], a.v[1], a.v[2], a.v[3], a.v[4]};
    carry(t);
    carry(t);
    t[0] += 19;
    carry(t);
    t[0] += (uint64_t(1) << 51) - 19;
    for (int i = 1; i < 5; ++i) t[i] += (uint64_t(1) << 51) - 1;
    for (int i = 0; i < 4; ++i) {
        t[i + 1] += t[i] >> 51;
        t[i] &= mask51;
    }
    t[4] &= mask51;
    const uint64_t w[4] = {t[0] | t[1] << 51, t[1] >> 13 | t[2] << 38, t[2] >> 26 | t[3] << 25,
                           t[3] >> 39 | t[4] << 12};
    bytes s;
    for (int i = 0; i < 32; ++i) s[i] = uint8_t(w[i / 8] >> (8 * (i % 8)));
    return s;
}

inline bytes ratio(const fe& x, const fe& z) { return to_bytes(mul(x, invert(z))); }

// Swap a and b when swap = 1, with the same instructions for 0 and 1.
inline void cswap(uint64_t swap, fe& a, fe& b) {
    const uint64_t mask = 0 - swap;
    for (int i = 0; i < 5; ++i) {
        const uint64_t t = mask & (a.v[i] ^ b.v[i]);
        a.v[i] ^= t;
        b.v[i] ^= t;
    }
}

// decodeScalar25519: clear bits 0, 1, 2 and 255, set bit 254.
inline bytes clamp(bytes k) {
    k[0] &= 248;
    k[31] &= 127;
    k[31] |= 64;
    return k;
}

using rung_fn = std::function<void(int t, int bit, const fe& x2, const fe& z2, const fe& x3, const fe& z3)>;

// X25519(k, u), RFC 7748 section 5.
inline bytes scalarmult(const bytes& scalar, const bytes& u, const rung_fn& on_rung = nullptr) {
    const bytes k = clamp(scalar);
    const fe x1 = from_bytes(u);
    const fe a24 = fe_small(121665);
    fe x2 = fe_small(1), z2 = fe_small(0), x3 = x1, z3 = fe_small(1);
    uint64_t swap = 0;
    for (int t = 254; t >= 0; --t) {
        const uint64_t kt = (k[t >> 3] >> (t & 7)) & 1;
        swap ^= kt;
        cswap(swap, x2, x3);
        cswap(swap, z2, z3);
        swap = kt;
        const fe A = add(x2, z2), AA = sqr(A);
        const fe B = sub(x2, z2), BB = sqr(B);
        const fe E = sub(AA, BB);
        const fe C = add(x3, z3), D = sub(x3, z3);
        const fe DA = mul(D, A), CB = mul(C, B);
        x3 = sqr(add(DA, CB));
        z3 = mul(x1, sqr(sub(DA, CB)));
        x2 = mul(AA, BB);
        z2 = mul(E, add(AA, mul(a24, E)));
        if (on_rung) {
            if (swap)
                on_rung(t, int(kt), x3, z3, x2, z2);
            else
                on_rung(t, int(kt), x2, z2, x3, z3);
        }
    }
    cswap(swap, x2, x3);
    cswap(swap, z2, z3);
    return to_bytes(mul(x2, invert(z2)));
}

// RFC 7748 section 6.1: the check for a peer key of small order.
inline bool all_zero(const bytes& z) {
    uint8_t acc = 0;
    for (uint8_t b : z) acc |= b;
    return acc == 0;
}

inline bytes from_hex(const std::string& hex) {
    bytes out{};
    size_t n = 0;
    int hi = -1;
    for (char ch : hex) {
        int d;
        if (ch >= '0' && ch <= '9') d = ch - '0';
        else if (ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
        else if (ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
        else continue;
        if (hi < 0) {
            hi = d;
        } else if (n < 32) {
            out[n++] = uint8_t(hi << 4 | d);
            hi = -1;
        }
    }
    return out;
}

inline std::string to_hex(const bytes& b) {
    static const char* digits = "0123456789abcdef";
    std::string s;
    for (uint8_t x : b) {
        s += digits[x >> 4];
        s += digits[x & 15];
    }
    return s;
}

}  // namespace x25519
