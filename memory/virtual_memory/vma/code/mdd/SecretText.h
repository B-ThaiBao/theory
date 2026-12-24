#pragma once
/* FD-8748: a password the Operator typed, kept out of mdd's core dumps.
 *
 * The Support Package runs gcore on mdd, and the core goes into the package. Anything mdd ever
 * held in ordinary memory can be in it: freed memory is not cleared. A SecretText holds its bytes
 * in pages of their own, marked MADV_DONTDUMP (a core dump, gcore included, leaves them out) and
 * locked (never written to the swap file), and clears them when it goes away.
 *
 * TakePayloadSecret lifts such a password out of a request before the request is parsed, so the
 * parsed message, which is copied to the handler thread and freed without clearing, never holds
 * it. */
#include <openssl/crypto.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <vector>

class SecretText {
public:
    SecretText() = default;

    /* Room for `maxBytes` bytes. Throws std::bad_alloc when no pages can be mapped. */
    explicit SecretText(std::size_t maxBytes) {
        const auto page = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
        _mapped = ((maxBytes + 1 + page - 1) / page) * page;
        void *pages = ::mmap(nullptr, _mapped, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (pages == MAP_FAILED) {
            _mapped = 0;
            throw std::bad_alloc();
        }
        _data = static_cast<char *>(pages);
        _excludedFromCoreDumps = ::madvise(pages, _mapped, MADV_DONTDUMP) == 0;
        _locked = ::mlock(pages, _mapped) == 0;
        _capacity = maxBytes;
    }

    SecretText(const SecretText &) = delete;
    SecretText &operator=(const SecretText &) = delete;
    SecretText(SecretText &&other) noexcept { Take(other); }
    SecretText &operator=(SecretText &&other) noexcept {
        if (this != &other) {
            Release();
            Take(other);
        }
        return *this;
    }
    ~SecretText() { Release(); }

    /* False when the text is full. */
    bool Append(char c) {
        if (_size >= _capacity)
            return false;
        _data[_size++] = c;
        _data[_size] = '\0';
        return true;
    }

    const char *c_str() const { return _data != nullptr ? _data : ""; }
    std::size_t size() const { return _size; }
    bool empty() const { return _size == 0; }
    /* True when a core dump of the process leaves these bytes out. */
    bool ExcludedFromCoreDumps() const { return _excludedFromCoreDumps; }
    /* True when the bytes can never be written to swap. */
    bool Locked() const { return _locked; }

private:
    void Take(SecretText &other) noexcept {
        _data = other._data;
        _mapped = other._mapped;
        _capacity = other._capacity;
        _size = other._size;
        _excludedFromCoreDumps = other._excludedFromCoreDumps;
        _locked = other._locked;
        other._data = nullptr;
        other._mapped = other._capacity = other._size = 0;
        other._excludedFromCoreDumps = other._locked = false;
    }

    void Release() noexcept {
        if (_data == nullptr)
            return;
        OPENSSL_cleanse(_data, _mapped);
        if (_locked)
            ::munlock(_data, _mapped);
        ::munmap(_data, _mapped);
        _data = nullptr;
        _mapped = _capacity = _size = 0;
        _excludedFromCoreDumps = _locked = false;
    }

    char *_data = nullptr;
    std::size_t _mapped = 0;
    std::size_t _capacity = 0;
    std::size_t _size = 0;
    bool _excludedFromCoreDumps = false;
    bool _locked = false;
};

namespace secret_text_detail {

inline void SkipSpace(const std::string &s, std::size_t &i) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r'))
        ++i;
}

/* `i` on the opening quote; leaves it past the closing one. */
inline bool SkipString(const std::string &s, std::size_t &i) {
    if (i >= s.size() || s[i] != '"')
        return false;
    for (++i; i < s.size(); ++i) {
        if (s[i] == '\\')
            ++i;
        else if (s[i] == '"') {
            ++i;
            return true;
        }
    }
    return false;
}

inline bool SkipValue(const std::string &s, std::size_t &i) {
    SkipSpace(s, i);
    if (i >= s.size())
        return false;
    if (s[i] == '"')
        return SkipString(s, i);
    if (s[i] == '{' || s[i] == '[') {
        int depth = 0;
        while (i < s.size()) {
            const char c = s[i];
            if (c == '"') {
                if (!SkipString(s, i))
                    return false;
                continue;
            }
            ++i;
            if (c == '{' || c == '[')
                ++depth;
            else if ((c == '}' || c == ']') && --depth == 0)
                return true;
        }
        return false;
    }
    const auto start = i;
    while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']' && s[i] != ' ' && s[i] != '\t' && s[i] != '\n' && s[i] != '\r')
        ++i;
    return i > start;
}

/* Positions of the values of every member called `name` in the object at `i`, in order. False
 * when the text is not an object. A key written with escapes is not `name`. */
inline bool FindMembers(const std::string &s, std::size_t i, std::string_view name, std::vector<std::size_t> &values) {
    values.clear();
    SkipSpace(s, i);
    if (i >= s.size() || s[i] != '{')
        return false;
    ++i;
    SkipSpace(s, i);
    if (i < s.size() && s[i] == '}')
        return true;
    while (i < s.size()) {
        SkipSpace(s, i);
        const auto keyStart = i;
        if (!SkipString(s, i))
            return false;
        const std::string_view key(s.data() + keyStart + 1, i - keyStart - 2);
        SkipSpace(s, i);
        if (i >= s.size() || s[i] != ':')
            return false;
        ++i;
        SkipSpace(s, i);
        const auto valueStart = i;
        if (!SkipValue(s, i))
            return false;
        if (key == name)
            values.push_back(valueStart);
        SkipSpace(s, i);
        if (i < s.size() && s[i] == ',') {
            ++i;
            continue;
        }
        return i < s.size() && s[i] == '}';
    }
    return false;
}

