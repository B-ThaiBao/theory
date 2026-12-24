// The TLS 1.3 key schedule functions of RFC 9846 section 7.1 (unchanged from
// RFC 8446 section 7.1): HKDF-Extract, HKDF-Expand, HKDF-Expand-Label and
// Derive-Secret. HMAC and the hash come from OpenSSL's libcrypto; nothing here
// uses OpenSSL's TLS code. The programs in key-schedule.md include this file.
#pragma once
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;

inline bytes cat(bytes a, const bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

inline std::string hex(const bytes& b, size_t max_bytes = SIZE_MAX) {
    static const char digits[] = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < b.size() && i < max_bytes; i++) {
        s += digits[b[i] >> 4];
        s += digits[b[i] & 15];
    }
    return s;
}

inline bytes from_hex(const std::string& s) {
    bytes out;
    for (size_t i = 0; i + 1 < s.size(); i += 2) out.push_back(std::stoi(s.substr(i, 2), nullptr, 16));
    return out;
}

inline size_t hash_len(const EVP_MD* md) { return EVP_MD_get_size(md); }

// "0" of the key schedule: Hash.length zero bytes.
inline bytes zeros(const EVP_MD* md) { return bytes(hash_len(md), 0); }

inline bytes digest(const EVP_MD* md, const bytes& data) {
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    EVP_Digest(data.data(), data.size(), out, &len, md, nullptr);
    return bytes(out, out + len);
}

inline bytes hmac(const EVP_MD* md, const bytes& key, const bytes& data) {
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    HMAC(md, key.data(), key.size(), data.data(), data.size(), out, &len);
    return bytes(out, out + len);
}

// HKDF (RFC 5869). Extract is one HMAC keyed with the salt. Expand chains
// T(i) = HMAC(PRK, T(i-1) | info | i) and keeps the first LENGTH bytes.
inline bytes hkdf_extract(const EVP_MD* md, const bytes& salt, const bytes& ikm) { return hmac(md, salt, ikm); }

inline bytes hkdf_expand(const EVP_MD* md, const bytes& prk, const bytes& info, size_t length) {
    if (length > 255 * hash_len(md)) throw std::length_error("HKDF-Expand: length > 255 * HashLen");
    bytes out, t;
    for (unsigned i = 1; out.size() < length; i++) {
        t = hmac(md, prk, cat(cat(t, info), bytes{static_cast<unsigned char>(i)}));
        out = cat(out, t);
    }
    out.resize(length);
    return out;
}

// struct { uint16 length; opaque label<7..255> = "tls13 " + Label;
//          opaque context<0..255>; } HkdfLabel;
inline bytes hkdf_label(const std::string& label, const bytes& context, size_t length) {
    const std::string full = "tls13 " + label;
    if (full.size() < 7 || full.size() > 255 || context.size() > 255 || length > 0xffff)
        throw std::length_error("HkdfLabel: field out of range");
    bytes info{static_cast<unsigned char>(length >> 8), static_cast<unsigned char>(length),
               static_cast<unsigned char>(full.size())};
    info.insert(info.end(), full.begin(), full.end());
    info.push_back(static_cast<unsigned char>(context.size()));
    return cat(info, context);
}

inline bytes expand_label(const EVP_MD* md, const bytes& secret, const std::string& label, const bytes& context,
                          size_t length) {
    return hkdf_expand(md, secret, hkdf_label(label, context, length), length);
}

// MESSAGES is the concatenation of whole handshake messages, each with its
// 4-byte header (type and 24-bit length), without record headers.
inline bytes derive_secret(const EVP_MD* md, const bytes& secret, const std::string& label, const bytes& messages) {
    return expand_label(md, secret, label, digest(md, messages), hash_len(md));
}
