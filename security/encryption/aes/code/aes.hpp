// aes.hpp - AES-128, AES-192 and AES-256 block cipher (FIPS 197), header-only.
//
// Companion code for aes.md, also used by ../../aes-ctr/aes-ctr.md. One object
// holds one expanded key and encrypts or decrypts single 16-byte blocks:
//
//   aes a(key, 16);                       // 16, 24 or 32 key bytes
//   aes::block c = a.encrypt(p);          // Cipher(), FIPS 197 section 5.1
//   aes::block q = a.decrypt(c);          // InvCipher(), section 5.3
//   aes::block r = a.decrypt_equivalent(c);  // EqInvCipher(), section 5.3.5
//
// The state is kept as the 16 bytes of the block, column by column:
// s[r][c] = b[r + 4c] (FIPS 197 section 3.4). Key schedule words are 32-bit
// values read big-endian: w[i] = k[4i] k[4i+1] k[4i+2] k[4i+3].
//
// The labs watch the internal state through two optional callbacks:
//   on_step(round, name, s)  after each step of the cipher. The names are the
//                            labels of the FIPS 197 (2001) Appendix C traces:
//                            input start s_box s_row m_col k_sch output for
//                            encrypt(); iinput istart is_row is_box ik_sch
//                            ik_add ioutput for decrypt(); iinput istart
//                            is_box is_row im_col ik_sch ioutput for
//                            decrypt_equivalent(). For k_sch and ik_sch, s is
//                            the round key used in that round.
//   on_key_word(row)         after each word w[i], i >= Nk, of the key
//                            expansion, with the columns of the FIPS 197
//                            Appendix A tables.
//
// Teaching code: S-box lookups and the loop in mul() depend on secret bytes,
// so the running time and the cache lines touched depend on the key. Real
// programs use a constant-time implementation such as OpenSSL with AES-NI.

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

class aes {
public:
    static constexpr std::size_t block_size = 16;
    using block = std::array<std::uint8_t, block_size>;

    // One row of the key expansion tables of FIPS 197 Appendix A. The middle
    // columns hold a value only when that step ran for this i.
    struct key_row {
        int i;
        std::uint32_t temp;            // w[i-1]
        bool rot;                      // RotWord, SubWord and Rcon ran (i mod Nk = 0)
        bool sub;                      // SubWord ran (also Nk = 8 and i mod 8 = 4)
        std::uint32_t after_rot_word;
        std::uint32_t after_sub_word;
        std::uint32_t rcon;            // Rcon[i/Nk]
        std::uint32_t after_xor_rcon;
        std::uint32_t w_i_nk;          // w[i-Nk]
        std::uint32_t w;               // w[i] = temp XOR w[i-Nk], temp after the steps above
    };

    // SubBytes() table: multiplicative inverse in GF(2^8), then the affine
    // transformation with constant 0x63 (FIPS 197 section 5.1.1, Table 4).
    static constexpr std::array<std::uint8_t, 256> sbox = {
        0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
        0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
        0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
        0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
        0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
        0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
        0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
        0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
        0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
        0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
        0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
        0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
        0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
        0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
        0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
        0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16};