inline int HexDigit(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

inline bool ReadHex4(const std::string &s, std::size_t at, std::uint32_t &out) {
    if (at + 4 > s.size())
        return false;
    out = 0;
    for (std::size_t k = at; k < at + 4; ++k) {
        const int d = HexDigit(s[k]);
        if (d < 0)
            return false;
        out = (out << 4) | static_cast<std::uint32_t>(d);
    }
    return true;
}

inline bool AppendUtf8(SecretText &out, std::uint32_t cp) {
    if (cp < 0x80)
        return out.Append(static_cast<char>(cp));
    if (cp < 0x800)
        return out.Append(static_cast<char>(0xC0 | (cp >> 6))) && out.Append(static_cast<char>(0x80 | (cp & 0x3F)));
    if (cp < 0x10000)
        return out.Append(static_cast<char>(0xE0 | (cp >> 12))) && out.Append(static_cast<char>(0x80 | ((cp >> 6) & 0x3F))) &&
                out.Append(static_cast<char>(0x80 | (cp & 0x3F)));
    return out.Append(static_cast<char>(0xF0 | (cp >> 18))) && out.Append(static_cast<char>(0x80 | ((cp >> 12) & 0x3F))) &&
            out.Append(static_cast<char>(0x80 | ((cp >> 6) & 0x3F))) && out.Append(static_cast<char>(0x80 | (cp & 0x3F)));
}

/* Decodes the JSON string whose characters are s[begin, end) (no quotes). */
inline bool DecodeString(const std::string &s, std::size_t begin, std::size_t end, SecretText &out) {
    for (std::size_t j = begin; j < end; ++j) {
        if (s[j] != '\\') {
            if (!out.Append(s[j]))
                return false;
            continue;
        }
        if (++j >= end)
            return false;
        char plain = 0;
        switch (s[j]) {
            case '"':
                plain = '"';
                break;
            case '\\':
                plain = '\\';
                break;
            case '/':
                plain = '/';
                break;
            case 'b':
                plain = '\b';
                break;
            case 'f':
                plain = '\f';
                break;
            case 'n':
                plain = '\n';
                break;
            case 'r':
                plain = '\r';
                break;
            case 't':
                plain = '\t';
                break;
            case 'u': {
                std::uint32_t cp = 0;
                if (j + 4 >= end || !ReadHex4(s, j + 1, cp))
                    return false;
                j += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    std::uint32_t low = 0;
                    if (j + 6 < end && s[j + 1] == '\\' && s[j + 2] == 'u' && ReadHex4(s, j + 3, low) && low >= 0xDC00 && low <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                        j += 6;
                    } else {
                        return false;
                    }
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    return false;
                }
                if (!AppendUtf8(out, cp))
                    return false;
                continue;
            }
            default:
                return false;
        }
        if (!out.Append(plain))
            return false;
    }
    return true;
}

/* Removes s[begin, end) in place: the bytes are shifted over, never copied elsewhere, and the
 * vacated tail is cleared before the string shrinks. */
inline void EraseInPlace(std::string &s, std::size_t begin, std::size_t end) {
    const auto removed = end - begin;
    const auto oldSize = s.size();
    std::memmove(&s[begin], s.data() + end, oldSize - end);
    OPENSSL_cleanse(&s[oldSize - removed], removed);
    s.resize(oldSize - removed);
}

} // namespace secret_text_detail

/* Moves the string value of `payload.<member>` out of the request text `frame` into `out`.
 * Every string member of that name in the request's payload is emptied in place
 * ("<member>":""), so a parse of `frame` holds no trace of any of them; `out` gets the value of
 * the last one, as a JSON parse would. True when `out` now holds a non-empty value. Nothing
 * changes when the payload has no such member or the request is not well-formed (it then
 * fails to parse anyway). */
inline bool TakePayloadSecret(std::string &frame, std::string_view member, SecretText &out) {
    using namespace secret_text_detail;
    std::vector<std::size_t> payloads;
    std::vector<std::size_t> values;
    if (!FindMembers(frame, 0, "payload", payloads) || payloads.empty() || frame[payloads.back()] != '{' ||
            !FindMembers(frame, payloads.back(), member, values) || values.empty())
        return false;
    // Last member first: erasing it leaves the positions of the earlier ones valid.
    bool last = true;
    bool taken = false;
    for (auto it = values.rbegin(); it != values.rend(); ++it, last = false) {
        const auto value = *it;
        auto closing = value;
        if (frame[value] != '"' || !SkipString(frame, closing))
            continue;
        const auto begin = value + 1;
        const auto end = closing - 1;
        if (begin == end)
            continue;
        SecretText decoded(end - begin);
        const bool ok = DecodeString(frame, begin, end, decoded);
        EraseInPlace(frame, begin, end);
        if (last && ok) {
            out = std::move(decoded);
            taken = true;
        }
    }
    return taken;
}
