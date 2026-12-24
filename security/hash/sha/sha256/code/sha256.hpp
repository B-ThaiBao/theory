// sha256.hpp - SHA-256 (FIPS 180-4 sections 4.1.2, 4.2.2, 5.1.1, 5.3.3, 6.2), header-only.
//
// Companion code for sha256.md. Same interface as ../../sha1/code/sha1.hpp.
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

class sha256 {
public:
    static constexpr std::size_t block_size = 64;
    static constexpr std::size_t digest_size = 32;

    using state = std::array<std::uint32_t, 8>;
    using digest = std::array<std::uint8_t, digest_size>;

    // First 32 bits of the fractional parts of the square roots of the first
    // 8 primes (FIPS 180-4 section 5.3.3).
    static constexpr state iv = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};

    // First 32 bits of the fractional parts of the cube roots of the first
    // 64 primes (FIPS 180-4 section 4.2.2).
    static constexpr std::array<std::uint32_t, 64> k = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

    std::function<void(int t, const state& v, std::uint32_t w)> on_round;
    std::function<void(std::uint64_t i, const state& h)> on_block;

    static digest hash(const std::uint8_t* data, std::size_t len) {
        sha256 ctx;
        ctx.update(data, len);
        return ctx.finish();
    }

    sha256() { reset(); }

    void reset() {
        h = iv;
        buf_len = 0;
        total_len = 0;
        blocks = 0;
    }

    // The bytes finish() appends to a message of total_len bytes: 0x80, then
    // zeros until the length is 56 mod 64, then the message length in bits as
    // a 64-bit big-endian integer. Identical to SHA-1.
    static std::vector<std::uint8_t> padding(std::uint64_t total_len) {
        std::vector<std::uint8_t> pad(1, 0x80);
        while ((total_len + pad.size()) % block_size != block_size - 8)
            pad.push_back(0x00);
        const std::uint64_t bits = total_len * 8;
        for (int i = 7; i >= 0; --i)
            pad.push_back(static_cast<std::uint8_t>(bits >> (8 * i)));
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

    // Pad, compress the last block(s) and write H0..H7 big-endian. Call
    // reset() before reusing the object.
    digest finish() {
        const std::vector<std::uint8_t> pad = padding(total_len);
        update(pad.data(), pad.size());
        digest out{};
        for (std::size_t i = 0; i < h.size(); ++i)
            for (std::size_t j = 0; j < 4; ++j)
                out[4 * i + j] = static_cast<std::uint8_t>(h[i] >> (24 - 8 * j));
        return out;
    }

    // Load a published digest as the chaining value, as if total_len bytes
    // (a multiple of block_size, padding included) had already been hashed.
    // A length extension attack needs nothing more.
    void resume(const digest& d, std::uint64_t total_len_done) {
        for (std::size_t i = 0; i < h.size(); ++i)
            h[i] = std::uint32_t(d[4 * i]) << 24 | std::uint32_t(d[4 * i + 1]) << 16 |
                   std::uint32_t(d[4 * i + 2]) << 8 | std::uint32_t(d[4 * i + 3]);
        buf_len = 0;
        total_len = total_len_done;
        blocks = total_len_done / block_size;
    }

    static std::uint32_t rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    static std::uint32_t ch(std::uint32_t x, std::uint32_t y, std::uint32_t z) { return (x & y) ^ (~x & z); }
    static std::uint32_t maj(std::uint32_t x, std::uint32_t y, std::uint32_t z) { return (x & y) ^ (x & z) ^ (y & z); }
    static std::uint32_t big_sigma0(std::uint32_t x) { return rotr(x, 2) ^ rotr(x, 13) ^ rotr(x, 22); }
    static std::uint32_t big_sigma1(std::uint32_t x) { return rotr(x, 6) ^ rotr(x, 11) ^ rotr(x, 25); }
    static std::uint32_t small_sigma0(std::uint32_t x) { return rotr(x, 7) ^ rotr(x, 18) ^ (x >> 3); }
    static std::uint32_t small_sigma1(std::uint32_t x) { return rotr(x, 17) ^ rotr(x, 19) ^ (x >> 10); }

private:
    void compress(const std::uint8_t* block) {
        std::uint32_t w[64];
        for (int t = 0; t < 16; ++t)
            w[t] = std::uint32_t(block[4 * t]) << 24 | std::uint32_t(block[4 * t + 1]) << 16 |
                   std::uint32_t(block[4 * t + 2]) << 8 | std::uint32_t(block[4 * t + 3]);
        for (int t = 16; t < 64; ++t)
            w[t] = small_sigma1(w[t - 2]) + w[t - 7] + small_sigma0(w[t - 15]) + w[t - 16];

        state v = h;
        auto& [a, b, c, d, e, f, g, hh] = v;
        for (int t = 0; t < 64; ++t) {
            const std::uint32_t t1 = hh + big_sigma1(e) + ch(e, f, g) + k[t] + w[t];
            const std::uint32_t t2 = big_sigma0(a) + maj(a, b, c);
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

    state h;
    std::array<std::uint8_t, block_size> buf;
    std::size_t buf_len;
    std::uint64_t total_len;
    std::uint64_t blocks;
};