    // InvSubBytes() table (FIPS 197 section 5.3.2, Table 6).
    static constexpr std::array<std::uint8_t, 256> inv_sbox = {
        0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38, 0xbf, 0x40, 0xa3, 0x9e, 0x81, 0xf3, 0xd7, 0xfb,
        0x7c, 0xe3, 0x39, 0x82, 0x9b, 0x2f, 0xff, 0x87, 0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb,
        0x54, 0x7b, 0x94, 0x32, 0xa6, 0xc2, 0x23, 0x3d, 0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e,
        0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2, 0x76, 0x5b, 0xa2, 0x49, 0x6d, 0x8b, 0xd1, 0x25,
        0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16, 0xd4, 0xa4, 0x5c, 0xcc, 0x5d, 0x65, 0xb6, 0x92,
        0x6c, 0x70, 0x48, 0x50, 0xfd, 0xed, 0xb9, 0xda, 0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d, 0x84,
        0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a, 0xf7, 0xe4, 0x58, 0x05, 0xb8, 0xb3, 0x45, 0x06,
        0xd0, 0x2c, 0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02, 0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b,
        0x3a, 0x91, 0x11, 0x41, 0x4f, 0x67, 0xdc, 0xea, 0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73,
        0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85, 0xe2, 0xf9, 0x37, 0xe8, 0x1c, 0x75, 0xdf, 0x6e,
        0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89, 0x6f, 0xb7, 0x62, 0x0e, 0xaa, 0x18, 0xbe, 0x1b,
        0xfc, 0x56, 0x3e, 0x4b, 0xc6, 0xd2, 0x79, 0x20, 0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd, 0x5a, 0xf4,
        0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31, 0xb1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xec, 0x5f,
        0x60, 0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d, 0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef,
        0xa0, 0xe0, 0x3b, 0x4d, 0xae, 0x2a, 0xf5, 0xb0, 0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61,
        0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6, 0x26, 0xe1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0c, 0x7d};

    // Rcon[j] = x^(j-1) in GF(2^8) as the first byte of a word, j = 1..10
    // (FIPS 197 section 5.2, Table 5). Index 0 is unused.
    static constexpr std::array<std::uint32_t, 11> rcon = {
        0x00000000, 0x01000000, 0x02000000, 0x04000000, 0x08000000, 0x10000000,
        0x20000000, 0x40000000, 0x80000000, 0x1b000000, 0x36000000};

    std::function<void(int round, const char* name, const block& s)> on_step;
    std::function<void(const key_row& row)> on_key_word;

    aes() = default;
    aes(const std::uint8_t* key, std::size_t key_len) { set_key(key, key_len); }

    // KeyExpansion() (FIPS 197 section 5.2): the Nk = key_len / 4 words of
    // the key become 4 * (Nr + 1) words, four per round key. Also builds dw,
    // the schedule of decrypt_equivalent() (section 5.3.5).
    void set_key(const std::uint8_t* key, std::size_t key_len) {
        if (key_len != 16 && key_len != 24 && key_len != 32)
            throw std::invalid_argument("AES key must be 16, 24 or 32 bytes");
        nk = static_cast<int>(key_len / 4);
        nr = nk + 6;
        const int total = 4 * (nr + 1);
        w_.assign(total, 0);
        for (int i = 0; i < nk; ++i)
            w_[i] = std::uint32_t(key[4 * i]) << 24 | std::uint32_t(key[4 * i + 1]) << 16 |
                    std::uint32_t(key[4 * i + 2]) << 8 | key[4 * i + 3];
        for (int i = nk; i < total; ++i) {
            key_row row{};
            row.i = i;
            row.temp = w_[i - 1];
            std::uint32_t temp = w_[i - 1];
            if (i % nk == 0) {
                row.rot = row.sub = true;
                row.after_rot_word = rot_word(temp);
                row.after_sub_word = sub_word(row.after_rot_word);
                row.rcon = rcon[i / nk];
                row.after_xor_rcon = row.after_sub_word ^ row.rcon;
                temp = row.after_xor_rcon;
            } else if (nk > 6 && i % nk == 4) {
                row.sub = true;
                row.after_sub_word = sub_word(temp);
                temp = row.after_sub_word;
            }
            row.w_i_nk = w_[i - nk];
            w_[i] = row.w = w_[i - nk] ^ temp;
            if (on_key_word)
                on_key_word(row);
        }
        dw_ = w_;
        for (int round = 1; round < nr; ++round) {
            block k = round_key(round);
            inv_mix_columns(k);
            for (int c = 0; c < 4; ++c)
                dw_[4 * round + c] = std::uint32_t(k[4 * c]) << 24 | std::uint32_t(k[4 * c + 1]) << 16 |
                                     std::uint32_t(k[4 * c + 2]) << 8 | k[4 * c + 3];
        }
    }

