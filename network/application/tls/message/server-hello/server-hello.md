# Thông điệp ServerHello và tham số của server (TLS ServerHello)

> Đọc sau [client-hello.md](../client-hello/client-hello.md) và [handshake.md](../../handshake/handshake.md). Note client-hello nói client gửi những lựa chọn nào. Note này nói server trả lời ra sao, và client kiểm câu trả lời thế nào. Note đi qua từng byte của ServerHello và HelloRetryRequest, quy tắc server chọn phiên bản, cipher suite và nhóm khóa (named group), rồi cơ chế chống hạ cấp (downgrade protection). Mục 6 và 7 nói về hai thông điệp mã hóa đầu tiên của server, EncryptedExtensions và CertificateRequest.
>
> Điều đáng ngạc nhiên nhất: kẻ ở giữa (man-in-the-middle) xóa TLS 1.3 khỏi ClientHello thì client nhận ra ngay từ 8 byte cuối của random server, `44 4F 57 4E 47 52 44 01`. Kẻ ở giữa ghi đè thêm 8 byte đó bằng 0 thì client vẫn phát hiện, vì lab dùng trao đổi khóa ECDHE. Chữ ký trong ServerKeyExchange không còn khớp, và client trả alert `decrypt_error` (mục 5).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, OpenSSL 3.0.2 (gói Ubuntu 3.0.2-0ubuntu1.30; link tới source trỏ tag openssl-3.0.2), curl 7.81, g++ 11.4 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root. `tlsnet.sh` dùng `tc` netem để link WAN trễ 10 ms mỗi chiều. Lệnh `tc` đó tự nạp module `sch_netem` nếu kernel chưa nạp ([sch_api.c#L1278](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_api.c#L1278)).

## 1. Ý chính cần nắm

> ServerHello là thông điệp handshake bản rõ (plaintext) cuối cùng của server trong TLS 1.3. Nó chốt phiên bản, cipher suite và nhóm khóa, và mang khóa công khai ECDHE tạm thời của server. Client so từng trường với ClientHello đã gửi, và gửi alert ngay khi một trường sai. Client không kiểm giá trị của `legacy_version`, nhưng trường này nằm trong transcript, nên sửa nó thì handshake hỏng ở record mã hóa đầu tiên. Server có TLS 1.3 mà phải chọn TLS 1.2 thì đặt dấu hiệu hạ cấp (downgrade sentinel) `DOWNGRD 01` vào cuối random, để client phát hiện ClientHello bị sửa trên đường.

- **Là gì**: thông điệp handshake loại 2 của RFC 8446 [mục 4.1.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.3). HelloRetryRequest (HRR) dùng cùng khuôn đó. Ba trường legacy của TLS 1.2 (`legacy_version`, `legacy_session_id_echo`, `legacy_compression_method`) được giữ để middlebox cũ cho qua.
- **Để làm gì**: báo cho client biết server đã chọn gì trong các lựa chọn client gửi, và gửi khóa công khai ECDHE tạm thời của server để hai bên tính bí mật chung (shared secret, [key-schedule.md](../../key-schedule/key-schedule.md) mục 3).
- **Server chọn thế nào**: server OpenSSL mặc định chọn cipher suite và key share theo thứ tự của client (mục 3). Không có key share dùng được thì server gửi HelloRetryRequest, tốn thêm một RTT. Sau HRR, ClientHello 1 vào transcript dưới dạng hash, nên server không trạng thái chỉ cần gửi hash đó cho client giữ trong cookie (mục 4).
- **Vì sao dấu hiệu hạ cấp không xóa được**: với TLS 1.2, random của server nằm trong phần được ký của ServerKeyExchange (mục 5.2).
- **Hai thông điệp mã hóa đi sau**: EncryptedExtensions ([RFC 8446 mục 4.3.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.3.1)) chở các extension trả lời không cần cho việc tính khóa, như ALPN, dưới mã hóa (mục 6). CertificateRequest ([RFC 8446 mục 4.3.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.3.2)) đòi chứng chỉ của client, trong hay sau handshake (mục 7).
- **Vì sao cần hiểu từng byte**: bốn sự cố sau chỉ giải thích được từ các trường của ServerHello và quy tắc chọn của server. Handshake tốn thêm một RTT vì server gửi HelloRetryRequest (mục 4). Client trả `illegal_parameter` với lý do OpenSSL `inappropriate fallback` (mục 5). Handshake TLS 1.3 hỏng khi middlebox sửa session ID (mục 2.3). Server không chọn suite đứng đầu danh sách đã cấu hình cho nó, vì OpenSSL mặc định theo thứ tự của client (mục 3).

## 2. Cấu trúc ServerHello

### 2.1. Đọc ServerHello từ capture

Lab dưới đây tải một trang bằng curl, ghi key log vào `sh.keys` và lưu frame của laptop vào `sh.pcap`. Lab dùng `office.sh`, `tlsnet.sh` và `capture.cpp` của [tls.md](../../tls.md) mục 3.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The laptop fetches a
# page with curl, which writes its TLS secrets to sh.keys. The laptop's
# frames are saved in sh.pcap. Needs no root:
#   unshare --user --map-root-user --net --mount bash sh.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
tls_server
./capture laptop:eth0 1000 sh.pcap & capture=$!
sleep 0.2
SSLKEYLOGFILE=sh.keys https https://www.example.net/index.html -o /dev/null
wait $capture
```

</details>

Chương trình `hello` đọc capture và làm lại các bước client làm khi nhận ServerHello. Nó ghép payload TCP thành record và in ServerHello hay HelloRetryRequest từng trường: offset trong record, độ dài, byte, nghĩa. Trường dài hơn 13 byte được in rút gọn: 4 byte đầu, `..`, rồi 8 byte cuối. Nhờ vậy 8 byte cuối của random, chỗ đặt dấu hiệu hạ cấp ở mục 5, luôn hiện ra. Hàng để trống tên là nội dung của trường ở hàng trên, như 32 byte session ID hay từng phần tử của một danh sách. Sau đó nó chạy các bước kiểm của client theo RFC 8446, so với ClientHello đã gửi. Có key log thì nó giải mã handshake của server như `records.cpp` ở [record.md](../../record/record.md) mục 3. EncryptedExtensions và CertificateRequest được in từng trường. Finished của server được tính lại từ transcript, theo cách ở [authentication.md](../authentication/authentication.md) mục 4. Các mục sau dùng lại chương trình này.

<details>
<summary>Code</summary>

```cpp
// Read the hello messages of one TLS connection from a capture and check
// them as a client does. A ServerHello or a HelloRetryRequest is printed
// field by field: offset in its record, length, bytes, meaning. Then come the
// client's checks against the ClientHello it answers. With the key log of
// the connection, the server's encrypted handshake is opened too:
// EncryptedExtensions and CertificateRequest are printed field by field, with
// offsets in the message, and the server's Finished is computed again from
// the transcript, with the message_hash rule after a HelloRetryRequest.
// One connection per capture, server port 443, no lost segments.
//   g++ -std=c++17 -O2 -Wall -Wextra hello.cpp -o hello -lcrypto
//   ./hello sh.pcap sh.keys
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/x509.h>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;

static std::string hex(const unsigned char* p, size_t n) {
    static const char digits[] = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) s += digits[p[i] >> 4], s += digits[p[i] & 15];
    return s;
}
static std::string brief(const unsigned char* p, size_t n) {   // long fields: first 4 and last 8 bytes
    return n <= 13 ? hex(p, n) : hex(p, 4) + ".." + hex(p + n - 8, 8);
}
static int u16(const bytes& m, size_t at) { return m[at] << 8 | m[at + 1]; }
static bool has(const std::vector<int>& v, int x) {
    for (int y : v)
        if (y == x) return true;
    return false;
}

static std::string suite_name(int s) {
    switch (s) {
        case 0x1301: return "TLS_AES_128_GCM_SHA256";
        case 0x1302: return "TLS_AES_256_GCM_SHA384";
        case 0x1303: return "TLS_CHACHA20_POLY1305_SHA256";
        case 0xc02b: return "ECDHE-ECDSA-AES128-GCM-SHA256";
        case 0xc02c: return "ECDHE-ECDSA-AES256-GCM-SHA384";
        case 0xcca9: return "ECDHE-ECDSA-CHACHA20-POLY1305";
    }
    return "unknown";
}
static std::string group_name(int g) {
    switch (g) {
        case 0x0017: return "secp256r1";
        case 0x0018: return "secp384r1";
        case 0x0019: return "secp521r1";
        case 0x001d: return "x25519";
        case 0x001e: return "x448";
        case 0x0100: return "ffdhe2048";
        case 0x0101: return "ffdhe3072";
        case 0x0102: return "ffdhe4096";
        case 0x0103: return "ffdhe6144";
        case 0x0104: return "ffdhe8192";
    }
    return "unknown";
}
static std::string ext_name(int t) {
    switch (t) {
        case 0: return "server_name";
        case 1: return "max_fragment_length";
        case 5: return "status_request";
        case 10: return "supported_groups";
        case 11: return "ec_point_formats";
        case 13: return "signature_algorithms";
        case 16: return "application_layer_protocol_negotiation";
        case 18: return "signed_certificate_timestamp";
        case 22: return "encrypt_then_mac";
        case 23: return "extended_master_secret";
        case 35: return "session_ticket";
        case 41: return "pre_shared_key";
        case 42: return "early_data";
        case 43: return "supported_versions";
        case 44: return "cookie";
        case 45: return "psk_key_exchange_modes";
        case 47: return "certificate_authorities";
        case 48: return "oid_filters";
        case 49: return "post_handshake_auth";
        case 50: return "signature_algorithms_cert";
        case 51: return "key_share";
        case 0xff01: return "renegotiation_info";
    }
    return "unknown";
}
static std::string version_name(int v) {
    switch (v) {
        case 0x0304: return "TLS 1.3";
        case 0x0303: return "TLS 1.2";
        case 0x0302: return "TLS 1.1";
        case 0x0301: return "TLS 1.0";
    }
    return "unknown";
}
static std::string sigalg_name(int s) {
    switch (s) {
        case 0x0403: return "ecdsa_secp256r1_sha256";
        case 0x0503: return "ecdsa_secp384r1_sha384";
        case 0x0603: return "ecdsa_secp521r1_sha512";
        case 0x0807: return "ed25519";
        case 0x0808: return "ed448";
        case 0x0809: return "rsa_pss_pss_sha256";
        case 0x080a: return "rsa_pss_pss_sha384";
        case 0x080b: return "rsa_pss_pss_sha512";
        case 0x0804: return "rsa_pss_rsae_sha256";
        case 0x0805: return "rsa_pss_rsae_sha384";
        case 0x0806: return "rsa_pss_rsae_sha512";
        case 0x0401: return "rsa_pkcs1_sha256";
        case 0x0501: return "rsa_pkcs1_sha384";
        case 0x0601: return "rsa_pkcs1_sha512";
        case 0x0303: return "ecdsa_sha224";
        case 0x0301: return "rsa_pkcs1_sha224";
        case 0x0302: return "dsa_sha224";
        case 0x0402: return "dsa_sha256";
        case 0x0502: return "dsa_sha384";
        case 0x0602: return "dsa_sha512";
    }
    return "unknown";
}
static std::string message_name(int t) {
    switch (t) {
        case 1: return "ClientHello";
        case 2: return "ServerHello";
        case 4: return "NewSessionTicket";
        case 8: return "EncryptedExtensions";
        case 11: return "Certificate";
        case 12: return "ServerKeyExchange";
        case 13: return "CertificateRequest";
        case 14: return "ServerHelloDone";
        case 15: return "CertificateVerify";
        case 16: return "ClientKeyExchange";
        case 20: return "Finished";
    }
    return "unknown";
}

static void row(size_t at, size_t len, const std::string& field, const std::string& value, const std::string& meaning) {
    printf("%4zu %3zu  %-26s %-26s %s\n", at, len, field.c_str(), value.c_str(), meaning.c_str());
}
static void row(const bytes& m, size_t base, size_t at, size_t len, const std::string& field, const std::string& meaning) {
    row(base + at, len, field, brief(&m[at], len), meaning);
}
static void check(const std::string& rule, bool ok, const std::string& detail) {
    printf("  %-48s %s%s\n", rule.c_str(), ok ? "yes" : "NO", detail.empty() ? "" : (", " + detail).c_str());
}

struct client_hello {
    bytes message, random, session_id, cookie;
    std::vector<int> suites, versions, groups, shares, extensions;
    int identities = 0;                                // PSK identities offered
};
static std::vector<client_hello> clients;              // ClientHello 1, and 2 after a HelloRetryRequest
static std::vector<bytes> transcript;                 // handshake messages in the order sent
static std::vector<std::string> names;                // and their names
static int hrr_suite = 0, hrr_group = 0, version = 0;
static bytes hrr_cookie;
static const EVP_MD* md = EVP_sha256();
static const EVP_CIPHER* aead = nullptr;

static client_hello parse_client_hello(const bytes& m) {
    client_hello c;
    c.message = m;
    c.random.assign(m.begin() + 6, m.begin() + 38);
    size_t at = 38;
    c.session_id.assign(m.begin() + at + 1, m.begin() + at + 1 + m[at]);
    at += 1 + m[at];
    for (int i = 0; i < u16(m, at); i += 2) c.suites.push_back(u16(m, at + 2 + i));
    at += 2 + u16(m, at);
    at += 1 + m[at];                                  // legacy_compression_methods
    size_t end = at + 2 + u16(m, at);
    for (at += 2; at + 4 <= end; at += 4 + u16(m, at + 2)) {
        int type = u16(m, at);
        size_t d = at + 4;
        c.extensions.push_back(type);
        if (type == 43)
            for (int i = 0; i < m[d]; i += 2) c.versions.push_back(u16(m, d + 1 + i));
        if (type == 10)
            for (int i = 0; i < u16(m, d); i += 2) c.groups.push_back(u16(m, d + 2 + i));
        if (type == 51)
            for (size_t e = d + 2; e < d + 2 + u16(m, d); e += 4 + u16(m, e + 2)) c.shares.push_back(u16(m, e));
        if (type == 44) c.cookie.assign(m.begin() + d + 2, m.begin() + d + 2 + u16(m, d));
        if (type == 41)
            for (size_t e = d + 2; e < d + 2 + u16(m, d); e += 6 + u16(m, e)) c.identities++;
    }
    return c;
}

static std::string groups_text(const std::vector<int>& g) {
    std::string s;
    for (int x : g) s += (s.empty() ? "" : " ") + group_name(x);
    return s.empty() ? "none" : s;
}

static bytes digest(const bytes& data) {
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int n = 0;
    EVP_Digest(data.data(), data.size(), out, &n, md, nullptr);
    return bytes(out, out + n);
}

static void print_client_hello(const client_hello& c) {
    std::string versions;
    for (int v : c.versions) versions += (versions.empty() ? "" : ", ") + version_name(v);
    if (versions.empty()) versions = "none";
    printf("ClientHello %zu, %zu bytes: legacy_session_id %s, %zu cipher suites, versions %s, key_share %s, %s\n",
           clients.size(), c.message.size(),
           c.session_id.empty() ? "empty" : brief(c.session_id.data(), c.session_id.size()).c_str(), c.suites.size(),
           versions.c_str(), groups_text(c.shares).c_str(),
           c.cookie.empty() ? "no cookie"
                            : ("cookie " + brief(c.cookie.data(), c.cookie.size()) + ", " + std::to_string(c.cookie.size()) +
                               " bytes").c_str());
    if (clients.size() == 2) {                        // what the HelloRetryRequest asked for
        const client_hello& first = clients[0];
        printf("rules of RFC 8446 4.1.2 for ClientHello 2:\n");
        check("random as in ClientHello 1", c.random == first.random, "");
        check("legacy_session_id as in ClientHello 1", c.session_id == first.session_id, "");
        check("cipher_suites as in ClientHello 1", c.suites == first.suites, "");
        if (hrr_group)
            check("one key_share, for selected_group", c.shares.size() == 1 && c.shares[0] == hrr_group,
                  groups_text(c.shares));
        else
            check("key_share as in ClientHello 1", c.shares == first.shares, groups_text(c.shares));
        if (!hrr_cookie.empty()) check("cookie copied from the HelloRetryRequest", c.cookie == hrr_cookie, "");
    }
}

static void print_cookie(const bytes& k) {            // the layout OpenSSL 3.0.2 uses; opaque to the client
    size_t hl = u16(k, 13), al = k[15 + hl], mac = k.size() - 16 - hl - al;
    bool same = digest(clients[0].message) == bytes(k.begin() + 15, k.begin() + 15 + hl);
    printf("the cookie as OpenSSL 3.0.2 builds it, offsets in the cookie:\n");
    row(k, 0, 0, 2, "format", "0");
    row(k, 0, 2, 2, "version", version_name(u16(k, 2)));
    row(k, 0, 4, 2, "group", group_name(u16(k, 4)));
    row(k, 0, 6, 2, "cipher_suite", suite_name(u16(k, 6)));
    row(k, 0, 8, 1, "key_share in the HRR", k[8] ? "yes" : "no");
    row(k, 0, 9, 4, "time", std::to_string(k[9] << 24 | k[10] << 16 | k[11] << 8 | k[12]) + ", accepted for 600 s");
    row(k, 0, 13, 2, "hash length", std::to_string(hl) + " bytes");
    row(k, 0, 15, hl, "Hash(ClientHello 1)", same ? "same as the hash of ClientHello 1" : "not ClientHello 1");
    row(k, 0, 15 + hl, 1, "app cookie length", std::to_string(al) + " bytes");
    row(k, 0, 16 + hl, al, "app cookie", "HMAC-SHA1 of the client's port and address");
    row(k, 0, 16 + hl + al, mac, "HMAC", "HMAC-SHA256 of the bytes before it");
}

static void use_suite(int s) {
    md = s == 0x1302 || s == 0xc02c ? EVP_sha384() : EVP_sha256();
    aead = s == 0x1301 ? EVP_aes_128_gcm() : s == 0x1302 ? EVP_aes_256_gcm() : EVP_chacha20_poly1305();
}

static bool server_hello(const bytes& m, const bytes& header) {   // true for a HelloRetryRequest
    static const unsigned char hrr_random[] = {0xcf, 0x21, 0xad, 0x74, 0xe5, 0x9a, 0x61, 0x11, 0xbe, 0x1d, 0x8c,
                                               0x02, 0x1e, 0x65, 0xb8, 0x91, 0xc2, 0xa2, 0x11, 0x16, 0x7a, 0xbb,
                                               0x8c, 0x5e, 0x07, 0x9e, 0x09, 0xe2, 0xc8, 0xa8, 0x33, 0x9c};
    bool hrr = std::equal(hrr_random, hrr_random + 32, m.begin() + 6);
    const client_hello& c = clients.back();
    printf("%s, %zu bytes, offsets in the record:\n", hrr ? "HelloRetryRequest" : "ServerHello", m.size());
    size_t sl = m[38], at = 39 + sl;
    bool v13 = false;                                  // TLS 1.2 names three fields differently
    for (size_t e = at + 5; e + 4 <= m.size(); e += 4 + u16(m, e + 2)) v13 |= u16(m, e) == 43;
    const size_t b = 5;                                // the message starts after the 5-byte record header
    row(header, 0, 0, 5, "record header", "handshake, " + std::to_string(u16(header, 3)) + " bytes");
    row(m, b, 0, 1, "msg_type", "2, server_hello");
    row(m, b, 1, 3, "length", std::to_string(m[1] << 16 | u16(m, 2)) + " bytes");
    row(m, b, 4, 2, v13 ? "legacy_version" : "server_version", version_name(u16(m, 4)));
    row(m, b, 6, 32, "random", hrr ? "SHA-256 of \"HelloRetryRequest\"" : "random");
    row(m, b, 38, 1, v13 ? "legacy_session_id_echo" : "session_id", std::to_string(sl) + " bytes");
    if (sl) row(m, b, 39, sl, "", "");
    int cs = u16(m, at), compression = m[at + 2];
    use_suite(cs);
    row(m, b, at, 2, "cipher_suite", suite_name(cs));
    row(m, b, at + 2, 1, v13 ? "legacy_compression_method" : "compression_method", std::to_string(compression));
    at += 3;
    std::vector<int> types;
    int selected = 0, group = 0, identity = -1;
    if (at < m.size()) {
        row(m, b, at, 2, "extensions length", std::to_string(u16(m, at)) + " bytes");
        for (at += 2; at + 4 <= m.size(); at += 4 + u16(m, at + 2)) {
            int type = u16(m, at);
            size_t len = u16(m, at + 2), d = at + 4;
            types.push_back(type);
            row(m, b, at, 2, "extension_type", std::to_string(type) + ", " + ext_name(type));
            row(m, b, at + 2, 2, "extension_data length", std::to_string(len) + " bytes");
            if (type == 43 && len == 2) {
                selected = u16(m, d);
                row(m, b, d, 2, "selected_version", version_name(selected));
            } else if (type == 51 && len == 2) {
                group = u16(m, d);
                row(m, b, d, 2, "selected_group", group_name(group));
            } else if (type == 51 && len >= 4) {
                group = u16(m, d);
                row(m, b, d, 2, "group", group_name(group));
                row(m, b, d + 2, 2, "key_exchange length", std::to_string(u16(m, d + 2)) + " bytes");
                row(m, b, d + 4, u16(m, d + 2), "key_exchange", "public key of the server");
            } else if (type == 41 && len == 2) {
                identity = u16(m, d);
                row(m, b, d, 2, "selected_identity", std::to_string(identity));
            } else if (type == 16 && len > 3) {             // ALPN of TLS 1.2, in the clear
                row(m, b, d, 2, "protocol_name_list length", std::to_string(u16(m, d)) + " bytes");
                row(m, b, d + 2, 1, "protocol_name length", std::to_string(m[d + 2]) + " bytes");
                row(m, b, d + 3, m[d + 2], "protocol_name", std::string(m.begin() + d + 3, m.begin() + d + 3 + m[d + 2]));
            } else if (type == 44) {
                row(m, b, d, 2, "cookie length", std::to_string(u16(m, d)) + " bytes");
                row(m, b, d + 2, u16(m, d), "cookie", "opaque to the client");
                hrr_cookie.assign(m.begin() + d + 2, m.begin() + d + 2 + u16(m, d));
            } else if (len) {
                row(m, b, d, len, "extension_data", "");
            }
        }
    }
    version = selected ? selected : u16(m, 4);
    bool tls13 = version == 0x0304;
    printf("checks of the client:\n");
    if (selected) check("selected_version offered, and TLS 1.3", has(c.versions, selected) && tls13, version_name(selected));
    else printf("  %-48s %s\n", "no supported_versions, version = server_version", version_name(version).c_str());
    if (tls13) {
        check("legacy_session_id_echo = legacy_session_id", bytes(m.begin() + 39, m.begin() + 39 + sl) == c.session_id, "");
        check("legacy_compression_method = 0", compression == 0, "");
    }
    check("cipher_suite offered, and of that version", has(c.suites, cs) && ((cs >> 8) == 0x13) == tls13,
          suite_name(cs));
    if (tls13) {
        std::string list, unsent;
        bool allowed = true;
        for (int t : types) {
            list += (list.empty() ? "" : " ") + ext_name(t);
            allowed &= t == 43 || t == 51 || (t == 41 && !hrr) || (t == 44 && hrr);
            if (!has(c.extensions, t) && t != 44) unsent += " " + ext_name(t);
        }
        check(hrr ? "only extensions allowed in a HelloRetryRequest" : "only extensions allowed in a ServerHello",
              allowed, list);
        check("only extensions the client sent, or cookie", unsent.empty(), unsent.empty() ? "" : unsent.substr(1));
    }
    if (hrr) {
        if (group) {
            check("selected_group in supported_groups of the client", has(c.groups, group), group_name(group));
            check("no key_share was sent for selected_group", !has(c.shares, group), "sent " + groups_text(c.shares));
        }
        check("the ClientHello must change", group || !hrr_cookie.empty(), group ? "key_share" : "cookie");
        hrr_suite = cs;
        hrr_group = group;
        if (!hrr_cookie.empty()) print_cookie(hrr_cookie);
        return true;
    }
    if (group) check("key_share group = group of a share sent", has(c.shares, group), group_name(group));
    if (identity >= 0)
        check("selected_identity < PSK identities offered", identity < c.identities,
              std::to_string(c.identities) + " offered");
    if (hrr_suite) {
        check("cipher_suite = cipher_suite of the HRR", cs == hrr_suite, suite_name(hrr_suite));
        if (hrr_group) check("key_share group = selected_group of the HRR", group == hrr_group, group_name(hrr_group));
    }
    const unsigned char* tail = &m[30];
    bool sentinel = std::string(tail, tail + 7) == "DOWNGRD" && tail[7] <= 1;
    std::string last = hex(tail, 8) + (sentinel ? (tail[7] ? " = DOWNGRD 01" : " = DOWNGRD 00") : "");
    if (!tls13 && has(c.versions, 0x0304)) check("TLS 1.3 client: random does not end in DOWNGRD", !sentinel, last);
    else printf("  %-48s %s\n", "last 8 bytes of random", last.c_str());
    return false;
}

static bytes hkdf_expand_label(const bytes& secret, const std::string& label, size_t length) {
    std::string full = "tls13 " + label;               // empty context; length is at most one hash
    bytes info{0, static_cast<unsigned char>(length), static_cast<unsigned char>(full.size())};
    info.insert(info.end(), full.begin(), full.end());
    info.push_back(0);
    info.push_back(1);
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int n = 0;
    HMAC(md, secret.data(), secret.size(), info.data(), info.size(), out, &n);
    return bytes(out, out + length);
}

static void extensions(const bytes& m, size_t at) {   // of EncryptedExtensions or CertificateRequest
    size_t end = at + 2 + u16(m, at);
    row(m, 0, at, 2, "extensions length", std::to_string(u16(m, at)) + " bytes");
    for (at += 2; at + 4 <= end; at += 4 + u16(m, at + 2)) {
        int type = u16(m, at);
        size_t len = u16(m, at + 2), d = at + 4;
        row(m, 0, at, 2, "extension_type", std::to_string(type) + ", " + ext_name(type));
        row(m, 0, at + 2, 2, "extension_data length", std::to_string(len) + " bytes");
        if (type == 10) {
            row(m, 0, d, 2, "named_group_list length", std::to_string(u16(m, d)) + " bytes");
            for (size_t i = d + 2; i < d + 2 + u16(m, d); i += 2) row(m, 0, i, 2, "", group_name(u16(m, i)));
        } else if (type == 16) {
            row(m, 0, d, 2, "protocol_name_list length", std::to_string(u16(m, d)) + " bytes");
            row(m, 0, d + 2, 1, "protocol_name length", std::to_string(m[d + 2]) + " bytes");
            row(m, 0, d + 3, m[d + 2], "protocol_name", std::string(m.begin() + d + 3, m.begin() + d + 3 + m[d + 2]));
        } else if (type == 13 || type == 50) {
            row(m, 0, d, 2, "supported_signature_algs", std::to_string(u16(m, d) / 2) + " schemes");
            for (size_t i = d + 2; i < d + 2 + u16(m, d); i += 2) row(m, 0, i, 2, "", sigalg_name(u16(m, i)));
        } else if (type == 47) {
            row(m, 0, d, 2, "authorities length", std::to_string(u16(m, d)) + " bytes");
            for (size_t i = d + 2; i < d + 2 + u16(m, d); i += 2 + u16(m, i)) {
                const unsigned char* der = &m[i + 2];
                X509_NAME* name = d2i_X509_NAME(nullptr, &der, u16(m, i));
                char text[256];
                X509_NAME_oneline(name, text, sizeof text);
                X509_NAME_free(name);
                row(m, 0, i, 2, "DistinguishedName length", std::to_string(u16(m, i)) + " bytes");
                row(m, 0, i + 2, u16(m, i), "DistinguishedName", text);
            }
        } else if (len) {
            row(m, 0, d, len, "extension_data", "");
        }
    }
}

static void server_message(const bytes& m, const bytes& secret) {   // encrypted, after the ServerHello
    int type = m[0];
    if (type == 8 || type == 13) {
        printf("%s, %zu bytes, offsets in the message:\n", message_name(type).c_str(), m.size());
        row(m, 0, 0, 1, "msg_type", std::to_string(type) + ", " + message_name(type));
        row(m, 0, 1, 3, "length", std::to_string(m[1] << 16 | u16(m, 2)) + " bytes");
        size_t at = 4;
        if (type == 13) {
            row(m, 0, 4, 1, "certificate_request_context", std::to_string(m[4]) + " bytes");
            at = 5 + m[4];
        }
        extensions(m, at);
    }
    if (type != 20) {
        if (type != 8 && type != 13) printf("%s, %zu bytes\n", message_name(type).c_str(), m.size());
        transcript.push_back(m);
        names.push_back(message_name(type));
        return;
    }
    bytes key = hkdf_expand_label(secret, "finished", EVP_MD_size(md));
    printf("Finished, %zu bytes, verify_data %s\n", m.size(), brief(&m[4], m.size() - 4).c_str());
    for (bool synthetic : {true, false}) {
        if (synthetic && !hrr_suite) continue;
        bytes all;
        std::string list;
        for (size_t i = 0; i < transcript.size(); i++) {
            if (i == 0 && synthetic) {                // message_hash replaces ClientHello 1
                bytes h = digest(transcript[0]);
                all.insert(all.end(), {254, 0, 0, static_cast<unsigned char>(h.size())});
                all.insert(all.end(), h.begin(), h.end());
            } else {
                all.insert(all.end(), transcript[i].begin(), transcript[i].end());
            }
            list += (i ? " " : "") + (i == 0 && synthetic ? std::string("message_hash") : names[i]);
        }
        bytes th = digest(all);
        unsigned char mac[EVP_MAX_MD_SIZE];
        unsigned int n = 0;
        HMAC(md, key.data(), key.size(), th.data(), th.size(), mac, &n);
        bool same = bytes(mac, mac + n) == bytes(m.begin() + 4, m.end());
        printf("  HMAC over %s: %s, %s\n", list.c_str(), brief(mac, n).c_str(), same ? "same" : "DIFFERENT");
    }
}

struct direction {
    bool client;
    bytes stream, hs;                                  // TCP payload not yet cut into records, handshake bytes
    bytes key, iv;
    unsigned long long seq;
    bool encrypted, done;
};

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    std::map<std::string, std::map<std::string, bytes>> log;   // client random -> label -> secret
    if (argc > 2) {
        std::ifstream in(argv[2]);
        for (std::string line; std::getline(in, line);) {
            if (line.empty() || line[0] == '#') continue;     // OpenSSL starts the file with a comment
            std::istringstream fields(line);
            std::string label, random, value;
            fields >> label >> random >> value;
            bytes s;
            for (size_t i = 0; i + 1 < value.size(); i += 2) s.push_back(std::stoi(value.substr(i, 2), nullptr, 16));
            log[random][label] = s;
        }
    }
    std::ifstream in(argv[1], std::ios::binary);
    bytes pcap((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    direction client{true, {}, {}, {}, {}, 0, false, false}, server{false, {}, {}, {}, {}, 0, false, false};
    bytes secret;
    auto use = [&](const char* label) {                // the server's key and IV from a secret of the key log
        secret = log[hex(clients[0].random.data(), 32)][label];
        server.key = hkdf_expand_label(secret, "key", EVP_CIPHER_key_length(aead));
        server.iv = hkdf_expand_label(secret, "iv", 12);
        server.seq = 0;
        server.encrypted = true;
    };
    size_t pos = 24;                                   // pcap file header
    for (int frame = 1; pos + 16 <= pcap.size(); frame++) {
        size_t caplen = pcap[pos + 8] | pcap[pos + 9] << 8 | pcap[pos + 10] << 16 | pcap[pos + 11] << 24;
        const unsigned char* eth = &pcap[pos + 16];
        pos += 16 + caplen;
        const unsigned char* ip = eth + 14;
        const unsigned char* tcp = ip + (ip[0] & 15) * 4;
        size_t total = ip[2] << 8 | ip[3], header = (ip[0] & 15) * 4 + (tcp[12] >> 4) * 4;
        if (eth[12] != 8 || eth[13] != 0 || ip[9] != 6 || total <= header) continue;   // IPv4 TCP with payload
        direction& d = (tcp[2] << 8 | tcp[3]) == 443 ? client : server;
        d.stream.insert(d.stream.end(), tcp + (tcp[12] >> 4) * 4, ip + total);
        while (d.stream.size() >= 5 && d.stream.size() >= 5u + u16(d.stream, 3)) {
            bytes rec(d.stream.begin(), d.stream.begin() + 5 + u16(d.stream, 3));
            d.stream.erase(d.stream.begin(), d.stream.begin() + rec.size());
            if (d.done) continue;
            const char* who = d.client ? "client" : "server";
            if (rec[0] == 20) {
                printf("frame %d, %s: change_cipher_spec\n", frame, who);
                d.done = version <= 0x0303;            // TLS 1.2 and below: encrypted from here on
                continue;
            }
            if (rec[0] == 21) {
                printf("frame %d, %s: alert, level %d, description %d\n", frame, who, rec[5], rec[6]);
                continue;
            }
            bytes body(rec.begin() + 5, rec.end());
            if (rec[0] == 23) {                        // only the server's handshake is opened
                if (d.client || !d.encrypted) continue;
                bytes nonce = d.iv, plain(body.size() - 16);
                for (int i = 0; i < 8; i++) nonce[4 + i] ^= d.seq >> (56 - 8 * i);
                d.seq++;
                int n = 0;
                EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
                EVP_DecryptInit_ex(ctx, aead, nullptr, d.key.data(), nonce.data());
                EVP_DecryptUpdate(ctx, nullptr, &n, rec.data(), 5);
                EVP_DecryptUpdate(ctx, plain.data(), &n, body.data(), body.size() - 16);
                EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, 16, body.data() + body.size() - 16);
                int ok = EVP_DecryptFinal_ex(ctx, nullptr, &n);
                EVP_CIPHER_CTX_free(ctx);
                if (!ok) {
                    printf("frame %d, server: record does not decrypt\n", frame);
                    d.done = true;
                    continue;
                }
                while (!plain.empty() && plain.back() == 0) plain.pop_back();   // padding
                if (plain.empty() || plain.back() != 22) continue;
                plain.pop_back();
                body = plain;
            }
            bool first = d.hs.empty();                 // the message starts the record
            d.hs.insert(d.hs.end(), body.begin(), body.end());
            while (d.hs.size() >= 4 && d.hs.size() >= 4u + (d.hs[1] << 16 | u16(d.hs, 2))) {
                bytes m(d.hs.begin(), d.hs.begin() + 4 + (d.hs[1] << 16 | u16(d.hs, 2)));
                d.hs.erase(d.hs.begin(), d.hs.begin() + m.size());
                printf("frame %d, %s: ", frame, who);
                if (m[0] == 1) {
                    clients.push_back(parse_client_hello(m));
                    transcript.push_back(m);
                    names.push_back("ClientHello");
                    print_client_hello(clients.back());
                } else if (m[0] == 2 && first) {
                    bool hrr = server_hello(m, rec);
                    transcript.push_back(m);
                    names.push_back(hrr ? "HelloRetryRequest" : "ServerHello");
                    if (!hrr && version == 0x0304 &&
                        log[hex(clients[0].random.data(), 32)].count("SERVER_HANDSHAKE_TRAFFIC_SECRET"))
                        use("SERVER_HANDSHAKE_TRAFFIC_SECRET");
                } else if (d.encrypted) {
                    server_message(m, secret);
                    if (m[0] == 20) use("SERVER_TRAFFIC_SECRET_0");   // after Finished, the application key
                } else {
                    printf("%s, %zu bytes\n", message_name(m[0]).c_str(), m.size());
                }
                first = false;
            }
        }
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
g++ -std=c++17 -O2 -Wall -Wextra hello.cpp -o hello -lcrypto
unshare --user --map-root-user --net --mount bash sh.sh
./hello sh.pcap sh.keys
# -> frame 4, client: ClientHello 1, 512 bytes: legacy_session_id 03fd42b6..2d500ab39040b402, 31 cipher suites, versions TLS 1.3, TLS 1.2, key_share x25519, no cookie
# -> frame 6, server: ServerHello, 122 bytes, offsets in the record:
# ->    0   5  record header              160303007a                 handshake, 122 bytes
# ->    5   1  msg_type                   02                         2, server_hello
# ->    6   3  length                     000076                     118 bytes
# ->    9   2  legacy_version             0303                       TLS 1.2
# ->   11  32  random                     0d9902f5..030ddb0a2341ea14 random
# ->   43   1  legacy_session_id_echo     20                         32 bytes
# ->   44  32                             03fd42b6..2d500ab39040b402 
# ->   76   2  cipher_suite               1302                       TLS_AES_256_GCM_SHA384
# ->   78   1  legacy_compression_method  00                         0
# ->   79   2  extensions length          002e                       46 bytes
# ->   81   2  extension_type             002b                       43, supported_versions
# ->   83   2  extension_data length      0002                       2 bytes
# ->   85   2  selected_version           0304                       TLS 1.3
# ->   87   2  extension_type             0033                       51, key_share
# ->   89   2  extension_data length      0024                       36 bytes
# ->   91   2  group                      001d                       x25519
# ->   93   2  key_exchange length        0020                       32 bytes
# ->   95  32  key_exchange               cbe4bb6c..a8e94d886d5a1844 public key of the server
# -> checks of the client:
# ->   selected_version offered, and TLS 1.3            yes, TLS 1.3
# ->   legacy_session_id_echo = legacy_session_id       yes
# ->   legacy_compression_method = 0                    yes
# ->   cipher_suite offered, and of that version        yes, TLS_AES_256_GCM_SHA384
# ->   only extensions allowed in a ServerHello         yes, supported_versions key_share
# ->   only extensions the client sent, or cookie       yes
# ->   key_share group = group of a share sent          yes, x25519
# ->   last 8 bytes of random                           030ddb0a2341ea14
# -> frame 6, server: change_cipher_spec
# -> frame 6, server: EncryptedExtensions, 6 bytes, offsets in the message:
# ->    0   1  msg_type                   08                         8, EncryptedExtensions
# ->    1   3  length                     000002                     2 bytes
# ->    4   2  extensions length          0000                       0 bytes
# -> frame 6, server: Certificate, 1029 bytes
# -> frame 6, server: CertificateVerify, 80 bytes
# -> frame 6, server: Finished, 52 bytes, verify_data 5d97f210..cca992d68f5361eb
# ->   HMAC over ClientHello ServerHello EncryptedExtensions Certificate CertificateVerify: 5d97f210..cca992d68f5361eb, same
# -> frame 8, client: change_cipher_spec
# -> frame 10, server: NewSessionTicket, 233 bytes
# -> frame 11, server: NewSessionTicket, 233 bytes
```

</details>

- **ServerHello nằm riêng trong record 127 byte**: 5 byte header record, 4 byte header handshake, 118 byte thân. Ngay sau nó là record change_cipher_spec giả của chế độ tương thích middlebox (middlebox compatibility mode, [handshake.md](../../handshake/handshake.md) mục 2).
- **Thân chỉ có hai extension, cả khối extension dài 46 byte.** supported_versions chốt TLS 1.3. key_share mang khóa công khai X25519 32 byte của server, cho nhóm x25519, đúng nhóm curl đã gửi key share.
- **Mọi bước kiểm của client đều qua.** Dòng cuối của phần kiểm in 8 byte cuối của random. Với TLS 1.3, chúng là byte ngẫu nhiên (mục 5).
- **EncryptedExtensions không có extension nào**: 6 byte, gồm 4 byte header handshake và 2 byte độ dài bằng 0. `s_server` của lab không cấu hình ALPN và không đặt servername callback (`SSL_CTX_set_tlsext_servername_callback`), nên không trả lời ALPN và server_name mà curl gửi (mục 6). Byte của hai extension đó trong ClientHello của curl ở [client-hello.md](../client-hello/client-hello.md) mục 4.1 và 4.5.
- **Finished khớp.** HMAC do chương trình tính trên transcript, từ ClientHello tới CertificateVerify, trùng với `verify_data` server gửi. Transcript và key log vì vậy đúng tới từng byte. Finished dài 52 byte: 4 byte header handshake và 48 byte HMAC-SHA384.
- **Certificate và CertificateVerify lệch một hai byte giữa các capture của note.** Chữ ký ECDSA dạng DER thường dài 70 tới 72 byte, cả trong CertificateVerify lẫn trong từng chứng chỉ ([authentication.md](../authentication/authentication.md) mục 2.2 và 3.1). Lab nào cũng tạo khóa và chứng chỉ mới.
- **Hai NewSessionTicket** đến sau handshake, mã hóa bằng khóa ứng dụng (application traffic key, [resumption.md](../../resumption/resumption.md) mục 2).

Hình dưới vẽ lại record ServerHello từ output trên, mỗi ô một trường:

<p align="center">
  <img src="images/sh_layout.svg" alt="Record ServerHello 127 byte của frame 6 trong sh.pcap, chia ba hàng ô. Hàng một: header record 16, 03 03, 00 7a ở offset 0, 1, 3; header handshake 02 là server_hello và 00 00 76 là 118 byte ở offset 5 và 6; legacy_version 03 03 ở offset 9; random 32 byte ở offset 11. Hàng hai: độ dài 20 ở offset 43; legacy_session_id_echo 32 byte ở offset 44, chép từ ClientHello; cipher_suite 13 02 là AES_256_GCM_SHA384 ở offset 76; nén 00 ở offset 78; độ dài extensions 00 2e là 46 byte ở offset 79. Hàng ba: supported_versions gồm 00 2b, 00 02, 03 04 là TLS 1.3 ở offset 81 tới 85; key_share gồm 00 33, 00 24, nhóm 00 1d là x25519, độ dài 00 20 và khóa công khai X25519 32 byte ở offset 87 tới 95. Màu phân biệt header, trường legacy, giá trị server chọn, phần ngẫu nhiên và khóa, khung extension">
</p>

### 2.2. Các trường

Bảng dưới là mọi trường của ServerHello, offset tính từ đầu record. Offset trong thông điệp handshake thì trừ 5. Cột alert lấy từ lab ở mục 2.3, riêng hàng `random` lấy từ lab ở mục 5.4. Mã alert định nghĩa ở RFC 8446 [mục 6](https://www.rfc-editor.org/rfc/rfc8446#section-6).

<div align="center">

| Offset | Độ dài | Trường | Giá trị trong lab | Nghĩa | Client kiểm gì | Alert khi sai |
|---:|---:|:---|:---|:---|:---|:---|
| 0 | 5 | Header record | `16 03 03 00 7a` | Loại 22 (byte `16`, handshake), `legacy_record_version` `03 03`, 122 byte ([record.md](../../record/record.md) mục 2) | Byte cao của phiên bản phải là `03`; byte thấp không được kiểm ở record đầu tiên này. ServerHello TLS 1.3 phải kết thúc đúng ở cuối record | Byte cao sai: client dừng, không gửi alert. Byte thấp: không có, handshake vẫn xong. Ranh giới: `unexpected_message` (10) |
| 5 | 1 | `msg_type` | `02` | server_hello | Đúng loại client đang chờ | `unexpected_message` (10) |
| 6 | 3 | `length` | `00 00 76` | Thân dài 118 byte | Không quá 65607 byte, giới hạn của OpenSSL. Không so với record: ngắn hơn thì khối extension hụt, dài hơn thì client đọc sang record sau | Quá giới hạn: `illegal_parameter` (47). Ngắn hơn: `decode_error` (50). Dài hơn: `unexpected_message` (10) |
| 9 | 2 | `legacy_version` | `03 03` | Giá trị cố định cho middlebox | Không kiểm ở ServerHello ([RFC 8446 mục 4.2.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.1) bắt bỏ qua). Client OpenSSL 3.0.2 chỉ nhận ra HRR khi trường này là `03 03` (mục 4.1) | Không có, nhưng transcript lệch: `bad_record_mac` (20) |
| 11 | 32 | `random` | 32 byte ngẫu nhiên | Số ngẫu nhiên của server, nằm trong transcript | Bằng SHA-256 của "HelloRetryRequest" thì là HRR (mục 4). Client TLS 1.3 nhận phiên bản 1.2 trở xuống thì 8 byte cuối không được là `DOWNGRD` (mục 5) | `illegal_parameter` (47) |
| 43 | 1 | Độ dài `legacy_session_id_echo` | `20` | 32 byte | Không quá 32 | `illegal_parameter` (47) |
| 44 | 32 | `legacy_session_id_echo` | 32 byte | Session ID của client, chép lại | Bằng `legacy_session_id` client đã gửi | `illegal_parameter` (47) |
| 76 | 2 | `cipher_suite` | `13 02` | Suite server chọn, TLS_AES_256_GCM_SHA384 | Client đã gửi suite này, và suite thuộc phiên bản đã chốt | `illegal_parameter` (47) |
| 78 | 1 | `legacy_compression_method` | `00` | Không nén | Bằng 0 | `illegal_parameter` (47) |
| 79 | 2 | Độ dài `extensions` | `00 2e` | 46 byte | Khớp đúng phần còn lại | `decode_error` (50) |
| 81 | 6 | supported_versions | `00 2b 00 02 03 04` | Phiên bản thật, TLS 1.3 | `selected_version` là TLS 1.3 và có trong danh sách client gửi | `illegal_parameter` (47) |
| 87 | 40 | key_share | `00 33 00 24`, nhóm `00 1d`, độ dài `00 20`, khóa | Khóa công khai ECDHE của server | Nhóm là nhóm client đã gửi key share. Độ dài `key_exchange` khớp đúng phần còn lại của extension. Khóa P-256 bắt đầu bằng `04` và là một điểm trên đường cong | Nhóm hay khóa sai: `illegal_parameter` (47). Độ dài sai: `decode_error` (50) |
| 127 | 6 | pre_shared_key, chỉ khi nối lại phiên (session resumption) | `00 29 00 02 00 00` (ServerHello của lần nối lại phiên có dữ liệu 0-RTT, capture `ee4.pcap` của lab ở mục 6) | `selected_identity`: chỉ số của PSK server chọn | Nhỏ hơn số PSK client gửi | `illegal_parameter` (47) |
| | | Extension khác | không có | | Chỉ ba extension trên, mỗi loại một lần, và mỗi extension phải là loại client đã gửi | Client chưa gửi: `unsupported_extension` (110), trừ bốn loại OpenSSL miễn (mục 2.3). Sai thông điệp hay trùng loại: `illegal_parameter` (47) |

</div>

- **Ba trường legacy giữ hình dạng TLS 1.2.** `legacy_version` luôn là `03 03`, `legacy_compression_method` luôn là 0 ([RFC 8446 mục 4.1.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.3)). `legacy_session_id_echo` chép lại 32 byte ngẫu nhiên client đặt trong ClientHello. Middlebox cũ vì vậy thấy một lần nối lại phiên TLS 1.2 bình thường ([handshake.md](../../handshake/handshake.md) mục 2). Client tắt chế độ tương thích (`s_client -no_middlebox`) thì gửi session ID rỗng, và server chép lại một trường rỗng (mục 4.4).
- **Phiên bản thật nằm trong supported_versions.** RFC 8446 [mục 4.2.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.1) bắt client bỏ qua `legacy_version` khi có extension này.
- **Chỉ ba extension được phép trong ServerHello.** Các extension khác mà server trả lời nằm trong EncryptedExtensions (mục 6). Riêng extension gắn với một chứng chỉ, như status_request, nằm trong Certificate. Bảng ở RFC 8446 [mục 4.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2) ghi mỗi extension được nằm trong thông điệp nào.

ServerHello của TLS 1.2 dùng cùng khuôn, nhưng ba trường legacy mang nghĩa thật: `server_version`, `session_id` do server chọn, và `compression_method` ([RFC 5246 mục 7.4.1.3](https://www.rfc-editor.org/rfc/rfc5246#section-7.4.1.3)). Output dưới đây là ServerHello TLS 1.2 trong capture `down2.pcap` của lab ở mục 5.4, khi curl chỉ bật tới TLS 1.2:

<details>
<summary>Output</summary>

```bash
./hello down2.pcap | sed -n '/ServerHello, [0-9]/,/DOWNGRD/p'
# -> frame 6, server: ServerHello, 93 bytes, offsets in the record:
# ->    0   5  record header              160303005d                 handshake, 93 bytes
# ->    5   1  msg_type                   02                         2, server_hello
# ->    6   3  length                     000059                     89 bytes
# ->    9   2  server_version             0303                       TLS 1.2
# ->   11  32  random                     05f5d74a..444f574e47524401 random
# ->   43   1  session_id                 20                         32 bytes
# ->   44  32                             a666ce7e..d5343bc3c5ab2d2a 
# ->   76   2  cipher_suite               c02c                       ECDHE-ECDSA-AES256-GCM-SHA384
# ->   78   1  compression_method         00                         0
# ->   79   2  extensions length          0011                       17 bytes
# ->   81   2  extension_type             ff01                       65281, renegotiation_info
# ->   83   2  extension_data length      0001                       1 bytes
# ->   85   1  extension_data             00                         
# ->   86   2  extension_type             000b                       11, ec_point_formats
# ->   88   2  extension_data length      0004                       4 bytes
# ->   90   4  extension_data             03000102                   
# ->   94   2  extension_type             0017                       23, extended_master_secret
# ->   96   2  extension_data length      0000                       0 bytes
# -> checks of the client:
# ->   no supported_versions, version = server_version  TLS 1.2
# ->   cipher_suite offered, and of that version        yes, ECDHE-ECDSA-AES256-GCM-SHA384
# ->   last 8 bytes of random                           444f574e47524401 = DOWNGRD 01
```

</details>

Không có supported_versions, nên `server_version` `03 03` là phiên bản thật. `session_id` là 32 byte server tự chọn, không chép từ client. 8 byte cuối của random là `DOWNGRD 01` (mục 5). Với ServerHello TLS 1.2, `hello` chỉ kiểm ba điều mà các mục sau cần: phiên bản, cipher suite và dấu hiệu hạ cấp. Ba extension chỉ thuộc TLS 1.2:

- **renegotiation_info** chứa 1 byte độ dài 0: lần handshake đầu không có kết nối cũ để gắn vào ([RFC 5746 mục 3.6](https://www.rfc-editor.org/rfc/rfc5746#section-3.6)).
- **ec_point_formats** `03 00 01 02` là 1 byte độ dài rồi ba định dạng điểm 0, 1, 2 ([RFC 8422 mục 5.1.2](https://www.rfc-editor.org/rfc/rfc8422#section-5.1.2)).
- **extended_master_secret** rỗng báo server dùng extended master secret ([RFC 7627 mục 5.1](https://www.rfc-editor.org/rfc/rfc7627#section-5.1) và [5.2](https://www.rfc-editor.org/rfc/rfc7627#section-5.2)).

### 2.3. Bước kiểm của client

Lab dưới đây đặt relay `mitm` ở router: một kẻ ở giữa sửa được byte nhưng không có khóa nào. Code của relay ở mục 5.3. Relay đọc những byte đầu tiên server trả, ít nhất cả record đầu tiên, rồi mới sửa. Ở lab này, những byte đó gồm cả đầu record EncryptedExtensions. `flip-reply N` đảo cả 8 bit của byte N (XOR với `0xff`) trong những byte đó. `replace-reply A B` thay chỗ khớp đầu tiên của chuỗi byte A trong record đầu tiên bằng chuỗi B cùng độ dài. Để chỗ khớp rơi đúng vào trường cần sửa, A gồm trường đó và vài byte quanh nó. Ca `no change` thay `16 03 03` bằng chính nó, để có một kết nối qua relay làm mốc. Trong mỗi ca, relay sửa đúng một chỗ trên đường về laptop. Laptop kết nối bằng `openssl s_client -msg`. Lab in alert client gửi cùng lý do OpenSSL in ra, hay chỉ lý do khi client dừng mà không gửi alert.

Mã trong ngoặc sau lý do là mã lỗi của OpenSSL 3: mã thư viện dịch trái 23 bit, cộng mã lý do ([err.h.in#L228](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/err.h.in#L228), [L280-L282](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/err.h.in#L280-L282)). libssl có mã 20 ([L89](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/err.h.in#L89)), nên mọi mã ở đây bắt đầu bằng `0A`. Ví dụ, `0A0000F4` là lý do 244, `SSL_R_UNEXPECTED_MESSAGE` ([sslerr.h#L307](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/sslerr.h#L307)).

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh, and the relay mitm on
# the router. In each case the relay changes one field of the ServerHello, or
# one byte of the record after it, on its way to the laptop, which connects
# with openssl s_client. Each case prints what the relay changed, then the
# alert the client sent and the reason OpenSSL gives, the reason alone when
# the client stops without an alert, or that the handshake finished. The last
# case resumes a session saved by the connection before it. Needs no root:
#   unshare --user --map-root-user --net --mount bash checks.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
tls_server
ip netns exec router iptables -t nat -I PREROUTING -i eth0 -p tcp --dport 443 -j REDIRECT --to-ports 8443
attack() {                                    # attack CASE "S_CLIENT_OPTIONS" EDITS...: one connection through mitm
    echo "== $1"
    ip netns exec router ./mitm 198.51.100.10 "${@:3}" > /run/tls/mitm.log &
    local mitm=$!
    until ip netns exec router ss -ltn | grep -q ':8443 '; do sleep 0.05; done
    local out=$(sleep 0.3 | ip netns exec laptop openssl s_client -connect 198.51.100.10:443 \
        -servername www.example.net -CAfile /run/tls/root.pem -msg $2 2>&1)
    kill $mitm
    wait $mitm 2> /dev/null || true
    sed 's/^/relay: /' /run/tls/mitm.log
    local alert=$(grep -A1 '^>>> .*Alert.*fatal' <<< "$out" | tr -d '\n' | sed -n 's/.*fatal \([a-z_]*\) *02 \([0-9a-f]*\).*/\1 \2/p')
    local reason=$(sed -n 's/^[0-9A-F]*:error:\([0-9A-F]*\):SSL routines:[^:]*:\([^:]*\):.*/\2 (\1)/p' <<< "$out" | head -1)
    if [ -n "$alert" ]; then
        set -- $alert
        printf 'client: alert %s (%d) sent, %s\n' $1 0x$2 "$reason"
    elif [ -n "$reason" ]; then
        echo "client: no alert sent, $reason"
    else
        echo "client: handshake finished, $(sed -n 's/^New, \(.*\), Cipher is \(.*\)/\1 \2/p' <<< "$out")"
    fi
}
attack "no change" "" replace-reply 160303 160303
attack "record header version 03 03, low byte flipped" "" flip-reply 2
attack "record header version 03 03, high byte flipped" "" flip-reply 1
attack "msg_type 8 instead of 2" "" replace-reply 7a02000076 7a08000076
attack "length 117 instead of 118" "" replace-reply 020000760303 020000750303
attack "length 119 instead of 118" "" replace-reply 020000760303 020000770303
attack "length 65654 instead of 118" "" replace-reply 020000760303 020100760303
attack "record of 128 bytes, the change_cipher_spec record joins it" "" replace-reply 160303007a02 160303008002
attack "extensions length 47 instead of 46" "" replace-reply 00002e002b 00002f002b
attack "legacy_session_id_echo length 33, client without session ID" "-no_middlebox" replace-reply 00130200002e 21130200002e
attack "legacy_session_id_echo, one byte flipped" "" flip-reply 44
attack "legacy_compression_method 255" "" flip-reply 78
attack "cipher_suite TLS_AES_128_GCM_SHA256, client offers AES_256 only" "-ciphersuites TLS_AES_256_GCM_SHA384" \
    replace-reply 130200002e 130100002e
attack "cipher_suite 0x13ff, unknown" "" replace-reply 130200002e 13ff00002e
attack "cipher_suite ECDHE-ECDSA-AES256-GCM-SHA384, a TLS 1.2 suite" "" replace-reply 130200002e c02c00002e
attack "selected_version TLS 1.2" "" replace-reply 002b00020304 002b00020303
attack "key_share group secp256r1, client sent x25519" "" replace-reply 00330024001d 003300240017
attack "key_exchange length 33, the X25519 key has 32 bytes" "" replace-reply 001d0020 001d0021
attack "P-256 key share, its first byte 04 flipped" "-groups P-256" flip-reply 95
attack "P-256 key share, one byte of x flipped" "-groups P-256" flip-reply 100
attack "key_share renamed pre_shared_key (41), no PSK offered" "" replace-reply 00330024 00290024
attack "key_share renamed server_name (0), EE only" "" replace-reply 00330024 00000024
attack "key_share renamed cookie (44), HelloRetryRequest only" "" replace-reply 00330024 002c0024
attack "key_share renamed 0x3333, unknown type" "" replace-reply 00330024 33330024
attack "legacy_version TLS 1.0" "" replace-reply 020000760303 020000760301
attack "one byte of the encrypted EncryptedExtensions record" "" flip-reply 140
attack "record header version of that record, high byte flipped" "" flip-reply 134
attack "record header version of that record, low byte flipped" "" flip-reply 135
attack "key_share renamed supported_versions (43), twice the same type" "" replace-reply 00330024 002b0024
attack "key_share renamed renegotiation_info (0xff01), not sent" "" replace-reply 00330024 ff010024
attack "no change, the session is saved" "-sess_out /run/tls/s.pem" replace-reply 160303 160303
attack "selected_identity 1, the client offered one PSK" "-sess_in /run/tls/s.pem" replace-reply 002900020000 002900020001
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra mitm.cpp -o mitm
unshare --user --map-root-user --net --mount bash checks.sh
# -> == no change
# -> relay: replace 3 bytes at offset 0 of the server's first bytes: 160303 -> 160303
# -> client: handshake finished, TLSv1.3 TLS_AES_256_GCM_SHA384
# -> == record header version 03 03, low byte flipped
# -> relay: flip byte 2 of the server's first bytes: 03 -> fc
# -> client: handshake finished, TLSv1.3 TLS_AES_256_GCM_SHA384
# -> == record header version 03 03, high byte flipped
# -> relay: flip byte 1 of the server's first bytes: 03 -> fc
# -> client: no alert sent, wrong version number (0A00010B)
# -> == msg_type 8 instead of 2
# -> relay: replace 5 bytes at offset 4 of the server's first bytes: 7a02000076 -> 7a08000076
# -> client: alert unexpected_message (10) sent, unexpected message (0A0000F4)
# -> == length 117 instead of 118
# -> relay: replace 6 bytes at offset 5 of the server's first bytes: 020000760303 -> 020000750303
# -> client: alert decode_error (50) sent, bad length (0A00010F)
# -> == length 119 instead of 118
# -> relay: replace 6 bytes at offset 5 of the server's first bytes: 020000760303 -> 020000770303
# -> client: alert unexpected_message (10) sent, unexpected message (0A0000F4)
# -> == length 65654 instead of 118
# -> relay: replace 6 bytes at offset 5 of the server's first bytes: 020000760303 -> 020100760303
# -> client: alert illegal_parameter (47) sent, excessive message size (0A000098)
# -> == record of 128 bytes, the change_cipher_spec record joins it
# -> relay: replace 6 bytes at offset 0 of the server's first bytes: 160303007a02 -> 160303008002
# -> client: alert unexpected_message (10) sent, not on record boundary (0A0000B6)
# -> == extensions length 47 instead of 46
# -> relay: replace 5 bytes at offset 78 of the server's first bytes: 00002e002b -> 00002f002b
# -> client: alert decode_error (50) sent, bad length (0A00010F)
# -> == legacy_session_id_echo length 33, client without session ID
# -> relay: replace 6 bytes at offset 43 of the server's first bytes: 00130200002e -> 21130200002e
# -> client: alert illegal_parameter (47) sent, ssl3 session id too long (0A00012C)
# -> == legacy_session_id_echo, one byte flipped
# -> relay: flip byte 44 of the server's first bytes: 3d -> c2
# -> client: alert illegal_parameter (47) sent, invalid session id (0A0003E7)
# -> == legacy_compression_method 255
# -> relay: flip byte 78 of the server's first bytes: 00 -> ff
# -> client: alert illegal_parameter (47) sent, invalid compression algorithm (0A000155)
# -> == cipher_suite TLS_AES_128_GCM_SHA256, client offers AES_256 only
# -> relay: replace 5 bytes at offset 76 of the server's first bytes: 130200002e -> 130100002e
# -> client: alert illegal_parameter (47) sent, wrong cipher returned (0A000105)
# -> == cipher_suite 0x13ff, unknown
# -> relay: replace 5 bytes at offset 76 of the server's first bytes: 130200002e -> 13ff00002e
# -> client: alert illegal_parameter (47) sent, unknown cipher returned (0A0000F8)
# -> == cipher_suite ECDHE-ECDSA-AES256-GCM-SHA384, a TLS 1.2 suite
# -> relay: replace 5 bytes at offset 76 of the server's first bytes: 130200002e -> c02c00002e
# -> client: alert illegal_parameter (47) sent, wrong cipher returned (0A000105)
# -> == selected_version TLS 1.2
# -> relay: replace 6 bytes at offset 81 of the server's first bytes: 002b00020304 -> 002b00020303
# -> client: alert illegal_parameter (47) sent, bad protocol version number (0A000074)
# -> == key_share group secp256r1, client sent x25519
# -> relay: replace 6 bytes at offset 87 of the server's first bytes: 00330024001d -> 003300240017
# -> client: alert illegal_parameter (47) sent, bad key share (0A00006C)
# -> == key_exchange length 33, the X25519 key has 32 bytes
# -> relay: replace 4 bytes at offset 91 of the server's first bytes: 001d0020 -> 001d0021
# -> client: alert decode_error (50) sent, length mismatch (0A00009F)
# -> == P-256 key share, its first byte 04 flipped
# -> relay: flip byte 95 of the server's first bytes: 04 -> fb
# -> client: alert illegal_parameter (47) sent, bad ecpoint (0A000132)
# -> == P-256 key share, one byte of x flipped
# -> relay: flip byte 100 of the server's first bytes: 32 -> cd
# -> client: alert illegal_parameter (47) sent, bad ecpoint (0A000132)
# -> == key_share renamed pre_shared_key (41), no PSK offered
# -> relay: replace 4 bytes at offset 87 of the server's first bytes: 00330024 -> 00290024
# -> client: alert unsupported_extension (110) sent, unsolicited extension (0A0000D9)
# -> == key_share renamed server_name (0), EE only
# -> relay: replace 4 bytes at offset 87 of the server's first bytes: 00330024 -> 00000024
# -> client: alert illegal_parameter (47) sent, bad extension (0A00006E)
# -> == key_share renamed cookie (44), HelloRetryRequest only
# -> relay: replace 4 bytes at offset 87 of the server's first bytes: 00330024 -> 002c0024
# -> client: alert illegal_parameter (47) sent, bad extension (0A00006E)
# -> == key_share renamed 0x3333, unknown type
# -> relay: replace 4 bytes at offset 87 of the server's first bytes: 00330024 -> 33330024
# -> client: alert missing_extension (109) sent, no suitable key share (0A000065)
# -> == legacy_version TLS 1.0
# -> relay: replace 6 bytes at offset 5 of the server's first bytes: 020000760303 -> 020000760301
# -> client: alert bad_record_mac (20) sent, decryption failed or bad record mac (0A000119)
# -> == one byte of the encrypted EncryptedExtensions record
# -> relay: flip byte 140 of the server's first bytes: 23 -> dc
# -> client: alert bad_record_mac (20) sent, decryption failed or bad record mac (0A000119)
# -> == record header version of that record, high byte flipped
# -> relay: flip byte 134 of the server's first bytes: 03 -> fc
# -> client: alert protocol_version (70) sent, wrong version number (0A00010B)
# -> == record header version of that record, low byte flipped
# -> relay: flip byte 135 of the server's first bytes: 03 -> fc
# -> client: alert decode_error (50) sent, wrong version number (0A00010B)
# -> == key_share renamed supported_versions (43), twice the same type
# -> relay: replace 4 bytes at offset 87 of the server's first bytes: 00330024 -> 002b0024
# -> client: alert illegal_parameter (47) sent, bad extension (0A00006E)
# -> == key_share renamed renegotiation_info (0xff01), not sent
# -> relay: replace 4 bytes at offset 87 of the server's first bytes: 00330024 -> ff010024
# -> client: alert illegal_parameter (47) sent, bad extension (0A00006E)
# -> == no change, the session is saved
# -> relay: replace 3 bytes at offset 0 of the server's first bytes: 160303 -> 160303
# -> client: handshake finished, TLSv1.3 TLS_AES_256_GCM_SHA384
# -> == selected_identity 1, the client offered one PSK
# -> relay: replace 6 bytes at offset 127 of the server's first bytes: 002900020000 -> 002900020001
# -> client: alert illegal_parameter (47) sent, bad psk identity (0A000072)
```

</details>

<div align="center">

| Relay sửa | Alert của client | Chỗ OpenSSL 3.0.2 kiểm |
|:---|:---|:---|
| Phiên bản trong header record, byte thấp: `03 03` thành `03 fc` | Không có, handshake xong | Ở record đầu tiên, OpenSSL chỉ kiểm byte cao ([ssl3_record.c#L336-L361](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L336-L361)) |
| Phiên bản trong header record, byte cao: `03 03` thành `fc 03` | Không có alert: client dừng, wrong version number | [ssl3_record.c#L336-L361](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L336-L361) |
| `msg_type` thành 8 | `unexpected_message` (10) | [statem_clnt.c#L398](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L398) |
| `length` thành 117 | `decode_error` (50), bad length | [statem_clnt.c#L1433-L1440](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1433-L1440) |
| `length` thành 119 | `unexpected_message` (10), unexpected message | [rec_layer_s3.c#L1512-L1522](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1512-L1522) |
| `length` thành 65654 | `illegal_parameter` (47), excessive message size | [statem.c#L609-L613](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c#L609-L613), giới hạn ở [statem_local.h#L32](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_local.h#L32) |
| Độ dài record thành 128, record change_cipher_spec thành đuôi của nó | `unexpected_message` (10), not on record boundary | [statem_clnt.c#L1494-L1503](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1494-L1503) |
| Độ dài extensions thành 47 | `decode_error` (50), bad length | [statem_clnt.c#L1433-L1440](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1433-L1440) |
| Độ dài `legacy_session_id_echo` thành 33, client gửi session ID rỗng | `illegal_parameter` (47), ssl3 session id too long | [statem_clnt.c#L1416-L1421](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1416-L1421) |
| Một byte của `legacy_session_id_echo` | `illegal_parameter` (47), invalid session id | [statem_clnt.c#L1464-L1468](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1464-L1468) |
| `legacy_compression_method` thành 255 | `illegal_parameter` (47), invalid compression algorithm | [statem_clnt.c#L1458-L1462](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1458-L1462) |
| `cipher_suite` thành AES_128, client chỉ gửi AES_256 | `illegal_parameter` (47), wrong cipher returned | [statem_clnt.c#L1325-L1331](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1325-L1331) |
| `cipher_suite` thành `13 ff`, không có suite này | `illegal_parameter` (47), unknown cipher returned | [statem_clnt.c#L1309-L1315](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1309-L1315) |
| `cipher_suite` thành `c0 2c`, suite TLS 1.2 client có gửi | `illegal_parameter` (47), wrong cipher returned | [statem_clnt.c#L1316-L1323](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1316-L1323) |
| `selected_version` thành TLS 1.2 | `illegal_parameter` (47), bad protocol version number | [extensions_clnt.c#L1714-L1722](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L1714-L1722) |
| Nhóm của key_share thành secp256r1 (P-256) | `illegal_parameter` (47), bad key share | [extensions_clnt.c#L1790-L1797](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L1790-L1797) |
| Độ dài `key_exchange` thành 33, khóa X25519 dài 32 byte | `decode_error` (50), length mismatch | [extensions_clnt.c#L1826-L1830](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L1826-L1830) |
| Byte đầu `04` của khóa P-256, client `-groups P-256` | `illegal_parameter` (47), bad ecpoint | [extensions_clnt.c#L1841-L1846](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L1841-L1846) |
| Một byte tọa độ x của khóa P-256 | `illegal_parameter` (47), bad ecpoint | Như trên |
| key_share đổi loại thành pre_shared_key (41), client không gửi PSK | `unsupported_extension` (110), unsolicited extension | [extensions.c#L597-L627](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L597-L627) |
| key_share đổi loại thành server_name (0), chỉ hợp lệ ở EncryptedExtensions | `illegal_parameter` (47), bad extension | [statem_clnt.c#L1483-L1490](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1483-L1490) |
| key_share đổi loại thành cookie (44), chỉ hợp lệ ở HelloRetryRequest | `illegal_parameter` (47), bad extension | [extensions.c#L585-L596](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L585-L596) |
| key_share đổi loại thành supported_versions (43), trùng loại | `illegal_parameter` (47), bad extension | [extensions.c#L585-L596](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L585-L596) |
| key_share đổi loại thành renegotiation_info (`ff 01`), client không gửi | `illegal_parameter` (47), bad extension | [extensions.c#L612-L623](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L612-L623), rồi [statem_clnt.c#L1483-L1490](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1483-L1490) |
| key_share đổi loại thành `33 33`, loại không ai định nghĩa | `missing_extension` (109), no suitable key share | [extensions.c#L487](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L487), rồi [L1299-L1305](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1299-L1305) |
| `legacy_version` thành TLS 1.0 | `bad_record_mac` (20), ở record mã hóa đầu tiên | Không kiểm, transcript lệch |
| Một byte bản mã của record EncryptedExtensions, offset 140 | `bad_record_mac` (20) | Tag AEAD sai ([record.md](../../record/record.md) mục 3) |
| Byte cao phiên bản trong header của record đó, offset 134 | `protocol_version` (70), wrong version number | [ssl3_record.c#L336-L361](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L336-L361) |
| Byte thấp phiên bản trong header của record đó, offset 135 | `decode_error` (50), wrong version number | [ssl3_record.c#L364-L379](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L364-L379) |
| `selected_identity` thành 1, client chỉ gửi một PSK | `illegal_parameter` (47), bad psk identity | [extensions_clnt.c#L1931-L1937](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L1931-L1937) |

</div>

- **Trong 28 ca client gửi alert, 16 ca là `illegal_parameter` (47).** RFC 8446 đòi đúng alert này cho session ID và cipher suite ([mục 4.1.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.3)), `selected_version` ([mục 4.2.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.1)), extension sai thông điệp ([mục 4.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2)) và `selected_identity` ([mục 4.2.11](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.11)). Các bước kiểm còn lại không có câu MUST nêu alert, nên alert theo định nghĩa ở RFC 8446 [mục 6.2](https://www.rfc-editor.org/rfc/rfc8446#section-6.2). `decode_error` dành cho trường vượt khoảng hay sai cú pháp. `illegal_parameter` dành cho trường đúng cú pháp mà sai giá trị, như nén khác 0, nhóm key_share sai, khóa không nằm trên đường cong hay extension trùng loại. Session ID 33 byte vượt khoảng `<0..32>` nên ứng với `decode_error`, nhưng OpenSSL trả 47. Chỉ chuỗi lý do client OpenSSL in ra, như `invalid session id`, mới cho biết trường nào sai.
- **Client kiểm cả khóa của server.** Độ dài `key_exchange` phải khớp đúng phần còn lại của extension. Khóa P-256 phải là một điểm hợp lệ: byte đầu `04` báo dạng không nén, rồi tới hai tọa độ, và điểm phải nằm trên đường cong ([RFC 8446 mục 4.2.8.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.8.2)). OpenSSL kiểm điểm khi nạp khóa, và trả `bad ecpoint` cho cả hai ca P-256. Hai ca này dùng client `-groups P-256`, nên khóa nằm ở offset 95 tới 159 của record.
- **Độ dài và ranh giới.** `length` ngắn hơn thật thì khối extension hụt một byte và client trả `decode_error`. Dài hơn thì client đọc thêm từ record kế tiếp, gặp record change_cipher_spec trước khi chốt phiên bản, và trả `unexpected_message`. Trường `length` dài 3 byte nên cho phép tới gần 16 MiB. OpenSSL đặt giới hạn 65607 byte cho ServerHello, và từ chối ngay khi đọc header handshake, trước khi đọc thân. Ở TLS 1.3, khóa đổi ngay sau ServerHello, nên ServerHello phải là thông điệp cuối của record (RFC 8446 [mục 5.1](https://www.rfc-editor.org/rfc/rfc8446#section-5.1)). Relay gộp record change_cipher_spec vào record ServerHello thì client trả `unexpected_message` với lý do `not on record boundary`.
- **Thông điệp handshake nằm trong transcript, header record thì không.** Đổi `legacy_version` không bị bắt ở ServerHello. Nhưng ServerHello nằm trong transcript sinh khóa handshake ([key-schedule.md](../../key-schedule/key-schedule.md) mục 3), nên client tính ra khóa khác server, không giải mã được EncryptedExtensions, và trả `bad_record_mac`. Header record không vào transcript. [RFC 8446 mục 5.1](https://www.rfc-editor.org/rfc/rfc8446#section-5.1) bắt bên nhận bỏ qua phiên bản trong đó, còn OpenSSL chặt hơn. Ở record đầu tiên server gửi, record chở ServerHello, client OpenSSL chỉ kiểm byte cao của phiên bản ([authentication.md](../authentication/authentication.md) mục 5.3). Byte cao sai thì client dừng mà không gửi alert, vì thứ nó nhận có thể không phải TLS ([ssl3_record.c#L353-L355](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L353-L355)). Byte thấp sai thì handshake vẫn xong.
- **Header của record mã hóa được bảo vệ.** Nó là additional data của AEAD ([RFC 8446 mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2)). OpenSSL còn kiểm nó trước khi giải mã: phiên bản phải là `03 03`, sai byte thấp thì client trả `decode_error`. Byte cao sai thì bước kiểm chung cho mọi record bắt trước. Record EncryptedExtensions không phải record đầu tiên, nên client gửi `protocol_version`.
- **Byte bản mã được tag AEAD bảo vệ.** Record EncryptedExtensions bắt đầu ở offset 133, sau 127 byte ServerHello và 6 byte change_cipher_spec, và bản mã của nó bắt đầu ở 138. Đảo byte 140 làm tag sai, và client trả `bad_record_mac`.
- **Ca `selected_identity` dùng lại phiên của ca ngay trước nó.** ServerHello của lần nối lại phiên dài hơn ServerHello của handshake đầy đủ 6 byte. Ngay sau key_share, ở offset 127, là pre_shared_key `00 29 00 02` rồi 2 byte `selected_identity`. Client gửi đúng một PSK, nên chỉ số hợp lệ duy nhất là 0 (RFC 8446 [mục 4.2.11](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.11)).

Client OpenSSL 3.0.2 kiểm extension của ServerHello qua ba bước, nên cùng một kiểu lỗi có thể ra ba alert khác nhau:

1. Lúc gom extension (`tls_collect_extensions`), client chưa biết phiên bản. Loại nó không biết bị bỏ qua ([extensions.c#L487](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L487)): ca `33 33` chỉ hỏng sau đó, khi ServerHello thiếu key_share, với `missing_extension` ([L1299-L1305](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1299-L1305)). Loại không hợp lệ ở ServerHello của cả TLS 1.2 lẫn 1.3, như cookie, hay loại lặp lại, như supported_versions lần hai, bị trả 47 ([extensions.c#L585-L596](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L585-L596)).
2. Trong cùng vòng lặp, loại client chưa gửi bị trả `unsupported_extension` (110), như pre_shared_key ([extensions.c#L597-L627](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L597-L627)). OpenSSL miễn bốn loại khỏi bước này. cookie được miễn vì HRR được mang cookie dù client chưa gửi extension này. renegotiation_info được miễn vì client báo hỗ trợ bằng cipher suite giả `00 ff`, không bằng extension. signed_certificate_timestamp được miễn vì bộ parse của chính extension đó tự kiểm client có hỏi hay không. Loại thứ tư là `cryptopro_bug` của GOST, chỉ ở ServerHello TLS 1.2.
3. Khi supported_versions đã chốt TLS 1.3, `tls_validate_all_contexts` trả 47 cho loại chỉ hợp lệ ở ServerHello TLS 1.2, như server_name và renegotiation_info ([statem_clnt.c#L1483-L1490](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1483-L1490)).

[RFC 8446 mục 4.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2) đòi `unsupported_extension` cho mọi extension client không gửi. OpenSSL lệch ở loại lạ và ở bốn loại được miễn.

## 3. Lựa chọn của server

Server OpenSSL mặc định đi theo client: cipher suite và key share đều chọn theo thứ tự của client, còn danh sách của server chỉ dùng để lọc. Ngoại lệ là nhóm của HelloRetryRequest, chọn theo thứ tự của server. Với TLS 1.3, OpenSSL 3.0.2 quyết theo thứ tự cố định trong `tls_early_post_process_client_hello`: phiên bản ([L1644](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1644)), rồi cipher suite ([L1736-L1755](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1736-L1755)), rồi các extension của ClientHello, trong đó có key_share và pre_shared_key ([L1862](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1862)). Cuối cùng nó điền random của server ([L1877](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1877)). Bước này phải đi sau bước chọn phiên bản, vì 8 byte cuối của random phụ thuộc phiên bản đã chọn (mục 5.1). Với TLS 1.2, cipher suite được chọn sau, ở `tls_post_process_client_hello` ([L2214-L2224](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L2214-L2224)). Bảng dưới là quy tắc của từng bước:

<div align="center">

| Bước | RFC 8446 | OpenSSL 3.0.2 | Không có lựa chọn chung |
|:---|:---|:---|:---|
| Phiên bản | Chỉ chọn phiên bản có trong supported_versions; không có extension này thì theo `legacy_version` ([mục 4.2.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.1)) | Phiên bản cao nhất trong supported_versions mà server bật ([statem_lib.c#L1826-L1831](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1826-L1831)) | `protocol_version` (70) |
| Cipher suite, mặc định | Một suite trong danh sách của client ([mục 4.1.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.3)) | Suite đầu tiên trong danh sách của client mà server bật ([s3_lib.c#L4198](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L4198), [L4276](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L4276)) | `handshake_failure` (40) ([statem_srvr.c#L1739-L1743](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1739-L1743)) |
| Cipher suite, `-serverpref` | Như trên | Suite đầu tiên trong danh sách của server có trong danh sách client gửi ([s3_lib.c#L4155-L4156](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L4155-L4156)) | Như trên |
| Cipher suite, TLS 1.2 | | Như hai hàng trên, và suite phải dùng được với khóa của server ([s3_lib.c#L4219-L4274](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L4219-L4274)). Suite ECDHE chỉ được xét khi hai bên có nhóm chung ([s3_lib.c#L4270-L4271](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L4270-L4271), [t1_lib.c#L959-L963](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L959-L963)) | `handshake_failure` (40) ([statem_srvr.c#L2218-L2222](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L2218-L2222)) |
| Nhóm khóa, có key share dùng được | Server tự chọn nhóm; client chưa gửi key share cho nhóm đó thì server phải gửi HRR ([mục 4.1.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.1)) | Key share đầu tiên, theo thứ tự client, có nhóm server bật ([extensions_srvr.c#L644-L660](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L644-L660)) | |
| Nhóm khóa, không có key share dùng được | Gửi HelloRetryRequest ([mục 4.1.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.1)) | HRR với nhóm đầu tiên trong danh sách của server mà client có trong supported_groups ([extensions.c#L1374-L1390](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1374-L1390)) | `handshake_failure` (40) ([extensions.c#L1392-L1398](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1392-L1398)) |
| Nhóm khóa, TLS 1.2 | | Nhóm đầu tiên trong supported_groups của client mà server bật; có `-serverpref` thì theo thứ tự của server ([t1_lib.c#L596](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L596), [L627](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L627)) | `handshake_failure` (40) ở bước chọn cipher suite, log server ghi `no shared cipher` |
| PSK | PSK chỉ dùng với cipher suite cùng hàm băm ([mục 4.2.11](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.11), [4.6.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.6.1)) | Chọn cipher suite trước, rồi bỏ mọi PSK có hàm băm khác ([extensions_srvr.c#L1156-L1166](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1156-L1166)) | Handshake đầy đủ |

</div>

Hai tùy chọn của server đổi bước chọn cipher suite. `-serverpref` bật `SSL_OP_CIPHER_SERVER_PREFERENCE`. `-prioritize_chacha` bật `SSL_OP_PRIORITIZE_CHACHA`. Lý do của tùy chọn thứ hai: trên CPU không có lệnh AES phần cứng, như nhiều thiết bị di động, ChaCha20 nhanh hơn AES khoảng ba lần ([RFC 8439 mục 1](https://www.rfc-editor.org/rfc/rfc8439#section-1)). Client như vậy đặt ChaCha20 lên đầu. Theo [SSL_CTX_set_options(3)](https://www.openssl.org/docs/man3.0/man3/SSL_CTX_set_options.html), tùy chọn này cho những client đó dùng ChaCha20 khi suite này nằm ở bất kỳ vị trí nào trong danh sách server, còn với client khác server vẫn giữ thứ tự của mình. Nó chỉ có tác dụng khi đã bật `-serverpref`, vì nhánh của nó nằm bên trong nhánh server preference. Khi đó, nếu suite đầu của client là ChaCha20, mọi suite ChaCha20 của server được đẩy lên đầu danh sách server ([s3_lib.c#L4155-L4196](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L4155-L4196)).

Ở TLS 1.2, cipher suite còn chọn cả cách trao đổi khóa và thuật toán ký, nên OpenSSL bỏ những suite không dùng được với khóa của server. Chứng chỉ ECDSA của lab loại mọi suite ECDHE-RSA.

Danh sách cipher suite TLS 1.3 mặc định của server là TLS_AES_256_GCM_SHA384, TLS_CHACHA20_POLY1305_SHA256, TLS_AES_128_GCM_SHA256 ([ssl_ciph.c#L2234-L2239](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_ciph.c#L2234-L2239)). Danh sách nhóm mặc định trong source là X25519, P-256, X448, P-521, P-384, bảy nhóm GOST, rồi các nhóm ffdhe ([t1_lib.c#L195-L213](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L195-L213)). Danh sách server thật gửi trong lab ở mục 6 có 10 nhóm, không có nhóm GOST: OpenSSL chỉ giữ những nhóm mà một provider đã nạp có ([t1_lib.c#L395-L403](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L395-L403)), và provider mặc định không có GOST. P-256 có ba tên: `secp256r1` của IANA, `prime256v1` của OpenSSL, và P-256 của NIST.

Lab dưới đây đổi đầu vào ở server hay ở client, rồi in thứ server đã chọn. Dòng bắt đầu bằng `==` ghi tùy chọn của server. Mỗi dòng còn lại bắt đầu bằng tùy chọn của client. Server của lab là `openssl s_server` không có `-quiet`, nên nó ghi lỗi vào log. Client nhận alert thì dòng đó in thêm lý do server ghi.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. Each case changes one
# input of the server's choice: on the server (openssl s_server, its options
# on the "==" lines) or on the client (openssl s_client): the cipher suites
# and their order, the groups, the versions, the session to resume. Each line
# shows what the server chose, version, cipher suite, group, HelloRetryRequest
# and resumption, or the alert the client received and the reason the server
# logged. Needs no root:
#   unshare --user --map-root-user --net --mount bash choose.sh
. ./office.sh
. ./tlsnet.sh
mkfifo /run/tls/stdin
exec 3<> /run/tls/stdin                       # s_server reads stdin: one that never ends
chose() {                                     # chose CASE S_CLIENT_OPTIONS: what the server chose
    local errors=$(grep -c ':error:' /run/tls/server.log)
    local out=$(sleep 0.3 | ip netns exec laptop openssl s_client -connect 198.51.100.10:443 \
        -servername www.example.net -CAfile /run/tls/root.pem -msg "${@:2}" 2>&1)
    local alert=$(grep -A1 '^<<< .*Alert.*fatal' <<< "$out" | tr -d '\n' |
        sed -n 's/.*fatal \([a-z_]*\) *02 \([0-9a-f]*\).*/\1 \2/p')
    if [ -n "$alert" ]; then
        for i in $(seq 40); do                # the server logs its error after it sends the alert
            [ $(grep -c ':error:' /run/tls/server.log) -gt $errors ] && break
            sleep 0.05
        done
        set -- "$1" $alert "$(grep ':error:' /run/tls/server.log | sed -n "$((errors + 1))p" |
            sed -n 's/^[0-9A-F]*:error:[0-9A-F]*:SSL routines:[^:]*:\([^:]*\):.*/\1/p')"
        printf '%-38s alert %s (%d) received; server: %s\n' "$1" $2 0x$3 "$4"
        return
    fi
    printf '%-38s %s %s %s%s%s\n' "$1" $(sed -n 's/^\(New\|Reused\), \(TLSv1\.[23]\), Cipher is \(.*\)/\2 \3/p' <<< "$out") \
        "$(sed -n 's/^Server Temp Key: \(ECDH, \)\{0,1\}\([^,]*\),.*/\2/p' <<< "$out")" \
        "$([ $(grep -c '^>>> .*ClientHello' <<< "$out") = 2 ] && echo ', after a HelloRetryRequest')" \
        "$(grep -q '^Reused,' <<< "$out" && echo ', session resumed')"
}
server() {                                    # server S_SERVER_OPTIONS: restart the server with these options
    [ -n "${server:-}" ] && tls_stop
    echo "== server ${*:-defaults}"
    (exec ip netns exec web openssl s_server -accept 443 -cert /run/tls/www.pem -key /run/tls/www.key \
        -cert_chain /run/tls/issuing.pem "$@" < /run/tls/stdin) > /run/tls/server.log 2>&1 &
    server=$!
    until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
}
server
chose "client defaults"
chose "client AES_128:AES_256" -ciphersuites TLS_AES_128_GCM_SHA256:TLS_AES_256_GCM_SHA384
server -serverpref
chose "client AES_128:AES_256" -ciphersuites TLS_AES_128_GCM_SHA256:TLS_AES_256_GCM_SHA384
chose "client P-256:X25519, share P-256" -groups P-256:X25519
server -serverpref -ciphersuites TLS_AES_128_GCM_SHA256:TLS_CHACHA20_POLY1305_SHA256
chose "client CHACHA20:AES_128" -ciphersuites TLS_CHACHA20_POLY1305_SHA256:TLS_AES_128_GCM_SHA256
server -serverpref -prioritize_chacha -ciphersuites TLS_AES_128_GCM_SHA256:TLS_CHACHA20_POLY1305_SHA256
chose "client CHACHA20:AES_128" -ciphersuites TLS_CHACHA20_POLY1305_SHA256:TLS_AES_128_GCM_SHA256
chose "client AES_128:CHACHA20" -ciphersuites TLS_AES_128_GCM_SHA256:TLS_CHACHA20_POLY1305_SHA256
server -ciphersuites TLS_AES_256_GCM_SHA384
chose "client AES_128 only" -ciphersuites TLS_AES_128_GCM_SHA256
server
chose "client P-256:X25519, share P-256" -groups P-256:X25519
server -groups X25519
chose "client P-256:X25519, share P-256" -groups P-256:X25519
server -groups P-256:X25519
chose "client P-384:X25519:P-256, share P-384" -groups P-384:X25519:P-256
server -groups P-384
chose "client X25519 only" -groups X25519
chose "client -no_tls1_3 -groups X25519:P-256" -no_tls1_3 -groups X25519:P-256
server
chose "client -no_tls1_3" -no_tls1_3
chose "client -no_tls1_3, RSA:ECDSA suites" -no_tls1_3 -cipher ECDHE-RSA-AES128-GCM-SHA256:ECDHE-ECDSA-AES256-GCM-SHA384
chose "client -no_tls1_3, RSA suite only" -no_tls1_3 -cipher ECDHE-RSA-AES128-GCM-SHA256
chose "client -no_tls1_3 -groups P-256:X25519" -no_tls1_3 -groups P-256:X25519
server -serverpref
chose "client -no_tls1_3 -groups P-256:X25519" -no_tls1_3 -groups P-256:X25519
server -no_tls1_3
chose "client defaults"
server -tls1_3
chose "client -no_tls1_3" -no_tls1_3
server
chose "client defaults, saves the session" -sess_out /run/tls/s384.pem
chose "  resumes it with AES_256" -sess_in /run/tls/s384.pem
chose "  resumes it with AES_128" -sess_in /run/tls/s384.pem -ciphersuites TLS_AES_128_GCM_SHA256
chose "client AES_128, saves the session" -sess_out /run/tls/s256.pem -ciphersuites TLS_AES_128_GCM_SHA256
chose "  resumes it with CHACHA20" -sess_in /run/tls/s256.pem -ciphersuites TLS_CHACHA20_POLY1305_SHA256
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash choose.sh
# -> == server defaults
# -> client defaults                        TLSv1.3 TLS_AES_256_GCM_SHA384 X25519
# -> client AES_128:AES_256                 TLSv1.3 TLS_AES_128_GCM_SHA256 X25519
# -> == server -serverpref
# -> client AES_128:AES_256                 TLSv1.3 TLS_AES_256_GCM_SHA384 X25519
# -> client P-256:X25519, share P-256       TLSv1.3 TLS_AES_256_GCM_SHA384 prime256v1
# -> == server -serverpref -ciphersuites TLS_AES_128_GCM_SHA256:TLS_CHACHA20_POLY1305_SHA256
# -> client CHACHA20:AES_128                TLSv1.3 TLS_AES_128_GCM_SHA256 X25519
# -> == server -serverpref -prioritize_chacha -ciphersuites TLS_AES_128_GCM_SHA256:TLS_CHACHA20_POLY1305_SHA256
# -> client CHACHA20:AES_128                TLSv1.3 TLS_CHACHA20_POLY1305_SHA256 X25519
# -> client AES_128:CHACHA20                TLSv1.3 TLS_AES_128_GCM_SHA256 X25519
# -> == server -ciphersuites TLS_AES_256_GCM_SHA384
# -> client AES_128 only                    alert handshake_failure (40) received; server: no shared cipher
# -> == server defaults
# -> client P-256:X25519, share P-256       TLSv1.3 TLS_AES_256_GCM_SHA384 prime256v1
# -> == server -groups X25519
# -> client P-256:X25519, share P-256       TLSv1.3 TLS_AES_256_GCM_SHA384 X25519, after a HelloRetryRequest
# -> == server -groups P-256:X25519
# -> client P-384:X25519:P-256, share P-384 TLSv1.3 TLS_AES_256_GCM_SHA384 prime256v1, after a HelloRetryRequest
# -> == server -groups P-384
# -> client X25519 only                     alert handshake_failure (40) received; server: no suitable key share
# -> client -no_tls1_3 -groups X25519:P-256 alert handshake_failure (40) received; server: no shared cipher
# -> == server defaults
# -> client -no_tls1_3                      TLSv1.2 ECDHE-ECDSA-AES256-GCM-SHA384 X25519
# -> client -no_tls1_3, RSA:ECDSA suites    TLSv1.2 ECDHE-ECDSA-AES256-GCM-SHA384 X25519
# -> client -no_tls1_3, RSA suite only      alert handshake_failure (40) received; server: no shared cipher
# -> client -no_tls1_3 -groups P-256:X25519 TLSv1.2 ECDHE-ECDSA-AES256-GCM-SHA384 prime256v1
# -> == server -serverpref
# -> client -no_tls1_3 -groups P-256:X25519 TLSv1.2 ECDHE-ECDSA-AES256-GCM-SHA384 X25519
# -> == server -no_tls1_3
# -> client defaults                        TLSv1.2 ECDHE-ECDSA-AES256-GCM-SHA384 X25519
# -> == server -tls1_3
# -> client -no_tls1_3                      alert protocol_version (70) received; server: unsupported protocol
# -> == server defaults
# -> client defaults, saves the session     TLSv1.3 TLS_AES_256_GCM_SHA384 X25519
# ->   resumes it with AES_256              TLSv1.3 TLS_AES_256_GCM_SHA384 X25519, session resumed
# ->   resumes it with AES_128              TLSv1.3 TLS_AES_128_GCM_SHA256 X25519
# -> client AES_128, saves the session      TLSv1.3 TLS_AES_128_GCM_SHA256 X25519
# ->   resumes it with CHACHA20             TLSv1.3 TLS_CHACHA20_POLY1305_SHA256 X25519, session resumed
```

</details>

<div align="center">

| Server | Client | Server chọn | Quy tắc thấy được |
|:---|:---|:---|:---|
| Mặc định | Mặc định | TLS 1.3, AES_256, X25519 | Hai bên cùng ưu tiên AES_256 và X25519 |
| Mặc định | AES_128:AES_256 | AES_128 | Thứ tự của client thắng |
| `-serverpref` | AES_128:AES_256 | AES_256 | Thứ tự của server thắng |
| `-serverpref` | P-256:X25519, key share P-256 | P-256, không HRR | `-serverpref` không đổi cách chọn key share |
| `-serverpref`, AES_128:CHACHA20 | CHACHA20:AES_128 | AES_128 | Thứ tự của server thắng |
| Thêm `-prioritize_chacha` | CHACHA20:AES_128 | CHACHA20 | ChaCha20 lên đầu vì client đặt nó đầu tiên |
| Thêm `-prioritize_chacha` | AES_128:CHACHA20 | AES_128 | Client không đặt ChaCha20 đầu tiên thì server giữ thứ tự của mình |
| Chỉ AES_256 | Chỉ AES_128 | `handshake_failure` (40), log `no shared cipher` | Không có suite chung |
| Mặc định | P-256:X25519, key share P-256 | P-256, không HRR | Key share của client thắng, dù server ưu tiên X25519 |
| Chỉ X25519 | P-256:X25519, key share P-256 | X25519 sau HRR | Không có key share dùng được thì server gửi HRR |
| P-256:X25519 | P-384:X25519:P-256, key share P-384 | P-256 sau HRR | Nhóm của HRR theo thứ tự server |
| Chỉ P-384 | Chỉ X25519 | `handshake_failure` (40), log `no suitable key share` | Không có nhóm chung |
| Chỉ P-384 | `-no_tls1_3 -groups X25519:P-256` | `handshake_failure` (40), log `no shared cipher` | TLS 1.2 không có nhóm chung thì mọi suite ECDHE bị loại |
| Mặc định | `-no_tls1_3` | TLS 1.2 | Phiên bản cao nhất cả hai bật |
| Mặc định | `-no_tls1_3`, ECDHE-RSA rồi ECDHE-ECDSA | ECDHE-ECDSA | Suite ECDHE-RSA không dùng được với chứng chỉ ECDSA |
| Mặc định | `-no_tls1_3`, chỉ ECDHE-RSA | `handshake_failure` (40), log `no shared cipher` | Như trên |
| Mặc định | `-no_tls1_3 -groups P-256:X25519` | P-256 | Nhóm TLS 1.2 theo thứ tự client |
| `-serverpref` | `-no_tls1_3 -groups P-256:X25519` | X25519 | Nhóm TLS 1.2 theo thứ tự server |
| `-no_tls1_3` | Mặc định | TLS 1.2 | Phiên bản cao nhất cả hai bật, từ phía server |
| `-tls1_3` | `-no_tls1_3` | `protocol_version` (70), log `unsupported protocol` | Không có phiên bản chung |
| Mặc định | Nối lại phiên AES_256 bằng AES_256 | Nối lại | PSK cùng hàm băm SHA-384 |
| Mặc định | Nối lại phiên AES_256 bằng AES_128 | Handshake đầy đủ | SHA-256 khác SHA-384, PSK bị bỏ |
| Mặc định | Nối lại phiên AES_128 bằng CHACHA20 | Nối lại với CHACHA20 | Suite khác vẫn được, miễn cùng SHA-256 |

</div>

- **Trong ba lựa chọn của mục này, thứ tự của server chỉ có tác dụng ở ba chỗ**: cipher suite khi bật `-serverpref`, nhóm ECDHE của TLS 1.2 khi bật `-serverpref`, và nhóm của HelloRetryRequest. Ca `-serverpref` với key share P-256 cho thấy tùy chọn này không đổi cách chọn key share của TLS 1.3.
- **TLS 1.2 không có nhóm chung thì server báo `no shared cipher`.** OpenSSL không chọn nhóm rồi mới hỏng. Lúc chọn cipher suite, nó bỏ mọi suite ECDHE khi hai bên không có nhóm chung, và hết suite thì gửi `handshake_failure` với lý do `no shared cipher`, như khi danh sách cipher suite không giao nhau. Client của ca này giữ P-256 trong supported_groups, nên chứng chỉ ECDSA P-256 của server vẫn dùng được ([t1_lib.c#L917-L923](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L917-L923)), và chỉ nhóm ECDHE là thiếu. Với TLS 1.3, ca không có nhóm chung ngay trên nó cho lý do `no suitable key share`. Alert trên dây như nhau, nhưng log của server TLS 1.2 trỏ về cipher suite, không trỏ về nhóm.
- **Server OpenSSL 3.0.2 không bắt client tốn thêm một RTT chỉ để dùng nhóm server ưu tiên hơn**, dù RFC cho phép. Client gửi key share P-256 thì nhận P-256 ngay. Server chỉ báo nhóm nó ưu tiên qua `supported_groups` trong EncryptedExtensions, để client dùng cho lần sau (mục 6).
- **Client OpenSSL giới hạn ở TLS 1.2 không gửi supported_versions.** Server khi đó chọn theo `legacy_version`. `hello` đọc ClientHello của `curl --tls-max 1.2` trong capture `down2.pcap` ở mục 5.4 và in `versions none`.
- **PSK dùng để nối lại phiên (lấy từ ticket) chỉ gắn với hàm băm, không gắn với cipher suite.** Phiên AES_256 (SHA-384) không nối lại được bằng AES_128 (SHA-256). Phiên AES_128 nối lại được bằng ChaCha20 vì cả hai dùng SHA-256. Chi tiết của PSK ở [resumption.md](../../resumption/resumption.md) mục 3.

## 4. HelloRetryRequest

### 4.1. Cấu trúc trên dây

HelloRetryRequest (HRR) là một ServerHello có `random` cố định: SHA-256 của chuỗi ASCII "HelloRetryRequest" (RFC 8446 [mục 4.1.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.3)). Lệnh dưới đây tính lại giá trị đó:

<details>
<summary>Output</summary>

```bash
printf HelloRetryRequest | sha256sum
# -> cf21ad74e59a6111be1d8c021e65b891c2a211167abb8c5e079e09e2c8a8339c  -
```

</details>

Middlebox thấy HRR như một ServerHello bình thường. [RFC 8446 mục 4.1.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.3) bắt client xem `random` trước tiên, và xử lý thông điệp như HRR nếu random bằng hằng số này. Với HRR, [mục 4.1.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.4) bắt client kiểm `legacy_version`, `legacy_session_id_echo`, `cipher_suite` và `legacy_compression_method` như mục 4.1.3 quy định. ServerHello thì khác: [mục 4.2.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.1) bắt client bỏ qua `legacy_version` khi có supported_versions (mục 2.2). Client OpenSSL 3.0.2 làm theo thứ tự ngược: nó chỉ so `random` khi `legacy_version` là `03 03` ([statem_clnt.c#L1394-L1406](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1394-L1406)), nên HRR có `legacy_version` khác bị đọc như ServerHello (mục 4.5). HRR khác ServerHello ở phần extension ([RFC 8446 mục 4.1.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.4)):

<div align="center">

| Extension | Trong ServerHello | Trong HelloRetryRequest |
|:---|:---|:---|
| supported_versions | Bắt buộc, `selected_version` | Bắt buộc, `selected_version` |
| key_share | Một KeyShareEntry: nhóm, độ dài, khóa | Chỉ `selected_group`, 2 byte, không có khóa |
| cookie | Không được có | Tùy chọn. RFC chỉ cho cookie làm ngoại lệ của quy tắc "client phải gửi trước" |
| pre_shared_key | `selected_identity` khi nối lại phiên | Không được có |

</div>

Lab dưới đây có năm phần. Phần đầu dựng một HRR từ server có giữ trạng thái: server chỉ chấp nhận X25519, còn `s_client -groups P-256:X25519` chỉ gửi key share P-256. Phần hai chạy server không trạng thái (`s_server -stateless`) với `s_client` và curl mặc định: cả hai thất bại, lý do ở cuối mục 4.4. Phần ba chạy server đó với `s_client -no_middlebox`, rồi thêm hai kết nối nữa tới cùng server (mục 4.4). Phần tư dùng relay `mitm` sửa mỗi lần một trường của HRR, hay một byte của ClientHello 1, kể cả một lần nối lại phiên (mục 4.5). Phần cuối đảo một byte trong cookie của một server không trạng thái mới (mục 4.4). Từ phần hai, server ghi lỗi vào log, nên khi client nhận alert, dòng kết quả có thêm lý do server ghi. Output của `hello` cho HRR của phần đầu nằm cuối khối Output.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. First a HelloRetryRequest
# from a server that accepts only X25519, to openssl s_client whose only key
# share is for P-256: frames in hrr.pcap, secrets in hrr.keys. Then a server
# that keeps no state between the two ClientHellos (s_server -stateless),
# with the defaults of s_client and of curl, then with s_client without the
# middlebox compatibility mode: frames of that one in stateless.pcap, secrets
# in stateless.keys. The same server gets two more connections after that
# one. Last, the relay mitm changes one field of the HelloRetryRequest, or a
# byte of the first ClientHello, and the fatal alert sent or received by the
# client is printed, with the reason the server logs for an alert it sends.
# Needs no root:
#   unshare --user --map-root-user --net --mount bash hrr.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
client() {                                    # client S_CLIENT_OPTIONS: openssl s_client on the laptop
    sleep 0.3 | ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile /run/tls/root.pem "$@" 2>&1
}
connect() {                                   # connect [S_CLIENT_OPTIONS]: the ClientHellos sent, and the result
    local out=$(client -msg "$@")
    echo "s_client ${1:-defaults}: $(grep -c '^>>> .*ClientHello' <<< "$out") ClientHello, $(sed -n -e 's/^New, \(TLS.*\), Cipher is \(.*\)/\1 \2/p' \
        -e 's/^[0-9A-F]*:error:\([0-9A-F]*\):SSL routines:[^:]*:\([^:]*\):.*/\2 (\1)/p' <<< "$out" | head -1)"
}
mkfifo /run/tls/stdin
exec 3<> /run/tls/stdin                       # s_server reads stdin: one that never ends
log_server() {                                # log_server S_SERVER_OPTIONS: s_server that logs its errors
    (exec ip netns exec web openssl s_server -accept 443 -cert /run/tls/www.pem -key /run/tls/www.key \
        -cert_chain /run/tls/issuing.pem "$@" < /run/tls/stdin) > /run/tls/server.log 2>&1 &
    server=$!
    until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
}
tls_server -groups X25519
./capture laptop:eth0 1000 hrr.pcap & capture=$!
sleep 0.2
client -groups P-256:X25519 -keylogfile hrr.keys > /dev/null
wait $capture
tls_stop
log_server -stateless
echo "== s_server -stateless, s_client and curl with their defaults"
connect
https https://www.example.net/ -o /dev/null -sS 2>&1 || true
echo "server log: $(grep -v '^Using\|^ACCEPT' /run/tls/server.log | paste -sd ' ')"
echo "== the same server, client -no_middlebox"
./capture laptop:eth0 1000 stateless.pcap & capture=$!
sleep 0.2
connect -no_middlebox -keylogfile stateless.keys
wait $capture
echo "== the same server after its first stateless handshake"
connect
connect -no_middlebox
tls_stop
ip netns exec router iptables -t nat -I PREROUTING -i eth0 -p tcp --dport 443 -j REDIRECT --to-ports 8443
attack() {                                    # attack CASE "S_CLIENT_OPTIONS" EDITS...: one connection through mitm
    echo "== $1"
    ip netns exec router ./mitm 198.51.100.10 "${@:3}" > /run/tls/mitm.log &
    local mitm=$!
    until ip netns exec router ss -ltn | grep -q ':8443 '; do sleep 0.05; done
    local errors=$(grep -c ':error:' /run/tls/server.log)
    local out=$(client -groups P-256:X25519 -msg $2)
    kill $mitm
    wait $mitm 2> /dev/null || true
    sed 's/^/relay: /' /run/tls/mitm.log
    local alert=$(grep -A1 '^[<>][<>][<>] .*Alert.*fatal' <<< "$out" | tr -d '\n' |
        sed -n 's/^\(.\).*fatal \([a-z_]*\) *02 \([0-9a-f]*\).*/\1 \2 \3/p')
    local hellos=$(grep -c '^>>> .*ClientHello' <<< "$out")
    if [ -z "$alert" ]; then
        echo "client: $hellos ClientHello, $(sed -n 's/^\(New\|Reused\), .*/\1/p' <<< "$out") session"
        return
    fi
    set -- $alert
    if [ "$1" = ">" ]; then
        printf 'client: %d ClientHello, alert %s (%d) sent, %s\n' $hellos $2 0x$3 \
            "$(sed -n 's/^[0-9A-F]*:error:\([0-9A-F]*\):SSL routines:[^:]*:\([^:]*\):.*/\2 (\1)/p' <<< "$out" | head -1)"
        return
    fi
    for i in $(seq 40); do                    # the server logs its error after it sends the alert
        [ $(grep -c ':error:' /run/tls/server.log) -gt $errors ] && break
        sleep 0.05
    done
    printf 'client: %d ClientHello, alert %s (%d) received; server: %s\n' $hellos $2 0x$3 \
        "$(grep ':error:' /run/tls/server.log | sed -n "$((errors + 1))p" |
            sed -n 's/^[0-9A-F]*:error:\([0-9A-F]*\):SSL routines:[^:]*:\([^:]*\):.*/\2 (\1)/p')"
}
log_server -groups X25519
attack "selected_group secp256r1, already in key_share" "" replace-reply 00330002001d 003300020017
attack "selected_group secp384r1, not in supported_groups" "" replace-reply 00330002001d 003300020018
attack "key_share renamed 0x3333, no cookie either" "" replace-reply 00330002001d 33330002001d
attack "cipher_suite TLS_AES_128_GCM_SHA256, the ServerHello keeps AES_256" "" replace-reply 130200000c 130100000c
attack "legacy_version of the HelloRetryRequest TLS 1.0" "" replace-reply 020000540303 020000540301
attack "no change, the session is saved" "-sess_out /run/tls/s.pem" replace-reply 160303 160303
attack "key_share renamed pre_shared_key (41), the session offered" "-sess_in /run/tls/s.pem" replace-reply 00330002001d 002900020000
attack "selected_group secp384r1, client -groups P-256:X25519:P-384" "-groups P-256:X25519:P-384" \
    replace-reply 00330002001d 003300020018
attack "ClientHello 1 lists AES_128 first, ClientHello 2 AES_256 first" "" replace 130213031301 130113031302
attack "one byte of the random of ClientHello 1 flipped" "" flip 11
tls_stop
log_server -stateless
attack "s_server -stateless, client -no_middlebox, cookie byte 9 (time) flipped" "-no_middlebox" flip-reply 70
attack "s_server -stateless, client -no_middlebox, cookie byte 39 (hash) flipped" "-no_middlebox" flip-reply 100
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash hrr.sh
# -> == s_server -stateless, s_client and curl with their defaults
# -> s_client defaults: 2 ClientHello, unexpected eof while reading (0A000126)
# -> curl: (35) error:0A000126:SSL routines::unexpected eof while reading
# -> server log: ERROR ERROR
# -> == the same server, client -no_middlebox
# -> s_client -no_middlebox: 2 ClientHello, TLSv1.3 TLS_AES_256_GCM_SHA384
# -> == the same server after its first stateless handshake
# -> s_client defaults: 1 ClientHello, TLSv1.3 TLS_AES_256_GCM_SHA384
# -> s_client -no_middlebox: 1 ClientHello, TLSv1.3 TLS_AES_256_GCM_SHA384
# -> == selected_group secp256r1, already in key_share
# -> relay: replace 6 bytes at offset 87 of the server's first bytes: 00330002001d -> 003300020017
# -> client: 1 ClientHello, alert illegal_parameter (47) sent, bad key share (0A00006C)
# -> == selected_group secp384r1, not in supported_groups
# -> relay: replace 6 bytes at offset 87 of the server's first bytes: 00330002001d -> 003300020018
# -> client: 1 ClientHello, alert illegal_parameter (47) sent, bad key share (0A00006C)
# -> == key_share renamed 0x3333, no cookie either
# -> relay: replace 6 bytes at offset 87 of the server's first bytes: 00330002001d -> 33330002001d
# -> client: 1 ClientHello, alert illegal_parameter (47) sent, no change following hrr (0A0000D6)
# -> == cipher_suite TLS_AES_128_GCM_SHA256, the ServerHello keeps AES_256
# -> relay: replace 5 bytes at offset 76 of the server's first bytes: 130200000c -> 130100000c
# -> client: 2 ClientHello, alert illegal_parameter (47) sent, wrong cipher returned (0A000105)
# -> == legacy_version of the HelloRetryRequest TLS 1.0
# -> relay: replace 6 bytes at offset 5 of the server's first bytes: 020000540303 -> 020000540301
# -> client: 1 ClientHello, alert illegal_parameter (47) sent, bad key share (0A00006C)
# -> == no change, the session is saved
# -> relay: replace 3 bytes at offset 0 of the server's first bytes: 160303 -> 160303
# -> client: 2 ClientHello, New session
# -> == key_share renamed pre_shared_key (41), the session offered
# -> relay: replace 6 bytes at offset 87 of the server's first bytes: 00330002001d -> 002900020000
# -> client: 1 ClientHello, alert illegal_parameter (47) sent, bad extension (0A00006E)
# -> == selected_group secp384r1, client -groups P-256:X25519:P-384
# -> relay: replace 6 bytes at offset 87 of the server's first bytes: 00330002001d -> 003300020018
# -> client: 2 ClientHello, alert illegal_parameter (47) received; server: bad key share (0A00006C)
# -> == ClientHello 1 lists AES_128 first, ClientHello 2 AES_256 first
# -> relay: replace 6 bytes at offset 78 of the first record: 130213031301 -> 130113031302
# -> client: 2 ClientHello, alert illegal_parameter (47) received; server: bad cipher (0A0000BA)
# -> == one byte of the random of ClientHello 1 flipped
# -> relay: flip byte 11 of the first record: fe -> 01
# -> client: 2 ClientHello, alert bad_record_mac (20) sent, decryption failed or bad record mac (0A000119)
# -> == s_server -stateless, client -no_middlebox, cookie byte 9 (time) flipped
# -> relay: flip byte 70 of the server's first bytes: 6a -> 95
# -> client: 2 ClientHello, alert illegal_parameter (47) received; server: cookie mismatch (0A000134)
# -> == s_server -stateless, client -no_middlebox, cookie byte 39 (hash) flipped
# -> relay: flip byte 100 of the server's first bytes: b4 -> 4b
# -> client: 2 ClientHello, alert illegal_parameter (47) received; server: cookie mismatch (0A000134)
./hello hrr.pcap hrr.keys
# -> frame 4, client: ClientHello 1, 329 bytes: legacy_session_id 7285ec27..36b92af95c014824, 31 cipher suites, versions TLS 1.3, TLS 1.2, key_share secp256r1, no cookie
# -> frame 6, server: HelloRetryRequest, 88 bytes, offsets in the record:
# ->    0   5  record header              1603030058                 handshake, 88 bytes
# ->    5   1  msg_type                   02                         2, server_hello
# ->    6   3  length                     000054                     84 bytes
# ->    9   2  legacy_version             0303                       TLS 1.2
# ->   11  32  random                     cf21ad74..079e09e2c8a8339c SHA-256 of "HelloRetryRequest"
# ->   43   1  legacy_session_id_echo     20                         32 bytes
# ->   44  32                             7285ec27..36b92af95c014824 
# ->   76   2  cipher_suite               1302                       TLS_AES_256_GCM_SHA384
# ->   78   1  legacy_compression_method  00                         0
# ->   79   2  extensions length          000c                       12 bytes
# ->   81   2  extension_type             002b                       43, supported_versions
# ->   83   2  extension_data length      0002                       2 bytes
# ->   85   2  selected_version           0304                       TLS 1.3
# ->   87   2  extension_type             0033                       51, key_share
# ->   89   2  extension_data length      0002                       2 bytes
# ->   91   2  selected_group             001d                       x25519
# -> checks of the client:
# ->   selected_version offered, and TLS 1.3            yes, TLS 1.3
# ->   legacy_session_id_echo = legacy_session_id       yes
# ->   legacy_compression_method = 0                    yes
# ->   cipher_suite offered, and of that version        yes, TLS_AES_256_GCM_SHA384
# ->   only extensions allowed in a HelloRetryRequest   yes, supported_versions key_share
# ->   only extensions the client sent, or cookie       yes
# ->   selected_group in supported_groups of the client yes, x25519
# ->   no key_share was sent for selected_group         yes, sent secp256r1
# ->   the ClientHello must change                      yes, key_share
# -> frame 6, server: change_cipher_spec
# -> frame 8, client: change_cipher_spec
# -> frame 8, client: ClientHello 2, 296 bytes: legacy_session_id 7285ec27..36b92af95c014824, 31 cipher suites, versions TLS 1.3, TLS 1.2, key_share x25519, no cookie
# -> rules of RFC 8446 4.1.2 for ClientHello 2:
# ->   random as in ClientHello 1                       yes
# ->   legacy_session_id as in ClientHello 1            yes
# ->   cipher_suites as in ClientHello 1                yes
# ->   one key_share, for selected_group                yes, x25519
# -> frame 9, server: ServerHello, 122 bytes, offsets in the record:
# ->    0   5  record header              160303007a                 handshake, 122 bytes
# ->    5   1  msg_type                   02                         2, server_hello
# ->    6   3  length                     000076                     118 bytes
# ->    9   2  legacy_version             0303                       TLS 1.2
# ->   11  32  random                     4d6eb073..f707b6904d590ad9 random
# ->   43   1  legacy_session_id_echo     20                         32 bytes
# ->   44  32                             7285ec27..36b92af95c014824 
# ->   76   2  cipher_suite               1302                       TLS_AES_256_GCM_SHA384
# ->   78   1  legacy_compression_method  00                         0
# ->   79   2  extensions length          002e                       46 bytes
# ->   81   2  extension_type             002b                       43, supported_versions
# ->   83   2  extension_data length      0002                       2 bytes
# ->   85   2  selected_version           0304                       TLS 1.3
# ->   87   2  extension_type             0033                       51, key_share
# ->   89   2  extension_data length      0024                       36 bytes
# ->   91   2  group                      001d                       x25519
# ->   93   2  key_exchange length        0020                       32 bytes
# ->   95  32  key_exchange               c96d9370..c81f5db8bc215d63 public key of the server
# -> checks of the client:
# ->   selected_version offered, and TLS 1.3            yes, TLS 1.3
# ->   legacy_session_id_echo = legacy_session_id       yes
# ->   legacy_compression_method = 0                    yes
# ->   cipher_suite offered, and of that version        yes, TLS_AES_256_GCM_SHA384
# ->   only extensions allowed in a ServerHello         yes, supported_versions key_share
# ->   only extensions the client sent, or cookie       yes
# ->   key_share group = group of a share sent          yes, x25519
# ->   cipher_suite = cipher_suite of the HRR           yes, TLS_AES_256_GCM_SHA384
# ->   key_share group = selected_group of the HRR      yes, x25519
# ->   last 8 bytes of random                           f707b6904d590ad9
# -> frame 9, server: EncryptedExtensions, 6 bytes, offsets in the message:
# ->    0   1  msg_type                   08                         8, EncryptedExtensions
# ->    1   3  length                     000002                     2 bytes
# ->    4   2  extensions length          0000                       0 bytes
# -> frame 9, server: Certificate, 1028 bytes
# -> frame 9, server: CertificateVerify, 78 bytes
# -> frame 9, server: Finished, 52 bytes, verify_data a1b6d298..e3636670f7e4705e
# ->   HMAC over message_hash HelloRetryRequest ClientHello ServerHello EncryptedExtensions Certificate CertificateVerify: a1b6d298..e3636670f7e4705e, same
# ->   HMAC over ClientHello HelloRetryRequest ClientHello ServerHello EncryptedExtensions Certificate CertificateVerify: c033c4f8..bfca2ed2c0e887de, DIFFERENT
# -> frame 11, server: NewSessionTicket, 233 bytes
# -> frame 12, server: NewSessionTicket, 233 bytes
```

</details>

HRR của lab dài 88 byte, trong record 93 byte (5 + 88). Nó có cùng `legacy_session_id_echo` và `cipher_suite` với ServerHello đi sau. Nó có hai extension: supported_versions (TLS 1.3) và key_share chỉ chứa `00 1d`, tức x25519. Client kiểm HRR như ServerHello, thêm hai điều kiện của RFC 8446 [mục 4.2.8](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.8): `selected_group` phải nằm trong supported_groups của client, và client chưa gửi key share cho nhóm đó.

### 4.2. ClientHello thứ hai

RFC 8446 [mục 4.1.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.2) bắt ClientHello thứ hai giống hệt cái đầu, trừ các thay đổi sau:

- Thay danh sách key share bằng đúng một key share cho `selected_group`, nếu HRR có key_share.
- Thêm extension cookie, chép nguyên văn từ HRR, nếu HRR có cookie.
- Bỏ early_data: sau HRR không được gửi dữ liệu 0-RTT.
- Tính lại tuổi ticket (`obfuscated_ticket_age`, đổi vì ClientHello 2 gửi muộn hơn, [resumption.md](../../resumption/resumption.md) mục 3) và binder của pre_shared_key. Client được bỏ các PSK có hàm băm khác hàm băm của cipher suite trong HRR.
- Thêm, bỏ hay đổi độ dài padding.

Các dòng `rules of RFC 8446 4.1.2 for ClientHello 2` trong output ở mục 4.1 là `hello` kiểm các quy tắc trên. ClientHello 2 giữ nguyên random, session ID và 31 cipher suite. Nó dài 296 byte, ngắn hơn ClientHello 1 (329 byte) đúng 33 byte: khóa P-256 dạng không nén dài 65 byte (`04` rồi hai tọa độ 32 byte, RFC 8446 [mục 4.2.8.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.8.2)) được thay bằng khóa X25519 32 byte.

OpenSSL ở server không so random của ClientHello 2 với ClientHello 1: nó chỉ chép random của ClientHello mới nhất ([statem_srvr.c#L1620-L1621](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1620-L1621)). Nó kiểm hai điều khác. Key share của ClientHello 2 phải là key share duy nhất, cho đúng nhóm HRR đã đòi ([extensions_srvr.c#L633-L642](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L633-L642)). Cipher suite chọn lại phải trùng cipher suite của HRR ([statem_srvr.c#L1745-L1754](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1745-L1754)). Ba ca của phần tư trong lab ở mục 4.1 cho thấy ba điều này (mục 4.5).

### 4.3. Transcript sau HelloRetryRequest

Sau HRR, ClientHello 1 không vào transcript nguyên văn. Hai bên thay nó bằng một thông điệp handshake tự dựng (synthetic handshake message) loại `message_hash` (254), thân là Hash(ClientHello 1) (RFC 8446 [mục 4.4.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.1)):

$$
\mathrm{TranscriptHash} = \mathrm{Hash}(\texttt{fe 00 00} \,\|\, \mathrm{Hash.length} \,\|\, \mathrm{Hash}(\mathrm{CH_1}) \,\|\, \mathrm{HRR} \,\|\, \mathrm{CH_2} \,\|\, \ldots)
$$

Trong công thức, `fe 00 00` và Hash.length là header handshake của `message_hash`: loại 254, rồi độ dài 3 byte của thân. Hash.length là độ dài của hash, 48 byte với SHA-384 của lab, nên độ dài là `00 00 30`. CH_1 và CH_2 là hai ClientHello, còn "…" là các thông điệp sau ClientHello 2.

OpenSSL làm đúng việc đó ở `create_synthetic_message_hash` ([statem_lib.c#L2184-L2219](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L2184-L2219)), gọi khi gửi HRR ở server và khi nhận HRR ở client. Hai dòng `HMAC over` ngay dưới dòng Finished trong output ở mục 4.1 kiểm quy tắc này. HMAC tính trên `message_hash`, HRR, ClientHello 2, ServerHello, EncryptedExtensions, Certificate và CertificateVerify trùng với `verify_data` của server. Tính trên ClientHello 1 nguyên văn thì ra giá trị khác. Cách tính transcript chung ở [message.md](../message.md) mục 4, cách tính Finished ở [authentication.md](../authentication/authentication.md) mục 4.

Nhờ quy tắc này, server không phải lưu cả ClientHello 1. Server chỉ cần nhớ hash của nó, và có thể gửi hash đó cho client lưu trong cookie (mục 4.4).

### 4.4. HelloRetryRequest không trạng thái

Server xử lý ClientHello bằng `SSL_stateless` thì không giữ gì giữa hai ClientHello. Mọi ClientHello chưa có cookie hợp lệ đi qua hàm này đều nhận HRR có cookie, kể cả khi key share của client dùng được ([extensions.c#L1341-L1356](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1341-L1356)). Mỗi kết nối như vậy tốn thêm một RTT. Đổi lại, server không tốn bộ nhớ cho client chưa chứng minh nhận được gói ở địa chỉ của nó. `s_server -stateless` chỉ gọi `SSL_stateless` tới handshake không trạng thái thành công đầu tiên, rồi đặt biến `stateless` về 0 ([s_server.c#L113](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L113), [L2836-L2838](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L2836-L2838)). Phần ba của lab ở mục 4.1 cho thấy điều này: kết nối `-no_middlebox` gửi 2 ClientHello, còn hai kết nối sau nó chỉ gửi 1, kể cả kết nối của `s_client` mặc định.

RFC 8446 [mục 4.2.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.2) nói việc bắt client chứng minh địa chỉ có ích chủ yếu cho giao thức không có kết nối, như DTLS. Lý do nằm ở UDP: gói mang địa chỉ nguồn giả vẫn tới được server, và câu trả lời lớn của server có thể bị dùng để làm ngập nạn nhân ([RFC 6347 mục 4.2.1](https://www.rfc-editor.org/rfc/rfc6347#section-4.2.1)).

Output dưới đây là `hello` đọc `stateless.pcap` và `stateless.keys`, của kết nối `-no_middlebox` trong lab ở mục 4.1:

<details>
<summary>Output</summary>

```bash
./hello stateless.pcap stateless.keys
# -> frame 5, client: ClientHello 1, 280 bytes: legacy_session_id empty, 31 cipher suites, versions TLS 1.3, TLS 1.2, key_share x25519, no cookie
# -> frame 7, server: HelloRetryRequest, 172 bytes, offsets in the record:
# ->    0   5  record header              16030300ac                 handshake, 172 bytes
# ->    5   1  msg_type                   02                         2, server_hello
# ->    6   3  length                     0000a8                     168 bytes
# ->    9   2  legacy_version             0303                       TLS 1.2
# ->   11  32  random                     cf21ad74..079e09e2c8a8339c SHA-256 of "HelloRetryRequest"
# ->   43   1  legacy_session_id_echo     00                         0 bytes
# ->   44   2  cipher_suite               1302                       TLS_AES_256_GCM_SHA384
# ->   46   1  legacy_compression_method  00                         0
# ->   47   2  extensions length          0080                       128 bytes
# ->   49   2  extension_type             002b                       43, supported_versions
# ->   51   2  extension_data length      0002                       2 bytes
# ->   53   2  selected_version           0304                       TLS 1.3
# ->   55   2  extension_type             002c                       44, cookie
# ->   57   2  extension_data length      0076                       118 bytes
# ->   59   2  cookie length              0074                       116 bytes
# ->   61 116  cookie                     00000304..0cf46daa6629a564 opaque to the client
# -> checks of the client:
# ->   selected_version offered, and TLS 1.3            yes, TLS 1.3
# ->   legacy_session_id_echo = legacy_session_id       yes
# ->   legacy_compression_method = 0                    yes
# ->   cipher_suite offered, and of that version        yes, TLS_AES_256_GCM_SHA384
# ->   only extensions allowed in a HelloRetryRequest   yes, supported_versions cookie
# ->   only extensions the client sent, or cookie       yes
# ->   the ClientHello must change                      yes, cookie
# -> the cookie as OpenSSL 3.0.2 builds it, offsets in the cookie:
# ->    0   2  format                     0000                       0
# ->    2   2  version                    0304                       TLS 1.3
# ->    4   2  group                      001d                       x25519
# ->    6   2  cipher_suite               1302                       TLS_AES_256_GCM_SHA384
# ->    8   1  key_share in the HRR       00                         no
# ->    9   4  time                       6af570e1                   1794470113, accepted for 600 s
# ->   13   2  hash length                0030                       48 bytes
# ->   15  48  Hash(ClientHello 1)        abaaa7fe..f990f3eedeb085fd same as the hash of ClientHello 1
# ->   63   1  app cookie length          14                         20 bytes
# ->   64  20  app cookie                 fc618fc3..858b7b93dd7598d2 HMAC-SHA1 of the client's port and address
# ->   84  32  HMAC                       1ac0ef7e..0cf46daa6629a564 HMAC-SHA256 of the bytes before it
# -> frame 7, server: change_cipher_spec
# -> frame 9, client: ClientHello 2, 402 bytes: legacy_session_id empty, 31 cipher suites, versions TLS 1.3, TLS 1.2, key_share x25519, cookie 00000304..0cf46daa6629a564, 116 bytes
# -> rules of RFC 8446 4.1.2 for ClientHello 2:
# ->   random as in ClientHello 1                       yes
# ->   legacy_session_id as in ClientHello 1            yes
# ->   cipher_suites as in ClientHello 1                yes
# ->   key_share as in ClientHello 1                    yes, x25519
# ->   cookie copied from the HelloRetryRequest         yes
# -> frame 10, server: ServerHello, 90 bytes, offsets in the record:
# ->    0   5  record header              160303005a                 handshake, 90 bytes
# ->    5   1  msg_type                   02                         2, server_hello
# ->    6   3  length                     000056                     86 bytes
# ->    9   2  legacy_version             0303                       TLS 1.2
# ->   11  32  random                     64b42bb5..b847c4ef726c3887 random
# ->   43   1  legacy_session_id_echo     00                         0 bytes
# ->   44   2  cipher_suite               1302                       TLS_AES_256_GCM_SHA384
# ->   46   1  legacy_compression_method  00                         0
# ->   47   2  extensions length          002e                       46 bytes
# ->   49   2  extension_type             002b                       43, supported_versions
# ->   51   2  extension_data length      0002                       2 bytes
# ->   53   2  selected_version           0304                       TLS 1.3
# ->   55   2  extension_type             0033                       51, key_share
# ->   57   2  extension_data length      0024                       36 bytes
# ->   59   2  group                      001d                       x25519
# ->   61   2  key_exchange length        0020                       32 bytes
# ->   63  32  key_exchange               9c42e573..b6576b7ceb82f13b public key of the server
# -> checks of the client:
# ->   selected_version offered, and TLS 1.3            yes, TLS 1.3
# ->   legacy_session_id_echo = legacy_session_id       yes
# ->   legacy_compression_method = 0                    yes
# ->   cipher_suite offered, and of that version        yes, TLS_AES_256_GCM_SHA384
# ->   only extensions allowed in a ServerHello         yes, supported_versions key_share
# ->   only extensions the client sent, or cookie       yes
# ->   key_share group = group of a share sent          yes, x25519
# ->   cipher_suite = cipher_suite of the HRR           yes, TLS_AES_256_GCM_SHA384
# ->   last 8 bytes of random                           b847c4ef726c3887
# -> frame 10, server: EncryptedExtensions, 6 bytes, offsets in the message:
# ->    0   1  msg_type                   08                         8, EncryptedExtensions
# ->    1   3  length                     000002                     2 bytes
# ->    4   2  extensions length          0000                       0 bytes
# -> frame 10, server: Certificate, 1028 bytes
# -> frame 10, server: CertificateVerify, 80 bytes
# -> frame 10, server: Finished, 52 bytes, verify_data b3ca8d96..491373ed2cda16f8
# ->   HMAC over message_hash HelloRetryRequest ClientHello ServerHello EncryptedExtensions Certificate CertificateVerify: b3ca8d96..491373ed2cda16f8, same
# ->   HMAC over ClientHello HelloRetryRequest ClientHello ServerHello EncryptedExtensions Certificate CertificateVerify: fcefbf1c..496f5d91e6d9022f, DIFFERENT
# -> frame 12, server: NewSessionTicket, 233 bytes
# -> frame 13, server: NewSessionTicket, 233 bytes
```

</details>

HRR không trạng thái chỉ có supported_versions và cookie: key share x25519 của client dùng được, nên HRR không đòi nhóm khác. ClientHello 2 dài 402 byte, hơn ClientHello 1 (280 byte) đúng 122 byte: chỉ thêm extension cookie, gồm 2 byte loại, 2 byte độ dài extension, 2 byte độ dài cookie và 116 byte cookie. Thư viện OpenSSL dựng cookie này. Bên trong nó có một app cookie, phần ứng dụng tự sinh qua callback `SSL_CTX_set_stateless_cookie_generate_cb`. `s_server` dùng HMAC-SHA1 của port và địa chỉ client làm app cookie, để cookie chỉ dùng được từ đúng địa chỉ đã nhận HRR. Hình dưới vẽ HRR này và bên trong cookie của nó:

<p align="center">
  <img src="images/hrr_cookie.svg" alt="Record HelloRetryRequest 177 byte, thông điệp 172 byte, ở frame 7 của stateless.pcap. Hàng một: header record 16, 03 03, 00 ac; header handshake 02 và 00 00 a8; legacy_version 03 03; random cf21ad74 tới 079e09e2c8a8339c là SHA-256 của HelloRetryRequest. Hàng hai: session id rỗng 00 ở offset 43; cipher suite 13 02 ở 44; nén 00 ở 46; độ dài extensions 00 80 là 128 byte ở 47; supported_versions 00 2b, 00 02, 03 04 ở 49 tới 53; cookie 00 2c, 00 76, độ dài cookie 00 74 là 116 byte ở 55 tới 59. Một mũi tên nét đứt chỉ xuống bên trong cookie, offset tính trong cookie: định dạng 00 00, phiên bản 03 04, nhóm 00 1d là x25519, cipher suite 13 02, cờ 00 nghĩa là HRR không có key_share, thời điểm 4 byte, độ dài hash 00 30 là 48; rồi SHA-384 của ClientHello 1 48 byte ở offset 15, độ dài app cookie 14 là 20, app cookie HMAC-SHA1 20 byte ở 64, và HMAC-SHA256 32 byte của 84 byte trước nó, ở 84">
</p>

<div align="center">

| Offset trong cookie | Độ dài | Trường | Vì sao server cần |
|---:|---:|:---|:---|
| 0 | 2 | Định dạng, 0 | Nhận ra cookie của chính nó |
| 2 | 2 | Phiên bản, `03 04` | Phiên bản đã chọn ở HRR |
| 4 | 2 | Nhóm | Nhóm đã chọn ở HRR |
| 6 | 2 | Cipher suite | Suite đã chọn ở HRR |
| 8 | 1 | HRR có key_share hay không | Dựng lại đúng byte của HRR cho transcript |
| 9 | 4 | Thời điểm, giây từ năm 1970 | Tuổi của cookie: dùng trong 600 giây, quá hạn thì cookie bị bỏ qua ([L802-L807](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L802-L807)) |
| 13 | 2 + 48 | Hash của ClientHello 1 | Thân của `message_hash` trong transcript |
| 63 | 1 + 20 | App cookie, HMAC-SHA1 của port và địa chỉ client | Gắn cookie với địa chỉ client |
| 84 | 32 | HMAC-SHA256 của 84 byte trước | Phát hiện cookie bị sửa |

</div>

- **Cookie là trạng thái của server, được bảo vệ bằng HMAC.** Khóa HMAC là một khóa ngẫu nhiên OpenSSL sinh khi tạo `SSL_CTX` (`cookie_hmac_key`, [ssl_lib.c#L3318-L3319](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c#L3318-L3319)), không phải khóa của chứng chỉ. OpenSSL xây cookie ở `tls_construct_stoc_cookie` ([extensions_srvr.c#L1709-L1790](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1709-L1790)) và đọc nó ở `tls_parse_ctos_cookie` ([L680-L880](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L680-L880)).
- **Server kiểm HMAC trước mọi trường khác của cookie.** Phần cuối của lab ở mục 4.1 đảo byte đầu của thời điểm, offset 9 trong cookie, rồi một byte của hash, offset 39. Cookie bắt đầu ở offset 61 của record, nên relay đảo byte 70 và 100. Cả hai lần server đều trả `illegal_parameter` với lý do `cookie mismatch` ([extensions_srvr.c#L743-L746](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L743-L746)). Kẻ ở giữa không có khóa HMAC nên không sửa được trường nào của cookie. Ca thời điểm cho thấy HMAC được kiểm trước tuổi của cookie. Comment trong source ghi rằng các bước kiểm sau HMAC lẽ ra không bao giờ hỏng, vì HMAC đã khớp ([L756-L759](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L756-L759)).
- **Client không đọc nội dung cookie.** Cookie là chuỗi byte opaque với client, chỉ được chép nguyên văn sang ClientHello 2. Dòng ClientHello 2 của output in cookie ở dạng rút gọn, trùng với dòng cookie của HRR, và dòng `cookie copied from the HelloRetryRequest` là `yes`.
- **Hash trong cookie đúng là hash của ClientHello 1.** Chương trình tự tính SHA-384 của ClientHello 1 trong capture và so với 48 byte ở offset 15: `same as the hash of ClientHello 1`.
- **Server dựng lại HRR và transcript chỉ từ cookie và ClientHello 2** ([extensions_srvr.c#L817-L875](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L817-L875)). Chương trình tính HMAC trên byte HRR thật bắt được trên dây, còn server tính Finished trên bản HRR nó dựng lại. Dòng `HMAC over message_hash ...` của Finished trong output là `same`, nên bản dựng lại trùng byte trên dây.
- **App cookie của `s_server`** dùng một khóa HMAC ngẫu nhiên 16 byte ([apps/lib/s_cb.c#L27](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/lib/s_cb.c#L27), [L757-L763](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/lib/s_cb.c#L757-L763), [L793-L795](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/lib/s_cb.c#L793-L795)).

> `s_client` và curl, chạy với tùy chọn mặc định, không kết nối được tới `s_server -stateless` của OpenSSL 3.0.2 trước handshake không trạng thái thành công đầu tiên của server. Server không trạng thái xử lý mỗi ClientHello bằng `SSL_stateless`. Hàm này trả 0 khi vừa gửi HRR, và -1 khi lỗi ([ssl_lib.c#L5814-L5820](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c#L5814-L5820)). Ở chế độ tương thích middlebox, client gửi một record change_cipher_spec giữa hai ClientHello. Khi đang chạy trong `SSL_stateless`, thư viện cố ý trả lỗi cho record này, vì nó chỉ báo thành công khi gặp ClientHello 2 có cookie ([statem_lib.c#L1189-L1199](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1189-L1199)). `SSL_stateless` vì vậy trả -1, và [SSL_stateless(3)](https://www.openssl.org/docs/man3.0/man3/SSL_stateless.html) cho phép ứng dụng gọi lại hàm. `s_server` chỉ gọi lại khi nhận 0 ([s_server.c#L2879-L2882](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L2879-L2882)), nên ghi `ERROR` và đóng TCP không kèm alert. Lab ở mục 4.1 cho thấy đúng vậy: `s_client` và curl đều báo `unexpected eof while reading`, log server có hai dòng `ERROR`, còn `-no_middlebox` thì kết nối được. Sau kết nối đó, `s_client` mặc định cũng kết nối được, vì server không còn gọi `SSL_stateless`. RFC 8446 [mục 4.2.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.2) bắt server không trạng thái bỏ qua record này.

### 4.5. Ca lỗi quanh HelloRetryRequest

Phần tư và phần cuối của lab ở mục 4.1 sửa HRR, hay ClientHello 1, trên đường đi. Ca nối lại phiên dùng phiên do ca ngay trước nó lưu lại:

<div align="center">

| Relay sửa | Số ClientHello client gửi | Alert | Quy tắc |
|:---|---:|:---|:---|
| `selected_group` của HRR thành secp256r1, nhóm client đã gửi key share | 1 | Client gửi `illegal_parameter` (47), bad key share | RFC [mục 4.2.8](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.8), [extensions_clnt.c#L1763-L1770](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L1763-L1770) |
| `selected_group` của HRR thành secp384r1, không có trong supported_groups | 1 | Client gửi `illegal_parameter` (47), bad key share | RFC [mục 4.2.8](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.8), [extensions_clnt.c#L1772-L1784](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L1772-L1784) |
| key_share của HRR đổi loại thành `33 33`, HRR không còn đòi thay đổi nào | 1 | Client gửi `illegal_parameter` (47), no change following hrr | RFC [mục 4.1.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.4), [statem_clnt.c#L1729-L1737](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1729-L1737) |
| `cipher_suite` của HRR thành AES_128, ServerHello vẫn chọn AES_256 | 2 | Client gửi `illegal_parameter` (47), wrong cipher returned | RFC [mục 4.1.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.4), [statem_clnt.c#L1332-L1338](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1332-L1338) |
| `legacy_version` của HRR thành TLS 1.0 | 1 | Client gửi `illegal_parameter` (47), bad key share | [statem_clnt.c#L1394-L1398](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1394-L1398) |
| key_share của HRR đổi loại thành pre_shared_key (41), client nối lại phiên | 1 | Client gửi `illegal_parameter` (47), bad extension | RFC [mục 4.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2), [extensions.c#L585-L596](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L585-L596) |
| `selected_group` của HRR thành secp384r1, client `-groups P-256:X25519:P-384` | 2 | Server gửi `illegal_parameter` (47), bad key share | [extensions_srvr.c#L633-L642](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L633-L642) |
| Thứ tự cipher suite của ClientHello 1 thành AES_128 trước, nên HRR chọn AES_128 | 2 | Server gửi `illegal_parameter` (47), bad cipher | [statem_srvr.c#L1745-L1754](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1745-L1754) |
| Một byte của random trong ClientHello 1 | 2 | Client gửi `bad_record_mac` (20), ở record mã hóa đầu tiên | Không kiểm, transcript lệch |
| Server không trạng thái mới: byte đầu của thời điểm trong cookie, offset 70 của record, 9 của cookie | 2 | Server gửi `illegal_parameter` (47), cookie mismatch | [extensions_srvr.c#L743-L746](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L743-L746) |
| Như trên, một byte của hash trong cookie, offset 100 của record, 39 của cookie | 2 | Như trên | Như trên |

</div>

- **Năm ca có 1 ClientHello bị bắt ngay ở HRR**, trước khi client gửi gì thêm. Ba ca đầu hỏng ở bước kiểm key_share, hay ở bước kiểm HRR có đòi thay đổi gì không. Ca `legacy_version` và ca pre_shared_key được giải thích ở các bullet dưới.
- **Ca đổi `cipher_suite` của HRR chỉ bị bắt ở ServerHello.** HRR với AES_128 hợp lệ, vì client có gửi AES_128. Client nhớ suite đó, gửi ClientHello 2, rồi thấy ServerHello chọn AES_256.
- **Client OpenSSL không nhận ra HRR khi `legacy_version` khác `03 03`.** Client OpenSSL 3.0.2 chỉ coi thông điệp là HRR khi `legacy_version` là `03 03` và random là hằng số trên. Đổi thành TLS 1.0 thì client đọc HRR như một ServerHello. key_share 2 byte của nó bị coi là key share của server, với nhóm x25519 không khớp nhóm P-256 client đã gửi. Client làm đúng [RFC 8446 mục 4.1.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.4) thì nhận ra HRR nhờ random, rồi từ chối vì `legacy_version`.
- **pre_shared_key không được có trong HRR**, kể cả khi client có gửi PSK. HRR chỉ được mang supported_versions, key_share và cookie, nên OpenSSL từ chối ngay lúc gom extension.
- **Server kiểm key share của ClientHello 2.** Relay đổi `selected_group` của HRR thành secp384r1, nhóm client có trong supported_groups nhưng chưa gửi key share. Client chấp nhận HRR và gửi ClientHello 2 với key share secp384r1. Server đã đòi x25519, nên trả `illegal_parameter` với lý do `bad key share`.
- **Server cũng nhớ suite của HRR.** Ở ca đổi thứ tự cipher suite, relay sửa ClientHello 1, không sửa HRR. Server chọn AES_128 cho HRR. ClientHello 2 nguyên vẹn đặt AES_256 lên đầu, nên server chọn khác lần đầu và tự hủy handshake với lý do `bad cipher`.
- **Server không so random của ClientHello 2 với ClientHello 1.** Ở ca đảo một byte random của ClientHello 1, server vẫn trả ServerHello. Chỉ transcript bắt được: ClientHello 1 vào transcript qua `message_hash`, nên hai bên tính ra khóa handshake khác nhau.
- **RFC 8446 [mục 4.1.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.4) còn bắt client hủy với `unexpected_message` (10) khi nhận HRR thứ hai.** OpenSSL 3.0.2 không có bước kiểm này: nó đặt `hello_retry_request` thành `SSL_HRR_PENDING` mà không xem trước đó đã có HRR chưa ([statem_clnt.c#L1394-L1398](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1394-L1398)). Bước kiểm có từ bản 3.0.3 ([statem_clnt.c#L1398-L1401](https://github.com/openssl/openssl/blob/openssl-3.0.3/ssl/statem/statem_clnt.c#L1398-L1401)).

HRR tốn thêm một RTT: client phải nhận HRR rồi mới gửi được ClientHello 2 ([handshake.md](../../handshake/handshake.md) mục 4).

## 5. Chống hạ cấp

### 5.1. Quy tắc

RFC 8446 [mục 4.1.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.3) dành 8 byte cuối của `random` server làm dấu hiệu hạ cấp:

<div align="center">

| Phiên bản thương lượng | Server hỗ trợ | 8 byte cuối của random |
|:---|:---|:---|
| TLS 1.2 | TLS 1.3 | `44 4F 57 4E 47 52 44 01`, "DOWNGRD" và 1 |
| TLS 1.1 trở xuống | TLS 1.3 (bắt buộc đặt) hay TLS 1.2 (nên đặt) | `44 4F 57 4E 47 52 44 00`, "DOWNGRD" và 0 |
| TLS 1.3 | | Ngẫu nhiên |

</div>

- **Server** đặt dấu hiệu khi chọn một phiên bản thấp hơn phiên bản cao nhất nó bật. OpenSSL quyết ở `check_for_downgrade` ([statem_lib.c#L1717-L1735](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1717-L1735)): `01` khi chọn TLS 1.2 mà có bật TLS 1.3, `00` khi chọn thấp hơn TLS 1.2 mà có bật TLS 1.2. Nó ghi 8 byte vào random ở `ssl_fill_hello_random` ([s3_lib.c#L4572-L4577](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L4572-L4577)). Server tắt TLS 1.3 thì không đặt `01` khi chọn TLS 1.2 (lần 3 ở mục 5.4).
- **Client**: RFC bắt client TLS 1.3 kiểm dấu hiệu khi ServerHello chọn TLS 1.2 trở xuống. Theo RFC, client so 8 byte cuối của random với cả hai giá trị, và trả `illegal_parameter` nếu khớp. OpenSSL 3.0.2 chỉ so giá trị ứng với phiên bản được chọn: `01` khi TLS 1.2, `00` khi thấp hơn ([statem_lib.c#L1961-L1985](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1961-L1985)). Nó cũng chỉ so khi phiên bản cao nhất client bật lớn hơn phiên bản được chọn. Vì vậy client chỉ bật tới TLS 1.2 nhận `01` mà không báo lỗi (lần 2), và client chỉ bật tới TLS 1.1 nhận `00` cũng không báo lỗi (lần 7).

`hello` kiểm dấu hiệu theo RFC: nó so 8 byte cuối với cả hai giá trị. Lần 5 ở mục 5.4 cho thấy chỗ khác nhau: `hello` báo `NO` cho ServerHello TLS 1.2 kết thúc bằng `DOWNGRD 00`, còn OpenSSL cho qua bước này.

### 5.2. Cơ chế bảo vệ dấu hiệu

Kẻ ở giữa sửa ClientHello hay ServerHello thì bị bắt theo một trong hai cách, tùy phiên bản server chọn:

- **Phiên bản bị ép xuống TLS 1.2**: ServerKeyExchange chứa chữ ký của server trên `client_random`, `server_random` và tham số ECDHE ([RFC 8422 mục 5.4](https://www.rfc-editor.org/rfc/rfc8422#section-5.4)). [message.md](../message.md) mục 8 tự kiểm chữ ký này từ hex mà `s_client -msg` in ra, và chữ ký hỏng khi byte cuối của random server bị đổi. Kẻ ở giữa sửa 8 byte cuối thì client trả `decrypt_error` ([statem_clnt.c#L2297-L2300](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L2297-L2300)). Finished của TLS 1.2 cũng phủ cả hai random, nhưng không đủ. Kẻ tấn công ép hạ cấp chính là để tới một thuật toán yếu mà nó phá được. Ví dụ, tấn công Logjam ép kết nối DHE xuống nhóm Diffie-Hellman export 512 bit, rồi tính logarit rời rạc ngay trong lúc handshake chạy ([Adrian và cộng sự, 2015, mục 3.2](https://weakdh.org/imperfect-forward-secrecy-ccs15.pdf)). Phá được trao đổi khóa thì nó tính được master secret và tự tính lại Finished của cả hai bên. Chữ ký dùng khóa riêng của chứng chỉ, nên phá trao đổi khóa cũng không giả được chữ ký. Bảo vệ này chỉ có khi trao đổi khóa là ECDHE hay DHE: suite RSA tĩnh không có ServerKeyExchange (RFC 8446 [mục 4.1.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.3)).
- **Server vẫn chọn TLS 1.3**: không có dấu hiệu nào để xóa. ServerHello nằm trong transcript. CertificateVerify ký transcript đó, và Finished xác thực nó. Sửa bất kỳ byte nào của ServerHello cũng làm hỏng handshake, như ca `legacy_version` ở mục 2.3.

Trước khi có dấu hiệu hạ cấp, nhiều client tự kết nối lại với phiên bản thấp hơn khi handshake hỏng, để qua được server từ chối phiên bản mới ([client-hello.md](../client-hello/client-hello.md) mục 3.1). Kẻ ở giữa chỉ cần làm hỏng các lần đầu là ép được hạ cấp ([RFC 7507 mục 1](https://www.rfc-editor.org/rfc/rfc7507#section-1)). TLS_FALLBACK_SCSV, mã `56 00` ([mục 2](https://www.rfc-editor.org/rfc/rfc7507#section-2)), là một cipher suite giả mà client đặt vào ClientHello khi tự thử lại với phiên bản thấp hơn ([mục 4](https://www.rfc-editor.org/rfc/rfc7507#section-4)). Server hỗ trợ phiên bản cao hơn phiên bản trong ClientHello đó thì từ chối bằng alert `inappropriate_fallback` (86) ([mục 3](https://www.rfc-editor.org/rfc/rfc7507#section-3)).

### 5.3. Relay mitm

Các lab của note này và [authentication.md](../authentication/authentication.md) dùng chung relay dưới đây. Nó chạy ở router, nơi iptables chuyển mọi kết nối của laptop tới port 443 sang port 8443 của relay. Relay mở kết nối riêng tới server thật, rồi chuyển byte qua lại hai chiều. Nó sửa được record đầu tiên client gửi và những byte đầu tiên server trả, ít nhất cả record đầu tiên. `replace` và `replace-reply` đổi một chuỗi byte trong record đầu tiên lấy chuỗi khác cùng độ dài. `flip` và `flip-reply` đảo một byte ở một offset bất kỳ trong các byte relay đã đọc. Relay không có khóa nào, và không phá được trao đổi khóa. Byte nó sửa trong thông điệp handshake vì vậy đều bị phát hiện, chậm nhất ở Finished. Trong các ca của note, chỉ byte thấp của phiên bản trong header record ServerHello là sửa được mà không bị phát hiện (mục 2.3). Với TLS 1.3, relay không đọc được gì sau ServerHello.

<details>
<summary>Code</summary>

```cpp
// An attacker on the path who can change bytes but holds no key. It runs on
// the router, where iptables redirects the laptop's connections to port 443
// to it, and opens its own connection to the real server. It edits the first
// record the client sends and, with the -reply edits, the first bytes the
// server sends back, at least its whole first record: replace one byte string
// of the first record by another of the same length, or flip one byte at an
// offset. Several edits can be given.
// Everything else is relayed unchanged in both directions. It prints what
// it changed.
//   g++ -std=c++17 -O2 -Wall -Wextra mitm.cpp -o mitm
//   ./mitm 198.51.100.10 replace 002b00050403040303 002b00050403030303
//   ./mitm 198.51.100.10 flip 11
//   ./mitm 198.51.100.10 flip-reply 44
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;

struct edit {
    bool reply = false;                                // in the server's first bytes
    bool flip = false;
    size_t at = 0;
    std::string find, with;                            // hex, same length
};

static bytes from_hex(const std::string& hex) {
    bytes out;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) out.push_back(std::stoi(hex.substr(i, 2), nullptr, 16));
    return out;
}

static bytes read_record(int fd) {                     // read until one whole record has arrived
    bytes got;
    unsigned char buf[16384];
    while (got.size() < 5 || got.size() < 5u + (got[3] << 8 | got[4])) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n <= 0) break;
        got.insert(got.end(), buf, buf + n);
    }
    return got;
}

static void change(bytes& data, const edit& e, const char* which) {   // replace in the first record, flip anywhere
    if (data.size() < 5) return;
    size_t end = std::min<size_t>(data.size(), 5 + (data[3] << 8 | data[4]));
    if (e.flip) {
        printf("flip byte %zu of %s: %02x -> %02x\n", e.at, which, data[e.at], data[e.at] ^ 0xff);
        data[e.at] ^= 0xff;
        return;
    }
    bytes find = from_hex(e.find), with = from_hex(e.with);
    for (size_t at = 0; at + find.size() <= end; at++)
        if (std::equal(find.begin(), find.end(), data.begin() + at)) {
            std::copy(with.begin(), with.end(), data.begin() + at);
            printf("replace %zu bytes at offset %zu of %s: %s -> %s\n", find.size(), at, which, e.find.c_str(),
                   e.with.c_str());
            return;
        }
    printf("pattern %s not found, nothing changed\n", e.find.c_str());
}

int main(int argc, char** argv) {
    std::vector<edit> edits;                           // flip N | replace HEX HEX, each also as ...-reply
    bool reply = false;
    for (int i = 2; i < argc;) {
        edit e;
        std::string mode = argv[i];
        e.reply = mode == "flip-reply" || mode == "replace-reply";
        e.flip = mode == "flip" || mode == "flip-reply";
        if (i + (e.flip ? 1 : 2) >= argc) return 1;
        if (e.flip) {
            e.at = std::stoul(argv[i + 1]);
            i += 2;
        } else {
            e.find = argv[i + 1];
            e.with = argv[i + 2];
            i += 3;
        }
        reply |= e.reply;
        edits.push_back(e);
    }
    if (edits.empty()) return 1;
    int listener = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(8443);
    bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    listen(listener, 16);
    sockaddr_in server{};
    server.sin_family = AF_INET;
    server.sin_port = htons(443);
    inet_pton(AF_INET, argv[1], &server.sin_addr);
    for (;;) {
        int client = accept(listener, nullptr, nullptr);
        int up = socket(AF_INET, SOCK_STREAM, 0);
        if (connect(up, reinterpret_cast<sockaddr*>(&server), sizeof server) != 0) return 1;
        bytes first = read_record(client);             // the whole first record, before changing it
        for (const edit& e : edits)
            if (!e.reply) change(first, e, "the first record");
        fflush(stdout);
        send(up, first.data(), first.size(), 0);
        if (reply) {                                   // the same for the server's first bytes
            bytes back = read_record(up);
            for (const edit& e : edits)
                if (e.reply) change(back, e, "the server's first bytes");
            fflush(stdout);
            send(client, back.data(), back.size(), 0);
        }
        unsigned char buf[16384];
        pollfd fds[2] = {{client, POLLIN, 0}, {up, POLLIN, 0}};
        for (bool open = true; open && poll(fds, 2, -1) > 0;) {
            for (int i = 0; i < 2; i++) {
                if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
                ssize_t n = read(fds[i].fd, buf, sizeof buf);
                if (n <= 0) open = false;
                else send(fds[1 - i].fd, buf, n, 0);
            }
        }
        close(client);
        close(up);
    }
}
```

</details>

### 5.4. Lab hạ cấp

Lab dưới đây tải trang bảy lần bằng curl. Lần 1: relay đổi supported_versions của ClientHello từ `04 03 04 03 03` (byte độ dài `04`, rồi `03 04` là TLS 1.3 và `03 03` là TLS 1.2) thành `04 03 03 03 03` (TLS 1.2 hai lần). Lần 2: curl chỉ bật tới TLS 1.2. Lần 3: server tắt TLS 1.3. Lần 4: relay làm như lần 1, rồi ghi đè 8 byte cuối của random server bằng 0. Lần 5: như lần 4, nhưng chỉ đổi byte cuối từ `01` thành `00`. Lần 6 và 7 chạy ở security level 0: từ OpenSSL 3.0, chữ ký dùng SHA-1 và MD5 bị cấm ở level mặc định 1, nên TLS 1.0 và 1.1 chỉ chạy ở level 0 ([migration_guide(7)](https://www.openssl.org/docs/man3.0/man7/migration_guide.html)). Lần 6: relay chỉ để lại TLS 1.1 và 1.0 trong ClientHello. Lần 7: không có relay, curl chỉ bật tới TLS 1.1. Capture nằm ở laptop, nên ClientHello trong capture là bản trước khi relay sửa.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. Seven fetches with
# curl: the relay mitm removes TLS 1.3 from supported_versions of the
# ClientHello; curl is limited to TLS 1.2; the server is limited to TLS 1.2;
# the relay removes TLS 1.3 and also overwrites the last 8 bytes of the
# server's random with zeros, then only their last byte with 00. Last, at
# security level 0, where TLS 1.1 is allowed: the relay leaves only TLS 1.1
# and 1.0 in the ClientHello, then curl is limited to TLS 1.1. Each prints
# what the relay changed, the alert curl sent and curl's result. The
# laptop's frames of each fetch go to down1.pcap ... down7.pcap. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash downgrade.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
fetch() {                                     # fetch PCAP CURL_OPTIONS: one fetch, captured, and its result
    ./capture laptop:eth0 1000 $1 & local capture=$!
    sleep 0.2
    local code=0
    https https://www.example.net/index.html -o /dev/null -v "${@:2}" 2> /run/tls/curl.err || code=$?
    wait $capture
    if [ -n "${mitm:-}" ]; then
        kill $mitm
        wait $mitm 2> /dev/null || true
        mitm=
        sed 's/^/relay: /' /run/tls/mitm.log
    fi
    sed -n 's/^\* \(TLSv1.[23] (OUT), TLS alert, .*\) ([0-9]*):$/curl: alert \1/p' /run/tls/curl.err
    [ $code = 0 ] && echo "curl: $(sed -n 's/^\* SSL connection using //p' /run/tls/curl.err), page fetched" ||
        echo "curl: exit $code, $(sed -n 's/^\* \(error:.*\)/\1/p' /run/tls/curl.err)"
}
relay() {                                     # relay EDITS...: mitm on the router, the laptop's port 443 sent to it
    ip netns exec router iptables -t nat -I PREROUTING -i eth0 -p tcp --dport 443 -j REDIRECT --to-ports 8443
    ip netns exec router ./mitm 198.51.100.10 "$@" > /run/tls/mitm.log &
    mitm=$!
    until ip netns exec router ss -ltn | grep -q ':8443 '; do sleep 0.05; done
}
direct() {                                    # direct: no more relay
    ip netns exec router iptables -t nat -D PREROUTING -i eth0 -p tcp --dport 443 -j REDIRECT --to-ports 8443
}
tls_server
echo "== 1. the relay removes TLS 1.3 from supported_versions"
relay replace 002b00050403040303 002b00050403030303
fetch down1.pcap
direct
echo "== 2. curl --tls-max 1.2, no relay"
fetch down2.pcap --tls-max 1.2
tls_stop
tls_server -no_tls1_3
echo "== 3. server -no_tls1_3, no relay"
fetch down3.pcap
tls_stop
tls_server
echo "== 4. the relay removes TLS 1.3 and zeroes the last 8 bytes of the server random"
relay replace 002b00050403040303 002b00050403030303 replace-reply 444f574e47524401 0000000000000000
fetch down4.pcap
direct
echo "== 5. the relay removes TLS 1.3 and changes the last byte of the server random from 01 to 00"
relay replace 002b00050403040303 002b00050403030303 replace-reply 444f574e47524401 444f574e47524400
fetch down5.pcap
direct
tls_stop
tls_server -cipher 'DEFAULT:@SECLEVEL=0'
echo "== 6. security level 0: the relay leaves only TLS 1.1 and 1.0 in supported_versions"
relay replace 002b0009080304030303020301 002b0009080302030203020301
fetch down6.pcap --ciphers 'DEFAULT:@SECLEVEL=0'
direct
echo "== 7. security level 0: curl --tls-max 1.1, no relay"
fetch down7.pcap --tlsv1.1 --tls-max 1.1 --ciphers 'DEFAULT:@SECLEVEL=0'
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash downgrade.sh
# -> == 1. the relay removes TLS 1.3 from supported_versions
# -> relay: replace 9 bytes at offset 282 of the first record: 002b00050403040303 -> 002b00050403030303
# -> curl: alert TLSv1.3 (OUT), TLS alert, illegal parameter
# -> curl: exit 35, error:0A000175:SSL routines::inappropriate fallback
# -> == 2. curl --tls-max 1.2, no relay
# -> curl: alert TLSv1.2 (OUT), TLS alert, close notify
# -> curl: TLSv1.2 / ECDHE-ECDSA-AES256-GCM-SHA384, page fetched
# -> == 3. server -no_tls1_3, no relay
# -> curl: alert TLSv1.2 (OUT), TLS alert, close notify
# -> curl: TLSv1.2 / ECDHE-ECDSA-AES256-GCM-SHA384, page fetched
# -> == 4. the relay removes TLS 1.3 and zeroes the last 8 bytes of the server random
# -> relay: replace 9 bytes at offset 282 of the first record: 002b00050403040303 -> 002b00050403030303
# -> relay: replace 8 bytes at offset 35 of the server's first bytes: 444f574e47524401 -> 0000000000000000
# -> curl: alert TLSv1.2 (OUT), TLS alert, decrypt error
# -> curl: exit 35, error:0A00007B:SSL routines::bad signature
# -> == 5. the relay removes TLS 1.3 and changes the last byte of the server random from 01 to 00
# -> relay: replace 9 bytes at offset 282 of the first record: 002b00050403040303 -> 002b00050403030303
# -> relay: replace 8 bytes at offset 35 of the server's first bytes: 444f574e47524401 -> 444f574e47524400
# -> curl: alert TLSv1.2 (OUT), TLS alert, decrypt error
# -> curl: exit 35, error:0A00007B:SSL routines::bad signature
# -> == 6. security level 0: the relay leaves only TLS 1.1 and 1.0 in supported_versions
# -> relay: replace 13 bytes at offset 288 of the first record: 002b0009080304030303020301 -> 002b0009080302030203020301
# -> curl: alert TLSv1.3 (OUT), TLS alert, illegal parameter
# -> curl: exit 35, error:0A000175:SSL routines::inappropriate fallback
# -> == 7. security level 0: curl --tls-max 1.1, no relay
# -> curl: TLSv1.1 / ECDHE-ECDSA-AES256-SHA, page fetched
for i in 1 2 3 4 5 6 7; do echo "== down$i.pcap"; ./hello down$i.pcap | grep -E 'ClientHello|server_version  |  random|DOWNGRD|last 8|alert'; done
# -> == down1.pcap
# -> frame 4, client: ClientHello 1, 512 bytes: legacy_session_id f3d95a9f..00218ba9c159d51f, 31 cipher suites, versions TLS 1.3, TLS 1.2, key_share x25519, no cookie
# ->    9   2  server_version             0303                       TLS 1.2
# ->   11  32  random                     f5c8d235..444f574e47524401 random
# ->   no supported_versions, version = server_version  TLS 1.2
# ->   TLS 1.3 client: random does not end in DOWNGRD   NO, 444f574e47524401 = DOWNGRD 01
# -> frame 8, client: alert, level 2, description 47
# -> == down2.pcap
# -> frame 4, client: ClientHello 1, 225 bytes: legacy_session_id empty, 28 cipher suites, versions none, key_share none, no cookie
# ->    9   2  server_version             0303                       TLS 1.2
# ->   11  32  random                     05f5d74a..444f574e47524401 random
# ->   no supported_versions, version = server_version  TLS 1.2
# ->   last 8 bytes of random                           444f574e47524401 = DOWNGRD 01
# -> == down3.pcap
# -> frame 4, client: ClientHello 1, 512 bytes: legacy_session_id 52d5fa27..85455c56428c0630, 31 cipher suites, versions TLS 1.3, TLS 1.2, key_share x25519, no cookie
# ->    9   2  server_version             0303                       TLS 1.2
# ->   11  32  random                     488b1a70..3ca30e9801a5229e random
# ->   no supported_versions, version = server_version  TLS 1.2
# ->   TLS 1.3 client: random does not end in DOWNGRD   yes, 3ca30e9801a5229e
# -> == down4.pcap
# -> frame 4, client: ClientHello 1, 512 bytes: legacy_session_id 8da293ce..76d95bf33c7c9f43, 31 cipher suites, versions TLS 1.3, TLS 1.2, key_share x25519, no cookie
# ->    9   2  server_version             0303                       TLS 1.2
# ->   11  32  random                     6e995831..0000000000000000 random
# ->   no supported_versions, version = server_version  TLS 1.2
# ->   TLS 1.3 client: random does not end in DOWNGRD   yes, 0000000000000000
# -> frame 8, client: alert, level 2, description 51
# -> == down5.pcap
# -> frame 4, client: ClientHello 1, 512 bytes: legacy_session_id 58117dba..9f2ad18a83c37177, 31 cipher suites, versions TLS 1.3, TLS 1.2, key_share x25519, no cookie
# ->    9   2  server_version             0303                       TLS 1.2
# ->   11  32  random                     94862783..444f574e47524400 random
# ->   no supported_versions, version = server_version  TLS 1.2
# ->   TLS 1.3 client: random does not end in DOWNGRD   NO, 444f574e47524400 = DOWNGRD 00
# -> frame 8, client: alert, level 2, description 51
# -> == down6.pcap
# -> frame 4, client: ClientHello 1, 512 bytes: legacy_session_id a402c513..17597060c6afeb6d, 31 cipher suites, versions TLS 1.3, TLS 1.2, TLS 1.1, TLS 1.0, key_share x25519, no cookie
# ->    9   2  server_version             0302                       TLS 1.1
# ->   11  32  random                     db643e70..444f574e47524400 random
# ->   no supported_versions, version = server_version  TLS 1.1
# ->   TLS 1.3 client: random does not end in DOWNGRD   NO, 444f574e47524400 = DOWNGRD 00
# -> frame 8, client: alert, level 2, description 47
# -> == down7.pcap
# -> frame 4, client: ClientHello 1, 141 bytes: legacy_session_id empty, 9 cipher suites, versions none, key_share none, no cookie
# ->    9   2  server_version             0302                       TLS 1.1
# ->   11  32  random                     0ad7f328..444f574e47524400 random
# ->   no supported_versions, version = server_version  TLS 1.1
# ->   last 8 bytes of random                           444f574e47524400 = DOWNGRD 00
```

</details>

<div align="center">

| Lần | Phiên bản client bật | Server chọn | 8 byte cuối client thấy | Kết quả |
|:---|:---|:---|:---|:---|
| 1. Relay xóa TLS 1.3 | 1.3, 1.2 | TLS 1.2 | `444f574e47524401` | Client gửi `illegal_parameter` (47), curl báo `inappropriate fallback` |
| 2. curl `--tls-max 1.2` | 1.2 | TLS 1.2 | `444f574e47524401` | Thành công: client không có TLS 1.3 nên không kiểm |
| 3. Server `-no_tls1_3` | 1.3, 1.2 | TLS 1.2 | Ngẫu nhiên | Thành công: server không có TLS 1.3 nên không đặt dấu hiệu |
| 4. Relay xóa TLS 1.3 và ghi đè 8 byte bằng 0 | 1.3, 1.2 | TLS 1.2 | `0000000000000000` | Client gửi `decrypt_error` (51) ở ServerKeyExchange, curl báo `bad signature` |
| 5. Relay xóa TLS 1.3 và đổi `01` thành `00` | 1.3, 1.2 | TLS 1.2 | `444f574e47524400` | Như lần 4: OpenSSL không so `00` khi đã chọn TLS 1.2 |
| 6. Relay chỉ để lại TLS 1.1 và 1.0 | 1.3 tới 1.0 | TLS 1.1 | `444f574e47524400` | Client gửi `illegal_parameter` (47), curl báo `inappropriate fallback` |
| 7. curl `--tls-max 1.1` | 1.1 | TLS 1.1 | `444f574e47524400` | Thành công: client không có phiên bản cao hơn nên không kiểm |

</div>

- **Lý do và alert khác nhau.** curl in lý do của OpenSSL, `inappropriate fallback`. Alert trên dây là `illegal_parameter` (47) như RFC đòi, không phải `inappropriate_fallback` (86) của TLS_FALLBACK_SCSV. Capture `down1.pcap` ghi byte client gửi: `alert, level 2, description 47`.
- **curl ghi alert của lần 1 là `TLSv1.3`**, dù kết nối đã bị hạ xuống 1.2. Khi thấy dấu hiệu, OpenSSL đặt lại phiên bản của kết nối về giá trị lúc gửi ClientHello, tức TLS 1.3, phiên bản cao nhất client bật, rồi mới báo lỗi ([statem_lib.c#L1970-L1972](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1970-L1972)). Ở lần 4, 8 byte cuối là 0 nên bước kiểm này qua, và phiên bản giữ là TLS 1.2. Lỗi xảy ra sau, ở chữ ký ServerKeyExchange, nên curl ghi `TLSv1.2`.
- **Lần 4 và 5 qua được ServerHello nhưng không qua được chữ ký.** Client nhận Certificate và ServerKeyExchange, kiểm chữ ký trên random nó thấy, và chữ ký sai vì server đã ký random thật.
- **Dấu hiệu chỉ bảo vệ khi cả hai bên có phiên bản cao hơn phiên bản được chọn.** Lần 2, 3 và 7 là hạ cấp hợp lệ, do một bên thật sự không có phiên bản cao hơn.

## 6. EncryptedExtensions

EncryptedExtensions là thông điệp đầu tiên mã hóa bằng khóa handshake của server, luôn đi ngay sau ServerHello (RFC 8446 [mục 4.3.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.3.1)). Nó chở các extension server trả lời ClientHello, trừ những extension cần để dựng khóa (nằm ở ServerHello) và những extension gắn với một chứng chỉ (nằm ở Certificate). Trong TLS 1.2 các extension đó nằm ở ServerHello bản rõ: lần ee5 ở lab dưới đây cho thấy ALPN như vậy. TLS 1.3 chuyển chúng vào đây vì hai lý do:

- **Giấu thông tin.** Kẻ ở giữa không còn thấy giao thức ứng dụng server chọn (ALPN), cũng không biết server có chấp nhận tên website client hỏi hay không.
- **Không cho middlebox sửa.** Mọi byte của EncryptedExtensions nằm dưới tag AEAD ([record.md](../../record/record.md) mục 3). Sửa một byte bản mã thì tag sai, và client trả `bad_record_mac`, như ca offset 140 ở mục 2.3.

Thân thông điệp chỉ có trường `extensions`: 2 byte độ dài rồi các extension, có thể không có extension nào. EncryptedExtensions ở mục 2.1 dài đúng 6 byte, gồm 4 byte header handshake và `00 00`. Các extension được phép là server_name, max_fragment_length, supported_groups, use_srtp, heartbeat, ALPN, client_certificate_type, server_certificate_type và early_data (bảng ở RFC 8446 [mục 4.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2)).

Lab dưới đây cho server bốn extension để trả lời:

- **ALPN và supported_groups**, lần ee1: server chỉ cấu hình ALPN `http/1.1`, còn client gửi ALPN `h2,http/1.1`. Client chỉ gửi key share P-256, trong khi server ưu tiên X25519.
- **server_name**, lần ee2 và ee3: server có servername callback, bật bằng `-servername`, với chứng chỉ thứ hai cho `www.example.net` do root cấp. Client hỏi tên đó, rồi một tên khác.
- **early_data**, lần ee4: client nối lại phiên với dữ liệu 0-RTT, tới `early`, một HTTPS server nhỏ viết bằng OpenSSL ở [resumption.md](../../resumption/resumption.md) mục 3. `openssl s_server` không cho dùng `-early_data` cùng chế độ phục vụ HTTP ([s_server.c#L1684-L1687](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L1684-L1687)).

Lần ee5 lặp lại ALPN với TLS 1.2. Sau đó một server từ chối tên lạ. Phần cuối kiểm phía client bằng `s_client -msg`, với hai server gửi sai:

- **Extension sai thông điệp**: `s_server -serverinfo` trả extension loại `0x1234`, loại không ai định nghĩa, trong EncryptedExtensions nếu client có gửi loại đó ([SSL_CTX_use_serverinfo(3)](https://www.openssl.org/docs/man3.0/man3/SSL_CTX_use_serverinfo.html), [extensions_cust.c#L190-L198](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_cust.c#L190-L198)). Lab dựng file cho tùy chọn này bằng `printf` và `base64`, với ngữ cảnh `0x0480`: ClientHello và EncryptedExtensions ([ssl.h.in#L271-L279](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/ssl.h.in#L271-L279)). `s_client -serverinfo 4660` gửi loại `0x1234`, nhưng chỉ đăng ký nó cho ClientHello và ServerHello TLS 1.2 ([s_client.c#L1863-L1872](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_client.c#L1863-L1872), [extensions_cust.c#L448-L458](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_cust.c#L448-L458)).
- **ALPN client không đề nghị**: `alpn` là một TLS server nhỏ viết bằng OpenSSL, có callback ALPN luôn trả giao thức cho trước, ở đây là `spdy/1`.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. Connections of openssl
# s_client that give the server's EncryptedExtensions something to answer:
# ALPN and a key share for a group the server does not prefer (ee1); a
# server that checks the name the client asks for, with a second certificate
# for www.example.net issued by the root (ee2 for that name, ee3 for
# another); a resumed session with early data, served by early of
# resumption.md (ee4); ALPN again, with TLS 1.2 (ee5). Then a server that
# refuses unknown names. The laptop's frames go to ee1.pcap ... ee5.pcap, the
# secrets to ee1.keys ... ee5.keys. Last, what the client checks, with
# s_client -msg: a server that answers the extension type 0x1234 in
# EncryptedExtensions, to a client that does not know the type and to one
# that knows it for ClientHello only; then alpn, a server that answers ALPN
# with a protocol the client did not offer. Needs no root:
#   unshare --user --map-root-user --net --mount bash ee.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
key sni
sign sni root "/CN=www.example.net" 90 \
    'basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:www.example.net\n'
client() {                                    # client NAME S_CLIENT_OPTIONS: one connection, captured
    ./capture laptop:eth0 1000 $1.pcap & local capture=$!
    sleep 0.2
    ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -CAfile /run/tls/root.pem -keylogfile $1.keys \
        "${@:2}" 2>&1 | sed -n -e "s/^\(New\|Reused\), \(.*\), Cipher is \(.*\)/$1: \1, \2 \3/p" -e "s/^\(ALPN protocol: .*\)/$1: \1/p" \
        -e "s/^\(Early data was .*\)/$1: \1/p" -e "s/^[0-9A-F]*:error:[0-9A-F]*:SSL routines:[^:]*:\([^:]*\):.*/$1: \1/p"
    wait $capture
}
tls_server -alpn http/1.1
client ee1 -servername www.example.net -alpn h2,http/1.1 -groups P-256:X25519 < /dev/null
tls_stop
tls_server -servername www.example.net -cert2 /run/tls/sni.pem -key2 /run/tls/sni.key
client ee2 -servername www.example.net < /dev/null
client ee3 -servername other.example.net < /dev/null
tls_stop
ip netns exec web ./early /run/tls/www.pem /run/tls/www.key /run/tls/issuing.pem > /run/tls/early.log &
until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
printf 'GET /index.html HTTP/1.1\r\nHost: www.example.net\r\n\r\n' > /run/tls/get.txt
(cat /run/tls/get.txt; sleep 0.3) | ip netns exec laptop openssl s_client -connect 198.51.100.10:443 \
    -servername www.example.net -CAfile /run/tls/root.pem -sess_out /run/tls/s1.pem > /dev/null 2>&1
sleep 0.3 | client ee4 -servername www.example.net -sess_in /run/tls/s1.pem -early_data /run/tls/get.txt
kill %?early
tls_server -no_tls1_3 -alpn http/1.1
client ee5 -servername www.example.net -alpn h2,http/1.1 < /dev/null
tls_stop
tls_server -servername www.example.net -cert2 /run/tls/sni.pem -key2 /run/tls/sni.key -servername_fatal
ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername other.example.net -CAfile /run/tls/root.pem \
    < /dev/null 2>&1 | sed -n 's/^[0-9A-F]*:error:[0-9A-F]*:SSL routines:[^:]*:\([^:]*\):.*:\(SSL alert number .*\)/-servername_fatal, other.example.net: \1, \2/p'
tls_stop
look() {                                      # look S_CLIENT_OPTIONS: the EncryptedExtensions received, and the result
    local out=$(sleep 0.3 | ip netns exec laptop openssl s_client -connect 198.51.100.10:443 \
        -servername www.example.net -CAfile /run/tls/root.pem -msg "$@" 2>&1)
    local name="s_client${*:+ $*}"
    echo "$name: EncryptedExtensions $(sed -n '/^<<< .*EncryptedExtensions/,/^[<>]/p' <<< "$out" | grep '^ ' | tr -d ' \n')"
    local alert=$(grep -A1 '^>>> .*Alert.*fatal' <<< "$out" | tr -d '\n' | sed -n 's/.*fatal \([a-z_]*\) *02 \([0-9a-f]*\).*/\1 \2/p')
    if [ -n "$alert" ]; then
        set -- $alert
        printf '%s: alert %s (%d) sent, %s\n' "$name" $1 0x$2 \
            "$(sed -n 's/^[0-9A-F]*:error:\([0-9A-F]*\):SSL routines:[^:]*:\([^:]*\):.*/\2 (\1)/p' <<< "$out" | head -1)"
        return
    fi
    sed -n -e "s|^New, \(.*\), Cipher is \(.*\)|$name: \1 \2|p" -e "s|^\(ALPN protocol: .*\)|$name: \1|p" <<< "$out"
}
{ echo '-----BEGIN SERVERINFOV2 FOR ee-----'                  # extension 0x1234, data 01 02, for ClientHello
  printf '\x00\x00\x04\x80\x12\x34\x00\x02\x01\x02' | base64   # and EncryptedExtensions (context 0x0480)
  echo '-----END SERVERINFOV2 FOR ee-----'; } > /run/tls/ee.pem
tls_server -serverinfo /run/tls/ee.pem
echo "== s_server -serverinfo: extension 0x1234 in EncryptedExtensions, if the client sends it"
look
look -serverinfo 4660
tls_stop
ip netns exec web ./alpn /run/tls/www.pem /run/tls/www.key /run/tls/issuing.pem spdy/1 > /run/tls/alpn.log &
until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
echo "== alpn: a server that answers spdy/1"
look -alpn h2,http/1.1
```

</details>

Chương trình `alpn` là server ALPN của phần cuối:

<details>
<summary>Code</summary>

```cpp
// A TLS server for the labs whose ALPN callback answers the protocol given
// on the command line, whether the client offered it or not, as a broken or
// hostile server could. It runs each handshake, closes the connection and
// prints one line per connection.
//   g++ -std=c++17 -O2 -Wall -Wextra alpn.cpp -o alpn -lssl -lcrypto
//   ./alpn www.pem www.key issuing.pem spdy/1
#include <openssl/ssl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>

static int pick(SSL*, const unsigned char** out, unsigned char* out_len, const unsigned char*, unsigned int,
                void* arg) {                          // ignores the list the client sent
    const char* name = static_cast<const char*>(arg);
    *out = reinterpret_cast<const unsigned char*>(name);
    *out_len = strlen(name);
    return SSL_TLSEXT_ERR_OK;
}

int main(int argc, char** argv) {
    if (argc < 5) return 1;
    SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
    SSL_CTX_use_certificate_file(ctx, argv[1], SSL_FILETYPE_PEM);
    SSL_CTX_use_PrivateKey_file(ctx, argv[2], SSL_FILETYPE_PEM);
    FILE* chain = fopen(argv[3], "r");
    SSL_CTX_add1_chain_cert(ctx, PEM_read_X509(chain, nullptr, nullptr, nullptr));
    fclose(chain);
    SSL_CTX_set_alpn_select_cb(ctx, pick, argv[4]);

    int listener = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(443);
    bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    listen(listener, 16);
    for (int n = 1;; n++) {
        int fd = accept(listener, nullptr, nullptr);
        SSL* ssl = SSL_new(ctx);
        SSL_set_fd(ssl, fd);
        bool finished = SSL_accept(ssl) == 1;
        printf("conn %d  handshake %s\n", n, finished ? "finished" : "failed");
        fflush(stdout);
        if (finished) SSL_shutdown(ssl);
        SSL_free(ssl);
        close(fd);
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra early.cpp -o early -lssl -lcrypto
g++ -std=c++17 -O2 -Wall -Wextra alpn.cpp -o alpn -lssl -lcrypto
unshare --user --map-root-user --net --mount bash ee.sh
# -> ee1: New, TLSv1.3 TLS_AES_256_GCM_SHA384
# -> ee1: ALPN protocol: http/1.1
# -> ee1: Early data was not sent
# -> ee2: New, TLSv1.3 TLS_AES_256_GCM_SHA384
# -> ee2: Early data was not sent
# -> ee3: New, TLSv1.3 TLS_AES_256_GCM_SHA384
# -> ee3: Early data was not sent
# -> ee4: Reused, TLSv1.3 TLS_AES_256_GCM_SHA384
# -> ee4: Early data was accepted
# -> ee5: New, TLSv1.2 ECDHE-ECDSA-AES256-GCM-SHA384
# -> ee5: ALPN protocol: http/1.1
# -> -servername_fatal, other.example.net: tlsv1 unrecognized name, SSL alert number 112
# -> == s_server -serverinfo: extension 0x1234 in EncryptedExtensions, if the client sends it
# -> s_client: EncryptedExtensions 080000020000
# -> s_client: TLSv1.3 TLS_AES_256_GCM_SHA384
# -> s_client -serverinfo 4660: EncryptedExtensions 080000080006123400020102
# -> s_client -serverinfo 4660: alert illegal_parameter (47) sent, bad extension (0A00006E)
# -> == alpn: a server that answers spdy/1
# -> s_client -alpn h2,http/1.1: EncryptedExtensions 0800000f000d00100009000706737064792f31
# -> s_client -alpn h2,http/1.1: TLSv1.3 TLS_AES_256_GCM_SHA384
# -> s_client -alpn h2,http/1.1: ALPN protocol: spdy/1
for i in 1 2 3; do echo "== ee$i"; ./hello ee$i.pcap ee$i.keys | sed -n '/EncryptedExtensions, [0-9]/,/Certificate, [0-9]/p'; done
# -> == ee1
# -> frame 6, server: EncryptedExtensions, 47 bytes, offsets in the message:
# ->    0   1  msg_type                   08                         8, EncryptedExtensions
# ->    1   3  length                     00002b                     43 bytes
# ->    4   2  extensions length          0029                       41 bytes
# ->    6   2  extension_type             000a                       10, supported_groups
# ->    8   2  extension_data length      0016                       22 bytes
# ->   10   2  named_group_list length    0014                       20 bytes
# ->   12   2                             001d                       x25519
# ->   14   2                             0017                       secp256r1
# ->   16   2                             001e                       x448
# ->   18   2                             0019                       secp521r1
# ->   20   2                             0018                       secp384r1
# ->   22   2                             0100                       ffdhe2048
# ->   24   2                             0101                       ffdhe3072
# ->   26   2                             0102                       ffdhe4096
# ->   28   2                             0103                       ffdhe6144
# ->   30   2                             0104                       ffdhe8192
# ->   32   2  extension_type             0010                       16, application_layer_protocol_negotiation
# ->   34   2  extension_data length      000b                       11 bytes
# ->   36   2  protocol_name_list length  0009                       9 bytes
# ->   38   1  protocol_name length       08                         8 bytes
# ->   39   8  protocol_name              687474702f312e31           http/1.1
# -> frame 6, server: Certificate, 1029 bytes
# -> == ee2
# -> frame 6, server: EncryptedExtensions, 10 bytes, offsets in the message:
# ->    0   1  msg_type                   08                         8, EncryptedExtensions
# ->    1   3  length                     000006                     6 bytes
# ->    4   2  extensions length          0004                       4 bytes
# ->    6   2  extension_type             0000                       0, server_name
# ->    8   2  extension_data length      0000                       0 bytes
# -> frame 6, server: Certificate, 511 bytes
# -> == ee3
# -> frame 6, server: EncryptedExtensions, 6 bytes, offsets in the message:
# ->    0   1  msg_type                   08                         8, EncryptedExtensions
# ->    1   3  length                     000002                     2 bytes
# ->    4   2  extensions length          0000                       0 bytes
# -> frame 6, server: Certificate, 1029 bytes
./hello ee4.pcap ee4.keys
# -> frame 4, client: ClientHello 1, 411 bytes: legacy_session_id bf07af8a..345fb0d0fbaa8f92, 31 cipher suites, versions TLS 1.3, TLS 1.2, key_share x25519, no cookie
# -> frame 4, client: change_cipher_spec
# -> frame 6, server: ServerHello, 128 bytes, offsets in the record:
# ->    0   5  record header              1603030080                 handshake, 128 bytes
# ->    5   1  msg_type                   02                         2, server_hello
# ->    6   3  length                     00007c                     124 bytes
# ->    9   2  legacy_version             0303                       TLS 1.2
# ->   11  32  random                     60b92ac9..5cc923ae4090a669 random
# ->   43   1  legacy_session_id_echo     20                         32 bytes
# ->   44  32                             bf07af8a..345fb0d0fbaa8f92 
# ->   76   2  cipher_suite               1302                       TLS_AES_256_GCM_SHA384
# ->   78   1  legacy_compression_method  00                         0
# ->   79   2  extensions length          0034                       52 bytes
# ->   81   2  extension_type             002b                       43, supported_versions
# ->   83   2  extension_data length      0002                       2 bytes
# ->   85   2  selected_version           0304                       TLS 1.3
# ->   87   2  extension_type             0033                       51, key_share
# ->   89   2  extension_data length      0024                       36 bytes
# ->   91   2  group                      001d                       x25519
# ->   93   2  key_exchange length        0020                       32 bytes
# ->   95  32  key_exchange               bfd3262d..65a49596f7b3e514 public key of the server
# ->  127   2  extension_type             0029                       41, pre_shared_key
# ->  129   2  extension_data length      0002                       2 bytes
# ->  131   2  selected_identity          0000                       0
# -> checks of the client:
# ->   selected_version offered, and TLS 1.3            yes, TLS 1.3
# ->   legacy_session_id_echo = legacy_session_id       yes
# ->   legacy_compression_method = 0                    yes
# ->   cipher_suite offered, and of that version        yes, TLS_AES_256_GCM_SHA384
# ->   only extensions allowed in a ServerHello         yes, supported_versions key_share pre_shared_key
# ->   only extensions the client sent, or cookie       yes
# ->   key_share group = group of a share sent          yes, x25519
# ->   selected_identity < PSK identities offered       yes, 1 offered
# ->   last 8 bytes of random                           5cc923ae4090a669
# -> frame 6, server: change_cipher_spec
# -> frame 6, server: EncryptedExtensions, 10 bytes, offsets in the message:
# ->    0   1  msg_type                   08                         8, EncryptedExtensions
# ->    1   3  length                     000006                     6 bytes
# ->    4   2  extensions length          0004                       4 bytes
# ->    6   2  extension_type             002a                       42, early_data
# ->    8   2  extension_data length      0000                       0 bytes
# -> frame 6, server: Finished, 52 bytes, verify_data 417cce0b..52c8e05fc1cbcdf3
# ->   HMAC over ClientHello ServerHello EncryptedExtensions: 417cce0b..52c8e05fc1cbcdf3, same
# -> frame 11, server: NewSessionTicket, 65 bytes
./hello ee5.pcap ee5.keys | sed -n '/ServerHello, [0-9]/,/DOWNGRD/p'
# -> frame 6, server: ServerHello, 80 bytes, offsets in the record:
# ->    0   5  record header              1603030050                 handshake, 80 bytes
# ->    5   1  msg_type                   02                         2, server_hello
# ->    6   3  length                     00004c                     76 bytes
# ->    9   2  server_version             0303                       TLS 1.2
# ->   11  32  random                     d0d246c0..48c79606e7588f52 random
# ->   43   1  session_id                 00                         0 bytes
# ->   44   2  cipher_suite               c02c                       ECDHE-ECDSA-AES256-GCM-SHA384
# ->   46   1  compression_method         00                         0
# ->   47   2  extensions length          0024                       36 bytes
# ->   49   2  extension_type             ff01                       65281, renegotiation_info
# ->   51   2  extension_data length      0001                       1 bytes
# ->   53   1  extension_data             00                         
# ->   54   2  extension_type             000b                       11, ec_point_formats
# ->   56   2  extension_data length      0004                       4 bytes
# ->   58   4  extension_data             03000102                   
# ->   62   2  extension_type             0023                       35, session_ticket
# ->   64   2  extension_data length      0000                       0 bytes
# ->   66   2  extension_type             0010                       16, application_layer_protocol_negotiation
# ->   68   2  extension_data length      000b                       11 bytes
# ->   70   2  protocol_name_list length  0009                       9 bytes
# ->   72   1  protocol_name length       08                         8 bytes
# ->   73   8  protocol_name              687474702f312e31           http/1.1
# ->   81   2  extension_type             0017                       23, extended_master_secret
# ->   83   2  extension_data length      0000                       0 bytes
# -> checks of the client:
# ->   no supported_versions, version = server_version  TLS 1.2
# ->   cipher_suite offered, and of that version        yes, ECDHE-ECDSA-AES256-GCM-SHA384
# ->   TLS 1.3 client: random does not end in DOWNGRD   yes, 48c79606e7588f52
```

</details>

Hình dưới là EncryptedExtensions của ee1, ee2 và ee4 trong Wireshark, giải mã bằng key log của từng kết nối. Header record ghi loại Application Data (23); loại thật, Handshake (22), chỉ hiện sau khi giải mã:

<p align="center">
  <img src="images/ee_tree.svg" alt="Ba khung chi tiết của Wireshark, mỗi khung cho frame 6 của một capture với key log của nó, chỉ mở record chở Encrypted Extensions và ẩn các dòng Length và Version. ee1.pcap: record có Opaque Type Application Data 23 và Content Type thật Handshake 22; Handshake Type Encrypted Extensions 8, Extensions Length 41; Extension supported_groups dài 22 với danh sách 20 byte gồm 10 nhóm; Extension application_layer_protocol_negotiation dài 11, ALPN Extension Length 9, ALPN string length 8, ALPN Next Protocol http/1.1. ee2.pcap: Extensions Length 4, Extension server_name dài 0. ee4.pcap: Extensions Length 4, Extension early_data dài 0">
</p>

<div align="center">

| Capture | Offset | Độ dài | Trường | Giá trị | Nghĩa |
|:---|---:|---:|:---|:---|:---|
| Cả bốn | 0 | 1 | `msg_type` | `08` | encrypted_extensions |
| ee1 | 1 | 3 | `length` | `00 00 2b` | Thân 43 byte |
| ee1 | 4 | 2 | Độ dài `extensions` | `00 29` | 41 byte |
| ee1 | 6 | 4 + 22 | supported_groups | `00 0a 00 16`, `00 14`, rồi 10 nhóm | x25519, secp256r1, x448, secp521r1, secp384r1, ffdhe2048 tới ffdhe8192 |
| ee1 | 32 | 4 + 11 | ALPN | `00 10 00 0b`, `00 09`, `08`, `http/1.1` | Danh sách đúng một giao thức, giao thức server chọn |
| ee2 | 1, 4 | 3, 2 | `length`, độ dài `extensions` | `00 00 06`, `00 04` | Một extension |
| ee2 | 6 | 4 | server_name | `00 00 00 00` | Dữ liệu rỗng: server đã dùng tên client hỏi |
| ee3 | 1, 4 | 3, 2 | `length`, độ dài `extensions` | `00 00 02`, `00 00` | Không có extension nào |
| ee4 | 1, 4 | 3, 2 | `length`, độ dài `extensions` | `00 00 06`, `00 04` | Một extension |
| ee4 | 6 | 4 | early_data | `00 2a 00 00` | Dữ liệu rỗng: server chấp nhận dữ liệu 0-RTT |

</div>

- **server_name với dữ liệu rỗng là lời xác nhận.** Server có dùng tên client gửi thì trả extension này, dài 0 (RFC 6066 [mục 3](https://www.rfc-editor.org/rfc/rfc6066#section-3)). OpenSSL chỉ trả khi ứng dụng đặt servername callback và callback đồng ý ([extensions.c#L921-L1016](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L921-L1016)). `s_server` chỉ đặt callback khi có `-servername`, kèm `-cert2` và `-key2` ([s_server.c#L1739-L1750](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L1739-L1750), [L1956-L1957](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L1956-L1957), [L2168-L2181](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L2168-L2181)). Với tên lạ (ee3), EncryptedExtensions không có extension nào, tức không có xác nhận. Có `-servername_fatal` thì server trả alert `unrecognized_name` (112). Độ dài Certificate cũng cho thấy server đã đổi chứng chỉ theo tên. Ở ee2 nó chỉ chở chứng chỉ thứ hai, do root cấp trực tiếp nên không kèm chứng chỉ issuing, và dài 511 byte. Ở ee3 nó chở chứng chỉ mặc định cùng chứng chỉ issuing, và dài 1029 byte.
- **supported_groups báo nhóm server ưu tiên.** OpenSSL chỉ gửi khi nhóm vừa dùng không đứng đầu danh sách của nó ([extensions_srvr.c#L1350-L1356](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1350-L1356)). ee1 dùng P-256 nên nhận danh sách 10 nhóm với x25519 đứng đầu. ee2 dùng x25519 nên không có. RFC 8446 [mục 4.2.7](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.7) cấm client dùng thông tin này trước khi handshake xong, nhưng cho phép dùng ở lần kết nối sau.
- **ALPN chứa đúng một giao thức** ([RFC 7301 mục 3.1](https://www.rfc-editor.org/rfc/rfc7301#section-3.1)). Server chọn `http/1.1` trong `h2,http/1.1` vì server chỉ cấu hình `-alpn http/1.1`, và `s_client` in `ALPN protocol: http/1.1`. Quy tắc chọn khi server có nhiều giao thức ở [client-hello.md](../client-hello/client-hello.md) mục 4.5.
- **early_data trong EncryptedExtensions nghĩa là server chấp nhận dữ liệu 0-RTT** client gửi ngay sau ClientHello ([resumption.md](../../resumption/resumption.md) mục 4). ServerHello của ee4 có thêm pre_shared_key với `selected_identity` 0. RFC 8446 [mục 4.2.10](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.10) bắt chỉ số này là 0 khi có early_data, vì chỉ PSK đầu tiên được dùng cho 0-RTT. Handshake nối lại không có Certificate và CertificateVerify, nên Finished chỉ phủ ClientHello, ServerHello và EncryptedExtensions. NewSessionTicket của ee4 chỉ dài 65 byte, so với 233 byte ở mục 2.1. `early` giữ phiên ở server để chống replay, nên ticket của nó chỉ là 32 byte khóa tra cứu, còn ticket của `s_server` chở cả trạng thái phiên đã mã hóa ([resumption.md](../../resumption/resumption.md) mục 2).
- **TLS 1.2 để lộ ALPN.** ServerHello bản rõ của ee5 mang extension ALPN với `http/1.1`, ở offset 66 tới 80. Kẻ ở giữa đọc được nó mà không cần khóa.
- **Client kiểm EncryptedExtensions như ServerHello.** Kẻ ở giữa không có khóa nên không sửa được EncryptedExtensions, nên các bước kiểm của client chỉ có tác dụng khi chính server gửi sai. Client không gửi loại `0x1234` thì server không trả nó: EncryptedExtensions rỗng, `08 00 00 02 00 00`, và handshake xong. Client gửi loại đó thì EncryptedExtensions mang `12 34 00 02 01 02`: loại `0x1234`, dài 2 byte, dữ liệu `01 02`. Client biết loại này nhưng không cho nó ở EncryptedExtensions, nên trả `illegal_parameter` với lý do `bad extension` ([extensions.c#L585-L596](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L585-L596)), như bước 1 ở mục 2.3.
- **Client OpenSSL 3.0.2 không kiểm giao thức ALPN server chọn.** Client đề nghị `h2,http/1.1`, server `alpn` trả `spdy/1`, và `s_client` in `ALPN protocol: spdy/1`. Bộ parse của client chép tên server chọn mà không so với danh sách nó đã gửi ([extensions_clnt.c#L1561-L1594](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L1561-L1594)). [RFC 7301 mục 3.2](https://www.rfc-editor.org/rfc/rfc7301#section-3.2) chỉ nói server được kỳ vọng chọn giao thức client hỗ trợ. Ứng dụng vì vậy phải tự so giao thức nhận được với danh sách nó đã gửi.

## 7. CertificateRequest

Server đòi chứng chỉ của client bằng CertificateRequest, ngay sau EncryptedExtensions (RFC 8446 [mục 4.3.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.3.2)). Thông điệp có hai trường:

- **`certificate_request_context`**: 1 byte độ dài rồi tối đa 255 byte. Khi server đòi chứng chỉ trong handshake, trường này rỗng. Khi đòi sau handshake, nó là giá trị ngẫu nhiên server chọn, dài 32 byte ở lần cr3 của lab dưới đây. Client chép nó vào Certificate trả lời, để server ghép câu trả lời với yêu cầu.
- **`extensions`**: 2 byte độ dài rồi các extension. RFC bắt buộc có `signature_algorithms`: các thuật toán ký server nhận cho CertificateVerify của client, và cho chữ ký trong chứng chỉ client khi không có `signature_algorithms_cert`. `rsa_pkcs1_*` chỉ dùng cho chữ ký trong chứng chỉ ([RFC 8446 mục 4.2.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.3)). `certificate_authorities` liệt kê tên các CA server tin, ở dạng DER. `oid_filters` đòi chứng chỉ client có các extension X.509 với giá trị cho trước, ví dụ một Extended Key Usage (RFC 8446 [mục 4.2.5](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.5)). Client bỏ qua extension nó không biết (lab ở cuối mục).

**Xác thực sau handshake** (post-handshake authentication, RFC 8446 [mục 4.6.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.6.2)) cho server đòi chứng chỉ bất cứ lúc nào sau handshake. Ví dụ, server chỉ đòi khi client truy cập đường dẫn cần quyền. Client phải báo trước bằng extension `post_handshake_auth` rỗng trong ClientHello (`s_client -enable_pha`). CertificateRequest khi đó được mã hóa bằng khóa ứng dụng. Context của nó là 32 byte ngẫu nhiên ([statem_srvr.c#L2731-L2745](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L2731-L2745)), để chữ ký của client gắn với đúng yêu cầu này. Câu trả lời của client ở [authentication.md](../authentication/authentication.md) mục 6.3. HTTP/2 cấm server dùng cơ chế này ([RFC 8740 mục 3](https://www.rfc-editor.org/rfc/rfc8740#section-3)).

Lab dưới đây dùng chứng chỉ client `laptop-17` của [certificate.md](../../certificate/certificate.md) mục 8. Lần cr1: server đòi chứng chỉ dưới Example Root CA với các thuật toán ký mặc định. Lần cr2: server chỉ nhận chữ ký RSA từ client. Lần cr3: server đòi chứng chỉ sau handshake, khi gõ `c` vào `s_server`. Phần cuối cho server đặt extension loại `0x1234` đầu khối extension của CertificateRequest, bằng `-serverinfo` với ngữ cảnh `0x4080`: ClientHello và CertificateRequest. Server gửi loại này cả khi client không gửi nó: OpenSSL chỉ đòi client gửi trước với extension trong ServerHello, EncryptedExtensions, Certificate và HelloRetryRequest ([extensions_cust.c#L190-L198](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_cust.c#L190-L198)).

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The laptop has a
# certificate for laptop-17 from Example Issuing CA 1, as in certificate.md.
# The web server asks for a client certificate under Example Root CA, first
# with its default signature algorithms (cr1), then accepting only RSA
# signatures from the client (cr2), and the client's Certificate messages are
# printed with their length. Last, a server that asks for the
# certificate after the handshake (post-handshake authentication), when the
# command c is typed on its standard input (cr3); the handshake messages of
# the client after its Finished are printed. Frames go to cr1.pcap ...
# cr3.pcap, secrets to cr1.keys ... cr3.keys. Last, with s_client -msg, a
# server that puts the extension type 0x1234 first in its CertificateRequest,
# to a client that does not know the type and to one that knows it for
# ClientHello only. Needs no root:
#   unshare --user --map-root-user --net --mount bash cr.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
key laptop
sign laptop issuing "/O=Example Office/CN=laptop-17" 90 \
    'basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=clientAuth\n'
mtls='-cert /run/tls/laptop.pem -key /run/tls/laptop.key -cert_chain /run/tls/issuing.pem'
result() {                                    # result NAME: what s_client printed, in one line
    sed -n -e "s/^New, \(.*\), Cipher is \(.*\)/$1: \1 \2/p" \
        -e "s/^[0-9A-F]*:error:[0-9A-F]*:SSL routines:[^:]*:\([^:]*\):.*/$1: \1/p"
}
tls_server -Verify 1 -verify_return_error -CAfile /run/tls/root.pem
./capture laptop:eth0 1000 cr1.pcap & capture=$!
sleep 0.2
sleep 0.3 | ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
    -CAfile /run/tls/root.pem -keylogfile cr1.keys $mtls 2>&1 | result cr1
wait $capture
tls_stop
tls_server -Verify 1 -verify_return_error -CAfile /run/tls/root.pem -client_sigalgs RSA-PSS+SHA256:RSA+SHA256
./capture laptop:eth0 1000 cr2.pcap & capture=$!
sleep 0.2
out=$(sleep 0.3 | ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
    -CAfile /run/tls/root.pem -keylogfile cr2.keys -msg $mtls 2>&1) || true
wait $capture
result cr2 <<< "$out"
sed -n 's/^>>> TLS 1.3, Handshake \[length \([0-9a-f]*\)\], \(Certificate.*\)/\2 0x\1/p' <<< "$out" |
    while read name length; do echo "cr2: sent $name, $((length)) bytes"; done
tls_stop
mkfifo /run/tls/stdin
exec 3<> /run/tls/stdin                       # the standard input of s_server, to type c into
(exec ip netns exec web openssl s_server -accept 443 -cert /run/tls/www.pem -key /run/tls/www.key \
    -cert_chain /run/tls/issuing.pem -CAfile /run/tls/root.pem < /run/tls/stdin) > /run/tls/server.log 2>&1 &
server=$!
until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
./capture laptop:eth0 1500 cr3.pcap & capture=$!
sleep 0.2
out=$((sleep 0.5; echo c >&3; sleep 0.5) | ip netns exec laptop openssl s_client -connect 198.51.100.10:443 \
    -servername www.example.net -CAfile /run/tls/root.pem -keylogfile cr3.keys -enable_pha -msg $mtls 2>&1)
wait $capture
result cr3 <<< "$out"
sed -n '/^>>> .*Finished/,$p' <<< "$out" | sed -n 's/^\([<>]\)[<>][<>] TLS 1.3, Handshake \[length [0-9a-f]*\], \(.*\)/cr3: \1 \2/p' |
    sed -e 's/: >/: sent/' -e 's/: </: received/'
tls_stop
look() {                                      # look S_CLIENT_OPTIONS: the CertificateRequest received, and the result
    local out=$(sleep 0.3 | ip netns exec laptop openssl s_client -connect 198.51.100.10:443 \
        -servername www.example.net -CAfile /run/tls/root.pem $mtls -msg "$@" 2>&1)
    local name="s_client${*:+ $*}"
    echo "$name: CertificateRequest, first 16 bytes $(grep -A1 '^<<< .*CertificateRequest' <<< "$out" | sed -n 2p | tr -d ' ')"
    local alert=$(grep -A1 '^>>> .*Alert.*fatal' <<< "$out" | tr -d '\n' | sed -n 's/.*fatal \([a-z_]*\) *02 \([0-9a-f]*\).*/\1 \2/p')
    if [ -n "$alert" ]; then
        set -- $alert
        printf '%s: alert %s (%d) sent, %s\n' "$name" $1 0x$2 \
            "$(sed -n 's/^[0-9A-F]*:error:\([0-9A-F]*\):SSL routines:[^:]*:\([^:]*\):.*/\2 (\1)/p' <<< "$out" | head -1)"
        return
    fi
    result "$name" <<< "$out"
}
{ echo '-----BEGIN SERVERINFOV2 FOR cr-----'                  # extension 0x1234, data 01 02, for ClientHello
  printf '\x00\x00\x40\x80\x12\x34\x00\x02\x01\x02' | base64   # and CertificateRequest (context 0x4080)
  echo '-----END SERVERINFOV2 FOR cr-----'; } > /run/tls/cr.pem
tls_server -Verify 1 -verify_return_error -CAfile /run/tls/root.pem -serverinfo /run/tls/cr.pem
echo "== s_server -serverinfo: extension 0x1234 in CertificateRequest"
look
look -serverinfo 4660
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash cr.sh
# -> cr1: TLSv1.3 TLS_AES_256_GCM_SHA384
# -> cr2: TLSv1.3 TLS_AES_256_GCM_SHA384
# -> cr2: tlsv13 alert certificate required
# -> cr2: sent Certificate, 8 bytes
# -> cr3: TLSv1.3 TLS_AES_256_GCM_SHA384
# -> cr3: sent Finished
# -> cr3: received NewSessionTicket
# -> cr3: received NewSessionTicket
# -> cr3: received CertificateRequest
# -> cr3: sent Certificate
# -> cr3: sent CertificateVerify
# -> cr3: sent Finished
# -> cr3: received NewSessionTicket
# -> cr3: received NewSessionTicket
# -> == s_server -serverinfo: extension 0x1234 in CertificateRequest
# -> s_client: CertificateRequest, first 16 bytes 0d000078000075123400020102000d00
# -> s_client: TLSv1.3 TLS_AES_256_GCM_SHA384
# -> s_client -serverinfo 4660: CertificateRequest, first 16 bytes 0d000078000075123400020102000d00
# -> s_client -serverinfo 4660: alert illegal_parameter (47) sent, bad extension (0A00006E)
for i in 1 2; do echo "== cr$i"; ./hello cr$i.pcap cr$i.keys | sed -n '/CertificateRequest, [0-9]/,/Certificate, [0-9]/p'; done
# -> == cr1
# -> frame 6, server: CertificateRequest, 118 bytes, offsets in the message:
# ->    0   1  msg_type                   0d                         13, CertificateRequest
# ->    1   3  length                     000072                     114 bytes
# ->    4   1  certificate_request_context 00                         0 bytes
# ->    5   2  extensions length          006f                       111 bytes
# ->    7   2  extension_type             000d                       13, signature_algorithms
# ->    9   2  extension_data length      0022                       34 bytes
# ->   11   2  supported_signature_algs   0020                       16 schemes
# ->   13   2                             0403                       ecdsa_secp256r1_sha256
# ->   15   2                             0503                       ecdsa_secp384r1_sha384
# ->   17   2                             0603                       ecdsa_secp521r1_sha512
# ->   19   2                             0807                       ed25519
# ->   21   2                             0808                       ed448
# ->   23   2                             0809                       rsa_pss_pss_sha256
# ->   25   2                             080a                       rsa_pss_pss_sha384
# ->   27   2                             080b                       rsa_pss_pss_sha512
# ->   29   2                             0804                       rsa_pss_rsae_sha256
# ->   31   2                             0805                       rsa_pss_rsae_sha384
# ->   33   2                             0806                       rsa_pss_rsae_sha512
# ->   35   2                             0401                       rsa_pkcs1_sha256
# ->   37   2                             0501                       rsa_pkcs1_sha384
# ->   39   2                             0601                       rsa_pkcs1_sha512
# ->   41   2                             0303                       ecdsa_sha224
# ->   43   2                             0301                       rsa_pkcs1_sha224
# ->   45   2  extension_type             002f                       47, certificate_authorities
# ->   47   2  extension_data length      0045                       69 bytes
# ->   49   2  authorities length         0043                       67 bytes
# ->   51   2  DistinguishedName length   0041                       65 bytes
# ->   53  65  DistinguishedName          303f310b..20526f6f74204341 /C=US/O=Example Trust/CN=Example Root CA
# -> frame 6, server: Certificate, 1028 bytes
# -> == cr2
# -> frame 6, server: CertificateRequest, 90 bytes, offsets in the message:
# ->    0   1  msg_type                   0d                         13, CertificateRequest
# ->    1   3  length                     000056                     86 bytes
# ->    4   1  certificate_request_context 00                         0 bytes
# ->    5   2  extensions length          0053                       83 bytes
# ->    7   2  extension_type             000d                       13, signature_algorithms
# ->    9   2  extension_data length      0006                       6 bytes
# ->   11   2  supported_signature_algs   0004                       2 schemes
# ->   13   2                             0804                       rsa_pss_rsae_sha256
# ->   15   2                             0401                       rsa_pkcs1_sha256
# ->   17   2  extension_type             002f                       47, certificate_authorities
# ->   19   2  extension_data length      0045                       69 bytes
# ->   21   2  authorities length         0043                       67 bytes
# ->   23   2  DistinguishedName length   0041                       65 bytes
# ->   25  65  DistinguishedName          303f310b..20526f6f74204341 /C=US/O=Example Trust/CN=Example Root CA
# -> frame 6, server: Certificate, 1028 bytes
./hello cr3.pcap cr3.keys | sed -n '/CertificateRequest, [0-9]/,/  DistinguishedName  /p'
# -> frame 12, server: CertificateRequest, 150 bytes, offsets in the message:
# ->    0   1  msg_type                   0d                         13, CertificateRequest
# ->    1   3  length                     000092                     146 bytes
# ->    4   1  certificate_request_context 20                         32 bytes
# ->   37   2  extensions length          006f                       111 bytes
# ->   39   2  extension_type             000d                       13, signature_algorithms
# ->   41   2  extension_data length      0022                       34 bytes
# ->   43   2  supported_signature_algs   0020                       16 schemes
# ->   45   2                             0403                       ecdsa_secp256r1_sha256
# ->   47   2                             0503                       ecdsa_secp384r1_sha384
# ->   49   2                             0603                       ecdsa_secp521r1_sha512
# ->   51   2                             0807                       ed25519
# ->   53   2                             0808                       ed448
# ->   55   2                             0809                       rsa_pss_pss_sha256
# ->   57   2                             080a                       rsa_pss_pss_sha384
# ->   59   2                             080b                       rsa_pss_pss_sha512
# ->   61   2                             0804                       rsa_pss_rsae_sha256
# ->   63   2                             0805                       rsa_pss_rsae_sha384
# ->   65   2                             0806                       rsa_pss_rsae_sha512
# ->   67   2                             0401                       rsa_pkcs1_sha256
# ->   69   2                             0501                       rsa_pkcs1_sha384
# ->   71   2                             0601                       rsa_pkcs1_sha512
# ->   73   2                             0303                       ecdsa_sha224
# ->   75   2                             0301                       rsa_pkcs1_sha224
# ->   77   2  extension_type             002f                       47, certificate_authorities
# ->   79   2  extension_data length      0045                       69 bytes
# ->   81   2  authorities length         0043                       67 bytes
# ->   83   2  DistinguishedName length   0041                       65 bytes
# ->   85  65  DistinguishedName          303f310b..20526f6f74204341 /C=US/O=Example Trust/CN=Example Root CA
```

</details>

Output của cr3 cho thấy cả luồng xác thực sau handshake: sau Finished của client và hai NewSessionTicket, server gửi CertificateRequest, client trả Certificate, CertificateVerify và Finished, rồi server gửi hai ticket mới. Hình dưới đặt CertificateRequest trong handshake (cr1) cạnh CertificateRequest sau handshake (cr3): cùng hai extension, chỉ khác context, rỗng ở cr1 và 32 byte ngẫu nhiên ở cr3:

<p align="center">
  <img src="images/cr_tree.svg" alt="Hai khung chi tiết của Wireshark, ẩn các dòng Length và Version. cr1.pcap frame 6 với cr1.keys, trong handshake sau EncryptedExtensions: record Certificate Request với Opaque Type Application Data 23 và Content Type Handshake 22; Handshake Type Certificate Request 13; Certificate Request Context Length 0; Extensions Length 111; Extension signature_algorithms dài 34 với Signature Hash Algorithms Length 32 và danh sách 16 thuật toán thu gọn; Extension certificate_authorities dài 69, Distinguished Names Length 67, Distinguished Name Length 65, tên Example Root CA, Example Trust, US; sau đó là các record Certificate, Certificate Verify, Finished thu gọn. cr3.pcap frame 12, sau handshake khi gõ c vào s_server: cùng cấu trúc nhưng Certificate Request Context Length 32 và Certificate Request Context là 32 byte ngẫu nhiên">
</p>

<div align="center">

| Offset | Độ dài | Trường | Giá trị trong cr1 | Nghĩa |
|---:|---:|:---|:---|:---|
| 0 | 1 | `msg_type` | `0d` | certificate_request |
| 1 | 3 | `length` | `00 00 72` | Thân 114 byte |
| 4 | 1 | Độ dài `certificate_request_context` | `00` | Rỗng trong handshake; 32 byte ngẫu nhiên ở cr3 |
| 5 | 2 | Độ dài `extensions` | `00 6f` | 111 byte |
| 7 | 4 | signature_algorithms | `00 0d 00 22` | Loại 13, 34 byte |
| 11 | 2 + 32 | `supported_signature_algorithms` | `00 20`, 16 thuật toán từ `04 03` tới `03 01` | ECDSA, Ed25519, Ed448, RSA-PSS cho CertificateVerify; RSA PKCS#1 chỉ cho chữ ký trong chứng chỉ; `03 03` và `03 01` là mã kiểu TLS 1.2, byte đầu là hàm băm (3 là SHA-224), byte sau là thuật toán ký (3 là ECDSA, 1 là RSA) ([RFC 5246 mục 7.4.1.4.1](https://www.rfc-editor.org/rfc/rfc5246#section-7.4.1.4.1)), và RFC 8446 xếp chúng vào `obsolete_RESERVED` ([phụ lục B.3.1.3](https://www.rfc-editor.org/rfc/rfc8446#appendix-B.3.1.3)) |
| 45 | 4 | certificate_authorities | `00 2f 00 45` | Loại 47, 69 byte |
| 49 | 2 | Độ dài danh sách tên | `00 43` | 67 byte |
| 51 | 2 + 65 | `DistinguishedName` | `30 3f 31 0b ...` | DER của `/C=US/O=Example Trust/CN=Example Root CA` |

</div>

- **signature_algorithms quyết định client dùng được chứng chỉ nào.** Ở cr2, server chỉ nhận `rsa_pss_rsae_sha256` và `rsa_pkcs1_sha256`, mà khóa của laptop-17 là ECDSA P-256. Client không ký được nên gửi Certificate rỗng, 8 byte, và `s_server -Verify` hủy với `certificate_required` (116). Certificate rỗng và alert này ở [authentication.md](../authentication/authentication.md) mục 6.2.
- **certificate_authorities lấy từ `-CAfile` của server** ([s_server.c#L2192](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L2192)). Client nào có nhiều chứng chỉ thì dùng danh sách này để chọn chứng chỉ gửi đi.
- **OpenSSL 3.0.2 không cài oid_filters.** Bảng extension của nó không có loại 48 ([extensions.c#L122](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L122)), nên nó không gửi và không đọc extension này.
- **Client bỏ qua extension lạ trong CertificateRequest, nhưng từ chối extension nó biết mà sai thông điệp.** Ở phần cuối của lab, 16 byte đầu của CertificateRequest là `0d 00 00 78`, context rỗng `00` và độ dài khối extension `00 75`. Sau đó là `12 34 00 02 01 02`, rồi đầu của signature_algorithms `00 0d`. `s_client` không biết loại `0x1234` thì bỏ qua nó, như [RFC 8446 mục 4.3.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.3.2) bắt ([extensions.c#L487](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L487)), rồi gửi chứng chỉ và handshake xong. `s_client -serverinfo 4660` biết loại này cho ClientHello, nên trả `illegal_parameter` với lý do `bad extension` ([extensions.c#L585-L596](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L585-L596)).

## 8. Sai lầm thường gặp

1. **Nghĩ server dùng thứ tự cipher suite của mình.** OpenSSL mặc định theo thứ tự của client. Muốn server quyết thì bật `SSL_OP_CIPHER_SERVER_PREFERENCE`, tức `s_server -serverpref` (mục 3).
2. **Giới hạn nhóm khóa của server mà quên HelloRetryRequest.** Client nào chỉ gửi key share cho nhóm server không bật cũng tốn thêm một RTT. Server xử lý mọi ClientHello bằng `SSL_stateless` thì mỗi kết nối tốn thêm một RTT. `s_server -stateless` chỉ làm vậy tới handshake không trạng thái thành công đầu tiên (mục 4.4).
3. **Chạy `s_server -stateless` của OpenSSL 3.0.2 với client bật chế độ tương thích middlebox.** Client đó gửi record change_cipher_spec giữa hai ClientHello, `SSL_stateless` trả -1, và `s_server` đóng kết nối thay vì gọi lại hàm như man page cho phép. Trước handshake không trạng thái thành công đầu tiên của server, `s_client` và curl với tùy chọn mặc định báo `unexpected eof while reading`, còn `s_client -no_middlebox` thì kết nối được (mục 4.4).
4. **Coi `inappropriate fallback` là lỗi của server.** Server chỉ đặt dấu hiệu khi ClientHello nó nhận không có phiên bản nào cao hơn phiên bản server chọn. Client đã gửi TLS 1.3 mà server không thấy, nên ClientHello đã bị sửa trên đường, như relay ở mục 5.4 làm.
5. **Viết middlebox sửa session ID hay phiên bản trong ClientHello và ServerHello.** `legacy_session_id_echo` sai thì client trả `illegal_parameter`. Sửa trường không được kiểm thì transcript lệch và handshake hỏng với `bad_record_mac` (mục 2.3).
6. **Đọc alert mà không đọc lý do.** Ở mục 2.3, trong 28 ca client gửi alert, 16 ca là `illegal_parameter` (47) trên dây. Chỉ chuỗi lý do client OpenSSL in ra, như `wrong cipher returned` hay `bad key share`, cho biết trường nào sai.

## 9. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Xem từng thông điệp và alert | `openssl s_client -connect host:443 -servername host -msg` |
| Server theo thứ tự cipher suite của mình | `openssl s_server -serverpref`; thêm `-prioritize_chacha` để server chọn ChaCha20 khi client đặt nó đầu tiên |
| Đổi thứ tự cipher suite, nhóm của client | `openssl s_client -ciphersuites A:B -groups X25519:P-256` |
| Ép HelloRetryRequest | `openssl s_server -groups X25519` với `s_client -groups P-256:X25519` |
| HRR không trạng thái | `openssl s_server -stateless`, client `-no_middlebox` |
| Đòi chứng chỉ client | `openssl s_server -Verify 1 -verify_return_error -CAfile root.pem` |
| Xác thực sau handshake | `s_client -enable_pha`, gõ `c` vào `s_server` |
| Tính random của HRR | `printf HelloRetryRequest \| sha256sum` |
| Lọc HRR trong Wireshark | `tls.handshake.random == cf:21:ad:74:e5:9a:61:11:be:1d:8c:02:1e:65:b8:91:c2:a2:11:16:7a:bb:8c:5e:07:9e:09:e2:c8:a8:33:9c` |

</div>

<div align="center">

| Con số | Giá trị |
|:---|:---|
| Thân ServerHello TLS 1.3 với X25519 | 118 byte với session ID 32 byte; 86 byte với session ID rỗng; 124 byte khi có pre_shared_key |
| Extension trong ServerHello | supported_versions, key_share, pre_shared_key |
| Extension trong HelloRetryRequest | supported_versions, key_share chỉ có nhóm, cookie |
| Random của HRR | SHA-256("HelloRetryRequest") = `cf21ad74...e2c8a8339c` |
| 8 byte cuối khi hạ cấp | `44 4F 57 4E 47 52 44 01` (TLS 1.2), `... 00` (TLS 1.1 trở xuống) |
| Alert thấy trong các lab | 47 `illegal_parameter`, 110 `unsupported_extension`, 109 `missing_extension`, 50 `decode_error`, 10 `unexpected_message`, 20 `bad_record_mac`, 40 `handshake_failure`, 70 `protocol_version`, 51 `decrypt_error`, 112 `unrecognized_name`, 116 `certificate_required` |

</div>

- Client kiểm: ServerHello kết thúc ở cuối record, session ID được chép lại đúng, suite và phiên bản có trong ClientHello và hợp nhau, nén bằng 0. key_share thuộc nhóm client đã gửi key share, với khóa hợp lệ cho nhóm đó. Mỗi extension là loại client đã gửi, được phép ở ServerHello và không trùng loại.
- Server OpenSSL mặc định chọn: phiên bản cao nhất chung, suite theo thứ tự client, key share đầu tiên của client có nhóm server bật. Không có key share dùng được thì nhóm của HRR theo thứ tự server.

## 10. Nguồn tham khảo

- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018, mục 4.1 về ServerHello và HelloRetryRequest, 4.2 về extension, 4.3 về EncryptedExtensions và CertificateRequest, 4.4.1 về transcript, 4.6.2 về xác thực sau handshake, 5.1 và 5.2 về record, 6 về alert, phụ lục B.3.1.3 về mã thuật toán ký cũ. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- T. Dierks, E. Rescorla, RFC 5246, *The Transport Layer Security (TLS) Protocol Version 1.2*, 2008, mục 7.4.1.3 về ServerHello và 7.4.1.4.1 về mã thuật toán ký. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5246)
- Y. Nir, S. Josefsson, M. Pegourie-Gonnard, RFC 8422, *Elliptic Curve Cryptography (ECC) Cipher Suites for TLS Versions 1.2 and Earlier*, 2018, mục 5.4 về chữ ký trong ServerKeyExchange. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8422)
- M. Ray, A. Pironti, A. Langley, K. Bhargavan, A. Delignat-Lavaud, RFC 7627, *Transport Layer Security (TLS) Session Hash and Extended Master Secret Extension*, 2015, mục 5.1 và 5.2 về extension extended_master_secret. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7627)
- E. Rescorla, M. Ray, S. Dispensa, N. Oskov, RFC 5746, *Transport Layer Security (TLS) Renegotiation Indication Extension*, 2010, mục 3.6. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5746)
- Y. Nir, A. Langley, RFC 8439, *ChaCha20 and Poly1305 for IETF Protocols*, 2018, mục 1 về tốc độ của ChaCha20 khi không có lệnh AES. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8439)
- B. Moeller, A. Langley, RFC 7507, *TLS Fallback Signaling Cipher Suite Value (SCSV) for Preventing Protocol Downgrade Attacks*, 2015, mục 1 về việc client tự thử lại, 2 về giá trị SCSV, 3 về server, 4 về client. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7507)
- E. Rescorla, N. Modadugu, RFC 6347, *Datagram Transport Layer Security Version 1.2*, 2012, mục 4.2.1 về địa chỉ nguồn giả. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6347)
- D. Adrian và cộng sự, *Imperfect Forward Secrecy: How Diffie-Hellman Fails in Practice*, ACM CCS 2015, mục 3.2 về tấn công Logjam. [weakdh.org](https://weakdh.org/imperfect-forward-secrecy-ccs15.pdf)
- D. Eastlake 3rd, RFC 6066, *Transport Layer Security (TLS) Extensions: Extension Definitions*, 2011, mục 3 về server_name. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6066)
- S. Friedl và cộng sự, RFC 7301, *TLS Application-Layer Protocol Negotiation Extension*, 2014, mục 3.1 về đúng một giao thức, 3.2 về cách chọn. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7301)
- D. Benjamin, RFC 8740, *Using TLS 1.3 with HTTP/2*, 2020, về việc cấm xác thực sau handshake trong HTTP/2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8740)
- OpenSSL Project, *OpenSSL 3.0.2*, 2022, mã nguồn ở tag openssl-3.0.2: [ssl/statem/statem.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c), [ssl/statem/statem_clnt.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c), [ssl/statem/statem_srvr.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c), [ssl/statem/statem_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c), [ssl/statem/statem_local.h](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_local.h), [ssl/statem/extensions.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c), [ssl/statem/extensions_clnt.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c), [ssl/statem/extensions_srvr.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c), [ssl/statem/extensions_cust.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_cust.c), [ssl/record/ssl3_record.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c), [ssl/record/rec_layer_s3.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c), [ssl/s3_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c), [ssl/ssl_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c), [ssl/ssl_ciph.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_ciph.c), [ssl/t1_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c), [include/openssl/err.h.in](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/err.h.in), [include/openssl/sslerr.h](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/sslerr.h), [include/openssl/ssl.h.in](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/ssl.h.in), [apps/s_server.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c), [apps/s_client.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_client.c), [apps/lib/s_cb.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/lib/s_cb.c); và [ssl/statem/statem_clnt.c](https://github.com/openssl/openssl/blob/openssl-3.0.3/ssl/statem/statem_clnt.c) ở tag openssl-3.0.3, về bước kiểm HRR thứ hai.
- OpenSSL Project, man page bản 3.0, 2021: [openssl-s_server(1ssl)](https://www.openssl.org/docs/man3.0/man1/openssl-s_server.html), [openssl-s_client(1ssl)](https://www.openssl.org/docs/man3.0/man1/openssl-s_client.html), [SSL_stateless(3)](https://www.openssl.org/docs/man3.0/man3/SSL_stateless.html), [SSL_CTX_set_options(3)](https://www.openssl.org/docs/man3.0/man3/SSL_CTX_set_options.html), [SSL_CTX_use_serverinfo(3)](https://www.openssl.org/docs/man3.0/man3/SSL_CTX_use_serverinfo.html), [migration_guide(7)](https://www.openssl.org/docs/man3.0/man7/migration_guide.html) về TLS 1.0 và 1.1 ở security level 0.
- Linux kernel 6.8, 2024, mã nguồn [net/sched/sch_api.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_api.c), về việc tự nạp module qdisc.
