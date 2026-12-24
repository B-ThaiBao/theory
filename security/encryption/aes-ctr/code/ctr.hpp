// ctr.hpp - CTR mode of operation (NIST SP 800-38A section 6.5) on top of
// aes.hpp, header-only.
//
// Companion code for aes-ctr.md. CTR turns the AES block function into a
// stream cipher: keystream block j is O_j = E_K(T_j), the encryption of
// counter block T_j, and each data byte is XORed with one keystream byte. So
// one call both encrypts and decrypts, and only the encryption direction of
// AES is used. The counter blocks are T_1, the initial counter block, and
// T_(j+1) = next(T_j), where next is one of:
//
//   inc128  adds 1 to the whole block read as a big-endian 128-bit integer,
//           mod 2^128: the standard incrementing function of SP 800-38A
//           Appendix B.1 with m = 128, as in OpenSSL EVP aes-*-ctr
//   inc32   adds 1 to the last 4 bytes only, mod 2^32, and leaves the first
//           12 bytes alone: inc_32 of SP 800-38D section 6.2, used by GCM
//
//   aes k(key, 16);
//   ctr::xor_stream(k, t1, in, out, len);              // inc128
//   ctr::xor_stream(k, t1, in, out, len, ctr::inc32);  // inc32
//
// Teaching code: aes.hpp is not constant-time (aes.md section 11).

#pragma once

#include "../../aes/code/aes.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace ctr {

using block = aes::block;
using next_fn = void (*)(block&);

// Adds 1 to the last n bytes of t, read as a big-endian integer, mod 2^(8n).
inline void inc_last(block& t, int n) {
    for (int i = 15; i >= 16 - n; --i)
        if (++t[i] != 0)
            return;
}

inline void inc128(block& t) { inc_last(t, 16); }
inline void inc32(block& t) { inc_last(t, 4); }

// out = in XOR O_1 O_2 ... with O_j = E_K(T_j) and T_1 = t. The last block
// uses only the keystream bytes it needs (MSB_u(O_n) in SP 800-38A), so the
// data needs no padding and len can be any number of bytes.
inline void xor_stream(const aes& k, block t, const std::uint8_t* in, std::uint8_t* out,
                       std::size_t len, next_fn next = inc128) {
    for (std::size_t done = 0; done < len; done += aes::block_size) {
        const block o = k.encrypt(t);
        const std::size_t n = std::min(aes::block_size, len - done);
        for (std::size_t i = 0; i < n; ++i)
            out[done + i] = in[done + i] ^ o[i];
        next(t);
    }
}

}  // namespace ctr