    int rounds() const { return nr; }
    const std::vector<std::uint32_t>& w() const { return w_; }
    const std::vector<std::uint32_t>& dw() const { return dw_; }

    // Round key r of encrypt() as 16 bytes: w[4r] .. w[4r+3].
    block round_key(int r) const { return to_block(&w_[4 * r]); }

    // Cipher() (FIPS 197 section 5.1).
    block encrypt(const block& in) const {
        block s = in;
        step(0, "input", s);
        add_round_key(s, &w_[0]);
        key_step(0, "k_sch", &w_[0]);
        for (int round = 1; round <= nr; ++round) {
            step(round, "start", s);
            sub_bytes(s);
            step(round, "s_box", s);
            shift_rows(s);
            step(round, "s_row", s);
            if (round < nr) {
                mix_columns(s);
                step(round, "m_col", s);
            }
            add_round_key(s, &w_[4 * round]);
            key_step(round, "k_sch", &w_[4 * round]);
        }
        step(nr, "output", s);
        return s;
    }

    void encrypt(const std::uint8_t* in, std::uint8_t* out) const {
        const block c = encrypt(load(in));
        std::copy(c.begin(), c.end(), out);
    }

    // InvCipher() (FIPS 197 section 5.3): the inverse steps in reverse order,
    // round keys from last to first.
    block decrypt(const block& in) const {
        block s = in;
        step(0, "iinput", s);
        add_round_key(s, &w_[4 * nr]);
        key_step(0, "ik_sch", &w_[4 * nr]);
        for (int round = 1; round <= nr; ++round) {
            step(round, "istart", s);
            inv_shift_rows(s);
            step(round, "is_row", s);
            inv_sub_bytes(s);
            step(round, "is_box", s);
            add_round_key(s, &w_[4 * (nr - round)]);
            key_step(round, "ik_sch", &w_[4 * (nr - round)]);
            if (round < nr) {
                step(round, "ik_add", s);
                inv_mix_columns(s);
            }
        }
        step(nr, "ioutput", s);
        return s;
    }

    // EqInvCipher() (FIPS 197 section 5.3.5): the same order of steps as
    // encrypt(), with InvMixColumns() applied to round keys 1 .. Nr-1.
    block decrypt_equivalent(const block& in) const {
        block s = in;
        step(0, "iinput", s);
        add_round_key(s, &dw_[4 * nr]);
        key_step(0, "ik_sch", &dw_[4 * nr]);
        for (int round = 1; round <= nr; ++round) {
            step(round, "istart", s);
            inv_sub_bytes(s);
            step(round, "is_box", s);
            inv_shift_rows(s);
            step(round, "is_row", s);
            if (round < nr) {
                inv_mix_columns(s);
                step(round, "im_col", s);
            }
            add_round_key(s, &dw_[4 * (nr - round)]);
            key_step(round, "ik_sch", &dw_[4 * (nr - round)]);
        }
        step(nr, "ioutput", s);
        return s;
    }

    // xtime(b) = b * x modulo x^8 + x^4 + x^3 + x + 1 (FIPS 197 section 4.2).
    static std::uint8_t xtime(std::uint8_t b) {
        return static_cast<std::uint8_t>((b << 1) ^ ((b & 0x80) ? 0x1b : 0x00));
    }

    // Product in GF(2^8): add a * x^k for every bit k set in b, getting
    // a * x^k from repeated xtime().
    static std::uint8_t mul(std::uint8_t a, std::uint8_t b) {
        std::uint8_t p = 0;
        for (; b != 0; b >>= 1, a = xtime(a))
            if (b & 1)
                p ^= a;
        return p;
    }

    static void sub_bytes(block& s) {
        for (std::uint8_t& x : s)
            x = sbox[x];
    }

    static void inv_sub_bytes(block& s) {
        for (std::uint8_t& x : s)
            x = inv_sbox[x];
    }

