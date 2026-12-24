// sha384.hpp - SHA-384 and SHA-512 (FIPS 180-4 sections 4.1.3, 4.2.3, 5.1.2,
// 5.3.4, 5.3.5, 6.4, 6.5), header-only.
//
// Companion code for sha384.md. SHA-384 is the SHA-512 compression function
// with its own initial value, cut to the first 48 bytes of the final state.
// sha512_engine does all the work; sha384 and sha512 only pick the initial
// value and the output length.
//
// The labs watch the internal state through two optional callbacks:
//   on_round(t, v, w)  after round t, v = {a, b, c, d, e, f, g, h} and w = W[t]
//   on_block(i, h)     after block i (counted from 0), h = {H0, ..., H7}

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

class sha512_engine {
public:
    static constexpr std::size_t block_size = 128;

    using state = std::array<std::uint64_t, 8>;
    using bytes = std::vector<std::uint8_t>;

    // First 64 bits of the fractional parts of the cube roots of the first
    // 80 primes (FIPS 180-4 section 4.2.3).
    static constexpr std::array<std::uint64_t, 80> k = {
        0x428a2f98d728ae22, 0x7137449123ef65cd, 0xb5c0fbcfec4d3b2f, 0xe9b5dba58189dbbc,
        0x3956c25bf348b538, 0x59f111f1b605d019, 0x923f82a4af194f9b, 0xab1c5ed5da6d8118,
        0xd807aa98a3030242, 0x12835b0145706fbe, 0x243185be4ee4b28c, 0x550c7dc3d5ffb4e2,
        0x72be5d74f27b896f, 0x80deb1fe3b1696b1, 0x9bdc06a725c71235, 0xc19bf174cf692694,
        0xe49b69c19ef14ad2, 0xefbe4786384f25e3, 0x0fc19dc68b8cd5b5, 0x240ca1cc77ac9c65,
        0x2de92c6f592b0275, 0x4a7484aa6ea6e483, 0x5cb0a9dcbd41fbd4, 0x76f988da831153b5,
        0x983e5152ee66dfab, 0xa831c66d2db43210, 0xb00327c898fb213f, 0xbf597fc7beef0ee4,
        0xc6e00bf33da88fc2, 0xd5a79147930aa725, 0x06ca6351e003826f, 0x142929670a0e6e70,
        0x27b70a8546d22ffc, 0x2e1b21385c26c926, 0x4d2c6dfc5ac42aed, 0x53380d139d95b3df,
        0x650a73548baf63de, 0x766a0abb3c77b2a8, 0x81c2c92e47edaee6, 0x92722c851482353b,
        0xa2bfe8a14cf10364, 0xa81a664bbc423001, 0xc24b8b70d0f89791, 0xc76c51a30654be30,
        0xd192e819d6ef5218, 0xd69906245565a910, 0xf40e35855771202a, 0x106aa07032bbd1b8,
        0x19a4c116b8d2d0c8, 0x1e376c085141ab53, 0x2748774cdf8eeb99, 0x34b0bcb5e19b48a8,
        0x391c0cb3c5c95a63, 0x4ed8aa4ae3418acb, 0x5b9cca4f7763e373, 0x682e6ff3d6b2b8a3,
        0x748f82ee5defb2fc, 0x78a5636f43172f60, 0x84c87814a1f0ab72, 0x8cc702081a6439ec,
        0x90befffa23631e28, 0xa4506cebde82bde9, 0xbef9a3f7b2c67915, 0xc67178f2e372532b,
        0xca273eceea26619c, 0xd186b8c721c0c207, 0xeada7dd6cde0eb1e, 0xf57d4f7fee6ed178,
        0x06f067aa72176fba, 0x0a637dc5a2c898a6, 0x113f9804bef90dae, 0x1b710b35131c471b,
        0x28db77f523047d84, 0x32caab7b40c72493, 0x3c9ebe0a15c9bebc, 0x431d67c49c100d4c,
        0x4cc5d4becb3e42b6, 0x597f299cfc657e2a, 0x5fcb6fab3ad6faec, 0x6c44198c4a475817};

    std::function<void(int t, const state& v, std::uint64_t w)> on_round;
    std::function<void(std::uint64_t i, const state& h)> on_block;

    sha512_engine(const state& iv, std::size_t out_len) : iv(iv), out_len(out_len) { reset(); }

    void reset() {
        h = iv;
        buf_len = 0;
        total_len = 0;
        blocks = 0;
    }

    // The bytes finish() appends to a message of total_len bytes: 0x80, then
    // zeros until the length is 112 mod 128, then the message length in bits
    // as a 128-bit big-endian integer.
    static bytes padding(std::uint64_t total_len) {
        bytes pad(1, 0x80);
        while ((total_len + pad.size()) % block_size != block_size - 16)
            pad.push_back(0x00);
        const std::uint64_t bits_high = total_len >> 61;
        const std::uint64_t bits_low = total_len << 3;
        for (int i = 7; i >= 0; --i)
            pad.push_back(static_cast<std::uint8_t>(bits_high >> (8 * i)));
        for (int i = 7; i >= 0; --i)
            pad.push_back(static_cast<std::uint8_t>(bits_low >> (8 * i)));
        return pad;
    }

