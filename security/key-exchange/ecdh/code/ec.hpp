// ec.hpp - elliptic curves in short Weierstrass form over a prime field,
// header-only. Companion code for ecdh.md, also used by ../../ecdhe/ecdhe.md.
//
//   y^2 = x^3 + a*x + b over GF(p), plus the point at infinity O.
//
// One curve template runs on two prime fields:
//   ec::fp64   a prime p < 2^62; elements are uint64_t. Toy curves.
//   ec::fp256  an odd prime p < 2^256; elements are four 64-bit limbs kept in
//              Montgomery form. P-256.
//
//   ec::curve<ec::fp256> c = ec::p256();          // SP 800-186 section 3.2.1.3
//   ec::point<ec::fp256> Q = ec::mul(c, d, c.G);  // public key Q = d*G
//   std::vector<uint8_t> s = ec::encode(c, Q);    // 04 || X || Y, SEC 1 2.3.3
//   ec::point<ec::fp256> P;
//   const char* err = ec::check_public_key(c, peer, &P);  // nullptr: valid
//   std::vector<uint8_t> z = ec::ecdh(c, d, P);   // x(d*P), 32 bytes
//
// Scalars are ec::u256. Points are affine (x, y) with a flag for O.
//
// The labs watch scalar multiplication through optional callbacks:
//   mul(c, k, P, on_bit)               on_bit(i, bit, R) after bit i of k,
//                                      with R = [k >> i]P.
//   mul_ladder(c, k, P, bits, on_rung) on_rung(i, bit, R0, R1) after bit i,
//                                      with R0 = [k >> i]P and R1 = R0 + P.
//
// Teaching code, not constant time: the affine formulas branch on special
// points, every addition inverts a field element, and mul() adds only for the
// 1 bits of k. Use OpenSSL for real keys.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <random>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ec {

using u128 = unsigned __int128;

// Unsigned 256-bit integer, four 64-bit limbs, least significant first.
struct u256 {
    std::array<uint64_t, 4> w{};

    u256(uint64_t v = 0) : w{v, 0, 0, 0} {}

