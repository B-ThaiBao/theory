# Thông điệp ClientHello (TLS ClientHello)

> Đọc sau [message.md](../message.md) và [handshake.md](../../handshake/handshake.md). Note đầu nói phần chung của mọi thông điệp handshake, note sau nói luồng của cả handshake. Note này phân tích riêng ClientHello. Mục 2 tới mục 4 đi qua từng byte của ClientHello mà curl gửi, cùng quy tắc của từng trường và từng extension. Mục 5 đổi từng thứ một trong một ClientHello viết tay để xem server OpenSSL trả gì. Mục 6 theo đường xử lý ClientHello trong source OpenSSL, và mục 7 nói dấu vân tay (fingerprint) mà ClientHello để lại.
>
> Điều đáng ngạc nhiên nhất: đổi `legacy_version` của một ClientHello viết tay thành `03 00` thì server OpenSSL trả `handshake_failure`, không phải `protocol_version` như RFC 8446 yêu cầu. Lý do là OpenSSL trả lời theo SSL 3.0, phiên bản không có alert `protocol_version` (mục 3.1). ClientHello viết tay đó dài 174 byte với năm extension, còn ClientHello của curl dài 512 byte với 13 extension, cả hai tính 4 byte header handshake.
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, OpenSSL 3.0.2 (gói Ubuntu `3.0.2-0ubuntu1.30`), curl 7.81 (gói `7.81.0-1ubuntu1.30`), g++ 11.4 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root. `tlsnet.sh` dùng `tc` netem để link WAN trễ 10 ms mỗi chiều. Lệnh `tc` đó tự nạp module `sch_netem` nếu kernel chưa nạp ([sch_api.c#L1278](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_api.c#L1278)).

## 1. Ý chính cần nắm

> ClientHello là thông điệp đầu tiên của handshake. Trong TLS 1.3, nó là thông điệp handshake duy nhất client gửi ở dạng bản rõ (plaintext), kể cả ClientHello thứ hai sau HelloRetryRequest ([RFC 8446 mục 2](https://www.rfc-editor.org/rfc/rfc8446#section-2)). Năm trường cố định giữ đúng hình dạng của TLS 1.2, để server cũ vẫn đọc được và trả lời bằng TLS 1.2, và để middlebox cũ cho qua. Trường `cipher_suites` trong số đó mang cả các suite TLS 1.3. Mọi thứ còn lại đi trong extension. `supported_versions` và `key_share` là extension mới của TLS 1.3, mang phiên bản và khóa công khai. Nhóm khóa (named group), thuật toán chữ ký, tên server và giao thức ứng dụng dùng các extension đã có từ TLS 1.2. Server OpenSSL 3.0.2 đọc ClientHello theo một thứ tự cố định, và bước kiểm hỏng đầu tiên quyết định alert. Trong các danh sách để thương lượng, như danh sách suite hay nhóm, nó bỏ qua giá trị nó không biết, miễn còn lại một giá trị dùng được. Với extension nó biết, nó chỉ kiểm phần dữ liệu mà hàm parse của extension đó đọc. Ở chín ca của mục 5, server trả kết quả khác điều RFC ghi, nên mã alert không đủ để biết lỗi thật. Khi debug, đọc lý do trong log của bên gửi alert.

- **Là gì**: thông điệp handshake loại 1, định nghĩa ở [RFC 8446 mục 4.1.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.2). Nó đi trong record bản rõ, nên người đứng giữa đường đọc được từng byte.
- **Để làm gì**: cho server biết client làm được gì, và gửi trước khóa công khai ECDHE để server tính được khóa handshake ngay khi trả lời ([handshake.md](../../handshake/handshake.md) mục 2).
- **Vì sao cần hiểu từng byte**: firewall đọc tên server trong ClientHello, công cụ giám sát tính dấu vân tay từ danh sách extension, và server bỏ cả handshake chỉ vì một byte độ dài sai. Debug được những chuyện đó thì phải biết server kiểm gì ở từng trường.

## 2. Cấu trúc ClientHello

ClientHello là một struct của [RFC 8446 mục 4.1.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.2): năm trường cố định rồi một khối extension. Trước struct đó là 4 byte header handshake ([message.md](../message.md) mục 2), và trước nữa là 5 byte header record ([message.md](../message.md) mục 2, [record.md](../../record/record.md) mục 2). Vector `<a..b>` mở đầu bằng một tiền tố độ dài đủ chứa số `b`: 1 byte khi `b` tới 255, 2 byte khi `b` tới 65535 ([RFC 8446 mục 3.4](https://www.rfc-editor.org/rfc/rfc8446#section-3.4)). Vì vậy `legacy_session_id<0..32>` và `legacy_compression_methods<1..255>` có tiền tố 1 byte, còn `cipher_suites` và `extensions` có tiền tố 2 byte. Hai số `a..b` là giới hạn độ dài tính bằng byte, không phải số phần tử: `cipher_suites<2..65534>` chứa 1 tới 32767 suite 2 byte, và 31 suite của curl chiếm 62 byte. Struct đầy đủ:

$$
\begin{aligned}
&\texttt{struct \{} \\
&\quad \texttt{uint16 legacy\_version = 0x0303;} \\
&\quad \texttt{opaque random[32];} \\
&\quad \texttt{opaque legacy\_session\_id}\langle\texttt{0..32}\rangle\texttt{;} \\
&\quad \texttt{uint16 cipher\_suites}\langle\texttt{2..65534}\rangle\texttt{;} \\
&\quad \texttt{opaque legacy\_compression\_methods}\langle\texttt{1..255}\rangle\texttt{;} \\
&\quad \texttt{Extension extensions}\langle\texttt{8..65535}\rangle\texttt{;} \\
&\texttt{\} ClientHello;} \\
&\texttt{struct \{ uint16 extension\_type; opaque extension\_data}\langle\texttt{0..65535}\rangle\texttt{; \} Extension;}
\end{aligned}
$$

Khối `extensions` có thể vắng hẳn: RFC 8446 mục 4.1.2 ghi server TLS 1.3 có thể nhận ClientHello kết thúc ngay sau `legacy_compression_methods`, từ client của các phiên bản TLS cũ. ClientHello không có `supported_versions` được hiểu là ClientHello TLS 1.2, và ngữ pháp TLS 1.2 cho khối extension dài từ 0 byte (`extensions<0..2^16-1>`, [RFC 5246 mục 7.4.1.2](https://www.rfc-editor.org/rfc/rfc5246#section-7.4.1.2)). Cận dưới 8 của struct trên chỉ áp cho ClientHello TLS 1.3. Vì vậy OpenSSL parse được cả khối vắng lẫn khối rỗng `00 00`, và đây không phải chỗ lệch RFC. Hai ca `no_ext_block` và `ext_block_empty` ở mục 5 vẫn nhận `handshake_failure`, nhưng ở bước chọn suite: server đi đường TLS 1.2, mà ClientHello viết tay chỉ có suite TLS 1.3, như ca `no_supported_versions` ở mục 4.2.

ClientHello của curl 7.81 dài 512 byte tính cả header handshake, và nằm trọn trong một record 517 byte tính cả header record. Lab dưới đây dùng `office.sh`, `tlsnet.sh` và chương trình `capture` (build từ `capture.cpp`) của [tls.md](../../tls.md) mục 3. Laptop tải trang bằng curl hai lần. Chương trình `capture` lưu các frame trên `eth0` của laptop vào `hello.pcap` cho lần đầu và `hello2.pcap` cho lần sau, còn curl ghi key log của cả hai lần vào `hello.keys`. Chương trình `hello_dump` đọc capture, lấy record đầu tiên client gửi, rồi in từng trường: offset tính từ byte đầu của record, độ dài, byte thô và giá trị đã giải mã. Mỗi tiền tố độ dài được kiểm không vượt quá cấu trúc chứa nó, như server làm.

Lab in hai dòng của curl và mười dòng key log. Output của `hello_dump` mở đầu bằng frame chở ClientHello, kể cả các option TCP, và kết thúc bằng hai dòng dấu vân tay JA3 (mục 7). Lệnh cuối chỉ in random và JA3 của lần tải thứ hai.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The laptop fetches the
# page twice with curl. The frames of each fetch are saved in hello.pcap and
# hello2.pcap, the TLS secrets of both in hello.keys; the script prints each
# line of the key log with the first bytes of the client random that names
# the connection. hello_dump then prints a ClientHello field by field. Needs
# no root:
#   unshare --user --map-root-user --net --mount bash hello.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
tls_server
: > hello.keys                                # curl appends to a key log
for pcap in hello.pcap hello2.pcap; do
    ./capture laptop:eth0 1000 $pcap & capture=$!
    sleep 0.2
    SSLKEYLOGFILE=hello.keys https https://www.example.net/index.html -o /dev/null \
        -w "curl, $pcap: HTTP %{http_code}, %{size_download} bytes\n"
    wait $capture
done
awk '!/^#/ { printf "%-32s %s...\n", $1, substr($2, 1, 16) }' hello.keys
```

```cpp
// Print the first ClientHello of a capture field by field: offset from the
// start of the record, length, raw bytes and decoded value, from the record
// header down to the content of every extension. Every length prefix is
// checked against the bytes around it, as a server does. Last, the JA3
// fingerprint of the ClientHello, computed from the parsed fields.
//   g++ -std=c++17 -O2 -Wall -Wextra hello_dump.cpp -o hello_dump -lssl -lcrypto
//   ./hello_dump hello.pcap
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;
static bytes rec;                                     // the record: 5-byte header, then the ClientHello
static size_t pos;                                    // next byte to print
static SSL* ssl;                                      // only to look up cipher suite names

static unsigned get(size_t at, size_t n) {
    unsigned v = 0;
    for (size_t i = 0; i < n; i++) v = v << 8 | rec.at(at + i);
    return v;
}

static std::string hex(size_t at, size_t n) {
    std::string s;
    char h[3];
    for (size_t i = 0; i < n; i++) snprintf(h, sizeof h, "%02x", rec.at(at + i)), s += h;
    return s;
}

static void field(int depth, const std::string& name, size_t n, const std::string& value) {
    if (pos + n > rec.size()) throw std::runtime_error(name + ": runs past the end of the record");
    std::string raw;
    if (n > 32) raw = hex(pos, 12) + "...";
    else raw = hex(pos, n < 16 ? n : 16);
    printf("%5zu %4zu  %*s%-*s %-32s %s\n", pos, n, depth * 2, "", 42 - depth * 2, name.c_str(), raw.c_str(),
           value.c_str());
    if (n > 16 && n <= 32) printf("%11s %42s %-32s\n", "", "", hex(pos + 16, n - 16).c_str());
    pos += n;
}

static unsigned number(int depth, const std::string& name, size_t n, const std::string& meaning = "") {
    unsigned v = get(pos, n);
    field(depth, name, n, std::to_string(v) + (meaning.empty() ? "" : " " + meaning));
    return v;
}

static size_t vector_end(int depth, const std::string& name, size_t prefix, size_t limit) {
    size_t n = number(depth, name + " length", prefix);
    if (pos + n > limit) throw std::runtime_error(name + ": length goes past its parent");
    return pos + n;
}

static bool grease(unsigned v) { return (v & 0x0f0f) == 0x0a0a && (v >> 8) == (v & 0xff); }

static std::string version_name(unsigned v) {
    switch (v) {
        case 0x0301: return "TLS 1.0";
        case 0x0302: return "TLS 1.1";
        case 0x0303: return "TLS 1.2";
        case 0x0304: return "TLS 1.3";
    }
    return grease(v) ? "GREASE" : "?";
}

static std::string ext_name(unsigned t) {
    switch (t) {
        case 0: return "server_name";
        case 5: return "status_request";
        case 10: return "supported_groups";
        case 11: return "ec_point_formats";
        case 13: return "signature_algorithms";
        case 16: return "application_layer_protocol_negotiation";
        case 21: return "padding";
        case 22: return "encrypt_then_mac";
        case 23: return "extended_master_secret";
        case 35: return "session_ticket";
        case 41: return "pre_shared_key";
        case 42: return "early_data";
        case 43: return "supported_versions";
        case 45: return "psk_key_exchange_modes";
        case 49: return "post_handshake_auth";
        case 50: return "signature_algorithms_cert";
        case 51: return "key_share";
        case 13172: return "next_protocol_negotiation";
        case 65281: return "renegotiation_info";
    }
    return grease(t) ? "GREASE" : "unknown";
}

static std::string group_name(unsigned g) {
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
    return grease(g) ? "GREASE" : "?";
}

static std::string sigalg_name(unsigned s) {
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
        case 0x0303: return "sha224 + ecdsa, TLS 1.2 only";
        case 0x0301: return "sha224 + rsa, TLS 1.2 only";
        case 0x0302: return "sha224 + dsa, TLS 1.2 only";
        case 0x0402: return "sha256 + dsa, TLS 1.2 only";
        case 0x0502: return "sha384 + dsa, TLS 1.2 only";
        case 0x0602: return "sha512 + dsa, TLS 1.2 only";
    }
    return grease(s) ? "GREASE" : "?";
}

static std::string suite_name(size_t at) {
    unsigned v = get(at, 2);
    if (grease(v)) return "GREASE";
    const SSL_CIPHER* c = SSL_CIPHER_find(ssl, &rec[at]);
    return c ? SSL_CIPHER_standard_name(c) : "?";
}

static std::string join(const std::vector<unsigned>& v) {
    std::string s;
    for (unsigned x : v) s += (s.empty() ? "" : "-") + std::to_string(x);
    return s;
}

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    SSL_CTX* ctx = SSL_CTX_new(TLS_method());
    ssl = SSL_new(ctx);
    std::ifstream in(argv[1], std::ios::binary);
    bytes pcap((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string frame_line;                           // the frame that starts the ClientHello
    for (size_t at = 24, num = 1; at + 16 <= pcap.size(); num++) {   // client-to-server TCP payload, in order
        size_t caplen = pcap[at + 8] | pcap[at + 9] << 8 | pcap[at + 10] << 16 | pcap[at + 11] << 24;
        const unsigned char* ip = &pcap[at + 16 + 14];
        at += 16 + caplen;
        const unsigned char* tcp = ip + (ip[0] & 15) * 4;
        size_t total = ip[2] << 8 | ip[3], header = (ip[0] & 15) * 4 + (tcp[12] >> 4) * 4;
        if (ip[9] != 6 || (tcp[2] << 8 | tcp[3]) != 443 || total <= header) continue;
        if (rec.empty()) {
            std::string options;                      // TCP options after the fixed 20 bytes
            for (const unsigned char* o = tcp + 20; o < tcp + (tcp[12] >> 4) * 4;) {
                if (*o == 1) options += " NOP", o++;
                else if (*o == 8) options += " timestamps", o += o[1];
                else options += " kind " + std::to_string(*o), o += *o == 0 ? 1 : o[1];
            }
            frame_line = "frame " + std::to_string(num) + ": " + std::to_string(caplen) + " bytes = 14 Ethernet + " +
                         std::to_string((ip[0] & 15) * 4) + " IPv4 + " + std::to_string((tcp[12] >> 4) * 4) +
                         " TCP (20 + options" + options + ") + " + std::to_string(total - header) + " TLS";
        }
        rec.insert(rec.end(), ip + header, ip + total);
    }
    if (rec.size() < 5) return 1;
    rec.resize(5 + get(3, 2));                        // the first record only

    std::vector<unsigned> suites, exts, groups, formats;
    try {
        printf("%s\n", frame_line.c_str());
        printf("%5s %4s  %-42s %-32s %s\n", "off", "len", "field", "bytes", "value");
        number(0, "record type", 1, "handshake");
        unsigned rv = get(pos, 2);
        field(0, "legacy_record_version", 2, version_name(rv));
        number(0, "record length", 2);
        number(0, "msg_type", 1, "client_hello");
        size_t end = number(0, "handshake length", 3) + pos;
        if (end != rec.size()) throw std::runtime_error("handshake length does not match the record");
        unsigned version = get(pos, 2);
        field(0, "legacy_version", 2, version_name(version));
        field(0, "random", 32, "");
        size_t sid = vector_end(0, "legacy_session_id", 1, end);
        field(0, "legacy_session_id", sid - pos, "");
        size_t cs = vector_end(0, "cipher_suites", 2, end);
        for (int i = 0; pos < cs; i++) {
            unsigned v = get(pos, 2);
            if (!grease(v)) suites.push_back(v);
            field(1, "cipher_suites[" + std::to_string(i) + "]", 2, suite_name(pos));
        }
        size_t cm = vector_end(0, "legacy_compression_methods", 1, end);
        while (pos < cm) number(1, "compression method", 1, get(pos, 1) == 0 ? "null" : "");
        size_t all = end;                             // the extension block may be absent (RFC 8446 4.1.2)
        if (pos == end) printf("%5zu %4d  no extension block\n", pos, 0);
        else all = vector_end(0, "extensions", 2, end);
        while (pos < all) {
            unsigned type = get(pos, 2);
            if (!grease(type)) exts.push_back(type);
            field(1, "extension_type", 2, std::to_string(type) + " " + ext_name(type));
            size_t e = vector_end(1, "extension_data", 2, all);
            switch (type) {
                case 0: {
                    size_t list = vector_end(2, "server_name_list", 2, e);
                    while (pos < list) {
                        number(3, "name_type", 1, "host_name");
                        size_t name = vector_end(3, "host_name", 2, list);
                        field(3, "host_name", name - pos, std::string(rec.begin() + pos, rec.begin() + name));
                    }
                    break;
                }
                case 11: {
                    size_t list = vector_end(2, "ec_point_format_list", 1, e);
                    const char* names[] = {"uncompressed", "ansiX962_compressed_prime", "ansiX962_compressed_char2"};
                    while (pos < list) {
                        unsigned f = get(pos, 1);
                        formats.push_back(f);
                        number(3, "ec_point_format", 1, f < 3 ? names[f] : "?");
                    }
                    break;
                }
                case 10: {
                    size_t list = vector_end(2, "named_group_list", 2, e);
                    while (pos < list) {
                        unsigned g = get(pos, 2);
                        if (!grease(g)) groups.push_back(g);
                        field(3, "named_group", 2, group_name(g));
                    }
                    break;
                }
                case 13:
                case 50: {
                    size_t list = vector_end(2, "supported_signature_algorithms", 2, e);
                    while (pos < list) field(3, "signature_scheme", 2, sigalg_name(get(pos, 2)));
                    break;
                }
                case 16: {
                    size_t list = vector_end(2, "protocol_name_list", 2, e);
                    while (pos < list) {
                        size_t name = vector_end(3, "protocol_name", 1, list);
                        field(3, "protocol_name", name - pos, std::string(rec.begin() + pos, rec.begin() + name));
                    }
                    break;
                }
                case 43: {
                    size_t list = vector_end(2, "versions", 1, e);
                    while (pos < list) field(3, "version", 2, version_name(get(pos, 2)));
                    break;
                }
                case 45: {
                    size_t list = vector_end(2, "ke_modes", 1, e);
                    while (pos < list) number(3, "ke_mode", 1, get(pos, 1) == 1 ? "psk_dhe_ke" : "psk_ke");
                    break;
                }
                case 51: {
                    size_t list = vector_end(2, "client_shares", 2, e);
                    while (pos < list) {
                        field(3, "group", 2, group_name(get(pos, 2)));
                        size_t key = vector_end(3, "key_exchange", 2, list);
                        field(3, "key_exchange", key - pos, "public key");
                    }
                    break;
                }
                default:
                    if (e > pos) {
                        bool zero = true;
                        for (size_t i = pos; i < e; i++) zero &= rec[i] == 0;
                        field(2, "data", e - pos, zero ? "all zero" : "");
                    }
            }
            if (pos != e) throw std::runtime_error("extension content does not fill extension_data");
        }
        if (pos != end) throw std::runtime_error("bytes left after the extensions");
    } catch (const std::exception& err) {
        printf("parse error at offset %zu: %s\n", pos, err.what());
        return 1;
    }
    std::string ja3 = std::to_string(get(9, 2)) + "," + join(suites) + "," + join(exts) + "," + join(groups) + "," +
                      join(formats);
    unsigned char md[16];
    EVP_Digest(ja3.data(), ja3.size(), md, nullptr, EVP_md5(), nullptr);
    std::string hash;
    char h[3];
    for (unsigned char c : md) snprintf(h, sizeof h, "%02x", c), hash += h;
    printf("%zu cipher suites, %zu extensions\n", suites.size(), exts.size());
    printf("JA3 string %s\nJA3 hash   %s\n", ja3.c_str(), hash.c_str());
    SSL_free(ssl);
    SSL_CTX_free(ctx);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra hello_dump.cpp -o hello_dump -lssl -lcrypto
unshare --user --map-root-user --net --mount bash hello.sh
# -> curl, hello.pcap: HTTP 200, 17 bytes
# -> curl, hello2.pcap: HTTP 200, 17 bytes
# -> SERVER_HANDSHAKE_TRAFFIC_SECRET  2a49e78be87c1352...
# -> EXPORTER_SECRET                  2a49e78be87c1352...
# -> SERVER_TRAFFIC_SECRET_0          2a49e78be87c1352...
# -> CLIENT_HANDSHAKE_TRAFFIC_SECRET  2a49e78be87c1352...
# -> CLIENT_TRAFFIC_SECRET_0          2a49e78be87c1352...
# -> SERVER_HANDSHAKE_TRAFFIC_SECRET  205103c725e719ba...
# -> EXPORTER_SECRET                  205103c725e719ba...
# -> SERVER_TRAFFIC_SECRET_0          205103c725e719ba...
# -> CLIENT_HANDSHAKE_TRAFFIC_SECRET  205103c725e719ba...
# -> CLIENT_TRAFFIC_SECRET_0          205103c725e719ba...
./hello_dump hello.pcap
# -> frame 4: 583 bytes = 14 Ethernet + 20 IPv4 + 32 TCP (20 + options NOP NOP timestamps) + 517 TLS
# ->   off  len  field                                      bytes                            value
# ->     0    1  record type                                16                               22 handshake
# ->     1    2  legacy_record_version                      0301                             TLS 1.0
# ->     3    2  record length                              0200                             512
# ->     5    1  msg_type                                   01                               1 client_hello
# ->     6    3  handshake length                           0001fc                           508
# ->     9    2  legacy_version                             0303                             TLS 1.2
# ->    11   32  random                                     2a49e78be87c13520328f3aca0e4bae3 
# ->                                                        f8e637320431a8b24bc39f0338e466cb
# ->    43    1  legacy_session_id length                   20                               32
# ->    44   32  legacy_session_id                          4940bbebc3b7136f5b1b865b5634b441 
# ->                                                        cf3e573666c0b833f680205f15d811c0
# ->    76    2  cipher_suites length                       003e                             62
# ->    78    2    cipher_suites[0]                         1302                             TLS_AES_256_GCM_SHA384
# ->    80    2    cipher_suites[1]                         1303                             TLS_CHACHA20_POLY1305_SHA256
# ->    82    2    cipher_suites[2]                         1301                             TLS_AES_128_GCM_SHA256
# ->    84    2    cipher_suites[3]                         c02c                             TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384
# ->    86    2    cipher_suites[4]                         c030                             TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384
# ->    88    2    cipher_suites[5]                         009f                             TLS_DHE_RSA_WITH_AES_256_GCM_SHA384
# ->    90    2    cipher_suites[6]                         cca9                             TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256
# ->    92    2    cipher_suites[7]                         cca8                             TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256
# ->    94    2    cipher_suites[8]                         ccaa                             TLS_DHE_RSA_WITH_CHACHA20_POLY1305_SHA256
# ->    96    2    cipher_suites[9]                         c02b                             TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256
# ->    98    2    cipher_suites[10]                        c02f                             TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256
# ->   100    2    cipher_suites[11]                        009e                             TLS_DHE_RSA_WITH_AES_128_GCM_SHA256
# ->   102    2    cipher_suites[12]                        c024                             TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA384
# ->   104    2    cipher_suites[13]                        c028                             TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA384
# ->   106    2    cipher_suites[14]                        006b                             TLS_DHE_RSA_WITH_AES_256_CBC_SHA256
# ->   108    2    cipher_suites[15]                        c023                             TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256
# ->   110    2    cipher_suites[16]                        c027                             TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA256
# ->   112    2    cipher_suites[17]                        0067                             TLS_DHE_RSA_WITH_AES_128_CBC_SHA256
# ->   114    2    cipher_suites[18]                        c00a                             TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA
# ->   116    2    cipher_suites[19]                        c014                             TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA
# ->   118    2    cipher_suites[20]                        0039                             TLS_DHE_RSA_WITH_AES_256_CBC_SHA
# ->   120    2    cipher_suites[21]                        c009                             TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA
# ->   122    2    cipher_suites[22]                        c013                             TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA
# ->   124    2    cipher_suites[23]                        0033                             TLS_DHE_RSA_WITH_AES_128_CBC_SHA
# ->   126    2    cipher_suites[24]                        009d                             TLS_RSA_WITH_AES_256_GCM_SHA384
# ->   128    2    cipher_suites[25]                        009c                             TLS_RSA_WITH_AES_128_GCM_SHA256
# ->   130    2    cipher_suites[26]                        003d                             TLS_RSA_WITH_AES_256_CBC_SHA256
# ->   132    2    cipher_suites[27]                        003c                             TLS_RSA_WITH_AES_128_CBC_SHA256
# ->   134    2    cipher_suites[28]                        0035                             TLS_RSA_WITH_AES_256_CBC_SHA
# ->   136    2    cipher_suites[29]                        002f                             TLS_RSA_WITH_AES_128_CBC_SHA
# ->   138    2    cipher_suites[30]                        00ff                             TLS_EMPTY_RENEGOTIATION_INFO_SCSV
# ->   140    1  legacy_compression_methods length          01                               1
# ->   141    1    compression method                       00                               0 null
# ->   142    2  extensions length                          0175                             373
# ->   144    2    extension_type                           0000                             0 server_name
# ->   146    2    extension_data length                    0014                             20
# ->   148    2      server_name_list length                0012                             18
# ->   150    1        name_type                            00                               0 host_name
# ->   151    2        host_name length                     000f                             15
# ->   153   15        host_name                            7777772e6578616d706c652e6e6574   www.example.net
# ->   168    2    extension_type                           000b                             11 ec_point_formats
# ->   170    2    extension_data length                    0004                             4
# ->   172    1      ec_point_format_list length            03                               3
# ->   173    1        ec_point_format                      00                               0 uncompressed
# ->   174    1        ec_point_format                      01                               1 ansiX962_compressed_prime
# ->   175    1        ec_point_format                      02                               2 ansiX962_compressed_char2
# ->   176    2    extension_type                           000a                             10 supported_groups
# ->   178    2    extension_data length                    0016                             22
# ->   180    2      named_group_list length                0014                             20
# ->   182    2        named_group                          001d                             x25519
# ->   184    2        named_group                          0017                             secp256r1
# ->   186    2        named_group                          001e                             x448
# ->   188    2        named_group                          0019                             secp521r1
# ->   190    2        named_group                          0018                             secp384r1
# ->   192    2        named_group                          0100                             ffdhe2048
# ->   194    2        named_group                          0101                             ffdhe3072
# ->   196    2        named_group                          0102                             ffdhe4096
# ->   198    2        named_group                          0103                             ffdhe6144
# ->   200    2        named_group                          0104                             ffdhe8192
# ->   202    2    extension_type                           3374                             13172 next_protocol_negotiation
# ->   204    2    extension_data length                    0000                             0
# ->   206    2    extension_type                           0010                             16 application_layer_protocol_negotiation
# ->   208    2    extension_data length                    000e                             14
# ->   210    2      protocol_name_list length              000c                             12
# ->   212    1        protocol_name length                 02                               2
# ->   213    2        protocol_name                        6832                             h2
# ->   215    1        protocol_name length                 08                               8
# ->   216    8        protocol_name                        687474702f312e31                 http/1.1
# ->   224    2    extension_type                           0016                             22 encrypt_then_mac
# ->   226    2    extension_data length                    0000                             0
# ->   228    2    extension_type                           0017                             23 extended_master_secret
# ->   230    2    extension_data length                    0000                             0
# ->   232    2    extension_type                           0031                             49 post_handshake_auth
# ->   234    2    extension_data length                    0000                             0
# ->   236    2    extension_type                           000d                             13 signature_algorithms
# ->   238    2    extension_data length                    002a                             42
# ->   240    2      supported_signature_algorithms length  0028                             40
# ->   242    2        signature_scheme                     0403                             ecdsa_secp256r1_sha256
# ->   244    2        signature_scheme                     0503                             ecdsa_secp384r1_sha384
# ->   246    2        signature_scheme                     0603                             ecdsa_secp521r1_sha512
# ->   248    2        signature_scheme                     0807                             ed25519
# ->   250    2        signature_scheme                     0808                             ed448
# ->   252    2        signature_scheme                     0809                             rsa_pss_pss_sha256
# ->   254    2        signature_scheme                     080a                             rsa_pss_pss_sha384
# ->   256    2        signature_scheme                     080b                             rsa_pss_pss_sha512
# ->   258    2        signature_scheme                     0804                             rsa_pss_rsae_sha256
# ->   260    2        signature_scheme                     0805                             rsa_pss_rsae_sha384
# ->   262    2        signature_scheme                     0806                             rsa_pss_rsae_sha512
# ->   264    2        signature_scheme                     0401                             rsa_pkcs1_sha256
# ->   266    2        signature_scheme                     0501                             rsa_pkcs1_sha384
# ->   268    2        signature_scheme                     0601                             rsa_pkcs1_sha512
# ->   270    2        signature_scheme                     0303                             sha224 + ecdsa, TLS 1.2 only
# ->   272    2        signature_scheme                     0301                             sha224 + rsa, TLS 1.2 only
# ->   274    2        signature_scheme                     0302                             sha224 + dsa, TLS 1.2 only
# ->   276    2        signature_scheme                     0402                             sha256 + dsa, TLS 1.2 only
# ->   278    2        signature_scheme                     0502                             sha384 + dsa, TLS 1.2 only
# ->   280    2        signature_scheme                     0602                             sha512 + dsa, TLS 1.2 only
# ->   282    2    extension_type                           002b                             43 supported_versions
# ->   284    2    extension_data length                    0005                             5
# ->   286    1      versions length                        04                               4
# ->   287    2        version                              0304                             TLS 1.3
# ->   289    2        version                              0303                             TLS 1.2
# ->   291    2    extension_type                           002d                             45 psk_key_exchange_modes
# ->   293    2    extension_data length                    0002                             2
# ->   295    1      ke_modes length                        01                               1
# ->   296    1        ke_mode                              01                               1 psk_dhe_ke
# ->   297    2    extension_type                           0033                             51 key_share
# ->   299    2    extension_data length                    0026                             38
# ->   301    2      client_shares length                   0024                             36
# ->   303    2        group                                001d                             x25519
# ->   305    2        key_exchange length                  0020                             32
# ->   307   32        key_exchange                         9b7b6efdc1756f3e82f100ddc54b209a public key
# ->                                                        01fa4071bdaeadbb843d3a7d64b79a30
# ->   339    2    extension_type                           0015                             21 padding
# ->   341    2    extension_data length                    00ae                             174
# ->   343  174      data                                   000000000000000000000000...      all zero
# -> 31 cipher suites, 13 extensions
# -> JA3 string 771,4866-4867-4865-49196-49200-159-52393-52392-52394-49195-49199-158-49188-49192-107-49187-49191-103-49162-49172-57-49161-49171-51-157-156-61-60-53-47-255,0-11-10-13172-16-22-23-49-13-43-45-51-21,29-23-30-25-24-256-257-258-259-260,0-1-2
# -> JA3 hash   4ea056e63b7910cbf543f0c095064dfe
./hello_dump hello2.pcap | sed -n -e 's/^ *11 *32 *random *\([0-9a-f]\{16\}\).*/random of hello2.pcap: \1.../p' -e '/^JA3 hash/p'
# -> random of hello2.pcap: 205103c725e719ba...
# -> JA3 hash   4ea056e63b7910cbf543f0c095064dfe
```

</details>

Hình dưới gom output của `hello_dump` thành từng khối, với offset và độ dài:

<p align="center">
  <img src="images/hello_layout.svg" alt="Sơ đồ ClientHello của curl 7.81, frame 4 của hello.pcap, record 517 byte. Header record 5 byte: 16 là loại 22, 03 01 là TLS 1.0, 02 00 là độ dài 512. Header handshake 4 byte: 01 là client_hello, 00 01 fc là độ dài 508. Thân ClientHello 508 byte gồm các trường cố định, mỗi trường có offset và độ dài tính bằng byte: legacy_version ở offset 9 dài 2, giá trị 03 03; random ở 11 dài 32; legacy_session_id ở 43 dài 1 cộng 32; cipher_suites ở 76 dài 2 cộng 62, 31 suite; legacy_compression_methods ở 140 dài 1 cộng 1, giá trị null; extensions ở 142 dài 2 cộng 373. Mười ba extension theo thứ tự trên dây: server_name ở 144 với www.example.net, ec_point_formats ở 168, supported_groups ở 176 với 10 nhóm, next_protocol_negotiation ở 202 rỗng, alpn ở 206 với h2 và http/1.1, encrypt_then_mac ở 224, extended_master_secret ở 228, post_handshake_auth ở 232, signature_algorithms ở 236 với 20 thuật toán, supported_versions ở 282 với 03 04 và 03 03, psk_key_exchange_modes ở 291, key_share ở 297 với x25519 và khóa 32 byte, padding ở 339 với 174 byte 0. Màu phân vai: header, trường cố định, thương lượng TLS 1.3, lộ tên và giao thức, chỉ dùng ở TLS 1.2, padding">
</p>

<div align="center">

| Trường | Offset (byte) | Độ dài (byte) | Giá trị | Ý nghĩa | Server kiểm gì |
|:---|---:|---:|:---|:---|:---|
| Loại record | 0 | 1 | `16` | loại 22, handshake | Là 22. Trước khi chọn phiên bản, record loại khác bị trả `unexpected_message` ([message.md](../message.md) mục 5.2) |
| `legacy_record_version` | 1 | 2 | `03 01` | TLS 1.0, [RFC 8446 mục 5.1](https://www.rfc-editor.org/rfc/rfc8446#section-5.1) cho phép ở ClientHello đầu | OpenSSL đòi byte đầu là `03`, sai thì đóng kết nối mà không gửi alert ([ssl3_record.c dòng 336-356](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L336-L356)). RFC 8446 mục 5.1 bắt bỏ qua trường này, còn phụ lục D.5 chỉ khuyên từ chối version dưới `03 00`, nên từ chối `04 01` là lệch RFC (mục 5) |
| Độ dài record | 3 | 2 | `02 00` | 512 byte sau header record | Tối đa $2^{14}$ byte, quá thì `record_overflow` ([message.md](../message.md) mục 3.3) |
| `msg_type` | 5 | 1 | `01` | client_hello | Đúng thông điệp mong đợi ([message.md](../message.md) mục 5) |
| Độ dài handshake | 6 | 3 | `00 01 fc` | 508 = 512 - 4 | Ghép đủ thông điệp trước khi đọc ([message.md](../message.md) mục 3) |
| `legacy_version` | 9 | 2 | `03 03` | TLS 1.2 | Có `supported_versions` thì chỉ cần lớn hơn `03 00` (mục 3.1) |
| `random` | 11 | 32 | 32 byte ngẫu nhiên | Đầu vào của key schedule | Không kiểm (mục 3.2) |
| `legacy_session_id` | 43 | 1 + 32 | 32 byte ngẫu nhiên | Chế độ tương thích middlebox | Tối đa 32 byte, quá thì `decode_error` (mục 3.3) |
| `cipher_suites` | 76 | 2 + 62 | 31 suite | Thuật toán mã hóa, xếp theo ưu tiên của client | Không rỗng, độ dài chẵn, có suite chung (mục 3.4) |
| `legacy_compression_methods` | 140 | 1 + 1 | `00` | null | Có `00`, và TLS 1.3 thì đúng một byte (mục 3.5) |
| `extensions` | 142 | 2 + 373 | 13 extension | Phiên bản, khóa và mọi lựa chọn khác (mục 4) | Header từng extension, rồi nội dung (mục 4, mục 6) |

</div>

Các con số trong output khớp nhau và khớp với key log:

- **373 byte extension** là tổng của 13 extension. Mỗi extension tính 4 byte header cộng dữ liệu: $24 + 8 + 26 + 4 + 18 + 4 + 4 + 4 + 46 + 9 + 6 + 42 + 178 = 373$.
- **508 byte thân** gồm $2 + 32 + 33 + 64 + 2$ byte trường cố định, 2 byte độ dài khối extension, và 373 byte extension.
- **Frame 4 dài 583 byte**, theo dòng đầu của output: 14 byte Ethernet, 20 byte IPv4, 32 byte TCP, rồi 517 byte TLS. Header TCP gồm 20 byte cố định và 12 byte option: hai NOP và một timestamps. 517 byte TLS là 5 byte header record và 512 byte ClientHello.
- **Random đặt tên cho kết nối trong key log.** Năm dòng đầu của `hello.keys` có trường thứ hai bắt đầu bằng `2a49e78be87c1352`, đúng 8 byte đầu của random ở offset 11 ([key-schedule.md](../../key-schedule/key-schedule.md) mục 5). Năm dòng sau thuộc lần tải thứ hai, với random `205103c725e719ba`. Random đổi theo mỗi kết nối, còn JA3 của hai lần là một (mục 7).

## 3. Các trường cố định

Năm trường cố định là phần của ClientHello TLS 1.2 mà TLS 1.3 giữ nguyên hình dạng. Mỗi mục dưới đây nêu quy tắc của RFC 8446, chỗ server OpenSSL kiểm, và ca lỗi chạy thật ở mục 5.

Mục 5 dựng bằng tay một ClientHello TLS 1.3 hợp lệ, gọi là `valid`. Nó dài 174 byte tính cả header handshake, gồm ba suite TLS 1.3, tên `www.example.net`, chỉ nhóm x25519 với một khóa X25519, và hai thuật toán chữ ký. Phần lớn ca, như `legacy_version_0300`, là `valid` đổi đúng một trường. Các ca `tls12_*` bỏ `supported_versions` và thêm các extension TLS 1.2 của curl, nên server đi đường TLS 1.2 (mục 4.7). Chương trình `craft` ở mục 5 gửi từng ca tới `s_server`, rồi in độ dài ClientHello và câu trả lời: ServerHello, HelloRetryRequest hay alert. Chữ `echoed` nghĩa là ServerHello chép lại đúng session ID client gửi. Dưới mỗi alert là dòng `server:`, lý do server ghi trong log: tên hàm OpenSSL, chuỗi lý do, file và dòng.

Server OpenSSL kiểm ClientHello theo năm bước cố định, mô tả đầy đủ ở mục 6. Bước 1 tách các trường theo tiền tố độ dài. Bước 2 gom extension, kiểm header, extension chỉ dành cho DTLS, lặp loại và vị trí `pre_shared_key`. Bước 3 chọn phiên bản bằng cách đọc riêng `supported_versions` trước mọi extension khác, rồi kiểm danh sách suite, chọn suite TLS 1.3, kiểm nén và parse từng extension. Bước 4 chọn suite TLS 1.2 và thuật toán chữ ký. Bước 5, lúc dựng ServerHello, tính bí mật chung ECDHE. Bước kiểm hỏng đầu tiên quyết định alert.

### 3.1. legacy_version

[RFC 8446 mục 4.1.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.2) yêu cầu client TLS 1.3 đặt trường này là `03 03`, tức TLS 1.2. Lý do là lỗi version intolerance: nhiều server cũ từ chối thẳng một ClientHello có số phiên bản cao hơn số chúng biết. Phiên bản thật nằm trong `supported_versions` (mục 4.2). Khi extension đó có mặt, server không được dùng `legacy_version` để chọn phiên bản ([RFC 8446 mục 4.2.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.1)). [Phụ lục D.5](https://www.rfc-editor.org/rfc/rfc8446#appendix-D.5) thêm một điều: server nhận `legacy_version` bằng `03 00` phải hủy handshake với alert `protocol_version`.

OpenSSL chọn phiên bản đúng theo các quy tắc trên, trong [`ssl_choose_server_version`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1747-L1882). Có `supported_versions` thì hàm này chỉ kiểm `legacy_version` lớn hơn SSL 3.0 ([dòng 1814-1824](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1814-L1824)). Không có thì hàm này dùng `legacy_version`, nhưng hạ xuống tối đa TLS 1.2 ([dòng 1855-1860](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1855-L1860)). Riêng alert gửi cho `03 00` thì lệch RFC, như ca `legacy_version_0300` dưới đây. `ssl_choose_server_version` không tự gửi alert. Nó trả một mã lý do, như `bad legacy version`, và `tls_early_post_process_client_hello` gửi alert ở `statem_srvr.c` [dòng 1657](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1657). Vì vậy log chỉ tới dòng đó.

- `legacy_version_0301`: server vẫn trả ServerHello TLS 1.3, vì `03 01` lớn hơn SSL 3.0 và phiên bản được chọn theo `supported_versions`.
- `tls12_legacy_0304`: ClientHello TLS 1.2 của mục 4.7, không có `supported_versions`, với `legacy_version` là `03 04`. Server hạ xuống và chọn TLS 1.2.
- `legacy_version_0300`: log của server ghi `bad legacy version` ở `statem_srvr.c:1657`, đúng lệnh `SSLfatal(s, SSL_AD_PROTOCOL_VERSION, ...)`. Vậy mà alert trên dây là `handshake_failure` (40).

Lý do nằm ở hai chỗ. Ngay trước lệnh đó, [dòng 1653-1656](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1653-L1656) đặt phiên bản của kết nối bằng `legacy_version` của client, tức SSL 3.0, để trả lời bằng phiên bản client hiểu. Rồi [`ssl3_send_alert`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_msg.c#L43-L52) đổi mã:

```c
    if (s->version == SSL3_VERSION && desc == SSL_AD_PROTOCOL_VERSION)
        desc = SSL_AD_HANDSHAKE_FAILURE; /* SSL 3.0 does not have
                                          * protocol_version alerts */
```

> Mã alert nhận được không phải lúc nào cũng là mã RFC ghi. Khi debug, đọc lý do trong log của bên gửi alert, như dòng `server:` dưới mỗi alert ở mục 5.

### 3.2. random

[RFC 8446 mục 4.1.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.2) chỉ đòi 32 byte từ một bộ sinh số ngẫu nhiên an toàn. Random là bản rõ. Nó đi vào transcript, nên mọi khóa của kết nối phụ thuộc vào nó ([key-schedule.md](../../key-schedule/key-schedule.md) mục 3). Trong TLS 1.2 nó còn đi thẳng vào master secret ([RFC 5246 mục 8.1](https://www.rfc-editor.org/rfc/rfc5246#section-8.1)).

Server không kiểm được random có ngẫu nhiên hay không, và OpenSSL chỉ chép nó vào `s->s3.client_random` ([dòng 1620-1621](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1620-L1621)). Ca `random_zero` gửi 32 byte số 0 và vẫn nhận ServerHello. Random toàn 0 không làm lộ khóa, vì bí mật của khóa TLS 1.3 đến từ ECDHE ([RFC 8446 mục 7.1](https://www.rfc-editor.org/rfc/rfc8446#section-7.1)). Rủi ro thật nằm ở bộ sinh số. Bộ sinh hỏng thì kẻ tấn công có thể suy ra trạng thái của nó từ random công khai, rồi đoán được khóa sinh từ cùng bộ đó ([RFC 8446 phụ lục C.1](https://www.rfc-editor.org/rfc/rfc8446#appendix-C.1)).

### 3.3. legacy_session_id

[RFC 8446 mục 4.1.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.2) cho trường này ba nhánh, và độ dài tối đa 32 byte:

1. Client còn giữ session ID do một server TLS 1.2 trở xuống cấp thì nên gửi lại ID đó. Server chỉ có TLS 1.2 nhờ vậy nối lại được phiên (session resumption).
2. Ở chế độ tương thích middlebox (middlebox compatibility mode, [RFC 8446 phụ lục D.4](https://www.rfc-editor.org/rfc/rfc8446#appendix-D.4)), client không có phiên như vậy phải sinh một giá trị mới 32 byte.
3. Ngoài hai trường hợp đó, trường này rỗng.

TLS 1.3 nối lại phiên bằng PSK ([resumption.md](../../resumption/resumption.md) mục 3), không bằng trường này. Server TLS 1.3 chép nguyên giá trị nhận được vào ServerHello ([server-hello.md](../server-hello/server-hello.md) mục 2.2), để handshake TLS 1.3 trông giống một lần nối lại phiên TLS 1.2 và middlebox cho qua (RFC 8446 phụ lục D.4). Trong TLS 1.2, server chép lại session ID của client nghĩa là đồng ý nối lại phiên đó, và ngay sau ServerHello là Change Cipher Spec ([RFC 5246 mục 7.3](https://www.rfc-editor.org/rfc/rfc5246#section-7.3)). Server TLS 1.3 cũng gửi một record Change Cipher Spec giả ở đúng chỗ đó.

OpenSSL đọc trường này bằng `PACKET_copy_all` với giới hạn 32 byte, và trả `decode_error` khi quá ([dòng 1505-1512](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1505-L1512)). Với TLS 1.3, nó giữ giá trị để chép lại ([dòng 1806-1810](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1806-L1810)).

- `valid`: ServerHello chép lại đúng 32 byte client gửi, chương trình in `echoed` sau khi so từng byte.
- `session_id_empty`: ClientHello ngắn đi đúng 32 byte, còn 142 byte, và ServerHello chép lại 0 byte.
- `session_id_33`: `decode_error`, log ghi `length mismatch` ở `statem_srvr.c:1510`.

Lab dưới đây cho thấy nhánh 1 với client OpenSSL. Web server chỉ nói TLS 1.2 và nối lại phiên bằng session ID, không bằng ticket. `openssl s_client` kết nối một lần và lưu phiên, rồi kết nối lại với phiên đó.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The web server speaks
# only TLS 1.2 and resumes sessions by session ID, without tickets. openssl
# s_client connects once and saves the session, then connects again with it.
# The second ClientHello still offers TLS 1.3, and carries in
# legacy_session_id the session ID the server gave the first time. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash sessid.sh
. ./office.sh
. ./tlsnet.sh
tls_server -tls1_2 -no_ticket
client() {                                    # client S_CLIENT_OPTIONS: s_client on the laptop, no input
    ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile /run/tls/root.pem "$@" < /dev/null 2>&1
}
client -sess_out /run/tls/session.pem | sed -n 's/^ *Session-ID: \(.*\)/connection 1, session ID from the server: \1/p'
out=$(client -sess_in /run/tls/session.pem -trace)
echo "$out" | sed -n 's/^ *session_id (len=32): \(.*\)/connection 2, legacy_session_id sent:    \1/p' | head -1
echo "$out" | grep -m1 -A2 'extension_type=supported_versions' | paste -s -d ' ' | tr -s ' ' |
    sed 's/^ extension_type=supported_versions(43), length=5 /connection 2, supported_versions sent: /'
echo "$out" | sed -n 's/^\(Reused\|New\), \(TLSv1.[23]\), .*/connection 2, result: \1 session, \2/p'
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash sessid.sh
# -> connection 1, session ID from the server: 7FDD49563A34C3EB3A380A2113E459E58BB3E632796543EF72B4E0CEC37CCA3F
# -> connection 2, legacy_session_id sent:    7FDD49563A34C3EB3A380A2113E459E58BB3E632796543EF72B4E0CEC37CCA3F
# -> connection 2, supported_versions sent: TLS 1.3 (772) TLS 1.2 (771)
# -> connection 2, result: Reused session, TLSv1.2
```

</details>

ClientHello thứ hai vẫn đề nghị TLS 1.3, nhưng `legacy_session_id` mang đúng 32 byte server đã cấp lần đầu. Server chọn TLS 1.2 và nối lại phiên cũ.

### 3.4. cipher_suites

`cipher_suites` là danh sách mã suite, mỗi mã 2 byte, xếp từ suite client muốn nhất tới suite client ít muốn nhất ([RFC 8446 mục 4.1.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.2)). Suite nào server không biết hay không muốn dùng thì server phải bỏ qua, không được báo lỗi. curl gửi ba loại mã:

- **3 suite TLS 1.3**, `13 02`, `13 03`, `13 01`. Một suite TLS 1.3 chỉ chọn AEAD và hàm băm dùng trong [HKDF](../../../../../security/kdf/hkdf/hkdf.md), hàm dẫn xuất khóa của key schedule ([RFC 8446 phụ lục B.4](https://www.rfc-editor.org/rfc/rfc8446#appendix-B.4), [key-schedule.md](../../key-schedule/key-schedule.md) mục 2). Trao đổi khóa và chữ ký thương lượng riêng, trong `supported_groups` và `signature_algorithms`.
- **27 suite TLS 1.2**, như `c0 2c` là TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384. Một suite TLS 1.2 chọn trao đổi khóa (kèm loại chứng chỉ), mã hóa, MAC và PRF ([RFC 5246 mục 7.4.1.2](https://www.rfc-editor.org/rfc/rfc5246#section-7.4.1.2)). Suite AEAD như `c0 2c` không có MAC riêng, và `SHA384` là hàm băm của PRF ([RFC 5289 mục 3.2](https://www.rfc-editor.org/rfc/rfc5289#section-3.2)). Khi đã chọn TLS 1.3, server bỏ qua chúng.
- **`00 ff`, TLS_EMPTY_RENEGOTIATION_INFO_SCSV.** Đây không phải suite thật mà là một tín hiệu (signaling cipher suite value, SCSV). Renegotiation là làm lại handshake ngay trong một kết nối TLS 1.2 đang chạy. Renegotiation an toàn (secure renegotiation) gắn handshake mới với Finished của handshake trước. SCSV này báo client hỗ trợ cơ chế đó ([RFC 5746 mục 3.3](https://www.rfc-editor.org/rfc/rfc5746#section-3.3)). Khi chọn TLS 1.2, server đáp bằng extension `renegotiation_info` rỗng (mục 4.7). TLS 1.3 không có renegotiation nên bỏ qua nó.

curl không gửi tín hiệu thứ hai, nhưng server vẫn kiểm nó:

- **`56 00`, TLS_FALLBACK_SCSV.** Client đặt nó khi tự thử lại với phiên bản thấp hơn sau một lần kết nối hỏng ([RFC 7507 mục 4](https://www.rfc-editor.org/rfc/rfc7507#section-4)). ClientHello mang SCSV này mà phiên bản client đề nghị thấp hơn phiên bản cao nhất server hỗ trợ thì server trả `inappropriate_fallback` (86) ([RFC 7507 mục 3](https://www.rfc-editor.org/rfc/rfc7507#section-3)). Chống hạ cấp (downgrade protection) của TLS 1.3 nằm ở [server-hello.md](../server-hello/server-hello.md) mục 5.

OpenSSL kiểm danh sách trước khi chọn. Danh sách rỗng là `illegal_parameter`, độ dài lẻ là `decode_error` ([`ssl_cache_cipherlist`, dòng 5565-5579](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c#L5565-L5579)). Rồi nó xử lý các SCSV, đã được tách khỏi danh sách suite thật ([statem_srvr.c dòng 1707-1734](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1707-L1734)). TLS_FALLBACK_SCSV được kiểm ở [dòng 1720-1731](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1720-L1731). Với TLS 1.3, server chọn suite ngay sau khi chọn phiên bản, trước khi parse các extension khác, và trả `handshake_failure` khi không có suite chung ([dòng 1736-1756](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1736-L1756)). Phiên bản đã có từ trước, vì `ssl_choose_server_version` đọc riêng `supported_versions` (mục 3.1, mục 6).

**Mặc định OpenSSL chọn theo thứ tự của client**, trừ khi server bật `-serverpref` ([server-hello.md](../server-hello/server-hello.md) mục 3). `valid` gửi `13 01, 13 02, 13 03` và server chọn `13 01`, dù danh sách mặc định của server đặt TLS_AES_256_GCM_SHA384 lên đầu ([`TLS_DEFAULT_CIPHERSUITES`](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/ssl.h.in#L198-L200)). `suites_1303_first` đặt ChaCha20 lên đầu và server chọn ChaCha20. Các ca lỗi:

- `suites_tls12_only`: chỉ có `c0 2b` mà phiên bản đã chọn là TLS 1.3. Server trả `handshake_failure`, log ghi `no shared cipher` ở `statem_srvr.c:1742`. Không có tham số chung thì RFC cho phép `handshake_failure` hay `insufficient_security` ([RFC 8446 mục 4.1.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.1)).
- `suites_odd_length`: 3 byte suite, `decode_error`, log ghi `error in received cipher list` ở `ssl_lib.c:5598`.
- `suites_empty`: danh sách rỗng, `illegal_parameter`, log ghi `no ciphers specified` ở `ssl_lib.c:5593`. RFC khai báo `cipher_suites<2..2^16-2>`, nên danh sách rỗng có độ dài ngoài khoảng và theo [RFC 8446 mục 6](https://www.rfc-editor.org/rfc/rfc8446#section-6) phải nhận `decode_error`. OpenSSL lệch RFC ở chỗ này.
- `tls12_fallback`: ClientHello TLS 1.2 mang `56 00` gửi tới server hỗ trợ TLS 1.3, nhận `inappropriate_fallback` (86), log ở `statem_srvr.c:1729`. `fallback_scsv_tls13` mang cùng mã đó nhưng đề nghị TLS 1.3, nên server chọn phiên bản cao nhất của nó và trả ServerHello.

Log của `suites_odd_length` và `suites_empty` chỉ tới `ssl_lib.c:5598` và `5593`, vì gói OpenSSL của Ubuntu lệch tag 21 dòng ở file này. Gói có ba bản vá bảo mật sửa `ssl_lib.c` phía trên hai dòng đó: CVE-2024-5535 thêm 17 dòng, CVE-2024-2511 thêm 1 dòng, CVE-2024-4741 thêm 3 dòng ([gói nguồn 3.0.2-0ubuntu1.30](https://launchpad.net/ubuntu/+source/openssl/3.0.2-0ubuntu1.30)). Ở tag openssl-3.0.2, hai lệnh kiểm đó là [dòng 5577](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c#L5577) và [dòng 5572](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c#L5572).

### 3.5. legacy_compression_methods

TLS 1.2 cho phép nén record, và danh sách thuật toán nén nằm ở trường này. TLS 1.3 bỏ hẳn nén: trường này phải có đúng một byte `00`, tức null, còn giá trị khác thì server phải trả `illegal_parameter` ([RFC 8446 mục 4.1.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.2)).

OpenSSL kiểm ở hai chỗ, và hai chỗ cho hai alert khác nhau:

1. Danh sách phải chứa `00`, với mọi phiên bản. Thiếu thì `decode_error` ([statem_srvr.c dòng 1847-1856](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1847-L1856)).
2. Với TLS 1.3, danh sách phải dài đúng 1. Dài hơn thì `illegal_parameter` ([dòng 1931-1942](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1931-L1942)).

Ca `compression_1` gửi `01` và nhận `decode_error` từ chỗ thứ nhất, trong khi RFC đòi `illegal_parameter`. Ca `compression_0_1` gửi `00 01`, qua chỗ thứ nhất và nhận `illegal_parameter` từ chỗ thứ hai. Ca `compression_0_ff` gửi `00 ff`, với `ff` không là mã nén nào, và cũng nhận `illegal_parameter` từ chỗ thứ hai. Cả hai chỗ thuộc bước 3. Chỗ thứ nhất nằm trước lúc parse extension, chỗ thứ hai nằm sau, và mục 6 đánh số chúng là 3h và 3j.

## 4. Extension

Mỗi extension có header 4 byte: 2 byte loại và 2 byte độ dài, rồi tới dữ liệu. Quy tắc chung của khối extension nằm ở [message.md](../message.md) mục 6: không lặp loại, chỉ ở thông điệp được phép, `pre_shared_key` đứng cuối, extension lạ thì bỏ qua. curl gửi 13 extension, và mỗi cái có byte của nó trong output ở mục 2. Các mục dưới đi qua từng extension, hay từng cặp extension đi cùng nhau, với quy tắc và một lab đổi kết quả.

Server OpenSSL mô tả mọi extension nó biết trong bảng [`ext_defs`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L122-L386). Mỗi dòng là một [`EXTENSION_DEFINITION`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L64-L95): loại extension, các cờ ngữ cảnh (thông điệp và phiên bản được phép), rồi sáu hàm `init`, `parse_ctos`, `parse_stoc`, `construct_stoc`, `construct_ctos` và `final`. `ctos` là chiều client tới server, `stoc` là chiều ngược lại. Server gọi `parse_ctos` cho extension có trong ClientHello, rồi gọi `final` cho mọi dòng có hàm `final`, kể cả extension vắng mặt (mục 6).

Với extension nó biết, server chỉ kiểm phần dữ liệu mà hàm `parse_ctos` của extension đó đọc. Phần lớn hàm `parse_ctos` đọc một vector bằng `PACKET_as_length_prefixed_1` hay `PACKET_as_length_prefixed_2`. Hai hàm này đòi vector lấp đúng phần dữ liệu còn lại ([packet.h dòng 499-520](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/internal/packet.h#L499-L520), [dòng 548-570](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/internal/packet.h#L548-L570)), nên một byte thừa sau danh sách là `decode_error`, như ca `groups_trailing_byte` (mục 4.3). Hàm của `extended_master_secret` và `post_handshake_auth` đòi dữ liệu rỗng. Hàm của `encrypt_then_mac` và NPN không đọc dữ liệu, còn `padding` không có hàm parse, nên dữ liệu nào cũng qua, như ca `tls12_bad_etm` (mục 4.7).

### 4.1. server_name (SNI)

Byte của extension trong capture, từ offset 144:

<div align="center">

| Byte | Trường | Giá trị |
|:---|:---|:---|
| `00 00` | `extension_type` | server_name (0) |
| `00 14` | độ dài `extension_data` | 20 |
| `00 12` | độ dài `server_name_list` | 18 |
| `00` | `name_type` | host_name (0) |
| `00 0f` | độ dài `host_name` | 15 |
| `77 77 77 2e ... 6e 65 74` | `host_name` | `www.example.net` |

</div>

[RFC 6066 mục 3](https://www.rfc-editor.org/rfc/rfc6066#section-3) định nghĩa extension này. Danh sách không được có hai tên cùng loại, và tên không được là địa chỉ IP. Server không nhận ra tên thì nên làm một trong hai việc: hủy handshake bằng alert fatal `unrecognized_name` (112), hoặc tiếp tục. RFC không khuyến nghị gửi alert mức cảnh báo, vì client xử lý nó mỗi nơi một kiểu.

OpenSSL kiểm cú pháp trước ([`tls_parse_ctos_server_name`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L94-L164)). Danh sách phải có đúng một tên loại host_name, sai thì `decode_error`. Loại khác host_name cũng nhận `decode_error`, như ca `sni_type_1` với `name_type` bằng 1: comment ở [dòng 107-117](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L107-L117) ghi OpenSSL hành xử như thể không có loại tên nào khác. Theo cú pháp của RFC 6066, hai tên vẫn parse được, nên theo RFC 8446 mục 6 đây là lỗi giá trị và đáng nhận `illegal_parameter`. OpenSSL parse danh sách như chỉ chứa một tên ([dòng 107-122](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L107-L122)), nên tên thứ hai thành byte thừa và nhận `decode_error`. Tên dài quá 255 byte ([`TLSEXT_MAXLEN_host_name`](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/tls1.h#L217)) hay chứa byte 0 thì `unrecognized_name`. Bốn ca `sni_two_names`, `sni_type_1`, `sni_256_bytes` và `sni_nul_byte` ở mục 5 cho đúng các alert đó. Sau đó server gọi callback SNI của ứng dụng để chọn chứng chỉ ([`final_server_name`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L921-L1017)).

Lab dưới đây cho web server hai chứng chỉ. Chứng chỉ mặc định là của `other.example.net`. `-servername www.example.net -cert2 -key2` thêm chứng chỉ thứ hai cho ClientHello mang đúng tên `www.example.net`. Laptop kết nối bằng `openssl s_client` với nhiều tên khác nhau, hoặc không có tên, và in chứng chỉ nhận được cùng các alert.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The web server has two
# certificates: other.example.net by default, and www.example.net for
# ClientHellos whose server_name is www.example.net. The laptop connects with
# openssl s_client, with several server names or none, and prints the subject
# of the certificate it got and any alert. Last, the server sends a fatal
# alert for an unknown name (-servername_fatal). Needs no root:
#   unshare --user --map-root-user --net --mount bash sni.sh
. ./office.sh
. ./tlsnet.sh
key other
sign other issuing "/CN=other.example.net" 90 \
    'basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:other.example.net\n'
two_certs="-cert /run/tls/other.pem -key /run/tls/other.key \
    -servername www.example.net -cert2 /run/tls/www.pem -key2 /run/tls/www.key"
connect() {                                   # connect LABEL S_CLIENT_OPTIONS: certificate subject and alerts
    local out=$(ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -CAfile /run/tls/root.pem -msg \
        "${@:2}" < /dev/null 2>&1)
    local cert=$(echo "$out" | sed -n 's/^subject=\(.*\)/certificate \1/p')
    local alert=$(echo "$out" | sed -n 's/^<<< \(TLS [0-9.]*\), Alert \[length 0002\], \(.*\)/alert \2, \1/p')
    printf '%-30s %s\n' "$1" "$(echo $cert $alert)"
}
tls_server $two_certs
connect "SNI www.example.net" -servername www.example.net
connect "no SNI" -noservername
connect "SNI shop.example.net" -servername shop.example.net
connect "SNI shop.example.net, TLS 1.2" -servername shop.example.net -tls1_2
tls_stop
tls_server $two_certs -servername_fatal
connect "SNI shop.example.net, fatal" -servername shop.example.net
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash sni.sh
# -> SNI www.example.net            certificate CN = www.example.net
# -> no SNI                         certificate CN = other.example.net
# -> SNI shop.example.net           certificate CN = other.example.net
# -> SNI shop.example.net, TLS 1.2  certificate CN = other.example.net alert warning unrecognized_name, TLS 1.2
# -> SNI shop.example.net, fatal    alert fatal unrecognized_name, TLS 1.3
```

</details>

- **Tên khớp thì chứng chỉ thứ hai được dùng.** Callback của s_server so tên trong ClientHello với `-servername` rồi đổi sang context của `-cert2` ([`ssl_servername_cb`](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L415-L441)).
- **Không có tên, hay tên lạ, thì nhận chứng chỉ mặc định.** Client hỏi `www.example.net` mà không gửi SNI sẽ nhận chứng chỉ của `other.example.net` và báo sai tên ([certificate.md](../../certificate/certificate.md) mục 5).
- **Tên lạ trong TLS 1.2 sinh một alert cảnh báo, trong TLS 1.3 thì không.** Callback của s_server mặc định trả `SSL_TLSEXT_ERR_ALERT_WARNING` ([s_server.c dòng 1014](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L1014)), tức đúng loại alert mà RFC 6066 không khuyến nghị. `final_server_name` chỉ gửi alert cảnh báo đó khi phiên bản dưới 1.3 ([extensions.c dòng 1003-1008](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1003-L1008)). TLS 1.3 bắt mọi alert lỗi gửi ở mức fatal ([RFC 8446 mục 6](https://www.rfc-editor.org/rfc/rfc8446#section-6)), nên OpenSSL bỏ hẳn alert cảnh báo này.
- **`-servername_fatal` đổi tên lạ thành alert fatal `unrecognized_name`** ([dòng 1564-1566](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L1564-L1566)).

Server OpenSSL chỉ xác nhận SNI khi callback trả `SSL_TLSEXT_ERR_OK`, bằng một extension `server_name` rỗng ([extensions.c dòng 998-1016](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L998-L1016), [extensions_srvr.c dòng 1252-1273](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1252-L1273)). [RFC 6066 mục 3](https://www.rfc-editor.org/rfc/rfc6066#section-3) đòi xác nhận đó khi server dùng tên trong ClientHello. Không có callback thì `final_server_name` coi như callback trả `SSL_TLSEXT_ERR_NOACK` ([extensions.c dòng 923](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L923)), và server không xác nhận. s_server chỉ cài callback khi có cả `-servername` lẫn `-cert2` ([s_server.c dòng 2168-2182](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L2168-L2182)). Trong TLS 1.2, extension xác nhận nằm trong ServerHello, như ca `tls12_like_curl` gửi tới server có callback ở cuối mục 5. Trong TLS 1.3, nó nằm trong EncryptedExtensions ([server-hello.md](../server-hello/server-hello.md) mục 6).

SNI là bản rõ, nên người đứng giữa đường đọc được website mà client hỏi ([tls.md](../../tls.md) mục 4). Cách che nó là ECH (mục 7).

### 4.2. supported_versions

Byte trong capture, từ offset 282: `00 2b 00 05 04 03 04 03 03`. Đó là loại 43, độ dài 5, rồi tiền tố độ dài 1 byte `04` và hai phiên bản: TLS 1.3 rồi TLS 1.2.

Phiên bản chuyển ra extension để tránh lỗi version intolerance (mục 3.1). Server cũ không biết extension này thì bỏ qua nó, như mọi extension lạ, và chọn TLS 1.2 theo `legacy_version`. Server mới đọc danh sách và phải bỏ qua mọi giá trị lạ trong đó ([RFC 8446 mục 4.2.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.1)). Nhờ quy tắc bỏ qua giá trị lạ, client thêm được phiên bản mới mà không làm hỏng server làm đúng RFC. Một loại giá trị lạ là GREASE, các giá trị dành riêng (reserved) dạng `0a 0a`, `1a 1a`, ..., `fa fa` ([RFC 8701 mục 2](https://www.rfc-editor.org/rfc/rfc8701#section-2)). Client hỗ trợ GREASE có thể chèn chúng ([RFC 8701 mục 3.1](https://www.rfc-editor.org/rfc/rfc8701#section-3.1) ghi MAY), để server nào không bỏ qua giá trị lạ thì lộ lỗi ngay (mục 7).

OpenSSL không theo thứ tự client đưa. Nó duyệt cả danh sách và giữ phiên bản cao nhất mà nó hỗ trợ ([dòng 1826-1831](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1826-L1831)). Mọi lỗi trong `supported_versions`, kể cả lỗi độ dài, đều thành alert `protocol_version` (70), vì `tls_early_post_process_client_hello` gửi alert đó cho mọi mã lỗi `ssl_choose_server_version` trả về ([dòng 1652-1659](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1652-L1659)). Riêng `legacy_version` bằng `03 00` thì trên dây thành `handshake_failure` (mục 3.1).

- `versions_0303_0304`: đặt TLS 1.2 trước TLS 1.3 mà server vẫn chọn TLS 1.3.
- `grease_all`: giá trị GREASE `7a 7a` đứng đầu danh sách bị bỏ qua.
- `versions_empty` và `versions_odd`: danh sách rỗng và danh sách 3 byte đều nhận `protocol_version`, log ghi `unsupported protocol` và `length mismatch`. RFC 8446 mục 4.2.1 khai báo `versions<2..254>`, nên cả hai ca là lỗi cú pháp và theo RFC 8446 mục 6 phải nhận `decode_error`. OpenSSL lệch RFC ở đây. Một danh sách suite lẻ byte thì nhận `decode_error` (mục 3.4), nên cùng một lỗi cú pháp cho hai alert khác nhau tùy trường.
- `no_supported_versions`: thiếu extension thì server đi đường TLS 1.2. ClientHello chỉ có suite TLS 1.3 nên server không tìm được suite chung và trả `handshake_failure` ở `statem_srvr.c:2220`, chỗ chọn suite của TLS 1.2.

Server chọn phiên bản và chống hạ cấp thế nào nằm ở [server-hello.md](../server-hello/server-hello.md) mục 3 và mục 5.

### 4.3. supported_groups và key_share

`supported_groups` liệt kê các nhóm khóa mà client hỗ trợ, theo thứ tự ưu tiên ([RFC 8446 mục 4.2.7](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.7)). curl gửi 10 nhóm, từ offset 176: `00 0a 00 16 00 14` rồi năm nhóm đường cong elliptic và năm nhóm FFDHE. Năm nhóm đầu là `00 1d` x25519, `00 17` secp256r1 (còn gọi P-256), `00 1e` x448, `00 19` secp521r1 và `00 18` secp384r1 (P-384). Năm nhóm FFDHE (Diffie-Hellman trên trường hữu hạn, finite field Diffie-Hellman, [RFC 7919](https://www.rfc-editor.org/rfc/rfc7919)) đi từ `01 00` tới `01 04`.

`key_share` mang khóa công khai cho một vài nhóm trong số đó ([RFC 8446 mục 4.2.8](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.8)). curl gửi một khóa, từ offset 297:

<div align="center">

| Byte | Trường | Giá trị |
|:---|:---|:---|
| `00 33` | `extension_type` | key_share (51) |
| `00 26` | độ dài `extension_data` | 38 |
| `00 24` | độ dài `client_shares` | 36 |
| `00 1d` | `group` | x25519 |
| `00 20` | độ dài `key_exchange` | 32 |
| 32 byte, từ offset 307 | `key_exchange` | khóa công khai X25519 |

</div>

32 byte khóa trong capture: `9b 7b 6e fd c1 75 6f 3e 82 f1 00 dd c5 4b 20 9a 01 fa 40 71 bd ae ad bb 84 3d 3a 7d 64 b7 9a 30`.

Khóa X25519 dài đúng 32 byte, là tọa độ u của một điểm trên Curve25519 ([RFC 8446 mục 4.2.8.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.8.2), [RFC 7748 mục 5](https://www.rfc-editor.org/rfc/rfc7748#section-5)). Khóa secp256r1 dài 65 byte và khóa secp384r1 dài 97 byte, ở dạng không nén: byte `04` rồi hai tọa độ 32 hay 48 byte. RFC 8446 mục 4.2.8 còn ba quy tắc cho `client_shares`. Các khóa xếp cùng thứ tự với `supported_groups`. Không có hai khóa cùng nhóm, và mỗi khóa thuộc một nhóm có trong `supported_groups`. Với hai quy tắc sau, RFC cho server kiểm nhưng không bắt buộc (MAY), và server kiểm mà gặp vi phạm thì hủy handshake bằng `illegal_parameter`. Với quy tắc thứ tự, RFC không nói server phải làm gì. Client gửi khóa trước khi biết server chọn nhóm nào, tức là đoán. Đoán sai thì server trả HelloRetryRequest và tốn thêm một RTT ([handshake.md](../../handshake/handshake.md) mục 4, [server-hello.md](../server-hello/server-hello.md) mục 4).

Server OpenSSL kiểm hai extension này trong `tls_parse_ctos_supported_groups`, [`tls_parse_ctos_key_share`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L569-L678), [`final_key_share`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1278-L1410), và cuối cùng khi dựng ServerHello, trong [`tls_construct_stoc_key_share`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1577). Bảy điểm kiểm theo thứ tự chạy:

1. Danh sách của `supported_groups` phải lấp đúng dữ liệu của extension, có ít nhất một nhóm và có độ dài chẵn, không thì `decode_error` ([dòng 893-898](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L893-L898)).
2. Có `key_share` mà thiếu `supported_groups` thì `missing_extension` ([dòng 597-606](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L597-L606)).
3. Mỗi khóa (`KeyShareEntry`), kể cả các khóa đứng sau khóa được chọn, phải có header đúng và `key_exchange` khác rỗng, không thì `decode_error` ([dòng 619-624](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L619-L624)).
4. Server duyệt các khóa theo thứ tự client gửi, cho tới khi chọn được một khóa. Mỗi khóa được duyệt, kể cả khóa sắp được chọn, phải thuộc một nhóm có trong `supported_groups`, không thì `illegal_parameter` ([dòng 644-648](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L644-L648)). Server chọn khóa đầu tiên có nhóm nằm trong danh sách nhóm của server ([dòng 650-654](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L650-L654)). Các khóa sau nó chỉ qua điểm kiểm 3 ([dòng 626-631](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L626-L631)). OpenSSL không kiểm thứ tự khóa hay khóa lặp nhóm.
5. Khóa được chọn phải đọc được thành một điểm của nhóm, không thì `illegal_parameter` ([dòng 666-670](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L666-L670)). Khóa EC phải bắt đầu bằng `04` ([`tls13_set_encoded_pub_key`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L3481-L3498)), khóa X25519 phải dài 32 byte.
6. ClientHello có `key_share`, kể cả `key_share` rỗng, mà không khóa nào được chọn thì `final_key_share` lấy nhóm đầu tiên của server mà client cũng hỗ trợ. Có nhóm như vậy thì gửi HelloRetryRequest, không thì `handshake_failure`. Thiếu hẳn `key_share` thì `missing_extension` ([dòng 1360-1398](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1360-L1398)).
7. Khi dựng ServerHello, sau cả bước chọn thuật toán chữ ký ở mục 6, `tls_construct_stoc_key_share` gọi `ssl_derive` để tính bí mật chung ([dòng 1660](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1660)). Với X25519, khi khóa của client là một điểm bậc nhỏ (small-order point), như khóa toàn byte 0 của ca `share_zero_x25519`, bí mật chung toàn 0 dù khóa riêng của server là gì ([RFC 7748 mục 6.1](https://www.rfc-editor.org/rfc/rfc7748#section-6.1)). [`ossl_x25519`](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/curve25519.c#L5616-L5623) báo lỗi, và server trả `internal_error` ([s3_lib.c dòng 4805-4806](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L4805-L4806)). [RFC 8446 mục 7.4.2](https://www.rfc-editor.org/rfc/rfc8446#section-7.4.2) bắt hủy handshake khi bí mật toàn 0, nhưng không nói alert nào. [RFC 8446 mục 6.2](https://www.rfc-editor.org/rfc/rfc8446#section-6.2) định nghĩa `internal_error` là lỗi bên trong, không liên quan tới bên kia, nên alert này lệch RFC.

ClientHello thứ hai sau HelloRetryRequest còn thêm hai điểm kiểm, nằm ở [server-hello.md](../server-hello/server-hello.md) mục 4.2.

Không có `-groups`, server dùng danh sách nhóm mặc định của OpenSSL 3.0.2, bỏ các nhóm mà provider không có ([t1_lib.c dòng 195-213](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L195-L213), [dòng 387-421](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L387-L421)). Danh sách còn lại trùng 10 nhóm curl gửi ở mục 2, cùng thứ tự: x25519, secp256r1, x448, secp521r1, secp384r1, rồi ffdhe2048 tới ffdhe8192. Server gửi đúng danh sách đó trong EncryptedExtensions ở [server-hello.md](../server-hello/server-hello.md) mục 6. Bảng dưới gọi danh sách đó là "mặc định". Các ca ở mục 5 chạy mọi điểm kiểm trên:

<div align="center">

| Ca | Nhóm server chấp nhận | Client gửi | ClientHello (byte, kể cả header handshake) | Kết quả | Điểm kiểm |
|:---|:---|:---|---:|:---|---:|
| `valid` | mặc định | nhóm x25519, khóa x25519 | 174 | ServerHello x25519 | 4 |
| `groups_odd` | mặc định | `supported_groups` 3 byte | 175 | `decode_error` | 1 |
| `groups_trailing_byte` | mặc định | `supported_groups` thừa 1 byte sau danh sách | 175 | `decode_error` | 1 |
| `no_supported_groups` | mặc định | khóa x25519, không có `supported_groups` | 166 | `missing_extension` | 2 |
| `share_extra_empty` | mặc định | khóa x25519, rồi khóa secp256r1 rỗng | 178 | `decode_error` | 3 |
| `share_not_in_groups` | mặc định | nhóm secp256r1, khóa x25519 | 174 | `illegal_parameter` | 4 |
| `share_extra_not_in_groups` | mặc định | nhóm x25519, khóa x25519 rồi khóa secp256r1 | 243 | ServerHello x25519 | 4 |
| `shares_wrong_order` | mặc định | nhóm x25519 rồi secp256r1, khóa secp256r1 rồi x25519 | 245 | ServerHello secp256r1 | 4 |
| `shares_x25519_twice` | mặc định | hai khóa x25519 | 210 | ServerHello x25519 | 4 |
| `groups_p256_first` | mặc định | nhóm và khóa secp256r1 rồi x25519 | 245 | ServerHello secp256r1 | 4 |
| `three_shares` | mặc định | ba nhóm, ba khóa | 348 | ServerHello x25519 | 4 |
| `share_bad_point_31` | mặc định | khóa X25519 dài 31 byte | 173 | `illegal_parameter` | 5 |
| `share_p256_compressed` | mặc định | khóa secp256r1 nén, 33 byte | 175 | `illegal_parameter` | 5 |
| `empty_key_share` | mặc định | `key_share` rỗng | 138 | HelloRetryRequest x25519 | 6 |
| `groups_p384_first_empty_share` | mặc định | nhóm secp384r1 rồi x25519, `key_share` rỗng | 140 | HelloRetryRequest x25519 | 6 |
| `groups_p384_p521_empty_share` | mặc định | nhóm secp384r1 rồi secp521r1, `key_share` rỗng | 140 | HelloRetryRequest secp521r1 | 6 |
| `no_key_share` | mặc định | không có `key_share` | 132 | `missing_extension` | 6 |
| `share_zero_x25519` | mặc định | khóa X25519 toàn byte 0 | 174 | `internal_error` | 7 |
| `valid` | chỉ secp384r1 | nhóm x25519, khóa x25519 | 174 | `handshake_failure` | 6 |
| `groups_x25519_p384` | chỉ secp384r1 | nhóm x25519 và secp384r1, khóa x25519 | 176 | HelloRetryRequest secp384r1 | 6 |
| `shares_x25519_p384` | chỉ secp384r1 | thêm khóa secp384r1 | 277 | ServerHello secp384r1 | 4 |

</div>

- **Thêm khóa làm ClientHello phình nhanh.** `three_shares` dài gấp đôi `valid`: 4 byte cho hai nhóm thêm, $69 = 2 + 2 + 65$ byte cho khóa secp256r1, $101 = 2 + 2 + 97$ byte cho khóa secp384r1. Vì vậy client chỉ gửi khóa cho nhóm nó đoán server chọn.
- **Gửi thêm khóa đúng nhóm thì bỏ được HelloRetryRequest.** `shares_x25519_p384` dài hơn `groups_x25519_p384` 101 byte, đúng một khóa secp384r1, nhưng nhận ServerHello ngay thay vì HelloRetryRequest.
- **Server chọn khóa theo thứ tự client xếp trong `key_share`, nhưng chọn nhóm của HelloRetryRequest theo thứ tự của nó.** `shares_wrong_order` xếp x25519 trước trong `supported_groups` nhưng đặt khóa secp256r1 trước trong `key_share`, và nhận secp256r1. `groups_p384_first_empty_share` liệt kê secp384r1 trước mà nhận HelloRetryRequest cho x25519, nhóm đứng đầu danh sách của server. `groups_p384_p521_empty_share` liệt kê secp384r1 rồi secp521r1, và nhận HelloRetryRequest cho secp521r1, vì danh sách của server đặt secp521r1 trước secp384r1.
- **Khóa thuộc nhóm ngoài `supported_groups` mà đứng sau khóa được chọn thì không bị bắt.** `share_extra_not_in_groups` có khóa secp256r1 như vậy mà vẫn nhận ServerHello, vì điểm kiểm 4 dừng sau khóa x25519. Khóa rỗng ở chỗ đó vẫn bị bắt ở điểm kiểm 3, như `share_extra_empty`.
- **`internal_error` không có nghĩa là server hỏng.** Ở `share_zero_x25519`, lỗi nằm ở khóa của client, nhưng alert đọc như lỗi của chính server. Log cũng chỉ ghi `ssl_derive: internal error`. Tên hàm `ssl_derive` cho biết lỗi xảy ra lúc tính bí mật chung, tức điểm kiểm 7.

> Trong TLS 1.2, `supported_groups` còn giới hạn cả đường cong của chứng chỉ ECDSA, không chỉ của trao đổi khóa ([RFC 8422 mục 5.1](https://www.rfc-editor.org/rfc/rfc8422#section-5.1)). Ca `tls12_no_p256` gửi ClientHello TLS 1.2 chỉ liệt kê x25519, và server có chứng chỉ secp256r1 trả `handshake_failure`, log ghi `no shared cipher`. [`tls1_check_group_id`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L810-L821) loại chứng chỉ có đường cong không nằm trong danh sách của client. TLS 1.3 chuyển ràng buộc đó sang `signature_algorithms` (mục 4.4), nên `valid` chỉ liệt kê x25519 mà vẫn dùng được chứng chỉ secp256r1.

### 4.4. signature_algorithms

Extension này liệt kê các thuật toán chữ ký client kiểm được, theo thứ tự ưu tiên ([RFC 8446 mục 4.2.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.3)). curl gửi 20 thuật toán, 2 byte một cái, từ offset 236: `04 03` ecdsa_secp256r1_sha256 đứng đầu, rồi ECDSA với secp384r1 và secp521r1, Ed25519, Ed448, RSA-PSS, RSA PKCS#1, và sáu mã chỉ có nghĩa với TLS 1.2. Trong TLS 1.2 mỗi mã là một cặp: 1 byte hàm băm rồi 1 byte loại chữ ký ([RFC 5246 mục 7.4.1.4.1](https://www.rfc-editor.org/rfc/rfc5246#section-7.4.1.4.1)). Byte hàm băm 3 là SHA-224, 4 là SHA-256, 5 là SHA-384, 6 là SHA-512. Byte chữ ký 1 là RSA, 2 là DSA, 3 là ECDSA. TLS 1.3 giữ các byte đó nhưng đổi nghĩa: `05 03` trong TLS 1.2 là SHA-384 với ECDSA trên đường cong bất kỳ, trong TLS 1.3 là ECDSA trên secp384r1 với SHA-384.

Server kiểm danh sách ở ba chỗ. Danh sách phải có ít nhất một mã và độ dài chẵn, không thì `decode_error` ([extensions_srvr.c dòng 286-295](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L286-L295)), như ca `sigalgs_empty`. Không có mã chung với server thì `handshake_failure` từ [`tls1_set_server_sigalgs`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1706-L1716), ở cuối bước 3 của mục 6, như ca `sigalgs_grease_only` chỉ có `9a 9a`. Có mã chung mà không mã nào hợp khóa của server thì `handshake_failure` từ `tls_choose_sigalg`, ở bước 4, như ca `rsa_sigalgs` chỉ có `08 04` và lab dưới đây.

Hai quy tắc của TLS 1.3 quyết định server ký CertificateVerify được hay không:

- **Mã ECDSA gắn cả đường cong.** `ecdsa_secp256r1_sha256` nghĩa là ECDSA trên secp256r1 với SHA-256.
- **RSA PKCS#1 v1.5 chỉ dùng cho chữ ký trong chứng chỉ**, không dùng cho CertificateVerify (RFC 8446 mục 4.2.3). OpenSSL bỏ qua các mã đó khi chọn chữ ký ([t1_lib.c dòng 3161-3166](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L3161-L3166)).

Khi nhiều mã qua được hai quy tắc đó, server lấy mã đầu tiên theo thứ tự của client, hay theo thứ tự của nó khi bật `-serverpref` ([t1_lib.c dòng 2220-2231](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L2220-L2231)). Quy tắc đầy đủ và lab với chứng chỉ RSA nằm ở [authentication.md](../authentication/authentication.md) mục 3.4.

OpenSSL 3.0.2 chỉ lọc chứng chỉ theo chữ ký bên trong chứng chỉ khi client gửi `signature_algorithms_cert` ([t1_lib.c dòng 3076-3104](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L3076-L3104)). Theo RFC, extension này quy định chữ ký trong chứng chỉ, và thiếu nó thì `signature_algorithms` cũng áp cho chữ ký trong chứng chỉ (RFC 8446 mục 4.2.3). Ràng buộc này chỉ là ưu tiên khi server chọn chuỗi chứng chỉ: không có chuỗi khớp thì server nên (SHOULD) vẫn gửi chuỗi của nó ([RFC 8446 mục 4.4.2.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.2.2)). Thiếu `signature_algorithms_cert`, OpenSSL không xét chữ ký bên trong chứng chỉ, kể cả theo `signature_algorithms`. Có extension đó thì bộ lọc là điều kiện, không phải ưu tiên: chứng chỉ có chữ ký không khớp mã nào bị loại, và không còn chứng chỉ nào thì server trả `handshake_failure`. Chỗ này lệch RFC. Ca `sigcert_ecdsa` gửi `04 03`, khớp chữ ký ECDSA của chứng chỉ, và nhận ServerHello. Ca `sigcert_rsa_pss` gửi `08 04` và nhận `handshake_failure` ở `t1_lib.c:3220`. OpenSSL 3.0.2 không bao giờ gửi extension này: dòng của nó trong `ext_defs` để trống cả `construct_stoc` lẫn `construct_ctos` ([extensions.c dòng 281-288](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L281-L288)). curl cũng vì vậy không gửi.

Lab dưới đây dùng hàm `server` trong `server.sh`, là `tls_server` bỏ `-quiet`. Khi từ chối handshake, server ghi tên hàm OpenSSL, chuỗi lý do và dòng source. Các lab ở mục 4.5 và mục 5 dùng lại file này. Lần đầu, web server có chứng chỉ của `tlsnet.sh`: khóa ECDSA secp256r1, do Example Issuing CA 1 ký bằng ECDSA. Laptop kết nối bằng `openssl s_client -sigalgs`, mỗi lần với một danh sách khác, và in thuật toán server đã ký cùng kết quả kiểm chuỗi, hay alert nhận được. Lần sau, chứng chỉ có cùng loại khóa nhưng do một CA RSA ký, và laptop chỉ đề nghị ECDSA, để xem `signature_algorithms` có loại chứng chỉ đó không.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The web server of tlsnet.sh without -quiet, so that it logs why it refused
# a handshake: the OpenSSL function, the reason and the source line. Sourced
# after tlsnet.sh; tls_stop stops it.
server() {                                    # server [S_SERVER_OPTIONS]
    (cd /run/tls/htdocs && exec ip netns exec web openssl s_server -accept 443 -WWW \
        -cert /run/tls/www.pem -key /run/tls/www.key -cert_chain /run/tls/issuing.pem "$@") >> /run/tls/server.log 2>&1 &
    server=$!
    until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
}
fresh() {                                     # forget what the server logged about earlier connections
    sleep 0.2
    : > /run/tls/server.log
}
reason() {                                    # print the server's error for the last handshake
    sleep 0.1
    sed -n 's/.*SSL routines:\([^:]*\):\([^:]*\):\.\.\/\([^:]*:[0-9]*\):$/      server: \1: \2, \3/p' /run/tls/server.log
}
```

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The web server first has
# the certificate of tlsnet.sh: an ECDSA P-256 key, signed with ECDSA by
# Example Issuing CA 1. The laptop connects with openssl s_client, each time
# with another signature_algorithms list, and prints the signature the server
# made and the result of the chain check, or the alert, with the server's
# reason. Then the server gets a certificate for the same kind of key but
# signed with RSA by another CA, and the laptop offers only ECDSA. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash sigalgs.sh
. ./office.sh
. ./tlsnet.sh
. ./server.sh
connect() {                                   # connect S_CLIENT_OPTIONS: what the server signed with, or the alert
    fresh
    local out=$(ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile /run/tls/root.pem -msg "$@" < /dev/null 2>&1)
    local alert=$(echo "$out" | sed -n 's/^<<< TLS [0-9.]*, Alert \[length 0002\], \(.*\)/alert \1/p')
    if [ -n "$alert" ]; then
        printf '%-64s %s\n' "$*" "$alert"
    else
        printf '%-64s %s + %s, %s, chain %s\n' "$*" "$(echo "$out" | sed -n 's/^Peer signature type: //p')" \
            "$(echo "$out" | sed -n 's/^Peer signing digest: //p')" "$(echo "$out" | sed -n 's/^New, \(TLSv1.[23]\), .*/\1/p')" \
            "$(echo "$out" | sed -n 's/^ *Verify return code: //p' | head -1)"
    fi
    reason
}
server
echo "== ECDSA P-256 key, certificate signed with ECDSA"
connect -sigalgs ecdsa_secp256r1_sha256:rsa_pss_rsae_sha256
connect -sigalgs rsa_pss_rsae_sha256:rsa_pss_pss_sha256:rsa_pkcs1_sha256
connect -sigalgs ecdsa_secp384r1_sha384
connect -sigalgs ecdsa_secp384r1_sha384 -tls1_2
tls_stop
openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 -out /run/tls/rsaca.key 2> /dev/null
sign rsaca root "/C=US/O=Example Trust/CN=Example RSA Issuing CA" 1825 \
    'basicConstraints=critical,CA:TRUE,pathlen:0\nkeyUsage=critical,keyCertSign,cRLSign\n'
key www2
sign www2 rsaca "/CN=www.example.net" 90 \
    'basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:www.example.net\n'
echo "== ECDSA P-256 key, certificate signed with $(openssl x509 -in /run/tls/www2.pem -noout -text |
    sed -n 's/^ *Signature Algorithm: //p' | head -1)"
server -cert /run/tls/www2.pem -key /run/tls/www2.key -cert_chain /run/tls/rsaca.pem
connect -sigalgs ecdsa_secp256r1_sha256
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash sigalgs.sh
# -> == ECDSA P-256 key, certificate signed with ECDSA
# -> -sigalgs ecdsa_secp256r1_sha256:rsa_pss_rsae_sha256              ECDSA + SHA256, TLSv1.3, chain 0 (ok)
# -> -sigalgs rsa_pss_rsae_sha256:rsa_pss_pss_sha256:rsa_pkcs1_sha256 alert fatal handshake_failure
# ->       server: tls_choose_sigalg: no suitable signature algorithm, ssl/t1_lib.c:3220
# -> -sigalgs ecdsa_secp384r1_sha384                                  alert fatal handshake_failure
# ->       server: tls_choose_sigalg: no suitable signature algorithm, ssl/t1_lib.c:3220
# -> -sigalgs ecdsa_secp384r1_sha384 -tls1_2                          ECDSA + SHA384, TLSv1.2, chain 0 (ok)
# -> == ECDSA P-256 key, certificate signed with sha256WithRSAEncryption
# -> -sigalgs ecdsa_secp256r1_sha256                                  ECDSA + SHA256, TLSv1.3, chain 0 (ok)
```

</details>

- **Danh sách chỉ có RSA thì handshake hỏng với `handshake_failure`.** Server chỉ có khóa ECDSA, nên không ký CertificateVerify được bằng thuật toán nào client chấp nhận.
- **`ecdsa_secp384r1_sha384` cũng hỏng trong TLS 1.3**, dù khóa của server là ECDSA. Mã đó đòi khóa secp384r1, còn khóa của server là secp256r1.
- **Cùng danh sách đó thành công trong TLS 1.2**, với ECDSA và SHA-384 trên khóa secp256r1. TLS 1.2 chỉ ghép hàm băm với loại chữ ký, không ghép đường cong.
- **Chứng chỉ do CA RSA ký vẫn được dùng** khi client chỉ đề nghị `ecdsa_secp256r1_sha256`. Server ký CertificateVerify bằng ECDSA, và client kiểm chuỗi thành công (`0 (ok)`), dù chữ ký trong chứng chỉ là `sha256WithRSAEncryption`. Lý do ở đoạn về `signature_algorithms_cert` phía trên: client không gửi extension đó, nên OpenSSL không xét chữ ký bên trong chứng chỉ.

Hai lần hỏng đều đến từ [`tls_choose_sigalg`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L3207-L3221). Với TLS 1.3 hàm này gọi [`find_sig_alg`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L3150-L3200), và đoạn dưới loại các mã ECDSA có đường cong khác đường cong của khóa:

```c
        if (lu->sig == EVP_PKEY_EC) {
            if (curve == -1)
                curve = ssl_get_EC_curve_nid(tmppkey);
            if (lu->curve != NID_undef && curve != lu->curve)
                continue;
```

Thiếu hẳn `signature_algorithms` trong ClientHello TLS 1.3 là `missing_extension` ([RFC 8446 mục 9.2](https://www.rfc-editor.org/rfc/rfc8446#section-9.2)). Ca `no_signature_algorithms` ở mục 5 nhận đúng alert đó, từ [`final_sig_algs`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1267-L1275).

### 4.5. application_layer_protocol_negotiation (ALPN)

ALPN cho client đề nghị giao thức sẽ chạy trên TLS, và server chọn một ([RFC 7301 mục 3](https://www.rfc-editor.org/rfc/rfc7301#section-3)). Byte trong capture, từ offset 206: `00 10 00 0e 00 0c 02 68 32 08 68 74 74 70 2f 31 2e 31`. Sau loại `00 10` và độ dài `00 0e` là tiền tố `00 0c` của danh sách 12 byte. Danh sách gồm hai chuỗi, mỗi chuỗi có 1 byte độ dài: `02` rồi `h2`, `08` rồi `http/1.1`.

[RFC 7301 mục 3.1](https://www.rfc-editor.org/rfc/rfc7301#section-3.1) cấm chuỗi rỗng. OpenSSL trả `decode_error` cho chuỗi rỗng ([dòng 438-445](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L438-L445)), như ca `alpn_empty_name` ở mục 5. [RFC 7301 mục 3.2](https://www.rfc-editor.org/rfc/rfc7301#section-3.2) nói server không có giao thức chung thì phải trả alert fatal `no_application_protocol`.

Lab dưới đây cho server chấp nhận giao thức bằng `-alpn`, theo thứ tự nó ưu tiên. Laptop đề nghị các danh sách khác nhau, hoặc không đề nghị gì. Khi có alert, lab in hai byte của nó.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The web server offers
# ALPN protocols with -alpn, in its order of preference. The laptop connects
# with openssl s_client, offering other lists or none, and prints the
# protocol agreed or the alert it got with its two bytes, and the server's
# reason. Needs no root:
#   unshare --user --map-root-user --net --mount bash alpn.sh
. ./office.sh
. ./tlsnet.sh
. ./server.sh
connect() {                                   # connect LABEL S_CLIENT_OPTIONS: ALPN result, or the alert and its bytes
    fresh
    local out=$(ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile /run/tls/root.pem -msg "${@:2}" < /dev/null 2>&1)
    local alert=$(echo "$out" | sed -n '/^<<< TLS [0-9.]*, Alert/{n;s/^ *//p}')
    if [ -n "$alert" ]; then
        printf '%-24s alert, bytes %s, %s\n' "$1" "$alert" "$(echo "$out" | sed -n 's/.*\(SSL alert number [0-9]*\)$/\1/p')"
    else
        printf '%-24s %s\n' "$1" "$(echo "$out" | sed -n -e 's/^\(ALPN protocol: .*\)/\1/p' -e 's/^\(No ALPN negotiated\)/\1/p')"
    fi
    reason
}
server -alpn http/1.1
echo "== server -alpn http/1.1"
connect "client h2,http/1.1" -alpn h2,http/1.1
connect "client h2" -alpn h2
connect "client offers nothing"
tls_stop
server -alpn h2,http/1.1
echo "== server -alpn h2,http/1.1"
connect "client http/1.1,h2" -alpn http/1.1,h2
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash alpn.sh
# -> == server -alpn http/1.1
# -> client h2,http/1.1       ALPN protocol: http/1.1
# -> client h2                alert, bytes 02 78, SSL alert number 120
# ->       server: tls_handle_alpn: no application protocol, ssl/statem/statem_srvr.c:2165
# -> client offers nothing    No ALPN negotiated
# -> == server -alpn h2,http/1.1
# -> client http/1.1,h2       ALPN protocol: h2
```

</details>

- **Server chọn theo thứ tự của nó.** Callback của s_server gọi `SSL_select_next_proto` với danh sách của server trước ([`alpn_cb`](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L650-L678)). Client đề nghị `http/1.1,h2` mà vẫn nhận `h2`.
- **Không có giao thức chung thì alert 120.** Hai byte là `02 78`: mức 2 là fatal, `0x78` là 120, `no_application_protocol`. Callback của s_server trả `SSL_TLSEXT_ERR_ALERT_FATAL` khi không có giao thức chung, và [`tls_handle_alpn`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L2164-L2172) đổi mọi giá trị khác `SSL_TLSEXT_ERR_OK` và `SSL_TLSEXT_ERR_NOACK` thành alert này. Callback trả `SSL_TLSEXT_ERR_NOACK` thì OpenSSL làm như không có callback: không chọn giao thức nào và không gửi alert. Callback của s_server không trả giá trị đó, nên lab không có nhánh này.
- **Client không gửi ALPN thì không có gì để chọn**, và kết nối vẫn thành công.

Trong TLS 1.3, [`final_alpn`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1106-L1124) gọi `tls_handle_alpn` ngay lúc xử lý extension của ClientHello, vì kết quả còn quyết định có nhận 0-RTT không. Giao thức đã chọn đi trong EncryptedExtensions, đã mã hóa ([server-hello.md](../server-hello/server-hello.md) mục 6). Danh sách client đề nghị thì vẫn là bản rõ.

### 4.6. padding

Extension `padding` chỉ chứa byte 0 ([RFC 7685 mục 3](https://www.rfc-editor.org/rfc/rfc7685#section-3)). Client phải điền toàn byte 0, server không được đáp lại nó. Trong capture nó nằm cuối, từ offset 339: `00 15 00 ae` rồi 174 byte 0.

[RFC 7685 mục 4](https://www.rfc-editor.org/rfc/rfc7685#section-4) nêu lý do: ít nhất một bản cài TLS treo kết nối khi nhận ClientHello có độ dài record từ 256 tới 511 byte. Độ dài record ở đây là trường độ dài của header record, không tính 5 byte header. OpenSSL gọi đó là lỗi của thiết bị F5, qua tên hằng `F5_WORKAROUND_MIN_MSG_LEN` ([dòng 887-888](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L887-L888)). Đệm lên 512 byte là cách tránh khoảng đó. Quy tắc của client OpenSSL nằm trong [`tls_construct_ctos_padding`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L904-L962):

1. Chỉ đệm khi bật `SSL_OP_TLSEXT_PADDING`. Option này nằm trong `SSL_OP_ALL` ([ssl.h.in dòng 421-423](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/ssl.h.in#L421-L423)), và curl đặt `SSL_OP_ALL` ([openssl.c dòng 2767](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L2767)).
2. Gọi $L$ là độ dài phần ClientHello đã viết tới trước extension padding, gồm 4 byte header handshake. ClientHello nằm trong một record, nên $L$ cũng là trường độ dài record mà RFC 7685 nói tới. Nếu ClientHello có `pre_shared_key` thì $L$ cộng thêm độ dài extension đó, vì nó được viết sau padding.
3. Khi $255 < L < 512$, OpenSSL thêm extension padding. Dữ liệu padding dài $512 - L - 4$ byte, với 4 là header của chính extension padding. Dữ liệu ít nhất 1 byte để extension cuối không rỗng: comment ở [dòng 949-956](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L949-L956) ghi WebSphere 7.x và 8.x không chịu được extension cuối rỗng. Thông điệp vì vậy dài đúng 512 byte khi $L \le 507$, và dài $L + 5$ byte, tức 513 tới 516 byte, khi $L$ từ 508 tới 511.

Trong output ở mục 2, extension padding của curl bắt đầu ở offset 339 của record. Trừ 5 byte header record, phần ClientHello trước padding dài $L = 339 - 5 = 334$ byte, gồm 4 byte header handshake và 330 byte thân tới hết key_share. Vì vậy dữ liệu padding có $512 - 334 - 4 = 174$ byte, và cả extension dài 178 byte. Server OpenSSL không đọc extension này: dòng của nó trong `ext_defs` không có hàm parse ([extensions.c dòng 370-377](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L370-L377)).

Lab dưới đây đo ClientHello của `openssl s_client`, không có và có `-bugs`, là option bật `SSL_OP_ALL` ([ssl_conf.c dòng 766](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_conf.c#L766)). Các lần sau làm ClientHello ngắn đi bằng cách bớt thuật toán, hoặc dài ra bằng tên server 212 byte và 255 byte. `-trace` in trường độ dài của record và extension padding.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. openssl s_client sends
# its ClientHello to the web server with and without -bugs, which turns on
# SSL_OP_ALL and with it the padding of RFC 7685, and with a ClientHello made
# shorter or longer: a 212-byte server name puts it 3 bytes short of 512, a
# 255-byte name puts it past 511. -trace shows the length field of the record
# that carries the ClientHello, and the padding extension, if any. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash padding.sh
. ./office.sh
. ./tlsnet.sh
tls_server
long=$(printf 'a%.0s' {1..60}).$(printf 'b%.0s' {1..60}).$(printf 'c%.0s' {1..60}).$(printf 'd%.0s' {1..60}).example.net
mid=$(printf 'a%.0s' {1..60}).$(printf 'b%.0s' {1..60}).$(printf 'c%.0s' {1..60}).$(printf 'd%.0s' {1..17}).example.net
hello() {                                     # hello LABEL S_CLIENT_OPTIONS: record length and padding
    local out=$(ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -trace "${@:2}" < /dev/null 2>&1)
    local pad=$(echo "$out" | sed -n 's/^ *extension_type=padding(21), length=\(.*\)/padding, data length \1/p' | head -1)
    printf '%-30s record length %s, %s\n' "$1" "$(echo "$out" | sed -n '/^Sent Record/,/Length = /s/^ *Length = //p' | head -1)" \
        "${pad:-no padding}"
}
short="-noservername -tls1_3 -ciphersuites TLS_AES_128_GCM_SHA256 -groups X25519 -sigalgs ecdsa_secp256r1_sha256"
hello "s_client" -servername www.example.net
hello "s_client -bugs" -servername www.example.net -bugs
hello "s_client -bugs, short hello" $short -bugs
hello "s_client, 212-byte name" -servername $mid
hello "s_client -bugs, 212-byte name" -servername $mid -bugs
hello "s_client -bugs, 255-byte name" -servername $long -bugs
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash padding.sh
# -> s_client                       record length 312, no padding
# -> s_client -bugs                 record length 512, padding, data length 196
# -> s_client -bugs, short hello    record length 172, no padding
# -> s_client, 212-byte name        record length 509, no padding
# -> s_client -bugs, 212-byte name  record length 514, padding, data length 1
# -> s_client -bugs, 255-byte name  record length 552, no padding
```

</details>

- **ClientHello mặc định của s_client rơi vào khoảng 256 tới 511 byte làm thiết bị F5 treo.** Độ dài record 312, không đệm, vì s_client không bật `SSL_OP_ALL`.
- **`-bugs` đệm 312 lên 512**, với $512 - 312 - 4 = 196$ byte dữ liệu padding.
- **Tên server 212 byte cho $L = 509$, nên chỉ đệm 1 byte.** $512 - 509 - 4 < 0$, nên dữ liệu padding là 1 byte, và thông điệp dài $509 + 5 = 514$ byte, quá 512.
- **Ngoài khoảng 256 tới 511 thì không đệm.** 172 byte quá ngắn, 552 byte đã đủ dài.

### 4.7. Extension còn lại của TLS 1.2

curl còn gửi bốn extension và một SCSV chỉ có nghĩa với TLS 1.2. Bảng dưới còn hai extension curl không gửi: `session_ticket`, chỉ dùng trong TLS 1.2, và `status_request`, vẫn dùng trong TLS 1.3. curl đặt `SSL_OP_NO_TICKET` ([openssl.c dòng 2769-2771](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L2769-L2771)), nên không gửi `session_ticket`. curl chỉ gửi `status_request` khi có option `--cert-status` ([dòng 3229-3230](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L3229-L3230)). Extension này xin OCSP stapling, tức trạng thái thu hồi của chứng chỉ do server gửi kèm ([certificate.md](../../certificate/certificate.md) mục 6). Cột thứ tư của bảng là phần server OpenSSL 3.0.2 kiểm, với link tới hàm parse trong extensions_srvr.c.

<div align="center">

| Extension | Byte trong capture | Việc của nó trong TLS 1.2 | Server OpenSSL kiểm gì | TLS 1.3 làm thế nào |
|:---|:---|:---|:---|:---|
| ec_point_formats (11) | `00 0b 00 04 03 00 01 02` | Cách mã hóa điểm EC client đọc được ([RFC 8422 mục 5.1.2](https://www.rfc-editor.org/rfc/rfc8422#section-5.1.2)) | Danh sách không rỗng và lấp đúng dữ liệu, sai thì `decode_error` ([dòng 223-244](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L223-L244)) | Mỗi nhóm một cách mã hóa cố định |
| next_protocol_negotiation (NPN, 13172) | `33 74 00 00` | Tiền thân của ALPN: server liệt kê, client chọn trong một thông điệp đã mã hóa ([draft-agl-tls-nextprotoneg-04 mục 3](https://datatracker.ietf.org/doc/html/draft-agl-tls-nextprotoneg-04#section-3)) | Không đọc dữ liệu ([dòng 405-416](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L405-L416)) | ALPN |
| encrypt_then_mac (22) | `00 16 00 00` | Tính MAC trên bản mã cho suite CBC ([RFC 7366 mục 3](https://www.rfc-editor.org/rfc/rfc7366#section-3)) | Không đọc dữ liệu ([dòng 527-534](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L527-L534)) | Chỉ có AEAD |
| extended_master_secret (23) | `00 17 00 00` | Master secret tính từ bản băm handshake ([RFC 7627 mục 4](https://www.rfc-editor.org/rfc/rfc7627#section-4)), chống tấn công triple handshake ([mục 6.1](https://www.rfc-editor.org/rfc/rfc7627#section-6.1)) | Dữ liệu rỗng, không thì `decode_error` ([dòng 915-930](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L915-L930)) | Key schedule đã gắn với transcript |
| renegotiation_info, qua SCSV `00 ff` | trong `cipher_suites` | Renegotiation an toàn ([RFC 5746 mục 3](https://www.rfc-editor.org/rfc/rfc5746#section-3)) | Extension `renegotiation_info`, nếu có, phải là `00` ở handshake đầu. Thiếu byte độ dài thì `decode_error`, độ dài khác 0 thì `handshake_failure` ([dòng 41-69](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L41-L69)) | Không có renegotiation |
| session_ticket (35) | không gửi | Xin hay trình session ticket ([RFC 5077 mục 3](https://www.rfc-editor.org/rfc/rfc5077#section-3)) | Không kiểm cú pháp. Ticket không giải mã được thì bị bỏ qua ([ssl_sess.c dòng 586-611](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_sess.c#L586-L611)) | `pre_shared_key` |
| status_request (5) | không gửi | Xin OCSP stapling ([RFC 6066 mục 8](https://www.rfc-editor.org/rfc/rfc6066#section-8)) | 1 byte `status_type`, khác OCSP thì bỏ qua phần còn lại. Với OCSP, hai vector 2 byte `responder_id_list` và `request_extensions`, sai thì `decode_error` ([dòng 301-400](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L301-L400)) | Vẫn dùng, phản hồi nằm trong Certificate ([authentication.md](../authentication/authentication.md) mục 2.3) |

</div>

Trong `ext_defs` của OpenSSL, mọi extension của bảng trên, trừ `status_request`, mang cờ `SSL_EXT_TLS1_2_AND_BELOW_ONLY`, như [ec_point_formats](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L157-L164) hay [extended_master_secret](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L274-L280). Khi đã chọn TLS 1.3, [`extension_is_relevant`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L522) trả 0 cho chúng, và hàm parse không chạy. `status_request` không mang cờ đó, vì TLS 1.3 vẫn dùng nó trong Certificate và CertificateRequest ([dòng 207-214](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L207-L214)). Vì vậy server vẫn parse nó trong ClientHello TLS 1.3.

Các ca `tls12_*` và `tls13_*` ở mục 5 gửi bốn extension TLS 1.2 của curl và SCSV `00 ff`, cộng `session_ticket`, `status_request` và một suite CBC:

- `tls12_like_curl`, không có `supported_versions`: server chọn TLS 1.2 và đáp năm extension `renegotiation_info ec_point_formats session_ticket encrypt_then_mac extended_master_secret`. `renegotiation_info` là câu trả lời cho SCSV.
- `tls12_no_scsv`: bỏ SCSV thì `renegotiation_info` biến mất khỏi ServerHello.
- `tls12_gcm`: suite AEAD thì server không đáp `encrypt_then_mac`, đúng như RFC 7366 mục 3 ([extensions_srvr.c dòng 1519-1531](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1519-L1531)).
- `tls12_bad_ec_point_formats`: danh sách định dạng điểm rỗng, `decode_error` từ `tls_parse_ctos_ec_pt_formats`.
- `tls12_bad_etm`: `encrypt_then_mac` mang 1 byte mà vẫn nhận ServerHello có `encrypt_then_mac`. [RFC 7366 mục 2](https://www.rfc-editor.org/rfc/rfc7366#section-2) đòi dữ liệu rỗng nhưng không nói bên nhận làm gì khi nó không rỗng, và hàm parse của OpenSSL không đọc dữ liệu.
- `tls12_bad_reneg`: thêm extension `renegotiation_info` mang 1 byte Finished giả ở handshake đầu, nhận `handshake_failure` với lý do `renegotiation mismatch`. [RFC 5746 mục 3.6](https://www.rfc-editor.org/rfc/rfc5746#section-3.6) bắt server hủy handshake trong trường hợp này.
- `tls12_unknown_ticket`: `session_ticket` mang 48 byte mà server chưa từng cấp. Server không giải mã được ticket, nên bỏ qua nó và làm handshake đầy đủ. ServerHello không chép lại session ID client gửi, trong khi [RFC 5077 mục 3.4](https://www.rfc-editor.org/rfc/rfc5077#section-3.4) bắt server chép lại khi nhận ticket. ServerHello còn có `session_ticket`, tức server sẽ cấp ticket mới.
- `tls12_bad_ems` và `tls13_bad_ems`: `extended_master_secret` mang 1 byte, trong khi nó phải rỗng. Đường TLS 1.2 trả `decode_error` từ `tls_parse_ctos_ems`. Đường TLS 1.3 trả ServerHello, vì hàm parse không chạy.
- `tls13_bad_status`: `status_request` chỉ có `01 00`, tức `status_type` OCSP rồi 1 trong 2 byte độ dài của `responder_id_list`. Server trả `decode_error` cả trên đường TLS 1.3, từ `tls_parse_ctos_status_request`.
- `tls13_like_curl`: thêm `supported_versions` thì server chọn TLS 1.3 và chỉ đáp `supported_versions key_share`.

Mọi ca TLS 1.2 gửi `session_ticket` và nhận ServerHello đều nhận session ID rỗng, như `tls12_like_curl`, `tls12_no_scsv` và `tls12_gcm`. Client gửi `session_ticket` rỗng thì server sẽ cấp ticket, và khi đó RFC 5077 mục 3.4 khuyến nghị (SHOULD) server trả session ID rỗng. OpenSSL làm đúng vậy, và làm cả khi bỏ qua một ticket lạ ([ssl_sess.c dòng 374-377](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_sess.c#L374-L377)). Ca `tls12_no_ticket` bỏ `session_ticket` và nhận một session ID 32 byte do server tự sinh. Server TLS 1.2 chỉ chép lại session ID khi nối lại đúng phiên đó (mục 3.3), còn ID trong các ca này là ID mới.

Server mặc định không đáp ba extension mà các ca TLS 1.2 gửi: `server_name`, `status_request` và `next_protocol_negotiation`. Server chỉ xác nhận `server_name` khi có callback SNI (mục 4.1), và s_server trong lab không cấu hình OCSP hay NPN. Không có callback thì OpenSSL không đáp ([`tls_handle_status_request`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L2060-L2102), [NPN ở extensions_srvr.c dòng 1449-1453](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1449-L1453)). Cùng `tls12_like_curl` gửi tới server có callback SNI thì ServerHello có thêm `server_name`, như dòng cuối của output ở mục 5.

### 4.8. Extension cho resumption

curl gửi `psk_key_exchange_modes` từ offset 291: `00 2d 00 02 01 01`, tức một chế độ `psk_dhe_ke`. Nó nói client chỉ chấp nhận nối lại phiên kèm một trao đổi khóa ECDHE mới ([RFC 8446 mục 4.2.9](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.9)), để giữ forward secrecy ([RFC 8446 mục 2.2](https://www.rfc-editor.org/rfc/rfc8446#section-2.2)). Danh sách chế độ phải có ít nhất một phần tử, không thì `decode_error` ([extensions_srvr.c dòng 547-551](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L547-L551)), như ca `psk_modes_empty`. `pre_shared_key` và `early_data` cần một PSK: ticket từ lần trước, hoặc một PSK hai bên thỏa thuận ngoài TLS (external PSK, [RFC 8446 mục 4.2.11](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.11)). Lần đầu curl không có PSK nào, nên ClientHello đầu tiên của curl không có hai extension đó. Cách chúng hoạt động nằm ở [resumption.md](../../resumption/resumption.md) mục 3 và mục 4.

`pre_shared_key` phải là extension cuối cùng của ClientHello ([RFC 8446 mục 4.2.11](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.11)). Binder của nó là HMAC trên bản băm transcript của cả ClientHello trừ chính danh sách binder ([RFC 8446 mục 4.2.11.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.11.2)). `pre_shared_key` đứng cuối để danh sách binder nằm ở cuối thông điệp. Nhờ vậy phần được băm là mọi byte của ClientHello tính tới trước danh sách binder. Vì `pre_shared_key` phải đứng cuối, OpenSSL viết `padding` ngay trước nó. Độ dài padding tùy độ dài cả thông điệp, kể cả `pre_shared_key` chưa viết, nên OpenSSL tính trước độ dài của `pre_shared_key` (mục 4.6, quy tắc 2). Có `pre_shared_key` mà thiếu `psk_key_exchange_modes` thì server phải hủy handshake (RFC 8446 mục 4.2.9). OpenSSL trả `missing_extension` từ [`final_psk`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1702-L1709), như ca `psk_no_modes`. Ba ca khác gửi một `pre_shared_key` giả:

- `psk_not_last`: `pre_shared_key` đứng đầu danh sách, `illegal_parameter` từ [dòng 589-596](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L589-L596) của `tls_collect_extensions`.
- `psk_unknown_ticket`: cùng ticket giả đặt ở cuối thì server không giải mã được ticket, bỏ qua PSK ([extensions_srvr.c dòng 1117-1118](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1117-L1118)) và làm handshake đầy đủ. ServerHello không có `pre_shared_key`.
- `psk_bad`: `pre_shared_key` chỉ có 3 byte `00 05 01`, tức danh sách identity khai dài 5 byte mà chỉ còn 1 byte. Server trả `decode_error` từ `tls_parse_ctos_psk`, trước khi parse các extension khác (bước 3g ở mục 6).

### 4.9. post_handshake_auth

`00 31 00 00` ở offset 232 là extension rỗng `post_handshake_auth` ([RFC 8446 mục 4.2.6](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.6)). Nó cho server biết client chịu gửi chứng chỉ khi được hỏi sau handshake. Không có nó thì server không được gửi CertificateRequest sau handshake. OpenSSL đòi extension này rỗng, không thì `decode_error` ([extensions_srvr.c dòng 1209-1219](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1209-L1219)), như ca `pha_nonempty`. curl bật nó bằng `SSL_CTX_set_post_handshake_auth` ([openssl.c dòng 2900](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L2900)). Xác thực sau handshake nằm ở [authentication.md](../authentication/authentication.md) mục 6.3, còn CertificateRequest ở [server-hello.md](../server-hello/server-hello.md) mục 7.

## 5. ClientHello viết bằng tay

ClientHello `valid` dài 174 byte, tính cả header handshake, với năm extension, đã đủ để server trả ServerHello TLS 1.3. Bỏ session ID thì còn 142 byte và vẫn đủ (`session_id_empty`). Đổi từng thứ một cho thấy server OpenSSL kiểm gì ở từng trường và từng extension, và bước kiểm nào bắt lỗi trước.

Chương trình dưới đây dựng ClientHello đó từ từng byte: header record, header handshake, năm trường cố định, rồi năm extension `server_name`, `supported_versions`, `supported_groups`, `key_share` và `signature_algorithms`. Khóa X25519 là khóa thật, sinh bằng OpenSSL. Chương trình gửi ClientHello tới web server và đọc record đầu tiên server trả. Đó là ServerHello, HelloRetryRequest, hoặc alert.

Phần lớn ca đổi đúng một trường của `valid`. Vài họ ca đổi một bộ trường đi cùng nhau để dựng một tình huống:

- Các ca `tls12_*` và `tls13_*` thêm bộ extension TLS 1.2 của curl, và bỏ hay đổi `supported_versions`.
- `grease_all` thêm GREASE vào mọi danh sách, các ca `psk_*` thêm extension của PSK, các ca `shares_*`, `groups_*` và `three_shares` đổi cả nhóm lẫn khóa.
- Trong mỗi họ, mỗi ca khác ca gốc của họ đúng một chỗ, như `tls12_no_scsv` chỉ khác `tls12_like_curl` ở SCSV.
- Ca có tên dạng `a+b` mang cùng lúc lỗi của hai ca `a` và `b`, để xem bước kiểm nào thắng (mục 6).

Lab chạy các ca với server mặc định, rồi chạy `valid`, `groups_x25519_p384` và `shares_x25519_p384` với server chỉ chấp nhận secp384r1 (`-groups P-384`). Cuối cùng lab chạy `tls12_like_curl` với server có callback SNI (`-servername www.example.net` cùng `-cert2` và `-key2`, mục 4.1). Server chạy bằng `server.sh` của mục 4.4, nên dưới mỗi alert, và dưới một kết nối đóng mà không có alert, có dòng `server:`. Dòng đó gồm tên hàm OpenSSL, chuỗi lý do và dòng source ở bản Ubuntu.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. craft sends one
# hand-built ClientHello per variant to the web server and prints the reply.
# Under each alert, and under a connection closed without one, it prints the
# server's own reason. A name a+b carries the errors of the two variants a and
# b at once. The server runs with its defaults, then accepts only P-384 for
# key exchange, then has an SNI callback. Needs no root:
#   unshare --user --map-root-user --net --mount bash craft.sh
. ./office.sh
. ./tlsnet.sh
. ./server.sh
send() {                                      # send VARIANT...: the reply, and the server's reason for a refusal
    for v in "$@"; do
        fresh
        reply=$(ip netns exec laptop ./craft 198.51.100.10 $v)
        echo "$reply"
        case $reply in *alert*|*closed*) reason ;; esac
    done
}
server
echo "== the ClientHello of section 5 and one change at a time"
send valid grease_ext dup_ext compression_1 compression_0_1 no_supported_versions share_not_in_groups \
    ext_length_minus_1 last_ext_length_plus_1 no_ext_block ext_block_empty oid_filters use_srtp
echo "== two errors at once"
send dup_ext+compression_1 compression_1+alpn_empty_name tls12_bad_ems+compression_1 psk_bad+compression_1 \
    sni_nul_byte+share_not_in_groups no_signature_algorithms+share_not_in_groups share_zero_x25519+rsa_sigalgs
echo "== record header"
send record_version_03ff record_version_0201 record_version_0401
echo "== fixed fields"
send legacy_version_0301 legacy_version_0300 random_zero session_id_empty session_id_33 suites_1303_first \
    suites_tls12_only suites_odd_length suites_empty fallback_scsv_tls13 tls12_fallback compression_0_ff
echo "== server_name and supported_versions"
send sni_two_names sni_nul_byte sni_256_bytes sni_type_1 versions_0303_0304 versions_empty versions_odd
echo "== supported_groups and key_share"
send groups_odd groups_trailing_byte no_supported_groups no_key_share empty_key_share share_extra_not_in_groups \
    share_extra_empty share_bad_point_31 share_p256_compressed share_zero_x25519 shares_x25519_twice \
    shares_wrong_order groups_p256_first groups_p384_first_empty_share groups_p384_p521_empty_share three_shares
echo "== signature algorithms, ALPN, PSK, post_handshake_auth, GREASE"
send no_signature_algorithms sigalgs_empty sigalgs_grease_only rsa_sigalgs sigcert_ecdsa sigcert_rsa_pss \
    alpn_empty_name psk_not_last psk_unknown_ticket psk_no_modes psk_modes_empty psk_bad pha_nonempty grease_all
echo "== TLS 1.2 extensions"
send tls12_like_curl tls12_no_scsv tls12_no_ticket tls12_gcm tls12_no_p256 tls12_legacy_0304 \
    tls12_bad_ec_point_formats tls12_unknown_ticket tls12_bad_etm tls12_bad_reneg tls12_bad_ems \
    tls13_like_curl tls13_bad_ems tls13_bad_status
tls_stop
server -groups P-384
echo "== server limited to P-384"
send valid groups_x25519_p384 shares_x25519_p384
tls_stop
server -servername www.example.net -cert2 /run/tls/www.pem -key2 /run/tls/www.key
echo "== server with an SNI callback for www.example.net"
send tls12_like_curl
```

```cpp
// Build a TLS 1.3 ClientHello byte by byte, send it to a server and print
// what comes back: a ServerHello (version, cipher suite, key share group and
// its extensions), a HelloRetryRequest, or an alert. The key shares are real
// public keys generated with OpenSSL. Most variants change one thing in the
// valid ClientHello; the program prints the size of the ClientHello it sent
// and the first message of the reply.
//   g++ -std=c++17 -O2 -Wall -Wextra craft.cpp -o craft -lcrypto
//   ./craft 198.51.100.10 valid
#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;

static void put(bytes& b, size_t v, int n) {
    for (int i = n - 1; i >= 0; i--) b.push_back(v >> (8 * i) & 0xff);
}
static void add(bytes& b, const bytes& x) { b.insert(b.end(), x.begin(), x.end()); }
static bytes vec(const bytes& body, int n) {          // a vector: n-byte length, then the bytes
    bytes b;
    put(b, body.size(), n);
    add(b, body);
    return b;
}
static bytes u16s(std::vector<unsigned> v) {
    bytes b;
    for (unsigned x : v) put(b, x, 2);
    return b;
}
static unsigned get(const bytes& b, size_t at, int n) {
    unsigned v = 0;
    for (int i = 0; i < n; i++) v = v << 8 | b.at(at + i);
    return v;
}

static bytes share(unsigned group, bool compressed = false) {   // KeyShareEntry with a fresh public key
    EVP_PKEY* key;
    if (group == 0x001d) key = EVP_PKEY_Q_keygen(nullptr, nullptr, "X25519");
    else key = EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", group == 0x0017 ? "P-256" : "P-384");
    unsigned char* pub = nullptr;
    size_t n = EVP_PKEY_get1_encoded_public_key(key, &pub);
    bytes point(pub, pub + n);                        // X25519: 32 bytes; EC: 04, x, y
    if (compressed) {                                 // 02 or 03 by the parity of y, then x
        bytes c = {static_cast<unsigned char>(2 | (point.back() & 1))};
        c.insert(c.end(), point.begin() + 1, point.begin() + 1 + (n - 1) / 2);
        point = c;
    }
    bytes entry;
    put(entry, group, 2);
    add(entry, vec(point, 2));
    OPENSSL_free(pub);
    EVP_PKEY_free(key);
    return entry;
}

struct ext {
    unsigned type;
    bytes data;
};

struct hello {
    unsigned record_version = 0x0301;                 // legacy_record_version of the record
    unsigned version = 0x0303;
    bytes random = bytes(32), session_id = bytes(32);
    bytes suites = u16s({0x1301, 0x1302, 0x1303});
    bytes compression = {0};
    std::vector<ext> exts;
    int length_error = 0;                             // added to the extensions length field
    int last_length_error = 0;                        // added to the length of the last extension
    bool no_extensions = false;                       // end the ClientHello after the compression methods
};

static hello valid() {
    hello h;
    RAND_bytes(h.random.data(), 32);
    RAND_bytes(h.session_id.data(), 32);
    std::string name = "www.example.net";
    bytes host = {0};                                 // name_type host_name
    add(host, vec(bytes(name.begin(), name.end()), 2));
    h.exts = {{0, vec(host, 2)},                                   // server_name
              {43, vec(u16s({0x0304}), 1)},                        // supported_versions
              {10, vec(u16s({0x001d}), 2)},                        // supported_groups
              {51, vec(share(0x001d), 2)},                         // key_share
              {13, vec(u16s({0x0403, 0x0804}), 2)}};               // signature_algorithms
    return h;
}

static ext* find(hello& h, unsigned type) {
    for (ext& e : h.exts)
        if (e.type == type) return &e;
    return nullptr;
}
static void drop(hello& h, unsigned type) {
    h.exts.erase(std::remove_if(h.exts.begin(), h.exts.end(), [&](const ext& e) { return e.type == type; }),
                 h.exts.end());
}

static hello build(const std::string& v) {
    hello h = valid();
    auto is = [&](std::initializer_list<const char*> names) {
        for (const char* n : names)
            if (v == n) return true;
        return false;
    };
    // fixed fields and the extension block
    if (v == "record_version_03ff") h.record_version = 0x03ff;
    if (v == "record_version_0201") h.record_version = 0x0201;
    if (v == "record_version_0401") h.record_version = 0x0401;
    if (v == "legacy_version_0301") h.version = 0x0301;
    if (v == "legacy_version_0300") h.version = 0x0300;
    if (v == "random_zero") h.random = bytes(32, 0);
    if (v == "session_id_empty") h.session_id = {};
    if (v == "session_id_33") h.session_id = bytes(33, 0x5a);
    if (v == "suites_1303_first") h.suites = u16s({0x1303, 0x1301});
    if (v == "suites_tls12_only") h.suites = u16s({0xc02b});
    if (v == "suites_odd_length") h.suites = {0x13, 0x01, 0x13};
    if (v == "suites_empty") h.suites = {};
    if (v == "fallback_scsv_tls13") add(h.suites, u16s({0x5600}));     // TLS_FALLBACK_SCSV
    if (is({"compression_1", "dup_ext+compression_1", "compression_1+alpn_empty_name",
            "tls12_bad_ems+compression_1", "psk_bad+compression_1"}))
        h.compression = {1};
    if (v == "compression_0_1") h.compression = {0, 1};
    if (v == "compression_0_ff") h.compression = {0, 0xff};          // ff is no compression method
    if (v == "no_ext_block") h.no_extensions = true;
    if (v == "ext_block_empty") h.exts = {};
    if (v == "ext_length_minus_1") h.length_error = -1;
    if (v == "last_ext_length_plus_1") h.last_length_error = 1;
    // the extension list
    if (v == "grease_ext") h.exts.insert(h.exts.begin(), {0x0a0a, {}});
    if (is({"dup_ext", "dup_ext+compression_1"})) h.exts.push_back(*find(h, 10));
    if (v == "oid_filters") h.exts.push_back({48, {0, 0}});            // allowed in CertificateRequest only
    if (v == "use_srtp") h.exts.push_back({14, {0, 2, 0, 1, 0}});     // a DTLS extension in OpenSSL
    if (v == "no_supported_versions") drop(h, 43);
    if (v == "versions_0303_0304") find(h, 43)->data = vec(u16s({0x0303, 0x0304}), 1);
    if (v == "versions_empty") find(h, 43)->data = vec({}, 1);
    if (v == "versions_odd") find(h, 43)->data = vec({0x03, 0x04, 0x03}, 1);
    if (is({"sni_two_names", "sni_nul_byte", "sni_256_bytes", "sni_nul_byte+share_not_in_groups"})) {
        std::string a = "www.example.net", b = "example.net";
        bytes names = {0};
        if (v != "sni_two_names" && v != "sni_256_bytes") a.push_back('\0');
        if (v == "sni_256_bytes") a = std::string(256 - b.size() - 1, 'a') + "." + b;
        add(names, vec(bytes(a.begin(), a.end()), 2));
        if (v == "sni_two_names") names.push_back(0), add(names, vec(bytes(b.begin(), b.end()), 2));
        find(h, 0)->data = vec(names, 2);
    }
    if (v == "sni_type_1") find(h, 0)->data[2] = 1;  // name_type 1 instead of host_name (0)
    if (is({"alpn_empty_name", "compression_1+alpn_empty_name"}))
        h.exts.push_back({16, vec({2, 'h', '2', 0}, 2)});              // "h2", then ""
    if (v == "pha_nonempty") h.exts.push_back({49, {0}});             // post_handshake_auth must be empty
    if (v == "sigcert_ecdsa") h.exts.push_back({50, vec(u16s({0x0403}), 2)});
    if (v == "sigcert_rsa_pss") h.exts.push_back({50, vec(u16s({0x0804}), 2)});
    // supported_groups, key_share, signature_algorithms
    if (is({"share_not_in_groups", "sni_nul_byte+share_not_in_groups",
            "no_signature_algorithms+share_not_in_groups"}))
        find(h, 10)->data = vec(u16s({0x0017}), 2);                    // the key share stays x25519
    if (v == "groups_odd") find(h, 10)->data = vec({0x00, 0x1d, 0x00}, 2);
    if (v == "groups_trailing_byte") find(h, 10)->data.push_back(0);  // one byte after the list
    if (v == "no_supported_groups") drop(h, 10);
    if (v == "no_key_share") drop(h, 51);
    if (v == "empty_key_share") find(h, 51)->data = vec({}, 2);
    if (is({"share_extra_not_in_groups", "share_extra_empty", "share_bad_point_31", "share_zero_x25519",
            "share_zero_x25519+rsa_sigalgs", "shares_x25519_twice"})) {
        bytes shares;
        if (v == "share_bad_point_31") put(shares, 0x001d, 2), add(shares, vec(bytes(31, 9), 2));
        else if (v.rfind("share_zero", 0) == 0) put(shares, 0x001d, 2), add(shares, vec(bytes(32, 0), 2));
        else shares = share(0x001d);
        if (v == "share_extra_not_in_groups") add(shares, share(0x0017));     // secp256r1 is not in the list
        if (v == "share_extra_empty") put(shares, 0x0017, 2), put(shares, 0, 2);  // secp256r1, empty key
        if (v == "shares_x25519_twice") add(shares, share(0x001d));
        find(h, 51)->data = vec(shares, 2);
    }
    if (is({"shares_wrong_order", "groups_p256_first"})) {     // groups x25519, secp256r1 or the reverse
        if (v == "shares_wrong_order") find(h, 10)->data = vec(u16s({0x001d, 0x0017}), 2);
        else find(h, 10)->data = vec(u16s({0x0017, 0x001d}), 2);
        bytes shares = share(0x0017);
        add(shares, share(0x001d));
        find(h, 51)->data = vec(shares, 2);
    }
    if (v == "share_p256_compressed") {
        find(h, 10)->data = vec(u16s({0x0017}), 2);
        find(h, 51)->data = vec(share(0x0017, true), 2);
    }
    if (is({"groups_p384_first_empty_share", "groups_p384_p521_empty_share"})) {
        if (v == "groups_p384_first_empty_share") find(h, 10)->data = vec(u16s({0x0018, 0x001d}), 2);
        else find(h, 10)->data = vec(u16s({0x0018, 0x0019}), 2);
        find(h, 51)->data = vec({}, 2);
    }
    if (is({"three_shares", "groups_x25519_p384", "shares_x25519_p384"})) {
        bool three = v == "three_shares";
        find(h, 10)->data = vec(three ? u16s({0x001d, 0x0017, 0x0018}) : u16s({0x001d, 0x0018}), 2);
        bytes shares = share(0x001d);
        if (three) add(shares, share(0x0017));
        if (v != "groups_x25519_p384") add(shares, share(0x0018));
        find(h, 51)->data = vec(shares, 2);
    }
    if (is({"no_signature_algorithms", "no_signature_algorithms+share_not_in_groups"})) drop(h, 13);
    if (v == "sigalgs_empty") find(h, 13)->data = vec({}, 2);
    if (v == "sigalgs_grease_only") find(h, 13)->data = vec(u16s({0x9a9a}), 2);
    if (is({"rsa_sigalgs", "share_zero_x25519+rsa_sigalgs"}))
        find(h, 13)->data = vec(u16s({0x0804}), 2);                    // rsa_pss_rsae_sha256 only
    if (v == "grease_all") {                          // GREASE values in every list, as Chrome sends
        h.suites.insert(h.suites.begin(), {0x5a, 0x5a});
        h.exts.insert(h.exts.begin(), {0x2a2a, {}});
        find(h, 43)->data = vec(u16s({0x7a7a, 0x0304}), 1);
        find(h, 10)->data = vec(u16s({0x3a3a, 0x001d}), 2);
        bytes shares = {0x3a, 0x3a, 0x00, 0x01, 0x00};
        add(shares, share(0x001d));
        find(h, 51)->data = vec(shares, 2);
        find(h, 13)->data = vec(u16s({0x9a9a, 0x0403, 0x0804}), 2);
        h.exts.push_back({0xfafa, {0}});
    }
    if (v.rfind("tls1", 0) == 0) {                    // tls12_* and tls13_*: the TLS 1.2 extensions of curl
        h.suites = u16s({0x1301, v == "tls12_gcm" ? 0xc02bu : 0xc023u});
        if (v != "tls12_no_scsv") add(h.suites, u16s({0x00ff}));
        if (v == "tls12_fallback") add(h.suites, u16s({0x5600}));
        if (v == "tls12_legacy_0304") h.version = 0x0304;
        if (v != "tls12_no_p256") find(h, 10)->data = vec(u16s({0x001d, 0x0017}), 2);
        if (v == "tls12_bad_ec_point_formats") h.exts.push_back({11, vec({}, 1)});   // ec_point_formats: none
        else h.exts.push_back({11, vec({0}, 1)});     // ec_point_formats: uncompressed
        if (v == "tls12_unknown_ticket") {            // session_ticket: a ticket the server never issued
            bytes ticket(48);
            RAND_bytes(ticket.data(), 48);
            h.exts.push_back({35, ticket});
        } else if (v != "tls12_no_ticket") {
            h.exts.push_back({35, {}});               // session_ticket: empty, asks for a ticket
        }
        if (v == "tls12_bad_etm") h.exts.push_back({22, {0}});    // encrypt_then_mac must be empty
        else h.exts.push_back({22, {}});              // encrypt_then_mac
        if (v == "tls12_bad_reneg")                   // renegotiation_info of 1 byte, must be empty here
            h.exts.push_back({65281, vec({0}, 1)});
        if (is({"tls12_bad_ems", "tls13_bad_ems", "tls12_bad_ems+compression_1"}))
            h.exts.push_back({23, {0}});              // extended_master_secret must be empty
        else h.exts.push_back({23, {}});
        if (v == "tls13_bad_status") h.exts.push_back({5, {1, 0}});   // status_request cut short
        else h.exts.push_back({5, {1, 0, 0, 0, 0}});  // status_request: ocsp, no responder ids, no extensions
        h.exts.push_back({13172, {}});                // next_protocol_negotiation
        if (v.rfind("tls13", 0) == 0) find(h, 43)->data = vec(u16s({0x0304, 0x0303}), 1);
        else drop(h, 43);
    }
    if (v == "psk_modes_empty") h.exts.push_back({45, vec({}, 1)});
    if (is({"psk_not_last", "psk_unknown_ticket", "psk_no_modes", "psk_bad", "psk_bad+compression_1"})) {
        bytes ticket(48), binder(32);
        RAND_bytes(ticket.data(), 48);
        bytes identity = vec(ticket, 2);
        put(identity, 0x12345678, 4);                 // obfuscated_ticket_age
        bytes psk = vec(identity, 2);
        add(psk, vec(vec(binder, 1), 2));
        if (v.rfind("psk_bad", 0) == 0) psk = {0x00, 0x05, 0x01};     // identities cut short
        if (v != "psk_no_modes") h.exts.push_back({45, vec({1}, 1)});      // psk_key_exchange_modes: psk_dhe_ke
        if (v == "psk_not_last") h.exts.insert(h.exts.begin(), {41, psk});
        else h.exts.push_back({41, psk});
    }
    return h;
}

static bytes encode(const hello& h) {
    bytes body;
    put(body, h.version, 2);
    add(body, h.random);
    add(body, vec(h.session_id, 1));
    add(body, vec(h.suites, 2));
    add(body, vec(h.compression, 1));
    bytes exts;
    for (const ext& e : h.exts) {
        put(exts, e.type, 2);
        put(exts, e.data.size() + (&e == &h.exts.back() ? h.last_length_error : 0), 2);
        add(exts, e.data);
    }
    if (!h.no_extensions) {
        put(body, exts.size() + h.length_error, 2);
        add(body, exts);
    }
    bytes msg = {1};                                  // msg_type client_hello
    add(msg, vec(body, 3));
    bytes record = {22};                              // content type 22, handshake
    put(record, h.record_version, 2);
    add(record, vec(msg, 2));
    return record;
}

static const char* alert_name(int d) {
    switch (d) {
        case 10: return "unexpected_message";
        case 40: return "handshake_failure";
        case 47: return "illegal_parameter";
        case 50: return "decode_error";
        case 70: return "protocol_version";
        case 80: return "internal_error";
        case 86: return "inappropriate_fallback";
        case 109: return "missing_extension";
        case 110: return "unsupported_extension";
        case 112: return "unrecognized_name";
        case 120: return "no_application_protocol";
    }
    return "?";
}

static std::string name(unsigned v) {                 // cipher suites, groups, versions, extensions
    switch (v) {
        case 0x1301: return "TLS_AES_128_GCM_SHA256";
        case 0x1302: return "TLS_AES_256_GCM_SHA384";
        case 0x1303: return "TLS_CHACHA20_POLY1305_SHA256";
        case 0xc023: return "TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256";
        case 0xc02b: return "TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256";
        case 0x001d: return "x25519";
        case 0x0017: return "secp256r1";
        case 0x0018: return "secp384r1";
        case 0x0019: return "secp521r1";
        case 0x0303: return "TLS 1.2";
        case 0x0304: return "TLS 1.3";
    }
    return std::to_string(v);
}

static std::string ext_name(unsigned t) {
    switch (t) {
        case 0: return "server_name";
        case 5: return "status_request";
        case 11: return "ec_point_formats";
        case 13172: return "next_protocol_negotiation";
        case 22: return "encrypt_then_mac";
        case 23: return "extended_master_secret";
        case 35: return "session_ticket";
        case 41: return "pre_shared_key";
        case 43: return "supported_versions";
        case 51: return "key_share";
        case 65281: return "renegotiation_info";
    }
    return std::to_string(t);
}

static std::string read_reply(int fd, const bytes& sent_id) {
    bytes in;
    unsigned char buf[16384];
    for (;;) {
        if (in.size() >= 5 && in.size() >= 5u + get(in, 3, 2)) break;   // one whole record
        pollfd p{fd, POLLIN, 0};
        if (poll(&p, 1, 2000) <= 0) return in.empty() ? "no reply within 2 s" : "incomplete record";
        ssize_t n = read(fd, buf, sizeof buf);
        if (n <= 0) return in.empty() ? "connection closed, no reply" : "incomplete record";
        in.insert(in.end(), buf, buf + n);
    }
    if (in[0] == 21) {
        int level = in[5], desc = in[6];
        return std::string("alert ") + (level == 2 ? "fatal" : "warning") + ", " + alert_name(desc) + " (" +
               std::to_string(desc) + ")";
    }
    if (in[0] != 22 || in[5] != 2) return "record type " + std::to_string(in[0]);
    size_t msg_end = 9 + get(in, 6, 3);               // the ServerHello ends here, inside its record
    if (msg_end > 5 + get(in, 3, 2)) return "ServerHello longer than its record";
    size_t p = 9;                                     // after record header and handshake header
    unsigned legacy = get(in, p, 2);
    bytes random(in.begin() + p + 2, in.begin() + p + 34);
    p += 34;
    size_t sid = in[p];
    p += 1 + sid;
    unsigned suite = get(in, p, 2);
    p += 3;                                           // cipher_suite, legacy_compression_method
    unsigned char hrr[32];                            // HelloRetryRequest: random = SHA-256("HelloRetryRequest")
    EVP_Digest("HelloRetryRequest", 17, hrr, nullptr, EVP_sha256(), nullptr);
    bool is_hrr = memcmp(random.data(), hrr, 32) == 0;
    unsigned version = legacy, group = 0;
    std::string exts;
    if (p + 2 <= msg_end) {                           // a TLS 1.2 ServerHello may have no extensions
        size_t end = p + 2 + get(in, p, 2);
        if (end > msg_end) return "ServerHello extensions longer than the message";
        for (p += 2; p + 4 <= end; p += 4 + get(in, p + 2, 2)) {
            unsigned type = get(in, p, 2);
            exts += " " + ext_name(type);
            if (type == 43) version = get(in, p + 4, 2);
            if (type == 51) group = get(in, p + 4, 2);
        }
    }
    std::string out = std::string(is_hrr ? "HelloRetryRequest" : "ServerHello") + ", " + name(version) + ", " +
                      name(suite);
    if (group) out += std::string(is_hrr ? ", selected_group " : ", ") + name(group);
    bool echo = sid == sent_id.size() && std::equal(sent_id.begin(), sent_id.end(), in.begin() + 44);
    out += ", session_id " + std::to_string(sid) + (echo ? " bytes echoed" : " bytes, not the sent one");
    out += ", extensions:" + exts;
    return out;
}

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    hello h = build(argv[2]);
    bytes record = encode(h);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(443);
    inet_pton(AF_INET, argv[1], &addr.sin_addr);
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) return 1;
    send(fd, record.data(), record.size(), 0);
    printf("%-43s %4zu bytes  %s\n", argv[2], record.size() - 5, read_reply(fd, h.session_id).c_str());
    close(fd);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra craft.cpp -o craft -lcrypto
unshare --user --map-root-user --net --mount bash craft.sh
# -> == the ClientHello of section 5 and one change at a time
# -> valid                                        174 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> grease_ext                                   178 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> dup_ext                                      182 bytes  alert fatal, illegal_parameter (47)
# ->       server: tls_collect_extensions: bad extension, ssl/statem/extensions.c:594
# -> compression_1                                174 bytes  alert fatal, decode_error (50)
# ->       server: tls_early_post_process_client_hello: no compression specified, ssl/statem/statem_srvr.c:1854
# -> compression_0_1                              175 bytes  alert fatal, illegal_parameter (47)
# ->       server: tls_early_post_process_client_hello: invalid compression algorithm, ssl/statem/statem_srvr.c:1938
# -> no_supported_versions                        167 bytes  alert fatal, handshake_failure (40)
# ->       server: tls_post_process_client_hello: no shared cipher, ssl/statem/statem_srvr.c:2220
# -> share_not_in_groups                          174 bytes  alert fatal, illegal_parameter (47)
# ->       server: tls_parse_ctos_key_share: bad key share, ssl/statem/extensions_srvr.c:646
# -> ext_length_minus_1                           174 bytes  alert fatal, decode_error (50)
# ->       server: tls_process_client_hello: length mismatch, ssl/statem/statem_srvr.c:1554
# -> last_ext_length_plus_1                       174 bytes  alert fatal, decode_error (50)
# ->       server: tls_collect_extensions: bad extension, ssl/statem/extensions.c:581
# -> no_ext_block                                  81 bytes  alert fatal, handshake_failure (40)
# ->       server: tls_post_process_client_hello: no shared cipher, ssl/statem/statem_srvr.c:2220
# -> ext_block_empty                               83 bytes  alert fatal, handshake_failure (40)
# ->       server: tls_post_process_client_hello: no shared cipher, ssl/statem/statem_srvr.c:2220
# -> oid_filters                                  180 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> use_srtp                                     183 bytes  alert fatal, illegal_parameter (47)
# ->       server: tls_collect_extensions: bad extension, ssl/statem/extensions.c:594
# -> == two errors at once
# -> dup_ext+compression_1                        182 bytes  alert fatal, illegal_parameter (47)
# ->       server: tls_collect_extensions: bad extension, ssl/statem/extensions.c:594
# -> compression_1+alpn_empty_name                184 bytes  alert fatal, decode_error (50)
# ->       server: tls_early_post_process_client_hello: no compression specified, ssl/statem/statem_srvr.c:1854
# -> tls12_bad_ems+compression_1                  201 bytes  alert fatal, decode_error (50)
# ->       server: tls_parse_ctos_ems: bad extension, ssl/statem/extensions_srvr.c:920
# -> psk_bad+compression_1                        187 bytes  alert fatal, decode_error (50)
# ->       server: tls_parse_ctos_psk: bad extension, ssl/statem/extensions_srvr.c:995
# -> sni_nul_byte+share_not_in_groups             175 bytes  alert fatal, unrecognized_name (112)
# ->       server: tls_parse_ctos_server_name: bad extension, ssl/statem/extensions_srvr.c:136
# -> no_signature_algorithms+share_not_in_groups  164 bytes  alert fatal, illegal_parameter (47)
# ->       server: tls_parse_ctos_key_share: bad key share, ssl/statem/extensions_srvr.c:646
# -> share_zero_x25519+rsa_sigalgs                172 bytes  alert fatal, handshake_failure (40)
# ->       server: tls_choose_sigalg: no suitable signature algorithm, ssl/t1_lib.c:3220
# -> == record header
# -> record_version_03ff                          174 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> record_version_0201                          174 bytes  connection closed, no reply
# ->       server: ssl3_get_record: wrong version number, ssl/record/ssl3_record.c:354
# -> record_version_0401                          174 bytes  connection closed, no reply
# ->       server: ssl3_get_record: wrong version number, ssl/record/ssl3_record.c:354
# -> == fixed fields
# -> legacy_version_0301                          174 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> legacy_version_0300                          174 bytes  alert fatal, handshake_failure (40)
# ->       server: tls_early_post_process_client_hello: bad legacy version, ssl/statem/statem_srvr.c:1657
# -> random_zero                                  174 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> session_id_empty                             142 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, x25519, session_id 0 bytes echoed, extensions: supported_versions key_share
# -> session_id_33                                175 bytes  alert fatal, decode_error (50)
# ->       server: tls_process_client_hello: length mismatch, ssl/statem/statem_srvr.c:1510
# -> suites_1303_first                            172 bytes  ServerHello, TLS 1.3, TLS_CHACHA20_POLY1305_SHA256, x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> suites_tls12_only                            170 bytes  alert fatal, handshake_failure (40)
# ->       server: tls_early_post_process_client_hello: no shared cipher, ssl/statem/statem_srvr.c:1742
# -> suites_odd_length                            171 bytes  alert fatal, decode_error (50)
# ->       server: ssl_cache_cipherlist: error in received cipher list, ssl/ssl_lib.c:5598
# -> suites_empty                                 168 bytes  alert fatal, illegal_parameter (47)
# ->       server: ssl_cache_cipherlist: no ciphers specified, ssl/ssl_lib.c:5593
# -> fallback_scsv_tls13                          176 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> tls12_fallback                               202 bytes  alert fatal, inappropriate_fallback (86)
# ->       server: tls_early_post_process_client_hello: inappropriate fallback, ssl/statem/statem_srvr.c:1729
# -> compression_0_ff                             175 bytes  alert fatal, illegal_parameter (47)
# ->       server: tls_early_post_process_client_hello: invalid compression algorithm, ssl/statem/statem_srvr.c:1938
# -> == server_name and supported_versions
# -> sni_two_names                                188 bytes  alert fatal, decode_error (50)
# ->       server: tls_parse_ctos_server_name: bad extension, ssl/statem/extensions_srvr.c:121
# -> sni_nul_byte                                 175 bytes  alert fatal, unrecognized_name (112)
# ->       server: tls_parse_ctos_server_name: bad extension, ssl/statem/extensions_srvr.c:136
# -> sni_256_bytes                                415 bytes  alert fatal, unrecognized_name (112)
# ->       server: tls_parse_ctos_server_name: bad extension, ssl/statem/extensions_srvr.c:131
# -> sni_type_1                                   174 bytes  alert fatal, decode_error (50)
# ->       server: tls_parse_ctos_server_name: bad extension, ssl/statem/extensions_srvr.c:121
# -> versions_0303_0304                           176 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> versions_empty                               172 bytes  alert fatal, protocol_version (70)
# ->       server: tls_early_post_process_client_hello: unsupported protocol, ssl/statem/statem_srvr.c:1657
# -> versions_odd                                 175 bytes  alert fatal, protocol_version (70)
# ->       server: tls_early_post_process_client_hello: length mismatch, ssl/statem/statem_srvr.c:1657
# -> == supported_groups and key_share
# -> groups_odd                                   175 bytes  alert fatal, decode_error (50)
# ->       server: tls_parse_ctos_supported_groups: bad extension, ssl/statem/extensions_srvr.c:896
# -> groups_trailing_byte                         175 bytes  alert fatal, decode_error (50)
# ->       server: tls_parse_ctos_supported_groups: bad extension, ssl/statem/extensions_srvr.c:896
# -> no_supported_groups                          166 bytes  alert fatal, missing_extension (109)
# ->       server: tls_parse_ctos_key_share: missing supported groups extension, ssl/statem/extensions_srvr.c:603
# -> no_key_share                                 132 bytes  alert fatal, missing_extension (109)
# ->       server: final_key_share: no suitable key share, ssl/statem/extensions.c:1395
# -> empty_key_share                              138 bytes  HelloRetryRequest, TLS 1.3, TLS_AES_128_GCM_SHA256, selected_group x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> share_extra_not_in_groups                    243 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> share_extra_empty                            178 bytes  alert fatal, decode_error (50)
# ->       server: tls_parse_ctos_key_share: length mismatch, ssl/statem/extensions_srvr.c:622
# -> share_bad_point_31                           173 bytes  alert fatal, illegal_parameter (47)
# ->       server: tls_parse_ctos_key_share: bad ecpoint, ssl/statem/extensions_srvr.c:669
# -> share_p256_compressed                        175 bytes  alert fatal, illegal_parameter (47)
# ->       server: tls_parse_ctos_key_share: bad ecpoint, ssl/statem/extensions_srvr.c:669
# -> share_zero_x25519                            174 bytes  alert fatal, internal_error (80)
# ->       server: ssl_derive: internal error, ssl/s3_lib.c:4806
# -> shares_x25519_twice                          210 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> shares_wrong_order                           245 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, secp256r1, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> groups_p256_first                            245 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, secp256r1, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> groups_p384_first_empty_share                140 bytes  HelloRetryRequest, TLS 1.3, TLS_AES_128_GCM_SHA256, selected_group x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> groups_p384_p521_empty_share                 140 bytes  HelloRetryRequest, TLS 1.3, TLS_AES_128_GCM_SHA256, selected_group secp521r1, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> three_shares                                 348 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> == signature algorithms, ALPN, PSK, post_handshake_auth, GREASE
# -> no_signature_algorithms                      164 bytes  alert fatal, missing_extension (109)
# ->       server: final_sig_algs: missing sigalgs extension, ssl/statem/extensions.c:1270
# -> sigalgs_empty                                170 bytes  alert fatal, decode_error (50)
# ->       server: tls_parse_ctos_sig_algs: bad extension, ssl/statem/extensions_srvr.c:288
# -> sigalgs_grease_only                          172 bytes  alert fatal, handshake_failure (40)
# ->       server: tls1_set_server_sigalgs: no shared signature algorithms, ssl/t1_lib.c:1714
# -> rsa_sigalgs                                  172 bytes  alert fatal, handshake_failure (40)
# ->       server: tls_choose_sigalg: no suitable signature algorithm, ssl/t1_lib.c:3220
# -> sigcert_ecdsa                                182 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> sigcert_rsa_pss                              182 bytes  alert fatal, handshake_failure (40)
# ->       server: tls_choose_sigalg: no suitable signature algorithm, ssl/t1_lib.c:3220
# -> alpn_empty_name                              184 bytes  alert fatal, decode_error (50)
# ->       server: tls_parse_ctos_alpn: bad extension, ssl/statem/extensions_srvr.c:442
# -> psk_not_last                                 275 bytes  alert fatal, illegal_parameter (47)
# ->       server: tls_collect_extensions: bad extension, ssl/statem/extensions.c:594
# -> psk_unknown_ticket                           275 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> psk_no_modes                                 269 bytes  alert fatal, missing_extension (109)
# ->       server: final_psk: missing psk kex modes extension, ssl/statem/extensions.c:1706
# -> psk_modes_empty                              179 bytes  alert fatal, decode_error (50)
# ->       server: tls_parse_ctos_psk_kex_modes: bad extension, ssl/statem/extensions_srvr.c:549
# -> psk_bad                                      187 bytes  alert fatal, decode_error (50)
# ->       server: tls_parse_ctos_psk: bad extension, ssl/statem/extensions_srvr.c:995
# -> pha_nonempty                                 179 bytes  alert fatal, decode_error (50)
# ->       server: tls_parse_ctos_post_handshake_auth: post handshake auth encoding err, ssl/statem/extensions_srvr.c:1215
# -> grease_all                                   196 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> == TLS 1.2 extensions
# -> tls12_like_curl                              200 bytes  ServerHello, TLS 1.2, TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256, session_id 0 bytes, not the sent one, extensions: renegotiation_info ec_point_formats session_ticket encrypt_then_mac extended_master_secret
# -> tls12_no_scsv                                198 bytes  ServerHello, TLS 1.2, TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256, session_id 0 bytes, not the sent one, extensions: ec_point_formats session_ticket encrypt_then_mac extended_master_secret
# -> tls12_no_ticket                              196 bytes  ServerHello, TLS 1.2, TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256, session_id 32 bytes, not the sent one, extensions: renegotiation_info ec_point_formats encrypt_then_mac extended_master_secret
# -> tls12_gcm                                    200 bytes  ServerHello, TLS 1.2, TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256, session_id 0 bytes, not the sent one, extensions: renegotiation_info ec_point_formats session_ticket extended_master_secret
# -> tls12_no_p256                                198 bytes  alert fatal, handshake_failure (40)
# ->       server: tls_post_process_client_hello: no shared cipher, ssl/statem/statem_srvr.c:2220
# -> tls12_legacy_0304                            200 bytes  ServerHello, TLS 1.2, TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256, session_id 0 bytes, not the sent one, extensions: renegotiation_info ec_point_formats session_ticket encrypt_then_mac extended_master_secret
# -> tls12_bad_ec_point_formats                   199 bytes  alert fatal, decode_error (50)
# ->       server: tls_parse_ctos_ec_pt_formats: bad extension, ssl/statem/extensions_srvr.c:230
# -> tls12_unknown_ticket                         248 bytes  ServerHello, TLS 1.2, TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256, session_id 0 bytes, not the sent one, extensions: renegotiation_info ec_point_formats session_ticket encrypt_then_mac extended_master_secret
# -> tls12_bad_etm                                201 bytes  ServerHello, TLS 1.2, TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256, session_id 0 bytes, not the sent one, extensions: renegotiation_info ec_point_formats session_ticket encrypt_then_mac extended_master_secret
# -> tls12_bad_reneg                              206 bytes  alert fatal, handshake_failure (40)
# ->       server: tls_parse_ctos_renegotiate: renegotiation mismatch, ssl/statem/extensions_srvr.c:56
# -> tls12_bad_ems                                201 bytes  alert fatal, decode_error (50)
# ->       server: tls_parse_ctos_ems: bad extension, ssl/statem/extensions_srvr.c:920
# -> tls13_like_curl                              209 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> tls13_bad_ems                                210 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, x25519, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> tls13_bad_status                             206 bytes  alert fatal, decode_error (50)
# ->       server: tls_parse_ctos_status_request: bad extension, ssl/statem/extensions_srvr.c:328
# -> == server limited to P-384
# -> valid                                        174 bytes  alert fatal, handshake_failure (40)
# ->       server: final_key_share: no suitable key share, ssl/statem/extensions.c:1395
# -> groups_x25519_p384                           176 bytes  HelloRetryRequest, TLS 1.3, TLS_AES_128_GCM_SHA256, selected_group secp384r1, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> shares_x25519_p384                           277 bytes  ServerHello, TLS 1.3, TLS_AES_128_GCM_SHA256, secp384r1, session_id 32 bytes echoed, extensions: supported_versions key_share
# -> == server with an SNI callback for www.example.net
# -> tls12_like_curl                              200 bytes  ServerHello, TLS 1.2, TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256, session_id 0 bytes, not the sent one, extensions: renegotiation_info server_name ec_point_formats session_ticket encrypt_then_mac extended_master_secret
```

</details>

ClientHello `valid` dài 174 byte, kể cả 4 byte header handshake:

<div align="center">

| Phần | Byte |
|:---|---:|
| Header handshake | 4 |
| `legacy_version`, `random` | 2 + 32 |
| `legacy_session_id` | 1 + 32 |
| `cipher_suites`, ba suite TLS 1.3 | 2 + 6 |
| `legacy_compression_methods` | 1 + 1 |
| Độ dài khối extension | 2 |
| `server_name` | 4 + 20 |
| `supported_versions`, chỉ TLS 1.3 | 4 + 3 |
| `supported_groups`, chỉ x25519 | 4 + 4 |
| `key_share`, một khóa X25519 | 4 + 38 |
| `signature_algorithms`, hai mã | 4 + 6 |
| Tổng | 174 |

</div>

Hai quy tắc chung của [RFC 8446 mục 6](https://www.rfc-editor.org/rfc/rfc8446#section-6) giải thích phần lớn alert. Thông điệp không đọc được theo cú pháp, như độ dài vượt ranh giới hay nằm ngoài khoảng của vector, nhận `decode_error`. Thông điệp đúng cú pháp nhưng giá trị sai nhận `illegal_parameter`. Không có tham số chung thì server trả `handshake_failure` hay `insufficient_security` ([RFC 8446 mục 4.1.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.1)). Nghĩa của từng alert nằm ở [message.md](../message.md) mục 7. Bảng dưới tóm tắt từng ca, cột cuối là chỗ note giải thích quy tắc. Chín ca có kết quả lệch RFC, và ô quy tắc của chúng mở đầu bằng "Lệch RFC": `compression_1`, `record_version_0401`, `legacy_version_0300`, `suites_empty`, `sni_two_names`, `versions_empty`, `versions_odd`, `share_zero_x25519` và `sigcert_rsa_pss`.

<div align="center">

| Ca | Đổi gì | Server trả | Quy tắc | Mục |
|:---|:---|:---|:---|:---|
| `valid` | không đổi | ServerHello TLS 1.3 | | |
| `grease_ext` | thêm extension `0a 0a` rỗng | ServerHello | Extension lạ phải bỏ qua | 7 |
| `dup_ext` | `supported_groups` hai lần | `illegal_parameter` | Không lặp loại | 6 |
| `compression_1` | nén `01` | `decode_error` | Lệch RFC: thiếu null, RFC đòi `illegal_parameter` | 3.5 |
| `compression_0_1`, `compression_0_ff` | nén `00 01`, `00 ff` | `illegal_parameter` | TLS 1.3 chỉ một byte 0 | 3.5 |
| `no_supported_versions` | bỏ `supported_versions` | `handshake_failure` | Đi đường TLS 1.2, không có suite chung | 4.2 |
| `share_not_in_groups` | nhóm secp256r1, khóa x25519 | `illegal_parameter` | Khóa thuộc nhóm đã liệt kê (MAY) | 4.3 |
| `ext_length_minus_1` | độ dài khối extension bớt 1 | `decode_error` | Thừa 1 byte sau khối | 6 |
| `last_ext_length_plus_1` | độ dài extension cuối thêm 1 | `decode_error` | Header extension vượt khối | 6 |
| `no_ext_block`, `ext_block_empty` | không có khối extension, khối rỗng | `handshake_failure` | Khối có thể vắng hay rỗng (cú pháp TLS 1.2), rồi không có suite TLS 1.2 chung | 2, 4.2 |
| `oid_filters` | thêm extension 48 | ServerHello | OpenSSL 3.0.2 không biết loại 48 | 5 |
| `use_srtp` | thêm extension 14 | `illegal_parameter` | RFC 5764 mục 9 chỉ cho dùng với DTLS, OpenSSL từ chối trên TLS | 5 |
| `dup_ext+compression_1` | hai lỗi | `illegal_parameter` | `tls_collect_extensions` chạy trước kiểm nén | 6 |
| `compression_1+alpn_empty_name` | hai lỗi | `decode_error` từ kiểm nén | Kiểm nén chạy trước parse extension | 6 |
| `tls12_bad_ems+compression_1`, `psk_bad+compression_1` | hai lỗi | `decode_error` từ EMS, từ PSK | EMS và PSK được parse trước kiểm nén | 6 |
| `sni_nul_byte+share_not_in_groups` | hai lỗi | `unrecognized_name` | `server_name` đứng trước `key_share` trong bảng | 6 |
| `no_signature_algorithms+share_not_in_groups` | hai lỗi | `illegal_parameter` | Hàm parse chạy trước hàm `final_*` | 6 |
| `share_zero_x25519+rsa_sigalgs` | hai lỗi | `handshake_failure` | Chọn chữ ký chạy trước tính bí mật chung | 6 |
| `record_version_03ff` | header record `03 ff` | ServerHello | Chỉ kiểm byte đầu | 2 |
| `record_version_0201` | header record `02 01` | đóng kết nối, không alert | Phụ lục D.5 khuyên từ chối version dưới `03 00` | 2 |
| `record_version_0401` | header record `04 01` | đóng kết nối, không alert | Lệch RFC: mục 5.1 bắt bỏ qua trường này, OpenSSL đòi byte đầu `03` | 2 |
| `legacy_version_0301` | `03 01` | ServerHello TLS 1.3 | Phiên bản chọn theo `supported_versions` | 3.1 |
| `legacy_version_0300` | `03 00` | `handshake_failure` | Lệch RFC: RFC đòi `protocol_version`, OpenSSL trả lời theo SSL 3.0 | 3.1 |
| `random_zero` | random toàn 0 | ServerHello | Không kiểm | 3.2 |
| `session_id_empty` | session ID rỗng | ServerHello, chép 0 byte | Rỗng là hợp lệ | 3.3 |
| `session_id_33` | session ID 33 byte | `decode_error` | Tối đa 32 | 3.3 |
| `suites_1303_first` | ChaCha20 lên đầu | ServerHello ChaCha20 | Theo thứ tự client | 3.4 |
| `suites_tls12_only` | chỉ `c0 2b` | `handshake_failure` | Không có suite TLS 1.3 chung | 3.4 |
| `suites_odd_length` | 3 byte suite | `decode_error` | Danh sách 2 byte một suite | 3.4 |
| `suites_empty` | không có suite | `illegal_parameter` | Lệch RFC: RFC đòi `decode_error` | 3.4 |
| `fallback_scsv_tls13`, `tls12_fallback` | thêm `56 00` | ServerHello, `inappropriate_fallback` | Hạ phiên bản thì hỏng | 3.4 |
| `sni_two_names` | hai tên | `decode_error` | Lệch RFC: hai tên cùng loại là lỗi giá trị, RFC 8446 mục 6 cho `illegal_parameter`, OpenSSL coi là lỗi cú pháp | 4.1 |
| `sni_nul_byte` | byte 0 trong tên | `unrecognized_name` | Tên không chứa byte 0 | 4.1 |
| `sni_256_bytes` | tên 256 byte | `unrecognized_name` | Tên tối đa 255 byte | 4.1 |
| `sni_type_1` | `name_type` 1 | `decode_error` | OpenSSL chỉ biết loại host_name | 4.1 |
| `versions_0303_0304` | TLS 1.2 trước TLS 1.3 | ServerHello TLS 1.3 | Server lấy bản cao nhất | 4.2 |
| `versions_empty`, `versions_odd` | danh sách rỗng, danh sách 3 byte | `protocol_version` | Lệch RFC: RFC đòi `decode_error`, OpenSSL đổi mọi lỗi phiên bản thành 70 | 4.2 |
| `share_zero_x25519` | khóa X25519 toàn byte 0 | `internal_error` | Lệch RFC: mục 6.2 dành `internal_error` cho lỗi không liên quan tới bên kia | 4.3 |
| Các ca khác của bảng mục 4.3 | `supported_groups` và `key_share` | xem bảng mục 4.3 | Bảy điểm kiểm của mục 4.3 | 4.3 |
| `no_signature_algorithms` | bỏ `signature_algorithms` | `missing_extension` | [RFC 8446 mục 9.2](https://www.rfc-editor.org/rfc/rfc8446#section-9.2) | 4.4 |
| `sigalgs_empty`, `sigalgs_grease_only` | danh sách rỗng, chỉ GREASE | `decode_error`, `handshake_failure` | Ít nhất một mã, có mã chung | 4.4 |
| `rsa_sigalgs` | chỉ `08 04` | `handshake_failure` | Có mã hợp khóa ECDSA của server | 4.4 |
| `sigcert_ecdsa` | thêm `signature_algorithms_cert` với `04 03` | ServerHello | Chữ ký trong chứng chỉ khớp | 4.4 |
| `sigcert_rsa_pss` | thêm `signature_algorithms_cert` với `08 04` | `handshake_failure` | Lệch RFC: không có chuỗi khớp thì RFC khuyên vẫn gửi chuỗi, OpenSSL bắt khớp | 4.4 |
| `alpn_empty_name` | chuỗi ALPN rỗng | `decode_error` | Cấm chuỗi rỗng | 4.5 |
| `psk_not_last`, `psk_unknown_ticket` | ticket giả | `illegal_parameter`, ServerHello | `pre_shared_key` đứng cuối | 4.8 |
| `psk_bad` | `pre_shared_key` 3 byte, bị cắt cụt | `decode_error` | Lỗi cú pháp | 4.8 |
| `psk_no_modes`, `psk_modes_empty` | thiếu hay rỗng `psk_key_exchange_modes` | `missing_extension`, `decode_error` | [RFC 8446 mục 4.2.9](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.9) | 4.8 |
| `pha_nonempty` | `post_handshake_auth` 1 byte | `decode_error` | Extension phải rỗng | 4.9 |
| `grease_all` | GREASE ở mọi danh sách | ServerHello | Giá trị lạ phải bỏ qua | 7 |
| `tls12_*`, `tls13_*` | bộ extension TLS 1.2 | xem mục 4.7 | | 3.1, 4.3, 4.7 |
| `valid`, `groups_x25519_p384`, `shares_x25519_p384` | server chỉ chấp nhận secp384r1 | `handshake_failure`, HelloRetryRequest, ServerHello | Đoán nhóm | 4.3 |
| `tls12_like_curl` | server có callback SNI | ServerHello có thêm `server_name` | Server dùng tên thì xác nhận | 4.1 |

</div>

Năm điểm cần nói thêm:

- **`oid_filters` được bỏ qua, không bị từ chối.** [RFC 8446 mục 4.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2) chỉ cho `oid_filters` (48) nằm trong CertificateRequest. Bên nhận gặp extension nó biết mà nằm sai thông điệp thì phải hủy handshake bằng `illegal_parameter`. Nhưng OpenSSL 3.0.2 không có loại 48 trong `ext_defs`. Với nó đây là extension lạ, và [`verify_extension`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L487-L489) cho qua. Quy tắc "sai thông điệp" chỉ áp được cho extension mà bản cài biết.
- **`use_srtp` bị từ chối vì OpenSSL chỉ cài nó cho DTLS.** Lý do không phải sai cú pháp hay sai thông điệp. Bảng ở [RFC 8446 mục 4.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2) ghi `use_srtp` ([RFC 5764](https://www.rfc-editor.org/rfc/rfc5764)) được phép trong ClientHello. Nhưng [RFC 5764 mục 9](https://www.rfc-editor.org/rfc/rfc5764#section-9) chỉ cho dùng extension này với DTLS, không với TLS, nên việc OpenSSL từ chối nó trên kết nối TLS không lệch RFC. Riêng mã alert `illegal_parameter` là lựa chọn của OpenSSL, vì RFC không nêu alert cho trường hợp này. [`validate_context`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L389-L403) có hai nhánh: extension không được phép trong thông điệp này, hay extension chỉ dành cho DTLS. Mọi dòng của `ext_defs` trong OpenSSL đều cho phép ClientHello, nên nhánh thứ nhất không bao giờ chạy với ClientHello. `use_srtp` (14) mang cờ `SSL_EXT_DTLS_ONLY` ([dòng 241-247](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L241-L247)) và rơi vào nhánh thứ hai, rồi `tls_collect_extensions` trả `illegal_parameter` ở `extensions.c:594`, cùng dòng với `dup_ext` và `psk_not_last`.
- **Hai lỗi độ dài cho hai chỗ kiểm khác nhau.** `ext_length_minus_1` để thừa 1 byte sau khối extension, và `tls_process_client_hello` bắt ở `statem_srvr.c:1554`. `last_ext_length_plus_1` giữ đúng độ dài khối nhưng extension cuối khai dài hơn phần còn lại, và `tls_collect_extensions` bắt ở `extensions.c:581`.
- **Giá trị lạ được bỏ qua trong các danh sách để thương lượng.** Suite, extension, nhóm, khóa, thuật toán chữ ký, phiên bản, chế độ PSK và PSK đều là danh sách client đề nghị để server chọn. Ở đó OpenSSL bỏ qua giá trị nó không biết, miễn danh sách còn một giá trị dùng được: `grease_ext`, `oid_filters`, `grease_all` và `psk_unknown_ticket` đều nhận ServerHello. `sigalgs_grease_only` chỉ có `9a 9a`, nên bỏ GREASE xong thì không còn mã chung, và nhận `handshake_failure`. Ngoài các danh sách đó, giá trị lạ có thể bị từ chối: `name_type` 1 trong `server_name` nhận `decode_error` (`sni_type_1`), và danh sách nén TLS 1.3 có mã lạ `ff` nhận `illegal_parameter` (`compression_0_ff`).
- **Với extension nó biết, OpenSSL chỉ kiểm phần mà hàm parse đọc** (mục 4). `groups_trailing_byte` thừa 1 byte sau danh sách nhóm và nhận `decode_error`, vì danh sách phải lấp đúng dữ liệu của extension. `tls12_bad_etm` mang 1 byte trong `encrypt_then_mac`, extension mà RFC 7366 đòi rỗng, và vẫn nhận ServerHello, vì hàm parse của nó không đọc dữ liệu.

## 6. Xử lý ClientHello ở server

Server OpenSSL 3.0.2 xử lý ClientHello qua bốn hàm, theo thứ tự cố định: `tls_process_client_hello` (bước 1), `tls_collect_extensions` (bước 2), [`tls_early_post_process_client_hello`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1587-L2054) (bước 3) và `tls_post_process_client_hello` (bước 4). Một điểm kiểm cuối nằm ngoài bốn hàm đó, lúc server dựng ServerHello (bước 5). Bảng dưới đánh số theo hàm, và 3a tới 3k là các lệnh kiểm bên trong bước 3, theo thứ tự chạy. Bước kiểm hỏng đầu tiên quyết định alert. Nhiều bước dùng chung một mã, như `decode_error`, nên mã alert không cho biết bước nào hỏng.

<div align="center">

| Bước | Hàm hay lệnh kiểm | Kiểm | Alert | Ca |
|---:|:---|:---|:---|:---|
| 1 | [`tls_process_client_hello`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1375-L1585) | Tách trường cố định và các vector | `decode_error` | `session_id_33`, `ext_length_minus_1` |
| 2 | [`tls_collect_extensions`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L547-L666) | Header extension, extension của DTLS, lặp, PSK không cuối | `decode_error`, `illegal_parameter` | `last_ext_length_plus_1`, `use_srtp`, `dup_ext`, `psk_not_last` |
| 3a | [`ssl_choose_server_version`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1747-L1882) | Phiên bản | `protocol_version`, trên dây thành `handshake_failure` với `03 00` (mục 3.1) | `versions_empty`, `versions_odd`, `legacy_version_0300` |
| 3b | [ranh giới record](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1661-L1665) | ClientHello TLS 1.3 kết thúc ở cuối record | `unexpected_message` | [message.md](../message.md) mục 3, ca 5 |
| 3c | [`ssl_cache_cipherlist`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c#L5565-L5579) | Danh sách suite không rỗng, độ dài chẵn | `illegal_parameter`, `decode_error` | `suites_empty`, `suites_odd_length` |
| 3d | [SCSV](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1707-L1734) | TLS_FALLBACK_SCSV khi phiên bản bị hạ | `inappropriate_fallback` | `tls12_fallback` |
| 3e | [`ssl3_choose_cipher`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1736-L1756), chỉ TLS 1.3 | Suite chung | `handshake_failure` | `suites_tls12_only` |
| 3f | [parse sớm EMS](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1758-L1764) | `extended_master_secret` rỗng | `decode_error` | `tls12_bad_ems` |
| 3g | [`ssl_get_prev_session`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_sess.c#L575-L583), TLS 1.3 | Parse `psk_key_exchange_modes` và `pre_shared_key` | `decode_error` | `psk_modes_empty`, `psk_bad`, `psk_bad+compression_1` |
| 3h | [kiểm null](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1847-L1856) | Nén có `00` | `decode_error` | `compression_1` |
| 3i | [`tls_parse_all_extensions`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L728-L761) | Hàm `parse_ctos` của từng extension trong [extensions_srvr.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c), rồi các hàm `final_*`, gồm cả ALPN của TLS 1.3 | `decode_error`, `illegal_parameter`, `unrecognized_name`, `missing_extension`, `handshake_failure`, `no_application_protocol` | `sni_*`, ca của mục 4.3 trừ `share_zero_x25519`, `no_signature_algorithms`, `alpn_empty_name`, `psk_no_modes`, `tls12_bad_ec_point_formats`, `tls12_bad_reneg`, `tls13_bad_status`, lab mục 4.5 |
| 3j | [kiểm nén TLS 1.3](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1931-L1942) | Đúng một byte | `illegal_parameter` | `compression_0_1`, `compression_0_ff` |
| 3k | [`tls1_set_server_sigalgs`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1706-L1716), gọi ở [statem_srvr.c dòng 2034](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L2034) | Có thuật toán chữ ký chung | `handshake_failure` | `sigalgs_grease_only` |
| 4 | [`tls_post_process_client_hello`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L2184-L2278) | Suite của TLS 1.2, thuật toán chữ ký hợp khóa | `handshake_failure` | `no_supported_versions`, `no_ext_block`, `tls12_no_p256`, `rsa_sigalgs`, `sigcert_rsa_pss`, lab mục 4.4 |
| 5 | [`tls_construct_stoc_key_share`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1577), khi dựng ServerHello | Bí mật chung ECDHE khác 0 | `internal_error` | `share_zero_x25519` |

</div>

Đi qua từng hàm:

1. **`tls_process_client_hello` tách các trường theo tiền tố độ dài, chưa kiểm giá trị.** Nó đọc `legacy_version`, 32 byte random, rồi ba vector với tiền tố độ dài của chúng. Không còn byte nào sau danh sách nén thì coi như không có extension. Còn byte thì khối extension phải dùng hết phần còn lại của thông điệp ([dòng 1548-1557](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1548-L1557)).
2. **`tls_collect_extensions` gom extension vào một mảng theo vị trí trong [bảng extension](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L122-L386), không theo thứ tự trên dây.** Mỗi vòng lặp đọc 2 byte loại và vector dữ liệu ([dòng 579-583](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L579-L583)). Rồi nó tra bảng: loại lạ thì bỏ qua, loại đã biết thì kiểm ngữ cảnh, kiểm lặp, và kiểm `pre_shared_key` có đứng cuối không ([dòng 589-596](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L589-L596)). Bước kiểm extension không được yêu cầu (unsolicited extension, alert `unsupported_extension`) ở [dòng 612-628](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L612-L628) không áp cho ClientHello, vì ClientHello là thông điệp đề nghị, chưa đáp lại gì.
3. **`tls_early_post_process_client_hello` chọn phiên bản và suite TLS 1.3, rồi xử lý extension.** Nó chọn phiên bản trước, vì mọi bước sau phụ thuộc phiên bản, và đọc `supported_versions` ngay tại đây chứ không đợi tới lúc parse extension. Rồi nó kiểm ranh giới record, danh sách suite, các SCSV, và chọn suite nếu là TLS 1.3. Ba extension được parse sớm hơn các extension khác, ở hai chỗ: `extended_master_secret` (3f), và với TLS 1.3, `psk_key_exchange_modes` cùng `pre_shared_key` trong `ssl_get_prev_session` (3g). Mỗi extension có cờ `parsed`, nên lượt parse sau bỏ qua chúng ([extensions.c dòng 689-693](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L689-L693)). Sau đó nó kiểm nén null (3h), rồi `tls_parse_all_extensions` chạy `parse_ctos` của từng extension còn lại theo thứ tự bảng ([dòng 738-743](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L738-L743)). Thứ tự bảng là `renegotiation_info`, `server_name`, `max_fragment_length`, `srp`, `ec_point_formats`, `supported_groups`, `session_ticket`, `status_request`, NPN, ALPN, `use_srtp`, `encrypt_then_mac`, `signed_certificate_timestamp`, `extended_master_secret`, `signature_algorithms_cert`, `post_handshake_auth`, `signature_algorithms`, `supported_versions`, `psk_key_exchange_modes`, `key_share`, `cookie`, `cryptopro_bug`, `early_data`, `certificate_authorities`, `padding` và `pre_shared_key`. Dòng `cryptopro_bug` và dòng `padding` không có hàm parse. Sau các hàm `parse_ctos` là các hàm `final_*`, chạy cho mọi dòng có hàm `final` và cho phép ClientHello, kể cả extension vắng mặt ([dòng 750-757](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L750-L757)). Nhờ vậy `final_sig_algs`, `final_key_share` và `final_psk` phát hiện được extension bị thiếu, và `final_key_share` quyết định gửi HelloRetryRequest. Sau đó, chỉ với TLS 1.3, hàm kiểm danh sách nén dài đúng một byte (3j). Cuối cùng, với mọi phiên bản khi không nối lại phiên, nó tìm thuật toán chữ ký chung (3k).
4. **`tls_post_process_client_hello` chọn suite TLS 1.2 và thuật toán chữ ký.** Với TLS 1.2, nó chọn suite ở đây, sau khi đã biết chứng chỉ nào dùng được ([dòng 2214-2225](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L2214-L2225)). Rồi nó chọn thuật toán chữ ký hợp với khóa của server bằng `tls_choose_sigalg` ([dòng 2226-2230](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L2226-L2230)) và gọi callback OCSP. Callback ALPN chỉ chạy ở đây với TLS 1.2 ([dòng 2272](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L2272)). Với TLS 1.3, nó đã chạy ở bước 3i.
5. **Khi dựng ServerHello, `tls_construct_stoc_key_share` tính bí mật chung ECDHE.** Đây là chỗ khóa X25519 bậc nhỏ của client bị bắt (mục 4.3, điểm kiểm 7).

Một ClientHello có thể vi phạm nhiều bước kiểm, và bước chạy trước quyết định alert. Các ca `a+b` ở mục 5 cho thấy điều đó:

- `dup_ext+compression_1` nhận `illegal_parameter` ở `extensions.c:594`, vì bước 2 chạy trước kiểm nén (3h). Chỉ có nén `01` thì nhận `decode_error`.
- `tls12_bad_ems+compression_1` và `psk_bad+compression_1` nhận `decode_error` từ `tls_parse_ctos_ems` và `tls_parse_ctos_psk`, không từ kiểm nén, vì 3f và 3g chạy trước 3h.
- `compression_1+alpn_empty_name` nhận `decode_error` từ kiểm nén ở `statem_srvr.c:1854`, không từ `tls_parse_ctos_alpn`, vì 3h chạy trước 3i.
- `sni_nul_byte+share_not_in_groups` nhận `unrecognized_name`, vì `server_name` đứng trước `key_share` trong bảng. `no_signature_algorithms+share_not_in_groups` nhận `illegal_parameter` từ `key_share`, vì hàm parse của `key_share` chạy trước `final_sig_algs`.
- `share_zero_x25519+rsa_sigalgs` nhận `handshake_failure` từ `tls_choose_sigalg`, vì bước 4 chạy trước bước 5.

Thứ tự cũng giải thích các alert một lỗi. `compression_1` nhận `decode_error` từ 3h. Bước 3j mới là nơi kiểm đúng quy tắc của TLS 1.3, nhưng không có dịp chạy. `no_supported_versions` hỏng ở bước 4 chứ không ở 3e, vì phiên bản đã chọn là TLS 1.2, và TLS 1.2 chọn suite muộn hơn.

> RFC 8446 mục 4.2 cho phép extension xếp theo thứ tự bất kỳ, trừ `pre_shared_key` phải đứng cuối. Server OpenSSL 3.0.2 xếp lại mọi extension theo bảng của nó trước khi parse, nên không xét thứ tự. Chrome dựa vào quy tắc thứ tự bất kỳ của RFC khi xáo thứ tự extension (extension permutation, mục 7).

## 7. Dấu vân tay ClientHello

ClientHello cho người đứng giữa đường biết phần mềm client: curl với OpenSSL, một trình duyệt, hay một chương trình khác. Lý do là mỗi thư viện TLS xây ClientHello theo cách riêng: danh sách suite, danh sách nhóm, extension nào có mặt và theo thứ tự nào. Các lựa chọn đó cố định với mỗi phiên bản thư viện và mỗi cấu hình, và ClientHello là bản rõ. Hai lần tải của curl ở mục 2 có random khác nhau nhưng cùng một JA3.

JA3 ([salesforce/ja3](https://github.com/salesforce/ja3)), do Salesforce công bố năm 2017, gom các lựa chọn đó thành một chuỗi. Nó lấy năm trường theo thứ tự: `legacy_version`, các suite, các loại extension theo thứ tự trên dây, các nhóm, các định dạng điểm EC. Mỗi giá trị viết bằng số thập phân, nối bằng `-` trong một trường và `,` giữa các trường, bỏ mọi giá trị GREASE. Chuỗi được băm MD5. `hello_dump` ở mục 2 tính lại JA3 của curl từ các trường nó đã parse:

<div align="center">

| Phần | Giá trị của curl 7.81 |
|:---|:---|
| `legacy_version` | 771, tức `03 03` |
| Suite | 31 số, từ 4866 (`13 02`) tới 255 (`00 ff`) |
| Extension | `0-11-10-13172-16-22-23-49-13-43-45-51-21` |
| Nhóm | `29-23-30-25-24-256-257-258-259-260` |
| Định dạng điểm | `0-1-2` |
| MD5 | `4ea056e63b7910cbf543f0c095064dfe` |

</div>

Wireshark 3.6 tính cùng giá trị đó cho frame 4 của `hello.pcap`, ở hai dòng cuối của khung chi tiết. Nhãn `TLSv1.3 Record Layer` không lấy từ header record, vì dòng `Version` ngay dưới nhãn đó vẫn là `TLS 1.0 (0x0301)`:

<p align="center">
  <img src="images/hello_ja3.svg" alt="Khung chi tiết Wireshark 3.6 của frame 4 trong hello.pcap, Client Hello 583 byte trên dây. Transport Layer Security mở ra TLSv1.3 Record Layer với Content Type Handshake (22), Version TLS 1.0 (0x0301), Length 512, rồi Handshake Protocol Client Hello, gồm Cipher Suites 31 suites, Compression Methods 1 method, rồi 13 extension thu gọn theo thứ tự server_name len 20, ec_point_formats len 4, supported_groups len 22, next_protocol_negotiation len 0, application_layer_protocol_negotiation len 14, encrypt_then_mac len 0, extended_master_secret len 0, post_handshake_auth len 0, signature_algorithms len 42, supported_versions len 5, psk_key_exchange_modes len 2, key_share len 38, padding len 174. Hai dòng cuối là JA3 Fullstring bắt đầu bằng 771,4866-4867-4865 và JA3 bằng 4ea056e63b7910cbf543f0c095064dfe">
</p>

Dissector TLS của Wireshark chỉ ghi version của record khi chưa biết phiên bản của kết nối. Đã biết thì nó ghi phiên bản đó ([packet-tls.c dòng 1900-1916](https://github.com/wireshark/wireshark/blob/wireshark-3.6.2/epan/dissectors/packet-tls.c#L1900-L1916)), và phiên bản này lấy từ ServerHello ([dòng 2572-2573](https://github.com/wireshark/wireshark/blob/wireshark-3.6.2/epan/dissectors/packet-tls.c#L2572-L2573)). Cắt capture còn 4 frame đầu bằng `editcap -r hello.pcap first4.pcap 1-4`, tức bỏ ServerHello, thì Wireshark ghi cùng record đó là `TLSv1 Record Layer`.

Hai cơ chế làm ClientHello của cùng một client đổi theo từng kết nối, và chỉ cơ chế thứ hai làm đổi JA3:

- **GREASE ([RFC 8701](https://www.rfc-editor.org/rfc/rfc8701)).** Client có thể chèn các giá trị dành riêng (reserved value) như `0a 0a`, `1a 1a`, ..., `fa fa` vào danh sách suite, extension, nhóm, khóa, thuật toán chữ ký, phiên bản và ALPN, và các giá trị 1 byte như `0b`, `2a` vào danh sách chế độ PSK ([RFC 8701 mục 2](https://www.rfc-editor.org/rfc/rfc8701#section-2)). [RFC 8701 mục 3.1](https://www.rfc-editor.org/rfc/rfc8701#section-3.1) ghi việc chèn là MAY. Giá trị nên được chọn ngẫu nhiên ([RFC 8701 mục 5](https://www.rfc-editor.org/rfc/rfc8701#section-5), SHOULD), để server bỏ qua mọi giá trị lạ chứ không chỉ vài giá trị quen. ClientHello của curl 7.81 ở mục 2 không có giá trị GREASE nào. Mục đích không phải chống dấu vân tay, mà giữ cho server luôn bỏ qua giá trị lạ ([RFC 8701 mục 1](https://www.rfc-editor.org/rfc/rfc8701#section-1)). Server nào lỡ từ chối giá trị lạ sẽ hỏng ngay với trình duyệt, chứ không đợi tới khi có extension mới thật. Quy tắc cho server nằm ở [RFC 8701 mục 3.2](https://www.rfc-editor.org/rfc/rfc8701#section-3.2). Ca `grease_all` ở mục 5 có GREASE ở sáu danh sách: suite, extension, phiên bản, nhóm, khóa và thuật toán chữ ký. Nó còn thêm một extension `fa fa` 1 byte, và vẫn nhận ServerHello. JA3 bỏ mọi giá trị GREASE trước khi băm, nên GREASE không đổi JA3.
- **Xáo thứ tự extension.** Chrome (BoringSSL) xáo thứ tự extension theo một hoán vị sinh mới cho mỗi kết nối: [`ssl_setup_extension_permutation`](https://github.com/google/boringssl/blob/60d61196e43cfcea45936de667f98f5d6a6fa684/ssl/extensions.cc#L3283-L3304) lấy số ngẫu nhiên bằng `RAND_bytes`, và được gọi trong [`do_start_connect`](https://github.com/google/boringssl/blob/60d61196e43cfcea45936de667f98f5d6a6fa684/ssl/handshake_client.cc#L533). Chỉ các extension trong bảng `kExtensions` được xáo. Extension GREASE thứ nhất luôn đứng đầu, extension GREASE thứ hai, `padding` và `pre_shared_key` luôn ở cuối ([extensions.cc dòng 3463-3553](https://github.com/google/boringssl/blob/60d61196e43cfcea45936de667f98f5d6a6fa684/ssl/extensions.cc#L3463-L3553)). Tính năng "TLS ClientHello extension permutation" được thử từ Chrome 106 và bật mặc định từ Chrome 110, trên desktop, Android và WebView ([Chrome Platform Status](https://chromestatus.com/feature/5124606246518784)). Mục đích là để server và middlebox không dựa vào một thứ tự cố định: bản cài nào dựa vào thì hỏng ngay với Chrome. JA3 đổi theo thứ tự extension. Nếu một client xáo bộ 13 extension của curl theo cách đó, `padding` vẫn đứng cuối, còn 12 extension kia có $12! = 479\,001\,600$ thứ tự, tức chừng đó chuỗi JA3 khả dĩ. Note không đo trên Chrome. Server OpenSSL 3.0.2 thì không bị ảnh hưởng, vì nó xếp lại extension theo bảng của nó (mục 6).

Các dấu vân tay mới hơn, như JA4 của FoxIO ([JA4 technical details](https://github.com/FoxIO-LLC/ja4/blob/820ec301a930ae3d92a80afd8fc4d3f1abb73b9d/technical_details/JA4.md)), sắp xếp suite và extension trước khi băm, và bỏ SNI, ALPN khỏi phần băm extension. Vì vậy việc xáo thứ tự không đổi được JA4.

SNI lộ tên website trực tiếp, không cần tới dấu vân tay (mục 4.1). Encrypted Client Hello (ECH, [RFC 9849](https://www.rfc-editor.org/rfc/rfc9849), 2026) che nó. Client mã hóa ClientHello chứa tên thật bằng khóa công khai server đăng trong DNS. Bản mã đi trong extension `encrypted_client_hello` (`fe 0d`) của một ClientHello công khai ([RFC 9849 mục 5](https://www.rfc-editor.org/rfc/rfc9849#section-5)). Người đứng giữa đường chỉ còn thấy tên công khai và địa chỉ IP ([tls.md](../../tls.md) mục 4). Bảng extension của OpenSSL 3.0.2 không có loại `fe 0d`, nên note không có lab cho ECH.

## 8. Sai lầm thường gặp

1. **Đọc `legacy_version` để biết phiên bản.** Mọi ClientHello TLS 1.3 đều ghi `03 03`, và record chở ClientHello đầu được phép ghi `03 01`, như record của curl ở mục 2 ([RFC 8446 mục 5.1](https://www.rfc-editor.org/rfc/rfc8446#section-5.1)). Phiên bản thật nằm trong `supported_versions` của ClientHello và ServerHello (mục 3.1, mục 4.2).
2. **Viết server hay middlebox từ chối giá trị lạ, hay dựa vào thứ tự extension.** GREASE và việc Chrome xáo thứ tự extension sinh ra để làm hỏng ngay những bản cài như vậy (mục 7). Giá trị lạ phải được bỏ qua, như OpenSSL làm với `grease_ext` và `grease_all` (mục 5).
3. **Kết nối mà không gửi SNI.** Client hỏi bằng địa chỉ IP, hay tắt SNI, sẽ nhận chứng chỉ mặc định của server. Server phục vụ nhiều tên thì chứng chỉ đó có thể mang tên khác, như `other.example.net` ở mục 4.1.
4. **Chặn hay cho qua theo một JA3 cố định.** Chrome xáo thứ tự extension cho mỗi kết nối, nên mỗi kết nối có một JA3 khác (mục 7). Ngược lại, client tự dựng được mọi byte của ClientHello (mục 5), nên một chương trình bất kỳ cũng gửi được đúng danh sách suite, extension và nhóm của một trình duyệt.
5. **Cấu hình server chỉ chấp nhận một nhóm hay một thuật toán chữ ký.** Client không gửi sẵn khóa cho nhóm đó thì tốn thêm một RTT vì HelloRetryRequest. Client không hỗ trợ nhóm hay thuật toán đó thì nhận `handshake_failure` (mục 4.3, mục 4.4).
6. **Tin mã alert hơn log.** OpenSSL trả `handshake_failure` cho lỗi phiên bản khi client ghi SSL 3.0, trong khi RFC đòi `protocol_version`. Nó trả `decode_error` cho danh sách nén thiếu `00` thay vì `illegal_parameter`, và `protocol_version` cho danh sách phiên bản sai cú pháp thay vì `decode_error`. Khóa X25519 toàn 0 của client còn sinh `internal_error`. Lý do thật nằm trong log của bên gửi alert (mục 3.1, mục 3.5, mục 4.2, mục 4.3).
7. **Nghĩ `supported_groups` chỉ dành cho trao đổi khóa.** Trong TLS 1.2 nó còn loại chứng chỉ ECDSA có đường cong client không liệt kê (mục 4.3).

## 9. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Xem từng trường của ClientHello gửi đi | `openssl s_client -connect host:443 -servername host -trace` |
| Đổi thuật toán chữ ký, nhóm, ALPN của client | `openssl s_client -sigalgs ...`, `-groups ...`, `-alpn h2,http/1.1` |
| Không gửi SNI | `openssl s_client -noservername` |
| Bật padding và các workaround của `SSL_OP_ALL` | `openssl s_client -bugs` |
| Server chọn chứng chỉ theo SNI | `openssl s_server -cert a.pem -key a.key -servername b.example -cert2 b.pem -key2 b.key` |
| Server ghi lý do từ chối handshake | `openssl s_server` không có `-quiet` |
| Lọc ClientHello trong Wireshark | `tls.handshake.type == 1` |
| Lọc theo tên server, theo JA3 | `tls.handshake.extensions_server_name`, `tls.handshake.ja3` |

</div>

<div align="center">

| Con số | Giá trị |
|:---|:---|
| ClientHello của curl 7.81 | thông điệp 512 byte (4 byte header handshake, 508 byte thân), record 517 byte, 31 suite, 13 extension |
| ClientHello viết tay hợp lệ | 174 byte kể cả header handshake, 5 extension; bỏ session ID còn 142 byte |
| Độ dài record mà client OpenSSL đệm, khi bật `SSL_OP_TLSEXT_PADDING` (`-bugs`) | lớn hơn 255 và nhỏ hơn 512 byte thì đệm lên 512 byte, hay 513 tới 516 byte khi độ dài trước padding là 508 tới 511 byte |
| Khóa trong `key_share` | x25519 32 byte, secp256r1 65 byte, secp384r1 97 byte |
| `legacy_session_id` | tối đa 32 byte, 32 byte ngẫu nhiên ở chế độ tương thích |
| GREASE | `0a 0a`, `1a 1a`, ..., `fa fa` |
| SCSV | `00 ff` TLS_EMPTY_RENEGOTIATION_INFO_SCSV, `56 00` TLS_FALLBACK_SCSV |
| Alert gặp trong các lab của note | 40 `handshake_failure`, 47 `illegal_parameter`, 50 `decode_error`, 70 `protocol_version`, 80 `internal_error`, 86 `inappropriate_fallback`, 109 `missing_extension`, 112 `unrecognized_name`, 120 `no_application_protocol` |

</div>

- Trường cố định giữ hình dạng TLS 1.2 và vẫn mang suite TLS 1.3. Phần còn lại của TLS 1.3 nằm trong extension.
- Trong các danh sách để thương lượng, server OpenSSL bỏ qua giá trị lạ, miễn còn một giá trị dùng được. Với extension nó biết, nó chỉ kiểm phần mà hàm parse đọc. Bước kiểm chạy trước quyết định alert.
- Server OpenSSL không xét thứ tự extension, trừ `pre_shared_key` phải đứng cuối. JA3 thì có xét thứ tự.

## 10. Nguồn tham khảo

- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018, mục 2 về bản rõ, mục 2.2 về forward secrecy, mục 3.4 về vector, mục 4.1.1 về thương lượng tham số, mục 4.1.2 về ClientHello, mục 4.2 về extension, mục 4.4.2.2 về chọn chuỗi chứng chỉ, mục 5.1 về header record, mục 6 về alert, mục 7.1 về key schedule, mục 7.4.2 về bí mật ECDHE toàn 0, mục 9.2 về extension bắt buộc, phụ lục B.4 về cipher suite, C.1 về bộ sinh số ngẫu nhiên, D.4 và D.5 về tương thích. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- T. Dierks, E. Rescorla, RFC 5246, *The Transport Layer Security (TLS) Protocol Version 1.2*, 2008, mục 7.3 về nối lại phiên, mục 7.4.1.2 về cipher suite và khối extension, mục 7.4.1.4.1 về thuật toán chữ ký, mục 8.1 về master secret. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5246)
- E. Rescorla, RFC 5289, *TLS Elliptic Curve Cipher Suites with SHA-256/384 and AES Galois Counter Mode (GCM)*, 2008, mục 3.2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5289)
- D. Gillmor, RFC 7919, *Negotiated Finite Field Diffie-Hellman Ephemeral Parameters for Transport Layer Security (TLS)*, 2016, về nhóm FFDHE. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7919)
- A. Langley, *Transport Layer Security (TLS) Next Protocol Negotiation Extension*, draft-agl-tls-nextprotoneg-04, 2012, mục 3. [datatracker.ietf.org](https://datatracker.ietf.org/doc/html/draft-agl-tls-nextprotoneg-04)
- D. Eastlake 3rd, RFC 6066, *Transport Layer Security (TLS) Extensions: Extension Definitions*, 2011, mục 3 về server_name, mục 8 về status_request. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6066)
- S. Friedl, A. Popov, A. Langley, E. Stephan, RFC 7301, *Transport Layer Security (TLS) Application-Layer Protocol Negotiation Extension*, 2014, mục 3.1 và 3.2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7301)
- A. Langley, RFC 7685, *A Transport Layer Security (TLS) ClientHello Padding Extension*, 2015, mục 3 và 4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7685)
- D. Benjamin, RFC 8701, *Applying Generate Random Extensions And Sustain Extensibility (GREASE) to TLS Extensibility*, 2020, mục 1, 2, 3.1, 3.2 và 5. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8701)
- B. Moeller, A. Langley, RFC 7507, *TLS Fallback Signaling Cipher Suite Value (SCSV) for Preventing Protocol Downgrade Attacks*, 2015, mục 3 và 4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7507)
- E. Rescorla, M. Ray, S. Dispensa, N. Oskov, RFC 5746, *Transport Layer Security (TLS) Renegotiation Indication Extension*, 2010, mục 3 và 3.6. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5746)
- K. Bhargavan và cộng sự, RFC 7627, *Transport Layer Security (TLS) Session Hash and Extended Master Secret Extension*, 2015, mục 4 và 6.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7627)
- P. Gutmann, RFC 7366, *Encrypt-then-MAC for Transport Layer Security (TLS) and Datagram Transport Layer Security (DTLS)*, 2014, mục 2 và 3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7366)
- D. McGrew, E. Rescorla, RFC 5764, *Datagram Transport Layer Security (DTLS) Extension to Establish Keys for the Secure Real-time Transport Protocol (SRTP)*, 2010, mục 9 về extension `use_srtp` chỉ dùng với DTLS. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5764)
- J. Salowey và cộng sự, RFC 5077, *Transport Layer Security (TLS) Session Resumption without Server-Side State*, 2008, mục 3 và 3.4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5077)
- Y. Nir, S. Josefsson, M. Pegourie-Gonnard, RFC 8422, *Elliptic Curve Cryptography (ECC) Cipher Suites for TLS Versions 1.2 and Earlier*, 2018, mục 5.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8422)
- A. Langley, M. Hamburg, S. Turner, RFC 7748, *Elliptic Curves for Security*, 2016, mục 5 và 6.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7748)
- E. Rescorla, K. Oku, N. Sullivan, C. A. Wood, RFC 9849, *TLS Encrypted Client Hello*, 2026, mục 5. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9849)
- OpenSSL, source ở tag openssl-3.0.2: [statem_srvr.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c), [statem_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c), [extensions.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c), [extensions_srvr.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c), [extensions_clnt.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c), [t1_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c), [s3_msg.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_msg.c), [s3_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c), [ssl_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c), [ssl_sess.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_sess.c), [ssl3_record.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c), [ssl_conf.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_conf.c), [curve25519.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/curve25519.c), [ssl.h.in](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/ssl.h.in), [tls1.h](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/tls1.h), [packet.h](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/internal/packet.h), [apps/s_server.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c).
- Ubuntu, gói nguồn [openssl 3.0.2-0ubuntu1.30](https://launchpad.net/ubuntu/+source/openssl/3.0.2-0ubuntu1.30), các bản vá CVE-2024-5535, CVE-2024-2511, CVE-2024-4741 sửa `ssl/ssl_lib.c`.
- curl, source ở tag curl-7_81_0, [lib/vtls/openssl.c](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c), các option OpenSSL mà curl đặt.
- Wireshark, source ở tag wireshark-3.6.2, [epan/dissectors/packet-tls.c](https://github.com/wireshark/wireshark/blob/wireshark-3.6.2/epan/dissectors/packet-tls.c), nhãn phiên bản của record.
- BoringSSL, source ở commit 60d61196e43c, [ssl/extensions.cc](https://github.com/google/boringssl/blob/60d61196e43cfcea45936de667f98f5d6a6fa684/ssl/extensions.cc) và [ssl/handshake_client.cc](https://github.com/google/boringssl/blob/60d61196e43cfcea45936de667f98f5d6a6fa684/ssl/handshake_client.cc), phần xáo thứ tự extension.
- OpenSSL, man page 3.0 [openssl-s_client(1ssl)](https://www.openssl.org/docs/man3.0/man1/openssl-s_client.html) về `-trace`, `-bugs`, `-sigalgs`, `-alpn`, `-noservername`, `-sess_out`, `-sess_in`, và [openssl-s_server(1ssl)](https://www.openssl.org/docs/man3.0/man1/openssl-s_server.html) về `-servername`, `-cert2`, `-key2`, `-servername_fatal`, `-alpn`, `-groups`.
- J. Althouse, J. Atkinson, J. Atkins, *JA3, a method for profiling SSL/TLS clients*, Salesforce, 2017, phần định nghĩa chuỗi JA3. [github.com/salesforce/ja3](https://github.com/salesforce/ja3)
- FoxIO, *JA4: TLS Client Fingerprinting*, 2023, phần JA4_b và JA4_c, ở commit 820ec301a930. [github.com/FoxIO-LLC/ja4](https://github.com/FoxIO-LLC/ja4/blob/820ec301a930ae3d92a80afd8fc4d3f1abb73b9d/technical_details/JA4.md)
- Chrome Platform Status, *TLS ClientHello extension permutation*, 2022-2023, thử từ Chrome 106, bật mặc định từ Chrome 110. [chromestatus.com](https://chromestatus.com/feature/5124606246518784)