    // Absorb any number of bytes. A full block is compressed as soon as it is
    // complete; a partial block waits in buf for the next call.
    void update(const std::uint8_t* data, std::size_t len) {
        total_len += len;
        while (len > 0) {
            const std::size_t take = std::min(len, block_size - buf_len);
            std::memcpy(buf.data() + buf_len, data, take);
            buf_len += take;
            data += take;
            len -= take;
            if (buf_len == block_size) {
                compress(buf.data());
                buf_len = 0;
            }
        }
    }

    // Pad, compress the last block(s), write H0..H7 big-endian and keep the
    // first out_len bytes. Call reset() before reusing the object.
    bytes finish() {
        const bytes pad = padding(total_len);
        update(pad.data(), pad.size());
        bytes out(8 * h.size());
        for (std::size_t i = 0; i < h.size(); ++i)
            for (std::size_t j = 0; j < 8; ++j)
                out[8 * i + j] = static_cast<std::uint8_t>(h[i] >> (56 - 8 * j));
        out.resize(out_len);
        return out;
    }

    // Load a full chaining value, as if total_len bytes (a multiple of
    // block_size, padding included) had already been hashed. A SHA-512 digest
    // is the whole state; a SHA-384 digest gives only H0..H5.
    void resume(const state& chaining, std::uint64_t total_len_done) {
        h = chaining;
        buf_len = 0;
        total_len = total_len_done;
        blocks = total_len_done / block_size;
    }

    static std::uint64_t rotr(std::uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }
    static std::uint64_t ch(std::uint64_t x, std::uint64_t y, std::uint64_t z) { return (x & y) ^ (~x & z); }
    static std::uint64_t maj(std::uint64_t x, std::uint64_t y, std::uint64_t z) { return (x & y) ^ (x & z) ^ (y & z); }
    static std::uint64_t big_sigma0(std::uint64_t x) { return rotr(x, 28) ^ rotr(x, 34) ^ rotr(x, 39); }
    static std::uint64_t big_sigma1(std::uint64_t x) { return rotr(x, 14) ^ rotr(x, 18) ^ rotr(x, 41); }
    static std::uint64_t small_sigma0(std::uint64_t x) { return rotr(x, 1) ^ rotr(x, 8) ^ (x >> 7); }
    static std::uint64_t small_sigma1(std::uint64_t x) { return rotr(x, 19) ^ rotr(x, 61) ^ (x >> 6); }

private:
    void compress(const std::uint8_t* block) {
        std::uint64_t w[80];
        for (int t = 0; t < 16; ++t) {
            w[t] = 0;
            for (int j = 0; j < 8; ++j)
                w[t] = (w[t] << 8) | block[8 * t + j];
        }
        for (int t = 16; t < 80; ++t)
            w[t] = small_sigma1(w[t - 2]) + w[t - 7] + small_sigma0(w[t - 15]) + w[t - 16];

        state v = h;
        auto& [a, b, c, d, e, f, g, hh] = v;
        for (int t = 0; t < 80; ++t) {
            const std::uint64_t t1 = hh + big_sigma1(e) + ch(e, f, g) + k[t] + w[t];
            const std::uint64_t t2 = big_sigma0(a) + maj(a, b, c);
            hh = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
            if (on_round)
                on_round(t, v, w[t]);
        }

        for (std::size_t i = 0; i < h.size(); ++i)
            h[i] += v[i];
        if (on_block)
            on_block(blocks, h);
        ++blocks;
    }

    state iv;
    std::size_t out_len;
    state h;
    std::array<std::uint8_t, block_size> buf;
    std::size_t buf_len;
    std::uint64_t total_len;
    std::uint64_t blocks;
};

class sha384 : public sha512_engine {
public:
    static constexpr std::size_t digest_size = 48;

    // First 64 bits of the fractional parts of the square roots of the 9th
    // through 16th primes (FIPS 180-4 section 5.3.4).
    static constexpr state iv = {0xcbbb9d5dc1059ed8, 0x629a292a367cd507, 0x9159015a3070dd17,
                                 0x152fecd8f70e5939, 0x67332667ffc00b31, 0x8eb44a8768581511,
                                 0xdb0c2e0d64f98fa7, 0x47b5481dbefa4fa4};

    sha384() : sha512_engine(iv, digest_size) {}

    static bytes hash(const std::uint8_t* data, std::size_t len) {
        sha384 ctx;
        ctx.update(data, len);
        return ctx.finish();
    }
};

class sha512 : public sha512_engine {
public:
    static constexpr std::size_t digest_size = 64;

    // First 64 bits of the fractional parts of the square roots of the first
    // 8 primes (FIPS 180-4 section 5.3.5).
    static constexpr state iv = {0x6a09e667f3bcc908, 0xbb67ae8584caa73b, 0x3c6ef372fe94f82b,
                                 0xa54ff53a5f1d36f1, 0x510e527fade682d1, 0x9b05688c2b3e6c1f,
                                 0x1f83d9abfb41bd6b, 0x5be0cd19137e2179};

    sha512() : sha512_engine(iv, digest_size) {}

    static bytes hash(const std::uint8_t* data, std::size_t len) {
        sha512 ctx;
        ctx.update(data, len);
        return ctx.finish();
    }
};