    static u256 from_hex(const std::string& hex) {
        u256 r;
        int pos = 0;
        for (size_t i = hex.size(); i-- > 0;) {
            char ch = hex[i];
            int d;
            if (ch >= '0' && ch <= '9') d = ch - '0';
            else if (ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
            else if (ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
            else continue;
            if (pos >= 256) throw std::invalid_argument("u256::from_hex: more than 64 digits");
            r.w[pos >> 6] |= uint64_t(d) << (pos & 63);
            pos += 4;
        }
        return r;
    }

    // Big-endian bytes, len <= 32.
    static u256 from_bytes(const uint8_t* p, size_t len) {
        u256 r;
        for (size_t i = 0; i < len; ++i) {
            size_t bit = 8 * (len - 1 - i);
            r.w[bit >> 6] |= uint64_t(p[i]) << (bit & 63);
        }
        return r;
    }

    void to_bytes(uint8_t* out, size_t len) const {
        for (size_t i = 0; i < len; ++i) {
            size_t bit = 8 * (len - 1 - i);
            out[i] = bit < 256 ? uint8_t(w[bit >> 6] >> (bit & 63)) : 0;
        }
    }

    std::string hex(size_t len = 32) const {
        static const char* digits = "0123456789abcdef";
        std::vector<uint8_t> b(len);
        to_bytes(b.data(), len);
        std::string s;
        for (uint8_t x : b) {
            s += digits[x >> 4];
            s += digits[x & 15];
        }
        return s;
    }

    int bit(int i) const { return int((w[i >> 6] >> (i & 63)) & 1); }

    int bits() const {
        for (int i = 3; i >= 0; --i)
            if (w[i]) return 64 * i + 64 - __builtin_clzll(w[i]);
        return 0;
    }

    bool is_zero() const { return (w[0] | w[1] | w[2] | w[3]) == 0; }

    friend bool operator==(const u256& a, const u256& b) { return a.w == b.w; }
    friend bool operator!=(const u256& a, const u256& b) { return a.w != b.w; }
    friend bool operator<(const u256& a, const u256& b) {
        for (int i = 3; i >= 0; --i)
            if (a.w[i] != b.w[i]) return a.w[i] < b.w[i];
        return false;
    }
};

// r = a + b mod 2^256, returns the carry out.
inline uint64_t add_to(u256& r, const u256& a, const u256& b) {
    u128 c = 0;
    for (int i = 0; i < 4; ++i) {
        c += u128(a.w[i]) + b.w[i];
        r.w[i] = uint64_t(c);
        c >>= 64;
    }
    return uint64_t(c);
}

// r = a - b mod 2^256, returns the borrow out.
inline uint64_t sub_to(u256& r, const u256& a, const u256& b) {
    uint64_t borrow = 0;
    for (int i = 0; i < 4; ++i) {
        u128 d = u128(a.w[i]) - b.w[i] - borrow;
        r.w[i] = uint64_t(d);
        borrow = uint64_t(d >> 64) & 1;
    }
    return borrow;
}

inline u256 shr(const u256& a, int k) {
    u256 r;
    for (int i = 0; i < 256; ++i)
        if (i + k < 256 && a.bit(i + k)) r.w[i >> 6] |= uint64_t(1) << (i & 63);
    return r;
}

// GF(p) for a prime p < 2^62. a + b never overflows 64 bits.
struct fp64 {
    using elem = uint64_t;
    uint64_t p;

    explicit fp64(uint64_t prime) : p(prime) {}

    u256 modulus() const { return p; }
    size_t bytes() const { return (u256(p).bits() + 7) / 8; }

    elem zero() const { return 0; }
    elem one() const { return 1 % p; }
    elem from(const u256& x) const {
        u128 r = 0;
        for (int i = 3; i >= 0; --i) r = ((r << 64) | x.w[i]) % p;
        return elem(r);
    }
    u256 to_int(elem a) const { return a; }

    elem add(elem a, elem b) const { elem s = a + b; return s >= p ? s - p : s; }
    elem sub(elem a, elem b) const { return a >= b ? a - b : a + p - b; }
    elem neg(elem a) const { return a ? p - a : 0; }
    elem mul(elem a, elem b) const { return elem(u128(a) * b % p); }
    elem sqr(elem a) const { return mul(a, a); }
    bool eq(elem a, elem b) const { return a == b; }
    bool is_zero(elem a) const { return a == 0; }

    elem pow(elem a, const u256& e) const {
        elem r = one();
        for (int i = e.bits() - 1; i >= 0; --i) {
            r = sqr(r);
            if (e.bit(i)) r = mul(r, a);
        }
        return r;
    }

    // Extended Euclid: a * t = 1 mod p.
    elem inv(elem a) const {
        __int128 t = 0, nt = 1;
        uint64_t r = p, nr = a;
        while (nr) {
            uint64_t q = r / nr;
            __int128 tt = t - __int128(q) * nt;
            t = nt;
            nt = tt;
            uint64_t rr = r - q * nr;
            r = nr;
            nr = rr;
        }
        if (t < 0) t += p;
        return elem(t);
    }
};

// GF(p) for an odd prime p < 2^256. An element a is stored as a*R mod p with
// R = 2^256, so that mul() is one Montgomery multiplication (CIOS).
struct fp256 {
    using elem = u256;
    u256 p;
    uint64_t pinv = 0;  // -p^-1 mod 2^64
    u256 r1, r2;        // R mod p, R^2 mod p

    explicit fp256(const u256& prime) : p(prime) {
        uint64_t x = p.w[0];
        for (int i = 0; i < 5; ++i) x *= 2 - p.w[0] * x;
        pinv = 0 - x;
        u256 t = 1;
        for (int i = 0; i < 512; ++i) {
            if (i == 256) r1 = t;
            t = add(t, t);
        }
        r2 = t;
    }

    u256 modulus() const { return p; }
    size_t bytes() const { return (p.bits() + 7) / 8; }

    elem zero() const { return u256(); }
    elem one() const { return r1; }
    elem from(const u256& x) const { return mul(x, r2); }
    u256 to_int(const elem& a) const { return mul(a, u256(1)); }

    elem add(const elem& a, const elem& b) const {
        u256 r, s;
        uint64_t carry = add_to(r, a, b);
        uint64_t borrow = sub_to(s, r, p);
        return (carry || !borrow) ? s : r;
    }
    elem sub(const elem& a, const elem& b) const {
        u256 r;
        if (sub_to(r, a, b)) add_to(r, r, p);
        return r;
    }
    elem neg(const elem& a) const { return sub(zero(), a); }

    elem mul(const elem& a, const elem& b) const {
        uint64_t t[6] = {0, 0, 0, 0, 0, 0};
        for (int i = 0; i < 4; ++i) {
            u128 c = 0;
            for (int j = 0; j < 4; ++j) {
                c += u128(a.w[j]) * b.w[i] + t[j];
                t[j] = uint64_t(c);
                c >>= 64;
            }
            c += t[4];
            t[4] = uint64_t(c);
            t[5] = uint64_t(c >> 64);
            uint64_t m = t[0] * pinv;
            c = u128(m) * p.w[0] + t[0];
            c >>= 64;
            for (int j = 1; j < 4; ++j) {
                c += u128(m) * p.w[j] + t[j];
                t[j - 1] = uint64_t(c);
                c >>= 64;
            }
            c += t[4];
            t[3] = uint64_t(c);
            t[4] = t[5] + uint64_t(c >> 64);
        }
        u256 r, s;
        r.w = {t[0], t[1], t[2], t[3]};
        uint64_t borrow = sub_to(s, r, p);
        return (t[4] || !borrow) ? s : r;
    }
    elem sqr(const elem& a) const { return mul(a, a); }
    bool eq(const elem& a, const elem& b) const { return a == b; }
    bool is_zero(const elem& a) const { return a.is_zero(); }

    elem pow(const elem& a, const u256& e) const {
        elem r = one();
        for (int i = e.bits() - 1; i >= 0; --i) {
            r = sqr(r);
            if (e.bit(i)) r = mul(r, a);
        }
        return r;
    }

    // Fermat: a^(p-2) = a^-1 mod p.
    elem inv(const elem& a) const {
        u256 e;
        sub_to(e, p, u256(2));
        return pow(a, e);
    }
};

// Square root by Tonelli-Shanks. Returns false if a is not a square.
template <class F>
bool sqrt_mod(const F& f, const typename F::elem& a, typename F::elem& root) {
    if (f.is_zero(a)) {
        root = a;
        return true;
    }
    u256 pm1;
    sub_to(pm1, f.modulus(), u256(1));
    const u256 half = shr(pm1, 1);
    if (!f.eq(f.pow(a, half), f.one())) return false;
    int s = 0;
    u256 q = pm1;
    while (!q.bit(0)) {
        q = shr(q, 1);
        ++s;
    }
    typename F::elem z = f.from(u256(2));
    const typename F::elem minus_one = f.neg(f.one());
    while (!f.eq(f.pow(z, half), minus_one)) z = f.add(z, f.one());
    u256 q1;
    add_to(q1, q, u256(1));
    q1 = shr(q1, 1);
    int m = s;
    typename F::elem c = f.pow(z, q), t = f.pow(a, q), r = f.pow(a, q1);
    while (!f.eq(t, f.one())) {
        int i = 0;
        typename F::elem t2 = t;
        while (!f.eq(t2, f.one())) {
            t2 = f.sqr(t2);
            ++i;
        }
        typename F::elem b = c;
        for (int j = 0; j < m - i - 1; ++j) b = f.sqr(b);
        m = i;
        c = f.sqr(b);
        t = f.mul(t, c);
        r = f.mul(r, b);
    }
    root = r;
    return true;
}

template <class F>
struct point {
    typename F::elem x{}, y{};
    bool inf = true;  // the point at infinity O
};

template <class F>
struct curve {
    F f;
    typename F::elem a, b;
    point<F> G;
    u256 n;  // order of G
    u256 h;  // cofactor: #E = h * n
    std::string name;

    using bit_fn = std::function<void(int i, int bit, const point<F>& r)>;
    using rung_fn = std::function<void(int i, int bit, const point<F>& r0, const point<F>& r1)>;
};

template <class F>
point<F> affine(const curve<F>& c, const u256& x, const u256& y) {
    point<F> p;
    p.x = c.f.from(x);
    p.y = c.f.from(y);
    p.inf = false;
    return p;
}

template <class F>
curve<F> make_curve(const F& f, const u256& a, const u256& b, const u256& gx,
                    const u256& gy, const u256& n, const u256& h, const std::string& name) {
    curve<F> c{f, f.from(a), f.from(b), {}, n, h, name};
    c.G = affine(c, gx, gy);
    return c;
}

// A curve over a small prime p < 2^62, for the labs.
inline curve<fp64> toy_curve(uint64_t p, uint64_t a, uint64_t b, uint64_t gx, uint64_t gy,
                             uint64_t n, uint64_t h, const std::string& name = "toy") {
    return make_curve(fp64(p), a, b, gx, gy, n, h, name);
}

// NIST P-256 (secp256r1), SP 800-186 section 3.2.1.3. a = -3.
inline curve<fp256> p256() {
    const u256 p = u256::from_hex("ffffffff00000001000000000000000000000000ffffffffffffffffffffffff");
    u256 a;
    sub_to(a, p, u256(3));
    return make_curve(fp256(p), a,
                      u256::from_hex("5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b"),
                      u256::from_hex("6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296"),
                      u256::from_hex("4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5"),
                      u256::from_hex("ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551"),
                      u256(1), "P-256");
}

// x^3 + a*x + b, the right-hand side of the curve equation.
template <class F>
typename F::elem rhs(const curve<F>& c, const typename F::elem& x) {
    const F& f = c.f;
    return f.add(f.mul(f.add(f.sqr(x), c.a), x), c.b);
}

template <class F>
bool on_curve(const curve<F>& c, const point<F>& p) {
    return p.inf || c.f.eq(c.f.sqr(p.y), rhs(c, p.x));
}

template <class F>
point<F> neg(const curve<F>& c, point<F> p) {
    if (!p.inf) p.y = c.f.neg(p.y);
    return p;
}

// Slope of the line through p and q, or of the tangent at p when p = q:
// (y2 - y1) / (x2 - x1), or (3 x^2 + a) / (2 y). Coefficient b is never used.
template <class F>
typename F::elem slope(const curve<F>& c, const point<F>& p, const point<F>& q) {
    const F& f = c.f;
    if (f.eq(p.x, q.x)) {
        typename F::elem x2 = f.sqr(p.x);
        return f.mul(f.add(f.add(f.add(x2, x2), x2), c.a), f.inv(f.add(p.y, p.y)));
    }
    return f.mul(f.sub(q.y, p.y), f.inv(f.sub(q.x, p.x)));
}

// x3 = l^2 - x1 - x2, y3 = l (x1 - x3) - y1 with l = slope(p, q).
template <class F>
point<F> third_point(const curve<F>& c, const point<F>& p, const point<F>& q,
                     const typename F::elem& l) {
    const F& f = c.f;
    point<F> r;
    r.inf = false;
    r.x = f.sub(f.sub(f.sqr(l), p.x), q.x);
    r.y = f.sub(f.mul(l, f.sub(p.x, r.x)), p.y);
    return r;
}

template <class F>
point<F> dbl(const curve<F>& c, const point<F>& p) {
    if (p.inf || c.f.is_zero(p.y)) return point<F>{};
    return third_point(c, p, p, slope(c, p, p));
}

template <class F>
point<F> add(const curve<F>& c, const point<F>& p, const point<F>& q) {
    if (p.inf) return q;
    if (q.inf) return p;
    if (c.f.eq(p.x, q.x)) return c.f.eq(p.y, q.y) ? dbl(c, p) : point<F>{};
    return third_point(c, p, q, slope(c, p, q));
}

template <class F>
bool same(const curve<F>& c, const point<F>& p, const point<F>& q) {
    if (p.inf || q.inf) return p.inf == q.inf;
    return c.f.eq(p.x, q.x) && c.f.eq(p.y, q.y);
}

// Double-and-add from the most significant bit: one doubling per bit of k and
// one addition per 1 bit.
template <class F>
point<F> mul(const curve<F>& c, const u256& k, const point<F>& p,
             const typename curve<F>::bit_fn& on_bit = nullptr) {
    point<F> r;
    for (int i = k.bits() - 1; i >= 0; --i) {
        r = dbl(c, r);
        int bit = k.bit(i);
        if (bit) r = add(c, r, p);
        if (on_bit) on_bit(i, bit, r);
    }
    return r;
}

// Montgomery ladder over a fixed number of bits: one addition and one
// doubling per bit whatever its value, keeping R1 - R0 = P.
template <class F>
point<F> mul_ladder(const curve<F>& c, const u256& k, const point<F>& p, int bits,
                    const typename curve<F>::rung_fn& on_rung = nullptr) {
    point<F> r0, r1 = p;
    for (int i = bits - 1; i >= 0; --i) {
        int bit = k.bit(i);
        if (bit) std::swap(r0, r1);
        r1 = add(c, r0, r1);
        r0 = dbl(c, r0);
        if (bit) std::swap(r0, r1);
        if (on_rung) on_rung(i, bit, r0, r1);
    }
    return r0;
}

// SEC 1 section 2.3.3: 00 for O, 04 || X || Y, or 02/03 || X with the parity
// of y in the prefix. X and Y are big-endian, as long as p.
template <class F>
std::vector<uint8_t> encode(const curve<F>& c, const point<F>& p, bool compressed = false) {
    if (p.inf) return {0x00};
    const size_t len = c.f.bytes();
    const u256 x = c.f.to_int(p.x), y = c.f.to_int(p.y);
    std::vector<uint8_t> out(1 + len * (compressed ? 1 : 2));
    out[0] = compressed ? uint8_t(0x02 | y.bit(0)) : uint8_t(0x04);
    x.to_bytes(&out[1], len);
    if (!compressed) y.to_bytes(&out[1 + len], len);
    return out;
}

// 04 || X || Y read with no check at all, as an implementation that forgets
// public-key validation would read it.
template <class F>
point<F> decode_unchecked(const curve<F>& c, const std::vector<uint8_t>& s) {
    const size_t len = c.f.bytes();
    if (s.size() != 1 + 2 * len || s[0] != 0x04)
        throw std::invalid_argument("decode_unchecked: expected 04 || X || Y");
    return affine(c, u256::from_bytes(&s[1], len), u256::from_bytes(&s[1 + len], len));
}

// SEC 1 section 2.3.4 decoding followed by the checks of SP 800-56A Rev. 3
// section 5.6.2.3.3 (full = true) or 5.6.2.3.4 (full = false). Returns nullptr
// and stores the point on success, or names the check that failed.
template <class F>
const char* check_public_key(const curve<F>& c, const std::vector<uint8_t>& s, point<F>* out,
                             bool full = true) {
    const F& f = c.f;
    const size_t len = f.bytes();
    if (s.size() == 1 && s[0] == 0x00) return "point at infinity";
    const bool uncompressed = s.size() == 1 + 2 * len && s[0] == 0x04;
    const bool compressed = s.size() == 1 + len && (s[0] == 0x02 || s[0] == 0x03);
    if (!uncompressed && !compressed) return "bad encoding";
    const u256 x = u256::from_bytes(&s[1], len);
    const u256 y = uncompressed ? u256::from_bytes(&s[1 + len], len) : u256();
    if (!(x < f.modulus()) || !(y < f.modulus())) return "coordinate out of range";
    point<F> p;
    p.inf = false;
    p.x = f.from(x);
    if (uncompressed) {
        p.y = f.from(y);
        if (!on_curve(c, p)) return "point not on curve";
    } else {
        if (!sqrt_mod(f, rhs(c, p.x), p.y)) return "point not on curve";
        if (f.to_int(p.y).bit(0) != (s[0] & 1)) p.y = f.neg(p.y);
        if (f.to_int(p.y).bit(0) != (s[0] & 1)) return "bad encoding";
    }
    if (full && !mul(c, c.n, p).inf) return "wrong order";
    *out = p;
    return nullptr;
}

// ECC CDH primitive, SP 800-56A Rev. 3 section 5.7.1.2: P = h*d*Q, error if
// P = O, Z = x(P) as a big-endian string as long as p.
template <class F>
std::vector<uint8_t> ecdh(const curve<F>& c, const u256& d, const point<F>& q) {
    point<F> p = mul_ladder(c, d, q, c.n.bits());
    if (c.h != u256(1)) p = mul(c, c.h, p);
    if (p.inf) throw std::runtime_error("ecdh: the shared point is the point at infinity");
    std::vector<uint8_t> z(c.f.bytes());
    c.f.to_int(p.x).to_bytes(z.data(), z.size());
    return z;
}

// A random point other than O, from a random x that has a y.
template <class F>
point<F> random_point(const curve<F>& c, std::mt19937_64& rng) {
    for (;;) {
        u256 x;
        for (auto& w : x.w) w = rng();
        point<F> p;
        p.x = c.f.from(x);
        if (sqrt_mod(c.f, rhs(c, p.x), p.y)) {
            p.inf = false;
            return p;
        }
    }
}

// #E(GF(p)) for a toy curve with p < 2^62. By Hasse's theorem
// |#E - (p + 1)| <= 2 sqrt(p), so #E is one of the 4r + 3 integers from
// p - 2r to p + 2r + 2, r = floor(sqrt(p)). Baby-step giant-step finds every
// m in that interval with m*P = O; random points are tried until a single
// candidate is left.
inline uint64_t count_points(const curve<fp64>& c, uint64_t seed = 1) {
    const uint64_t p = c.f.p;
    uint64_t r = uint64_t(std::sqrt((long double)p));
    while (r * r > p) --r;
    while ((r + 1) * (r + 1) <= p) ++r;
    const uint64_t lo = p - 2 * r, width = 4 * r + 3;
    uint64_t s = uint64_t(std::ceil(std::sqrt((long double)width)));
    std::mt19937_64 rng(seed);
    std::vector<uint64_t> left;
    for (int attempt = 0; attempt < 32; ++attempt) {
        const point<fp64> g = random_point(c, rng);
        std::unordered_multimap<uint64_t, std::pair<uint64_t, uint64_t>> baby;
        point<fp64> jg;
        for (uint64_t j = 0; j < s; ++j) {
            if (!jg.inf) baby.emplace(jg.x, std::make_pair(j, jg.y));
            jg = add(c, jg, g);
        }
        std::vector<uint64_t> found;
        point<fp64> t = mul(c, lo, g);
        const point<fp64> step = mul(c, s, g);
        for (uint64_t i = 0; i * s < width; ++i) {
            if (t.inf) found.push_back(lo + i * s);
            auto range = baby.equal_range(t.inf ? 0 : t.x);
            for (auto it = range.first; !t.inf && it != range.second; ++it)
                if (it->second.second == c.f.neg(t.y)) found.push_back(lo + i * s + it->second.first);
            t = add(c, t, step);
        }
        std::vector<uint64_t> keep;
        for (uint64_t m : found)
            if (m < lo + width && (attempt == 0 || std::find(left.begin(), left.end(), m) != left.end()))
                keep.push_back(m);
        left = keep;
        if (left.size() == 1) return left[0];
        if (left.empty()) break;
    }
    throw std::runtime_error("count_points: no unique group order found");
}

inline std::vector<uint8_t> from_hex(const std::string& hex) {
    std::vector<uint8_t> out;
    int hi = -1;
    for (char ch : hex) {
        int d;
        if (ch >= '0' && ch <= '9') d = ch - '0';
        else if (ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
        else if (ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
        else continue;
        if (hi < 0) {
            hi = d;
        } else {
            out.push_back(uint8_t(hi << 4 | d));
            hi = -1;
        }
    }
    return out;
}

inline std::string to_hex(const std::vector<uint8_t>& b) {
    static const char* digits = "0123456789abcdef";
    std::string s;
    for (uint8_t x : b) {
        s += digits[x >> 4];
        s += digits[x & 15];
    }
    return s;
}

}  // namespace ec