    // Row r moves r positions to the left: s'[r][c] = s[r][(c + r) mod 4].
    static void shift_rows(block& s) {
        const block t = s;
        for (int r = 1; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                s[r + 4 * c] = t[r + 4 * ((c + r) % 4)];
    }

    static void inv_shift_rows(block& s) {
        const block t = s;
        for (int r = 1; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                s[r + 4 * ((c + r) % 4)] = t[r + 4 * c];
    }

    // Each column times the matrix whose first row is 02 03 01 01, each next
    // row rotated one place to the right (FIPS 197 section 5.1.3).
    static void mix_columns(block& s) { mix(s, {0x02, 0x03, 0x01, 0x01}); }

    // Inverse matrix, first row 0e 0b 0d 09 (FIPS 197 section 5.3.3).
    static void inv_mix_columns(block& s) { mix(s, {0x0e, 0x0b, 0x0d, 0x09}); }

    // XOR word c of the round key into column c of the state.
    static void add_round_key(block& s, const std::uint32_t* rk) {
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
                s[r + 4 * c] ^= static_cast<std::uint8_t>(rk[c] >> (24 - 8 * r));
    }

    static std::uint32_t sub_word(std::uint32_t x) {
        return std::uint32_t(sbox[x >> 24]) << 24 | std::uint32_t(sbox[(x >> 16) & 0xff]) << 16 |
               std::uint32_t(sbox[(x >> 8) & 0xff]) << 8 | sbox[x & 0xff];
    }

    static std::uint32_t rot_word(std::uint32_t x) { return x << 8 | x >> 24; }

    static block load(const std::uint8_t* p) {
        block b;
        std::copy(p, p + block_size, b.begin());
        return b;
    }

    // Four key schedule words as the 16 bytes of a round key.
    static block to_block(const std::uint32_t* words) {
        block b;
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
                b[4 * c + r] = static_cast<std::uint8_t>(words[c] >> (24 - 8 * r));
        return b;
    }

    // Hex digits to bytes; spaces are skipped.
    static std::vector<std::uint8_t> from_hex(const std::string& hex) {
        std::string digits;
        for (char ch : hex)
            if (ch != ' ')
                digits += ch;
        if (digits.size() % 2 != 0)
            throw std::invalid_argument("odd number of hex digits");
        std::vector<std::uint8_t> out(digits.size() / 2);
        for (std::size_t i = 0; i < out.size(); ++i)
            out[i] = static_cast<std::uint8_t>(std::stoul(digits.substr(2 * i, 2), nullptr, 16));
        return out;
    }

    static std::string to_hex(const std::uint8_t* p, std::size_t n) {
        static const char digit[] = "0123456789abcdef";
        std::string out;
        for (std::size_t i = 0; i < n; ++i) {
            out += digit[p[i] >> 4];
            out += digit[p[i] & 0x0f];
        }
        return out;
    }

    static std::string to_hex(const block& b) { return to_hex(b.data(), b.size()); }

private:
    // out[r] = m[0] * col[r] ^ m[1] * col[r+1] ^ m[2] * col[r+2] ^ m[3] * col[r+3],
    // rows taken mod 4.
    static void mix(block& s, const std::array<std::uint8_t, 4>& m) {
        for (int c = 0; c < 4; ++c) {
            std::uint8_t* col = &s[4 * c];
            std::uint8_t out[4];
            for (int r = 0; r < 4; ++r)
                out[r] = mul(m[0], col[r]) ^ mul(m[1], col[(r + 1) % 4]) ^
                         mul(m[2], col[(r + 2) % 4]) ^ mul(m[3], col[(r + 3) % 4]);
            std::copy(out, out + 4, col);
        }
    }

    void step(int round, const char* name, const block& s) const {
        if (on_step)
            on_step(round, name, s);
    }

    void key_step(int round, const char* name, const std::uint32_t* rk) const {
        if (on_step)
            on_step(round, name, to_block(rk));
    }

    int nk = 0;
    int nr = 0;
    std::vector<std::uint32_t> w_;
    std::vector<std::uint32_t> dw_;
};
