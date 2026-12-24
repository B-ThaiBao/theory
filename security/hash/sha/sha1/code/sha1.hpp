// sha1.hpp - SHA-1 (FIPS 180-4 sections 4.1.1, 5.1.1, 5.3.1, 6.1), header-only.
//
// Companion code for sha1.md. The same class also computes SHA-0 (FIPS 180,
// 1993): the only difference is the missing rotation in the message schedule.
//
// The labs watch the internal state through two optional callbacks:
//   on_round(t, v, w)  after round t, v = {a, b, c, d, e} and w = W[t]
//   on_block(i, h)     after block i (counted from 0), h = {H0, ..., H4}

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

class sha1 {
public:
    static constexpr std::size_t block_size = 64;
    static constexpr std::size_t digest_size = 20;

    using state = std::array<std::uint32_t, 5>;
    using digest = std::array<std::uint8_t, digest_size>;

    static constexpr state iv = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};

    std::function<void(int t, const state& v, std::uint32_t w)> on_round;
    std::function<void(std::uint64_t i, const state& h)> on_block;

    static digest hash(const std::uint8_t* data, std::size_t len) {
        sha1 ctx;
        ctx.update(data, len);
        return ctx.finish();
    }

    explicit sha1(bool sha0 = false) : sha0(sha0) { reset(); }

    void reset() {
        h = iv;
        buf_len = 0;
        total_len = 0;
        blocks = 0;
    }

    // The bytes finish() appends to a message of total_len bytes: 0x80, then
    // zeros until the length is 56 mod 64, then the message length in bits as
    // a 64-bit big-endian integer.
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

    // Pad, compress the last block(s) and write H0..H4 big-endian. Call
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

    static std::uint32_t rotl(std::uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

private:
    void compress(const std::uint8_t* block) {
        std::uint32_t w[80];
        for (int t = 0; t < 16; ++t)
            w[t] = std::uint32_t(block[4 * t]) << 24 | std::uint32_t(block[4 * t + 1]) << 16 |
                   std::uint32_t(block[4 * t + 2]) << 8 | std::uint32_t(block[4 * t + 3]);
        for (int t = 16; t < 80; ++t) {
            const std::uint32_t x = w[t - 3] ^ w[t - 8] ^ w[t - 14] ^ w[t - 16];
            w[t] = sha0 ? x : rotl(x, 1);
        }

        state v = h;
        auto& [a, b, c, d, e] = v;
        for (int t = 0; t < 80; ++t) {
            std::uint32_t f, k;
            if (t < 20) {
                f = (b & c) ^ (~b & d);
                k = 0x5A827999;
            } else if (t < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1;
            } else if (t < 60) {
                f = (b & c) ^ (b & d) ^ (c & d);
                k = 0x8F1BBCDC;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6;
            }
            const std::uint32_t temp = rotl(a, 5) + f + e + k + w[t];
            e = d;
            d = c;
            c = rotl(b, 30);
            b = a;
            a = temp;
            if (on_round)
                on_round(t, v, w[t]);
        }

        for (std::size_t i = 0; i < h.size(); ++i)
            h[i] += v[i];
        if (on_block)
            on_block(blocks, h);
        ++blocks;
    }

    bool sha0;
    state h;
    std::array<std::uint8_t, block_size> buf;
    std::size_t buf_len;
    std::uint64_t total_len;
    std::uint64_t blocks;
};
