# Các thông điệp xác thực của TLS (TLS authentication messages)

> Đọc sau [server-hello.md](../server-hello/server-hello.md) và [key-schedule.md](../../key-schedule/key-schedule.md). Note này đi vào ba thông điệp xác thực của [RFC 8446 mục 4.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.4). Certificate chở chuỗi chứng chỉ của bên gửi. CertificateVerify chứng minh bên gửi giữ khóa riêng ứng với chứng chỉ đầu chuỗi (leaf). Finished chứng minh hai bên có cùng handshake traffic secret và đã thấy cùng các thông điệp handshake. Một chương trình C++ giải mã capture bằng key log, kiểm chữ ký bằng khóa công khai của leaf, tính lại HMAC của Finished rồi so với từng byte trên dây.
>
> Điều đáng ngạc nhiên nhất: kẻ ở giữa (man-in-the-middle) đảo cả 8 bit của một byte random trong ClientHello (XOR với `0xff`) thì client không bao giờ tới bước kiểm Finished. Hai bên tính ra hai server handshake traffic secret khác nhau, nên record mã hóa đầu tiên của server đã sai tag. Client gửi alert `bad_record_mac` dạng bản rõ (plaintext), như mục 5.1 cho thấy. Trong TLS 1.3, nếu kẻ ở giữa sửa một byte bất kỳ của handshake mà không có khóa, thay đổi đó hoặc bị phát hiện trước Finished, hoặc không có tác dụng gì (mục 5.3). Finished bắt được trường hợp hai bên có cùng khóa mà thấy hai transcript khác nhau. Note có hai ca như vậy: chương trình ở mục 4.2 tự đổi transcript của một bên, và kẻ ở giữa sửa ClientHello của TLS 1.2 không có extended master secret (mục 5.4).
>
> Số đo lấy trên Ubuntu 22.04 x86-64, kernel 6.8, OpenSSL 3.0.2, curl 7.81 và g++ 11.4, CPU Intel Core Ultra 7 165H. Các lab chạy trong network namespace và không cần root. Mạng của lab có link WAN trễ 10 ms mỗi chiều bằng `tc netem` ([handshake.md](../../handshake/handshake.md) mục 3), nên RTT giữa laptop và web server là 20 ms. Kernel tự nạp module `sch_netem` khi `tc` tạo qdisc netem lần đầu ([sch_api.c dòng 1266-1278](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_api.c#L1266-L1278)).

## 1. Ý chính cần nắm

> Trong handshake chính, ba thông điệp xác thực đứng cuối flight của bên gửi và được mã hóa bằng khóa handshake. Flight là nhóm thông điệp một bên gửi liền nhau trước khi chờ bên kia. Certificate gửi chuỗi chứng chỉ: đứng đầu là leaf, chứng chỉ của chính bên gửi, rồi tới các CA trung gian (intermediate). CertificateVerify là chữ ký bằng khóa riêng của leaf trên 64 byte `0x20`, một context string, một byte `0x00` và bản băm transcript tới hết Certificate. Finished là HMAC trên bản băm transcript tới ngay trước chính nó, với khóa sinh từ handshake traffic secret của bên gửi. Chữ ký buộc danh tính vào đúng handshake này. HMAC chứng minh với bên nhận rằng bên gửi có cùng secret và đã thấy cùng các thông điệp. Khi server đòi chứng chỉ sau handshake, ba thông điệp đi bằng khóa ứng dụng (mục 6.3).

- **Là gì**: ba thông điệp handshake của [RFC 8446 mục 4.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.4): Certificate (loại 11), CertificateVerify (loại 15) và Finished (loại 20). Server xác thực bằng chứng chỉ thì gửi cả ba. Khi server đòi (mục 6), client gửi Certificate, kèm CertificateVerify nếu nó có chứng chỉ. Client luôn gửi Finished.
- **Để làm gì**: client biết khóa công khai nào thuộc về tên nó đang kết nối, biết server đang giữ khóa riêng tương ứng ngay trong handshake này, và biết hai bên đã thấy cùng một handshake. Khi đòi chứng chỉ client, server biết điều tương tự về client trước khi tin dữ liệu của client.
- **Vì sao cần hiểu từng byte**: alert `decrypt_error`, `certificate_required` và lỗi `no suitable signature algorithm` của OpenSSL đều giải thích được bằng cấu trúc và phạm vi transcript của ba thông điệp này. Alert `bad_record_mac` ngay sau ServerHello thì không đến từ ba thông điệp này. Nó báo bên nhận không giải mã được record mã hóa đầu tiên. Có thể hai bên đã tính ra hai khóa handshake khác nhau, như khi ClientHello hay ServerHello bị sửa trên đường, hoặc chính record đó bị sửa (mục 5). TLS 1.3 bắt các thay đổi đó trước khi tới Finished. Một handshake chậm thêm một RTT vì chuỗi chứng chỉ dài cũng giải thích được bằng Certificate (mục 2.4).

## 2. Thông điệp Certificate

Certificate chở chuỗi chứng chỉ của bên gửi. Server gửi nó ngay sau EncryptedExtensions ([server-hello.md](../server-hello/server-hello.md) mục 6), hay sau CertificateRequest khi đòi chứng chỉ client ([server-hello.md](../server-hello/server-hello.md) mục 7). Thông điệp được mã hóa bằng khóa handshake của server, nên người đứng giữa đường không đọc được chứng chỉ, khác với TLS 1.2 ([handshake.md](../../handshake/handshake.md) mục 3). Cấu trúc theo [RFC 8446 mục 4.4.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.2), đứng sau header handshake 4 byte chung của mọi thông điệp handshake ([message.md](../message.md) mục 2):

$$
\begin{aligned}
\texttt{Certificate} &= \texttt{certificate\_request\_context}\langle 0..2^{8}-1 \rangle \ \| \ \texttt{certificate\_list}\langle 0..2^{24}-1 \rangle \\
\texttt{CertificateEntry} &= \texttt{cert\_data}\langle 1..2^{24}-1 \rangle \ \| \ \texttt{extensions}\langle 0..2^{16}-1 \rangle
\end{aligned}
$$

Ký hiệu `<a..b>` là dữ liệu dài từ a tới b byte, có một trường độ dài đứng trước. Trường đó rộng vừa đủ để ghi b: 1 byte khi $b = 2^{8}-1$, 2 byte khi $b = 2^{16}-1$, 3 byte khi $b = 2^{24}-1$ ([RFC 8446 mục 3.4](https://www.rfc-editor.org/rfc/rfc8446#section-3.4)). $\|$ là phép nối: các phần đứng liền nhau trên dây theo đúng thứ tự. `certificate_list` là các CertificateEntry nối liền nhau. Mỗi entry chở một chứng chỉ X.509 dạng DER cùng các extension của riêng nó.

### 2.1. Giải mã từ capture

Mục này đọc thông điệp Certificate trong capture của một lần tải trang. Lab dưới đây dùng `office.sh`, `tlsnet.sh` và chương trình `capture` của [tls.md](../../tls.md) mục 3. `capture` ghi mọi frame của một interface vào file pcap trong một khoảng thời gian tính bằng mili giây: ở đây 600 ms trên `eth0` của laptop. Laptop tải trang một lần bằng curl. Web server chạy `openssl s_server` với chuỗi chứng chỉ ECDSA P-256 của `tlsnet.sh` ([handshake.md](../../handshake/handshake.md) mục 3). curl ghi key log vào `www.keys`.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The laptop fetches the
# page once with curl. Frames on the laptop's eth0 go to www.pcap, curl's
# secrets to www.keys. Needs no root:
#   unshare --user --map-root-user --net --mount bash fetch.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
tls_server
./capture laptop:eth0 600 www.pcap & capture=$!
sleep 0.2
: > www.keys                                  # curl appends to its key log
SSLKEYLOGFILE=www.keys https https://www.example.net/index.html -o /dev/null -w 'HTTP %{http_code}\n'
wait $capture
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
unshare --user --map-root-user --net --mount bash fetch.sh
# -> HTTP 200
```

</details>

Chương trình dưới đây làm phần việc của bên nhận, từ capture và key log. Nó ghép payload TCP của từng chiều, cắt thành record, và giải mã record bằng khóa sinh từ key log như ở [record.md](../../record/record.md) mục 3. Phần handshake của các record được ghép lại rồi cắt thành từng thông điệp theo header handshake. Các thông điệp giữ đúng thứ tự trên dây, cũng là thứ tự của transcript ([message.md](../message.md) mục 4). Chương trình có ba chế độ:

- `cert` in danh sách thông điệp kèm offset trong transcript, các alert, các segment của flight server, rồi từng trường của mỗi Certificate.
- `cv` kiểm mỗi CertificateVerify (mục 3.3).
- `finished` tính lại mỗi Finished (mục 4.2).
- `hello` in danh sách extension của mỗi ClientHello: loại và độ dài `extension_data`.

Hai tham số thêm phục vụ ca lỗi. `flip N` đảo cả 8 bit của byte N (XOR với `0xff`) trong bản transcript mà chương trình đem băm. Chữ ký và `verify_data` mà chương trình đem ra so vẫn là byte trên dây. `highs` thay chữ ký ECDSA của server, trong bản transcript mà chương trình đem băm, bằng một chữ ký khác cũng hợp lệ (mục 4.2).

<details>
<summary>Code</summary>

```cpp
// Check the authentication messages of one TLS 1.3 handshake from a capture
// and the key log of the connection. The program decrypts the handshake
// records, reassembles the handshake messages, and recomputes what each
// authentication message proves:
//   cert      the messages in transcript order, the alerts, the segments of
//             the server's flight, and every Certificate field by field
//   cv        every CertificateVerify: transcript hash, signed content, and
//             the signature checked with the public key of the sender's leaf
//   finished  every Finished: finished_key and verify_data, compared with
//             the bytes on the wire
//   hello     the extensions of every ClientHello, type:length of the
//             extension_data
// "flip N" flips the 8 bits of byte N in the copy of the transcript that the
// program hashes; the messages it checks keep their bytes. "highs" replaces
// the ECDSA signature (r, s) in the server's CertificateVerify by (r, n - s),
// n being the order of the curve. After a HelloRetryRequest, the transcript
// starts with message_hash in place of ClientHello1 (RFC 8446 section 4.4.1).
// Supports TLS_AES_128_GCM_SHA256 and TLS_AES_256_GCM_SHA384, server port
// 443, no early data, no lost or repeated segments.
//   g++ -std=c++17 -O2 -Wall -Wextra auth.cpp -o auth -lcrypto
//   ./auth cv www.pcap www.keys [flip 6 | highs]
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/ocsp.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;
static const EVP_MD* hash_fn = EVP_sha384();
static const EVP_CIPHER* aead = EVP_aes_256_gcm();
static std::map<std::string, bytes> secrets;

struct message {
    bool server;
    bytes data;                                       // one handshake message, 4-byte header included
};
static std::vector<message> transcript;
static std::vector<std::string> alerts;
static long flip = -1;

static size_t u16(const bytes& b, size_t p) { return b[p] << 8 | b[p + 1]; }
static size_t u24(const bytes& b, size_t p) { return b[p] << 16 | b[p + 1] << 8 | b[p + 2]; }
static std::string hex(const bytes& b, size_t n = 16) {
    std::string s;
    char two[3];
    for (size_t i = 0; i < b.size() && i < n; i++) {
        snprintf(two, sizeof two, "%02x", b[i]);
        s += two;
    }
    return b.size() > n ? s + "..." : s;
}
static std::string spaced(const bytes& b) {
    std::string s;
    char three[4];
    for (unsigned char c : b) {
        snprintf(three, sizeof three, "%02x ", c);
        s += three;
    }
    return s.substr(0, s.size() - 1);
}
static bytes digest(const bytes& data, const EVP_MD* md = hash_fn) {
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    EVP_Digest(data.data(), data.size(), out, &len, md, nullptr);
    return bytes(out, out + len);
}
static bytes hmac(const bytes& key, const bytes& data) {
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    HMAC(hash_fn, key.data(), key.size(), data.data(), data.size(), out, &len);
    return bytes(out, out + len);
}
// HKDF-Expand-Label(secret, label, "", length) for at most one hash of output,
// so HKDF-Expand needs only T(1) = HMAC(secret, info || 0x01)
static bytes expand_label(const bytes& secret, const std::string& label, size_t length, bytes* info = nullptr) {
    std::string full = "tls13 " + label;
    bytes in{0, static_cast<unsigned char>(length), static_cast<unsigned char>(full.size())};
    in.insert(in.end(), full.begin(), full.end());
    in.push_back(0);                                  // empty context
    if (info) *info = in;
    in.push_back(1);
    bytes t = hmac(secret, in);
    t.resize(length);
    return t;
}

static bool is_hrr(const bytes& m) {                 // a ServerHello whose random is SHA-256("HelloRetryRequest")
    static const std::string magic = "HelloRetryRequest";
    static const bytes random = digest(bytes(magic.begin(), magic.end()), EVP_sha256());
    return m[0] == 2 && bytes(m.begin() + 6, m.begin() + 38) == random;
}
static std::string name(size_t i) {
    const message& m = transcript[i];
    std::string who = m.server ? "server " : "client ";
    switch (m.data[0]) {
        case 1: return who + "ClientHello";
        case 2: return who + (is_hrr(m.data) ? "HelloRetryRequest" : "ServerHello");
        case 8: return who + "EncryptedExtensions";
        case 11: return who + "Certificate";
        case 13: return who + "CertificateRequest";
        case 15: return who + "CertificateVerify";
        case 20: return who + "Finished";
    }
    return who + "type " + std::to_string(m.data[0]);
}
static bool has_hrr() { return transcript.size() > 1 && is_hrr(transcript[1].data); }

// The bytes hashed by Transcript-Hash over messages 0 .. n-1
static bytes transcript_bytes(size_t n, bool hrr_rule = true) {
    bytes out;
    for (size_t i = 0; i < n; i++) {
        const bytes& m = transcript[i].data;
        if (i == 0 && hrr_rule && has_hrr()) {        // message_hash: type 254, uint24 length, Hash(ClientHello1)
            bytes h = digest(m);
            out.insert(out.end(), {254, 0, 0, static_cast<unsigned char>(h.size())});
            out.insert(out.end(), h.begin(), h.end());
        } else {
            out.insert(out.end(), m.begin(), m.end());
        }
    }
    if (flip >= 0 && static_cast<size_t>(flip) < out.size()) out[flip] ^= 0xff;
    return out;
}
static void show_range(size_t n) {
    std::string first = has_hrr() ? "message_hash" : "client ClientHello";
    size_t size = transcript_bytes(n).size();
    bool flipped = flip >= 0 && static_cast<size_t>(flip) < size;
    printf("   transcript: %s .. %s, %zu messages, %zu bytes%s\n", first.c_str(), name(n - 1).c_str(), n, size,
           flipped ? ", one byte flipped" : "");
}

struct side {
    explicit side(bool s) : server(s) {}
    bool server;
    bytes stream, hs;                              // TCP bytes not yet in records, handshake bytes not yet in messages
    bytes key, iv;
    unsigned long long seq = 0;
    bool encrypted = false;
    std::string key_name;
    void use(const char* label) {
        key = expand_label(secrets[label], "key", EVP_CIPHER_key_length(aead));
        iv = expand_label(secrets[label], "iv", 12);
        seq = 0;
        encrypted = true;
        bool handshake = std::string(label).find("HANDSHAKE") != std::string::npos;
        key_name = std::string(server ? "server " : "client ") + (handshake ? "handshake key" : "application key");
    }
    bool open(const bytes& header, bytes& body) {     // AEAD-decrypt one record in place
        bytes nonce = iv;
        for (int i = 0; i < 8; i++) nonce[4 + i] ^= seq >> (56 - 8 * i);
        seq++;
        int n = 0, len = body.size() - 16;
        EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
        EVP_DecryptInit_ex(ctx, aead, nullptr, key.data(), nonce.data());
        EVP_DecryptUpdate(ctx, nullptr, &n, header.data(), 5);
        EVP_DecryptUpdate(ctx, body.data(), &n, body.data(), len);
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16, body.data() + len);
        int ok = EVP_DecryptFinal_ex(ctx, nullptr, &n);
        EVP_CIPHER_CTX_free(ctx);
        body.resize(len);
        return ok == 1;
    }
};

struct segment {
    double time;
    size_t length;
};

static void read_capture(const char* pcap_file, std::vector<segment>& flight, double& hello) {
    std::ifstream in(pcap_file, std::ios::binary);
    bytes pcap((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto le32 = [&](size_t p) { return pcap[p] | pcap[p + 1] << 8 | pcap[p + 2] << 16 | pcap[p + 3] << 24; };
    side client{false}, server{true};
    std::vector<segment> segments;                    // every server segment with payload
    size_t first = 0, last = 0;
    bool done = false;
    for (size_t pos = 24; pos + 16 <= pcap.size();) {
        double time = le32(pos) + le32(pos + 4) / 1e9;
        const unsigned char* ip = &pcap[pos + 16 + 14];
        pos += 16 + le32(pos + 8);
        const unsigned char* tcp = ip + (ip[0] & 15) * 4;
        size_t total = ip[2] << 8 | ip[3], header = (ip[0] & 15) * 4 + (tcp[12] >> 4) * 4;
        if (ip[9] != 6 || total <= header) continue;
        side& d = (tcp[0] << 8 | tcp[1]) == 443 ? server : client;
        if (d.server) segments.push_back({time, total - header});
        if (!d.server && hello == 0) hello = time;    // the segment with the ClientHello
        d.stream.insert(d.stream.end(), ip + header, ip + total);
        while (d.stream.size() >= 5 && d.stream.size() >= 5 + u16(d.stream, 3)) {
            int type = d.stream[0];
            bytes head(d.stream.begin(), d.stream.begin() + 5);
            bytes body(d.stream.begin() + 5, d.stream.begin() + 5 + u16(d.stream, 3));
            d.stream.erase(d.stream.begin(), d.stream.begin() + 5 + body.size());
            bool sealed = type == 23 && d.encrypted;
            if (sealed) {
                if (!d.open(head, body)) {
                    alerts.push_back(std::string(d.server ? "server" : "client") + " record " + std::to_string(d.seq - 1) +
                                     " under the " + d.key_name + ": tag does not match");
                    continue;
                }
                while (body.back() == 0) body.pop_back();   // padding, then the real content type
                type = body.back();
                body.pop_back();
            }
            if (type == 21) {
                static const std::map<int, const char*> names = {{0, "close_notify"}, {10, "unexpected_message"},
                    {20, "bad_record_mac"}, {40, "handshake_failure"}, {42, "bad_certificate"}, {47, "illegal_parameter"},
                    {48, "unknown_ca"}, {50, "decode_error"}, {51, "decrypt_error"}, {70, "protocol_version"},
                    {116, "certificate_required"}};
                char line[100];
                snprintf(line, sizeof line, "%s sent alert level %d, description %d %s, ", d.server ? "server" : "client",
                         body[0], body[1], names.count(body[1]) ? names.at(body[1]) : "?");
                alerts.push_back(line + (sealed ? "under the " + d.key_name : std::string("not encrypted")));
            }
            if (type != 22) continue;
            d.hs.insert(d.hs.end(), body.begin(), body.end());
            while (d.hs.size() >= 4 && d.hs.size() >= 4 + u24(d.hs, 1)) {
                message m{d.server, bytes(d.hs.begin(), d.hs.begin() + 4 + u24(d.hs, 1))};
                d.hs.erase(d.hs.begin(), d.hs.begin() + m.data.size());
                if (done) continue;                   // NewSessionTicket and later: not in the transcript
                transcript.push_back(m);
                if (m.data[0] == 2) {                 // ServerHello or HelloRetryRequest: the cipher suite
                    if (u16(m.data, 39 + m.data[38]) == 0x1301) hash_fn = EVP_sha256(), aead = EVP_aes_128_gcm();
                    if (!is_hrr(m.data)) {
                        server.use("SERVER_HANDSHAKE_TRAFFIC_SECRET");
                        client.use("CLIENT_HANDSHAKE_TRAFFIC_SECRET");
                        first = segments.size() - 1;
                    }
                }
                if (m.data[0] == 20 && m.server) {
                    server.use("SERVER_TRAFFIC_SECRET_0");
                    last = segments.size();
                }
                if (m.data[0] == 20 && !m.server) {
                    client.use("CLIENT_TRAFFIC_SECRET_0");
                    done = true;
                }
            }
        }
    }
    flight.assign(segments.begin() + first, segments.begin() + last);
}

static std::string describe(const unsigned char* p, size_t n, EVP_PKEY** key = nullptr) {
    const unsigned char* start = p;
    X509* x = d2i_X509(nullptr, &p, n);
    if (!x) return "not a certificate";
    std::string der = static_cast<size_t>(p - start) == n ? "" : ", DER only " + std::to_string(p - start) + " bytes";
    char cn[128] = "", group[64] = "";
    X509_NAME_get_text_by_NID(X509_get_subject_name(x), NID_commonName, cn, sizeof cn);
    EVP_PKEY* k = X509_get0_pubkey(x);
    std::string s = std::string("CN ") + cn + ", ";
    if (EVP_PKEY_get_base_id(k) == EVP_PKEY_EC) {
        size_t len = 0;
        EVP_PKEY_get_group_name(k, group, sizeof group, &len);
        s += std::string("EC key ") + group;
    } else {
        s += std::string(EVP_PKEY_get0_type_name(k)) + " key " + std::to_string(EVP_PKEY_get_bits(k)) + " bits";
    }
    if (key) *key = EVP_PKEY_dup(k);
    X509_free(x);
    return s + der;
}

static void show_status(const bytes& m, size_t p) {   // CertificateStatus of RFC 6066 at m[p]
    size_t len = u24(m, p + 1);
    const unsigned char* q = &m[p + 4];
    OCSP_RESPONSE* r = d2i_OCSP_RESPONSE(nullptr, &q, len);
    OCSP_BASICRESP* basic = OCSP_response_get1_basic(r);
    int reason = 0, days = 0, secs = 0;
    ASN1_GENERALIZEDTIME *revoked = nullptr, *this_update = nullptr, *next_update = nullptr;
    int status = OCSP_single_get0_status(OCSP_resp_get0(basic, 0), &reason, &revoked, &this_update, &next_update);
    ASN1_TIME_diff(&days, &secs, this_update, next_update);
    printf("   %5zu        status_type %d (ocsp)\n", p, m[p]);
    printf("   %5zu        OCSPResponse length %zu: %s, certificate %s, nextUpdate %d days after thisUpdate\n", p + 1,
           len, OCSP_response_status_str(OCSP_response_status(r)), OCSP_cert_status_str(status), days);
    const STACK_OF(X509)* certs = OCSP_resp_get0_certs(basic);   // certificates the responder attached
    for (int k = 0; k < sk_X509_num(certs); k++) {
        X509* x = sk_X509_value(certs, k);
        char cn[128] = "";
        X509_NAME_get_text_by_NID(X509_get_subject_name(x), NID_commonName, cn, sizeof cn);
        printf("                 certs[%d] of the response: CN %s, %d bytes of DER\n", k, cn, i2d_X509(x, nullptr));
    }
    OCSP_BASICRESP_free(basic);
    OCSP_RESPONSE_free(r);
}

static void show_sct(const bytes& m, size_t p) {     // SignedCertificateTimestampList of RFC 6962 at m[p]
    size_t end = p + 2 + u16(m, p);
    printf("   %5zu        sct_list length %zu\n", p, u16(m, p));
    for (p += 2; p < end; p += 2 + u16(m, p)) {
        size_t q = p + 2, ext = u16(m, q + 41);
        unsigned long long time = 0;
        for (int k = 0; k < 8; k++) time = time << 8 | m[q + 33 + k];
        printf("   %5zu          SerializedSCT length %zu\n", p, u16(m, p));
        printf("   %5zu          version %d, log_id %s\n", q, m[q], hex(bytes(m.begin() + q + 1, m.begin() + q + 33), 8).c_str());
        printf("   %5zu          timestamp %llu ms since 1970, extensions length %zu\n", q + 33, time, ext);
        printf("   %5zu          hash %d, signature %d, signature length %zu\n", q + 43 + ext, m[q + 43 + ext],
               m[q + 44 + ext], u16(m, q + 45 + ext));
    }
}

static void show_certificate(size_t i) {
    const bytes& m = transcript[i].data;
    printf("== %s, %zu bytes; offset, field\n", name(i).c_str(), m.size());
    printf("   %5d  msg_type %d, length %zu\n", 0, m[0], u24(m, 1));
    size_t p = 4;
    printf("   %5zu  certificate_request_context length %d\n", p, m[p]);
    p += 1 + m[p];
    printf("   %5zu  certificate_list length %zu\n", p, u24(m, p));
    p += 3;
    for (int entry = 0; p < m.size(); entry++) {
        size_t len = u24(m, p);
        printf("   %5zu  entry %d: cert_data length %zu, %s\n", p, entry, len, describe(&m[p + 3], len).c_str());
        p += 3 + len;
        size_t ext_len = u16(m, p);
        printf("   %5zu  entry %d: extensions length %zu\n", p, entry, ext_len);
        for (size_t e = p + 2; e < p + 2 + ext_len; e += 4 + u16(m, e + 2)) {
            int type = u16(m, e);
            std::string what = "?";
            if (type == 5) what = "status_request";
            if (type == 18) what = "signed_certificate_timestamp";
            printf("   %5zu    extension %d (%s), length %zu, first bytes %s\n", e, type, what.c_str(), u16(m, e + 2),
                   spaced(bytes(m.begin() + e, m.begin() + e + 12)).c_str());
            if (type == 5) show_status(m, e + 4);
            if (type == 18) show_sct(m, e + 4);
        }
        p += 2 + ext_len;
    }
}

static void show_hello(size_t i) {                   // the extensions of one ClientHello
    const bytes& m = transcript[i].data;
    size_t p = 4 + 2 + 32;                            // header, legacy_version, random
    p += 1 + m[p];                                    // legacy_session_id
    p += 2 + u16(m, p);                               // cipher_suites
    p += 1 + m[p];                                    // legacy_compression_methods
    size_t end = p + 2 + u16(m, p);
    std::string list;
    for (p += 2; p + 4 <= end; p += 4 + u16(m, p + 2))
        list += " " + std::to_string(u16(m, p)) + ":" + std::to_string(u16(m, p + 2));
    printf("== %s, %zu bytes; extensions, type:length%s\n", name(i).c_str(), m.size(), list.c_str());
}

static void show_content(const bytes& c) {           // hex dump, 16 bytes a line
    for (size_t row = 0; row < c.size(); row += 16) {
        std::string text;
        printf("     %04zx ", row);
        for (size_t i = row; i < row + 16; i++) {
            if (i < c.size()) printf(" %02x", c[i]);
            else printf("   ");
            if (i < c.size()) text += c[i] >= 32 && c[i] < 127 ? static_cast<char>(c[i]) : '.';
        }
        printf("  |%s|\n", text.c_str());
    }
}

struct scheme {
    int code;
    const char* name;
    const EVP_MD* (*md)();
    bool pss;
};
static const scheme schemes[] = {
    {0x0403, "ecdsa_secp256r1_sha256", EVP_sha256, false}, {0x0503, "ecdsa_secp384r1_sha384", EVP_sha384, false},
    {0x0804, "rsa_pss_rsae_sha256", EVP_sha256, true},     {0x0805, "rsa_pss_rsae_sha384", EVP_sha384, true},
    {0x0806, "rsa_pss_rsae_sha512", EVP_sha512, true},     {0x0807, "ed25519", nullptr, false},
};

static bytes signed_content(size_t i, bool hrr_rule) {   // 64 x 0x20, context string, 0x00, Transcript-Hash
    std::string context = std::string("TLS 1.3, ") + (transcript[i].server ? "server" : "client") + " CertificateVerify";
    bytes hash = digest(transcript_bytes(i, hrr_rule)), content(64, 0x20);
    content.insert(content.end(), context.begin(), context.end());
    content.push_back(0);
    content.insert(content.end(), hash.begin(), hash.end());
    return content;
}

static bool verify(const scheme* s, EVP_PKEY* key, const bytes& sig, const bytes& content) {
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    EVP_PKEY_CTX* pctx = nullptr;
    int ok = 0;
    if (s && key && EVP_DigestVerifyInit(ctx, &pctx, s->md ? s->md() : nullptr, nullptr, key) == 1) {
        if (s->pss) {                                 // RSASSA-PSS, MGF1 with the same hash, salt = hash length
            EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING);
            EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST);
        }
        ok = EVP_DigestVerify(ctx, sig.data(), sig.size(), content.data(), content.size());
    }
    EVP_MD_CTX_free(ctx);
    return ok == 1;
}

static void check_cv(size_t i) {
    const bytes& m = transcript[i].data;
    bool server = transcript[i].server;
    int code = u16(m, 4);
    size_t sig_len = u16(m, 6);
    bytes sig(m.begin() + 8, m.begin() + 8 + sig_len);
    const scheme* s = nullptr;
    for (const scheme& c : schemes)
        if (c.code == code) s = &c;
    printf("== %s, %zu bytes; offset, field\n", name(i).c_str(), m.size());
    printf("   %5d  msg_type %d, length %zu\n", 0, m[0], u24(m, 1));
    printf("   %5d  algorithm 0x%04x %s\n", 4, code, s ? s->name : "?");
    printf("   %5d  signature length %zu\n", 6, sig_len);
    if (sig[0] == 0x30) {                             // ECDSA: DER SEQUENCE { INTEGER r, INTEGER s }
        size_t r = 10, t = 12 + m[11];                // offsets of the two INTEGER headers in the message
        printf("   %5d    %02x %02x: SEQUENCE, %d bytes\n", 8, m[8], m[9], m[9]);
        printf("   %5zu    %02x %02x: INTEGER r, %d bytes%s\n", r, m[r], m[r + 1], m[r + 1], m[r + 2] ? "" : ", first byte 00");
        printf("   %5zu    %02x %02x: INTEGER s, %d bytes%s\n", t, m[t], m[t + 1], m[t + 1], m[t + 2] ? "" : ", first byte 00");
    }
    show_range(i);
    bytes content = signed_content(i, true);
    printf("   Transcript-Hash (%s): %s\n", EVP_MD_get0_name(hash_fn), hex(bytes(content.begin() + 98, content.end())).c_str());
    printf("   signed content, %zu bytes: 64 x 0x20, \"TLS 1.3, %s CertificateVerify\" (33), 0x00, Transcript-Hash (%zu)\n",
           content.size(), server ? "server" : "client", content.size() - 98);
    show_content(content);
    EVP_PKEY* key = nullptr;
    for (size_t j = i; j-- > 0;)                      // the sender's leaf: first entry of its last Certificate
        if (transcript[j].data[0] == 11 && transcript[j].server == server) {
            const bytes& c = transcript[j].data;
            size_t p = 4 + 1 + c[4] + 3;
            printf("   public key: leaf of the %s, %s\n", name(j).c_str(), describe(&c[p + 3], u24(c, p), &key).c_str());
            break;
        }
    if (s && s->md)
        printf("   %s of the signed content: %s\n", EVP_MD_get0_name(s->md()), hex(digest(content, s->md()), 32).c_str());
    printf("   EVP_DigestVerify: %s\n", verify(s, key, sig, content) ? "signature OK" : "signature does NOT verify");
    if (has_hrr())
        printf("   with ClientHello1 hashed as it is, not as message_hash: %s\n",
               verify(s, key, sig, signed_content(i, false)) ? "signature OK" : "signature does NOT verify");
    EVP_PKEY_free(key);
}

// "highs": (r, s) -> (r, n - s) in the server's ECDSA CertificateVerify, then
// both length fields of the message are set again
static void malleate() {
    for (message& msg : transcript) {
        bytes& m = msg.data;
        if (m[0] != 15 || !msg.server || m[8] != 0x30) continue;
        const unsigned char* p = &m[8];
        ECDSA_SIG* sig = d2i_ECDSA_SIG(nullptr, &p, u16(m, 6));
        const BIGNUM *r = nullptr, *s = nullptr;
        ECDSA_SIG_get0(sig, &r, &s);
        EC_GROUP* group = EC_GROUP_new_by_curve_name(u16(m, 4) == 0x0503 ? NID_secp384r1 : NID_X9_62_prime256v1);
        BIGNUM* n_minus_s = BN_new();
        BN_sub(n_minus_s, EC_GROUP_get0_order(group), s);
        ECDSA_SIG* other = ECDSA_SIG_new();
        ECDSA_SIG_set0(other, BN_dup(r), n_minus_s);
        unsigned char* der = nullptr;
        int len = i2d_ECDSA_SIG(other, &der);
        printf("highs: the server's signature (r, s), %zu bytes, replaced by (r, n - s), %d bytes\n", u16(m, 6), len);
        bytes cv{15, 0, 0, static_cast<unsigned char>(4 + len), m[4], m[5], 0, static_cast<unsigned char>(len)};
        cv.insert(cv.end(), der, der + len);
        m = cv;
        OPENSSL_free(der);
        ECDSA_SIG_free(sig);
        ECDSA_SIG_free(other);
        EC_GROUP_free(group);
    }
}

static void check_finished(size_t i) {
    const bytes& m = transcript[i].data;
    bool server = transcript[i].server;
    const char* label = server ? "SERVER_HANDSHAKE_TRAFFIC_SECRET" : "CLIENT_HANDSHAKE_TRAFFIC_SECRET";
    size_t len = EVP_MD_get_size(hash_fn);
    printf("== %s, %zu bytes; offset, field\n", name(i).c_str(), m.size());
    printf("   %5d  msg_type %d, length %zu\n", 0, m[0], u24(m, 1));
    printf("   %5d  verify_data, %zu bytes\n", 4, m.size() - 4);
    show_range(i);
    if (has_hrr())
        printf("   message_hash: fe 00 00 %02zx, then %s(ClientHello1 of %zu bytes) = %s\n", len, EVP_MD_get0_name(hash_fn),
               transcript[0].data.size(), hex(digest(transcript[0].data)).c_str());
    printf("   base key: %s of the key log, %zu bytes: %s\n", label, secrets[label].size(), hex(secrets[label]).c_str());
    bytes info;
    bytes key = expand_label(secrets[label], "finished", len, &info);
    printf("   HkdfLabel: %s\n", spaced(info).c_str());
    printf("   finished_key = HKDF-Expand-Label(base key, \"finished\", \"\", %zu): %s\n", len, hex(key).c_str());
    bytes hash = digest(transcript_bytes(i));
    printf("   Transcript-Hash (%s): %s\n", EVP_MD_get0_name(hash_fn), hex(hash).c_str());
    bytes mine = hmac(key, hash), wire(m.begin() + 4, m.end());
    printf("   verify_data = HMAC(finished_key, Transcript-Hash), %zu bytes\n", mine.size());
    printf("     computed:    %s\n", hex(mine, 48).c_str());
    printf("     on the wire: %s\n", hex(wire, 48).c_str());
    printf("   %s\n", mine == wire ? "same bytes" : "DIFFERENT");
    if (has_hrr()) {
        bytes naive = hmac(key, digest(transcript_bytes(i, false)));
        printf("   with ClientHello1 hashed as it is, not as message_hash: %s, %s\n", hex(naive).c_str(),
               naive == wire ? "same bytes" : "DIFFERENT");
    }
}

int main(int argc, char** argv) {
    if (argc < 4) return 1;
    std::string mode = argv[1];
    bool highs = argc == 5 && std::string(argv[4]) == "highs";
    if (argc == 6) flip = std::stol(argv[5]);
    std::ifstream keys(argv[3]);
    for (std::string line; std::getline(keys, line);) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream fields(line);
        std::string label, random, value;
        fields >> label >> random >> value;
        bytes secret;
        for (size_t i = 0; i + 1 < value.size(); i += 2) secret.push_back(std::stoi(value.substr(i, 2), nullptr, 16));
        secrets[label] = secret;
    }
    std::vector<segment> flight;
    double hello = 0;
    read_capture(argv[2], flight, hello);
    if (highs) malleate();

    if (mode == "cert") {
        printf("== handshake messages in transcript order\n");
        size_t offset = 0;
        for (size_t i = 0; i < transcript.size(); i++) {
            printf("   offset %5zu  %-28s %5zu bytes\n", offset, name(i).c_str(), transcript[i].data.size());
            offset += transcript[i].data.size();
        }
        for (const std::string& a : alerts) printf("   %s\n", a.c_str());
        size_t total = 0;
        for (const segment& s : flight) total += s.length;
        printf("== server flight, ServerHello .. Finished: %zu TCP segments, %zu bytes\n", flight.size(), total);
        for (size_t j = 0; j < flight.size();) {      // segments that arrive within 5 ms of each other: one burst
            size_t k = j, sum = 0;
            std::string sizes;
            for (; k < flight.size() && flight[k].time - flight[j].time < 0.005; k++) {
                sum += flight[k].length;
                sizes += " " + std::to_string(flight[k].length);
            }
            printf("   %5.1f ms after the ClientHello: %zu segments, %zu bytes:%s\n", (flight[j].time - hello) * 1000, k - j,
                   sum, sizes.c_str());
            j = k;
        }
        for (size_t i = 0; i < transcript.size(); i++)
            if (transcript[i].data[0] == 11) show_certificate(i);
    }
    for (size_t i = 0; i < transcript.size(); i++) {
        if (mode == "hello" && transcript[i].data[0] == 1) show_hello(i);
        if (mode == "cv" && transcript[i].data[0] == 15) check_cv(i);
        if (mode == "finished" && transcript[i].data[0] == 20) check_finished(i);
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra auth.cpp -o auth -lcrypto
./auth cert www.pcap www.keys
# -> == handshake messages in transcript order
# ->    offset     0  client ClientHello             512 bytes
# ->    offset   512  server ServerHello             122 bytes
# ->    offset   634  server EncryptedExtensions       6 bytes
# ->    offset   640  server Certificate            1028 bytes
# ->    offset  1668  server CertificateVerify        79 bytes
# ->    offset  1747  server Finished                 52 bytes
# ->    offset  1799  client Finished                 52 bytes
# ->    server sent alert level 1, description 0 close_notify, under the server application key
# ->    client sent alert level 1, description 0 close_notify, under the client application key
# -> == server flight, ServerHello .. Finished: 1 TCP segments, 1386 bytes
# ->     20.7 ms after the ClientHello: 1 segments, 1386 bytes: 1386
# -> == server Certificate, 1028 bytes; offset, field
# ->        0  msg_type 11, length 1024
# ->        4  certificate_request_context length 0
# ->        5  certificate_list length 1020
# ->        8  entry 0: cert_data length 516, CN www.example.net, EC key prime256v1
# ->      527  entry 0: extensions length 0
# ->      529  entry 1: cert_data length 494, CN Example Issuing CA 1, EC key prime256v1
# ->     1026  entry 1: extensions length 0
./auth hello www.pcap www.keys
# -> == client ClientHello, 512 bytes; extensions, type:length 0:20 11:4 10:22 13172:0 16:14 22:0 23:0 49:0 13:42 43:5 45:2 51:38 21:174
```

</details>

- **Certificate dài 1028 byte và bắt đầu ở offset 640 của transcript**, ngay sau ClientHello 512 byte, ServerHello 122 byte và EncryptedExtensions 6 byte.
- **Server gửi hai chứng chỉ.** Entry 0 là leaf www.example.net, entry 1 là Example Issuing CA 1. Root không có mặt vì client đã có nó trong trust store ([certificate.md](../../certificate/certificate.md) mục 3). `prime256v1` là tên OpenSSL đặt cho đường cong P-256, cũng gọi là secp256r1.
- **Không entry nào có extension**, vì curl không gửi `status_request` (loại 5) hay `signed_certificate_timestamp` (loại 18) trong ClientHello. Dòng cuối output liệt kê 13 extension của ClientHello đó, không có hai loại này ([client-hello.md](../client-hello/client-hello.md) mục 2 đọc từng extension). Mục 2.3 bàn về hai extension đó.
- **Cả flight của server nằm trong một segment 1386 byte**, tới laptop 20.7 ms sau ClientHello ở lần tải này. Mục 2.4 tải chuỗi ECDSA này năm lần: trung vị (median) 20.7 ms, min-max 20.6-20.8 ms. Khoảng 20 ms là RTT do netem. Phần còn lại gồm thời gian xử lý ở server và thời gian đi qua các network namespace, lab không đo riêng hai phần này.
- **Hai alert cuối là `close_notify`**, mỗi bên một cái, đã mã hóa bằng khóa ứng dụng ([record.md](../../record/record.md) mục 6). Alert là một record chở 2 byte, mức độ rồi mã lỗi ([message.md](../message.md) mục 7).

OpenSSL 3.0.2 ghi mỗi thông điệp handshake bằng một lần gọi `ssl3_do_write` ([statem_lib.c dòng 39-49](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L39-L49)), nên mỗi thông điệp nằm trong record riêng, trừ khi nó dài hơn một record (mục 2.4). [RFC 8446 mục 5.1](https://www.rfc-editor.org/rfc/rfc8446#section-5.1) cho phép thư viện khác ghép nhiều thông điệp vào một record. Mỗi record mã hóa thêm 22 byte quanh thông điệp: 5 byte header record, 1 byte loại thật, 16 byte tag ([record.md](../../record/record.md) mục 2). Bảng dưới cộng các record của flight trong output trên:

<div align="center">

| Record | Nội dung | Byte của nội dung | Byte của record |
|:---|:---|---:|---:|
| Bản rõ | ServerHello | 122 | 127 |
| Bản rõ | change_cipher_spec, byte `01` | 1 | 6 |
| Mã hóa | EncryptedExtensions | 6 | 28 |
| Mã hóa | Certificate | 1028 | 1050 |
| Mã hóa | CertificateVerify | 79 | 101 |
| Mã hóa | Finished | 52 | 74 |
| Cả flight | | | 1386 |

</div>

### 2.2. Các trường

Hình dưới là byte của thông điệp Certificate trong output trên:

<p align="center">
  <img src="images/certificate_msg.svg" alt="Thông điệp Certificate 1028 byte của server trong www.pcap, vẽ thành các ô byte có offset. Hàng đầu: offset 0 là 0b, msg_type 11; offset 1 là 00 04 00, length 1024; offset 4 là 00, certificate_request_context dài 0 byte; offset 5 là 00 03 fc, certificate_list 1020; ghi chú context rỗng khi server xác thực, khi trả lời CertificateRequest thì chép context. CertificateEntry 0: offset 8 là 00 02 04, cert_data 516; offset 11 là chứng chỉ X.509 dạng DER 516 byte của www.example.net, khóa EC P-256, khóa này kiểm CertificateVerify; offset 527 là 00 00, extensions 0 byte. CertificateEntry 1: offset 529 là 00 01 ee, cert_data 494; offset 532 là chứng chỉ DER 494 byte của Example Issuing CA 1, khóa này kiểm chữ ký trên leaf; offset 1026 là 00 00, extensions 0 byte. Ghi chú: certificate_list 1020 bằng 3 cộng 516 cộng 2, cộng 3 cộng 494 cộng 2; length 1024 bằng 1 cộng 3 cộng 1020; extension chỉ có khi client hỏi; root không có trong danh sách">
</p>

Bảng dưới là các trường đó cùng bước kiểm của OpenSSL client, trong hàm [`tls_process_server_certificate`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1767):

<div align="center">

| Offset | Độ dài | Trường | Giá trị trong lab | Bên nhận kiểm |
|---:|---:|:---|:---|:---|
| 0 | 1 | `msg_type` | 11 | Đúng chỗ trong thứ tự handshake ([message.md](../message.md) mục 5), sai là `unexpected_message` |
| 1 | 3 | `length` | 1024 | Khớp với số byte của thân thông điệp |
| 4 | 1 | độ dài `certificate_request_context` | 0 | Từ server phải rỗng, sai là `decode_error` ([dòng 1780-1786](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1780-L1786), lab ở mục 4.5). Từ client phải bằng context của CertificateRequest, sai là `decode_error` ([statem_srvr.c dòng 3436-3442](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L3436-L3442)) |
| 5 | 3 | độ dài `certificate_list` | 1020 | Khớp phần còn lại, và server không được gửi danh sách rỗng: sai là `decode_error` (cùng các dòng trên, lab ở mục 4.5) |
| 8 | 3 | độ dài `cert_data` của entry 0 | 516 | Khớp đúng độ dài DER bên trong, sai là `decode_error` ([dòng 1789-1791](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1789-L1791), [1808-1811](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1808-L1811), lab ở mục 4.5) |
| 11 | 516 | `cert_data` của entry 0 | leaf www.example.net | Parse được DER, sai là `bad_certificate` ([dòng 1802-1805](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1802-L1805), lab ở mục 4.5). Rồi kiểm chuỗi và tên |
| 527 | 2 | độ dài `extensions` của entry 0 | 0 | Khớp khối extension, sai là `decode_error` ([dòng 1816-1819](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1816-L1819), [extensions.c dòng 579-583](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L579-L583), lab ở mục 4.5). Extension mà client chưa gửi trong ClientHello là `unsupported_extension` ([extensions.c dòng 612-627](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L612-L627), lab ở mục 4.5) |
| 529 | 3 | độ dài `cert_data` của entry 1 | 494 | Như entry 0 |
| 532 | 494 | `cert_data` của entry 1 | Example Issuing CA 1 | Dùng để dựng chuỗi |
| 1026 | 2 | độ dài `extensions` của entry 1 | 0 | Như entry 0 |

</div>

Các phép kiểm độ dài chỉ báo lỗi khi bên gửi cài sai. Server OpenSSL không tự gửi sai độ dài, nên lab ở mục 4.5 chèn một thư viện vào server để làm sai từng trường. Lần chạy `bad_cert` đảo byte đầu DER của leaf, và curl gửi `bad_certificate`. Lần chạy `bad_certlen` cho `cert_data` dài hơn DER bên trong một byte, và curl gửi `decode_error`. Ba lần chạy khác sửa độ dài context, độ dài `certificate_list` và độ dài `extensions` ngay trước khi server mã hóa record, và client gửi `decode_error`. Một lần nữa đổi loại extension của entry 0 thành loại client chưa gửi, và client gửi `unsupported_extension`. Bước kiểm chuỗi có 11 ca chứng chỉ sai ở [certificate.md](../../certificate/certificate.md) mục 4. Note này có thêm ca OCSP ở mục 2.3 và ca chứng chỉ client rỗng ở mục 6.2.

Leaf phải đứng đầu (MUST). Mỗi chứng chỉ sau đó nên (SHOULD) chứng thực chứng chỉ đứng ngay trước nó. Bên nhận cũng nên (SHOULD) chịu được chứng chỉ thừa và sai thứ tự ([RFC 8446 mục 4.4.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.2)). Chuỗi có mười CA thừa ở mục 2.4 vẫn cho HTTP 200 với curl.

Mỗi lab tạo khóa và chứng chỉ mới. Chữ ký ECDSA của CA nằm trong mỗi chứng chỉ, và thường dài 70 tới 72 byte, tùy lần ký (mục 3.1). Độ dài chứng chỉ và Certificate vì vậy lệch một hai byte giữa các capture của note: 1028 byte ở đây, 1029 byte ở mục 6.1.

### 2.3. Extension của từng entry

OCSP response là câu trả lời có chữ ký về trạng thái của một chứng chỉ ([RFC 6960 mục 2.2](https://www.rfc-editor.org/rfc/rfc6960#section-2.2)). Trạng thái là `good` (chưa bị thu hồi), `revoked` (đã bị thu hồi) hay `unknown` (responder không biết chứng chỉ này). Bên ký là CA phát hành chứng chỉ, một responder được CA ủy quyền ([RFC 6960 mục 2.6](https://www.rfc-editor.org/rfc/rfc6960#section-2.6)), hay một responder mà bên kiểm đã được cấu hình để tin (cũng [RFC 6960 mục 2.2](https://www.rfc-editor.org/rfc/rfc6960#section-2.2)). Câu trả lời có hạn ngắn: 7 ngày trong lab dưới. Server staple câu trả lời, tức tự lấy nó từ CA rồi gửi kèm trong handshake, để client khỏi phải hỏi CA ([certificate.md](../../certificate/certificate.md) mục 6). SCT (Signed Certificate Timestamp) là lời hứa có chữ ký của một log Certificate Transparency. Log hứa sẽ đưa chứng chỉ vào cây Merkle công khai của nó trong một thời hạn cố định, gọi là Maximum Merge Delay ([RFC 6962 mục 3](https://www.rfc-editor.org/rfc/rfc6962#section-3), [certificate.md](../../certificate/certificate.md) mục 7).

TLS 1.3 đặt cả hai vào extension của CertificateEntry: OCSP response trong `status_request` (loại 5), SCT trong `signed_certificate_timestamp` (loại 18). Trong TLS 1.2, OCSP response đi trong thông điệp CertificateStatus riêng, dạng bản rõ ([RFC 8446 mục 4.4.2.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.2.1)). Server chỉ gửi hai extension này khi client đã gửi extension cùng loại trong ClientHello ([RFC 8446 mục 4.4.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.2)).

Lab dưới đây cho Example Issuing CA 1 trả lời một OCSP request cho chứng chỉ của www.example.net bằng `openssl ocsp`, từ file index của CA (`index.txt`). Lab tạo ba câu trả lời. `good.der` nói `good`, `revoked.der` nói `revoked`. `self.der` nói `good` nhưng được ký bằng khóa của chính server, khóa không có quyền ký OCSP response. Web server staple một câu trả lời bằng `s_server -status_file`. Laptop kết nối hai lần bằng `s_client -status`, lệnh gửi `status_request` trong ClientHello: lần đầu server staple `good.der`, lần sau staple `revoked.der`. Cuối cùng, web server chạy bốn lần, lần lượt staple `good.der`, không staple gì, staple `revoked.der` và staple `self.der`. Mỗi lần, `curl --cert-status` tải trang một lần.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. Example Issuing CA 1
# answers an OCSP request for www.example.net with openssl ocsp, from its
# index file (index.txt): good, then revoked after the certificate is marked
# revoked there. A third answer, good again, is signed with the server's own
# key, which may not sign OCSP responses. The web server staples one answer
# (s_server -status_file). The laptop connects with s_client -status, which
# asks for it: with the good answer (frames in ocsp.pcap, secrets in
# ocsp.keys), then with the revoked one. Last, curl --cert-status, which
# checks the stapled answer, against the web server run four times. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash ocsp.sh
. ./office.sh
. ./tlsnet.sh
cd /run/tls
echo '<h1>Example</h1>' > htdocs/index.html
serial=$(openssl x509 -in www.pem -noout -serial | cut -d= -f2)
expiry=$(date -u -d "$(openssl x509 -in www.pem -noout -enddate | cut -d= -f2)" +%y%m%d%H%M%SZ)
openssl ocsp -issuer issuing.pem -cert www.pem -no_nonce -reqout request.der
respond() {                                   # respond STATUS REVOKED SIGNER FILE: an answer to request.der
    printf '%s\t%s\t%s\t%s\tunknown\t/CN=www.example.net\n' $1 $expiry "$2" $serial > index.txt
    openssl ocsp -index index.txt -CA issuing.pem -rsigner $3.pem -rkey $3.key -reqin request.der \
        -respout $4 -ndays 7 > /dev/null 2>&1
    echo "$4: signed by the key of $3.pem"
}
respond V '' issuing good.der
respond V '' www self.der
respond R "$(date -u +%y%m%d%H%M%SZ),keyCompromise" issuing revoked.der
cd - > /dev/null
status() {                                    # status FILE [S_CLIENT_OPTIONS]: what s_client -status prints
    echo "== s_client -status, server stapling $1"
    tls_server -status_file /run/tls/$1
    ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile /run/tls/root.pem -status "${@:2}" < /dev/null 2> /dev/null |
        sed -n -e 's/^ *\(OCSP Response Status: .*\)/   \1/p' -e 's/^ *\(Cert Status: .*\)/   \1/p' \
            -e 's/^\(New, .*\)/   \1/p' -e 's/^ *\(Verify return code: .*\)/   \1/p'
    tls_stop
}
./capture laptop:eth0 1200 ocsp.pcap & capture=$!
sleep 0.2
: > ocsp.keys                                 # s_client appends to its key log
status good.der -keylogfile ocsp.keys
wait $capture
status revoked.der
check() {                                     # check CASE [S_SERVER_OPTIONS]: curl --cert-status
    local code=0 http
    tls_server "${@:2}"
    http=$(https https://www.example.net/index.html --cert-status -sS -o /dev/null -w '%{http_code}' 2> curl.err) || code=$?
    printf '   %-20s %s\n' "$1" "$([ $code = 0 ] && echo "HTTP $http" || echo "curl exit $code: $(sed -n 's/^curl: ([0-9]*) //p' curl.err)")"
    tls_stop
}
echo "== curl --cert-status"
check "good.der stapled" -status_file /run/tls/good.der
check "nothing stapled"
check "revoked.der stapled" -status_file /run/tls/revoked.der
check "self.der stapled" -status_file /run/tls/self.der
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash ocsp.sh
# -> good.der: signed by the key of issuing.pem
# -> self.der: signed by the key of www.pem
# -> revoked.der: signed by the key of issuing.pem
# -> == s_client -status, server stapling good.der
# ->    OCSP Response Status: successful (0x0)
# ->    Cert Status: good
# ->    New, TLSv1.3, Cipher is TLS_AES_256_GCM_SHA384
# ->    Verify return code: 0 (ok)
# -> == s_client -status, server stapling revoked.der
# ->    OCSP Response Status: successful (0x0)
# ->    Cert Status: revoked
# ->    New, TLSv1.3, Cipher is TLS_AES_256_GCM_SHA384
# ->    Verify return code: 0 (ok)
# -> == curl --cert-status
# ->    good.der stapled     HTTP 200
# ->    nothing stapled      curl exit 91: No OCSP response received
# ->    revoked.der stapled  curl exit 91: SSL certificate revocation reason: keyCompromise (1)
# ->    self.der stapled     curl exit 91: OCSP response verification failed
./auth cert ocsp.pcap ocsp.keys | sed -n '/^== server Certificate/,$p'
# -> == server Certificate, 1871 bytes; offset, field
# ->        0  msg_type 11, length 1867
# ->        4  certificate_request_context length 0
# ->        5  certificate_list length 1863
# ->        8  entry 0: cert_data length 516, CN www.example.net, EC key prime256v1
# ->      527  entry 0: extensions length 843
# ->      529    extension 5 (status_request), length 839, first bytes 00 05 03 47 01 00 03 43 30 82 03 3f
# ->      533        status_type 1 (ocsp)
# ->      534        OCSPResponse length 835: successful, certificate good, nextUpdate 7 days after thisUpdate
# ->                  certs[0] of the response: CN Example Issuing CA 1, 494 bytes of DER
# ->     1372  entry 1: cert_data length 494, CN Example Issuing CA 1, EC key prime256v1
# ->     1869  entry 1: extensions length 0
```

</details>

Extension nằm ở offset 529 của thông điệp, ngay sau trường độ dài `extensions` của entry 0 ở offset 527. Trường đó rộng 2 byte và có giá trị 843. Bảng dưới là các trường của extension cùng bước kiểm của OpenSSL client:

<div align="center">

| Offset | Độ dài | Byte | Trường | Bên nhận kiểm |
|---:|---:|:---|:---|:---|
| 529 | 2 | `00 05` | `extension_type`, 5 (`status_request`) | Client đã gửi `status_request`, nếu không là `unsupported_extension` ([extensions.c dòng 612-627](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L612-L627), lab ở mục 4.5) |
| 531 | 2 | `03 47` | độ dài `extension_data`, 839 | Khớp phần còn lại của khối extension |
| 533 | 1 | `01` | `status_type`, 1 (`ocsp`, [RFC 6066 mục 8](https://www.rfc-editor.org/rfc/rfc6066#section-8)) | Phải là 1, sai là `decode_error` ([statem_clnt.c dòng 2631-2635](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L2631-L2635), lab ở mục 4.5) |
| 534 | 3 | `00 03 43` | độ dài `OCSPResponse`, 835 | Khớp phần còn lại, sai là `decode_error` ([dòng 2636-2640](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L2636-L2640), lab ở mục 4.5) |
| 537 | 835 | `30 82 03 3f ...` | `OCSPResponse` dạng DER ([RFC 6960 mục 4.2.1](https://www.rfc-editor.org/rfc/rfc6960#section-4.2.1)), SEQUENCE dài 831 byte cộng 4 byte header, kèm chứng chỉ của bên ký | Thư viện chỉ chuyển cho callback của ứng dụng |

</div>

- **Server chỉ staple khi được hỏi.** Ở mục 2.1, curl không hỏi và entry 0 có 0 byte extension. Ở đây `s_client -status` hỏi, và entry 0 mang 843 byte extension. Certificate vì vậy dài 1871 byte, so với $1871 - 843 = 1028$ byte nếu không có extension.
- **Response chở cả chứng chỉ của bên ký.** Dòng `certs[0] of the response` cho thấy `openssl ocsp` đính kèm chứng chỉ 494 byte của Example Issuing CA 1. Chứng chỉ này chiếm hơn nửa trong 835 byte của response, dù client đã có nó ở entry 1. Tùy chọn `-resp_no_certs` của `openssl ocsp` bỏ nó ([openssl-ocsp(1ssl)](https://www.openssl.org/docs/man3.0/man1/openssl-ocsp.html)).
- **Response chỉ nằm ở entry 0.** [`tls_construct_stoc_status_request`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1403-L1440) của server bỏ qua mọi entry có `chainidx` khác 0. Client OpenSSL cũng bỏ qua response nằm ở entry khác entry 0 ([extensions_clnt.c dòng 1406-1411](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L1406-L1411)).
- **`s_client -status` không kiểm response.** Với `revoked.der`, nó in `Cert Status: revoked` mà handshake vẫn xong (`New, TLSv1.3`). Hàm [`ocsp_resp_cb`](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_client.c#L3366-L3388) của nó chỉ in response rồi trả 1. Dòng `Verify return code: 0 (ok)` là kết quả kiểm chuỗi chứng chỉ, không phải kiểm OCSP. Thư viện chỉ chuyển response cho callback mà ứng dụng đăng ký bằng [`SSL_CTX_set_tlsext_status_cb`](https://www.openssl.org/docs/man3.0/man3/SSL_CTX_set_tlsext_status_cb.html).
- **curl kiểm khi có `--cert-status`.** Hàm [`verifystatus`](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L1884-L2025) kiểm chữ ký của response bằng `OCSP_basic_verify`, tìm đúng chứng chỉ bằng `OCSP_resp_find_status`, kiểm thời hạn bằng `OCSP_check_validity`, rồi đọc trạng thái. Mọi lỗi ở đây là mã 91, `CURLE_SSL_INVALIDCERTSTATUS` ([libcurl-errors.3 dòng 252-253](https://github.com/curl/curl/blob/curl-7_81_0/docs/libcurl/libcurl-errors.3#L252-L253)). Không có response thì curl báo `No OCSP response received`. Response `revoked` thì curl báo lý do `keyCompromise`. Response ký bằng khóa của server thì curl báo `OCSP response verification failed`, vì khóa đó không thuộc CA phát hành chứng chỉ, cũng không thuộc responder nào được CA ủy quyền hay được curl tin ([RFC 6960 mục 4.2.2.2](https://www.rfc-editor.org/rfc/rfc6960#section-4.2.2.2)). Server vì vậy không tự viết được câu trả lời `good`.

> Server staple OCSP response không có nghĩa là client đã kiểm nó. OpenSSL chỉ chuyển response cho callback của ứng dụng, còn curl chỉ kiểm khi có `--cert-status`.

Lab tiếp theo dựng một log Certificate Transparency của riêng lab: một khóa P-256 ký một SCT cho chứng chỉ của www.example.net. Nội dung được ký theo [RFC 6962 mục 3.2](https://www.rfc-editor.org/rfc/rfc6962#section-3.2): phiên bản 0, `signature_type` 0, timestamp, `entry_type` 0 (`x509_entry`), chứng chỉ có 3 byte độ dài đứng trước, rồi khối extension rỗng. Server OpenSSL không tự tạo SCT. Nó gửi nguyên văn một khối byte đọc từ file của `s_server -serverinfo`. File chứa một khối PEM `SERVERINFOV2`, mở đầu bằng 4 byte context `0x00001080`. Cờ `0x0080` (`SSL_EXT_CLIENT_HELLO`) cho biết client hỏi extension này trong ClientHello. Cờ `0x1000` (`SSL_EXT_TLS1_3_CERTIFICATE`) cho biết server trả nó trong Certificate của TLS 1.3 ([ssl.h.in dòng 271-277](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/ssl.h.in#L271-L277)). Laptop hỏi SCT bằng `s_client -ct`, và biết log của lab qua một file danh sách log. Lab chạy năm lần. Lần đầu dùng SCT như đã ký. Lần thứ hai dùng chính SCT đó nhưng timestamp lớn hơn 1 ms. Lần thứ ba dùng một SCT ký đúng cho timestamp một giờ sau. Lần thứ tư đổi byte `version` của SCT đầu thành 1. Lần cuối dùng SCT đầu nhưng danh sách log của laptop chứa khóa của một log khác.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh, and a Certificate
# Transparency log of the lab: a P-256 key that signs SCTs for the
# certificate of www.example.net, with the signed data of RFC 6962 section
# 3.2. The web server sends one SCT in the leaf's CertificateEntry through
# s_server -serverinfo, a PEM block SERVERINFOV2 whose 4-byte context
# 0x00001080 means ClientHello and TLS 1.3 Certificate. The laptop asks for
# it with s_client -ct and knows the log from a log list. Five times: the
# SCT as signed (frames in sct.pcap, secrets in sct.keys); the same SCT with
# its timestamp one millisecond later; an SCT signed for a timestamp one
# hour ahead; the first SCT with version byte 1; the first SCT again with a
# log list that holds another key. Needs no root:
#   unshare --user --map-root-user --net --mount bash sct.sh
. ./office.sh
. ./tlsnet.sh
cd /run/tls
echo '<h1>Example</h1>' > htdocs/index.html
key log
key other
for k in log other; do                        # a log list with the lab's log, and one with another key
    openssl pkey -in $k.key -pubout -outform DER -out $k.der
    printf 'enabled_logs = %s\n[%s]\ndescription = CT log %s\nkey = %s\n' $k $k $k "$(base64 -w 0 $k.der)" > $k.cnf
done
log_id=$(openssl dgst -sha256 -binary log.der | xxd -p -c 32)
cert=$(openssl x509 -in www.pem -outform DER | xxd -p -c 4096)
sign_sct() {                                  # sign_sct TIMESTAMP: the log's signature, in hex
    # version 0, signature_type 0, timestamp, entry_type 0 (x509_entry), the certificate with a
    # 3-byte length, empty extensions
    printf '0000%016x0000%06x%s0000' $1 $((${#cert} / 2)) $cert | xxd -r -p > sct.tbs
    openssl dgst -sha256 -sign log.key sct.tbs | xxd -p -c 256
}
serverinfo() {                                # serverinfo VERSION TIMESTAMP SIGNATURE FILE: one SCT as serverinfo
    local sct=$(printf '%02x%s%016x0000%s%04x%s' $1 $log_id $2 0403 $((${#3} / 2)) $3)
    local list=$(printf '%04x%s' $((${#sct} / 2)) $sct)
    echo "-----BEGIN SERVERINFOV2 FOR www.example.net-----" > $4
    printf '000010800012%04x%04x%s' $((${#list} / 2 + 2)) $((${#list} / 2)) $list | xxd -r -p | base64 -w 64 >> $4
    echo "-----END SERVERINFOV2 FOR www.example.net-----" >> $4
}
time=$(($(date +%s) * 1000 - 60000))          # one minute ago, in ms since 1970
future=$(($(date +%s) * 1000 + 3600000))      # one hour ahead
sig=$(sign_sct $time)
serverinfo 0 $time $sig sct.pem
serverinfo 0 $((time + 1)) $sig later.pem
serverinfo 0 $future $(sign_sct $future) future.pem
serverinfo 1 $time $sig version.pem
cd - > /dev/null
check() {                                     # check FILE LOGS [S_CLIENT_OPTIONS]: what s_client -ct prints
    echo "== s_client -ct with log list $2.cnf, server sending $1"
    tls_server -serverinfo /run/tls/$1
    ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile /run/tls/root.pem -ct -ctlogfile /run/tls/$2.cnf "${@:3}" < /dev/null 2> /dev/null |
        sed -n -e 's/^\(SCTs present.*\)/   \1/p' -e 's/^\(SCT validation status: .*\)/   \1/p' \
            -e 's/^ *\(Timestamp : .*\)/   \1/p' -e 's/^\(New, .*\)/   \1/p'
    tls_stop
}
./capture laptop:eth0 1000 sct.pcap & capture=$!
sleep 0.2
: > sct.keys                                  # s_client appends to its key log
check sct.pem log -keylogfile sct.keys
wait $capture
check later.pem log
check future.pem log
check version.pem log
check sct.pem other
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash sct.sh
# -> == s_client -ct with log list log.cnf, server sending sct.pem
# ->    SCTs present (1)
# ->    SCT validation status: valid
# ->    Timestamp : Nov 12 10:04:56.000 2026 GMT
# ->    New, TLSv1.3, Cipher is TLS_AES_256_GCM_SHA384
# -> == s_client -ct with log list log.cnf, server sending later.pem
# ->    SCTs present (1)
# ->    SCT validation status: invalid
# ->    Timestamp : Nov 12 10:04:56.001 2026 GMT
# ->    New, TLSv1.3, Cipher is TLS_AES_256_GCM_SHA384
# -> == s_client -ct with log list log.cnf, server sending future.pem
# ->    SCTs present (1)
# ->    SCT validation status: invalid
# ->    Timestamp : Nov 12 11:05:56.000 2026 GMT
# ->    New, TLSv1.3, Cipher is TLS_AES_256_GCM_SHA384
# -> == s_client -ct with log list log.cnf, server sending version.pem
# ->    SCTs present (1)
# ->    SCT validation status: unknown version
# ->    New, TLSv1.3, Cipher is TLS_AES_256_GCM_SHA384
# -> == s_client -ct with log list other.cnf, server sending sct.pem
# ->    SCTs present (1)
# ->    SCT validation status: unknown log
# ->    Timestamp : Nov 12 10:04:56.000 2026 GMT
# ->    New, TLSv1.3, Cipher is TLS_AES_256_GCM_SHA384
./auth cert sct.pcap sct.keys | sed -n '/^== server Certificate/,$p'
# -> == server Certificate, 1156 bytes; offset, field
# ->        0  msg_type 11, length 1152
# ->        4  certificate_request_context length 0
# ->        5  certificate_list length 1148
# ->        8  entry 0: cert_data length 517, CN www.example.net, EC key prime256v1
# ->      528  entry 0: extensions length 126
# ->      530    extension 18 (signed_certificate_timestamp), length 122, first bytes 00 12 00 7a 00 78 00 76 00 f4 ab 41
# ->      534        sct_list length 120
# ->      536          SerializedSCT length 118
# ->      538          version 0, log_id f4ab41bc30328324...
# ->      571          timestamp 1794477896000 ms since 1970, extensions length 0
# ->      581          hash 4, signature 3, signature length 71
# ->      656  entry 1: cert_data length 495, CN Example Issuing CA 1, EC key prime256v1
# ->     1154  entry 1: extensions length 0
```

</details>

Extension chở một SignedCertificateTimestampList ([RFC 6962 mục 3.3](https://www.rfc-editor.org/rfc/rfc6962#section-3.3)): một trường độ dài 2 byte, rồi các SCT, mỗi SCT có 2 byte độ dài riêng. Các trường của SCT trong output trên:

<div align="center">

| Offset | Độ dài | Byte | Trường | Bên nhận kiểm |
|---:|---:|:---|:---|:---|
| 530 | 2 | `00 12` | `extension_type`, 18 | Client đã bật kiểm CT, như `s_client -ct`, hay đã đăng ký custom extension cho loại 18, nếu không là `unsupported_extension` ([extensions_clnt.c dòng 1439-1472](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L1439-L1472), lab ở mục 4.5) |
| 532 | 2 | `00 7a` | độ dài `extension_data`, 122 | Khớp phần còn lại |
| 534 | 2 | `00 78` | độ dài `sct_list`, 120 | Khớp phần còn lại |
| 536 | 2 | `00 76` | độ dài SCT, 118 | Khớp phần còn lại |
| 538 | 1 | `00` | `version`, 0 (v1) | Phải là v1, nếu không là trạng thái `unknown version` ([ct_sct.c dòng 301-304](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ct/ct_sct.c#L301-L304)) |
| 539 | 32 | `f4 ab 41 bc ...` | `log_id`: SHA-256 của khóa công khai dạng DER của log | Có trong danh sách log của client, nếu không là `unknown log` ([ct_sct.c dòng 306-313](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ct/ct_sct.c#L306-L313)) |
| 571 | 8 | | `timestamp`, ms từ năm 1970 | Không ở tương lai, nếu không là `invalid` ([ct_vfy.c dòng 116-118](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ct/ct_vfy.c#L116-L118)) |
| 579 | 2 | `00 00` | độ dài `extensions` của SCT, 0 | |
| 581 | 2 | `04 03` | hàm băm 4 (SHA-256), chữ ký 3 (ECDSA) | |
| 583 | 2 | `00 47` | độ dài chữ ký, 71 | |
| 585 | 71 | | chữ ký DER của log | Kiểm bằng khóa của log trên nội dung được ký, nếu sai là `invalid` |

</div>

- **SCT đúng cho trạng thái `valid`.** OpenSSL dựng lại đúng nội dung được ký của RFC 6962 mục 3.2 từ leaf nhận được ([ct_vfy.c dòng 52-90](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ct/ct_vfy.c#L52-L90)), rồi kiểm chữ ký bằng khóa của log.
- **Đổi timestamp 1 ms là `invalid`.** Timestamp nằm trong nội dung được ký, nên chữ ký của log không còn khớp.
- **Timestamp ở tương lai cũng là `invalid`.** SCT thứ ba được ký đúng cho timestamp của nó, nên chỉ bước kiểm "không ở tương lai" làm nó hỏng.
- **Version khác 0 là `unknown version`, log lạ là `unknown log`.** Hai trạng thái này có trước bước kiểm chữ ký, vì client không biết đọc SCT đó, hay không có khóa để kiểm.
- **Handshake vẫn xong ở cả năm lần.** `s_client -ct` bật kiểm SCT ở chế độ permissive ([s_client.c dòng 1879-1880](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_client.c#L1879-L1880)), tức chỉ in kết quả. Lab không chạy chế độ strict, vì `s_client` không có tùy chọn bật nó. Theo source, ở chế độ strict, client không có SCT `valid` nào thì hủy handshake với `handshake_failure` ([ssl_lib.c dòng 5112-5127](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c#L5112-L5127), [5259-5262](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c#L5259-L5262)).
- **SCT cũng chỉ nằm ở entry 0**, vì callback của serverinfo bỏ qua các entry khác ([ssl_rsa.c dòng 613-614](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_rsa.c#L613-L614)).

SCT tới client theo ba cách: nhúng trong chính chứng chỉ ([certificate.md](../../certificate/certificate.md) mục 7), trong extension này, hay trong OCSP response ([RFC 6962 mục 3.3](https://www.rfc-editor.org/rfc/rfc6962#section-3.3)).

### 2.4. Kích thước chuỗi và RTT đầu

Cwnd ban đầu (initial congestion window) là số segment mà một kết nối TCP mới được gửi trước khi nhận ACK đầu tiên. Linux đặt nó bằng 10 segment, và đếm theo segment, không theo byte ([congestion.md](../../../../transport/tcp/congestion/congestion.md) mục 2.1, [record.md](../../record/record.md) mục 4). Handshake chỉ tốn một RTT khi flight đầu của server, từ ServerHello tới Finished, nằm trong 10 segment đó. Với MSS 1448 byte của lab, 10 segment chở tối đa 14480 byte. Phần lớn flight là Certificate.

> Flight đầu của server dài quá 10 segment thì handshake tốn thêm một RTT.

Lab dưới đây cho laptop tải trang năm lần với mỗi chuỗi trong ba chuỗi cho www.example.net. Chuỗi thứ nhất là chuỗi ECDSA P-256 của `tlsnet.sh`. Chuỗi thứ hai là chuỗi RSA-4096 dưới một root RSA riêng. Chuỗi thứ ba là chính chuỗi RSA đó kèm mười chứng chỉ CA mà client không cần. Đổi sang khóa RSA-4096 làm đổi hai thứ cùng lúc: Certificate dài hơn, và chữ ký CertificateVerify chậm hơn. Cả hai đều có thể làm flight tới laptop muộn hơn, nên lab đo cả hai:

- **Thời điểm flight của server tới laptop**, đọc bằng chương trình ở mục 2.1 từ capture ở laptop. Chương trình gom thành một đợt (burst) mọi segment tới laptop trong vòng 5 ms kể từ segment đầu của đợt đó.
- **Thời gian ký CertificateVerify ngay trong server.** Mỗi lần tải dùng một `s_server` mới, chạy kèm một thư viện nhỏ nạp bằng `LD_PRELOAD`. Thư viện bọc hàm `EVP_DigestSign`, hàm libssl gọi hai lần: lần đầu chỉ hỏi độ dài chữ ký, lần sau mới ký ([statem_lib.c dòng 354-360](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L354-L360)). Thư viện đo lần sau và ghi kết quả vào log của server.

Server chạy trên CPU 2, mọi thứ khác trên CPU 4, để thời gian không phụ thuộc CPU mà scheduler chọn. Lab in load average trước và sau, vì máy đo chạy cả tiến trình khác trong lúc đo. Cuối lab, `strace` ghi các lần ghi lên socket của một server với chuỗi 12 chứng chỉ, để thấy server ghi flight xuống socket thành mấy lần.

<details>
<summary>Code</summary>

```c
// Preloaded into openssl s_server (LD_PRELOAD): it wraps EVP_DigestSign, the
// call that makes the CertificateVerify signature, and prints to stderr how
// long the signature took.
//   gcc -shared -fPIC -O2 -Wall -Wextra signtime.c -o signtime.so -ldl
#define _GNU_SOURCE
#include <dlfcn.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <time.h>

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

int EVP_DigestSign(EVP_MD_CTX* ctx, unsigned char* sig, size_t* siglen, const unsigned char* tbs, size_t tbslen) {
    int (*real)(EVP_MD_CTX*, unsigned char*, size_t*, const unsigned char*, size_t) =
        (int (*)(EVP_MD_CTX*, unsigned char*, size_t*, const unsigned char*, size_t))dlsym(RTLD_NEXT, "EVP_DigestSign");
    if (sig == NULL) return real(ctx, sig, siglen, tbs, tbslen);   // libssl first asks for the length only
    double start = now_ms();
    int ok = real(ctx, sig, siglen, tbs, tbslen);
    fprintf(stderr, "signature %.2f ms\n", now_ms() - start);
    return ok;
}
```

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh, and two more chains for
# www.example.net: RSA-4096 keys under an RSA root, and the same RSA chain
# followed by ten CA certificates that the client does not need. The laptop
# fetches the page five times per chain with curl, each time from a new
# openssl s_server with signtime.so preloaded. Frames go to ecdsa1.pcap ..
# big5.pcap, curl's secrets to ecdsa1.keys .. big5.keys. The server runs on
# CPU 2 and everything else on CPU 4; gso_max_segs 1 makes the web server
# send each TCP segment as its own frame. Printed: for each fetch, the HTTP
# status, the signature time from signtime.so, and when the first and the
# last segment of the server's flight reached the laptop, in ms after the
# ClientHello left it; for each chain, the median (min-max) of its five
# fetches; the load average before and after. Last, the long chain once more
# with strace on the server: its first three writes to the socket, in ms
# after the first.
# Needs no root:
#   unshare --user --map-root-user --net --mount bash chains.sh
. ./office.sh
. ./tlsnet.sh
lab=$PWD
taskset -cp 4 $$ > /dev/null
ip -n web link set eth0 gso_max_segs 1
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
rsa() { openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:4096 -out /run/tls/$1.key 2> /dev/null; }
rsa rsa_root
rsa rsa_issuing
rsa rsa_www
rsa extra
openssl req -x509 -new -key /run/tls/rsa_root.key -subj "/C=US/O=Example Trust/CN=Example RSA Root CA" -days 3650 \
    -addext 'basicConstraints=critical,CA:TRUE' -addext 'keyUsage=critical,keyCertSign,cRLSign' -out /run/tls/rsa_root.pem
sign rsa_issuing rsa_root "/C=US/O=Example Trust/CN=Example RSA Issuing CA 1" 1825 \
    'basicConstraints=critical,CA:TRUE,pathlen:0\nkeyUsage=critical,keyCertSign,cRLSign\n'
sign rsa_www rsa_issuing "/CN=www.example.net" 90 \
    'basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:www.example.net,DNS:example.net\n'
cp /run/tls/rsa_issuing.pem /run/tls/big_chain.pem
for i in 1 2 3 4 5 6 7 8 9 10; do               # ten more CA certificates, all for one extra key
    cp /run/tls/extra.key /run/tls/old$i.key
    sign old$i rsa_root "/C=US/O=Example Trust/CN=Example Old CA $i" 1825 'basicConstraints=critical,CA:TRUE\n'
    cat /run/tls/old$i.pem >> /run/tls/big_chain.pem
done
serve() {                                     # serve COMMAND: the web server on CPU 2, port 443
    (cd /run/tls/htdocs && exec ip netns exec web taskset -c 2 "$@") > /run/tls/server.log 2>&1 &
    server=$!
    until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
}
fetch() {                                     # fetch NAME ROOT S_SERVER_OPTIONS: one fetch, captured
    serve env LD_PRELOAD=$lab/signtime.so openssl s_server -accept 443 -WWW -quiet "${@:3}"
    ./capture laptop:eth0 600 $1.pcap & capture=$!
    sleep 0.2
    : > $1.keys                               # curl appends to its key log
    local http=$(SSLKEYLOGFILE=$1.keys https https://www.example.net/index.html --cacert /run/tls/$2.pem \
        -o /dev/null -w '%{http_code}')
    wait $capture
    tls_stop
    local times=$(./auth cert $1.pcap $1.keys |
        LC_ALL=C awk '/ms after the ClientHello/ { if (first == "") first = $1; last = $1 } END { print first, last }')
    local signed=$(sed -n 's/^signature \([0-9.]*\) ms$/\1/p' /run/tls/server.log)
    echo "$signed $times" >> /run/tls/times_${1%[0-9]}
    set -- $1 $http $signed $times
    printf '%-7s HTTP %s, signature %5s ms, first segment %s ms, last segment %s ms\n' "$@"
}
load_before=$(cut -d ' ' -f 1-3 /proc/loadavg)
for run in 1 2 3 4 5; do
    fetch ecdsa$run root -cert /run/tls/www.pem -key /run/tls/www.key -cert_chain /run/tls/issuing.pem
    fetch rsa$run rsa_root -cert /run/tls/rsa_www.pem -key /run/tls/rsa_www.key -cert_chain /run/tls/rsa_issuing.pem
    fetch big$run rsa_root -cert /run/tls/rsa_www.pem -key /run/tls/rsa_www.key -cert_chain /run/tls/big_chain.pem
done
spread() {                                    # spread COLUMN FORMAT: median (min-max) of one column of stdin
    cut -d ' ' -f $1 | LC_ALL=C sort -n |
        LC_ALL=C awk -v f=$2 '{ v[NR] = $1 } END { printf f " (" f "-" f ")", v[int((NR + 1) / 2)], v[1], v[NR] }'
}
for c in ecdsa rsa big; do
    printf '%-6s signature %s ms, first segment %s ms, last segment %s ms\n' $c \
        "$(spread 1 %.2f < /run/tls/times_$c)" "$(spread 2 %.1f < /run/tls/times_$c)" \
        "$(spread 3 %.1f < /run/tls/times_$c)"
done
echo "load average before: $load_before, after: $(cut -d ' ' -f 1-3 /proc/loadavg)"
serve strace -f -ttt -e trace=write -o /run/tls/writes openssl s_server -accept 443 -WWW -quiet -naccept 1 \
    -cert /run/tls/rsa_www.pem -key /run/tls/rsa_www.key -cert_chain /run/tls/big_chain.pem
https https://www.example.net/index.html --cacert /run/tls/rsa_root.pem -o /dev/null
wait $server
printf 'big, first writes of the server to the socket:'
LC_ALL=C awk '/ write\([3-9],/ && n < 3 { if (n == 0) start = $2
    printf "%s %s bytes at %.1f ms", (n ? "," : ""), $NF, ($2 - start) * 1000; n++ } END { print "" }' /run/tls/writes
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -shared -fPIC -O2 -Wall -Wextra signtime.c -o signtime.so -ldl
unshare --user --map-root-user --net --mount bash chains.sh
# -> ecdsa1  HTTP 200, signature  0.08 ms, first segment 20.8 ms, last segment 20.8 ms
# -> rsa1    HTTP 200, signature  8.70 ms, first segment 29.4 ms, last segment 29.4 ms
# -> big1    HTTP 200, signature  9.01 ms, first segment 20.8 ms, last segment 40.9 ms
# -> ecdsa2  HTTP 200, signature  0.07 ms, first segment 20.8 ms, last segment 20.8 ms
# -> rsa2    HTTP 200, signature  9.29 ms, first segment 30.0 ms, last segment 30.0 ms
# -> big2    HTTP 200, signature  3.55 ms, first segment 20.5 ms, last segment 40.6 ms
# -> ecdsa3  HTTP 200, signature  0.08 ms, first segment 20.7 ms, last segment 20.7 ms
# -> rsa3    HTTP 200, signature  8.51 ms, first segment 29.4 ms, last segment 29.4 ms
# -> big3    HTTP 200, signature  5.13 ms, first segment 20.5 ms, last segment 40.6 ms
# -> ecdsa4  HTTP 200, signature  0.06 ms, first segment 20.6 ms, last segment 20.6 ms
# -> rsa4    HTTP 200, signature  8.48 ms, first segment 29.3 ms, last segment 29.3 ms
# -> big4    HTTP 200, signature  8.35 ms, first segment 20.7 ms, last segment 40.8 ms
# -> ecdsa5  HTTP 200, signature  0.07 ms, first segment 20.6 ms, last segment 20.6 ms
# -> rsa5    HTTP 200, signature  8.34 ms, first segment 29.0 ms, last segment 29.0 ms
# -> big5    HTTP 200, signature  8.31 ms, first segment 20.6 ms, last segment 40.6 ms
# -> ecdsa  signature 0.07 (0.06-0.08) ms, first segment 20.7 (20.6-20.8) ms, last segment 20.7 (20.6-20.8) ms
# -> rsa    signature 8.51 (8.34-9.29) ms, first segment 29.4 (29.0-30.0) ms, last segment 29.4 (29.0-30.0) ms
# -> big    signature 8.31 (3.55-9.01) ms, first segment 20.6 (20.5-20.8) ms, last segment 40.6 (40.6-40.9) ms
# -> load average before: 4.18 2.94 2.72, after: 4.08 2.96 2.73
# -> big, first writes of the server to the socket: 4096 bytes at 0.0 ms, 12471 bytes at 0.2 ms, 1002 bytes at 8.8 ms
```

</details>

Lệnh dưới đây in độ dài Certificate, CertificateVerify, các entry và các segment của flight ở lần tải đầu của mỗi chuỗi, rồi độ dài flight ECDSA ở cả năm lần tải:

<details>
<summary>Output</summary>

```bash
for c in ecdsa rsa big; do echo "$c:"; ./auth cert ${c}1.pcap ${c}1.keys | grep -E '^   offset .* server Certificate|cert_data|^== server flight|ms after the ClientHello'; done
# -> ecdsa:
# ->    offset   640  server Certificate            1029 bytes
# ->    offset  1669  server CertificateVerify        79 bytes
# -> == server flight, ServerHello .. Finished: 1 TCP segments, 1387 bytes
# ->     20.8 ms after the ClientHello: 1 segments, 1387 bytes: 1387
# ->        8  entry 0: cert_data length 516, CN www.example.net, EC key prime256v1
# ->      529  entry 1: cert_data length 495, CN Example Issuing CA 1, EC key prime256v1
# -> rsa:
# ->    offset   640  server Certificate            2857 bytes
# ->    offset  3497  server CertificateVerify       520 bytes
# -> == server flight, ServerHello .. Finished: 3 TCP segments, 3656 bytes
# ->     29.4 ms after the ClientHello: 3 segments, 3656 bytes: 1448 1448 760
# ->        8  entry 0: cert_data length 1428, CN www.example.net, RSA key 4096 bits
# ->     1441  entry 1: cert_data length 1411, CN Example RSA Issuing CA 1, RSA key 4096 bits
# -> big:
# ->    offset   640  server Certificate           16748 bytes
# ->    offset 17388  server CertificateVerify       520 bytes
# -> == server flight, ServerHello .. Finished: 13 TCP segments, 17569 bytes
# ->     20.8 ms after the ClientHello: 10 segments, 14232 bytes: 1448 1448 1200 1448 1448 1448 1448 1448 1448 1448
# ->     40.9 ms after the ClientHello: 3 segments, 3337 bytes: 1448 1448 441
# ->        8  entry 0: cert_data length 1428, CN www.example.net, RSA key 4096 bits
# ->     1441  entry 1: cert_data length 1411, CN Example RSA Issuing CA 1, RSA key 4096 bits
# ->     2857  entry 2: cert_data length 1384, CN Example Old CA 1, RSA key 4096 bits
# ->     4246  entry 3: cert_data length 1384, CN Example Old CA 2, RSA key 4096 bits
# ->     5635  entry 4: cert_data length 1384, CN Example Old CA 3, RSA key 4096 bits
# ->     7024  entry 5: cert_data length 1384, CN Example Old CA 4, RSA key 4096 bits
# ->     8413  entry 6: cert_data length 1384, CN Example Old CA 5, RSA key 4096 bits
# ->     9802  entry 7: cert_data length 1384, CN Example Old CA 6, RSA key 4096 bits
# ->    11191  entry 8: cert_data length 1384, CN Example Old CA 7, RSA key 4096 bits
# ->    12580  entry 9: cert_data length 1384, CN Example Old CA 8, RSA key 4096 bits
# ->    13969  entry 10: cert_data length 1384, CN Example Old CA 9, RSA key 4096 bits
# ->    15358  entry 11: cert_data length 1385, CN Example Old CA 10, RSA key 4096 bits
for run in 1 2 3 4 5; do ./auth cert ecdsa$run.pcap ecdsa$run.keys | grep '^== server flight'; done
# -> == server flight, ServerHello .. Finished: 1 TCP segments, 1387 bytes
# -> == server flight, ServerHello .. Finished: 1 TCP segments, 1387 bytes
# -> == server flight, ServerHello .. Finished: 1 TCP segments, 1387 bytes
# -> == server flight, ServerHello .. Finished: 1 TCP segments, 1388 bytes
# -> == server flight, ServerHello .. Finished: 1 TCP segments, 1387 bytes
```

</details>

<div align="center">

| Chuỗi | Certificate | CertificateVerify | Flight của server | Chữ ký trong server (ms) | Segment đầu tới laptop (ms) | Segment cuối tới laptop (ms) |
|:---|---:|---:|:---|---:|---:|---:|
| ECDSA P-256, 2 chứng chỉ | 1029 byte | 79 byte | 1 segment, 1387 byte | 0.07 (0.06-0.08) | 20.7 (20.6-20.8) | 20.7 (20.6-20.8) |
| RSA-4096, 2 chứng chỉ | 2857 byte | 520 byte | 3 segment, 3656 byte | 8.51 (8.34-9.29) | 29.4 (29.0-30.0) | 29.4 (29.0-30.0) |
| RSA-4096, 12 chứng chỉ | 16748 byte | 520 byte | 10 rồi 3 segment, 17569 byte | 8.31 (3.55-9.01) | 20.6 (20.5-20.8) | 40.6 (40.6-40.9) |

</div>

Độ dài lấy từ lần tải đầu của mỗi chuỗi. Giữa năm lần tải, flight ECDSA dài 1387 tới 1388 byte, vì chữ ký ECDSA trong CertificateVerify dài khác nhau giữa các lần ký (mục 3.1). Chứng chỉ thì giữ nguyên trong một lần chạy lab, và flight RSA không đổi vì chữ ký RSA-4096 luôn dài 512 byte. Ba cột thời gian là trung vị của 5 lần tải, kèm khoảng min-max. Hai cột segment tính bằng ms sau lúc ClientHello rời laptop, còn cột chữ ký là thời gian của riêng phép ký trong server. Trong lúc đo, load average 1 phút là 4.18 trước và 4.08 sau lab.

- **Chứng chỉ RSA-4096 nặng gần gấp ba chứng chỉ ECDSA P-256.** Leaf RSA dài 1428 byte so với 516 byte, vì khóa công khai của leaf và chữ ký của CA trên leaf đều dài 512 byte. CertificateVerify còn chênh hơn: $520 = 4 + 2 + 2 + 512$ byte so với 79 byte.
- **Certificate 16748 byte phải chia làm hai record.** Một record chở tối đa $2^{14} = 16384$ byte dữ liệu ([record.md](../../record/record.md) mục 2), nên Certificate đi trong hai record: 16384 byte rồi 364 byte. Bảng dưới là bảy record của flight đó.
- **Certificate 16748 byte tốn thêm một RTT.** Mười segment đầu tới laptop lúc 20.6 ms và chỉ chở 14232 byte, vì segment thứ ba dài 1200 byte (lý do ngay dưới). Ba segment còn lại phải chờ ACK của laptop. Chúng tới lúc 40.6 ms, đúng một RTT (20 ms) sau đợt đầu.

<div align="center">

| Record | Nội dung | Byte của nội dung | Byte của record |
|:---|:---|---:|---:|
| Bản rõ | ServerHello | 122 | 127 |
| Bản rõ | change_cipher_spec, byte `01` | 1 | 6 |
| Mã hóa | EncryptedExtensions | 6 | 28 |
| Mã hóa | 16384 byte đầu của Certificate | 16384 | 16406 |
| Mã hóa | 364 byte còn lại của Certificate | 364 | 386 |
| Mã hóa | CertificateVerify | 520 | 542 |
| Mã hóa | Finished | 52 | 74 |
| Cả flight | | | 17569 |

</div>

Mười segment đầu đi trước khi server ký xong CertificateVerify, và segment thứ ba chỉ dài 1200 byte, vì cùng một nguyên nhân. Lúc handshake bắt đầu, OpenSSL đặt một BIO đệm trước socket ([`ssl_init_wbio_buffer`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c#L4220-L4239), gọi ở [statem.c dòng 420](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c#L420)). BIO là lớp vào ra của OpenSSL, và bộ đệm này dài 4096 byte ([bf_buff.c dòng 23](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bio/bf_buff.c#L23)). Khi dữ liệu mới không vừa chỗ trống, hàm [`buffer_write`](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bio/bf_buff.c#L158-L232) làm đầy bộ đệm và đẩy cả 4096 byte xuống socket trong một lần ghi. Phần còn lại, nếu từ 4096 byte trở lên, được ghi thẳng xuống socket. Dòng cuối output của lab trên là ba lần ghi đầu lên socket của server với chuỗi 12 chứng chỉ, trong một lần chạy dưới `strace`. Con số ms chỉ dùng để thấy thứ tự các lần ghi, vì `strace` làm chậm tiến trình:

<div align="center">

| Lần ghi | Byte | Thời điểm (ms sau lần ghi đầu) | Nội dung |
|---:|---:|---:|:---|
| 1 | 4096 | 0.0 | ServerHello, change_cipher_spec, EncryptedExtensions ($127 + 6 + 28 = 161$ byte), rồi 3935 byte đầu của record Certificate thứ nhất |
| 2 | 12471 | 0.2 | Phần còn lại của record đó: $16406 - 3935 = 12471$ byte |
| 3 | 1002 | 8.8 | Record Certificate thứ hai, CertificateVerify, Finished: $386 + 542 + 74 = 1002$ byte |

</div>

- **Lần ghi 4096 byte thành ba segment** $1448 + 1448 + 1200$. TCP gửi ngay segment 1200 byte dù nó nhỏ hơn MSS. `s_server` nhận kết nối bằng `BIO_accept_ex` không kèm cờ `BIO_SOCK_NODELAY`, nên Nagle vẫn bật ([s_socket.c dòng 376](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/lib/s_socket.c#L376)). Nhưng Linux chỉ giữ một segment nhỏ khi còn segment nhỏ khác chưa được ACK ([nagle.md](../../../../transport/tcp/nagle/nagle.md) mục 2), và hai segment trước nó đều đủ 1448 byte.
- **Lần ghi thứ hai thành các segment đủ 1448 byte.** Bảy segment của nó cùng ba segment của lần ghi đầu là mười segment của đợt đầu: $4096 + 7 \times 1448 = 14232$ byte.
- **Lần ghi thứ ba đến sau chữ ký RSA.** Nó nối vào $12471 - 7 \times 1448 = 2335$ byte còn chờ trong socket, thành $2335 + 1002 = 3337$ byte của đợt sau: $1448 + 1448 + 441$.
- **Với hai chuỗi kia, cả flight ngắn hơn 4096 byte**, nên nó nằm trong bộ đệm cho tới khi server ký xong CertificateVerify, rồi đi trong một lần ghi.
- **Ở chuỗi 12 chứng chỉ, chữ ký nằm gọn trong lúc chờ ACK.** Mười segment đầu rời server trước khi server ký xong CertificateVerify, nên đợt đầu tới laptop lúc 20.6 ms như với ECDSA. Đợt sau phải chờ ACK của đợt đầu, tức một RTT 20 ms. Phép ký tốn 8.31 ms, ngắn hơn RTT đó.

Khi flight đầu của server vượt 10 segment, nên chỉ gửi leaf và các CA trung gian cần thiết, dùng khóa ECDSA, hay nén Certificate (mục 2.5). Với MSS 1448 byte, 10 segment chở tối đa 14480 byte, và chỉ 14232 byte với `s_server` của lab, vì bộ đệm BIO 4096 byte. Root và chứng chỉ thừa chỉ làm flight dài thêm.

Ở hai chuỗi chỉ có hai chứng chỉ, flight nằm gọn trong 10 segment, nên phần chênh thời gian đến từ chữ ký. Theo hai trung vị, flight RSA tới laptop chậm hơn flight ECDSA $29.4 - 20.7 = 8.7$ ms. Chữ ký RSA-4096 trong server tốn 8.51 ms, chữ ký ECDSA P-256 tốn 0.07 ms. Bảng dưới so từng lần tải RSA với 20.7 ms, trung vị của flight ECDSA, cộng thời gian ký của chính lần tải đó:

<div align="center">

| Lần tải | Chữ ký (ms) | 20.7 + chữ ký (ms) | Segment tới laptop (ms) | Lệch (ms) |
|:---|---:|---:|---:|---:|
| `rsa1` | 8.70 | 29.40 | 29.4 | 0.00 |
| `rsa2` | 9.29 | 29.99 | 30.0 | +0.01 |
| `rsa3` | 8.51 | 29.21 | 29.4 | +0.19 |
| `rsa4` | 8.48 | 29.18 | 29.3 | +0.12 |
| `rsa5` | 8.34 | 29.04 | 29.0 | -0.04 |

</div>

Độ lệch không quá 0.2 ms, nên chữ ký giải thích gần hết phần chênh của flight RSA. 8.51 ms gấp khoảng 2.6 lần thời gian một chữ ký RSA-4096 khi ký liên tục, 3.26 ms theo `openssl speed` ở [handshake.md](../../handshake/handshake.md) mục 6. Server của lab ký một lần cho mỗi kết nối, ngay sau lúc rảnh, và với khóa vừa nạp. Nhân CPU (core) khi đó chạy ở xung nhịp thấp hơn, và chữ ký đầu với khóa còn phải dựng blinding. Mục 6 của note đó đo hai hiệu ứng này.

### 2.5. Nén chứng chỉ

[RFC 8879](https://www.rfc-editor.org/rfc/rfc8879#section-4) cho bên gửi thay Certificate bằng thông điệp CompressedCertificate (loại 25), nén bằng zlib, brotli hay zstd, khi bên nhận đã liệt kê thuật toán đó trong extension `compress_certificate` (loại 27, [RFC 8879 mục 3](https://www.rfc-editor.org/rfc/rfc8879#section-3)). OpenSSL hỗ trợ từ bản 3.2 ([CHANGES.md của 3.2.0, dòng 249-250](https://github.com/openssl/openssl/blob/openssl-3.2.0/CHANGES.md?plain=1#L249-L250)), còn bản 3.0.2 của lab thì chưa, nên note không đo phần này.

## 3. CertificateVerify

CertificateVerify chứng minh bên gửi giữ khóa riêng ứng với leaf vừa gửi. Nó đứng ngay sau Certificate và ngay trước Finished. Bên nhận kiểm chữ ký bằng khóa công khai của leaf, và phải gửi alert `decrypt_error` nếu chữ ký sai ([RFC 8446 mục 4.4.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.3)).

### 3.1. Cấu trúc trên dây

$$
\texttt{CertificateVerify} = \texttt{algorithm}\ (2\ \text{bytes}) \ \| \ \texttt{signature}\langle 0..2^{16}-1 \rangle
$$

Bảng dưới lấy giá trị từ output ở mục 3.3:

<div align="center">

| Offset | Độ dài | Trường | Giá trị trong lab | Bên nhận kiểm |
|---:|---:|:---|:---|:---|
| 0 | 1 | `msg_type` | 15 | Ngay sau Certificate |
| 1 | 3 | `length` | 75 | Khớp với số byte của thân thông điệp |
| 4 | 2 | `algorithm` | `0x0403` ecdsa_secp256r1_sha256 | Hợp với khóa của leaf, sai là `illegal_parameter`. Nằm trong `signature_algorithms` mà bên nhận đã gửi, sai là `handshake_failure` (quy tắc ở đoạn dưới, lab ở mục 4.5) |
| 6 | 2 | độ dài `signature` | 71 | Không vượt phần còn lại, sai là `decode_error` ([statem_lib.c dòng 473-481](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L473-L481), lab ở mục 4.5) |
| 8 | 71 | `signature` | DER SEQUENCE của r và s | Kiểm bằng khóa công khai của leaf, sai là `decrypt_error` |
| 8 | 2 | header SEQUENCE | `30 45`: 69 byte | Phần của bước parse DER |
| 10 | 2 | header INTEGER r | `02 20`: 32 byte | |
| 44 | 2 | header INTEGER s | `02 21`: 33 byte, byte đầu `00` | |

</div>

OpenSSL kiểm `algorithm` trong [`tls12_check_peer_sigalg`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1458-L1549), theo thứ tự sau:

1. Trong TLS 1.3, khóa RSA của leaf được coi như khóa RSA-PSS ([dòng 1472-1481](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1472-L1481)).
2. Scheme không biết, scheme dùng SHA-1 hay SHA-224, hay scheme khác loại khóa của leaf cho alert `illegal_parameter` với lý do `wrong signature type` ([dòng 1482-1498](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1482-L1498)). Theo bước 1, `rsa_pkcs1_sha256` với khóa RSA cũng rơi vào đây, dù client có liệt kê nó.
3. Với khóa EC, đường cong sai cho `illegal_parameter` với lý do `wrong curve` ([dòng 1511-1516](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1511-L1516)).
4. Scheme ngoài danh sách đã gửi cho `handshake_failure`, cũng với lý do `wrong signature type` ([dòng 1540-1549](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1540-L1549)).

Lab ở mục 4.5 có ca lỗi cho cả bốn bước với client thật: leaf RSA hay P-384 mà chữ ký vẫn là `ecdsa_secp256r1_sha256`, `algorithm` đổi thành `rsa_pkcs1_sha256`, và `algorithm` đổi thành một scheme client chưa gửi. Chữ ký sai thì [`tls_process_cert_verify`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L529-L538) gửi `decrypt_error`, cũng có lab ở mục 4.5.

Chữ ký ECDSA P-256 dài 70 tới 72 byte trong khoảng 511/512 số lần ký, và 71 byte ở lab này. Chữ ký là cấu trúc DER chứa hai số nguyên r và s ([RFC 8446 mục 4.2.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.3)). Ba hàng cuối của bảng trên là header của SEQUENCE và hai INTEGER, mỗi header 2 byte: tag rồi độ dài. Chữ ký trong lab vì vậy dài $2 + (2 + 32) + (2 + 33) = 71$ byte. DER thêm byte `00` trước số có bit cao nhất bằng 1, để nó không bị đọc thành số âm, nên s ở đây dài 33 byte và bắt đầu bằng `00`. Với P-256, mỗi số r hay s dài 33 byte khi bit cao nhất của nó bằng 1, xác suất 1/2. Mỗi số ngắn hơn 32 byte khi 9 bit cao nhất của nó đều bằng 0, xác suất 1/512. DER chỉ bỏ được byte đầu bằng 0 khi bit kế tiếp cũng bằng 0, vì nếu không DER lại phải thêm byte `00`. Chữ ký ngắn hơn 70 byte khi một số ngắn hơn 32 byte mà số kia không dài 33 byte, xác suất khoảng $2 \times \frac{1}{512} \times \frac{1}{2} = \frac{1}{512}$. CertificateVerify dài thêm 8 byte: header handshake 4 byte, 2 byte `algorithm`, 2 byte độ dài. Các capture của note có CertificateVerify 79 byte (mục 3.3) và 80 byte (mục 6.1).

### 3.2. Nội dung được ký

Bên gửi không ký thẳng bản băm transcript. Nó ký $64 + 33 + 1 + \text{Hash.length}$ byte ghép từ bốn phần, tức 146 byte với SHA-384 của lab ([RFC 8446 mục 4.4.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.3)):

$$
\text{content} = \underbrace{\texttt{0x20} \times 64}_{\text{64 bytes}} \ \| \ \underbrace{\text{context string}}_{\text{33 bytes}} \ \| \ \texttt{0x00} \ \| \ \text{TranscriptHash}(\text{ClientHello} \ldots \text{Certificate})
$$

Hình dưới là các phần đó trong capture của mục 2.1:

<p align="center">
  <img src="images/cv_signed.svg" alt="Ba tầng. Trên cùng là transcript 1668 byte gồm ClientHello 512, ServerHello 122, EncryptedExtensions 6 và Certificate 1028 byte; mũi tên SHA-384, hàm băm của TLS_AES_256_GCM_SHA384. Giữa là nội dung được ký 146 byte: offset 0 là 64 byte 0x20; offset 64 là context string TLS 1.3, server CertificateVerify, 33 byte; offset 97 là một byte 00; offset 98 là Transcript-Hash 48 byte bắt đầu 62 3b 03 f9 và kết thúc 8c d8. Mũi tên ECDSA P-256 với SHA-256 bằng khóa riêng của www.example.net. Dưới cùng là thông điệp CertificateVerify 79 byte: 0f msg_type 15, 00 00 4b length 75, 04 03 ecdsa_secp256r1_sha256, 00 47 độ dài 71, rồi chữ ký DER SEQUENCE của INTEGER r 32 byte và INTEGER s 33 byte; DER thêm byte 00 trước số có bit cao nhất là 1. Ghi chú: 64 byte 0x20 thế chỗ 64 byte random mà chữ ký ServerKeyExchange của TLS 1.2 bắt đầu; context string tách chữ ký server khỏi chữ ký client và giúp chống tấn công xuyên giao thức">
</p>

- **64 byte `0x20` chặn việc dùng chữ ký ServerKeyExchange của TLS 1.2 làm CertificateVerify.** Trong TLS 1.2, server ký ServerKeyExchange trên random của client, random của server, rồi tham số ECDHE ([message.md](../message.md) mục 8). Kẻ đóng vai client chọn được random của mình, nên xin được chữ ký của server trên một nội dung có 32 byte đầu tùy ý. Muốn dùng chữ ký đó làm CertificateVerify của TLS 1.3, cả 64 byte đầu phải là `0x20`. 32 byte sau là random của server, mà kẻ đóng vai client không chọn được ([RFC 8446 mục 4.4.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.3)). Coi cả 32 byte đó là ngẫu nhiên thì xác suất chúng đều là `0x20` chỉ là $2^{-256}$. Server có TLS 1.3 mà chọn TLS 1.2 còn đặt 8 byte cuối của random thành `44 4f 57 4e 47 52 44 01` ([RFC 8446 mục 4.1.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.3)), nên với server đó xác suất bằng 0.
- **Context string tách các loại chữ ký.** Hai chuỗi `TLS 1.3, server CertificateVerify` và `TLS 1.3, client CertificateVerify` khác nhau ở 6 byte, offset 73 tới 78 của nội dung được ký. Chữ ký của server vì vậy không dùng làm chữ ký của client được. Hai chuỗi cùng dài 33 byte, nên bố cục 146 byte giống nhau. Context string còn giúp chống tấn công xuyên giao thức (cross-protocol attack) khi cùng khóa được dùng ở giao thức khác ([RFC 8446 mục 4.4.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.3)).
- **Byte `0x00` phân cách context string với bản băm.**
- **Có hai hàm băm khác nhau.** Transcript băm bằng hàm của cipher suite, ở đây SHA-384, ra 48 byte. Rồi scheme `ecdsa_secp256r1_sha256` băm lại cả 146 byte bằng SHA-256 trước khi ký. Với `ed25519` (`0x0807`) không có bước băm thứ hai: EdDSA ký thẳng 146 byte, vì TLS 1.3 dùng bản PureEdDSA ([RFC 8446 mục 4.2.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.3)). Chương trình ở mục 2.1 vì vậy gọi `EVP_DigestVerify` với hàm băm NULL cho scheme này.

OpenSSL dựng đúng nội dung được ký này trong [`get_cert_verify_tbs_data`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L209-L257). `TLS13_TBS_PREAMBLE_SIZE` là $64 + 33 + 1 = 98$ byte đứng trước bản băm.

### 3.3. Kiểm chữ ký từ capture

Chế độ `cv` của chương trình ở mục 2.1 tính lại từng bước cho mỗi CertificateVerify trong capture. Nó băm transcript tới hết Certificate, dựng nội dung được ký, lấy khóa công khai từ entry 0 của Certificate cùng bên gửi, rồi kiểm chữ ký bằng `EVP_DigestVerify`:

<details>
<summary>Output</summary>

```bash
./auth cv www.pcap www.keys
# -> == server CertificateVerify, 79 bytes; offset, field
# ->        0  msg_type 15, length 75
# ->        4  algorithm 0x0403 ecdsa_secp256r1_sha256
# ->        6  signature length 71
# ->        8    30 45: SEQUENCE, 69 bytes
# ->       10    02 20: INTEGER r, 32 bytes
# ->       44    02 21: INTEGER s, 33 bytes, first byte 00
# ->    transcript: client ClientHello .. server Certificate, 4 messages, 1668 bytes
# ->    Transcript-Hash (SHA384): 623b03f92956767541340e1ebf4dc00d...
# ->    signed content, 146 bytes: 64 x 0x20, "TLS 1.3, server CertificateVerify" (33), 0x00, Transcript-Hash (48)
# ->      0000  20 20 20 20 20 20 20 20 20 20 20 20 20 20 20 20  |                |
# ->      0010  20 20 20 20 20 20 20 20 20 20 20 20 20 20 20 20  |                |
# ->      0020  20 20 20 20 20 20 20 20 20 20 20 20 20 20 20 20  |                |
# ->      0030  20 20 20 20 20 20 20 20 20 20 20 20 20 20 20 20  |                |
# ->      0040  54 4c 53 20 31 2e 33 2c 20 73 65 72 76 65 72 20  |TLS 1.3, server |
# ->      0050  43 65 72 74 69 66 69 63 61 74 65 56 65 72 69 66  |CertificateVerif|
# ->      0060  79 00 62 3b 03 f9 29 56 76 75 41 34 0e 1e bf 4d  |y.b;..)VvuA4...M|
# ->      0070  c0 0d 12 73 e6 8f ba 4f 94 48 24 97 ed 00 c9 56  |...s...O.H$....V|
# ->      0080  4a f6 82 31 83 99 a5 38 45 1a cd fc d9 2a f3 60  |J..1...8E....*.`|
# ->      0090  8c d8                                            |..|
# ->    public key: leaf of the server Certificate, CN www.example.net, EC key prime256v1
# ->    SHA256 of the signed content: 9aec35f85dec0881434cb8acf843c442749f22ddc8cc016fc8ef2934c7066a78
# ->    EVP_DigestVerify: signature OK
```

</details>

- **Transcript dài 1668 byte và gồm 4 thông điệp**, đúng offset mà CertificateVerify bắt đầu trong output ở mục 2.1.
- **Bản dump cho thấy đủ bốn phần.** Từ `0000` tới `003f` là 64 byte `20`. Từ `0040` là chuỗi `TLS 1.3, server CertificateVerify`, byte `00` ở `0061`, rồi 48 byte bản băm từ `0062`, bắt đầu bằng `62 3b 03 f9`.
- **ECDSA ký trên SHA-256 của 146 byte đó**, giá trị `9aec35f8...`, bằng khóa riêng của www.example.net. Khóa công khai trong leaf kiểm được chữ ký.

Lần chạy dưới đảo byte 6 của bản transcript mà chương trình đem băm. Byte 6 của ClientHello là byte đầu của random: header handshake 4 byte, rồi 2 byte `legacy_version`, rồi random. Lab ở mục 5.1 đảo đúng byte này trên đường, ở byte 11 của record đầu của client, vì record có thêm 5 byte header record.

<details>
<summary>Output</summary>

```bash
./auth cv www.pcap www.keys flip 6 | grep -v '^     [0-9a-f]\{4\} '
# -> == server CertificateVerify, 79 bytes; offset, field
# ->        0  msg_type 15, length 75
# ->        4  algorithm 0x0403 ecdsa_secp256r1_sha256
# ->        6  signature length 71
# ->        8    30 45: SEQUENCE, 69 bytes
# ->       10    02 20: INTEGER r, 32 bytes
# ->       44    02 21: INTEGER s, 33 bytes, first byte 00
# ->    transcript: client ClientHello .. server Certificate, 4 messages, 1668 bytes, one byte flipped
# ->    Transcript-Hash (SHA384): 9ad1b1603028c838433b1b133909de72...
# ->    signed content, 146 bytes: 64 x 0x20, "TLS 1.3, server CertificateVerify" (33), 0x00, Transcript-Hash (48)
# ->    public key: leaf of the server Certificate, CN www.example.net, EC key prime256v1
# ->    SHA256 of the signed content: 02a438ca8ef16583baeea23d311231ca5856cea2ab79017dc6053cbcbebe5210
# ->    EVP_DigestVerify: signature does NOT verify
```

</details>

Bản băm transcript đổi hoàn toàn, từ `623b03f9...` sang `9ad1b160...`, và chữ ký không còn kiểm được. Client gặp một CertificateVerify sai sẽ gửi `decrypt_error`, như lab ở mục 4.5. Mục 5 cho thấy khi kẻ ở giữa sửa byte trên đường mà không có khóa, client dừng ở một bước kiểm sớm hơn, như tag AEAD, trước khi tới bước kiểm chữ ký này.

Với chuỗi RSA-4096 của mục 2.4, server ký bằng RSA-PSS:

<details>
<summary>Output</summary>

```bash
./auth cv rsa1.pcap rsa1.keys | grep -v '^     [0-9a-f]\{4\} '
# -> == server CertificateVerify, 520 bytes; offset, field
# ->        0  msg_type 15, length 516
# ->        4  algorithm 0x0804 rsa_pss_rsae_sha256
# ->        6  signature length 512
# ->    transcript: client ClientHello .. server Certificate, 4 messages, 3497 bytes
# ->    Transcript-Hash (SHA384): e00897c2b3c2ddf8414dc04cd90965c7...
# ->    signed content, 146 bytes: 64 x 0x20, "TLS 1.3, server CertificateVerify" (33), 0x00, Transcript-Hash (48)
# ->    public key: leaf of the server Certificate, CN www.example.net, RSA key 4096 bits
# ->    SHA256 of the signed content: 99047c4cf03b7745ef9a4088bf2ad07012c911d2f9c738207c35293fb4eed344
# ->    EVP_DigestVerify: signature OK
```

</details>

Chữ ký dài 512 byte, bằng độ dài modulus 4096 bit. `rsa_pss_rsae_sha256` là RSASSA-PSS với SHA-256, MGF1 cũng dùng SHA-256, và salt dài đúng 32 byte ([RFC 8446 mục 4.2.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.3)). Chương trình đặt `RSA_PKCS1_PSS_PADDING` và `RSA_PSS_SALTLEN_DIGEST`, đúng như OpenSSL làm khi kiểm ([statem_lib.c dòng 513-520](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L513-L520)). Salt của PSS được sinh ngẫu nhiên mỗi lần ký ([RFC 8017 mục 9.1.1](https://www.rfc-editor.org/rfc/rfc8017#section-9.1.1), bước 4), nên hai lần ký cùng một nội dung ra hai chữ ký khác nhau.

### 3.4. Chọn SignatureScheme

Client liệt kê các SignatureScheme nó kiểm được trong extension `signature_algorithms`, theo thứ tự ưu tiên ([client-hello.md](../client-hello/client-hello.md) mục 4.4). Server chọn scheme và chứng chỉ trong cùng một bước: scheme đầu tiên trong danh sách chung mà server ký được bằng một chứng chỉ nó đang giữ quyết định cả chữ ký lẫn chứng chỉ được gửi. Với khóa RSA, chỉ scheme RSA-PSS được dùng.

Server giữ chứng chỉ nào thì phụ thuộc vào cách OpenSSL cất chứng chỉ. OpenSSL giữ chứng chỉ của server trong một mảng, mỗi loại khóa một phần tử: `pkeys[SSL_PKEY_ECC]` cho khóa EC, `pkeys[SSL_PKEY_RSA]` cho khóa RSA, `pkeys[SSL_PKEY_RSA_PSS_SIGN]` cho khóa RSA-PSS ([ssl_local.h dòng 399-402](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_local.h#L399-L402), [dòng 2018](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_local.h#L2018)). Mỗi phần tử là một ô chứng chỉ (certificate slot), kiểu `CERT_PKEY`, gồm chứng chỉ, khóa riêng và chuỗi ([dòng 1941-1945](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_local.h#L1941-L1945)). Nạp một chứng chỉ thì OpenSSL đặt nó vào ô của loại khóa của nó, thay chứng chỉ đang ở ô đó nếu có ([ssl_rsa.c dòng 227-272](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_rsa.c#L227-L272), [SSL_CTX_use_certificate(3)](https://www.openssl.org/docs/man3.0/man3/SSL_CTX_use_certificate.html)). Một server OpenSSL vì vậy giữ tối đa một chứng chỉ cho mỗi loại khóa.

Trước các bước dưới, callback SNI của server có thể đổi sang một `SSL_CTX` khác, tức một bộ ô khác ([client-hello.md](../client-hello/client-hello.md) mục 4.1). Server chọn một scheme và một chứng chỉ theo quy tắc sau, lấy từ [RFC 8446 mục 4.2.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.3), [mục 4.4.2.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.2.2) và [mục 4.4.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.3), và từ [`find_sig_alg`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L3150-L3194) của OpenSSL:

1. Đi lần lượt danh sách chung của hai bên. Mặc định danh sách theo thứ tự của client. Server đặt `SSL_OP_CIPHER_SERVER_PREFERENCE` thì theo thứ tự của server ([t1_lib.c dòng 2220-2231](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L2220-L2231)).
2. Bỏ scheme dùng SHA-1, SHA-224, DSA hay RSA PKCS#1 v1.5 ([dòng 3161-3166](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L3161-L3166)). Với khóa RSA, TLS 1.3 chỉ ký CertificateVerify bằng RSA-PSS, dù client có liệt kê `rsa_pkcs1_*`.
3. Mỗi scheme cần chứng chỉ ở một ô. Mọi scheme ECDSA dùng ô EC. `rsa_pss_rsae_*` dùng ô RSA, cho khóa có OID rsaEncryption. `rsa_pss_pss_*` dùng ô RSA-PSS, cho khóa có OID RSASSA-PSS ([dòng 1024-1026](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1024-L1026), [1045-1047](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1045-L1047), [1054-1056](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1054-L1056)). Scheme chỉ dùng được khi ô của nó có chứng chỉ ([dòng 3114-3124](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L3114-L3124)). Client gửi `signature_algorithms_cert` thì chữ ký của CA trên leaf còn phải dùng một thuật toán trong danh sách này ([dòng 3076-3098](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L3076-L3098)). Client OpenSSL 3.0.2 không gửi extension này ([extensions.c dòng 286](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L286)), nên lab dùng relay để thêm nó. Với ECDSA, đường cong của khóa còn phải đúng đường cong của scheme: khóa P-256 chỉ ký được `ecdsa_secp256r1_sha256` ([dòng 3177-3181](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L3177-L3181)). Với RSA-PSS, khóa phải dài ít nhất $2 \times \text{Hash.length} + 2$ byte ([dòng 1232-1249](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1232-L1249), gọi ở [dòng 3182-3185](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L3182-L3185)). Khóa 1024 bit, tức 128 byte, vì vậy không ký được `rsa_pss_rsae_sha512`, vì scheme này cần $2 \times 64 + 2 = 130$ byte.
4. Scheme đầu tiên còn lại quyết định cả chữ ký lẫn chứng chỉ được gửi. Không còn scheme nào thì server gửi `handshake_failure` ([dòng 3216-3221](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L3216-L3221)). Ở đây OpenSSL chặt hơn [RFC 8446 mục 4.4.2.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.2.2): khi không có chuỗi khớp `signature_algorithms_cert`, RFC cho server gửi một chuỗi bất kỳ (SHOULD), còn OpenSSL bỏ scheme đó.

Lab dưới đây cho web server giữ hai chứng chỉ cho www.example.net. Chứng chỉ ECDSA P-256 đi qua `s_server -cert`, chứng chỉ thứ hai qua `-dcert`, lần đầu cho khóa RSA-2048, lần sau cho khóa ECDSA P-384. Laptop kết nối bằng `s_client`, mỗi lần một danh sách `-sigalgs` khác. Server có chứng chỉ RSA-2048 còn chạy thêm hai lần với danh sách của chính nó, `-sigalgs rsa_pss_rsae_sha256:ecdsa_secp256r1_sha256`. Lần đầu không có, lần sau có `-serverpref`, tùy chọn bật `SSL_OP_CIPHER_SERVER_PREFERENCE` ([ssl_conf.c dòng 692](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_conf.c#L692), [dòng 771](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_conf.c#L771)). Tiếp theo là một server có leaf mà keyUsage chỉ có `keyAgreement`, với TLS 1.3 rồi TLS 1.2. Cuối cùng, relay `mitm` của [server-hello.md](../server-hello/server-hello.md) mục 5.3 chạy trên router. Relay đổi extension `ec_point_formats` 8 byte trong ClientHello của curl thành `signature_algorithms_cert` có đúng một scheme: `0804` (`rsa_pss_rsae_sha256`), rồi `0403` (`ecdsa_secp256r1_sha256`). Leaf ECDSA của server được CA ký bằng ECDSA với SHA-256. Lab chạy `s_server` không có `-quiet` để server ghi lỗi của nó vào log.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The web server holds two
# certificates for www.example.net under Example Issuing CA 1: the ECDSA P-256
# one of tlsnet.sh (s_server -cert) and a second one (s_server -dcert), first
# for an RSA-2048 key, then for an ECDSA P-384 key. The laptop connects with
# s_client, each time with another signature_algorithms list, and prints the
# key of the certificate it got and how CertificateVerify was signed, or the
# error and the alert it received. Then: the RSA-2048 server again with its
# own list (-sigalgs), RSA-PSS first, without and with -serverpref; a server
# whose leaf has keyUsage keyAgreement only, with TLS 1.3 and TLS 1.2; the
# ECDSA server behind the relay mitm on the router, which turns the
# ec_point_formats extension of curl's ClientHello into a
# signature_algorithms_cert extension with one scheme, 0804 then 0403.
# After each server, the errors it logged. Needs no root:
#   unshare --user --map-root-user --net --mount bash sigalgs.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 -out /run/tls/www_rsa.key 2> /dev/null
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-384 -out /run/tls/www_p384.key
key www_ka
for k in www_rsa www_p384; do
    sign $k issuing "/CN=www.example.net" 90 \
        'basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:www.example.net\n'
done
sign www_ka issuing "/CN=www.example.net" 90 \
    'basicConstraints=critical,CA:FALSE\nkeyUsage=critical,keyAgreement\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:www.example.net\n'
cert() { echo "-cert /run/tls/$1.pem -key /run/tls/$1.key -cert_chain /run/tls/issuing.pem"; }
dcert() { echo "-dcert /run/tls/$1.pem -dkey /run/tls/$1.key -dcert_chain /run/tls/issuing.pem"; }
serve() {                                     # serve LABEL S_SERVER_OPTIONS: s_server, its output in server.log
    echo "== $1"
    (cd /run/tls/htdocs && exec ip netns exec web openssl s_server -accept 443 -WWW "${@:2}") > /run/tls/server.log 2>&1 &
    server=$!
    until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
}
stop() {                                      # stop the server, then print the errors it logged
    tls_stop
    sed -n 's/^.*:error:[0-9A-F]*:SSL routines:\([^:]*\):\([^:]*\):\([^:]*\):\([0-9]*\).*/   server: \1: \2 (\3 line \4)/p' \
        /run/tls/server.log | uniq
}
try() {                                       # try [SIGALGS [S_CLIENT_OPTIONS]]: what s_client got
    printf '   %-44s ' "${1:-(default list)}${2:+ ${*:2}}"
    ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile /run/tls/root.pem ${1:+-sigalgs $1} "${@:2}" < /dev/null 2>&1 |
        sed -n -e '/^ 0 s:/,/^ 1 s:/s/^ *a:PKEY: \([^;]*\);.*/leaf key \1,/p' -e 's/^Peer signing digest: \(.*\)/\1/p' \
            -e 's/^Peer signature type: \(.*\)/\1/p' \
            -e 's/^.*:SSL routines:[^:]*:\([^:]*\):.*SSL alert number \([0-9]*\)$/error: \1, alert \2/p' |
        paste -s -d ' '
}
serve "-cert P-256, -dcert RSA-2048" $(cert www) $(dcert www_rsa)
try
try ecdsa_secp256r1_sha256:rsa_pss_rsae_sha256
try rsa_pss_rsae_sha256:ecdsa_secp256r1_sha256
try rsa_pkcs1_sha256
try ecdsa_secp384r1_sha384
try rsa_pss_pss_sha256
stop
serve "-cert P-256, -dcert P-384" $(cert www) $(dcert www_p384)
try
try ecdsa_secp256r1_sha256
stop
serve "-cert P-256, -dcert RSA-2048, -sigalgs RSA-PSS first" $(cert www) $(dcert www_rsa) \
    -sigalgs rsa_pss_rsae_sha256:ecdsa_secp256r1_sha256
try
stop
serve "-cert P-256, -dcert RSA-2048, -sigalgs RSA-PSS first, -serverpref" $(cert www) $(dcert www_rsa) \
    -sigalgs rsa_pss_rsae_sha256:ecdsa_secp256r1_sha256 -serverpref
try
stop
serve "-cert P-256 whose keyUsage is keyAgreement only" $(cert www_ka)
try '' -tls1_3
try '' -tls1_2
stop
ip netns exec router iptables -t nat -I PREROUTING -i eth0 -p tcp --dport 443 -j REDIRECT --to-ports 8443
for scheme in 0804 0403; do
    serve "-cert P-256, curl through the relay, signature_algorithms_cert $scheme" $(cert www)
    ip netns exec router ./mitm 198.51.100.10 replace 000b000403000102 003200040002$scheme > /run/tls/mitm.log & relay=$!
    until ip netns exec router ss -ltn | grep -q ':8443 '; do sleep 0.05; done
    https https://www.example.net/index.html -Sv -o /dev/null -w 'HTTP %{http_code}\n' 2>&1 |
        sed -n -e 's/^\* \(TLSv1.[23] ([A-Z]*), TLS alert, .*\) ([0-9]*):$/   curl: \1/p' \
            -e 's/^curl: (\([0-9]*\)) \(.*\)/   curl exit \1: \2/p' -e 's/^\(HTTP [0-9]*\)$/   curl: \1/p'
    kill $relay
    wait $relay 2> /dev/null || true
    sed 's/^/   relay: /' /run/tls/mitm.log
    stop
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra mitm.cpp -o mitm
unshare --user --map-root-user --net --mount bash sigalgs.sh
# -> == -cert P-256, -dcert RSA-2048
# ->    (default list)                               leaf key id-ecPublicKey, 256 (bit), SHA256 ECDSA
# ->    ecdsa_secp256r1_sha256:rsa_pss_rsae_sha256   leaf key id-ecPublicKey, 256 (bit), SHA256 ECDSA
# ->    rsa_pss_rsae_sha256:ecdsa_secp256r1_sha256   leaf key rsaEncryption, 2048 (bit), SHA256 RSA-PSS
# ->    rsa_pkcs1_sha256                             error: sslv3 alert handshake failure, alert 40
# ->    ecdsa_secp384r1_sha384                       error: sslv3 alert handshake failure, alert 40
# ->    rsa_pss_pss_sha256                           error: sslv3 alert handshake failure, alert 40
# ->    server: tls_choose_sigalg: no suitable signature algorithm (../ssl/t1_lib.c line 3220)
# -> == -cert P-256, -dcert P-384
# ->    (default list)                               leaf key id-ecPublicKey, 384 (bit), SHA384 ECDSA
# ->    ecdsa_secp256r1_sha256                       error: sslv3 alert handshake failure, alert 40
# ->    server: tls_choose_sigalg: no suitable signature algorithm (../ssl/t1_lib.c line 3220)
# -> == -cert P-256, -dcert RSA-2048, -sigalgs RSA-PSS first
# ->    (default list)                               leaf key id-ecPublicKey, 256 (bit), SHA256 ECDSA
# -> == -cert P-256, -dcert RSA-2048, -sigalgs RSA-PSS first, -serverpref
# ->    (default list)                               leaf key rsaEncryption, 2048 (bit), SHA256 RSA-PSS
# -> == -cert P-256 whose keyUsage is keyAgreement only
# ->    (default list) -tls1_3                       leaf key id-ecPublicKey, 256 (bit), SHA256 ECDSA
# ->    (default list) -tls1_2                       error: sslv3 alert handshake failure, alert 40
# ->    server: tls_post_process_client_hello: no shared cipher (../ssl/statem/statem_srvr.c line 2220)
# -> == -cert P-256, curl through the relay, signature_algorithms_cert 0804
# ->    curl: TLSv1.3 (IN), TLS alert, handshake failure
# ->    curl exit 35: error:0A000410:SSL routines::sslv3 alert handshake failure
# ->    curl: HTTP 000
# ->    relay: replace 8 bytes at offset 168 of the first record: 000b000403000102 -> 0032000400020804
# ->    server: tls_choose_sigalg: no suitable signature algorithm (../ssl/t1_lib.c line 3220)
# -> == -cert P-256, curl through the relay, signature_algorithms_cert 0403
# ->    curl: TLSv1.3 (OUT), TLS alert, bad record mac
# ->    curl exit 35: error:0A000119:SSL routines::decryption failed or bad record mac
# ->    curl: HTTP 000
# ->    relay: replace 8 bytes at offset 168 of the first record: 000b000403000102 -> 0032000400020403
```

</details>

<div align="center">

| Chứng chỉ của server | Danh sách của client | Server dùng chứng chỉ | CertificateVerify | Kết quả |
|:---|:---|:---|:---|:---|
| P-256 và RSA-2048 | Mặc định của OpenSSL | ECDSA P-256 | ECDSA, SHA-256 | OK |
| P-256 và RSA-2048 | `ecdsa_secp256r1_sha256:rsa_pss_rsae_sha256` | ECDSA P-256 | ECDSA, SHA-256 | OK |
| P-256 và RSA-2048 | `rsa_pss_rsae_sha256:ecdsa_secp256r1_sha256` | RSA-2048 | RSA-PSS, SHA-256 | OK |
| P-256 và RSA-2048 | `rsa_pkcs1_sha256` | | | `handshake_failure` (40) |
| P-256 và RSA-2048 | `ecdsa_secp384r1_sha384` | | | `handshake_failure` (40) |
| P-256 và RSA-2048 | `rsa_pss_pss_sha256` | | | `handshake_failure` (40) |
| P-256 rồi P-384 | Mặc định của OpenSSL | ECDSA P-384 | ECDSA, SHA-384 | OK |
| P-256 rồi P-384 | `ecdsa_secp256r1_sha256` | | | `handshake_failure` (40) |
| P-256 và RSA-2048, server `-sigalgs` RSA-PSS trước | Mặc định của OpenSSL | ECDSA P-256 | ECDSA, SHA-256 | OK |
| Như dòng trên, thêm `-serverpref` | Mặc định của OpenSSL | RSA-2048 | RSA-PSS, SHA-256 | OK |
| P-256, keyUsage chỉ có `keyAgreement` | Mặc định, TLS 1.3 | ECDSA P-256 | ECDSA, SHA-256 | OK |
| P-256, keyUsage chỉ có `keyAgreement` | Mặc định, TLS 1.2 | | | `handshake_failure` (40) |
| P-256 | curl, `signature_algorithms_cert` chỉ có `0804` | | | `handshake_failure` (40) |
| P-256 | curl, `signature_algorithms_cert` chỉ có `0403` | ECDSA P-256 | | server đi tiếp, client gửi `bad_record_mac` |

</div>

- **Mặc định, thứ tự của client quyết định chứng chỉ.** Danh sách mặc định của OpenSSL bắt đầu bằng `ecdsa_secp256r1_sha256` ([t1_lib.c dòng 977-978](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L977-L978)), nên server dùng chứng chỉ ECDSA. Đưa `rsa_pss_rsae_sha256` lên đầu thì server chuyển sang chứng chỉ RSA. Một server có hai chứng chỉ khác loại khóa vì vậy dùng chứng chỉ RSA với client đặt RSA-PSS trước, và chứng chỉ ECDSA với client đặt ECDSA trước, như danh sách mặc định của OpenSSL.
- **Với `-serverpref`, thứ tự của server quyết định.** Server đặt RSA-PSS trước trong `-sigalgs` mà không có `-serverpref` thì client mặc định vẫn nhận chứng chỉ ECDSA. Thêm `-serverpref` thì cùng client đó nhận chứng chỉ RSA.
- **Server có cả khóa RSA mà handshake vẫn thất bại khi client chỉ cho `rsa_pkcs1_sha256`**, vì bước 2 bỏ scheme đó.
- **Khóa P-256 không ký được scheme của P-384.** Trong TLS 1.3, `ecdsa_secp384r1_sha384` quy định cả đường cong. Trong TLS 1.2, cặp (SHA-384, ECDSA) chỉ quy định hàm băm và thuật toán ký, không quy định đường cong ([RFC 8446 mục 4.2.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.3)). Ca `-tls1_2` ở [client-hello.md](../client-hello/client-hello.md) mục 4.4 cho thấy khóa P-256 ký được với SHA-384 trong TLS 1.2.
- **`rsa_pss_pss_sha256` cần khóa có OID RSASSA-PSS.** Khóa RSA-2048 của lab có OID rsaEncryption, nằm ở ô RSA, nên ô RSA-PSS không có chứng chỉ nào cho scheme này.
- **Chứng chỉ P-384 thay chỗ chứng chỉ P-256.** Cả hai cùng ô EC, nên server chỉ còn chứng chỉ P-384: client mặc định nhận leaf 384 bit, và client chỉ cho `ecdsa_secp256r1_sha256` nhận alert 40.
- **Lý do cụ thể chỉ có ở server.** Client chỉ nhận alert 40. Log của server ghi `tls_choose_sigalg: no suitable signature algorithm` ở `t1_lib.c` dòng 3220, đúng chỗ đã link ở bước 4.
- **OpenSSL không kiểm bit `digitalSignature` trong TLS 1.3.** [RFC 8446 mục 4.4.2.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.2.2) đòi bit này khi leaf có extension keyUsage. OpenSSL 3.0.2 chỉ kiểm nó khi chọn cipher suite của TLS 1.2 ([ssl_lib.c dòng 3635-3643](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c#L3635-L3643)). Leaf chỉ có `keyAgreement` vì vậy vẫn chạy với TLS 1.3, còn với TLS 1.2 server báo `no shared cipher` và gửi alert 40.
- **`signature_algorithms_cert` chỉ có `0804` làm server hết scheme.** Leaf được CA ký bằng ECDSA với SHA-256, không nằm trong danh sách, nên server báo `no suitable signature algorithm` và gửi `handshake_failure`, đúng như bước 3 và bước 4. Với `0403`, server đi tiếp và gửi flight của nó. Curl dừng ở `bad_record_mac` vì relay đã đổi ClientHello, nên hai bên tính ra hai khóa handshake khác nhau (mục 5.1).

## 4. Finished

Finished là thông điệp cuối của mỗi bên trong handshake. Nó chỉ chứa một giá trị, `verify_data`, dài bằng đầu ra của hàm băm của cipher suite: 48 byte với SHA-384, 32 byte với SHA-256. TLS 1.2 mặc định dùng `verify_data` 12 byte ([RFC 5246 mục 7.4.9](https://www.rfc-editor.org/rfc/rfc5246#section-7.4.9)).

Finished của server chứng minh với client hai điều. Điều thứ nhất là xác nhận khóa (key confirmation): server đã tính ra cùng server handshake traffic secret với client, tức nó giữ khóa riêng ECDHE ứng với `key_share` của nó, hay biết PSK. Điều thứ hai là server đã thấy đúng các thông điệp tới hết CertificateVerify, kể cả chữ ký của chính nó. Client kiểm Finished của server ngay khi nhận, trước khi gửi gì bằng khóa ứng dụng, và gửi `decrypt_error` nếu nó sai.

Finished của client chứng minh điều tương tự với server, và phủ cả Certificate với CertificateVerify của client nếu có. Server kiểm nó ngay khi nhận, trước khi đọc record dữ liệu nào của client. OpenSSL server chỉ đổi khóa đọc sang `client_application_traffic_secret_0` sau khi `verify_data` khớp ([statem_lib.c dòng 854-860](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L854-L860)). Server được phép gửi dữ liệu ngay sau flight đầu. Nhưng trước khi kiểm xong Finished của client, server chưa chắc client là ai. Server cũng chưa chắc bên kia đang thật sự tham gia kết nối (liveness), vì ClientHello có thể là bản gửi lại (replay) của một kết nối cũ ([RFC 8446 mục 4.4.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.4), [resumption.md](../../resumption/resumption.md) mục 5).

Khi nối lại phiên (session resumption) bằng PSK, không có Certificate và CertificateVerify ([resumption.md](../../resumption/resumption.md) mục 3). Finished khi đó còn xác thực cả handshake ([RFC 8446 mục 2](https://www.rfc-editor.org/rfc/rfc8446#section-2)). Base key của nó sinh từ Early Secret, tức từ PSK, nên Finished đúng là bằng chứng tường minh rằng bên gửi biết PSK. Mục 4.3 tính lại Finished của một handshake như vậy.

### 4.1. finished_key và verify_data

Bảng dưới là các trường của Finished của server trong capture ở mục 2.1, theo output ở mục 4.2:

<div align="center">

| Offset | Độ dài | Trường | Giá trị trong lab | Bên nhận kiểm |
|---:|---:|:---|:---|:---|
| 0 | 1 | `msg_type` | 20 | Đúng chỗ trong thứ tự handshake. Finished phải kết thúc record chở nó, vì sau nó là khóa mới, sai là `unexpected_message` ([statem_lib.c dòng 807-810](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L807-L810)) |
| 1 | 3 | `length` | 48 | Bằng Hash.length, sai là `decode_error` ([dòng 821-823](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L821-L823), lab ở mục 4.5) |
| 4 | 48 | `verify_data` | `31a48185...` | Bằng HMAC mà bên nhận tự tính, so bằng `CRYPTO_memcmp`, sai là `decrypt_error` ([dòng 825-829](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L825-L829), lab ở mục 4.5) |

</div>

`verify_data` tính theo hai công thức của [RFC 8446 mục 4.4.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.4):

$$
\begin{aligned}
\mathrm{finished\_key} &= \mathrm{HKDFExpandLabel}(\mathrm{BaseKey}, \texttt{"finished"}, \texttt{""}, \mathrm{Hash.length}) \\
\mathrm{verify\_data} &= \mathrm{HMAC}(\mathrm{finished\_key}, \mathrm{TranscriptHash}(\mathrm{Handshake\ Context}, \mathrm{Certificate}^{*}, \mathrm{CertificateVerify}^{*}))
\end{aligned}
$$

Dấu `*` nghĩa là chỉ tính khi có. Bảng dưới ghi base key, Handshake Context của [RFC 8446 mục 4.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.4), và toàn bộ phạm vi transcript mà Finished của từng bên băm, tức Handshake Context cộng hai thông điệp có dấu `*`:

<div align="center">

| Bên gửi | Base key | Nhãn trong key log | Handshake Context | Transcript mà Finished băm |
|:---|:---|:---|:---|:---|
| Server | `server_handshake_traffic_secret` | `SERVER_HANDSHAKE_TRAFFIC_SECRET` | ClientHello tới EncryptedExtensions, hay tới CertificateRequest nếu có | Handshake Context, cộng Certificate và CertificateVerify của server khi server xác thực bằng chứng chỉ |
| Client | `client_handshake_traffic_secret` | `CLIENT_HANDSHAKE_TRAFFIC_SECRET` | ClientHello tới Finished của server, hay tới EndOfEarlyData nếu có | Handshake Context, cộng Certificate của client khi server đã gửi CertificateRequest (kể cả Certificate rỗng), cộng CertificateVerify của client khi client có chứng chỉ |

</div>

EndOfEarlyData là thông điệp client gửi khi hết dữ liệu 0-RTT ([RFC 8446 mục 4.5](https://www.rfc-editor.org/rfc/rfc8446#section-4.5), [resumption.md](../../resumption/resumption.md) mục 4). `finished_key` sinh bằng HKDF-Expand-Label như mọi khóa khác ([key-schedule.md](../../key-schedule/key-schedule.md) mục 2), với nhãn `finished` và context rỗng. HKDF-Expand-Label ghi nhãn vào HkdfLabel thành `tls13 finished` ([RFC 8446 mục 7.1](https://www.rfc-editor.org/rfc/rfc8446#section-7.1)). OpenSSL làm việc này trong [`tls13_derive_finishedkey`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L140-L152).

### 4.2. Tính lại từ capture

Chế độ `finished` của chương trình ở mục 2.1 lấy base key từ key log, sinh `finished_key`, băm transcript tới ngay trước Finished, tính HMAC, rồi so với 48 byte trên dây:

<details>
<summary>Output</summary>

```bash
./auth finished www.pcap www.keys
# -> == server Finished, 52 bytes; offset, field
# ->        0  msg_type 20, length 48
# ->        4  verify_data, 48 bytes
# ->    transcript: client ClientHello .. server CertificateVerify, 5 messages, 1747 bytes
# ->    base key: SERVER_HANDSHAKE_TRAFFIC_SECRET of the key log, 48 bytes: b0a524dc50dc0ee9fbe299e7d9a1c6f8...
# ->    HkdfLabel: 00 30 0e 74 6c 73 31 33 20 66 69 6e 69 73 68 65 64 00
# ->    finished_key = HKDF-Expand-Label(base key, "finished", "", 48): f1447788da475fd179a3f716590cea99...
# ->    Transcript-Hash (SHA384): e5d52301491d5361a8bcbc06c341bcc4...
# ->    verify_data = HMAC(finished_key, Transcript-Hash), 48 bytes
# ->      computed:    31a48185dd97ee3ede3653a900845e01b645efc22c92fc6786cdc09f60d31c2ac2df731cdc67709ce78353c50f29a8cc
# ->      on the wire: 31a48185dd97ee3ede3653a900845e01b645efc22c92fc6786cdc09f60d31c2ac2df731cdc67709ce78353c50f29a8cc
# ->    same bytes
# -> == client Finished, 52 bytes; offset, field
# ->        0  msg_type 20, length 48
# ->        4  verify_data, 48 bytes
# ->    transcript: client ClientHello .. server Finished, 6 messages, 1799 bytes
# ->    base key: CLIENT_HANDSHAKE_TRAFFIC_SECRET of the key log, 48 bytes: b361d09677cea23e1b9f0a354e003a4c...
# ->    HkdfLabel: 00 30 0e 74 6c 73 31 33 20 66 69 6e 69 73 68 65 64 00
# ->    finished_key = HKDF-Expand-Label(base key, "finished", "", 48): 0815d0499e013156b6514012c7e42861...
# ->    Transcript-Hash (SHA384): 939be73fddda3b5d667c765ff8e5adab...
# ->    verify_data = HMAC(finished_key, Transcript-Hash), 48 bytes
# ->      computed:    53342a9b3452d12dfbecfa252e629f128a0f7afb9c9e978b4988c5e8092cb1243b8bb393c867c792325db987bd726998
# ->      on the wire: 53342a9b3452d12dfbecfa252e629f128a0f7afb9c9e978b4988c5e8092cb1243b8bb393c867c792325db987bd726998
# ->    same bytes
```

</details>

- **Cả hai `verify_data` khớp từng byte** với giá trị trên dây. Chương trình không cần bí mật ECDHE hay khóa riêng của server: hai dòng của key log là đủ.
- **HkdfLabel dài 18 byte.** `00 30` là độ dài cần sinh, 48. `0e` là độ dài nhãn, 14 byte của `tls13 finished`. `00` cuối là độ dài context, bằng 0.
- **Finished của server băm 1747 byte transcript**, tức 1668 byte transcript mà CertificateVerify băm ở mục 3.3, cộng chính CertificateVerify 79 byte.
- **Finished của client băm 1799 byte**, thêm Finished 52 byte của server. Hai bên dùng hai base key khác nhau, nên `finished_key` cũng khác nhau.

Lần chạy dưới đảo byte 1700 của bản transcript mà chương trình đem băm. CertificateVerify của server nằm từ byte 1668 tới byte 1746, và chữ ký của nó bắt đầu ở byte 1676, nên byte 1700 nằm giữa chữ ký. Chữ ký mà chương trình kiểm vẫn là chữ ký trên dây:

<details>
<summary>Output</summary>

```bash
./auth cv www.pcap www.keys flip 1700 | grep -E 'transcript|EVP'
# ->    transcript: client ClientHello .. server Certificate, 4 messages, 1668 bytes
# ->    EVP_DigestVerify: signature OK
./auth finished www.pcap www.keys flip 1700 | grep -E '^==|transcript|computed|on the wire|^   same|DIFFERENT'
# -> == server Finished, 52 bytes; offset, field
# ->    transcript: client ClientHello .. server CertificateVerify, 5 messages, 1747 bytes, one byte flipped
# ->      computed:    2a36c072a1f3278dac33e9fae0fd6c82eb30f33dbee1117e34e53ca39cbfcd0933a5f6afa317976c8d66e1eb153c6d74
# ->      on the wire: 31a48185dd97ee3ede3653a900845e01b645efc22c92fc6786cdc09f60d31c2ac2df731cdc67709ce78353c50f29a8cc
# ->    DIFFERENT
# -> == client Finished, 52 bytes; offset, field
# ->    transcript: client ClientHello .. server Finished, 6 messages, 1799 bytes, one byte flipped
# ->      computed:    195959eedab5e64d87169b9f9ac31e0ec2c6af7d9dba44534d544a6730863bd6a68c3efcabfc7f7b96c9bb1313ee5cbc
# ->      on the wire: 53342a9b3452d12dfbecfa252e629f128a0f7afb9c9e978b4988c5e8092cb1243b8bb393c867c792325db987bd726998
# ->    DIFFERENT
```

</details>

CertificateVerify vẫn kiểm được, vì transcript của nó là 1668 byte đầu, không chứa chính chữ ký. Hai Finished thì ra giá trị khác, vì transcript 1747 và 1799 byte của chúng đều chứa byte 1700. Client nhận một Finished sai sẽ gửi `decrypt_error`, như lab ở mục 4.5.

Lần chạy trên chỉ đổi bản transcript mà chương trình băm. Trên một kết nối thật, đổi một byte của chữ ký thì bước kiểm CertificateVerify đã sai, như lần chạy `bad_cv` ở mục 4.5. Muốn qua bước đó mà transcript vẫn khác, cần một chữ ký khác cũng hợp lệ. ECDSA cho phép điều đó, vì chữ ký ECDSA dễ biến đổi (malleable). Phép kiểm ECDSA theo [FIPS 186-5 mục 6.4.2](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.186-5.pdf), bước 4-9, như sau, với $n$ là bậc (order) của nhóm điểm trên đường cong P-256:

$$
u = e \cdot s^{-1} \bmod n, \qquad v = r \cdot s^{-1} \bmod n, \qquad R = uG + vQ, \qquad \text{valid} \Leftrightarrow x_R \bmod n = r
$$

Ở đây $e$ lấy từ bản băm của nội dung được ký, $G$ là điểm sinh (generator) của đường cong, $Q$ là khóa công khai, và $x_R$ là tọa độ x của $R$. Thay s bằng $n - s$ thì $s^{-1}$ thành $-s^{-1}$ theo modulo $n$, nên u và v cùng đổi dấu, và R thành $-R$. Điểm $-R$ có cùng tọa độ x với R, nên $(r, n - s)$ cũng qua được phép kiểm, và ai có một chữ ký hợp lệ cũng tạo được chữ ký thứ hai mà không cần khóa riêng. Note về ECDSA sẽ viết ở `security/ecdsa/`. Tham số `highs` thay chữ ký của server trong transcript bằng $(r, n - s)$, cập nhật hai trường độ dài của CertificateVerify, rồi kiểm lại:

<details>
<summary>Output</summary>

```bash
./auth cv www.pcap www.keys highs | grep -E '^highs|signature length|INTEGER|transcript|EVP'
# -> highs: the server's signature (r, s), 71 bytes, replaced by (r, n - s), 70 bytes
# ->        6  signature length 70
# ->       10    02 20: INTEGER r, 32 bytes
# ->       44    02 20: INTEGER s, 32 bytes
# ->    transcript: client ClientHello .. server Certificate, 4 messages, 1668 bytes
# ->    EVP_DigestVerify: signature OK
./auth finished www.pcap www.keys highs | grep -E '^==|transcript|computed|on the wire|^   same|DIFFERENT'
# -> == server Finished, 52 bytes; offset, field
# ->    transcript: client ClientHello .. server CertificateVerify, 5 messages, 1746 bytes
# ->      computed:    889abb83e053ef57bbcd9e448aa23ab95e2ce1ae6c66ae709617cb51c5f5bcf24a8d576d578f156a8b8b34af2c413e49
# ->      on the wire: 31a48185dd97ee3ede3653a900845e01b645efc22c92fc6786cdc09f60d31c2ac2df731cdc67709ce78353c50f29a8cc
# ->    DIFFERENT
# -> == client Finished, 52 bytes; offset, field
# ->    transcript: client ClientHello .. server Finished, 6 messages, 1798 bytes
# ->      computed:    c56e5c070923c1d8c2b36f90bb662a61d0faf154b186e145b4368371415ca775b86df337839ad32183cfa6659fdc43f3
# ->      on the wire: 53342a9b3452d12dfbecfa252e629f128a0f7afb9c9e978b4988c5e8092cb1243b8bb393c867c792325db987bd726998
# ->    DIFFERENT
```

</details>

- **Chữ ký mới cũng kiểm được.** s gốc dài 33 byte, còn $n - s$ chỉ cần 32 byte, nên chữ ký mới dài 70 byte thay vì 71 byte.
- **Cả hai Finished ra giá trị khác**, vì transcript của chúng chứa chữ ký mới và ngắn đi 1 byte: 1746 và 1798 byte.
- **Trong các bước kiểm của handshake, chỉ Finished phủ chính chữ ký.** Nếu transcript của client chứa một chữ ký hợp lệ khác với chữ ký server đã băm, bước kiểm CertificateVerify vẫn qua, còn Finished sai. Kẻ ở giữa không có khóa thì không tạo được ca này trên đường, vì sửa record mã hóa là sai tag AEAD (mục 5.3).

### 4.3. Phạm vi transcript

Hình dưới gom mọi giá trị dùng transcript trong một handshake có chứng chỉ client, lấy từ capture ở mục 6.1. Handshake này có thêm CertificateRequest 118 byte ngay sau EncryptedExtensions. Offset từ Certificate của server trở đi vì vậy lớn hơn ở mục 4.2: 758 thay vì 640 cho Certificate, 1866 thay vì 1747 cho Finished của server. Với Finished của server, phần lệch là $1866 - 1747 = 119$ byte, hơn 118 byte của CertificateRequest 1 byte, vì Certificate của capture này dài 1029 byte thay vì 1028 (mục 2.2). Mỗi thanh phủ từ ClientHello tới thông điệp cuối mà giá trị đó băm:

<p align="center">
  <img src="images/transcript_ranges.svg" alt="Hàng trên là mười thông điệp của mtls.pcap kèm offset trong transcript: CH ClientHello 512 byte ở 0, SH 122 ở 512, EE 6 ở 634, CR 118 ở 640, Cert 1029 ở 758, CV 79 ở 1787, Fin 52 ở 1866 do server gửi; Cert 1004 ở 1918, CV 80 ở 2922, Fin 52 ở 3002 do client gửi. Bên dưới là bảy thanh, mỗi thanh phủ từ CH tới một thông điệp: handshake traffic secret Hash(CH..SH) 634 byte; CertificateVerify của server ký Hash(CH..Cert server) 1787 byte, nằm trong CV; Finished của server HMAC trên Hash(CH..CV server) 1866 byte, nằm trong Fin; application traffic secret và exporter Hash(CH..Fin server) 1918 byte; CertificateVerify của client ký Hash(CH..Cert client) 2922 byte, nằm trong CV; Finished của client HMAC trên Hash(CH..CV client) 3002 byte, nằm trong Fin; resumption master secret Hash(CH..Fin client) 3054 byte. Ghi chú: mỗi CertificateVerify ký mọi thông điệp đứng trước nó, Finished phủ thêm chính CertificateVerify; server không gửi CR thì không có Cert và CV của client, Finished của client phủ CH..Fin của server; server gửi CR mà client không có chứng chỉ thì client gửi Cert rỗng 8 byte, không gửi CV, Finished phủ tới hết Cert rỗng">
</p>

Handshake nối lại bằng PSK có phạm vi ngắn hơn, vì không có Certificate và CertificateVerify. Lab dưới đây cho `s_client` lưu session của lần kết nối đầu, gồm ticket mà server gửi, rồi dùng ticket đó ở lần kết nối sau ([resumption.md](../../resumption/resumption.md) mục 3). Lab bắt frame của cả hai lần:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The laptop connects to
# the web server twice with openssl s_client: the first connection saves its
# session, with the ticket the server sent, in /run/tls/session.pem; the
# second offers that ticket and resumes the session with a PSK handshake.
# The lab prints how s_client saw each connection. Frames go to full.pcap
# and psk.pcap, the client's secrets to full.keys and psk.keys. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash psk.sh
. ./office.sh
. ./tlsnet.sh
tls_server
connect() {                                   # connect NAME [S_CLIENT_OPTIONS]: one connection, open for 0.5 s
    ./capture laptop:eth0 1000 $1.pcap & capture=$!
    sleep 0.2
    : > $1.keys                               # s_client appends to its key log
    sleep 0.5 | ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile /run/tls/root.pem -keylogfile $PWD/$1.keys "${@:2}" 2> /dev/null | grep -E '^(New|Reused), '
    wait $capture
}
connect full -sess_out /run/tls/session.pem
connect psk -sess_in /run/tls/session.pem
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash psk.sh
# -> New, TLSv1.3, Cipher is TLS_AES_256_GCM_SHA384
# -> Reused, TLSv1.3, Cipher is TLS_AES_256_GCM_SHA384
./auth hello full.pcap full.keys; ./auth hello psk.pcap psk.keys
# -> == client ClientHello, 312 bytes; extensions, type:length 0:20 11:4 10:22 35:0 22:0 23:0 13:42 43:5 45:2 51:38
# -> == client ClientHello, 583 bytes; extensions, type:length 0:20 11:4 10:22 35:0 22:0 23:0 13:42 43:5 45:2 51:38 41:267
./auth cert psk.pcap psk.keys | sed '/^== server flight/,$d'
# -> == handshake messages in transcript order
# ->    offset     0  client ClientHello             583 bytes
# ->    offset   583  server ServerHello             128 bytes
# ->    offset   711  server EncryptedExtensions       6 bytes
# ->    offset   717  server Finished                 52 bytes
# ->    offset   769  client Finished                 52 bytes
# ->    client sent alert level 1, description 0 close_notify, under the client application key
# ->    server sent alert level 1, description 0 close_notify, under the server application key
./auth finished psk.pcap psk.keys | grep -E '^==|transcript|^   base key|same|DIFF'
# -> == server Finished, 52 bytes; offset, field
# ->    transcript: client ClientHello .. server EncryptedExtensions, 3 messages, 717 bytes
# ->    base key: SERVER_HANDSHAKE_TRAFFIC_SECRET of the key log, 48 bytes: 9e164a45315d87474000caf38d2387e7...
# ->    same bytes
# -> == client Finished, 52 bytes; offset, field
# ->    transcript: client ClientHello .. server Finished, 4 messages, 769 bytes
# ->    base key: CLIENT_HANDSHAKE_TRAFFIC_SECRET of the key log, 48 bytes: e1c9ce342f40a3538a8b544a9f6bebef...
# ->    same bytes
```

</details>

- **Lần sau là handshake PSK.** `s_client` in `Reused`, và server không gửi Certificate hay CertificateVerify.
- **ClientHello của `s_client` dài 312 byte ở lần đầu, 583 byte ở lần sau.** Hai dòng `extensions` giống nhau, trừ loại 41, `pre_shared_key`, với 267 byte `extension_data`. Cộng 4 byte header extension là 271 byte, đúng bằng $583 - 312$. Theo [RFC 8446 mục 4.2.11](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.11), 267 byte đó là danh sách identity rồi danh sách binder ([resumption.md](../../resumption/resumption.md) mục 3). Identity gồm ticket và 4 byte `obfuscated_ticket_age`, binder là HMAC 48 byte với SHA-384, và mỗi danh sách, mỗi phần tử có trường độ dài riêng. Ticket vì vậy dài $267 - 2 - 2 - 4 - 2 - 1 - 48 = 208$ byte. ClientHello 512 byte của curl ở mục 2.1 dài hơn ClientHello thường của `s_client` vì nó có extension padding (loại 21, 174 byte).
- **ServerHello dài 128 byte**, hơn 122 byte của handshake đầy đủ đúng 6 byte: extension `pre_shared_key` của server gồm 4 byte header extension và 2 byte `selected_identity` (RFC 8446 mục 4.2.11).
- **Finished của server băm 717 byte, từ ClientHello tới EncryptedExtensions.** Finished của client băm 769 byte. Cả hai khớp từng byte, và là phần xác thực duy nhất của handshake này.

### 4.4. Transcript sau HelloRetryRequest

> Sau HelloRetryRequest, mọi giá trị dùng transcript đều băm `message_hash` thay cho ClientHello đầu.

Khi server trả HelloRetryRequest, transcript không bắt đầu bằng ClientHello đầu tiên. [RFC 8446 mục 4.4.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.1) thay nó bằng một thông điệp handshake tổng hợp (synthetic handshake message) loại 254, `message_hash`, chứa bản băm của ClientHello đó:

$$
\mathrm{TranscriptHash} = \mathrm{Hash}(\texttt{fe} \ \| \ \texttt{00 00} \ \| \ \mathrm{Hash.length} \ \| \ \mathrm{Hash}(\mathrm{ClientHello}_1) \ \| \ \mathrm{HelloRetryRequest} \ \| \ \mathrm{ClientHello}_2 \ \| \ \ldots)
$$

Thiết kế này cho phép server không giữ trạng thái (stateless): server không phải giữ cả ClientHello đầu, chỉ cần cất bản băm của nó vào cookie gửi kèm HelloRetryRequest ([server-hello.md](../server-hello/server-hello.md) mục 4.4). Quy tắc vẫn áp dụng cho mọi server, kể cả server giữ trạng thái như `s_server` của lab dưới. Lab ở [handshake.md](../../handshake/handshake.md) mục 4 cho server chỉ nhận X25519, rồi cho curl tải trang hai lần. Lần sau, curl đặt P-256 đầu danh sách nhóm và chỉ gửi khóa P-256 trong `key_share`, nên server trả HelloRetryRequest. `hrr.pcap` và `hrr.keys` là của lần tải sau. Chương trình nhận ra HelloRetryRequest qua trường random: random của nó luôn bằng SHA-256 của chuỗi `HelloRetryRequest` ([RFC 8446 mục 4.1.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.3), [server-hello.md](../server-hello/server-hello.md) mục 4.1). Chế độ `cv` và `finished` tính theo quy tắc trên, rồi tính thêm một lần với ClientHello đầu băm nguyên văn, để so:

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash hrr.sh > /dev/null
./auth cert hrr.pcap hrr.keys | sed '/ sent alert/,$d'
# -> == handshake messages in transcript order
# ->    offset     0  client ClientHello             512 bytes
# ->    offset   512  server HelloRetryRequest        88 bytes
# ->    offset   600  client ClientHello             512 bytes
# ->    offset  1112  server ServerHello             122 bytes
# ->    offset  1234  server EncryptedExtensions       6 bytes
# ->    offset  1240  server Certificate            1028 bytes
# ->    offset  2268  server CertificateVerify        79 bytes
# ->    offset  2347  server Finished                 52 bytes
# ->    offset  2399  client Finished                 52 bytes
./auth cv hrr.pcap hrr.keys | grep -E 'transcript|EVP|hashed as'
# ->    transcript: message_hash .. server Certificate, 6 messages, 1808 bytes
# ->    EVP_DigestVerify: signature OK
# ->    with ClientHello1 hashed as it is, not as message_hash: signature does NOT verify
./auth finished hrr.pcap hrr.keys
# -> == server Finished, 52 bytes; offset, field
# ->        0  msg_type 20, length 48
# ->        4  verify_data, 48 bytes
# ->    transcript: message_hash .. server CertificateVerify, 7 messages, 1887 bytes
# ->    message_hash: fe 00 00 30, then SHA384(ClientHello1 of 512 bytes) = 738f69750139190fa85bfab58c47c1da...
# ->    base key: SERVER_HANDSHAKE_TRAFFIC_SECRET of the key log, 48 bytes: 47064bc8a72b1a2ab91c89a02328cc3b...
# ->    HkdfLabel: 00 30 0e 74 6c 73 31 33 20 66 69 6e 69 73 68 65 64 00
# ->    finished_key = HKDF-Expand-Label(base key, "finished", "", 48): 7f7bca399e9beb909074da500da88a9f...
# ->    Transcript-Hash (SHA384): da428479e3d85f05f7fe46eba7d47172...
# ->    verify_data = HMAC(finished_key, Transcript-Hash), 48 bytes
# ->      computed:    77f2790ae0ae6fd40f35304454a3b0e576a267f7bc1974f8711cf5e256bde5dab447c8255131d87834345ff7c718c906
# ->      on the wire: 77f2790ae0ae6fd40f35304454a3b0e576a267f7bc1974f8711cf5e256bde5dab447c8255131d87834345ff7c718c906
# ->    same bytes
# ->    with ClientHello1 hashed as it is, not as message_hash: e4022c0d1ce4c5ef8fb00f9241cfe1c5..., DIFFERENT
# -> == client Finished, 52 bytes; offset, field
# ->        0  msg_type 20, length 48
# ->        4  verify_data, 48 bytes
# ->    transcript: message_hash .. server Finished, 8 messages, 1939 bytes
# ->    message_hash: fe 00 00 30, then SHA384(ClientHello1 of 512 bytes) = 738f69750139190fa85bfab58c47c1da...
# ->    base key: CLIENT_HANDSHAKE_TRAFFIC_SECRET of the key log, 48 bytes: b2f8d565b9542dba7eafb2bf0a551554...
# ->    HkdfLabel: 00 30 0e 74 6c 73 31 33 20 66 69 6e 69 73 68 65 64 00
# ->    finished_key = HKDF-Expand-Label(base key, "finished", "", 48): 7110aa2d080c9c6ece6070b5bd84b723...
# ->    Transcript-Hash (SHA384): 38550e5027f038944c32eddaf4debdb3...
# ->    verify_data = HMAC(finished_key, Transcript-Hash), 48 bytes
# ->      computed:    bd92b734d08a18f413bef214d8a1a2c5c04e8dbda8a466d42b988f8e4eb53d7db5d171328a192fd39fd61b9fe80b131f
# ->      on the wire: bd92b734d08a18f413bef214d8a1a2c5c04e8dbda8a466d42b988f8e4eb53d7db5d171328a192fd39fd61b9fe80b131f
# ->    same bytes
# ->    with ClientHello1 hashed as it is, not as message_hash: c6c569c1dbf1c66f877126a195545719..., DIFFERENT
```

</details>

- **Trên dây có hai ClientHello 512 byte.** Tới hết CertificateVerify, các thông điệp dài 2347 byte. Transcript chỉ dài 1887 byte, vì ClientHello đầu được thay bằng `message_hash` 52 byte: header handshake `fe 00 00 30`, rồi 48 byte SHA-384 của ClientHello đầu. Phép tính: $2347 - 512 + 52 = 1887$.
- **Chữ ký và `verify_data` chỉ khớp khi dùng `message_hash`.** Băm nguyên văn ClientHello đầu thì chữ ký không kiểm được, và cả hai Finished ra giá trị khác (`DIFFERENT`).
- **RFC áp quy tắc này cho mọi giá trị dùng transcript** ([RFC 8446 mục 4.4.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.1)). Lab chỉ tính lại CertificateVerify và Finished, không tự tính lại các traffic secret. Với traffic secret, lab chỉ thấy hai bên tính ra cùng giá trị: chương trình giải mã được mọi record của cả hai chiều bằng key log của client. Bản băm của ClientHello đầu trong `message_hash` dùng hàm băm của cipher suite mà HelloRetryRequest đã chọn, ở đây SHA-384.

### 4.5. Ca lỗi với client thật

Lab dưới đây cho client thật nhận thông điệp sai từ server, để thấy alert mà bên nhận gửi ở từng bước kiểm. Server không tự gửi được thông điệp sai, nên lab chèn một thư viện nhỏ vào `s_server` bằng `LD_PRELOAD`. Thư viện bọc bốn hàm của libcrypto mà libssl gọi khi dựng flight:

- Hàm `i2d_X509` dựng DER của chứng chỉ ([statem_lib.c dòng 901-907](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L901-L907)).
- Hàm `EVP_DigestSign` làm chữ ký CertificateVerify ([dòng 354-360](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L354-L360)).
- Hàm `EVP_Q_mac` tính HMAC của Finished ([tls13_enc.c dòng 291-298](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L291-L298)).
- Hàm `EVP_CipherUpdate` mã hóa bản rõ của mỗi record ([ssl3_record_tls13.c dòng 171](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record_tls13.c#L171)). Chế độ `edit` đổi byte của một trường ngay trong bản rõ đó.

Biến `SHIM` chọn giá trị bị làm sai, và thư viện in ra stderr mỗi thay đổi nó làm. Chế độ `edit` sửa thông điệp sau khi server đã băm nó vào transcript của mình. Transcript hai bên vì vậy cũng khác nhau, nhưng bước kiểm của chính trường bị sửa chạy trước Finished, nên alert thấy được là của bước kiểm đó. Lab cần thêm hai chứng chỉ cho www.example.net dưới Example Issuing CA 1, một cho khóa P-384, một cho khóa RSA-2048, và một OCSP response `good`. Server còn có một extension 18 rỗng cho entry của leaf, gửi qua `s_server -serverinfo`. Chín lần chạy đầu dùng curl và bắt frame. Mười một lần sau dùng `s_client`, vì nó in cả file và dòng của bước kiểm, và vì vài lần cần tùy chọn mà curl không có, như `-sigalgs` hay `-serverinfo`. Mục 6.1 dùng lại thư viện này trong curl.

<details>
<summary>Code</summary>

```c
// Preloaded (LD_PRELOAD) into openssl s_server or into curl, it wraps three
// libcrypto functions that libssl calls while it builds a flight, and changes
// one value, so that a real peer receives a bad message. SHIM chooses what:
//   cert     flip the 8 bits of the first byte of the leaf, the first
//            certificate libssl encodes (i2d_X509)
//   certlen  encode the leaf with one byte 00 after its DER, so that
//            cert_data is one byte longer than the certificate
//   swap     encode in place of the leaf the DER certificate of the file
//            SHIM_DER; the signature is still made with the server's key
//   cv       flip the last byte of the CertificateVerify signature
//            (EVP_DigestSign)
//   highs    replace the ECDSA P-256 signature (r, s) by (r, n - s), n
//            being the order of the curve: another signature, still valid
//   fin      flip the last byte of the first HMAC libssl computes
//            (EVP_Q_mac): in a server, its own Finished
//   fin2     the same with the second HMAC: in a client, its own Finished,
//            the first one being the value it expects from the server
//   finlen   make the first HMAC one byte shorter
//   edit     xor the bytes of SHIM_XOR (hex) into one handshake message,
//            from offset SHIM_AT of the message, in the plaintext of the
//            first record whose message has type SHIM_TYPE, right before
//            libssl encrypts that record (EVP_CipherUpdate). The sender has
//            already hashed the message into its transcript.
// Each change is printed to stderr.
//   gcc -shared -fPIC -O2 -Wall -Wextra shim.c -o shim.so -ldl -lcrypto
#define _GNU_SOURCE
#include <dlfcn.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int shim(const char* mode) {
    const char* s = getenv("SHIM");
    return s && strcmp(s, mode) == 0;
}

int i2d_X509(const X509* x, unsigned char** out) {
    static const X509* leaf = NULL;
    static unsigned char other[8192];
    static int other_len = -1;
    int (*real)(const X509*, unsigned char**) = (int (*)(const X509*, unsigned char**))dlsym(RTLD_NEXT, "i2d_X509");
    if (leaf == NULL) leaf = x;
    int writing = out != NULL && *out != NULL;      // libssl first asks for the length only
    if (x == leaf && shim("swap")) {
        if (other_len < 0) {
            FILE* f = fopen(getenv("SHIM_DER"), "rb");
            other_len = f ? (int)fread(other, 1, sizeof other, f) : 0;
            if (f) fclose(f);
        }
        if (writing) {
            memcpy(*out, other, other_len);
            *out += other_len;
            fprintf(stderr, "shim: leaf replaced by the %d bytes of %s\n", other_len, getenv("SHIM_DER"));
        }
        return other_len;
    }
    int n = real(x, out);
    if (x != leaf || n <= 0) return n;
    if (shim("cert") && writing) {
        unsigned char* first = *out - n;              // *out now points after the n bytes written
        fprintf(stderr, "shim: first byte of the leaf flipped: %02x -> %02x\n", first[0], first[0] ^ 0xff);
        first[0] ^= 0xff;
    }
    if (shim("certlen")) {
        if (writing) {
            *(*out)++ = 0;
            fprintf(stderr, "shim: cert_data of the leaf: its %d bytes of DER, then one byte 00\n", n);
        }
        return n + 1;
    }
    return n;
}

int EVP_DigestSign(EVP_MD_CTX* ctx, unsigned char* sig, size_t* siglen, const unsigned char* tbs, size_t tbslen) {
    int (*real)(EVP_MD_CTX*, unsigned char*, size_t*, const unsigned char*, size_t) =
        (int (*)(EVP_MD_CTX*, unsigned char*, size_t*, const unsigned char*, size_t))dlsym(RTLD_NEXT, "EVP_DigestSign");
    size_t room = siglen ? *siglen : 0;
    int ok = real(ctx, sig, siglen, tbs, tbslen);
    if (ok != 1 || sig == NULL) return ok;        // the first call only asks for the length
    if (shim("cv")) {
        fprintf(stderr, "shim: last byte of the signature flipped: %02x -> %02x\n", sig[*siglen - 1],
                sig[*siglen - 1] ^ 0xff);
        sig[*siglen - 1] ^= 0xff;
    }
    if (shim("highs")) {
        const unsigned char* p = sig;
        ECDSA_SIG* e = d2i_ECDSA_SIG(NULL, &p, *siglen);
        const BIGNUM *r, *s;
        ECDSA_SIG_get0(e, &r, &s);
        EC_GROUP* group = EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1);
        BIGNUM* n_minus_s = BN_new();
        BN_sub(n_minus_s, EC_GROUP_get0_order(group), s);
        ECDSA_SIG* other = ECDSA_SIG_new();
        ECDSA_SIG_set0(other, BN_dup(r), n_minus_s);
        unsigned char* der = NULL;
        int len = i2d_ECDSA_SIG(other, &der);
        if (len > 0 && (size_t)len <= room) {
            fprintf(stderr, "shim: signature (r, s) of %zu bytes replaced by (r, n - s) of %d bytes\n", *siglen, len);
            memcpy(sig, der, len);
            *siglen = len;
        }
        OPENSSL_free(der);
        ECDSA_SIG_free(e);
        ECDSA_SIG_free(other);
        EC_GROUP_free(group);
    }
    return ok;
}

unsigned char* EVP_Q_mac(OSSL_LIB_CTX* libctx, const char* name, const char* propq, const char* subalg,
                         const OSSL_PARAM* params, const void* key, size_t keylen, const unsigned char* data,
                         size_t datalen, unsigned char* out, size_t outsize, size_t* outlen) {
    static int calls = 0;
    typedef unsigned char* (*mac_fn)(OSSL_LIB_CTX*, const char*, const char*, const char*, const OSSL_PARAM*,
                                     const void*, size_t, const unsigned char*, size_t, unsigned char*, size_t, size_t*);
    mac_fn real = (mac_fn)dlsym(RTLD_NEXT, "EVP_Q_mac");
    unsigned char* mac = real(libctx, name, propq, subalg, params, key, keylen, data, datalen, out, outsize, outlen);
    if (mac == NULL || outlen == NULL || *outlen == 0) return mac;
    calls++;
    if ((shim("fin") && calls == 1) || (shim("fin2") && calls == 2)) {
        fprintf(stderr, "shim: last byte of HMAC %d flipped: %02x -> %02x\n", calls, mac[*outlen - 1],
                mac[*outlen - 1] ^ 0xff);
        mac[*outlen - 1] ^= 0xff;
    }
    if (shim("finlen") && calls == 1) {
        *outlen -= 1;
        fprintf(stderr, "shim: HMAC 1 cut to %zu bytes\n", *outlen);
    }
    return mac;
}

int EVP_CipherUpdate(EVP_CIPHER_CTX* ctx, unsigned char* out, int* outl, const unsigned char* in, int inl) {
    static int done = 0;
    int (*real)(EVP_CIPHER_CTX*, unsigned char*, int*, const unsigned char*, int) =
        (int (*)(EVP_CIPHER_CTX*, unsigned char*, int*, const unsigned char*, int))dlsym(RTLD_NEXT, "EVP_CipherUpdate");
    const char *type = getenv("SHIM_TYPE"), *at = getenv("SHIM_AT"), *mask = getenv("SHIM_XOR");
    // the plaintext of a TLS 1.3 record ends with its real content type, 22 for handshake
    if (!shim("edit") || done || !type || !at || !mask || out == NULL || in == NULL || inl < 2 ||
        !EVP_CIPHER_CTX_is_encrypting(ctx) || in[inl - 1] != 22 || in[0] != atoi(type))
        return real(ctx, out, outl, in, inl);
    int start = atoi(at), n = (int)strlen(mask) / 2;
    if (start + n > inl - 1) return real(ctx, out, outl, in, inl);
    unsigned char* copy = malloc(inl);
    memcpy(copy, in, inl);
    fprintf(stderr, "shim: message type %d, bytes %d..%d:", in[0], start, start + n - 1);
    for (int i = 0; i < n; i++) fprintf(stderr, " %02x", in[start + i]);
    fprintf(stderr, " ->");
    for (int i = 0; i < n; i++) {
        unsigned int x = 0;
        sscanf(mask + 2 * i, "%2x", &x);
        copy[start + i] ^= x;
        fprintf(stderr, " %02x", copy[start + i]);
    }
    fprintf(stderr, "\n");
    done = 1;
    int ok = real(ctx, out, outl, copy, inl);
    free(copy);
    return ok;
}
```

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh, two more certificates
# for www.example.net under Example Issuing CA 1, for an ECDSA P-384 key and
# for an RSA-2048 key (also saved in DER), a good OCSP response for the
# ECDSA certificate from Example Issuing CA 1, and a serverinfo file that
# gives the leaf's entry an empty extension 18 (signed_certificate_timestamp)
# when the client asks for it. The web server runs openssl
# s_server with shim.so preloaded, which spoils one value of the server's
# flight, each time another (SHIM). First the laptop fetches the page with
# curl -v: the lab prints curl's result, the alerts curl sent (OUT) or
# received (IN), and what the shim printed in the server. Frames go to
# bad_NAME.pcap, curl's secrets to bad_NAME.keys. Then the laptop connects
# with openssl s_client while the shim edits one field of one message
# (SHIM=edit): the lab prints the alert the client sent, the reason OpenSSL
# gave, and what the shim printed. Needs no root:
#   unshare --user --map-root-user --net --mount bash bad.sh
. ./office.sh
. ./tlsnet.sh
lab=$PWD
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-384 -out /run/tls/www_p384.key
openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 -out /run/tls/www_rsa.key 2> /dev/null
for k in www_p384 www_rsa; do
    sign $k issuing "/CN=www.example.net" 90 \
        'basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:www.example.net\n'
    openssl x509 -in /run/tls/$k.pem -outform DER -out /run/tls/$k.der
done
cd /run/tls                                   # the OCSP response: good, signed by the issuing CA
serial=$(openssl x509 -in www.pem -noout -serial | cut -d= -f2)
expiry=$(date -u -d "$(openssl x509 -in www.pem -noout -enddate | cut -d= -f2)" +%y%m%d%H%M%SZ)
openssl ocsp -issuer issuing.pem -cert www.pem -no_nonce -reqout request.der
printf 'V\t%s\t\t%s\tunknown\t/CN=www.example.net\n' $expiry $serial > index.txt
openssl ocsp -index index.txt -CA issuing.pem -rsigner issuing.pem -rkey issuing.key -reqin request.der \
    -respout good.der -ndays 7 > /dev/null 2>&1
{
    echo "-----BEGIN SERVERINFOV2 FOR www.example.net-----"
    printf '00001080001200020000' | xxd -r -p | base64 -w 64   # ClientHello and Certificate, type 18, 2 bytes 00 00
    echo "-----END SERVERINFOV2 FOR www.example.net-----"
} > sct18.pem
cd - > /dev/null
leaf=$(openssl x509 -in /run/tls/www.pem -outform DER | wc -c)   # bytes of the leaf's DER
ecdsa="-cert /run/tls/www.pem -key /run/tls/www.key -cert_chain /run/tls/issuing.pem"
rsa="-cert /run/tls/www_rsa.pem -key /run/tls/www_rsa.key -cert_chain /run/tls/issuing.pem"
serve() {                                     # serve ENV S_SERVER_OPTIONS: s_server with shim.so and ENV
    (cd /run/tls/htdocs && exec ip netns exec web env $1 LD_PRELOAD=$lab/shim.so openssl s_server -accept 443 -WWW \
        -quiet "${@:2}") > /run/tls/server.log 2>&1 &
    server=$!
    until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
}
fetch() {                                     # fetch NAME ENV: curl -v against the ECDSA server, captured
    echo "== bad_$1: $2"
    serve "$2" $ecdsa
    ./capture laptop:eth0 600 bad_$1.pcap & capture=$!
    sleep 0.2
    : > bad_$1.keys                           # curl appends to its key log
    SSLKEYLOGFILE=bad_$1.keys https https://www.example.net/index.html -Sv -o /dev/null -w 'HTTP %{http_code}\n' 2>&1 |
        sed -n -e 's/^\* \(TLSv1.[23] ([A-Z]*), TLS alert, .*\) ([0-9]*):$/   curl: \1/p' \
            -e 's/^curl: (\([0-9]*\)) \(.*\)/   curl exit \1: \2/p' -e 's/^\(HTTP [0-9]*\)$/   curl: \1/p'
    wait $capture
    tls_stop
    sed -n 's/^shim: /   server, shim: /p' /run/tls/server.log
}
connect() {                                   # connect NAME ENV S_CLIENT_OPTIONS S_SERVER_OPTIONS: s_client
    echo "== bad_$1: $2"
    serve "$2" "${@:4}"
    sleep 0.3 | ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile /run/tls/root.pem $3 -msg 2>&1 |
        sed -n -e 's/^>>> TLS 1.[0-3], Alert \[length 0002\], \(.*\)/   client: sent alert \1/p' \
            -e 's/^.*:error:[0-9A-F]*:SSL routines:\([^:]*\):\([^:]*\):[^:]*\/\([^/:]*\):\([0-9]*\):.*/   client: \1: \2 (\3 line \4)/p'
    tls_stop
    sed -n 's/^shim: /   server, shim: /p' /run/tls/server.log
}
fetch none SHIM=none
fetch cert SHIM=cert
fetch certlen SHIM=certlen
fetch p384 "SHIM=swap SHIM_DER=/run/tls/www_p384.der"
fetch rsa "SHIM=swap SHIM_DER=/run/tls/www_rsa.der"
fetch cv SHIM=cv
fetch highs SHIM=highs
fetch fin SHIM=fin
fetch finlen SHIM=finlen
edit="SHIM=edit SHIM_TYPE"
connect context "$edit=11 SHIM_AT=4 SHIM_XOR=01" '' $ecdsa
connect list "$edit=11 SHIM_AT=7 SHIM_XOR=01" '' $ecdsa
connect extlen "$edit=11 SHIM_AT=$((11 + leaf + 1)) SHIM_XOR=04" '' $ecdsa
connect unsolicited "$edit=11 SHIM_AT=$((11 + leaf + 3)) SHIM_XOR=17" '-serverinfo 18' $ecdsa -serverinfo /run/tls/sct18.pem
connect status "$edit=11 SHIM_AT=$((11 + leaf + 6)) SHIM_XOR=03" -status $ecdsa -status_file /run/tls/good.der
connect ocsplen "$edit=11 SHIM_AT=$((11 + leaf + 9)) SHIM_XOR=01" -status $ecdsa -status_file /run/tls/good.der
connect sct "$edit=11 SHIM_AT=$((11 + leaf + 3)) SHIM_XOR=17" -status $ecdsa -status_file /run/tls/good.der
connect pkcs1 "$edit=15 SHIM_AT=4 SHIM_XOR=0c05" '' $rsa
connect scheme "$edit=15 SHIM_AT=5 SHIM_XOR=01" '-sigalgs rsa_pss_rsae_sha256' $rsa
connect siglen "$edit=15 SHIM_AT=6 SHIM_XOR=01" '' $ecdsa
connect boundary "$edit=20 SHIM_AT=3 SHIM_XOR=1c" '' $ecdsa
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -shared -fPIC -O2 -Wall -Wextra shim.c -o shim.so -ldl -lcrypto
unshare --user --map-root-user --net --mount bash bad.sh
# -> == bad_none: SHIM=none
# ->    curl: TLSv1.3 (IN), TLS alert, close notify
# ->    curl: TLSv1.3 (OUT), TLS alert, close notify
# ->    curl: HTTP 200
# -> == bad_cert: SHIM=cert
# ->    curl: TLSv1.3 (OUT), TLS alert, bad certificate
# ->    curl exit 35: error:068000A8:asn1 encoding routines::wrong tag
# ->    curl: HTTP 000
# ->    server, shim: first byte of the leaf flipped: 30 -> cf
# -> == bad_certlen: SHIM=certlen
# ->    curl: TLSv1.3 (OUT), TLS alert, decode error
# ->    curl exit 35: error:0A000087:SSL routines::cert length mismatch
# ->    curl: HTTP 000
# ->    server, shim: cert_data of the leaf: its 517 bytes of DER, then one byte 00
# -> == bad_p384: SHIM=swap SHIM_DER=/run/tls/www_p384.der
# ->    curl: TLSv1.3 (OUT), TLS alert, illegal parameter
# ->    curl exit 35: error:0A00017A:SSL routines::wrong curve
# ->    curl: HTTP 000
# ->    server, shim: leaf replaced by the 532 bytes of /run/tls/www_p384.der
# -> == bad_rsa: SHIM=swap SHIM_DER=/run/tls/www_rsa.der
# ->    curl: TLSv1.3 (OUT), TLS alert, illegal parameter
# ->    curl exit 35: error:0A000172:SSL routines::wrong signature type
# ->    curl: HTTP 000
# ->    server, shim: leaf replaced by the 705 bytes of /run/tls/www_rsa.der
# -> == bad_cv: SHIM=cv
# ->    curl: TLSv1.3 (OUT), TLS alert, decrypt error
# ->    curl exit 35: error:0A00007B:SSL routines::bad signature
# ->    curl: HTTP 000
# ->    server, shim: last byte of the signature flipped: cd -> 32
# -> == bad_highs: SHIM=highs
# ->    curl: TLSv1.3 (IN), TLS alert, close notify
# ->    curl: TLSv1.3 (OUT), TLS alert, close notify
# ->    curl: HTTP 200
# ->    server, shim: signature (r, s) of 71 bytes replaced by (r, n - s) of 72 bytes
# -> == bad_fin: SHIM=fin
# ->    curl: TLSv1.3 (OUT), TLS alert, decrypt error
# ->    curl exit 35: error:0A000095:SSL routines::digest check failed
# ->    curl: HTTP 000
# ->    server, shim: last byte of HMAC 1 flipped: 4a -> b5
# -> == bad_finlen: SHIM=finlen
# ->    curl: TLSv1.3 (OUT), TLS alert, decode error
# ->    curl exit 35: error:0A00006F:SSL routines::bad digest length
# ->    curl: HTTP 000
# ->    server, shim: HMAC 1 cut to 47 bytes
# -> == bad_context: SHIM=edit SHIM_TYPE=11 SHIM_AT=4 SHIM_XOR=01
# ->    client: sent alert fatal decode_error
# ->    client: tls_process_server_certificate: length mismatch (statem_clnt.c line 1785)
# ->    server, shim: message type 11, bytes 4..4: 00 -> 01
# -> == bad_list: SHIM=edit SHIM_TYPE=11 SHIM_AT=7 SHIM_XOR=01
# ->    client: sent alert fatal decode_error
# ->    client: tls_process_server_certificate: length mismatch (statem_clnt.c line 1785)
# ->    server, shim: message type 11, bytes 7..7: fe -> ff
# -> == bad_extlen: SHIM=edit SHIM_TYPE=11 SHIM_AT=529 SHIM_XOR=04
# ->    client: sent alert fatal decode_error
# ->    client: tls_collect_extensions: bad extension (extensions.c line 581)
# ->    server, shim: message type 11, bytes 529..529: 00 -> 04
# -> == bad_unsolicited: SHIM=edit SHIM_TYPE=11 SHIM_AT=531 SHIM_XOR=17
# ->    client: sent alert fatal unsupported_extension
# ->    client: tls_collect_extensions: unsolicited extension (extensions.c line 625)
# ->    server, shim: message type 11, bytes 531..531: 12 -> 05
# -> == bad_status: SHIM=edit SHIM_TYPE=11 SHIM_AT=534 SHIM_XOR=03
# ->    client: sent alert fatal decode_error
# ->    client: tls_process_cert_status_body: unsupported status type (statem_clnt.c line 2633)
# ->    server, shim: message type 11, bytes 534..534: 01 -> 02
# -> == bad_ocsplen: SHIM=edit SHIM_TYPE=11 SHIM_AT=537 SHIM_XOR=01
# ->    client: sent alert fatal decode_error
# ->    client: tls_process_cert_status_body: length mismatch (statem_clnt.c line 2638)
# ->    server, shim: message type 11, bytes 537..537: 45 -> 44
# -> == bad_sct: SHIM=edit SHIM_TYPE=11 SHIM_AT=531 SHIM_XOR=17
# ->    client: sent alert fatal unsupported_extension
# ->    client: tls_parse_stoc_sct: bad extension (extensions_clnt.c line 1470)
# ->    server, shim: message type 11, bytes 531..531: 05 -> 12
# -> == bad_pkcs1: SHIM=edit SHIM_TYPE=15 SHIM_AT=4 SHIM_XOR=0c05
# ->    client: sent alert fatal illegal_parameter
# ->    client: tls12_check_peer_sigalg: wrong signature type (t1_lib.c line 1491)
# ->    server, shim: message type 15, bytes 4..5: 08 04 -> 04 01
# -> == bad_scheme: SHIM=edit SHIM_TYPE=15 SHIM_AT=5 SHIM_XOR=01
# ->    client: sent alert fatal handshake_failure
# ->    client: tls12_check_peer_sigalg: wrong signature type (t1_lib.c line 1549)
# ->    server, shim: message type 15, bytes 5..5: 04 -> 05
# -> == bad_siglen: SHIM=edit SHIM_TYPE=15 SHIM_AT=6 SHIM_XOR=01
# ->    client: sent alert fatal decode_error
# ->    client: tls_process_cert_verify: length mismatch (statem_lib.c line 479)
# ->    server, shim: message type 15, bytes 6..6: 00 -> 01
# -> == bad_boundary: SHIM=edit SHIM_TYPE=20 SHIM_AT=3 SHIM_XOR=1c
# ->    client: sent alert fatal unexpected_message
# ->    client: tls_process_finished: not on record boundary (statem_lib.c line 808)
# ->    server, shim: message type 20, bytes 3..3: 30 -> 2c
for m in cert certlen p384 rsa cv fin finlen; do echo "bad_$m:"; ./auth cert bad_$m.pcap bad_$m.keys | grep -E 'entry 0: cert_data|offset .*server Finished|sent alert'; done
# -> bad_cert:
# ->    offset  1749  server Finished                 52 bytes
# ->    client sent alert level 2, description 42 bad_certificate, not encrypted
# ->        8  entry 0: cert_data length 517, not a certificate
# -> bad_certlen:
# ->    offset  1750  server Finished                 52 bytes
# ->    client sent alert level 2, description 50 decode_error, not encrypted
# ->        8  entry 0: cert_data length 518, CN www.example.net, EC key prime256v1, DER only 517 bytes
# -> bad_p384:
# ->    offset  1764  server Finished                 52 bytes
# ->    client sent alert level 2, description 47 illegal_parameter, not encrypted
# ->        8  entry 0: cert_data length 532, CN www.example.net, EC key secp384r1
# -> bad_rsa:
# ->    offset  1938  server Finished                 52 bytes
# ->    client sent alert level 2, description 47 illegal_parameter, not encrypted
# ->        8  entry 0: cert_data length 705, CN www.example.net, RSA key 2048 bits
# -> bad_cv:
# ->    offset  1750  server Finished                 52 bytes
# ->    client sent alert level 2, description 51 decrypt_error, not encrypted
# ->        8  entry 0: cert_data length 517, CN www.example.net, EC key prime256v1
# -> bad_fin:
# ->    offset  1750  server Finished                 52 bytes
# ->    client sent alert level 2, description 51 decrypt_error, not encrypted
# ->        8  entry 0: cert_data length 517, CN www.example.net, EC key prime256v1
# -> bad_finlen:
# ->    offset  1748  server Finished                 51 bytes
# ->    client sent alert level 2, description 50 decode_error, not encrypted
# ->        8  entry 0: cert_data length 517, CN www.example.net, EC key prime256v1
./auth cv bad_p384.pcap bad_p384.keys | grep -E 'algorithm|public key|EVP'
# ->        4  algorithm 0x0403 ecdsa_secp256r1_sha256
# ->    public key: leaf of the server Certificate, CN www.example.net, EC key secp384r1
# ->    EVP_DigestVerify: signature does NOT verify
./auth cv bad_highs.pcap bad_highs.keys | grep -E 'signature length|INTEGER|EVP'
# ->        6  signature length 72
# ->       10    02 21: INTEGER r, 33 bytes, first byte 00
# ->       45    02 21: INTEGER s, 33 bytes, first byte 00
# ->    EVP_DigestVerify: signature OK
./auth finished bad_fin.pcap bad_fin.keys | grep -E '^==|computed|on the wire|^   same|DIFFERENT'
# -> == server Finished, 52 bytes; offset, field
# ->      computed:    04f307e4fbe5fce21686ee168fd48c04ff3636818569542b1359c0c636fb57dde6698870debe649e0e25158d13be7e4a
# ->      on the wire: 04f307e4fbe5fce21686ee168fd48c04ff3636818569542b1359c0c636fb57dde6698870debe649e0e25158d13be7eb5
# ->    DIFFERENT
```

</details>

<div align="center">

| Lần chạy | Server làm sai | Alert client gửi | Lý do OpenSSL in ra | Bước kiểm |
|:---|:---|:---|:---|:---|
| `bad_none` | Không gì | `close_notify` | | Mốc so sánh, HTTP 200 |
| `bad_cert` | Byte đầu DER của leaf | `bad_certificate` (42) | `asn1 encoding routines::wrong tag` | Parse `cert_data` (mục 2.2) |
| `bad_certlen` | `cert_data` dài hơn DER của leaf 1 byte | `decode_error` (50) | `cert length mismatch` | Độ dài `cert_data` (mục 2.2) |
| `bad_p384` | Leaf có khóa P-384, chữ ký vẫn `ecdsa_secp256r1_sha256` bằng khóa P-256 | `illegal_parameter` (47) | `wrong curve` | `algorithm` hợp với đường cong của leaf (mục 3.1) |
| `bad_rsa` | Leaf có khóa RSA-2048, chữ ký vẫn là ECDSA | `illegal_parameter` (47) | `wrong signature type` | `algorithm` hợp với loại khóa của leaf (mục 3.1) |
| `bad_cv` | Byte cuối của chữ ký | `decrypt_error` (51) | `bad signature` | Chữ ký CertificateVerify (mục 3.1) |
| `bad_highs` | Chữ ký $(r, s)$ thành $(r, n - s)$ | `close_notify` | | Không bước nào bắt, HTTP 200 |
| `bad_fin` | Byte cuối của `verify_data` của server | `decrypt_error` (51) | `digest check failed` | `verify_data` (mục 4.1) |
| `bad_finlen` | `verify_data` của server ngắn đi 1 byte | `decode_error` (50) | `bad digest length` | Độ dài Finished (mục 4.1) |
| `bad_context` | Độ dài `certificate_request_context` `00` thành `01` | `decode_error` (50) | `length mismatch` | Context rỗng (mục 2.2) |
| `bad_list` | Byte thấp của độ dài `certificate_list` | `decode_error` (50) | `length mismatch` | Độ dài `certificate_list` (mục 2.2) |
| `bad_extlen` | Độ dài `extensions` của entry 0 `00 00` thành `00 04` | `decode_error` (50) | `bad extension` | Độ dài `extensions` (mục 2.2) |
| `bad_unsolicited` | Loại extension 18 thành 5, client chỉ gửi loại 18 | `unsupported_extension` (110) | `unsolicited extension` | Extension mà client chưa gửi (mục 2.2) |
| `bad_status` | `status_type` `01` thành `02` | `decode_error` (50) | `unsupported status type` | `status_type` (mục 2.3) |
| `bad_ocsplen` | Byte thấp của độ dài `OCSPResponse` | `decode_error` (50) | `length mismatch` | Độ dài `OCSPResponse` (mục 2.3) |
| `bad_sct` | Loại extension 5 thành 18 | `unsupported_extension` (110) | `bad extension` | SCT mà client chưa bật kiểm (mục 2.3) |
| `bad_pkcs1` | `algorithm` `08 04` thành `04 01` (`rsa_pkcs1_sha256`) | `illegal_parameter` (47) | `wrong signature type` | Bước 2 của quy tắc kiểm `algorithm` (mục 3.1) |
| `bad_scheme` | `algorithm` `08 04` thành `08 05`, client chỉ gửi `08 04` | `handshake_failure` (40) | `wrong signature type` | Bước 4 của quy tắc kiểm `algorithm` (mục 3.1) |
| `bad_siglen` | Byte cao của độ dài chữ ký `00` thành `01` | `decode_error` (50) | `length mismatch` | Độ dài chữ ký (mục 3.1) |
| `bad_boundary` | Độ dài trong header handshake của Finished 48 thành 44 | `unexpected_message` (10) | `not on record boundary` | Finished kết thúc record (mục 4.1) |

</div>

- **Alert của client là bản rõ.** Chương trình thấy mọi alert của client trong capture là record không mã hóa (`not encrypted`). Đó là cơ chế ở mục 5.1: client chưa đổi khóa ghi khi nó từ chối flight của server.
- **Byte đầu DER của leaf là tag SEQUENCE `0x30`.** Shim đảo nó thành `cf`, nên DER không parse được, và chính chương trình cũng in `not a certificate`.
- **`bad_certlen` để DER nguyên vẹn.** Chương trình đọc được leaf từ 517 byte đầu, nhưng `cert_data` dài 518 byte. Client so điểm kết thúc của DER với độ dài `cert_data` và gửi `decode_error`.
- **`bad_p384` và `bad_rsa` qua được bước kiểm chuỗi.** Leaf mới là chứng chỉ hợp lệ cho www.example.net, nên curl kiểm chuỗi xong mới tới CertificateVerify. Chương trình cũng thấy `algorithm 0x0403` đi với leaf P-384, và chữ ký không kiểm được bằng khóa của leaf đó.
- **`verify_data` trên dây chỉ khác giá trị tự tính ở byte cuối**, `4a` thành `b5`, đúng byte mà shim in ra. Với `bad_finlen`, Finished của server chỉ còn 51 byte, tức `verify_data` 47 byte.
- **OpenSSL client chấp nhận chữ ký $(r, n - s)$.** Shim thay chữ ký 71 byte bằng chữ ký 72 byte, và chương trình thấy đúng chữ ký 72 byte đó trên dây, kiểm được bằng khóa của leaf. Ở lần chạy này s gốc dài 32 byte, còn $n - s$ có bit cao nhất bằng 1, nên DER thêm byte `00` và nó dài 33 byte. Chữ ký vì vậy dài thêm 1 byte, ngược với ca ở mục 4.2, nơi s gốc dài 33 byte và chữ ký ngắn đi 1 byte (quy tắc độ dài ở mục 3.1). Chính server đổi chữ ký trước khi băm nó vào transcript, nên hai bên thấy cùng transcript, Finished khớp, và handshake xong. Ở mục 4.2, chữ ký chỉ đổi trong transcript của một bên, nên Finished sai. Kẻ ở giữa không có khóa thì không tạo được ca đó trên đường, vì tag AEAD bắt việc sửa record trước (mục 5.3).
- **Ba lần sửa Certificate dừng ở bước parse.** Độ dài context `01` làm context chứa 1 byte, trái quy tắc context của server phải rỗng. Độ dài `certificate_list` lệch 1 byte thì không khớp phần còn lại. Cả hai cho `length mismatch` ở [statem_clnt.c dòng 1785](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1785). Độ dài `extensions` thành 4 làm client đọc 4 byte đầu của entry 1 như một extension hỏng, và [extensions.c dòng 579-583](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L579-L583) báo `bad extension`.
- **Hai lần đổi loại extension dừng ở hai bước kiểm khác nhau.** `bad_unsolicited` đổi loại 18 thành 5, khi client chỉ gửi loại 18 bằng `-serverinfo 18`. Client chưa gửi `status_request`, nên bước kiểm chung ở [extensions.c dòng 612-627](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L612-L627) gửi `unsupported_extension`. `bad_sct` đổi loại 5 thành 18, khi client chỉ hỏi `status_request` và không bật kiểm CT. Bước kiểm chung bỏ qua loại 18, vì SCT có thể đến từ custom extension. Bước kiểm riêng của SCT ở [extensions_clnt.c dòng 1467-1471](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L1467-L1471) không thấy custom extension nào cho nó, và cũng gửi `unsupported_extension`.
- **`bad_pkcs1` và `bad_scheme` dùng server RSA-2048.** `rsa_pkcs1_sha256` có trong danh sách mặc định của client, nhưng bị từ chối ở bước 2 vì TLS 1.3 chỉ cho RSA-PSS. `rsa_pss_rsae_sha384` hợp với khóa RSA, nhưng client chỉ gửi `rsa_pss_rsae_sha256`, nên nó bị từ chối ở bước 4, với alert khác.
- **Độ dài chữ ký chỉ bị kiểm là không vượt phần còn lại.** Byte cao `01` làm độ dài tăng thêm 256 byte, vượt xa phần còn lại của thông điệp, nên client dừng ở [statem_lib.c dòng 479](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L479).
- **`bad_boundary` dừng sớm hơn `bad_finlen`.** Finished có độ dài 44 thì 4 byte cuối của record còn thừa sau nó. Bước kiểm ranh giới record ở [statem_lib.c dòng 807-810](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L807-L810) chạy trước bước kiểm độ dài ở dòng 821-823, nên client gửi `unexpected_message` chứ không phải `decode_error`.

## 5. Sửa thông điệp trên đường

Lab của mục này dùng relay `mitm` chạy trên router, mã ở [server-hello.md](../server-hello/server-hello.md) mục 5.3. Relay nhận kết nối của laptop tới port 443, mở kết nối riêng tới web server, và chép byte hai chiều. Nó sửa được byte trong record đầu tiên của client, và trong lần đọc đầu tiên từ phía server, gồm ít nhất cả record ServerHello. Relay không giữ khóa nào.

### 5.1. Đảo một byte của ClientHello

Lab dưới đây cho laptop tải trang qua relay bằng curl hai lần. Lần đầu relay đảo byte 11 của record đầu của client, tức byte đầu của random trong ClientHello (byte 6 của ClientHello, mục 3.3). Lần sau relay đảo byte 2 của record đó, byte thấp của `legacy_record_version` trong header record, một byte nằm ngoài transcript. Mục 5.3 giải thích vì sao lần này vẫn cho HTTP 200. Server ghi mọi thông điệp TLS nó gửi và nhận bằng `-msg`, và ghi secret của nó ra key log riêng. Lab bắt frame ở cả laptop lẫn web server. Tám lần đảo sau đó, với `s_client` làm client, được bàn ở mục 5.3.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh, and the on-path relay
# mitm on the router. First the laptop fetches the page with curl -v through
# the relay twice: the relay flips the 8 bits of byte 11 of the client's
# first record, the first byte of ClientHello.random, then of byte 2, the low
# byte of the legacy version in the record header. Each time the lab prints
# curl's result and the alerts curl sent (OUT) or received (IN), the alerts
# in the server's message log (s_server -msg), and the client random and
# server handshake traffic secret of both key logs. Frames are captured on
# the laptop and on the web server: flipN_laptop.pcap, flipN_web.pcap, with
# flipN.keys from curl and flipN_server.keys from the server. Then eight
# more flips, with openssl s_client -msg as the client: one byte of the
# session ID in the ClientHello, and seven bytes the server sends after
# ServerHello. The lab prints the alert the client sent and the reason
# OpenSSL gave.
# Needs no root:
#   unshare --user --map-root-user --net --mount bash flip.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
ip netns exec router iptables -t nat -I PREROUTING -i eth0 -p tcp --dport 443 -j REDIRECT --to-ports 8443
relay() {                                     # relay EDITS: start mitm on the router
    ip netns exec router ./mitm 198.51.100.10 "$@" > /run/tls/mitm.log & relay=$!
    until ip netns exec router ss -ltn | grep -q ':8443 '; do sleep 0.05; done
}
for at in 11 2; do
    echo "== flip $at, curl"
    : > flip$at.keys                          # curl and s_server append to their key logs
    : > flip${at}_server.keys
    tls_server -msg -msgfile /run/tls/server.msg -keylogfile $PWD/flip${at}_server.keys
    relay flip $at
    ./capture laptop:eth0 600 flip${at}_laptop.pcap & laptop=$!
    ./capture web:eth0 600 flip${at}_web.pcap & web=$!
    sleep 0.2
    SSLKEYLOGFILE=flip$at.keys https https://www.example.net/index.html -Sv -o /dev/null -w 'HTTP %{http_code}\n' 2>&1 |
        sed -n -e 's/^\* \(TLSv1.[23] ([A-Z]*), TLS alert, .*\) ([0-9]*):$/   curl: \1/p' \
            -e 's/^curl: (\([0-9]*\)) \(.*\)/   curl exit \1: \2/p' -e 's/^\(HTTP [0-9]*\)$/   curl: \1/p'
    wait $laptop $web
    sed 's/^/   relay: /' /run/tls/mitm.log
    sed -n 's/^\([<>]\{3\}\) TLS 1.[0-3], Alert \[length 0002\], \(.*\)/   server: \1 alert \2/p' /run/tls/server.msg
    kill $relay
    tls_stop
    awk '$1 == "SERVER_HANDSHAKE_TRAFFIC_SECRET" { printf "   %-18s client random %s...  %s %s...\n",
        FILENAME, substr($2, 1, 8), $1, substr($3, 1, 16) }' flip$at.keys flip${at}_server.keys
done
tls_server
attack() {                                    # attack CASE EDITS: s_client through the relay
    echo "== $2 $3, s_client: $1"
    relay "${@:2}"
    sleep 0.3 | ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile /run/tls/root.pem -msg 2>&1 |
        sed -n -e 's/^>>> TLS 1.[0-3], Alert \[length 0002\], \(.*\)/   client: sent alert \1/p' \
            -e 's/^.*:error:[0-9A-F]*:SSL routines:\([^:]*\):\([^:]*\):[^:]*\/\([^/:]*\):\([0-9]*\):.*/   client: \1: \2 (\3 line \4)/p'
    kill $relay
    wait $relay 2> /dev/null || true
    sed 's/^/   relay: /' /run/tls/mitm.log
}
attack "first byte of legacy_session_id" flip 44
attack "change_cipher_spec byte 01" flip-reply 132
attack "type of the first encrypted record" flip-reply 133
attack "its legacy_record_version, high byte" flip-reply 134
attack "its legacy_record_version, low byte" flip-reply 135
attack "its length, high byte" flip-reply 136
attack "its length, low byte" flip-reply 137
attack "one byte of its encrypted content" flip-reply 140
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra mitm.cpp -o mitm
unshare --user --map-root-user --net --mount bash flip.sh
# -> == flip 11, curl
# ->    curl: TLSv1.3 (OUT), TLS alert, bad record mac
# ->    curl exit 35: error:0A000119:SSL routines::decryption failed or bad record mac
# ->    curl: HTTP 000
# ->    relay: flip byte 11 of the first record: 29 -> d6
# ->    server: <<< alert fatal bad_record_mac
# ->    flip11.keys        client random 2951ac70...  SERVER_HANDSHAKE_TRAFFIC_SECRET 4d9ce46bfa172e1e...
# ->    flip11_server.keys client random d651ac70...  SERVER_HANDSHAKE_TRAFFIC_SECRET 94e8eeef983bf016...
# -> == flip 2, curl
# ->    curl: TLSv1.3 (IN), TLS alert, close notify
# ->    curl: TLSv1.3 (OUT), TLS alert, close notify
# ->    curl: HTTP 200
# ->    relay: flip byte 2 of the first record: 01 -> fe
# ->    server: >>> alert warning close_notify
# ->    server: <<< alert warning close_notify
# ->    flip2.keys         client random bb8f733a...  SERVER_HANDSHAKE_TRAFFIC_SECRET d5a3cce996ef733a...
# ->    flip2_server.keys  client random bb8f733a...  SERVER_HANDSHAKE_TRAFFIC_SECRET d5a3cce996ef733a...
# -> == flip 44, s_client: first byte of legacy_session_id
# ->    client: sent alert fatal illegal_parameter
# ->    client: tls_process_server_hello: invalid session id (statem_clnt.c line 1467)
# ->    relay: flip byte 44 of the first record: 59 -> a6
# -> == flip-reply 132, s_client: change_cipher_spec byte 01
# ->    client: sent alert fatal illegal_parameter
# ->    client: ssl3_get_record: invalid ccs message (ssl3_record.c line 499)
# ->    relay: flip byte 132 of the server's first bytes: 01 -> fe
# -> == flip-reply 133, s_client: type of the first encrypted record
# ->    client: sent alert fatal unexpected_message
# ->    client: ssl3_get_record: bad record type (ssl3_record.c line 371)
# ->    relay: flip byte 133 of the server's first bytes: 17 -> e8
# -> == flip-reply 134, s_client: its legacy_record_version, high byte
# ->    client: sent alert fatal protocol_version
# ->    client: ssl3_get_record: wrong version number (ssl3_record.c line 358)
# ->    relay: flip byte 134 of the server's first bytes: 03 -> fc
# -> == flip-reply 135, s_client: its legacy_record_version, low byte
# ->    client: sent alert fatal decode_error
# ->    client: ssl3_get_record: wrong version number (ssl3_record.c line 376)
# ->    relay: flip byte 135 of the server's first bytes: 03 -> fc
# -> == flip-reply 136, s_client: its length, high byte
# ->    client: sent alert fatal record_overflow
# ->    client: ssl3_get_record: packet length too long (ssl3_record.c line 384)
# ->    relay: flip byte 136 of the server's first bytes: 00 -> ff
# -> == flip-reply 137, s_client: its length, low byte
# ->    client: sent alert fatal bad_record_mac
# ->    client: ssl3_get_record: decryption failed or bad record mac (ssl3_record.c line 613)
# ->    relay: flip byte 137 of the server's first bytes: 17 -> e8
# -> == flip-reply 140, s_client: one byte of its encrypted content
# ->    client: sent alert fatal bad_record_mac
# ->    client: ssl3_get_record: decryption failed or bad record mac (ssl3_record.c line 613)
# ->    relay: flip byte 140 of the server's first bytes: d6 -> 29
```

</details>

Chương trình ở mục 2.1 đọc capture của mỗi bên bằng key log của chính bên đó. Phía laptop dùng key log của curl, phía web server dùng key log của `s_server`:

<details>
<summary>Output</summary>

```bash
./auth cert flip11_laptop.pcap flip11.keys | sed '/^== server flight/,$d'
# -> == handshake messages in transcript order
# ->    offset     0  client ClientHello             512 bytes
# ->    offset   512  server ServerHello             122 bytes
# ->    server record 0 under the server handshake key: tag does not match
# ->    server record 1 under the server handshake key: tag does not match
# ->    server record 2 under the server handshake key: tag does not match
# ->    server record 3 under the server handshake key: tag does not match
# ->    client sent alert level 2, description 20 bad_record_mac, not encrypted
./auth cert flip11_web.pcap flip11_server.keys | sed '/^== server flight/,$d'
# -> == handshake messages in transcript order
# ->    offset     0  client ClientHello             512 bytes
# ->    offset   512  server ServerHello             122 bytes
# ->    offset   634  server EncryptedExtensions       6 bytes
# ->    offset   640  server Certificate            1030 bytes
# ->    offset  1670  server CertificateVerify        78 bytes
# ->    offset  1748  server Finished                 52 bytes
# ->    client sent alert level 2, description 20 bad_record_mac, not encrypted
```

</details>

<div align="center">

| Bên | Thấy gì | Alert |
|:---|:---|:---|
| Client (curl) | ServerHello đọc được. Bốn record mã hóa của server đều sai tag | Gửi `bad_record_mac` (20), dạng bản rõ |
| Server (`s_server`) | Một ClientHello hợp lệ với random khác. Handshake của nó không có lỗi nào | Không gửi alert, chỉ nhận `bad_record_mac` |

</div>

- **Hai bên thấy hai ClientHello khác nhau.** Cột random của hai key log là `2951ac70...` ở client và `d651ac70...` ở server: byte đầu `29` đã thành `d6`, đúng như relay in ra.
- **Hai bên ra hai server handshake traffic secret khác nhau**, `4d9ce46b...` và `94e8eeef...`, dù relay không đụng tới khóa ECDHE trong `key_share`.
- **Handshake của client dừng ngay ở record mã hóa đầu tiên.** Record 0 của server, chứa EncryptedExtensions, sai tag dưới server handshake key mà client tự tính ra. Client không bao giờ đọc tới Certificate, CertificateVerify hay Finished. curl báo lỗi 35 `decryption failed or bad record mac`.
- **Dưới server handshake key mà server tự tính, cả flight của server đều hợp lệ.** Capture phía web server giải mã được EncryptedExtensions, Certificate, CertificateVerify và Finished.
- **Alert của client là bản rõ.** Sau ServerHello, OpenSSL client chỉ đổi khóa đọc sang khóa handshake ([statem_clnt.c dòng 1692-1698](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1692-L1698)). Khóa ghi chỉ đổi khi client sắp gửi Certificate ([statem_clnt.c dòng 3514-3517](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L3514-L3517)) hay Finished của nó ([statem_lib.c dòng 578-582](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L578-L582)). [RFC 8446 phụ lục A.1](https://www.rfc-editor.org/rfc/rfc8446#appendix-A.1) ghi nhận client có thể gửi alert như vậy dạng bản rõ, và khuyên client đổi sang khóa handshake trước nếu được.
- **Server đọc được alert đó.** Sau khi gửi ServerHello, server chưa biết record kế tiếp của client là alert bản rõ hay record mã hóa, nên tạm nhận alert bản rõ ([statem_srvr.c dòng 908-913](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L908-L913)). `s_server` vì vậy in được lý do: `<<< alert fatal bad_record_mac`.

### 5.2. Khóa handshake và transcript

Server handshake traffic secret là Derive-Secret của Handshake Secret với transcript từ ClientHello tới ServerHello ([key-schedule.md](../../key-schedule/key-schedule.md) mục 3):

$$
\mathrm{server\_handshake\_traffic\_secret} = \mathrm{DeriveSecret}(\mathrm{HandshakeSecret}, \texttt{"s hs traffic"}, \mathrm{ClientHello} \| \mathrm{ServerHello})
$$

Bí mật ECDHE hai bên vẫn bằng nhau, nên Handshake Secret bằng nhau. Nhưng transcript khác nhau một byte, nên bản băm khác hẳn, và mọi traffic secret, key, IV sinh từ đó đều khác. Server mã hóa EncryptedExtensions bằng một khóa mà client không có. Tag AEAD của record đầu vì vậy sai, và client dừng ở đó ([record.md](../../record/record.md) mục 3).

TLS 1.3 vì vậy xác thực các byte của ClientHello và ServerHello qua chính key schedule, trước cả khi chứng chỉ được kiểm. Mọi thông điệp sau ServerHello thì được AEAD bảo vệ bằng các khóa đó. Sửa một byte của ClientHello hay ServerHello mà bên nhận không kiểm riêng, như random, thì lỗi chỉ lộ ra ở record mã hóa đầu tiên, với `bad_record_mac`. Byte có bước kiểm riêng cũng nằm trong transcript, nhưng lỗi lộ ra sớm hơn, ở chính bước kiểm đó, với alert khác (mục 5.3).

> Trong TLS 1.3, `bad_record_mac` ở record mã hóa đầu tiên nghĩa là bên nhận không giải mã được record đó. Có hai khả năng: hai bên đã tính ra hai khóa handshake khác nhau, như khi ClientHello hay ServerHello bị sửa (mục 5.1), hoặc chính record mã hóa bị sửa trên đường (byte 137 và 140, mục 5.3).

### 5.3. Bước kiểm theo vùng byte

Trong TLS 1.3, mọi thay đổi có tác dụng của kẻ ở giữa không có khóa đều bị bắt trước Finished, ở bước kiểm riêng của trường hay ở tag AEAD. Trong các lần đảo của lab, chỉ byte thấp của phiên bản trong header record bản rõ là sửa được mà không bị bắt, và byte đó không có tác dụng gì. Mục này đi qua các lần đảo đó rồi tóm lại theo vùng byte.

Lần đảo byte 2 ở mục 5.1 cho HTTP 200, và hai key log có cùng random, cùng server handshake traffic secret. Byte 2 thuộc header record, không thuộc transcript ([RFC 8446 mục 4.4.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.1)). [RFC 8446 mục 5.1](https://www.rfc-editor.org/rfc/rfc8446#section-5.1) còn buộc bên nhận bỏ qua `legacy_record_version`. OpenSSL thì vẫn đòi byte cao của trường này là `03`. Ở record đầu tiên, như record ClientHello, nó chỉ kiểm byte đó ([ssl3_record.c dòng 301-362](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L301-L362)), nên `03 01` thành `03 fe` vẫn qua.

Tám lần đảo cuối của lab ở mục 5.1 đếm byte theo hai chiều khác nhau. Byte 44 đếm trong record đầu của client, chiều client tới server. Nó là byte đầu của `legacy_session_id`: 5 byte header record, 4 byte header handshake, 2 byte `legacy_version`, 32 byte random, rồi 1 byte độ dài session ID. Đó là byte 39 của ClientHello. Bảy lần đảo còn lại đếm trong lần đọc đầu từ phía server, chiều server tới client. Record ServerHello chiếm byte 0 tới 126 ($122 + 5$ byte). Record change_cipher_spec chiếm byte 127 tới 132: 5 byte header với loại 20, tức `0x14`, rồi byte nội dung `01` ở byte 132. Record mã hóa đầu tiên bắt đầu ở byte 133. Header của nó gồm loại 23, tức `0x17` (application_data), ở byte 133, phiên bản ở byte 134 và 135, độ dài ở byte 136 và 137. Nội dung mã hóa của EncryptedExtensions bắt đầu từ byte 138.

Header của record mã hóa là dữ liệu kèm theo (additional data) của AEAD ([RFC 8446 mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2)), nên sửa byte nào của header cũng làm tag sai. OpenSSL còn kiểm loại, phiên bản và độ dài của header trước khi giải mã ([dòng 364-397](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L364-L397)). Kiểm loại theo [RFC 8446 mục 5](https://www.rfc-editor.org/rfc/rfc8446#section-5): record có loại mà bên nhận không chờ ở bước đó (unexpected) bị từ chối với `unexpected_message`. Kiểm phiên bản là quy tắc riêng của OpenSSL, khác RFC 8446 mục 5.1: mọi record sau ServerHello phải mang `03 03`. Kiểm độ dài theo RFC 8446 mục 5.2: record dài quá $2^{14} + 256$ byte là `record_overflow`. Năm lần đảo byte 133 tới 137 chạm các bước kiểm này. Ba lần còn lại, byte 44, 132 và 140, rơi vào các bước kiểm khác:

<div align="center">

| Byte bị đảo | Thuộc trường | Alert client gửi | Lý do OpenSSL in ra |
|:---|:---|:---|:---|
| 44 của record đầu của client | byte đầu của `legacy_session_id` | `illegal_parameter` (47) | `invalid session id` ([statem_clnt.c dòng 1467](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1467)) |
| 132 của lần đọc đầu từ server | nội dung của change_cipher_spec, `01` | `illegal_parameter` (47) | `invalid ccs message` ([ssl3_record.c dòng 496-500](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L496-L500)) |
| 133 của lần đọc đầu từ server | loại của record mã hóa, `17` | `unexpected_message` (10) | `bad record type` ([dòng 371](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L371)) |
| 134 của lần đọc đầu từ server | byte cao của `legacy_record_version` | `protocol_version` (70) | `wrong version number` ([dòng 358](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L358)) |
| 135 của lần đọc đầu từ server | byte thấp của `legacy_record_version` | `decode_error` (50) | `wrong version number` ([dòng 376](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L376)) |
| 136 của lần đọc đầu từ server | byte cao của độ dài, `00` | `record_overflow` (22) | `packet length too long` ([dòng 382-386](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L382-L386)) |
| 137 của lần đọc đầu từ server | byte thấp của độ dài, `17` | `bad_record_mac` (20) | `decryption failed or bad record mac` ([dòng 613-614](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L613-L614)) |
| 140 của lần đọc đầu từ server | một byte nội dung mã hóa của EncryptedExtensions | `bad_record_mac` (20) | `decryption failed or bad record mac` ([dòng 613-614](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L613-L614)) |

</div>

- **Session ID có bước kiểm riêng.** Server chép nguyên `legacy_session_id` của ClientHello vào ServerHello ([client-hello.md](../client-hello/client-hello.md) mục 3.3). Client so hai giá trị và gửi `illegal_parameter` ngay sau ServerHello, trước cả record mã hóa đầu tiên.
- **change_cipher_spec có giá trị bắt buộc.** Record này chỉ có để tương thích với middlebox cũ (middlebox compatibility mode). Bên nhận bỏ qua nó khi nó chứa đúng byte `01` ([message.md](../message.md) mục 2 và mục 5). RFC 8446 mục 5 đòi alert `unexpected_message` cho giá trị khác `01`, còn OpenSSL 3.0.2 gửi `illegal_parameter`.
- **Byte cao của độ dài bị bắt trước khi giải mã.** Độ dài thành `0xff17`, tức 65303 byte, dài hơn bộ đệm đọc của OpenSSL, và client gửi `record_overflow`. Record mã hóa dài quá $2^{14} + 256$ byte mà vẫn vừa bộ đệm thì bị bắt ở [dòng 393-397](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L393-L397), và [message.md](../message.md) mục 3.3 có lab cho giới hạn đó.
- **Byte thấp của độ dài lộ ra ở tag AEAD.** Độ dài thành `0x00e8`, tức 232 byte thay vì 23 byte. Client lấy cả byte của các record sau vào record này, nên tag AEAD sai.
- **Mọi byte của header record mã hóa đều bị bắt**, bằng bước kiểm loại, phiên bản, độ dài, hay tag AEAD.

Bảng dưới đi qua từng vùng byte của một handshake TLS 1.3, cùng bước kiểm bắt được khi kẻ ở giữa sửa vùng đó mà không có khóa:

<div align="center">

| Vùng | Ví dụ | Bị bắt ở đâu |
|:---|:---|:---|
| Trường của ClientHello hay ServerHello mà bên nhận kiểm riêng | `legacy_session_id`, cipher suite, nhóm khóa, `supported_versions` | Ngay ở bước kiểm đó, với alert của bước kiểm đó: `illegal_parameter` ở ca byte 44 ở trên, các ca khác ở [server-hello.md](../server-hello/server-hello.md) mục 2.3 và mục 5.4 |
| Trường không có bước kiểm riêng | random, giá trị khóa trong `key_share` | Server handshake traffic secret hai bên khác nhau, record mã hóa đầu tiên sai tag: `bad_record_mac` (mục 5.1) |
| EncryptedExtensions tới Finished | mọi thông điệp sau ServerHello | Tag AEAD của record chứa nó sai: `bad_record_mac` (lần đảo byte 140, [RFC 8446 mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2)) |
| Header của record bản rõ | `legacy_record_version` của ClientHello, ServerHello | Không vào transcript. OpenSSL chỉ đòi byte cao là `03` (lần đảo byte 2) |
| Header của record mã hóa | loại, `legacy_record_version`, độ dài | Bước kiểm loại, phiên bản, độ dài, rồi tag AEAD: `unexpected_message`, `protocol_version`, `decode_error`, `record_overflow`, `bad_record_mac` |
| Record change_cipher_spec | byte `01` | Không vào transcript, nhưng phải là `01`: `illegal_parameter` |

</div>

Trong transcript, không có vùng nào sửa được mà vẫn giữ nguyên khóa handshake và qua được AEAD. Vì vậy lab không dựng được ca Finished của TLS 1.3 sai trên đường. Ca Finished sai ở mục 4.2 do chính chương trình đổi transcript, và ở mục 4.5 do server tự làm sai.

### 5.4. Vai trò của Finished

Finished vẫn cần, vì những việc nó làm ở mục 4 đều nằm ngoài khả năng của AEAD trên từng record ([RFC 8446 mục 2](https://www.rfc-editor.org/rfc/rfc8446#section-2)). Một record giải mã được chỉ cho thấy record đó do người có khóa của chiều đó gửi. Finished thì là giá trị bên nhận tự tính lại trên toàn bộ transcript. Nó vì vậy xác nhận khóa, phủ chính CertificateVerify, và là phần xác thực duy nhất của handshake PSK.

Trong TLS 1.2 ([handshake.md](../../handshake/handshake.md) mục 3), master secret sinh từ pre-master secret và hai random ([RFC 5246 mục 8.1](https://www.rfc-editor.org/rfc/rfc5246#section-8.1)), không từ cả transcript. Kẻ ở giữa đổi các trường khác của ClientHello thì khóa không đổi, và chỉ Finished phát hiện được. Extended master secret buộc master secret vào bản băm transcript tới ClientKeyExchange ([RFC 7627 mục 3](https://www.rfc-editor.org/rfc/rfc7627#section-3) và [mục 4](https://www.rfc-editor.org/rfc/rfc7627#section-4)), giống cách TLS 1.3 dùng transcript cho khóa. Lab dưới đây cho relay đổi chỗ hai cipher suite đầu trong ClientHello TLS 1.2 của `s_client`: `c02c` (TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384) và `c030` (TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384). Server chỉ có chứng chỉ ECDSA, nên vẫn chọn `c02c`. Thay đổi này vì vậy giữ nguyên suite và hai random, và chỉ làm transcript hai bên khác nhau. Với `-tls1_2`, `legacy_session_id` của `s_client` rỗng ([statem_clnt.c dòng 1186-1201](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1186-L1201)), nên danh sách cipher suite bắt đầu ở byte 46 của record: $5 + 4 + 2 + 32 + 1 + 2 = 46$. Lab chạy với cấu hình mặc định, có extended master secret, rồi với một file cấu hình OpenSSL có dòng `Options = -ExtendedMasterSecret`. Server chạy không có `-quiet` để ghi lỗi của nó. Dấu `-` trước tên tùy chọn nghĩa là tắt nó ([ssl_conf.c dòng 169-178](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_conf.c#L169-L178), [dòng 394](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_conf.c#L394)):

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh, and the on-path relay
# mitm on the router. The laptop connects with openssl s_client -tls1_2 -msg
# through the relay, which swaps the first two cipher suites of the
# ClientHello (c02c c030 -> c030 c02c); the two randoms stay as they were.
# Twice: with the client's defaults, which offer extended master secret
# (RFC 7627), then with a configuration that turns it off. The server runs
# without -quiet, so that it logs its errors. The lab prints the cipher suite
# of the ServerHello, the alerts the client received or sent, whether the
# session used extended master secret, and the error the server logged.
# Needs no root:
#   unshare --user --map-root-user --net --mount bash tls12.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
printf 'openssl_conf = init\n[init]\nssl_conf = ssl\n[ssl]\nsystem_default = no_ems\n[no_ems]\nOptions = -ExtendedMasterSecret\n' \
    > /run/tls/no_ems.cnf
ip netns exec router iptables -t nat -I PREROUTING -i eth0 -p tcp --dport 443 -j REDIRECT --to-ports 8443
suite() {                                     # suite: the cipher suite of the ServerHello in an s_client -msg log
    awk '/^<<< .*ServerHello$/ { on = 1; next } /^[<>]/ { on = 0 } on { for (i = 1; i <= NF; i++) b[n++] = $i }
        END { x = "0123456789abcdef"
              s = 39 + 16 * (index(x, substr(b[38], 1, 1)) - 1) + index(x, substr(b[38], 2, 1)) - 1
              print "   ServerHello cipher_suite: " b[s] b[s + 1] }'
}
for conf in '' /run/tls/no_ems.cnf; do
    echo "== TLS 1.2, OPENSSL_CONF=${conf:-(default)}"
    (cd /run/tls/htdocs && exec ip netns exec web openssl s_server -accept 443 -WWW -cert /run/tls/www.pem \
        -key /run/tls/www.key -cert_chain /run/tls/issuing.pem) > /run/tls/server.log 2>&1 &
    server=$!
    until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
    ip netns exec router ./mitm 198.51.100.10 replace c02cc030 c030c02c > /run/tls/mitm.log & relay=$!
    until ip netns exec router ss -ltn | grep -q ':8443 '; do sleep 0.05; done
    sleep 0.3 | ip netns exec laptop env ${conf:+OPENSSL_CONF=$conf} openssl s_client -connect 198.51.100.10:443 \
        -servername www.example.net -CAfile /run/tls/root.pem -tls1_2 -msg > /run/tls/client.log 2>&1 || true
    suite < /run/tls/client.log
    sed -n -e 's/^\([<>]\{3\}\) TLS 1.2, Alert \[length 0002\], \(.*\)/   client: \1 alert \2/p' \
        -e 's/^ *\(Extended master secret: .*\)/   \1/p' /run/tls/client.log
    kill $relay
    wait $relay 2> /dev/null || true
    sed 's/^/   relay: /' /run/tls/mitm.log
    tls_stop
    sed -n 's/^.*:error:[0-9A-F]*:SSL routines:\([^:]*\):\([^:]*\):\([^:]*\):\([0-9]*\).*/   server: \1: \2 (\3 line \4)/p' \
        /run/tls/server.log
done
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash tls12.sh
# -> == TLS 1.2, OPENSSL_CONF=(default)
# ->    ServerHello cipher_suite: c02c
# ->    client: <<< alert fatal bad_record_mac
# ->    Extended master secret: yes
# ->    relay: replace 4 bytes at offset 46 of the first record: c02cc030 -> c030c02c
# ->    server: ssl3_get_record: decryption failed or bad record mac (../ssl/record/ssl3_record.c line 613)
# -> == TLS 1.2, OPENSSL_CONF=/run/tls/no_ems.cnf
# ->    ServerHello cipher_suite: c02c
# ->    client: <<< alert fatal decrypt_error
# ->    Extended master secret: no
# ->    relay: replace 4 bytes at offset 46 of the first record: c02cc030 -> c030c02c
# ->    server: tls_process_finished: digest check failed (../ssl/statem/statem_lib.c line 828)
```

</details>

- **Server vẫn chọn `c02c` ở cả hai lần**, như khi ClientHello không bị đổi. OpenSSL bỏ qua suite có thuật toán xác thực không khớp chứng chỉ nào của server ([s3_lib.c dòng 4261](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L4261), [ssl_lib.c dòng 3619-3623](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c#L3619-L3623)). Hai bên vì vậy dùng cùng suite và cùng hai random.
- **Có extended master secret, server gửi `bad_record_mac`.** Server báo `decryption failed or bad record mac`. Hai bên có hai master secret khác nhau, nên server không giải mã được Finished của client, như TLS 1.3 ở mục 5.1.
- **Không có extended master secret, server gửi `decrypt_error`.** Server báo `digest check failed` ở `tls_process_finished`. Khóa hai bên bằng nhau, nên server giải mã được Finished của client, nhưng `verify_data` không khớp với transcript server đã thấy. Đây là ca Finished bắt được thay đổi trên đường của một kẻ ở giữa không có khóa. OpenSSL bật extended master secret mặc định, nên ca này chỉ xảy ra khi một bên tắt nó.

## 6. Xác thực client

### 6.1. Certificate và CertificateVerify của client

Server đòi chứng chỉ bằng CertificateRequest, gửi sau EncryptedExtensions ([server-hello.md](../server-hello/server-hello.md) mục 7). Client trả lời sau khi kiểm xong Finished của server, bằng các thông điệp liền nhau:

<div align="center">

| Thông điệp | Khác với của server |
|:---|:---|
| Certificate | `certificate_request_context` chép lại từ CertificateRequest, rỗng trong handshake chính |
| CertificateVerify | Context string `TLS 1.3, client CertificateVerify`. Transcript từ ClientHello tới hết Certificate của client, tức gồm cả Finished của server |
| Finished | Base key `client_handshake_traffic_secret`. Transcript tới hết CertificateVerify của client |

</div>

Scheme của chữ ký client phải nằm trong `signature_algorithms` của CertificateRequest ([RFC 8446 mục 4.4.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.3)). Lần cr2 ở [server-hello.md](../server-hello/server-hello.md) mục 7 cho thấy client có khóa ECDSA gửi Certificate rỗng khi server chỉ nhận chữ ký RSA. Lab dưới đây dùng lại cách cấp chứng chỉ client của [certificate.md](../../certificate/certificate.md) mục 8, nhưng lưu capture và key log. Web server bắt buộc client có chứng chỉ dưới Example Root CA (`-Verify 1`). Laptop tải trang bốn lần từ server đó: có chứng chỉ của laptop-17, không có chứng chỉ, rồi hai lần có chứng chỉ mà curl chạy kèm thư viện ở mục 4.5. `SHIM=cv` làm sai chữ ký của client, `SHIM=fin2` làm sai Finished của client. Sau đó server chạy lại, chỉ yêu cầu mà không bắt buộc chứng chỉ (`-verify 1`), và laptop tải trang lần thứ năm, không có chứng chỉ.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The laptop gets a
# certificate for laptop-17 from Example Issuing CA 1. First the web server
# requires a client certificate under Example Root CA (-Verify 1
# -verify_return_error), and the laptop fetches the page with curl four
# times: with that certificate and its chain, with none, and twice more with
# the certificate and shim.so preloaded into curl: SHIM=cv spoils curl's
# CertificateVerify, SHIM=fin2 its Finished. Then the server only requests a
# certificate (-verify 1), and the laptop fetches the page with none. Frames
# go to NAME.pcap, curl's secrets to NAME.keys, NAME being mtls, nocert,
# badcv, badfin and optional. Needs no root:
#   unshare --user --map-root-user --net --mount bash mtls.sh
. ./office.sh
. ./tlsnet.sh
lab=$PWD
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
key laptop
sign laptop issuing "/O=Example Office/CN=laptop-17" 90 \
    'basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=clientAuth\n'
cat /run/tls/laptop.pem /run/tls/issuing.pem > /run/tls/laptop_chain.pem
fetch() {                                     # fetch NAME SHIM [CURL_OPTIONS]: one fetch, captured
    local code=0 http
    ./capture laptop:eth0 600 $1.pcap & capture=$!
    sleep 0.2
    : > $1.keys                               # curl appends to its key log
    http=$(ip netns exec laptop env SHIM=$2 LD_PRELOAD=$lab/shim.so SSLKEYLOGFILE=$1.keys curl -s \
        --cacert /run/tls/root.pem --resolve www.example.net:443:198.51.100.10 https://www.example.net/index.html \
        -sS -o /dev/null -w '%{http_code}' "${@:3}" 2> curl.err) || code=$?
    printf '%-9s %s\n' $1 "$([ $code = 0 ] && echo "HTTP $http" || echo "curl exit $code: $(sed -n 's/^curl: ([0-9]*) //p' curl.err)")"
    sed -n 's/^shim: /          curl, shim: /p' curl.err
    wait $capture
}
tls_server -Verify 1 -verify_return_error -CAfile /run/tls/root.pem
fetch mtls none --cert /run/tls/laptop_chain.pem --key /run/tls/laptop.key
fetch nocert none
fetch badcv cv --cert /run/tls/laptop_chain.pem --key /run/tls/laptop.key
fetch badfin fin2 --cert /run/tls/laptop_chain.pem --key /run/tls/laptop.key
tls_stop
tls_server -verify 1 -verify_return_error -CAfile /run/tls/root.pem
fetch optional none
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash mtls.sh
# -> mtls      HTTP 200
# -> nocert    curl exit 56: OpenSSL SSL_read: error:0A00045C:SSL routines::tlsv13 alert certificate required, errno 0
# -> badcv     curl exit 56: OpenSSL SSL_read: error:0A00041B:SSL routines::tlsv1 alert decrypt error, errno 0
# ->           curl, shim: last byte of the signature flipped: f2 -> 0d
# -> badfin    curl exit 56: OpenSSL SSL_read: error:0A00041B:SSL routines::tlsv1 alert decrypt error, errno 0
# ->           curl, shim: last byte of HMAC 2 flipped: d4 -> 2b
# -> optional  HTTP 200
./auth cert mtls.pcap mtls.keys | sed '/^== server flight/,/^== client Certificate/{/^== client Certificate/!d}'
# -> == handshake messages in transcript order
# ->    offset     0  client ClientHello             512 bytes
# ->    offset   512  server ServerHello             122 bytes
# ->    offset   634  server EncryptedExtensions       6 bytes
# ->    offset   640  server CertificateRequest      118 bytes
# ->    offset   758  server Certificate            1029 bytes
# ->    offset  1787  server CertificateVerify        79 bytes
# ->    offset  1866  server Finished                 52 bytes
# ->    offset  1918  client Certificate            1004 bytes
# ->    offset  2922  client CertificateVerify        80 bytes
# ->    offset  3002  client Finished                 52 bytes
# ->    server sent alert level 1, description 0 close_notify, under the server application key
# ->    client sent alert level 1, description 0 close_notify, under the client application key
# -> == client Certificate, 1004 bytes; offset, field
# ->        0  msg_type 11, length 1000
# ->        4  certificate_request_context length 0
# ->        5  certificate_list length 996
# ->        8  entry 0: cert_data length 491, CN laptop-17, EC key prime256v1
# ->      502  entry 0: extensions length 0
# ->      504  entry 1: cert_data length 495, CN Example Issuing CA 1, EC key prime256v1
# ->     1002  entry 1: extensions length 0
./auth cv mtls.pcap mtls.keys | sed -n '/^== client CertificateVerify/,$p'
# -> == client CertificateVerify, 80 bytes; offset, field
# ->        0  msg_type 15, length 76
# ->        4  algorithm 0x0403 ecdsa_secp256r1_sha256
# ->        6  signature length 72
# ->        8    30 46: SEQUENCE, 70 bytes
# ->       10    02 21: INTEGER r, 33 bytes, first byte 00
# ->       45    02 21: INTEGER s, 33 bytes, first byte 00
# ->    transcript: client ClientHello .. client Certificate, 8 messages, 2922 bytes
# ->    Transcript-Hash (SHA384): 3bb76647b0d46c7241c49eb2380d7c8b...
# ->    signed content, 146 bytes: 64 x 0x20, "TLS 1.3, client CertificateVerify" (33), 0x00, Transcript-Hash (48)
# ->      0000  20 20 20 20 20 20 20 20 20 20 20 20 20 20 20 20  |                |
# ->      0010  20 20 20 20 20 20 20 20 20 20 20 20 20 20 20 20  |                |
# ->      0020  20 20 20 20 20 20 20 20 20 20 20 20 20 20 20 20  |                |
# ->      0030  20 20 20 20 20 20 20 20 20 20 20 20 20 20 20 20  |                |
# ->      0040  54 4c 53 20 31 2e 33 2c 20 63 6c 69 65 6e 74 20  |TLS 1.3, client |
# ->      0050  43 65 72 74 69 66 69 63 61 74 65 56 65 72 69 66  |CertificateVerif|
# ->      0060  79 00 3b b7 66 47 b0 d4 6c 72 41 c4 9e b2 38 0d  |y.;.fG..lrA...8.|
# ->      0070  7c 8b a3 35 84 3c cd af 9a 2c 39 fc 4f b2 1f 55  ||..5.<...,9.O..U|
# ->      0080  30 5c f4 4f 10 3e 9c 38 d8 49 2f 93 96 e9 e0 85  |0\.O.>.8.I/.....|
# ->      0090  ca d2                                            |..|
# ->    public key: leaf of the client Certificate, CN laptop-17, EC key prime256v1
# ->    SHA256 of the signed content: c233bc898cecc33041298251659b2f72afa6acdb708a4745e6cd12e8bca3c3da
# ->    EVP_DigestVerify: signature OK
./auth finished mtls.pcap mtls.keys | sed -n '/^== client Finished/,$p'
# -> == client Finished, 52 bytes; offset, field
# ->        0  msg_type 20, length 48
# ->        4  verify_data, 48 bytes
# ->    transcript: client ClientHello .. client CertificateVerify, 9 messages, 3002 bytes
# ->    base key: CLIENT_HANDSHAKE_TRAFFIC_SECRET of the key log, 48 bytes: 22e3d7123c520eccfc70901e144b55e6...
# ->    HkdfLabel: 00 30 0e 74 6c 73 31 33 20 66 69 6e 69 73 68 65 64 00
# ->    finished_key = HKDF-Expand-Label(base key, "finished", "", 48): 1bdd4b30a447e71dc858f22528f4e338...
# ->    Transcript-Hash (SHA384): ba3620e389035b3a8a854c353e5f4376...
# ->    verify_data = HMAC(finished_key, Transcript-Hash), 48 bytes
# ->      computed:    99823064ab4be377d1e95f5df3285f187e02adff007f874ed1b3ce37261bc39a3dde02356891355247da2a91982b4061
# ->      on the wire: 99823064ab4be377d1e95f5df3285f187e02adff007f874ed1b3ce37261bc39a3dde02356891355247da2a91982b4061
# ->    same bytes
for m in badcv badfin; do echo "$m:"; ./auth cert $m.pcap $m.keys | grep 'sent alert'; done
# -> badcv:
# ->    server sent alert level 2, description 51 decrypt_error, under the server application key
# -> badfin:
# ->    server sent alert level 2, description 51 decrypt_error, under the server application key
```

</details>

- **Transcript có mười thông điệp.** Flight của client bắt đầu ở offset 1918, ngay sau Finished của server, đúng như hình ở mục 4.3.
- **Certificate của client có hai entry**, laptop-17 và Example Issuing CA 1. Context dài 0 byte, bằng context rỗng của CertificateRequest trong handshake chính.
- **Context string của client hiện rõ trong bản dump**, dòng `0040` là `TLS 1.3, client `. Phần còn lại của 146 byte có cùng bố cục như của server.
- **Chữ ký của client phủ cả flight của server.** Transcript của nó gồm 8 thông điệp, 2922 byte, kể cả Finished của server. Khóa công khai của laptop-17 kiểm được chữ ký.
- **Finished của client phủ 9 thông điệp, 3002 byte**, tới hết CertificateVerify của client, và khớp từng byte.

Server kiểm chuỗi của client như [certificate.md](../../certificate/certificate.md) mục 8. Nó kiểm chữ ký và Finished của client bằng cùng các hàm mà client dùng cho server, [`tls_process_cert_verify`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L397) và [`tls_process_finished`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L782). Hai lần tải với thư viện cho thấy server phản ứng thế nào:

- **Server gửi `decrypt_error` ở cả hai ca**, như client ở mục 4.5.
- **Alert đi bằng khóa ứng dụng của server.** Server đã gửi Finished của nó. [RFC 8446 mục 4.4.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.4) buộc mọi record sau Finished dùng khóa ứng dụng, kể cả alert trả lời Certificate và CertificateVerify của client.
- **curl báo lỗi 56 chứ không phải 35.** Client coi handshake đã xong khi nó gửi Finished, nên chỉ thấy alert ở lần đọc đầu tiên sau đó. Mã 56, `CURLE_RECV_ERROR`, là lỗi khi nhận dữ liệu ([libcurl-errors.3 dòng 175-176](https://github.com/curl/curl/blob/curl-7_81_0/docs/libcurl/libcurl-errors.3#L175-L176)). Mã 35, `CURLE_SSL_CONNECT_ERROR`, là lỗi trong handshake ([dòng 130-133](https://github.com/curl/curl/blob/curl-7_81_0/docs/libcurl/libcurl-errors.3#L130-L133), [certificate.md](../../certificate/certificate.md) mục 8).

### 6.2. Certificate rỗng

Client không có chứng chỉ phù hợp vẫn phải gửi Certificate, với danh sách rỗng, rồi Finished ([RFC 8446 mục 4.4.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.2)). Nó không gửi CertificateVerify. Hai lần tải `nocert` và `optional` của lab trên cho thấy điều đó:

<details>
<summary>Output</summary>

```bash
./auth cert nocert.pcap nocert.keys | sed '/^== server flight/,/^== client Certificate/{/^== client Certificate/!d}'
# -> == handshake messages in transcript order
# ->    offset     0  client ClientHello             512 bytes
# ->    offset   512  server ServerHello             122 bytes
# ->    offset   634  server EncryptedExtensions       6 bytes
# ->    offset   640  server CertificateRequest      118 bytes
# ->    offset   758  server Certificate            1029 bytes
# ->    offset  1787  server CertificateVerify        79 bytes
# ->    offset  1866  server Finished                 52 bytes
# ->    offset  1918  client Certificate               8 bytes
# ->    offset  1926  client Finished                 52 bytes
# ->    server sent alert level 2, description 116 certificate_required, under the server application key
# -> == client Certificate, 8 bytes; offset, field
# ->        0  msg_type 11, length 4
# ->        4  certificate_request_context length 0
# ->        5  certificate_list length 0
./auth finished nocert.pcap nocert.keys | sed -n '/^== client Finished/,$p' | grep -E '^==|transcript|same|DIFF'
# -> == client Finished, 52 bytes; offset, field
# ->    transcript: client ClientHello .. client Certificate, 8 messages, 1926 bytes
# ->    same bytes
./auth cert optional.pcap optional.keys | grep -E '^   offset .*client|sent alert'
# ->    offset     0  client ClientHello             512 bytes
# ->    offset  1918  client Certificate               8 bytes
# ->    offset  1926  client Finished                 52 bytes
# ->    server sent alert level 1, description 0 close_notify, under the server application key
# ->    client sent alert level 1, description 0 close_notify, under the client application key
```

</details>

- **Certificate rỗng dài đúng 8 byte**: header handshake 4 byte, 1 byte độ dài context bằng 0, 3 byte độ dài danh sách bằng 0.
- **Finished của client phủ tới hết Certificate rỗng**, 8 thông điệp, 1926 byte, và vẫn khớp.
- **Server được chọn cho qua hay từ chối** ([RFC 8446 mục 4.4.2.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.2.4)). `s_server -Verify 1` đặt cờ `SSL_VERIFY_FAIL_IF_NO_PEER_CERT`, còn `-verify 1` thì không ([s_server.c dòng 1172-1181](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L1172-L1181)). Với cờ đó, server từ chối bằng alert `certificate_required` (116) ([statem_srvr.c dòng 3508-3511](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L3508-L3511)). Không có cờ, cùng Certificate rỗng cho HTTP 200.
- **`certificate_required` cũng đi bằng khóa ứng dụng của server, và curl cũng báo 56** (mục 6.1). Chương trình chỉ giải mã được alert đó bằng `SERVER_TRAFFIC_SECRET_0`.

### 6.3. Xác thực sau handshake

TLS 1.3 cho server đòi chứng chỉ client cả sau khi handshake xong, gọi là post-handshake authentication ([RFC 8446 mục 4.6.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.6.2)). Client phải báo trước bằng extension `post_handshake_auth` (loại 49) trong ClientHello ([client-hello.md](../client-hello/client-hello.md) mục 4.9). OpenSSL client chỉ gửi nó khi ứng dụng gọi `SSL_set_post_handshake_auth`, như `s_client -enable_pha` ([extensions_clnt.c dòng 1177-1178](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L1177-L1178)). Server gửi CertificateRequest bất kỳ lúc nào sau đó, với một `certificate_request_context` không rỗng để ghép câu trả lời. Gõ `c` rồi Enter vào `s_server` đang chạy thì server gửi CertificateRequest qua `SSL_verify_client_post_handshake` ([s_server.c dòng 2617-2619](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L2617-L2619)). Lần cr3 ở [server-hello.md](../server-hello/server-hello.md) mục 7 chạy đúng luồng này.

Client trả lời bằng Certificate, CertificateVerify và Finished, mã hóa bằng khóa ứng dụng. Handshake Context của chúng là handshake chính tới hết Finished của client, cộng CertificateRequest mới. CertificateVerify và Finished của client băm thêm các thông điệp đứng trước chúng, như ở mục 4.1. Base key của Finished là `client_application_traffic_secret_N` ([RFC 8446 mục 4.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.4)). HTTP/2 cấm cơ chế này ([RFC 8740 mục 3](https://www.rfc-editor.org/rfc/rfc8740#section-3)): một kết nối HTTP/2 chở nhiều request cùng lúc, và client không biết yêu cầu chứng chỉ ứng với request nào ([RFC 8740 mục 1](https://www.rfc-editor.org/rfc/rfc8740#section-1)).

## 7. Sai lầm thường gặp

1. **Nghĩ Finished là nơi phát hiện ClientHello bị sửa trong TLS 1.3.** `bad_record_mac` ở record mã hóa đầu tiên nghĩa là bên nhận không giải mã được record đó. Hai bên có thể đã tính ra hai khóa handshake khác nhau, vì handshake bị sửa trên đường hay vì một bên tính transcript sai (mục 4.4). Cũng có thể chính record mã hóa bị sửa (mục 5.3). Sửa trường có bước kiểm riêng thì ra alert khác, như `illegal_parameter` (mục 5). Tìm thiết bị sửa handshake trên đường hay lỗi tính transcript, không tìm ở chứng chỉ.
2. **Ký hay kiểm CertificateVerify trên bản băm transcript trần.** Nội dung được ký có 64 byte `0x20`, context string và byte `0x00` đứng trước bản băm (mục 3.2).
3. **Cấu hình server có khóa RSA mà client chỉ cho RSA PKCS#1 v1.5.** Với khóa RSA, TLS 1.3 chỉ ký CertificateVerify bằng RSA-PSS, nên handshake thất bại với `handshake_failure` (mục 3.4).
4. **Coi scheme ECDSA chỉ quy định hàm băm, như cặp (SHA-384, ECDSA) của TLS 1.2.** Trong TLS 1.3, `ecdsa_secp384r1_sha384` đòi khóa P-384, khóa P-256 không dùng được (mục 3.4).
5. **Nạp hai chứng chỉ cùng loại khóa cho một server OpenSSL.** Chứng chỉ sau thay chỗ chứng chỉ trước, vì mỗi loại khóa chỉ có một ô chứng chỉ (mục 3.4).
6. **Quên `message_hash` khi tự tính transcript sau HelloRetryRequest.** Mọi CertificateVerify, Finished và traffic secret đều sai (mục 4.4).
7. **Gửi chứng chỉ thừa trong chuỗi.** Với cwnd ban đầu 10 segment, flight đầu dài quá 10 segment là thêm một RTT. Với MSS 1448 byte, 10 segment chở tối đa 14480 byte (mục 2.4).
8. **Lấy thời gian ký của `openssl speed` làm thời gian ký của server.** `openssl speed` ký liên tục trên nhân đang bận. Server của lab ký RSA-4096 một lần cho mỗi kết nối, sau lúc rảnh và với khóa vừa nạp. Mỗi chữ ký của nó tốn 8.51 ms, gấp khoảng 2.6 lần 3.26 ms của `openssl speed` (mục 2.4, [handshake.md](../../handshake/handshake.md) mục 6).
9. **Bật OCSP stapling rồi nghĩ client đã kiểm.** OpenSSL chỉ chuyển response cho ứng dụng, curl chỉ kiểm khi có `--cert-status` (mục 2.3).
10. **Viết client không gửi gì khi không có chứng chỉ.** Client vẫn phải gửi Certificate rỗng rồi Finished, và server quyết định cho qua hay trả `certificate_required` (mục 6.2).

## 8. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Ghi key log để tự kiểm | `SSLKEYLOGFILE=x.keys curl URL`, `openssl s_client -keylogfile x.keys` |
| Đòi OCSP stapling | `openssl s_client -status`, `curl --cert-status` |
| Staple một OCSP response | `openssl s_server -status_file resp.der` |
| Tạo OCSP response từ file index của CA | `openssl ocsp -index index.txt -CA ca.pem -rsigner ca.pem -rkey ca.key -reqin req.der -respout resp.der -ndays 7` |
| Gửi SCT từ server | `openssl s_server -serverinfo sct.pem`, khối `SERVERINFOV2` có context `0x00001080` |
| Đòi và kiểm SCT | `openssl s_client -ct -ctlogfile ctlogs.cnf` |
| Ép danh sách SignatureScheme | `openssl s_client -sigalgs rsa_pss_rsae_sha256:ecdsa_secp256r1_sha256` |
| Server có hai chứng chỉ khác loại khóa | `openssl s_server -cert ec.pem -key ec.key -dcert rsa.pem -dkey rsa.key` |
| Server chọn scheme theo thứ tự của nó | `openssl s_server -serverpref -sigalgs rsa_pss_rsae_sha256:ecdsa_secp256r1_sha256` |
| Đòi chứng chỉ client, bắt buộc hay không | `openssl s_server -Verify 1 -verify_return_error -CAfile root.pem`, hay `-verify 1` |
| Nối lại phiên bằng ticket | `openssl s_client -sess_out s.pem`, rồi `openssl s_client -sess_in s.pem` |
| Lọc trong Wireshark, cần key log | `tls.handshake.type == 11`, `15` hay `20` |

</div>

<div align="center">

| Con số | Giá trị |
|:---|:---|
| Loại thông điệp | Certificate 11, CertificateVerify 15, Finished 20, CompressedCertificate 25, `message_hash` 254 |
| Nội dung được ký | 64 + 33 + 1 + Hash.length byte, 146 byte với SHA-384 |
| Context string | `TLS 1.3, server CertificateVerify` hay `TLS 1.3, client CertificateVerify`, 33 byte |
| `verify_data` | Hash.length: 48 byte với SHA-384, 32 byte với SHA-256 |
| HkdfLabel của `finished_key` với SHA-384 | `00 30 0e` `tls13 finished` `00` |
| Chữ ký ECDSA P-256 | 70 tới 72 byte DER trong khoảng 511/512 số lần ký, ngắn hơn trong khoảng 1/512 |
| Chữ ký RSA-4096 | 512 byte |
| Certificate rỗng | 8 byte |
| Flight đầu không thêm RTT | tối đa 10 segment: trần 14480 byte với MSS 1448, chỉ 14232 byte với `s_server` của OpenSSL 3.0.2 (BIO đệm 4096 byte) |
| Alert | 10 `unexpected_message`, 20 `bad_record_mac`, 22 `record_overflow`, 40 `handshake_failure`, 42 `bad_certificate`, 47 `illegal_parameter`, 50 `decode_error`, 51 `decrypt_error`, 70 `protocol_version`, 110 `unsupported_extension`, 116 `certificate_required` |

</div>

- CertificateVerify ký Hash(ClientHello..Certificate). Finished là HMAC trên Hash(ClientHello..thông điệp ngay trước Finished đó).
- Finished của server dùng base key `server_handshake_traffic_secret`, của client dùng `client_handshake_traffic_secret`.
- Sau HelloRetryRequest, ClientHello đầu trong transcript được thay bằng `message_hash`.
- Với khóa RSA, CertificateVerify của TLS 1.3 chỉ dùng RSA-PSS. Scheme ECDSA của TLS 1.3 quy định cả đường cong.

## 9. Nguồn tham khảo

- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018. Mục 2, mục 3.4 về vector, mục 4.1.3 về random của HelloRetryRequest, mục 4.2.3 về SignatureScheme, mục 4.2.11 về `pre_shared_key`. Mục 4.4 về các thông điệp xác thực, mục 4.4.1 về transcript, mục 4.5 về EndOfEarlyData, mục 4.6.2 về xác thực sau handshake. Mục 5 về record, mục 7.1 về HKDF-Expand-Label, phụ lục A.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- D. Eastlake 3rd, RFC 6066, *Transport Layer Security (TLS) Extensions: Extension Definitions*, 2011, mục 8 về `status_request` và CertificateStatus. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6066)
- S. Santesson và cộng sự, RFC 6960, *X.509 Internet Public Key Infrastructure Online Certificate Status Protocol - OCSP*, 2013. Mục 2.2 về các trạng thái, mục 2.6 và 4.2.2.2 về bên được ký response, mục 4.2.1 về cấu trúc response. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6960)
- B. Laurie, A. Langley, E. Kasper, RFC 6962, *Certificate Transparency*, 2013, mục 3 về Maximum Merge Delay, mục 3.2 về nội dung được ký của SCT và mục 3.3 về cách giao SCT. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6962)
- A. Ghedini, V. Vasiliev, RFC 8879, *TLS Certificate Compression*, 2020, mục 3 và mục 4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8879)
- D. Benjamin, RFC 8740, *Using TLS 1.3 with HTTP/2*, 2020, mục 1 và mục 3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8740)
- T. Dierks, E. Rescorla, RFC 5246, *The Transport Layer Security (TLS) Protocol Version 1.2*, 2008, mục 7.4.9 về Finished và mục 8.1 về master secret. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5246)
- K. Bhargavan và cộng sự, RFC 7627, *Transport Layer Security (TLS) Session Hash and Extended Master Secret Extension*, 2015, mục 3 và mục 4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7627)
- K. Moriarty và cộng sự, RFC 8017, *PKCS #1: RSA Cryptography Specifications Version 2.2*, 2016, mục 9.1.1 về salt của PSS. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8017)
- NIST, FIPS 186-5, *Digital Signature Standard (DSS)*, 2023, mục 6.4.2 về kiểm chữ ký ECDSA. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.186-5.pdf)
- OpenSSL Project, *OpenSSL 3.0.2*, mã nguồn, 2022. Handshake: [statem_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c) về CertificateVerify và Finished, [statem_clnt.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c), [statem_srvr.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c) và [statem.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c). Extension: [extensions.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c), [extensions_clnt.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c), [extensions_srvr.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c), và [ssl.h.in](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/ssl.h.in) về context của serverinfo. Chứng chỉ và chữ ký: [t1_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c) về chọn SignatureScheme, [ssl_local.h](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_local.h) và [ssl_rsa.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_rsa.c) về ô chứng chỉ, [ct_vfy.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ct/ct_vfy.c) và [ct_sct.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ct/ct_sct.c) về kiểm SCT. Cấu hình và record: [ssl_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c), [s3_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c), [ssl_conf.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_conf.c), [tls13_enc.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c), [ssl3_record.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c), [ssl3_record_tls13.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record_tls13.c) về mã hóa record, [bf_buff.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bio/bf_buff.c) về BIO đệm. Công cụ: [apps/s_client.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_client.c), [apps/s_server.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c) và [apps/lib/s_socket.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/lib/s_socket.c) về socket của `s_server`.
- OpenSSL Project, *CHANGES.md của OpenSSL 3.2.0*, 2023, dòng 249-250 về nén chứng chỉ. [github.com](https://github.com/openssl/openssl/blob/openssl-3.2.0/CHANGES.md?plain=1#L249-L250)
- OpenSSL Project, *man page OpenSSL 3.0*, 2022: [openssl-s_server(1ssl)](https://www.openssl.org/docs/man3.0/man1/openssl-s_server.html), [openssl-s_client(1ssl)](https://www.openssl.org/docs/man3.0/man1/openssl-s_client.html), [openssl-ocsp(1ssl)](https://www.openssl.org/docs/man3.0/man1/openssl-ocsp.html), [SSL_CTX_set_tlsext_status_cb(3)](https://www.openssl.org/docs/man3.0/man3/SSL_CTX_set_tlsext_status_cb.html), [SSL_CTX_use_certificate(3)](https://www.openssl.org/docs/man3.0/man3/SSL_CTX_use_certificate.html), [EVP_DigestVerifyInit(3)](https://www.openssl.org/docs/man3.0/man3/EVP_DigestVerifyInit.html).
- curl project, *curl 7.81.0*, mã nguồn và tài liệu, 2022: [lib/vtls/openssl.c](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L1884-L2025) về kiểm OCSP response với `--cert-status`, [docs/libcurl/libcurl-errors.3](https://github.com/curl/curl/blob/curl-7_81_0/docs/libcurl/libcurl-errors.3) về mã lỗi 35, 56 và 91.
- The kernel development community, *Linux 6.8*, mã nguồn, 2024, [net/sched/sch_api.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_api.c#L1266-L1278) về tự nạp module qdisc.
