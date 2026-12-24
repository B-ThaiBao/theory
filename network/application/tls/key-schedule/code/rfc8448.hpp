// Reads the values that RFC 8448 prints for each step of its handshake traces.
// A step starts with a title line such as `{server}  extract secret "early":`
// and lists fields as `name (N octets):  hex bytes`. A value may continue over
// several lines and over page breaks. Also computes the X25519 shared secret
// from the keys the traces print.
#pragma once
#include <cctype>
#include <fstream>
#include <regex>
#include <stdexcept>
#include <string>
#include <vector>
#include "key_schedule.hpp"

struct rfc8448 {
    std::vector<std::string> lines;
    size_t from = 0;

    explicit rfc8448(const char* path) {
        std::ifstream in(path);
        for (std::string l; std::getline(in, l);) lines.push_back(l);
        if (lines.empty()) throw std::runtime_error("cannot read RFC 8448 text");
    }

    // Moves the cursor past the title of a section, such as
    // "4.  Resumed 0-RTT Handshake". The table of contents is indented, so
    // only a line that starts with TITLE matches.
    void section(const std::string& title) {
        for (size_t i = from; i < lines.size(); i++)
            if (lines[i].rfind(title, 0) == 0) {
                from = i + 1;
                return;
            }
        throw std::runtime_error("no section in RFC 8448: " + title);
    }

    // Moves the cursor past the next line that contains TEXT, such as a step
    // title "create an ephemeral P-256 key pair".
    void seek(const std::string& text) { from = find(text, from) + 1; }

    // FIELD of the first step at or after the cursor whose title contains STEP.
    bytes value(const std::string& step, const std::string& field) const {
        size_t i = find(step, from);
        for (i++; !starts_field(lines[i], field); i++)
            if (lines[i].rfind("   {", 0) == 0) throw std::runtime_error("no " + field + " in " + step);
        std::string text = lines[i].substr(lines[i].find("):") + 2);
        static const std::regex hex_only(R"(^\s+([0-9a-f]{2} ?)+\s*$)");
        for (i++; i < lines.size(); i++) {
            const std::string& l = lines[i];
            bool page = l.empty() || l[0] == '\f' || l.rfind("Thomson", 0) == 0 || l.rfind("RFC 8448", 0) == 0;
            if (std::regex_match(l, hex_only)) text += l;
            else if (!page) break;
        }
        bytes out;
        for (size_t p = 0; p + 1 < text.size(); p++)
            if (isxdigit(text[p]) && isxdigit(text[p + 1])) out.push_back(std::stoi(text.substr(p++, 2), nullptr, 16));
        return out;
    }

private:
    size_t find(const std::string& text, size_t start) const {
        for (size_t i = start; i < lines.size(); i++)
            if (lines[i].find(text) != std::string::npos) return i;
        throw std::runtime_error("not found in RFC 8448: " + text);
    }
    static bool starts_field(const std::string& line, const std::string& field) {
        size_t p = line.find_first_not_of(' ');
        return p != std::string::npos && line.compare(p, field.size() + 2, field + " (") == 0;
    }
};

// X25519 of a private key and the peer's public key, both as printed. The
// traces print private keys before clamping (RFC 8448 erratum 5645); OpenSSL
// clamps a copy of the key at each use (RFC 7748 section 5), so they work as is.
inline bytes x25519(const bytes& priv, const bytes& peer) {
    EVP_PKEY* mine = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, priv.data(), priv.size());
    EVP_PKEY* theirs = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, peer.data(), peer.size());
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new(mine, nullptr);
    bytes out(32);
    size_t len = out.size();
    EVP_PKEY_derive_init(ctx);
    EVP_PKEY_derive_set_peer(ctx, theirs);
    EVP_PKEY_derive(ctx, out.data(), &len);
    EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(theirs);
    EVP_PKEY_free(mine);
    return out;
}
