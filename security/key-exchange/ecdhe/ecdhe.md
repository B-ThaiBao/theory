# ECDHE (Elliptic Curve Diffie-Hellman Ephemeral)

> Đọc sau [ecdh.md](../ecdh/ecdh.md), [handshake.md](../../../network/application/tls/handshake/handshake.md) mục 3, [message.md](../../../network/application/tls/message/message.md) mục 8 và [key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md). ecdh.md giải thích phép toán trên đường cong, X25519, P-256 và việc kiểm khóa công khai. handshake.md mục 3 so luồng thông điệp của TLS 1.2 và TLS 1.3. message.md mục 8 tả ServerKeyExchange, ClientKeyExchange, master secret và Finished của TLS 1.2. key-schedule.md tả chuỗi secret của TLS 1.3 và file key log, dựng trên HKDF ([hkdf.md](../../kdf/hkdf/hkdf.md)). Note này nói về chữ E trong tên: khóa tạm (ephemeral key), forward secrecy, và cách TLS 1.2 và TLS 1.3 dùng chúng.
>
> Điều đáng ngạc nhiên nhất: chọn ECDHE chưa đủ để có forward secrecy. Ở mục 3, kẻ tấn công lấy được khóa riêng RSA của server sau khi phiên đã xong. Khóa đó giải mã trọn một phiên TLS 1.2 dùng RSA key transport, nhưng không mở được phiên ECDHE dùng cùng chứng chỉ. Vậy mà ở mục 6.3, một khóa 80 byte khác của server, khóa mã hóa session ticket, giải mã được chính một phiên ECDHE như vậy. Lý do: TLS 1.2 gửi session ticket, tức master secret đã mã hóa bằng khóa đó, trong phần bản rõ của handshake.
>
> Số đo lấy trên Ubuntu 22.04 (kernel 6.8), OpenSSL 3.0.2 (gói 3.0.2-0ubuntu1.30), g++ 11.4, Python 3.10 và CPU Intel Core Ultra 7 165H (x86-64, có P-core và E-core). OpenSSL 3.0.2 chưa có ML-KEM, nên lab ở mục 8 chạy OpenSSL 3.5.9 trong container Docker `alpine:3.24`. Để chạy lại, lưu mỗi chương trình thành file trong thư mục của note, cạnh `ecdhe.md`, vì chương trình dùng thư viện của note ECDH include `../ecdh/code/x25519.hpp`. Lab mạng chỉ dùng địa chỉ 127.0.0.1.

## 1. Ý chính cần nắm

> ECDHE là ECDH trong đó mỗi bên sinh một cặp khóa mới cho mỗi handshake, dùng nó cho đúng một bí mật chung, rồi xóa. Khóa dài hạn (long-term key) trong chứng chỉ chỉ ký khóa tạm, không tham gia tạo bí mật. Vì vậy kẻ ghi lại kết nối hôm nay rồi lấy được khóa dài hạn về sau vẫn không tính được khóa phiên. Tính chất đó gọi là forward secrecy. Nó chỉ đúng khi khóa tạm thật sự mới, được xóa sau khi dùng, và không có bí mật dài hạn nào khác mở được khóa phiên.

- **Là gì**: trao đổi khóa ECDH ([ecdh.md](../ecdh/ecdh.md) mục 2) với khóa tạm ở cả hai phía. Chữ E trong tên suite TLS 1.2 như `ECDHE_RSA` và `ECDHE_ECDSA` nói điều đó: RFC 8422 mô tả chúng là "Ephemeral ECDH" kèm chữ ký RSA hay ECDSA ([RFC 8422 mục 2](https://www.rfc-editor.org/rfc/rfc8422#section-2)). Với trao đổi khóa bằng khóa công khai, TLS 1.3 chỉ giữ lại (EC)DHE, tức Diffie-Hellman với khóa tạm trên trường hữu hạn hay trên đường cong elliptic.
- **Để làm gì**: forward secrecy. RFC 8446 bỏ các suite RSA tĩnh và Diffie-Hellman tĩnh, nên mọi cách trao đổi khóa bằng khóa công khai của TLS 1.3 đều có forward secrecy ([RFC 8446 mục 1.2](https://www.rfc-editor.org/rfc/rfc8446#section-1.2)).
- **Vì sao cần hiểu cơ chế**: forward secrecy hỏng ở những chỗ không hiện trong tên cipher suite. Khóa tạm có thể bị dùng lại giữa nhiều kết nối (mục 6.2). Session ticket và session cache của TLS 1.2 mở được phiên ECDHE (mục 6.3). Dữ liệu 0-RTT và chế độ `psk_ke` không có forward secrecy (mục 6.4). Khóa tạm còn phải được ký đúng cách, nếu không kẻ ở giữa (man-in-the-middle) thay được nó (mục 5). Cuối cùng, forward secrecy không chống được máy tính lượng tử trong tương lai, vì bản ghi (recording), tức mọi byte của kết nối mà kẻ tấn công ghi lại, chứa cả hai khóa công khai tạm (mục 8).

## 2. Khóa tĩnh và khóa tạm

Mọi khóa của một kết nối TLS 1.2 sinh ra từ pre-master secret, qua master secret ([message.md](../../../network/application/tls/message/message.md) mục 8.2). Với chứng chỉ của server, TLS 1.2 có ba cách tạo pre-master secret. Chúng khác nhau ở chỗ khóa dài hạn của server tham gia vào đâu:

<div align="center">

| Cách trao đổi khóa | Khóa dài hạn của server dùng để | Pre-master secret | Khi khóa dài hạn bị lộ về sau |
|:---|:---|:---|:---|
| RSA key transport (`TLS_RSA_*`) | Giải mã pre-master secret | 48 byte client tự chọn, mã hóa bằng khóa công khai RSA của server | Giải mã được mọi phiên đã ghi |
| ECDH tĩnh (`TLS_ECDH_ECDSA_*`, `TLS_ECDH_RSA_*`) | Làm khóa ECDH, khóa công khai nằm trong chứng chỉ | ECDH của khóa tĩnh của server và khóa của client | Tính lại được mọi pre-master secret đã dùng |
| ECDHE (`TLS_ECDHE_RSA_*`, `TLS_ECDHE_ECDSA_*`) | Ký khóa tạm của server | ECDH của hai khóa tạm, sinh mới cho mỗi handshake | Chỉ giả mạo được server ở các kết nối sau |

</div>

Dòng đầu theo [RFC 5246 mục 7.4.7.1](https://www.rfc-editor.org/rfc/rfc5246#section-7.4.7.1): client sinh 48 byte pre-master secret và mã hóa nó bằng khóa công khai lấy từ chứng chỉ của server. Phụ lục F.1.1.2 của RFC 5246 nói thẳng hệ quả: lộ khóa RSA tĩnh của server làm mất tính bí mật của mọi phiên được bảo vệ dưới khóa đó ([RFC 5246 phụ lục F.1.1.2](https://www.rfc-editor.org/rfc/rfc5246#appendix-F.1.1.2)). Dòng thứ hai là hai thuật toán ECDH tĩnh của RFC 4492, đã bị RFC 8422 bỏ ([RFC 8422 phụ lục B](https://www.rfc-editor.org/rfc/rfc8422#appendix-B)). RFC 9325 ghi rằng các suite `TLS_ECDH_*` vừa thiếu forward secrecy vừa bị tấn công invalid curve ([RFC 9325 mục 4.1](https://www.rfc-editor.org/rfc/rfc9325#section-4.1), [ecdh.md](../ecdh/ecdh.md) mục 8.2).

Gọi $c$ là bản mã trong ClientKeyExchange, $(n, d)$ là khóa riêng RSA của server, $k_S$ và $k_C$ là khóa riêng tạm của server và client, $Q_S$ và $Q_C$ là khóa công khai tạm tương ứng. Hai cách tính pre-master secret (pms), với ECDHE trên nhóm x25519 như lab ở mục 3, là:

$$
\text{pms}_{\text{RSA}} = \text{unpad}(c^{d} \bmod n), \qquad \text{pms}_{\text{ECDHE}} = \text{X25519}(k_S, Q_C) = \text{X25519}(k_C, Q_S)
$$

Ngoài bản ghi, vế trái chỉ cần $d$, thứ nằm trên đĩa của server suốt đời chứng chỉ. Vế phải cần $k_S$ hay $k_C$, hai số chỉ sống trong bộ nhớ quanh lúc handshake. Hình dưới so hai phiên TLS 1.2 dùng cùng một chứng chỉ RSA, trước và sau khi kẻ tấn công lấy được khóa riêng của server:

<p align="center">
  <img src="images/record_then_steal.svg" alt="Hai hàng, mỗi hàng một phiên TLS 1.2 với cùng chứng chỉ RSA. Hàng trên, RSA key transport: ClientKeyExchange chứa pre-master secret mã hóa bằng khóa công khai của server; kẻ tấn công ghi lại phiên; về sau lấy được server.key, giải mã ra pre-master secret, tính master secret và đọc được dữ liệu. Hàng dưới, ECDHE: ServerKeyExchange chứa khóa công khai tạm Q_S và chữ ký, ClientKeyExchange chứa Q_C, hai khóa riêng tạm bị xóa sau handshake; về sau server.key chỉ kiểm được chữ ký, không ra pre-master secret.">
</p>

RFC 8446 nói khóa phiên có forward secrecy đối với khóa dài hạn ([RFC 8446 phụ lục E.1](https://www.rfc-editor.org/rfc/rfc8446#appendix-E.1)). Nghĩa là khóa dài hạn bị lộ sau khi handshake xong thì khóa phiên vẫn an toàn, miễn là chính khóa phiên đã bị xóa. Khóa dài hạn ở đây là khóa ký của chứng chỉ, hay PSK trong chế độ PSK kèm (EC)DHE. PSK (pre-shared key) là khóa mà hai bên có từ trước: cấu hình sẵn, hay sinh từ một phiên cũ để nối lại phiên (mục 6.4). Tên cũ của tính chất là perfect forward secrecy (PFS). RFC 4949 định nghĩa nó cho giao thức thỏa thuận khóa, và ghi rằng các chuyên gia không thống nhất về thuật ngữ này ([RFC 4949 mục 4](https://www.rfc-editor.org/rfc/rfc4949#section-4), mục từ "perfect forward secrecy").

RFC 8422 nêu điều kiện: các trao đổi khóa của nó có forward secrecy khi và chỉ khi khóa tạm mới được sinh, được dùng, rồi bị hủy sau khi dùng ([RFC 8422 mục 2](https://www.rfc-editor.org/rfc/rfc8422#section-2)). Tách ra thành ba điều kiện, mỗi điều kiện được kiểm ở một mục sau:

1. **Khóa tạm mới cho mỗi kết nối** (mục 4.3 và 6.2).
2. **Khóa tạm, pre-master secret và khóa phiên bị xóa khỏi bộ nhớ sau khi dùng** (mục 6.1 và 6.3). RFC 5246 viết rằng pre-master secret nên được xóa khỏi bộ nhớ ngay khi đã tính xong master secret ([RFC 5246 mục 8.1](https://www.rfc-editor.org/rfc/rfc5246#section-8.1)).
3. **Không có bí mật dài hạn nào khác mở được khóa phiên.** Ví dụ là khóa mã hóa session ticket (mục 6.3), PSK dùng với `psk_ke` (mục 6.4), và file key log. File key log là file mà client ghi secret của từng kết nối để công cụ như Wireshark giải mã ([key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md) mục 5).

> Forward secrecy chỉ bảo vệ quá khứ. Kẻ có khóa riêng của chứng chỉ vẫn ký được khóa tạm của chính nó, nên giả mạo được server trong các kết nối mới, cho tới khi chứng chỉ hết hạn hay bị thu hồi ([certificate.md](../../../network/application/tls/certificate/certificate.md) mục 6).

## 3. Giải mã phiên đã ghi

Lab dưới đây chạy đúng kịch bản của hình trên, trên 127.0.0.1, theo bốn bước:

1. **Dựng server.** `openssl s_server` chỉ nói TLS 1.2, với một khóa RSA-2048 và chứng chỉ tự ký. Một relay Python ở port 47310 chuyển mọi byte tới server ở port 47311, và ghi hai chiều của mỗi kết nối ra hai file.
2. **Ghi hai phiên.** Hai lần `s_client` gửi cùng request `GET /secret` qua relay. Lần đầu dùng suite `AES128-GCM-SHA256`, tức `TLS_RSA_WITH_AES_128_GCM_SHA256` với mã `0x009C` ([RFC 5288 mục 3](https://www.rfc-editor.org/rfc/rfc5288#section-3)). Lần sau dùng `ECDHE-RSA-AES128-GCM-SHA256`, mã `0xC02F` ([RFC 5289 mục 3.2](https://www.rfc-editor.org/rfc/rfc5289#section-3.2)).
3. **Dừng server, rồi lấy khóa.** Script dừng `s_server` trước, rồi mới đưa file `server.key` cho kẻ tấn công.
4. **Tấn công.** Chương trình `fs_decrypt` chỉ nhận bản ghi và `server.key`. Key log mà `s_client` ghi chỉ được đọc để đối chiếu kết quả, trừ ở bước đối chứng cuối.

`fs_decrypt` tách record và thông điệp handshake từ hai luồng byte, rồi in độ dài của chúng và các extension của ClientHello và ServerHello. Với phiên RSA, nó giải mã phần thân ClientKeyExchange bằng khóa lấy được, tính master secret và key block, rồi giải mã từng record AES-128-GCM của hai chiều. Với phiên ECDHE, nó thử cùng việc đó, rồi giải mã lại bằng master secret lấy từ key log để đối chứng:

<details>
<summary>Code</summary>

```bash
# Forward secrecy lab: record two TLS 1.2 sessions to the same server (same RSA key and
# certificate), one with RSA key transport and one with ECDHE_RSA, then steal the key and attack.
# Needs fs_decrypt built in the current directory. Run:
#   bash fs.sh
set -euo pipefail
SRV=47311   # openssl s_server
REL=47310   # recording relay in front of it

# 1. The server's long-term key and certificate (test key, 1 day).
openssl req -x509 -newkey rsa:2048 -nodes -keyout server.key -out server.crt \
    -subj /CN=server.test -days 1 2>/dev/null
rm -f rsa.* ecdhe.* server.log relay.log

openssl s_server -accept 127.0.0.1:$SRV -cert server.crt -key server.key -tls1_2 -www \
    >server.log 2>&1 &
SRV_PID=$!

# Relay: forwards each connection to the server and writes the two byte streams to <name>.c2s
# and <name>.s2c; one name per connection, in order.
python3 - rsa ecdhe >relay.log 2>&1 <<'EOF' &
import socket, sys, threading
ls = socket.socket()
ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
ls.bind(("127.0.0.1", 47310))
ls.listen(1)
print("ready", flush=True)
def pump(src, dst, path):
    with open(path, "wb") as f:
        while True:
            b = src.recv(65536)
            if not b:
                break
            f.write(b)
            dst.sendall(b)
    dst.shutdown(socket.SHUT_WR)
for name in sys.argv[1:]:
    c, _ = ls.accept()
    s = socket.create_connection(("127.0.0.1", 47311))
    t = [threading.Thread(target=pump, args=(c, s, name + ".c2s")),
         threading.Thread(target=pump, args=(s, c, name + ".s2c"))]
    for x in t: x.start()
    for x in t: x.join()
    c.close(); s.close()
EOF
REL_PID=$!
trap 'kill $SRV_PID $REL_PID 2>/dev/null || true' EXIT
until grep -q ACCEPT server.log && grep -q ready relay.log; do sleep 0.1; done

# 2. Two clients through the relay; s_client writes its key log (used only for checking).
for kx in rsa ecdhe; do
    if [ $kx = rsa ]; then suite=AES128-GCM-SHA256; else suite=ECDHE-RSA-AES128-GCM-SHA256; fi
    printf 'GET /secret HTTP/1.0\r\n\r\n' |
        openssl s_client -connect 127.0.0.1:$REL -tls1_2 -cipher $suite -keylogfile $kx.keys \
            -quiet >$kx.resp 2>/dev/null
    echo "recorded $kx session with $suite: response $(wc -c <$kx.resp) bytes"
done

# 3. The sessions are over: stop the server and the relay.
kill $SRV_PID $REL_PID
wait $SRV_PID $REL_PID 2>/dev/null || true
echo "server stopped"

# 4. Later the attacker steals the server's key file and attacks the recordings.
cp server.key stolen.key
./fs_decrypt rsa stolen.key rsa.keys
./fs_decrypt ecdhe stolen.key ecdhe.keys
```

</details>

<details>
<summary>Code</summary>

```cpp
// Attacker side of the forward secrecy lab. Input: the two byte streams of one recorded TLS 1.2
// connection (<name>.c2s, <name>.s2c) and the server's stolen RSA key. First it prints what the
// recorded bytes are made of: handshake messages, record lengths, hello extensions.
// RSA key transport: decrypt the premaster from ClientKeyExchange, derive master secret and keys,
// decrypt the records.
// ECDHE_RSA with the same key: the key only verifies the ServerKeyExchange signature. The key log
// written by s_client is read only to compare (RSA) and as a control (ECDHE).
// Build, then run through fs.sh:
//   g++ -std=c++17 -O2 -Wall -Wextra fs_decrypt.cpp -o fs_decrypt -lcrypto
//   ./fs_decrypt <name> server.key <name>.keys
#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using bytes = std::vector<uint8_t>;

static bytes read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open " + path);
    return bytes(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

static std::string hex(const bytes& b, size_t n) {
    std::string s;
    char t[4];
    for (size_t i = 0; i < b.size() && i < n; ++i) {
        std::snprintf(t, sizeof t, "%02x ", b[i]);
        s += t;
    }
    if (n < b.size()) s += "..";
    else if (!s.empty()) s.pop_back();
    return s;
}

static std::string hexall(const bytes& b) {
    std::string s;
    char t[3];
    for (uint8_t x : b) {
        std::snprintf(t, sizeof t, "%02x", x);
        s += t;
    }
    return s;
}

static bytes cat(bytes a, const bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

static unsigned be(const bytes& b, size_t off, size_t n) {
    if (off + n > b.size()) throw std::runtime_error("short message");
    unsigned v = 0;
    for (size_t i = 0; i < n; ++i) v = (v << 8) | b[off + i];
    return v;
}

static bytes sub(const bytes& b, size_t off, size_t n) {
    if (off + n > b.size()) throw std::runtime_error("short message");
    return bytes(b.begin() + off, b.begin() + off + n);
}

struct record {
    uint8_t type;
    uint16_t version;
    bytes frag;
};

struct handshake_msg {
    uint8_t type;
    bytes full;  // 4-byte header + body, as it enters the transcript
    bytes body() const { return bytes(full.begin() + 4, full.end()); }
};

// One direction of the connection: plaintext handshake messages before ChangeCipherSpec,
// encrypted records after it, and the length of every record (5-byte header included).
struct direction {
    std::vector<handshake_msg> hs;
    std::vector<record> enc;
    std::vector<size_t> rec_len;
};

static direction parse_stream(const bytes& s) {
    direction d;
    bytes pending;  // handshake bytes not yet forming a whole message (messages may span records)
    bool after_ccs = false;
    size_t off = 0;
    while (off < s.size()) {
        if (off + 5 > s.size()) throw std::runtime_error("truncated record header");
        record r{s[off], uint16_t(be(s, off + 1, 2)), {}};
        size_t len = be(s, off + 3, 2);
        r.frag = sub(s, off + 5, len);
        off += 5 + len;
        d.rec_len.push_back(5 + len);
        if (after_ccs) {
            d.enc.push_back(r);
        } else if (r.type == 20) {
            after_ccs = true;
        } else if (r.type == 22) {
            pending.insert(pending.end(), r.frag.begin(), r.frag.end());
            while (pending.size() >= 4 && pending.size() >= 4 + be(pending, 1, 3)) {
                size_t n = 4 + be(pending, 1, 3);
                d.hs.push_back({pending[0], sub(pending, 0, n)});
                pending.erase(pending.begin(), pending.begin() + n);
            }
        }
    }
    return d;
}

static const handshake_msg* find(const direction& d, uint8_t type) {
    for (const auto& m : d.hs)
        if (m.type == type) return &m;
    return nullptr;
}

static const char* hs_name(uint8_t type) {
    switch (type) {
        case 1: return "ClientHello";
        case 2: return "ServerHello";
        case 4: return "NewSessionTicket";
        case 11: return "Certificate";
        case 12: return "ServerKeyExchange";
        case 14: return "ServerHelloDone";
        case 16: return "ClientKeyExchange";
        default: return "unknown";
    }
}

// Extensions block at offset off of a hello body: list<2> of type(2) extension_data<2>.
// Returns (type, extension_data length) pairs in wire order; none if the block is absent.
static std::vector<std::pair<unsigned, unsigned>> extensions(const bytes& body, size_t off) {
    std::vector<std::pair<unsigned, unsigned>> out;
    if (off >= body.size()) return out;
    size_t end = off + 2 + be(body, off, 2);
    for (off += 2; off + 4 <= end; off += 4 + be(body, off + 2, 2))
        out.push_back({be(body, off, 2), be(body, off + 2, 2)});
    return out;
}

static void print_composition(const char* name, const direction& d) {
    std::string h, r;
    size_t sum = 0;
    for (const auto& m : d.hs)
        h += std::string(h.empty() ? "" : ", ") + hs_name(m.type) + " " + std::to_string(m.full.size() - 4);
    for (size_t n : d.rec_len) {
        r += " " + std::to_string(n);
        sum += n;
    }
    std::printf("  %s handshake: %s\n", name, h.c_str());
    std::printf("  %s records:%s = %zu\n", name, r.c_str(), sum);
}

static void print_extensions(const char* name, const std::vector<std::pair<unsigned, unsigned>>& ext) {
    std::string e;
    for (const auto& x : ext) e += " " + std::to_string(x.first) + ":" + std::to_string(x.second);
    std::printf("  %s extensions (type:len):%s\n", name, ext.empty() ? " none" : e.c_str());
}

static bytes sha256(const bytes& b) {
    bytes out(32);
    unsigned n = 0;
    EVP_Digest(b.data(), b.size(), out.data(), &n, EVP_sha256(), nullptr);
    return out;
}

// RFC 5246 section 5: PRF(secret, label, seed) = P_SHA256(secret, label + seed).
static bytes prf(const bytes& secret, const std::string& label, const bytes& seed, size_t n) {
    bytes ls = cat(bytes(label.begin(), label.end()), seed);
    bytes out(n);
    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, OSSL_KDF_NAME_TLS1_PRF, nullptr);
    EVP_KDF_CTX* ctx = EVP_KDF_CTX_new(kdf);
    OSSL_PARAM p[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, const_cast<char*>("SHA256"), 0),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SECRET, const_cast<uint8_t*>(secret.data()),
                                          secret.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SEED, ls.data(), ls.size()),
        OSSL_PARAM_construct_end()};
    if (EVP_KDF_derive(ctx, out.data(), n, p) != 1) throw std::runtime_error("TLS1-PRF failed");
    EVP_KDF_CTX_free(ctx);
    EVP_KDF_free(kdf);
    return out;
}

// RFC 5288 section 3 / RFC 5246 6.2.3.3: nonce = implicit IV (4) + explicit nonce (8, at the start
// of the record), AAD = seq_num (8) + type + version + plaintext length, tag = last 16 bytes.
static bool gcm_open(const bytes& key, const bytes& iv4, uint64_t seq, const record& r, bytes& out) {
    if (r.frag.size() < 24) return false;
    size_t plen = r.frag.size() - 8 - 16;
    bytes nonce = cat(iv4, sub(r.frag, 0, 8));
    bytes aad(13);
    for (int i = 0; i < 8; ++i) aad[i] = uint8_t(seq >> (56 - 8 * i));
    aad[8] = r.type;
    aad[9] = uint8_t(r.version >> 8);
    aad[10] = uint8_t(r.version);
    aad[11] = uint8_t(plen >> 8);
    aad[12] = uint8_t(plen);
    bytes tag = sub(r.frag, 8 + plen, 16);
    out.assign(plen, 0);
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    int n = 0;
    bool ok = EVP_DecryptInit_ex(c, EVP_aes_128_gcm(), nullptr, key.data(), nonce.data()) == 1 &&
              EVP_DecryptUpdate(c, nullptr, &n, aad.data(), int(aad.size())) == 1 &&
              EVP_DecryptUpdate(c, out.data(), &n, r.frag.data() + 8, int(plen)) == 1 &&
              EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_SET_TAG, 16, tag.data()) == 1 &&
              EVP_DecryptFinal_ex(c, nullptr, &n) == 1;
    EVP_CIPHER_CTX_free(c);
    return ok;
}

static std::string first_line(const bytes& b) {
    std::string s;
    for (uint8_t x : b) {
        if (x == '\r' || x == '\n') break;
        s += char(x);
    }
    return s;
}

static std::string openssl_error() {
    unsigned long e = ERR_get_error();
    ERR_clear_error();
    const char* r = ERR_reason_error_string(e);
    return r ? r : "unknown error";
}

// RSAES-PKCS1-v1_5 decryption (RFC 8017 7.2.2) with the library defaults.
static bool rsa_decrypt(EVP_PKEY* key, const bytes& in, bytes& out) {
    EVP_PKEY_CTX* pc = EVP_PKEY_CTX_new(key, nullptr);
    size_t n = size_t(EVP_PKEY_get_size(key));
    out.assign(n, 0);
    bool ok = EVP_PKEY_decrypt_init(pc) == 1 && EVP_PKEY_CTX_set_rsa_padding(pc, RSA_PKCS1_PADDING) == 1 &&
              EVP_PKEY_decrypt(pc, out.data(), &n, in.data(), in.size()) == 1;
    EVP_PKEY_CTX_free(pc);
    out.resize(ok ? n : 0);
    return ok;
}

struct session {
    direction c2s, s2c;
    bytes client_random, server_random;
    unsigned suite = 0;
    bool ems = false;
};

// Handshake transcript up to ClientKeyExchange: ClientHello, the server flight up to
// ServerHelloDone, ClientKeyExchange (NewSessionTicket comes after the client's Finished).
static bytes transcript_to_cke(const session& s) {
    bytes t = find(s.c2s, 1)->full;
    for (const auto& m : s.s2c.hs) {
        if (m.type == 4) break;
        t = cat(t, m.full);
    }
    return cat(t, find(s.c2s, 16)->full);
}

// Decrypt the recorded records with a given master secret and check both Finished messages.
static void decrypt_with(const session& s, const bytes& master, const char* who) {
    // RFC 5246 6.3: key_block = PRF(master, "key expansion", server_random + client_random).
    // AES-128-GCM has no MAC key: client_key(16) server_key(16) client_iv(4) server_iv(4).
    bytes kb = prf(master, "key expansion", cat(s.server_random, s.client_random), 40);
    bytes ck = sub(kb, 0, 16), sk = sub(kb, 16, 16), civ = sub(kb, 32, 4), siv = sub(kb, 36, 4);
    std::printf("  key block (%s): client_key %s  server_key %s\n", who, hex(ck, 4).c_str(),
                hex(sk, 4).c_str());
    std::printf("  %*s client_iv %s  server_iv %s\n", int(std::string(who).size() + 12), "",
                hex(civ, 4).c_str(), hex(siv, 4).c_str());

    bytes t = transcript_to_cke(s);
    bytes client_fin;  // the decrypted client Finished is part of the server's transcript
    for (int dir = 0; dir < 2; ++dir) {
        const direction& d = dir == 0 ? s.c2s : s.s2c;
        const bytes& key = dir == 0 ? ck : sk;
        const bytes& iv = dir == 0 ? civ : siv;
        const char* name = dir == 0 ? "c2s" : "s2c";
        uint64_t seq = 0;  // sequence numbers restart at 0 after ChangeCipherSpec
        bool shown_app = false;
        for (const auto& r : d.enc) {
            bytes p;
            bool ok = gcm_open(key, iv, seq, r, p);
            size_t plen = r.frag.size() - 24;
            if (r.type == 22 && seq == 0) {
                // RFC 5246 7.4.9: verify_data = PRF(master, label, SHA256(transcript))[0..11].
                bytes th = t;
                if (dir == 1) {
                    th = cat(th, client_fin);
                    if (find(s.s2c, 4)) th = cat(th, find(s.s2c, 4)->full);
                }
                bytes vd = prf(master, dir == 0 ? "client finished" : "server finished", sha256(th), 12);
                bool vd_ok = ok && p.size() == 16 && p[0] == 20 && sub(p, 4, 12) == vd;
                if (dir == 0) client_fin = p;
                std::printf("  %s Finished  record %4zu = 8 + %zu + 16  tag %s  verify_data %s\n", name,
                            r.frag.size(), plen, ok ? "ok" : "FAIL", vd_ok ? "matches PRF" : "WRONG");
            } else if (r.type == 23 && !shown_app) {
                shown_app = true;
                std::printf("  %s app data  record %4zu = 8 + %zu + 16  tag %s  \"%s\"\n", name,
                            r.frag.size(), plen, ok ? "ok" : "FAIL", first_line(p).c_str());
            } else if (r.type == 21) {
                std::printf("  %s alert     record %4zu = 8 + %zu + 16  tag %s  level %d desc %d\n", name,
                            r.frag.size(), plen, ok ? "ok" : "FAIL", ok ? p[0] : -1, ok ? p[1] : -1);
            }
            ++seq;
        }
    }
}

// Key log line "<label> <id hex> <secret hex>" (NSS format). OpenSSL writes CLIENT_RANDOM
// <client_random> <master> and, for RSA key transport, RSA <first 8 bytes of ciphertext> <premaster>.
static bytes keylog(const std::string& path, const std::string& label, const bytes& id) {
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        std::istringstream ss(line);
        std::string l, i, v;
        if (ss >> l >> i >> v && l == label && i == hexall(id)) {
            bytes out;
            for (size_t k = 0; k + 1 < v.size(); k += 2)
                out.push_back(uint8_t(std::stoul(v.substr(k, 2), nullptr, 16)));
            return out;
        }
    }
    throw std::runtime_error("no " + label + " line for this session");
}

// RSA key transport: the stolen key decrypts the premaster, everything else follows.
static void attack_rsa(const session& s, EVP_PKEY* stolen, const char* keylog_path) {
    bytes cke = find(s.c2s, 16)->body();
    std::printf("  ServerKeyExchange: none  ClientKeyExchange body %zu = 2 + %u (RSA ciphertext)\n",
                cke.size(), be(cke, 0, 2));
    // RFC 5246 7.4.7.1: EncryptedPreMasterSecret, RSAES-PKCS1-v1_5 with the server's key.
    bytes ct = sub(cke, 2, be(cke, 0, 2));
    bytes pms;
    if (!rsa_decrypt(stolen, ct, pms))
        throw std::runtime_error("RSA decrypt: " + openssl_error());
    std::printf("  attack: RSA-decrypt CKE with stolen key -> premaster %zu bytes: %s\n", pms.size(),
                hex(pms, 6).c_str());
    bytes master;
    if (s.ems) {
        // RFC 7627 section 4: master = PRF(pms, "extended master secret", session_hash).
        master = prf(pms, "extended master secret", sha256(transcript_to_cke(s)), 48);
    } else {
        // RFC 5246 8.1: master = PRF(pms, "master secret", client_random + server_random).
        master = prf(pms, "master secret", cat(s.client_random, s.server_random), 48);
    }
    bytes logged_pms = keylog(keylog_path, "RSA", sub(ct, 0, 8));
    bytes logged = keylog(keylog_path, "CLIENT_RANDOM", s.client_random);
    std::printf("    key log RSA line (check only):           %s  equal: %s\n",
                hex(logged_pms, 6).c_str(), pms == logged_pms ? "yes" : "no");
    std::printf("  master secret (%s) from stolen key: %s\n", s.ems ? "RFC 7627" : "RFC 5246 8.1",
                hex(master, 8).c_str());
    std::printf("    key log CLIENT_RANDOM line (check only): %s  equal: %s\n",
                hex(logged, 8).c_str(), master == logged ? "yes" : "no");
    decrypt_with(s, master, "attack");
}

// ECDHE_RSA with the same key: the key only verifies the signature on the ephemeral key Q_S.
static void attack_ecdhe(const session& s, EVP_PKEY* stolen, const char* keylog_path) {
    const handshake_msg* ske = find(s.s2c, 12);
    bytes cke = find(s.c2s, 16)->body();
    // ServerECDHParams (RFC 8422 5.4) = curve_type(1) named_curve(2) point<1>, then
    // SignatureAndHashAlgorithm(2) signature<2> over client_random + server_random + params.
    bytes sk = ske->body();
    size_t plen = 4 + sk[3];
    bytes params = sub(sk, 0, plen);
    unsigned sigalg = be(sk, plen, 2);
    bytes sig = sub(sk, plen + 4, be(sk, plen + 2, 2));
    std::printf("  ServerKeyExchange body %zu = 4 + %u (Q_S) + 2 + 2 + %zu (signature)\n", sk.size(),
                sk[3], sig.size());
    std::printf("    curve 0x%04x (x25519), Q_S %s, sig alg 0x%04x\n", be(sk, 1, 2),
                hex(sub(sk, 4, sk[3]), 4).c_str(), sigalg);
    bytes signed_data = cat(cat(s.client_random, s.server_random), params);
    EVP_MD_CTX* mc = EVP_MD_CTX_new();
    EVP_PKEY_CTX* vc = nullptr;
    EVP_DigestVerifyInit(mc, &vc, EVP_sha256(), nullptr, stolen);
    if (sigalg == 0x0804) {  // rsa_pss_rsae_sha256 (RFC 8446 4.2.3): salt length = hash length
        EVP_PKEY_CTX_set_rsa_padding(vc, RSA_PKCS1_PSS_PADDING);
        EVP_PKEY_CTX_set_rsa_pss_saltlen(vc, RSA_PSS_SALTLEN_DIGEST);
    }
    int v = EVP_DigestVerify(mc, sig.data(), sig.size(), signed_data.data(), signed_data.size());
    EVP_MD_CTX_free(mc);
    std::printf("    signature checked with the stolen key's public part: %s\n",
                v == 1 ? "valid" : "INVALID");
    std::printf("  ClientKeyExchange body %zu = 1 + %u (Q_C %s)\n", cke.size(), cke[0],
                hex(sub(cke, 1, cke[0]), 4).c_str());
    std::printf("  premaster = X25519(k_S, Q_C) = X25519(k_C, Q_S): "
                "recording has Q_S, Q_C but no k_S, k_C; stop\n");
    std::printf("  control: same decryptor, master secret taken from the client key log\n");
    decrypt_with(s, keylog(keylog_path, "CLIENT_RANDOM", s.client_random), "key log");
}

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s <name> server.key <keylog>\n", argv[0]);
        return 2;
    }
    std::string name = argv[1];
    session s;
    bytes c2s_raw = read_file(name + ".c2s"), s2c_raw = read_file(name + ".s2c");
    s.c2s = parse_stream(c2s_raw);
    s.s2c = parse_stream(s2c_raw);
    std::printf("== %s: recorded c2s %zu bytes, s2c %zu bytes\n", name.c_str(), c2s_raw.size(),
                s2c_raw.size());
    print_composition("c2s", s.c2s);
    print_composition("s2c", s.s2c);

    // ClientHello (RFC 5246 7.4.1.2): version(2) random(32) session_id<1> cipher_suites<2>
    // compression_methods<1> extensions<2>.
    bytes ch = find(s.c2s, 1)->body();
    s.client_random = sub(ch, 2, 32);
    size_t o = 34 + 1 + ch[34];
    o += 2 + be(ch, o, 2);
    o += 1 + ch[o];
    print_extensions("ClientHello", extensions(ch, o));
    // ServerHello (RFC 5246 7.4.1.3): version(2) random(32) session_id<1> suite(2) comp(1) extensions<2>.
    bytes sh = find(s.s2c, 2)->body();
    s.server_random = sub(sh, 2, 32);
    o = 34 + 1 + sh[34];
    s.suite = be(sh, o, 2);
    auto sh_ext = extensions(sh, o + 3);
    print_extensions("ServerHello", sh_ext);
    for (const auto& x : sh_ext)
        if (x.first == 0x0017) s.ems = true;  // extended_master_secret, RFC 7627
    std::printf("  suite 0x%04x %s, extended master secret: %s\n", s.suite,
                s.suite == 0x009c ? "TLS_RSA_WITH_AES_128_GCM_SHA256"
                                  : "TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256",
                s.ems ? "yes" : "no");

    // The stolen key, and the certificate in the recording (Certificate: list<3>, cert<3>, DER).
    FILE* kf = std::fopen(argv[2], "r");
    if (!kf) throw std::runtime_error("cannot open key");
    EVP_PKEY* stolen = PEM_read_PrivateKey(kf, nullptr, nullptr, nullptr);
    std::fclose(kf);
    bytes cert_body = find(s.s2c, 11)->body();
    bytes der = sub(cert_body, 6, be(cert_body, 3, 3));
    const unsigned char* dp = der.data();
    X509* cert = d2i_X509(nullptr, &dp, long(der.size()));
    char cn[64] = "";
    X509_NAME_get_text_by_NID(X509_get_subject_name(cert), NID_commonName, cn, sizeof cn);
    bool same = EVP_PKEY_eq(X509_get0_pubkey(cert), stolen) == 1;
    std::printf("  certificate CN=%s, RSA-%d, public key equals stolen key's: %s\n", cn,
                EVP_PKEY_get_bits(stolen), same ? "yes" : "no");

    if (find(s.s2c, 12)) attack_ecdhe(s, stolen, argv[3]);
    else attack_rsa(s, stolen, argv[3]);
    EVP_PKEY_free(stolen);
    X509_free(cert);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra fs_decrypt.cpp -o fs_decrypt -lcrypto
bash fs.sh
# -> recorded rsa session with AES128-GCM-SHA256: response 4103 bytes
# -> recorded ecdhe session with ECDHE-RSA-AES128-GCM-SHA256: response 4250 bytes
# -> server stopped
# -> == rsa: recorded c2s 514 bytes, s2c 5276 bytes
# ->   c2s handshake: ClientHello 103, ClientKeyExchange 258
# ->   c2s records: 112 267 6 45 53 31 = 514
# ->   s2c handshake: ServerHello 53, Certificate 791, ServerHelloDone 0, NewSessionTicket 182
# ->   s2c records: 62 800 9 191 6 45 4132 31 = 5276
# ->   ClientHello extensions (type:len): 35:0 22:0 23:0 13:42
# ->   ServerHello extensions (type:len): 65281:1 35:0 23:0
# ->   suite 0x009c TLS_RSA_WITH_AES_128_GCM_SHA256, extended master secret: yes
# ->   certificate CN=server.test, RSA-2048, public key equals stolen key's: yes
# ->   ServerKeyExchange: none  ClientKeyExchange body 258 = 2 + 256 (RSA ciphertext)
# ->   attack: RSA-decrypt CKE with stolen key -> premaster 48 bytes: 03 03 94 96 9c b9 ..
# ->     key log RSA line (check only):           03 03 94 96 9c b9 ..  equal: yes
# ->   master secret (RFC 7627) from stolen key: da 50 2c dd de 04 a1 a0 ..
# ->     key log CLIENT_RANDOM line (check only): da 50 2c dd de 04 a1 a0 ..  equal: yes
# ->   key block (attack): client_key ab 26 6a 36 ..  server_key 67 65 5d 07 ..
# ->                      client_iv c3 f6 1c 7d  server_iv 3e e0 f5 b9
# ->   c2s Finished  record   40 = 8 + 16 + 16  tag ok  verify_data matches PRF
# ->   c2s app data  record   48 = 8 + 24 + 16  tag ok  "GET /secret HTTP/1.0"
# ->   c2s alert     record   26 = 8 + 2 + 16  tag ok  level 1 desc 0
# ->   s2c Finished  record   40 = 8 + 16 + 16  tag ok  verify_data matches PRF
# ->   s2c app data  record 4127 = 8 + 4103 + 16  tag ok  "HTTP/1.0 200 ok"
# ->   s2c alert     record   26 = 8 + 2 + 16  tag ok  level 1 desc 0
# -> == ecdhe: recorded c2s 313 bytes, s2c 5736 bytes
# ->   c2s handshake: ClientHello 127, ClientKeyExchange 33
# ->   c2s records: 136 42 6 45 53 31 = 313
# ->   s2c handshake: ServerHello 61, Certificate 791, ServerKeyExchange 296, ServerHelloDone 0, NewSessionTicket 182
# ->   s2c records: 70 800 305 9 191 6 45 4279 31 = 5736
# ->   ClientHello extensions (type:len): 11:4 10:12 35:0 22:0 23:0 13:42
# ->   ServerHello extensions (type:len): 65281:1 11:4 35:0 23:0
# ->   suite 0xc02f TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256, extended master secret: yes
# ->   certificate CN=server.test, RSA-2048, public key equals stolen key's: yes
# ->   ServerKeyExchange body 296 = 4 + 32 (Q_S) + 2 + 2 + 256 (signature)
# ->     curve 0x001d (x25519), Q_S a4 3e ef a7 .., sig alg 0x0804
# ->     signature checked with the stolen key's public part: valid
# ->   ClientKeyExchange body 33 = 1 + 32 (Q_C e8 e7 83 f8 ..)
# ->   premaster = X25519(k_S, Q_C) = X25519(k_C, Q_S): recording has Q_S, Q_C but no k_S, k_C; stop
# ->   control: same decryptor, master secret taken from the client key log
# ->   key block (key log): client_key a2 ff 8c 68 ..  server_key bc 2a b7 9e ..
# ->                       client_iv 97 99 1a 98  server_iv 6c 98 d5 5a
# ->   c2s Finished  record   40 = 8 + 16 + 16  tag ok  verify_data matches PRF
# ->   c2s app data  record   48 = 8 + 24 + 16  tag ok  "GET /secret HTTP/1.0"
# ->   c2s alert     record   26 = 8 + 2 + 16  tag ok  level 1 desc 0
# ->   s2c Finished  record   40 = 8 + 16 + 16  tag ok  verify_data matches PRF
# ->   s2c app data  record 4274 = 8 + 4250 + 16  tag ok  "HTTP/1.0 200 ok"
# ->   s2c alert     record   26 = 8 + 2 + 16  tag ok  level 1 desc 0
```

</details>

Phiên RSA mở hoàn toàn. Bảng dưới đi theo từng bước chương trình đã làm, với giá trị của lần chạy trên:

<div align="center">

| Bước | Trong output | Cách tính | Nguồn |
|:---|:---|:---|:---|
| Pre-master secret | 48 byte, `03 03 94 96 ..` | Giải mã RSA 256 byte bản mã trong ClientKeyExchange | [RFC 5246 mục 7.4.7.1](https://www.rfc-editor.org/rfc/rfc5246#section-7.4.7.1) |
| Master secret | 48 byte, `da 50 2c dd ..` | PRF với nhãn `extended master secret`, trên bản băm từ ClientHello tới ClientKeyExchange | [RFC 7627 mục 4](https://www.rfc-editor.org/rfc/rfc7627#section-4) |
| Key block | 40 byte | PRF với nhãn `key expansion`, trên server random và client random | [RFC 5246 mục 6.3](https://www.rfc-editor.org/rfc/rfc5246#section-6.3) |
| Record | 40 = 8 + 16 + 16 byte | Nonce tường minh, bản rõ, tag | [RFC 5288 mục 3](https://www.rfc-editor.org/rfc/rfc5288#section-3) |

</div>

- **Pre-master secret.** Thân ClientKeyExchange dài 258 = 2 + 256 byte: 2 byte độ dài, rồi bản mã RSA-2048 dài đúng bằng modulus. Giải mã và bỏ padding PKCS#1 v1.5 ([RFC 5246 mục 4.7](https://www.rfc-editor.org/rfc/rfc5246#section-4.7)) ra 48 byte. Hai byte đầu `03 03` là `client_version` của TLS 1.2, 46 byte sau là số ngẫu nhiên. Key log của OpenSSL có dòng `RSA` ghi đúng giá trị này, và hai giá trị bằng nhau.
- **Master secret.** ServerHello có extension `0x0017`, nên phiên dùng extended master secret ([RFC 7627 mục 5.1](https://www.rfc-editor.org/rfc/rfc7627#section-5.1)). Bản băm SHA-256 phủ mọi thông điệp handshake từ ClientHello tới ClientKeyExchange. PRF của TLS 1.2 dựng trên HMAC ([hmac.md](../../hash/hmac/hmac.md) mục 9.2). Kết quả bằng dòng `CLIENT_RANDOM` của key log.
- **Key block.** 40 byte chia thành 16 + 16 + 4 + 4: khóa AES-128 của client, của server, rồi IV ẩn 4 byte của mỗi chiều. AES-GCM đã xác thực record, nên không có khóa MAC ([aes-gcm.md](../../encryption/aes-gcm/aes-gcm.md) mục 12.2).
- **Record.** Mỗi record là 8 byte nonce tường minh, bản rõ, và 16 byte tag. Finished dài 40 = 8 + 16 + 16 byte, với 16 byte bản rõ là 4 byte header handshake và 12 byte `verify_data`. Chương trình tính lại `verify_data` bằng PRF và thấy khớp ([message.md](../../../network/application/tls/message/message.md) mục 8.2). Request dài 48 = 8 + 24 + 16 byte, với 24 byte là `GET /secret HTTP/1.0\r\n\r\n`. Mỗi chiều có một alert dài 26 = 8 + 2 + 16 byte, là `close_notify` mức warning (level 1, desc 0): `s_server -www` đóng kết nối sau khi trả trang, và `s_client` đáp lại bằng alert của nó. Response dài 4127 = 8 + 4103 + 16 byte, đúng 4103 byte mà `s_client` nhận.

Phiên ECDHE dùng cùng chứng chỉ và cùng khóa, nhưng khóa lấy được không mở được nó:

- **ServerKeyExchange dài 296 byte**, bằng 4 + 32 + 2 + 2 + 256. Đó là loại đường cong, mã nhóm `0x001d` (x25519) và 1 byte độ dài, rồi khóa công khai tạm 32 byte của server. Sau khóa là scheme chữ ký `0x0804` (rsa_pss_rsae_sha256), 2 byte độ dài, rồi chữ ký RSA 256 byte. Bảng trường và bước kiểm của client nằm ở message.md mục 8.1, còn vai trò của thông điệp trong ECDHE ở mục 4.1. Khóa lấy được kiểm chữ ký này thấy đúng (`valid`). Đó là việc duy nhất nó làm được ở phiên này.
- **ClientKeyExchange dài 33 = 1 + 32 byte**, chỉ là khóa công khai tạm của client. Không có bản mã RSA nào để giải mã.
- **Pre-master secret cần một khóa riêng tạm.** Nó là X25519 của $k_S$ và $Q_C$, hay của $k_C$ và $Q_S$. Bản ghi chỉ có $Q_S$ và $Q_C$. Tìm $k_S$ từ $Q_S$ là bài toán logarit rời rạc trên đường cong. Phương pháp rho của Pollard, tấn công tổng quát vào bài toán này, cần khoảng $2^{125.8}$ phép cộng điểm với Curve25519 ([ecdh.md](../ecdh/ecdh.md) mục 10).
- **Bản ghi đủ, chỉ thiếu khóa tạm.** Bước đối chứng lấy master secret từ dòng `CLIENT_RANDOM` của key log, và cùng chương trình giải mã được mọi record của phiên ECDHE. Vậy bản ghi đủ và chương trình đúng. Thứ kẻ tấn công thiếu là một khóa riêng tạm, mà `s_server` và `s_client` đã bỏ đi.

Số byte ghi được ở mỗi chiều là tổng các record trên dòng `records`. Mỗi thông điệp handshake đi trong một record riêng, dài $5 + 4$ byte header cộng thân thông điệp, như $112 = 5 + 4 + 103$ của ClientHello phiên RSA. Hai phiên chênh nhau ở năm record:

- **Chiều client ngắn hơn $514 - 313 = 201 = 225 - 24$ byte.** Record ClientKeyExchange ngắn đi $267 - 42 = 225$ byte, vì thân chỉ dài 33 byte thay vì 258. Record ClientHello dài thêm $136 - 112 = 24$ byte, vì có thêm hai extension: `ec_point_formats` (loại 11, 4 + 4 byte) và `supported_groups` (loại 10, 4 + 12 byte). Client OpenSSL bỏ hai extension này khi không đề nghị suite ECC nào và không nói TLS 1.3 ([extensions_clnt.c dòng 111](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L111), [dòng 167-168](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L167-L168), [dòng 199-205](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L199-L205)).
- **Chiều server dài hơn $5736 - 5276 = 460 = 8 + 305 + 147$ byte.** ServerHello có thêm `ec_point_formats` 8 byte. Record ServerKeyExchange dài $5 + 4 + 296 = 305$ byte. Trang trạng thái của `s_server -www` dài hơn $4250 - 4103 = 147$ byte. Trang đó mô tả phiên: tên suite dài thêm 10 ký tự (`ECDHE-RSA-`) ở ba chỗ, và có thêm hai dòng liệt kê nhóm, dài 117 byte. Lệnh `diff rsa.resp ecdhe.resp` in ra các dòng đó.

Cả hai phiên đều có thông điệp NewSessionTicket (loại 4) gửi ở dạng bản rõ, trước ChangeCipherSpec của server. Mục 6.3 dùng đúng chi tiết đó.

> Với RSA key transport, khóa riêng của chứng chỉ là khóa giải mã của mọi phiên từng dùng chứng chỉ đó. Với ECDHE, cùng khóa đó chỉ còn là khóa ký.

## 4. ECDHE trong TLS

### 4.1. TLS 1.2

Trong TLS 1.2, cipher suite quyết định cách trao đổi khóa. RFC 8422 định nghĩa ba thuật toán, đều dùng ECDH tạm để tính pre-master secret: ECDHE_ECDSA, ECDHE_RSA, và ECDH_anon không có chữ ký ([RFC 8422 mục 2](https://www.rfc-editor.org/rfc/rfc8422#section-2)). Một handshake ECDHE đi như sau:

1. Server chọn một suite ECDHE và một nhóm có trong `supported_groups` của client, theo quy tắc ở cuối mục này, rồi sinh khóa tạm. OpenSSL kiểm trường `s->s3.tmp.pkey` phải còn rỗng, rồi sinh khóa tạm mới vào đó ở mỗi handshake ([statem_srvr.c dòng 2512-2533](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L2512-L2533)).
2. ServerKeyExchange mang `ServerECDHParams`: loại đường cong, mã nhóm và khóa công khai tạm. Chữ ký của server phủ `client_random + server_random + params` ([RFC 8422 mục 5.4](https://www.rfc-editor.org/rfc/rfc8422#section-5.4)).
3. Client kiểm chữ ký bằng khóa trong chứng chỉ, sinh khóa tạm của nó, và tính bí mật chung. Nó gửi khóa công khai tạm trong ClientKeyExchange ([RFC 8422 mục 5.7](https://www.rfc-editor.org/rfc/rfc8422#section-5.7)). Trong OpenSSL, khóa riêng tạm của client chỉ là biến cục bộ của hàm dựng ClientKeyExchange ([statem_clnt.c dòng 2961-3003](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L2961-L3003)).
4. Server tính cùng bí mật chung từ khóa của client. Pre-master secret là tọa độ x của điểm chung với đường cong NIST, và là output của X25519 hay X448. Với X25519 nó luôn dài đúng 32 byte, và bên nào ra giá trị toàn byte 0 thì MUST dừng handshake ([RFC 8422 mục 5.10](https://www.rfc-editor.org/rfc/rfc8422#section-5.10)).
5. Hai bên tính master secret từ pre-master secret, như phiên RSA ở mục 3.

Byte thật của ServerKeyExchange với chữ ký ECDSA P-256, cùng bước kiểm của client cho từng trường, nằm ở [message.md](../../../network/application/tls/message/message.md) mục 8.1. Thân dài 112 byte ở đó, còn ở mục 3 là 296 byte, vì chữ ký RSA-2048 dài 256 byte thay vì 72 byte. Chữ ký của server không phủ cipher suite, và tấn công Logjam đã khai thác đúng chỗ đó (message.md mục 8.3). Khóa tạm của client không được ký, trừ khi client có chứng chỉ. Mục 5 cho thấy mỗi khóa được bảo vệ ra sao.

Quy tắc chọn nhóm ở bước 1 do bản cài quyết định. RFC 8422 chỉ đòi server dùng danh sách nhóm của client để chọn suite, và chỉ chọn suite ECC khi hoàn tất được handshake với một nhóm mà client hỗ trợ ([RFC 8422 mục 5.1](https://www.rfc-editor.org/rfc/rfc8422#section-5.1)). OpenSSL 3.0.2 làm như sau:

- **Thứ tự của client thắng.** Server lấy nhóm đầu tiên trong `supported_groups` của client mà chính nó cũng cho phép ([statem_srvr.c dòng 2520](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L2520), [t1_lib.c dòng 596](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L596)). Khi server bật `SSL_OP_CIPHER_SERVER_PREFERENCE`, như tùy chọn `-serverpref` của `s_server` ([ssl_conf.c dòng 692](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_conf.c#L692), [dòng 771](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_conf.c#L771)), thứ tự là của server ([t1_lib.c dòng 623-633](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L623-L633)).
- **Không có nhóm chung thì không có ECDHE.** Khi chọn suite, `ssl3_choose_cipher` chỉ nhận một suite ECDHE nếu hai bên có ít nhất một nhóm chung ([s3_lib.c dòng 4270-4271](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L4270-L4271), [t1_lib.c dòng 959-963](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L959-L963)). Nếu không, server bỏ qua suite đó và xét suite kế tiếp.

Script dưới đây chạy bốn ca, mỗi ca một kết nối TLS 1.2, và đọc nhóm trong ServerKeyExchange từ output `-msg` của `s_client`. Client luôn liệt kê x25519 rồi secp256r1. Server có chứng chỉ RSA-2048 tự ký và nhận cả suite ECDHE lẫn suite RSA key transport:

<details>
<summary>Code</summary>

```bash
# Shows how an OpenSSL TLS 1.2 server picks the ECDHE group, and what it does when the client
# and the server share no group:
#   1. no -serverpref: the first group of the client's supported_groups the server also allows
#   2. -serverpref:    the first group of the server's -groups list the client also offers
#   3. no shared group, client also offers an RSA key transport suite: silent fallback to it
#   4. no shared group, client offers only ECDHE: handshake_failure, "no shared cipher"
# One connection per case, TLS 1.2 on both sides. Values are read from the handshake bytes
# that s_client -msg prints. The server uses a throwaway self-signed RSA-2048 test certificate.
# Run: bash group12.sh   (uses 127.0.0.1 port 47350)
set -euo pipefail

D=$(mktemp -d)
SRV=""
cleanup() {
  if [ -n "$SRV" ] && kill -0 "$SRV" 2>/dev/null; then kill "$SRV"; fi
  rm -rf "$D"
}
trap cleanup EXIT

openssl req -x509 -newkey rsa:2048 -nodes -keyout "$D/key.pem" -out "$D/cert.pem" \
  -days 1 -subj /CN=localhost >/dev/null 2>&1

ECDHE=ECDHE-RSA-AES128-GCM-SHA256
RSA=AES128-GCM-SHA256
SCIPHER="$ECDHE:$RSA"

# run_case N SERVER_ARGS CLIENT_ARGS: one s_server process, one s_client connection
run_case() {
  local n=$1 sargs=$2 cargs=$3
  openssl s_server -accept 127.0.0.1:47350 -cert "$D/cert.pem" -key "$D/key.pem" -naccept 1 \
    -www -tls1_2 -cipher "$SCIPHER" $sargs </dev/null >"$D/s$n.out" 2>"$D/s$n.err" &
  SRV=$!
  until grep -q '^ACCEPT' "$D/s$n.out"; do
    kill -0 "$SRV" 2>/dev/null || { echo "s_server failed in case $n" >&2; exit 1; }
    sleep 0.05
  done
  openssl s_client -connect 127.0.0.1:47350 -brief -msg -tls1_2 $cargs \
    </dev/null >"$D/c$n.out" 2>"$D/c$n.err" || true
  for _ in $(seq 40); do kill -0 "$SRV" 2>/dev/null || break; sleep 0.05; done
  if kill -0 "$SRV" 2>/dev/null; then kill "$SRV"; fi
  wait "$SRV" || true
  SRV=""
  printf '%s\n' "$sargs" "$cargs" >"$D/args$n"
}

echo "E = $ECDHE, R = $RSA"
echo "both sides: -tls1_2; server -cipher E:R"
run_case 1 "-groups P-256:X25519" "-groups X25519:P-256 -cipher $ECDHE"
run_case 2 "-groups P-256:X25519 -serverpref" "-groups X25519:P-256 -cipher $ECDHE"
run_case 3 "-groups P-384" "-groups X25519:P-256 -cipher $ECDHE:$RSA"
run_case 4 "-groups P-384" "-groups X25519:P-256 -cipher $ECDHE"

python3 - "$D" "$ECDHE" "$RSA" <<'EOF'
import re, sys
d, ecdhe, rsa = sys.argv[1:4]
NAMES = {0x17: "secp256r1", 0x18: "secp384r1", 0x1d: "x25519"}
HEXLINE = re.compile(r"^    [0-9a-f]{2}( [0-9a-f]{2})*$")

def records(path):
    # [(direction, kind, bytes)] for every Handshake / Alert record printed by -msg
    out, cur = [], None
    for line in open(path, errors="replace"):
        if line.startswith((">>>", "<<<")):
            cur = None
            kind = "hs" if "Handshake" in line else "alert" if "Alert" in line else None
            if kind:
                cur = [line[:3], kind, bytearray()]
                out.append(cur)
        elif cur is not None and HEXLINE.match(line):
            cur[2] += bytes.fromhex(line)
        else:
            cur = None
    return [(a, k, bytes(b)) for a, k, b in out]

def supported_groups(ch):
    # walk the ClientHello to its extensions, return the supported_groups (10) list
    i = 4 + 2 + 32
    i += 1 + ch[i]                                  # session id
    i += 2 + int.from_bytes(ch[i:i + 2], "big")     # cipher suites
    i += 1 + ch[i]                                  # compression methods
    end, i = i + 2 + int.from_bytes(ch[i:i + 2], "big"), i + 2
    while i < end:
        t, n = int.from_bytes(ch[i:i + 2], "big"), int.from_bytes(ch[i + 2:i + 4], "big")
        if t == 10:
            data = ch[i + 6:i + 4 + n]
            return [int.from_bytes(data[j:j + 2], "big") for j in range(0, len(data), 2)]
        i += 4 + n
    return []

def short_error(line):
    # error:CODE:LIB:func:reason:../path/file.c:LINE:extra -> reason (file.c:LINE)
    f = line.strip().split(":")
    return f"{f[4]} ({f[5].rsplit('/', 1)[1]}:{f[6]})"

def abbrev(text):
    return text.replace(ecdhe, "E").replace(rsa, "R")

offered = set()
for n in range(1, 5):
    recs = records(f"{d}/c{n}.out")
    ch = [b for a, k, b in recs if a == ">>>" and k == "hs" and b[0] == 1][0]
    offered.add(tuple(supported_groups(ch)))
for groups in offered:
    print("ClientHello supported_groups, cases 1-4: " + ", ".join(NAMES[g] for g in groups))

for n in range(1, 5):
    sargs, cargs = open(f"{d}/args{n}").read().split("\n")[:2]
    cargs = abbrev(cargs)
    print(f"== {n}. server {sargs}; client {cargs}")
    recs = records(f"{d}/c{n}.out")
    from_srv = [b for a, k, b in recs if a == "<<<" and k == "hs"]
    types = " ".join(str(b[0]) for b in from_srv) or "none"
    parts = [f"server messages: {types}"]
    ske = [b for b in from_srv if b[0] == 12]
    if ske:
        g = int.from_bytes(ske[0][5:7], "big")
        parts.append(f"SKE curve_type {ske[0][4]} group 0x{g:04x} ({NAMES.get(g, '?')})")
    else:
        parts.append("no ServerKeyExchange")
    cipher = "(none)"
    for line in open(f"{d}/c{n}.err"):
        if line.startswith("Ciphersuite: "):
            cipher = line.split(": ", 1)[1].strip()
    parts.append(f"cipher {abbrev(cipher)}")
    print("   " + "; ".join(parts))
    for a, k, b in recs:
        if k == "alert" and a == "<<<":
            level = {1: "warning", 2: "fatal"}[b[0]]
            name = {40: "handshake_failure"}.get(b[1], "?")
            print(f"   client received alert: {level} {b[1]} ({name})")
    for side, path in (("server", f"{d}/s{n}.err"), ("server", f"{d}/s{n}.out"),
                       ("client", f"{d}/c{n}.err")):
        for line in open(path):
            if ":error:" in line:
                print(f"   {side} error: {short_error(line[line.index('error:'):])}")
EOF
```

</details>

<details>
<summary>Output</summary>

```bash
bash group12.sh
# -> E = ECDHE-RSA-AES128-GCM-SHA256, R = AES128-GCM-SHA256
# -> both sides: -tls1_2; server -cipher E:R
# -> ClientHello supported_groups, cases 1-4: x25519, secp256r1
# -> == 1. server -groups P-256:X25519; client -groups X25519:P-256 -cipher E
# ->    server messages: 2 11 12 14 4 20; SKE curve_type 3 group 0x001d (x25519); cipher E
# -> == 2. server -groups P-256:X25519 -serverpref; client -groups X25519:P-256 -cipher E
# ->    server messages: 2 11 12 14 4 20; SKE curve_type 3 group 0x0017 (secp256r1); cipher E
# -> == 3. server -groups P-384; client -groups X25519:P-256 -cipher E:R
# ->    server messages: 2 11 14 4 20; no ServerKeyExchange; cipher R
# -> == 4. server -groups P-384; client -groups X25519:P-256 -cipher E
# ->    server messages: none; no ServerKeyExchange; cipher (none)
# ->    client received alert: fatal 40 (handshake_failure)
# ->    server error: no shared cipher (statem_srvr.c:2220)
# ->    client error: sslv3 alert handshake failure (rec_layer_s3.c:1593)
```

</details>

Dòng `server messages` liệt kê loại các thông điệp handshake server gửi: 2 ServerHello, 11 Certificate, 12 ServerKeyExchange, 14 ServerHelloDone, 4 NewSessionTicket và 20 Finished.

- **Ca 1 và 2: thứ tự nào thắng.** Server liệt kê secp256r1 trước x25519, ngược với client. Không có `-serverpref`, ServerKeyExchange mang `0x001d`, tức x25519, nhóm client thích nhất. Có `-serverpref`, nó mang `0x0017`, tức secp256r1.
- **Ca 3: rơi sang RSA key transport mà không báo lỗi.** Server chỉ nhận P-384, nhóm mà client không có. Suite ECDHE bị bỏ qua, và server chọn `AES128-GCM-SHA256`, suite RSA key transport mà client cũng đề nghị. Server không gửi ServerKeyExchange, và không bên nào gửi alert. Kết nối vẫn chạy, nhưng đã mất forward secrecy: khóa riêng RSA lộ về sau là giải mã được nó, như phiên RSA ở mục 3.
- **Ca 4: không còn suite nào để chọn.** Client chỉ đề nghị suite ECDHE, nên server gửi alert `handshake_failure` (40) và ghi lỗi `no shared cipher` ([statem_srvr.c dòng 2215-2221](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L2215-L2221)).

### 4.2. TLS 1.3

TLS 1.3 bỏ ServerKeyExchange và ClientKeyExchange. Khóa công khai tạm đi trong extension `key_share` của ClientHello và ServerHello, nên handshake chỉ cần một lượt đi về ([handshake.md](../../../network/application/tls/handshake/handshake.md) mục 3). `key_share` là danh sách `KeyShareEntry`, mỗi entry gồm mã nhóm và trường `key_exchange` chứa khóa công khai tạm. Note này gọi trường `key_exchange` đó là share. Tên nhóm trong TLS viết thường, như x25519, còn X25519 là tên hàm của RFC 7748.

Quy tắc của `supported_groups` và `key_share` ([RFC 8446 mục 4.2.8](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.8)), byte thật của chúng và các điểm kiểm của server OpenSSL nằm ở [client-hello.md](../../../network/application/tls/message/client-hello/client-hello.md) mục 4.3. Cách server chọn nhóm và HelloRetryRequest nằm ở [server-hello.md](../../../network/application/tls/message/server-hello/server-hello.md) mục 3 và 4. Note này chỉ cần thêm hai quy tắc. Thứ nhất, các share trong một ClientHello MUST được sinh độc lập, nên mỗi nhóm có khóa tạm riêng. Thứ hai, share của nhóm `ffdhe` là $Y = g^{x} \bmod p$ dạng big-endian, đệm byte 0 bên trái tới độ dài của $p$, và bên nhận MUST kiểm $1 < Y < p - 1$ ([RFC 8446 mục 4.2.8.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.8.1)). Định dạng share của nhóm x25519 và secp256r1 nằm ở [ecdh.md](../ecdh/ecdh.md) mục 11.

OpenSSL 3.0.2 chỉ gửi một share, cho nhóm đầu tiên trong danh sách mà nó cho phép. Comment trong code ghi "Make the number of key_shares sent configurable. For now, we just send one" ([extensions_clnt.c dòng 670-684](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L670-L684)). Client sinh khóa ngay khi dựng ClientHello ([dòng 605-637](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L605-L637)). Server sinh khóa của nó khi dựng `key_share` của ServerHello, trong hàm `tls_construct_stoc_key_share`, với tham số lấy từ khóa của client, rồi tính bí mật chung ngay ([extensions_srvr.c dòng 1631-1663](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1631-L1663)). Client tính bí mật chung khi nhận ServerHello ([extensions_clnt.c dòng 1848-1853](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L1848-L1853)).

Bí mật chung $Z$ đi vào key schedule ở đúng một chỗ ([RFC 8446 mục 7.1](https://www.rfc-editor.org/rfc/rfc8446#section-7.1)):

$$
\mathrm{HandshakeSecret} = \mathrm{HKDFExtract}\big(\mathrm{DeriveSecret}(\mathrm{EarlySecret}, \texttt{"derived"}, \texttt{""}),\ Z\big)
$$

Đối số đầu là salt, đối số sau là đầu vào (IKM) của HKDF-Extract ([hkdf.md](../../kdf/hkdf/hkdf.md) mục 3.1). Khi chỉ dùng PSK với `psk_ke`, $Z$ được thay bằng Hash.length byte 0. Mọi traffic secret của handshake và của dữ liệu đều sinh từ Handshake Secret ([key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md) mục 3), nên không có $Z$ thì không có khóa nào. key-schedule.md mục 4 tính lại cả chuỗi secret từ $Z$ của RFC 8448.

$Z$ giữ đúng độ dài của nhóm. Với nhóm `ffdhe`, nó được đệm byte 0 tới độ dài của $p$ ([RFC 8446 mục 7.4.1](https://www.rfc-editor.org/rfc/rfc8446#section-7.4.1)), trong khi TLS 1.2 cắt các byte 0 ở đầu $Z$ của Diffie-Hellman ([RFC 5246 mục 8.1.2](https://www.rfc-editor.org/rfc/rfc5246#section-8.1.2)). Quy tắc cho x25519 và secp256r1, gồm giữ byte 0 ở đầu tọa độ x và kiểm $Z$ toàn byte 0 của X25519, nằm ở ecdh.md mục 11.

Chứng chỉ của server chỉ dùng để ký CertificateVerify. Chữ ký phủ bản băm transcript từ ClientHello tới Certificate ([RFC 8446 mục 4.4.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.3)), trong đó có cả hai `key_share` (mục 5). Khi nối lại phiên, chế độ `psk_dhe_ke` vẫn trao đổi khóa (EC)DHE. Chế độ `psk_ke` bỏ bước đó, và server MUST NOT gửi `key_share` ([RFC 8446 mục 4.2.9](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.9)). Mục 6.4 bàn hệ quả cho forward secrecy.

### 4.3. Khóa trên dây

Script dưới đây chạy `s_server` và `s_client` với `-msg`, rồi đọc khóa tạm từ hex của từng thông điệp handshake bằng một đoạn Python. Chứng chỉ là RSA-2048 tự ký. Script có bốn phần: năm kết nối TLS 1.3 tới cùng một process `s_server`, năm kết nối TLS 1.2 ECDHE, một kết nối TLS 1.3 cho mỗi nhóm để đo kích thước, và một ClientHello liệt kê ba nhóm:

<details>
<summary>Code</summary>

```bash
# Shows the ephemeral key shares that openssl s_client / s_server put on the wire:
#   1. TLS 1.3: a new key_share on both sides for every connection (x25519)
#   2. TLS 1.2 ECDHE: a new ServerKeyExchange / ClientKeyExchange key every connection
#   3. TLS 1.3: key_exchange size and ClientHello size for each group
#   4. how many key shares the client sends, and the HelloRetryRequest when the server
#      wants another group
# Values are read from the handshake bytes that s_client -msg prints (ClientHello,
# ServerHello, ServerKeyExchange and ClientKeyExchange are plaintext).
# The server uses a throwaway self-signed RSA-2048 test certificate made below.
# Run: bash shares.sh   (uses 127.0.0.1 ports 47320-47323)
set -euo pipefail

D=$(mktemp -d)
SRV=""
cleanup() {
  if [ -n "$SRV" ] && kill -0 "$SRV" 2>/dev/null; then kill "$SRV"; fi
  rm -rf "$D"
}
trap cleanup EXIT

openssl req -x509 -newkey rsa:2048 -nodes -keyout "$D/key.pem" -out "$D/cert.pem" \
  -days 1 -subj /CN=localhost >/dev/null 2>&1

# start_server PORT LOG ARGS...: one s_server process, wait until it listens
start_server() {
  local port=$1 log=$2
  shift 2
  openssl s_server -accept "127.0.0.1:${port}" -cert "$D/cert.pem" -key "$D/key.pem" \
    -www "$@" </dev/null >"$log" 2>&1 &
  SRV=$!
  until grep -q '^ACCEPT' "$log"; do
    kill -0 "$SRV" 2>/dev/null || { echo "s_server failed on port ${port}" >&2; exit 1; }
    sleep 0.05
  done
}

# client PORT OUT ARGS...: one connection, handshake messages in hex go to OUT
client() {
  local port=$1 out=$2
  shift 2
  openssl s_client -connect "127.0.0.1:${port}" -msg "$@" </dev/null >"$out" 2>&1 || true
}

stop_server() { wait "$SRV" || true; SRV=""; }

# 1. TLS 1.3, five connections to one s_server process
start_server 47320 "$D/s1.log" -groups X25519 -naccept 5
for i in 1 2 3 4 5; do client 47320 "$D/p1_$i" -tls1_3 -groups X25519; done
stop_server

# 2. TLS 1.2 ECDHE, five connections to one s_server process
C12=ECDHE-RSA-AES128-GCM-SHA256
start_server 47321 "$D/s2.log" -groups X25519 -cipher "$C12" -naccept 5
for i in 1 2 3 4 5; do client 47321 "$D/p2_$i" -tls1_2 -groups X25519 -cipher "$C12"; done
stop_server

# 3. one TLS 1.3 connection per group, the same group on both sides
GROUPS3="X25519 X448 P-256 P-384 P-521 ffdhe2048 ffdhe3072 ffdhe4096 ffdhe6144 ffdhe8192 brainpoolP256r1"
for g in $GROUPS3; do
  start_server 47322 "$D/s3.log" -groups "$g" -naccept 1
  client 47322 "$D/p3_$g" -tls1_3 -groups "$g"
  stop_server
done

# 4a. client offers three groups, server has its default group list
start_server 47323 "$D/s4.log" -naccept 1
client 47323 "$D/p4a" -tls1_3 -groups X25519:P-256:X448
stop_server
# 4b. server accepts only the client's second group: HelloRetryRequest
start_server 47323 "$D/s4.log" -groups P-256 -naccept 1
client 47323 "$D/p4b" -tls1_3 -groups X25519:P-256
stop_server

python3 - "$D" "$GROUPS3" <<'EOF'
import re, sys
d, groups3 = sys.argv[1], sys.argv[2].split()
NAMES = {0x17: "secp256r1", 0x18: "secp384r1", 0x19: "secp521r1", 0x1a: "brainpoolP256r1",
         0x1d: "x25519", 0x1e: "x448", 0x100: "ffdhe2048", 0x101: "ffdhe3072",
         0x102: "ffdhe4096", 0x103: "ffdhe6144", 0x104: "ffdhe8192"}
HEXLINE = re.compile(r"^    [0-9a-f]{2}( [0-9a-f]{2})*$")
HRR_RANDOM = bytes.fromhex("cf21ad74e59a6111be1d8c021e65b891c2a211167abb8c5e079e09e2c8a8339c")

def messages(path):
    # [(direction, name, bytes)] for every handshake message printed by -msg
    out, cur = [], None
    for line in open(path, errors="replace"):
        if line.startswith((">>>", "<<<")):
            cur = None
            if "Handshake" in line:
                cur = [line[:3], line.rsplit(",", 1)[1].strip(), bytearray()]
                out.append(cur)
        elif cur is not None and HEXLINE.match(line):
            cur[2] += bytes.fromhex(line)
        else:
            cur = None
    return [(a, b, bytes(c)) for a, b, c in out]

def u16(b, i): return int.from_bytes(b[i:i + 2], "big")

def extensions(msg, client_hello):
    # walk ClientHello / ServerHello up to the extensions, return {type: data}
    i = 4 + 2 + 32
    i += 1 + msg[i]                      # session id
    if client_hello:
        i += 2 + u16(msg, i)             # cipher suites
        i += 1 + msg[i]                  # compression methods
    else:
        i += 2 + 1                       # cipher suite, compression method
    end, i, ext = i + 2 + u16(msg, i), i + 2, {}
    while i < end:
        t, n = u16(msg, i), u16(msg, i + 2)
        ext[t] = msg[i + 4:i + 4 + n]
        i += 4 + n
    return ext

def ch_shares(ext):
    data, i, out = ext[51], 2, []
    while i < len(data):
        g, n = u16(data, i), u16(data, i + 2)
        out.append((g, data[i + 4:i + 4 + n]))
        i += 4 + n
    return out

def ch_groups(ext):
    data = ext[10]
    return [u16(data, i) for i in range(2, len(data), 2)]

def sh_share(ext):
    data = ext[51]
    return u16(data, 0), data[4:4 + u16(data, 2)]

def find(msgs, name, k=0):
    return [m for _, n, m in msgs if n == name][k]

def hex8(b): return b[:8].hex()

print("== 1. TLS 1.3, x25519, 5 connections to one s_server process")
cs, ss = [], []
for i in range(1, 6):
    m = messages(f"{d}/p1_{i}")
    c = ch_shares(extensions(find(m, "ClientHello"), True))[0][1]
    s = sh_share(extensions(find(m, "ServerHello"), False))[1]
    cs.append(c); ss.append(s)
    print(f"conn {i}: client key_share {hex8(c)}...  server key_share {hex8(s)}...")
print(f"distinct: client {len(set(cs))} of 5, server {len(set(ss))} of 5")

print("== 2. TLS 1.2, ECDHE-RSA-AES128-GCM-SHA256, x25519, 5 connections to one s_server process")
cs, ss = [], []
for i in range(1, 6):
    m = messages(f"{d}/p2_{i}")
    ske, cke = find(m, "ServerKeyExchange"), find(m, "ClientKeyExchange")
    curve_type, group, n = ske[4], u16(ske, 5), ske[7]
    s, c = ske[8:8 + n], cke[5:5 + cke[4]]
    cs.append(c); ss.append(s)
    print(f"conn {i}: SKE curve_type {curve_type} group 0x{group:04x} key {hex8(s)}...  "
          f"CKE key {hex8(c)}...")
print(f"distinct: server (SKE) {len(set(ss))} of 5, client (CKE) {len(set(cs))} of 5")

print("== 3. TLS 1.3, one connection per group; sizes in bytes, ClientHello with its 4-byte header")
print(f"{'-groups':16}{'code':>7}{'CH share':>10}{'SH share':>10}{'byte0':>7}"
      f"{'ClientHello':>13}{'CH - share':>12}")
for g in groups3:
    path = f"{d}/p3_{g}"
    m = messages(path)
    if not any(n == "ServerHello" for _, n, _ in m):
        err = [l.strip() for l in open(path) if ":error:" in l][0]
        print(f"{g:16}  not usable: {err.split(':')[-1]}")
        continue
    ch = find(m, "ClientHello")
    (code, c), = ch_shares(extensions(ch, True))
    scode, s = sh_share(extensions(find(m, "ServerHello"), False))
    byte0 = f"{c[0]:02x}" if code in (0x17, 0x18, 0x19) else "-"
    print(f"{g:16} 0x{code:04x}{len(c):10}{len(s):10}{byte0:>7}{len(ch):13}{len(ch) - len(c):12}")

print("== 4. how many key shares the client sends")
m = messages(f"{d}/p4a")
ext = extensions(find(m, "ClientHello"), True)
groups = ", ".join(NAMES[g] for g in ch_groups(ext))
shares = ch_shares(ext)
print(f"-groups X25519:P-256:X448: supported_groups [{groups}]")
print(f"  key_share: {len(shares)} KeyShareEntry: "
      + ", ".join(f"{NAMES[g]} ({len(k)} bytes)" for g, k in shares))
m = messages(f"{d}/p4b")
chs = [x for _, n, x in m if n == "ClientHello"]
shs = [x for _, n, x in m if n == "ServerHello"]
hrr = shs[0]
sel = u16(extensions(hrr, False)[51], 0)
print(f"server -groups P-256, client -groups X25519:P-256: {len(chs)} ClientHello, "
      f"{len(shs)} ServerHello")
print(f"  ClientHello 1 key_share: "
      + ", ".join(f"{NAMES[g]} ({len(k)} bytes)" for g, k in ch_shares(extensions(chs[0], True))))
print(f"  ServerHello 1: random is the HRR value {hrr[6:38] == HRR_RANDOM}, "
      f"selected_group 0x{sel:04x} ({NAMES[sel]})")
print(f"  ClientHello 2 key_share: "
      + ", ".join(f"{NAMES[g]} ({len(k)} bytes)" for g, k in ch_shares(extensions(chs[1], True))))
g, k = sh_share(extensions(shs[1], False))
print(f"  ServerHello 2 key_share: {NAMES[g]} ({len(k)} bytes)")
EOF
```

</details>

<details>
<summary>Output</summary>

```bash
bash shares.sh
# -> == 1. TLS 1.3, x25519, 5 connections to one s_server process
# -> conn 1: client key_share c4af4fe3694b1e8e...  server key_share 4b40448cb2ecdcbe...
# -> conn 2: client key_share 042b1eb0e7e5f0b7...  server key_share bf36849190d5978d...
# -> conn 3: client key_share 2153dfbd0bbed4c8...  server key_share fe5b141681acd2bb...
# -> conn 4: client key_share a93e0c22179406ff...  server key_share df0871399c68df28...
# -> conn 5: client key_share 66ea42f316f3c742...  server key_share 9ef361a86d526786...
# -> distinct: client 5 of 5, server 5 of 5
# -> == 2. TLS 1.2, ECDHE-RSA-AES128-GCM-SHA256, x25519, 5 connections to one s_server process
# -> conn 1: SKE curve_type 3 group 0x001d key 805794d7c1e774f1...  CKE key 06ffe21e2c7261c2...
# -> conn 2: SKE curve_type 3 group 0x001d key 6601e82af288d7af...  CKE key 72ac958f17f80e1d...
# -> conn 3: SKE curve_type 3 group 0x001d key 0ae13a82b564611a...  CKE key daf518697359f0b9...
# -> conn 4: SKE curve_type 3 group 0x001d key 7347557d8a99ad58...  CKE key 943dcf3fa8611917...
# -> conn 5: SKE curve_type 3 group 0x001d key e31bb9f6443c89f1...  CKE key 1d1665ede72a5021...
# -> distinct: server (SKE) 5 of 5, client (CKE) 5 of 5
# -> == 3. TLS 1.3, one connection per group; sizes in bytes, ClientHello with its 4-byte header
# -> -groups            code  CH share  SH share  byte0  ClientHello  CH - share
# -> X25519           0x001d        32        32      -          202         170
# -> X448             0x001e        56        56      -          226         170
# -> P-256            0x0017        65        65     04          235         170
# -> P-384            0x0018        97        97     04          267         170
# -> P-521            0x0019       133       133     04          303         170
# -> ffdhe2048        0x0100       256       256      -          418         162
# -> ffdhe3072        0x0101       384       384      -          546         162
# -> ffdhe4096        0x0102       512       512      -          674         162
# -> ffdhe6144        0x0103       768       768      -          930         162
# -> ffdhe8192        0x0104      1024      1024      -         1186         162
# -> brainpoolP256r1   not usable: No groups enabled for max supported SSL/TLS version
# -> == 4. how many key shares the client sends
# -> -groups X25519:P-256:X448: supported_groups [x25519, secp256r1, x448]
# ->   key_share: 1 KeyShareEntry: x25519 (32 bytes)
# -> server -groups P-256, client -groups X25519:P-256: 2 ClientHello, 2 ServerHello
# ->   ClientHello 1 key_share: x25519 (32 bytes)
# ->   ServerHello 1: random is the HRR value True, selected_group 0x0017 (secp256r1)
# ->   ClientHello 2 key_share: secp256r1 (65 bytes)
# ->   ServerHello 2 key_share: secp256r1 (65 bytes)
```

</details>

- **Mỗi kết nối một cặp khóa mới, ở cả hai phía.** Năm kết nối TLS 1.3 cho năm khóa client và năm khóa server khác nhau, so trên cả 32 byte. TLS 1.2 cũng vậy, với khóa trong ServerKeyExchange và ClientKeyExchange. Năm kết nối đi tới cùng một process `s_server` mà khóa của server vẫn khác nhau, vậy server không giữ khóa tạm từ kết nối này sang kết nối khác. Mục 6.2 nói vì sao điều này quan trọng.
- **Kích thước share theo nhóm** khớp [RFC 8446 mục 4.2.8.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.8.1) và [4.2.8.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.8.2). X25519 và X448 dài 32 và 56 byte. Nhóm `secp` là điểm không nén `04 || X || Y`, dài $1 + 2\lceil m/8 \rceil$ byte với $m$ là số bit của trường, tức 65, 97 và 133 byte với $m$ bằng 256, 384 và 521. Nhóm `ffdhe` dài bằng $p$: từ 256 byte với $p$ 2048 bit tới 1024 byte với $p$ 8192 bit. Với các nhóm này, share của server dài bằng share của client, vì hai bên gửi cùng một loại khóa công khai. Nhóm lai ở mục 8 thì không.
- **ClientHello lớn lên đúng bằng share.** Cột cuối, độ dài ClientHello trừ độ dài share, không đổi: 170 byte với nhóm đường cong, 162 byte với nhóm `ffdhe`. 8 byte chênh là extension `ec_point_formats`, mà OpenSSL chỉ gửi khi có ít nhất một nhóm đường cong ([extensions_clnt.c dòng 141-149](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L141-L149) và [dòng 167](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L167)). ClientHello của `ffdhe8192` dài 1186 byte, gần sáu lần 202 byte của X25519.
- **brainpoolP256r1 không dùng được với TLS 1.3.** `s_client` nhận tên nhóm, nhưng OpenSSL 3.0.2 chỉ cho nhóm này tới TLS 1.2 ([capabilities.c dòng 81-82](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/common/capabilities.c#L81-L82)). Client chỉ nói TLS 1.3 vì vậy không còn nhóm nào để gửi.
- **Client chỉ gửi một share.** Với `-groups X25519:P-256:X448`, `supported_groups` có ba nhóm nhưng `key_share` chỉ có một entry, cho x25519. Khi server chỉ nhận P-256, nó trả HelloRetryRequest. Đó là một ServerHello có random bằng giá trị cố định của [RFC 8446 mục 4.1.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.3), với `selected_group` là `0x0017`. ClientHello thứ hai mang share P-256 dài 65 byte. [handshake.md](../../../network/application/tls/handshake/handshake.md) mục 4 đo lượt đi về thêm này.

## 5. Xác thực khóa tạm

Khóa tạm không nằm trong chứng chỉ nào, nên tự nó không cho biết nó là của ai. Trao đổi khóa không có chữ ký thì kẻ ở giữa chen vào được. RFC 8422 viết về ECDH_anon: thuật toán này không xác thực server hay client, và như các trao đổi khóa ẩn danh khác, nó bị tấn công man-in-the-middle ([RFC 8422 mục 2](https://www.rfc-editor.org/rfc/rfc8422#section-2)).

Hình dưới cho thấy kẻ ở giữa làm gì khi không có chữ ký, và chữ ký chặn việc thay khóa ra sao. Ca phát lại một khóa cũ, lý do chữ ký phải phủ cả $A$, nằm ở mục 5.1. Alice, Bob và Mallory là các vai trong lab ở mục 5.1, với $a$, $b$, $m_1$, $m_2$ là khóa riêng tạm và $A$, $B$, $M_1$, $M_2$ là khóa công khai tạm tương ứng:

<p align="center">
  <img src="images/mitm.svg" alt="Sơ đồ ba cột Alice, Mallory, Bob. Phần A, không có chữ ký: Alice gửi A, Mallory gửi M1 thay cho A tới Bob; Bob gửi B, Mallory gửi M2 thay cho B tới Alice. Alice tính Z_A = X25519(a, M2), Bob tính Z_B = X25519(b, M1), Mallory tính được cả Z_A lẫn Z_B. Phần B, Bob ký A ‖ B bằng khóa dài hạn: Mallory gửi M2 kèm chữ ký của Bob tới Alice; Alice kiểm bằng khóa công khai của Bob trên A ‖ M2 thì sai và dừng handshake; Mallory ký bằng khóa của mình cũng sai.">
</p>

### 5.1. Chữ ký trên khóa tạm

Chương trình dưới đây dựng một giao thức tối giản. Nó dùng X25519 của thư viện note ECDH ([x25519.hpp](../ecdh/code/x25519.hpp)) và chữ ký Ed25519 của OpenSSL. Alice là client, Bob là server, Mallory nằm trên đường truyền và thay được mọi thông điệp. Phần A không có chữ ký. Ở phần B, Bob ký bằng một khóa Ed25519 dài hạn mà Alice đã biết khóa công khai, như qua chứng chỉ. Bob ký theo một trong hai quy tắc: S1 chỉ ký khóa tạm $B$ của Bob, còn S2 ký $A \| B$, tức thêm khóa tạm của Alice. Khóa X25519 và hai seed Ed25519 lấy từ `std::mt19937_64` với seed 8446, nên mọi lần chạy in cùng output:

<details>
<summary>Code</summary>

```cpp
// mitm.cpp - why an ephemeral X25519 share must be authenticated, and why the
// signature must also cover the peer's fresh value.
//   Part A: no authentication, Mallory replaces both shares and ends up with
//           one secret shared with Alice and another shared with Bob.
//   Part B: Bob signs with a long-term Ed25519 key that Alice already knows.
//           Rule S1 signs only B, rule S2 signs A || B. Four cases per rule.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra mitm.cpp -o mitm -lcrypto && ./mitm
//
// X25519 comes from the ECDH note's library, Ed25519 from OpenSSL libcrypto.
// All keys are test keys drawn from std::mt19937_64 rng(8446), so every run
// prints the same bytes (Ed25519 signatures are deterministic, RFC 8032).

#include "../ecdh/code/x25519.hpp"

#include <openssl/evp.h>

#include <cstdio>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using x25519::bytes;
using blob = std::vector<uint8_t>;

std::mt19937_64 rng(8446);

bytes random_key() {
    bytes k;
    for (int i = 0; i < 32; i += 8) {
        const uint64_t w = rng();
        for (int j = 0; j < 8; ++j) k[i + j] = uint8_t(w >> (8 * j));
    }
    return k;
}

bytes pub(const bytes& k) { return x25519::scalarmult(k, x25519::basepoint); }

std::string head(const uint8_t* p, size_t n = 8) {
    static const char* digits = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        s += digits[p[i] >> 4];
        s += digits[p[i] & 15];
    }
    return s + "..";
}
std::string head(const bytes& b) { return head(b.data()); }

void check(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

// Ed25519 key from a fixed 32-byte seed (the RFC 8032 private key).
EVP_PKEY* ed25519_key(const bytes& seed) {
    EVP_PKEY* k = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, seed.data(), 32);
    check(k != nullptr, "EVP_PKEY_new_raw_private_key");
    return k;
}

bytes ed25519_public(EVP_PKEY* k) {
    bytes p;
    size_t n = p.size();
    check(EVP_PKEY_get_raw_public_key(k, p.data(), &n) == 1 && n == 32, "get_raw_public_key");
    return p;
}

// Ed25519 takes the whole message, so the digest argument is NULL.
blob sign(EVP_PKEY* k, const blob& msg) {
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    check(EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, k) == 1, "DigestSignInit");
    size_t n = 0;
    check(EVP_DigestSign(ctx, nullptr, &n, msg.data(), msg.size()) == 1, "DigestSign size");
    blob sig(n);
    check(EVP_DigestSign(ctx, sig.data(), &n, msg.data(), msg.size()) == 1, "DigestSign");
    EVP_MD_CTX_free(ctx);
    sig.resize(n);
    return sig;
}

// Alice holds only Bob's raw 32-byte public key, as taken from a certificate.
bool verify(const bytes& signer_pub, const blob& msg, const blob& sig) {
    EVP_PKEY* k = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, signer_pub.data(), 32);
    check(k != nullptr, "EVP_PKEY_new_raw_public_key");
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    check(EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, k) == 1, "DigestVerifyInit");
    const int r = EVP_DigestVerify(ctx, sig.data(), sig.size(), msg.data(), msg.size());
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(k);
    return r == 1;
}

// S1 signs B alone; S2 signs A || B.
blob signed_bytes(bool s2, const bytes& A, const bytes& B) {
    blob m;
    if (s2) m.insert(m.end(), A.begin(), A.end());
    m.insert(m.end(), B.begin(), B.end());
    return m;
}

int main() {
    const bytes a = random_key(), b = random_key();
    const bytes m1 = random_key(), m2 = random_key();
    const bytes a_old = random_key(), b_old = random_key();
    EVP_PKEY* bob_sig_key = ed25519_key(random_key());
    EVP_PKEY* mallory_sig_key = ed25519_key(random_key());

    const bytes A = pub(a), B = pub(b), M1 = pub(m1), M2 = pub(m2);
    const bytes A_old = pub(a_old), B_old = pub(b_old);
    const bytes bob_pub = ed25519_public(bob_sig_key);

    std::printf("Part A: no authentication, Mallory replaces A by M1 and B by M2\n");
    std::printf("  A  = X25519(a, 9)  = %s   Alice -> Mallory\n", head(A).c_str());
    std::printf("  M1 = X25519(m1, 9) = %s   Mallory -> Bob\n", head(M1).c_str());
    std::printf("  B  = X25519(b, 9)  = %s   Bob -> Mallory\n", head(B).c_str());
    std::printf("  M2 = X25519(m2, 9) = %s   Mallory -> Alice\n", head(M2).c_str());
    const bytes z_alice = x25519::scalarmult(a, M2);
    const bytes z_mal_alice = x25519::scalarmult(m2, A);
    const bytes z_bob = x25519::scalarmult(b, M1);
    const bytes z_mal_bob = x25519::scalarmult(m1, B);
    std::printf("  Z_Alice              = X25519(a, M2)  = %s\n", head(z_alice).c_str());
    std::printf("  Z_Mallory_with_Alice = X25519(m2, A)  = %s\n", head(z_mal_alice).c_str());
    std::printf("  Z_Bob                = X25519(b, M1)  = %s\n", head(z_bob).c_str());
    std::printf("  Z_Mallory_with_Bob   = X25519(m1, B)  = %s\n", head(z_mal_bob).c_str());
    std::printf("  Z_Alice == Z_Mallory_with_Alice: %s\n", z_alice == z_mal_alice ? "yes" : "no");
    std::printf("  Z_Bob   == Z_Mallory_with_Bob:   %s\n", z_bob == z_mal_bob ? "yes" : "no");
    std::printf("  Z_Alice == Z_Bob:                %s\n", z_alice == z_bob ? "yes" : "no");

    std::printf("\nPart B: Bob signs with Ed25519, Alice knows his public key %s\n", head(bob_pub).c_str());
    std::printf("  S1 signs B (%zu bytes), S2 signs A || B (%zu bytes), signature %zu bytes\n",
                signed_bytes(false, A, B).size(), signed_bytes(true, A, B).size(),
                sign(bob_sig_key, signed_bytes(false, A, B)).size());
    const char* row = "  %-4s  %-39s  %-6s  %-19s  %s\n";
    std::printf(row, "rule", "case", "verify", "Mallory has Z_Alice", "Alice");

    for (bool s2 : {false, true}) {
        const char* rule = s2 ? "S2" : "S1";
        // An earlier session, recorded by Mallory. She later learns b_old.
        const blob sig_old = sign(bob_sig_key, signed_bytes(s2, A_old, B_old));

        for (int c = 1; c <= 4; ++c) {
            bytes share;
            blob sig;
            std::optional<bytes> mallory_z;
            const char* what = "";
            if (c == 1) {
                what = "1 no attacker";
                share = B;
                sig = sign(bob_sig_key, signed_bytes(s2, A, B));
            } else if (c == 2) {
                what = "2 B -> M2, forwards Bob's signature";
                share = M2;
                sig = sign(bob_sig_key, signed_bytes(s2, A, B));
                mallory_z = x25519::scalarmult(m2, A);
            } else if (c == 3) {
                what = "3 B -> M2, signs with her own key";
                share = M2;
                sig = sign(mallory_sig_key, signed_bytes(s2, A, M2));
                mallory_z = x25519::scalarmult(m2, A);
            } else {
                what = "4 replays (B_old, sig_old), knows b_old";
                share = B_old;
                sig = sig_old;
                mallory_z = x25519::scalarmult(b_old, A);
            }
            const bool ok = verify(bob_pub, signed_bytes(s2, A, share), sig);
            const bytes z = x25519::scalarmult(a, share);
            const bool knows = mallory_z && *mallory_z == z;
            const char* alice = "uses Z";
            if (!ok) alice = "aborts";
            else if (knows) alice = "uses Z, Mallory reads all";
            std::printf(row, rule, what, ok ? "pass" : "FAIL", knows ? "yes" : "no", alice);
        }
    }

    std::printf("\nCase 4 in detail: A_old = %s, B_old = %s, A = %s\n", head(A_old).c_str(), head(B_old).c_str(),
                head(A).c_str());
    std::printf("  X25519(a, B_old) = %s   (Alice)\n", head(x25519::scalarmult(a, B_old)).c_str());
    std::printf("  X25519(b_old, A) = %s   (Mallory)\n", head(x25519::scalarmult(b_old, A)).c_str());

    EVP_PKEY_free(bob_sig_key);
    EVP_PKEY_free(mallory_sig_key);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra mitm.cpp -o mitm -lcrypto && ./mitm
# -> Part A: no authentication, Mallory replaces A by M1 and B by M2
# ->   A  = X25519(a, 9)  = 4ee43ebb095ace36..   Alice -> Mallory
# ->   M1 = X25519(m1, 9) = f304d7657315a1d9..   Mallory -> Bob
# ->   B  = X25519(b, 9)  = bcaf8d05f5ef0581..   Bob -> Mallory
# ->   M2 = X25519(m2, 9) = ffc3dfa3787bf08b..   Mallory -> Alice
# ->   Z_Alice              = X25519(a, M2)  = cdcd4a2f8744c5de..
# ->   Z_Mallory_with_Alice = X25519(m2, A)  = cdcd4a2f8744c5de..
# ->   Z_Bob                = X25519(b, M1)  = 6a5a916d191afc2d..
# ->   Z_Mallory_with_Bob   = X25519(m1, B)  = 6a5a916d191afc2d..
# ->   Z_Alice == Z_Mallory_with_Alice: yes
# ->   Z_Bob   == Z_Mallory_with_Bob:   yes
# ->   Z_Alice == Z_Bob:                no
# ->
# -> Part B: Bob signs with Ed25519, Alice knows his public key 7fb4bb4b52bc31f4..
# ->   S1 signs B (32 bytes), S2 signs A || B (64 bytes), signature 64 bytes
# ->   rule  case                                     verify  Mallory has Z_Alice  Alice
# ->   S1    1 no attacker                            pass    no                   uses Z
# ->   S1    2 B -> M2, forwards Bob's signature      FAIL    yes                  aborts
# ->   S1    3 B -> M2, signs with her own key        FAIL    yes                  aborts
# ->   S1    4 replays (B_old, sig_old), knows b_old  pass    yes                  uses Z, Mallory reads all
# ->   S2    1 no attacker                            pass    no                   uses Z
# ->   S2    2 B -> M2, forwards Bob's signature      FAIL    yes                  aborts
# ->   S2    3 B -> M2, signs with her own key        FAIL    yes                  aborts
# ->   S2    4 replays (B_old, sig_old), knows b_old  FAIL    yes                  aborts
# ->
# -> Case 4 in detail: A_old = 2dfb91110df9f5ad.., B_old = 0a765d405de92b3a.., A = 4ee43ebb095ace36..
# ->   X25519(a, B_old) = 4b858cbd24a96880..   (Alice)
# ->   X25519(b_old, A) = 4b858cbd24a96880..   (Mallory)
```

</details>

- **Không có chữ ký thì Mallory có cả hai bí mật.** Alice tính X25519 của $a$ và $M_2$, Mallory tính X25519 của $m_2$ và $A$. Hai giá trị bằng nhau vì cả hai là tọa độ u của cùng một điểm, điểm sinh nhân với tích hai khóa riêng ([ecdh.md](../ecdh/ecdh.md) mục 2). Bob và Mallory cũng chung một bí mật qua $M_1$. Alice và Bob ra hai bí mật khác nhau, nhưng mỗi người chỉ thấy một khóa công khai 32 byte hợp lệ, nên không ai phát hiện. Mallory giải mã dữ liệu từ một phía rồi mã hóa lại cho phía kia.
- **Chữ ký chặn việc thay khóa.** Ở ca 2, chữ ký của Bob phủ $B$ hay $A \| B$, còn Alice kiểm trên $M_2$ hay $A \| M_2$. Ở ca 3, Mallory ký bằng khóa của chính mình, nhưng Alice kiểm bằng khóa công khai của Bob. Trong cả hai ca, Mallory vẫn tính được bí mật với Alice, nhưng Alice dừng trước khi dùng nó.
- **Chữ ký phải phủ dữ liệu mới của client.** Ở ca 4, Mallory có cặp $(B_{old}, \mathit{sig}_{old})$ từ một phiên cũ, và đã biết khóa riêng $b_{old}$, ví dụ vì server dùng lại hay làm lộ khóa tạm cũ. Với S1, chữ ký cũ vẫn đúng, nên Alice nhận $B_{old}$, và Mallory tính được bí mật của Alice: hai dòng cuối cùng in `4b858cbd..`. Với S2, chữ ký cũ phủ $A_{old}$, còn Alice kiểm trên $A$ mới của mình, nên Alice dừng.

TLS dùng quy tắc S2. Phần dữ liệu mới của client khác nhau ở hai phiên bản:

- **TLS 1.2** ký `client_random + server_random + params` ([RFC 8422 mục 5.4](https://www.rfc-editor.org/rfc/rfc8422#section-5.4)). Khóa tạm của client chỉ tới sau, trong ClientKeyExchange, nên server không ký được nó, và `client_random` đóng vai phần mới. Phát lại một ServerKeyExchange cũ cho một ClientHello mới thì chữ ký sai. Với x25519, phần được ký dài 32 + 32 + 36 = 100 byte: hai random, rồi `params` gồm 4 byte loại đường cong, mã nhóm và độ dài, cộng 32 byte khóa (message.md mục 8.1).
- **TLS 1.3** ký trong CertificateVerify bản băm transcript từ ClientHello tới Certificate ([RFC 8446 mục 4.4.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.3)). Transcript chứa `key_share` của cả hai bên và random của client, nên đây đúng là S2. Phần được ký và cách kiểm nó từ capture nằm ở [authentication.md](../../../network/application/tls/message/authentication/authentication.md) mục 3.2 và 3.3.

### 5.2. Sửa khóa tạm trên đường

Lab tiếp theo làm việc của Mallory trên TLS thật, nhưng chỉ đổi một bit. Một relay Python ở port 47330 nằm giữa `s_client` và `s_server` ở port 47331. Nó ghép lại các thông điệp handshake bản rõ của mỗi chiều, rồi XOR bit thấp nhất của byte đầu tiên trong một khóa công khai tạm. Mọi kết nối dùng nhóm x25519, nên chuỗi 32 byte nào cũng là khóa hợp lệ ([RFC 7748 mục 5](https://www.rfc-editor.org/rfc/rfc7748#section-5)), và không bước kiểm điểm nào bắt được thay đổi. Chứng chỉ là ECDSA P-256. Client liệt kê thêm P-256 trong `-groups`, vì với TLS 1.2, OpenSSL đòi đường cong của chứng chỉ ECDSA nằm trong danh sách nhóm của client ([t1_lib.c dòng 918-925](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L918-L925)). Server vẫn chỉ nhận x25519. Để thấy cả ba ca đều dùng x25519, relay in mã nhóm `0x001d` ở ca 1 và ca 3. ClientKeyExchange ở ca 2 không mang mã nhóm, nhưng khóa trong đó dài 32 byte, đúng độ dài khóa X25519:

<details>
<summary>Code</summary>

```bash
# Flips one byte of an ephemeral x25519 public key on the wire, between
# openssl s_client and openssl s_server, and shows where each side fails.
# Run: bash flip.sh   (needs openssl 3.x and python3; ports 47330, 47331 on 127.0.0.1)
# The certificate and key are throwaway test keys made by this script.
set -u
dir=$(mktemp -d)
pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done; rm -rf "$dir"; }
trap cleanup EXIT

openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 1 \
  -subj /CN=server.test -keyout "$dir/key.pem" -out "$dir/cert.pem" 2>/dev/null

# Relay: 127.0.0.1:47330 -> 127.0.0.1:47331, one connection. It reassembles
# the cleartext handshake of each direction and XORs byte 0 of the key in
# the target message (ServerKeyExchange, ClientKeyExchange or ServerHello).
relay() {
python3 - "$1" <<'EOF'
import select, socket, sys
target = {"ske": ("s2c", 12), "cke": ("c2s", 16), "sh": ("s2c", 2)}.get(sys.argv[1])
names = {2: "ServerHello", 12: "ServerKeyExchange", 16: "ClientKeyExchange"}

def key_offset(hs, m):
    # offset of the public key inside the handshake stream, message at m
    t, b = hs[m], m + 4
    if t == 12:                      # ECParameters(curve_type, named_curve) + opaque<1..255>
        return b + 4, int.from_bytes(hs[b + 1:b + 3], "big"), hs[b + 3]
    if t == 16:                      # opaque point<1..255>
        return b + 1, None, hs[b]
    p = b + 2 + 32                   # ServerHello: version, random
    p += 1 + hs[p] + 2 + 1           # session id, cipher suite, compression
    end = p + 2 + int.from_bytes(hs[p:p + 2], "big")
    p += 2
    while p < end:
        et, el = int.from_bytes(hs[p:p + 2], "big"), int.from_bytes(hs[p + 2:p + 4], "big")
        if et == 51:                 # key_share: group, opaque key_exchange<1..2^16-1>
            return p + 8, int.from_bytes(hs[p + 4:p + 6], "big"), int.from_bytes(hs[p + 6:p + 8], "big")
        p += 4 + el
    raise ValueError("no key_share")

class Flow:
    def __init__(self, name, src, dst):
        self.name, self.src, self.dst = name, src, dst
        self.buf, self.hs, self.pos, self.held = bytearray(), bytearray(), 0, []
        self.clear, self.open = True, True

    def feed(self, data):
        self.buf += data
        while len(self.buf) >= 5 and len(self.buf) >= 5 + int.from_bytes(self.buf[3:5], "big"):
            n = 5 + int.from_bytes(self.buf[3:5], "big")
            rec = self.buf[:n]
            del self.buf[:n]
            if self.clear and rec[0] == 22:
                self.held.append((rec, len(self.hs)))
                self.hs += rec[5:]
                self.parse()
            else:
                if rec[0] in (20, 23):   # ChangeCipherSpec or encrypted: handshake no longer clear
                    self.clear = False
                self.flush()
                self.dst.sendall(rec)

    def parse(self):
        global target
        while self.pos + 4 <= len(self.hs):
            m = self.pos
            mlen = int.from_bytes(self.hs[m + 1:m + 4], "big")
            if m + 4 + mlen > len(self.hs):
                return                   # message continues in a later record: hold
            if target and target == (self.name, self.hs[m]):
                k, group, klen = key_offset(self.hs, m)
                for rec, start in self.held:
                    if start <= k < start + len(rec) - 5:
                        old = rec[5 + k - start]
                        rec[5 + k - start] ^= 0x01
                        g = "" if group is None else " group 0x%04x," % group
                        print("relay: %s%s %d-byte key, key byte 0 (message offset %d): 0x%02x -> 0x%02x"
                              % (names[self.hs[m]], g, klen, k - m, old, rec[5 + k - start]), flush=True)
                target = None
            self.pos = m + 4 + mlen
        self.flush()

    def flush(self):
        for rec, _ in self.held:
            self.dst.sendall(rec)
        self.held = []

ls = socket.socket()
ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
ls.bind(("127.0.0.1", 47330))
ls.listen(1)
print("ready", file=sys.stderr, flush=True)
c, _ = ls.accept()
s = socket.create_connection(("127.0.0.1", 47331))
flows = {c: Flow("c2s", c, s), s: Flow("s2c", s, c)}
while any(f.open for f in flows.values()):
    for sock in select.select([x for x, f in flows.items() if f.open], [], [])[0]:
        f = flows[sock]
        try:
            data = sock.recv(65536)
        except ConnectionResetError:
            data = b""
        if data:
            f.feed(data)
        else:
            f.open = False
            f.flush()
            try:
                f.dst.shutdown(socket.SHUT_WR)
            except OSError:
                pass
EOF
}

# Wait (at most 5 s) until file $2 contains $1.
wait_for() {
  for _ in $(seq 100); do grep -q "$1" "$2" 2>/dev/null && return; sleep 0.05; done
  echo "timeout waiting for $1"; exit 1
}

# One case: fresh s_server (one connection), relay, s_client through the relay.
# $1 = TLS version flag, $2 = relay target, $3 = title
run() {
  echo "== $3"
  local srv=(openssl s_server -accept 127.0.0.1:47331 -naccept 1 -cert cert.pem -key key.pem
             -groups X25519 "$1" -rev -msg)
  local cli=(openssl s_client -connect 127.0.0.1:47330 -CAfile cert.pem -groups X25519:P-256 "$1"
             -cipher ECDHE-ECDSA-AES128-GCM-SHA256 -brief -msg)
  [ "$2" = ske ] && printf '%s\n' "${srv[*]}" "${cli[*]}"
  (cd "$dir" && exec "${srv[@]}" </dev/null >srv.out 2>srv.err) &
  local spid=$!; pids+=("$spid")
  wait_for ACCEPT "$dir/srv.out"
  relay "$2" >"$dir/relay.out" 2>"$dir/relay.err" &
  local rpid=$!; pids+=("$rpid")
  wait_for ready "$dir/relay.err"
  (cd "$dir" && exec "${cli[@]}" </dev/null >cli.out 2>cli.err)
  wait "$rpid"
  for _ in $(seq 40); do kill -0 "$spid" 2>/dev/null || break; sleep 0.05; done
  kill "$spid" 2>/dev/null; wait "$spid" 2>/dev/null
  cat "$dir/relay.out"; grep -v '^ready$' "$dir/relay.err"
  # fatal alerts each side sent (from -msg), then each side's error lines
  # without the thread id in front
  grep -h '>>> .*Alert.*fatal' "$dir/cli.out" | sed 's/^>>> /client sent: /'
  grep -h '>>> .*Alert.*fatal' "$dir/srv.out" | sed 's/^>>> /server sent: /'
  grep ':error:' "$dir/cli.err" | sed 's/^[0-9A-F]*:/client: /'
  grep ':error:' "$dir/srv.err" | sed 's/^[0-9A-F]*:/server: /'
  if grep -q '^CONNECTION ESTABLISHED' "$dir/cli.err"; then
    echo "client: handshake done, $(sed -n 's/^Protocol version: //p' "$dir/cli.err")," \
         "$(sed -n 's/^Ciphersuite: //p' "$dir/cli.err")"
  fi
}

run -tls1_2 ske  "case 1: TLS 1.2, flip the server key in ServerKeyExchange"
run -tls1_2 cke  "case 2: TLS 1.2, flip the client key in ClientKeyExchange"
run -tls1_3 sh   "case 3: TLS 1.3, flip the server key_share in ServerHello"
run -tls1_2 none "case 4a: control, TLS 1.2, relay changes nothing"
run -tls1_3 none "case 4b: control, TLS 1.3, relay changes nothing"
```

</details>

<details>
<summary>Output</summary>

```bash
bash flip.sh
# -> == case 1: TLS 1.2, flip the server key in ServerKeyExchange
# -> openssl s_server -accept 127.0.0.1:47331 -naccept 1 -cert cert.pem -key key.pem -groups X25519 -tls1_2 -rev -msg
# -> openssl s_client -connect 127.0.0.1:47330 -CAfile cert.pem -groups X25519:P-256 -tls1_2 -cipher ECDHE-ECDSA-AES128-GCM-SHA256 -brief -msg
# -> relay: ServerKeyExchange group 0x001d, 32-byte key, key byte 0 (message offset 8): 0xf6 -> 0xf7
# -> client sent: TLS 1.2, Alert [length 0002], fatal decrypt_error
# -> client: error:0A00007B:SSL routines:tls_process_key_exchange:bad signature:../ssl/statem/statem_clnt.c:2299:
# -> server: error:0A00041B:SSL routines:ssl3_read_bytes:tlsv1 alert decrypt error:../ssl/record/rec_layer_s3.c:1593:SSL alert number 51
# -> == case 2: TLS 1.2, flip the client key in ClientKeyExchange
# -> relay: ClientKeyExchange 32-byte key, key byte 0 (message offset 5): 0x40 -> 0x41
# -> server sent: TLS 1.2, Alert [length 0002], fatal bad_record_mac
# -> client: error:0A0003FC:SSL routines:ssl3_read_bytes:sslv3 alert bad record mac:../ssl/record/rec_layer_s3.c:1593:SSL alert number 20
# -> server: error:1C800066:Provider routines:ossl_gcm_stream_update:cipher operation failed:../providers/implementations/ciphers/ciphercommon_gcm.c:312:
# -> server: error:0A000119:SSL routines:ssl3_get_record:decryption failed or bad record mac:../ssl/record/ssl3_record.c:613:
# -> == case 3: TLS 1.3, flip the server key_share in ServerHello
# -> relay: ServerHello group 0x001d, 32-byte key, key byte 0 (message offset 90): 0x85 -> 0x84
# -> client sent: TLS 1.3, Alert [length 0002], fatal bad_record_mac
# -> client: error:0A000119:SSL routines:ssl3_get_record:decryption failed or bad record mac:../ssl/record/ssl3_record.c:613:
# -> server: error:0A0003FC:SSL routines:ssl3_read_bytes:sslv3 alert bad record mac:../ssl/record/rec_layer_s3.c:1593:SSL alert number 20
# -> == case 4a: control, TLS 1.2, relay changes nothing
# -> client: handshake done, TLSv1.2, ECDHE-ECDSA-AES128-GCM-SHA256
# -> == case 4b: control, TLS 1.3, relay changes nothing
# -> client: handshake done, TLSv1.3, TLS_AES_256_GCM_SHA384
```

</details>

- **Ca 1: khóa của server trong ServerKeyExchange.** Byte đầu của khóa nằm ở offset 8 của thông điệp, sau 4 byte header handshake, loại đường cong, 2 byte mã nhóm và 1 byte độ dài. Client nhận khóa đã sửa, vì với X25519 mọi chuỗi 32 byte đều hợp lệ. Bước kiểm chữ ký thì sai, vì chữ ký phủ khóa: `bad signature`, alert `decrypt_error` số 51 ([statem_clnt.c dòng 2295-2299](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L2295-L2299)). Với P-256, điểm bị đổi một bit gần như không còn nằm trên đường cong, nên lỗi bị bắt sớm hơn, ở bước kiểm điểm (message.md mục 8.1).
- **Ca 2: khóa của client trong ClientKeyExchange.** Không ai ký khóa này, và server nhận nó. Server vì vậy tính ra một pre-master secret khác, rồi bộ khóa khác. Record đầu tiên server phải giải mã là Finished của client, gửi sau ChangeCipherSpec. Tag GCM của record đó sai. Server ghi hai dòng lỗi: provider GCM báo phép giải mã thất bại, rồi `ssl3_get_record` báo `decryption failed or bad record mac` và gửi `bad_record_mac` số 20 ([ssl3_record.c dòng 612-613](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L612-L613)). Server không tới được bước so `verify_data` của Finished.
- **Ca 3: khóa của server trong ServerHello của TLS 1.3.** Offset 90 = 76 + 6 + 8. Phần 76 byte gồm header handshake (4), `legacy_version` (2), random (32), độ dài session ID (1), `legacy_session_id_echo` (32), cipher suite (2), compression (1) và độ dài khối extension (2) ([server-hello.md](../../../network/application/tls/message/server-hello/server-hello.md) mục 2.2). Session ID dài 32 byte vì `s_client` ở chế độ tương thích middlebox sinh 32 byte mới, server gửi lại đúng giá trị đó, và client MUST dừng handshake nếu giá trị không khớp ([RFC 8446 mục 4.1.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.2), [mục 4.1.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.3)). Tiếp theo là 6 byte extension `supported_versions`, rồi 8 byte đầu của extension `key_share` gồm loại, độ dài, mã nhóm và độ dài khóa. Client tính ra $Z$ khác, và transcript của nó cũng khác vì ServerHello đã bị sửa. Record mã hóa đầu tiên, EncryptedExtensions, vì vậy không giải mã được, và client gửi `bad_record_mac`. CertificateVerify không bao giờ được kiểm. authentication.md mục 5.2 giải thích cùng hiện tượng với mọi byte của ClientHello và ServerHello.
- **Ca 4a và 4b.** Relay không đổi gì, và handshake xong ở cả hai phiên bản. Vậy các lỗi ở ca 1 tới 3 chỉ do một bit bị đổi.

Số dòng trong các dòng lỗi là của thư viện trong gói Ubuntu. Với `statem_clnt.c` và `ssl3_record.c`, chúng trùng bản gốc ở tag `openssl-3.0.2`. Lỗi `SSL alert number` của bên nhận alert được báo ở dòng 1593 của `rec_layer_s3.c`, ứng với [dòng 1584-1586](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1584-L1586) của bản gốc. Mã lý do của lỗi đó là 1000 cộng số alert (`SSL_AD_REASON_OFFSET + alert_descr` ở cùng chỗ), nên `0A0003FC` ứng với alert 20 vì `0x3FC` = 1020, và `0A00041B` ứng với alert 51 vì `0x41B` = 1051.

> Trong TLS 1.2, chữ ký bảo vệ khóa tạm của server. Khóa tạm của client chỉ được bảo vệ gián tiếp: kẻ ở giữa thay nó thì hai bên ra hai bộ khóa khác nhau, và record mã hóa đầu tiên hỏng. Trong TLS 1.3, sửa khóa nào cũng làm khóa handshake của hai bên khác nhau. Kẻ ở giữa thay trọn cả hai khóa tạm thì có khóa cho cả hai phía, nhưng không ký được CertificateVerify trên transcript chứa khóa của nó.

## 6. Vòng đời khóa tạm

Mục này theo một khóa tạm từ lúc được sinh tới lúc bị xóa trong OpenSSL. Sau đó nó xét ba thứ kéo dài cửa sổ lộ khóa: dùng lại khóa tạm, nối lại phiên trong TLS 1.2 (session ticket và session cache), và nối lại phiên trong TLS 1.3.

### 6.1. Khóa tạm trong OpenSSL

RFC 8446 chỉ hứa forward secrecy cho khóa phiên đã bị xóa (mục 2). OpenSSL 3.0.2 giữ khóa riêng tạm của một kết nối ở trường `s->s3.tmp.pkey`, và khóa công khai tạm của bên kia ở `s->s3.peer_tmp`. Hàm `SSL_get_tmp_key` và `SSL_get_peer_tmp_key` trả về hai khóa đó nếu chúng còn ([s3_lib.c dòng 3701-3717](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L3701-L3717)). Chương trình dưới đây chạy client và server trong cùng một process, nối nhau bằng một cặp BIO, và hỏi hai hàm đó ở từng thời điểm. Bên nào còn cả hai khóa thì chương trình tự tính X25519 từ chúng:

<details>
<summary>Code</summary>

```cpp
// Shows where OpenSSL 3.0.2 keeps the ephemeral X25519 key of a connection and for how long.
// A client and a server run in one process over a BIO pair (no network). At each moment the
// program asks each side SSL_get_tmp_key (own ephemeral key) and SSL_get_peer_tmp_key (peer's
// ephemeral public key), and if both exist it computes X25519(own, peer) itself.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra life.cpp -o life -lssl -lcrypto && ./life
#include <openssl/ssl.h>
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <openssl/err.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

static void die(const char *what)
{
    std::fprintf(stderr, "error: %s\n", what);
    ERR_print_errors_fp(stderr);
    std::exit(1);
}

// Test certificate: self-signed, Ed25519 key made fresh at each run. The client does not verify it.
static void make_cert(EVP_PKEY **key, X509 **cert)
{
    *key = EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519");
    *cert = X509_new();
    if (*key == nullptr || *cert == nullptr) die("keygen");
    X509_set_version(*cert, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(*cert), 1);
    X509_gmtime_adj(X509_getm_notBefore(*cert), 0);
    X509_gmtime_adj(X509_getm_notAfter(*cert), 3600);
    X509_NAME *name = X509_get_subject_name(*cert);
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                               reinterpret_cast<const unsigned char *>("test"), -1, -1, 0);
    X509_set_issuer_name(*cert, name);
    X509_set_pubkey(*cert, *key);
    if (X509_sign(*cert, *key, nullptr) == 0) die("X509_sign");
}

struct Pair {
    SSL_CTX *cctx = nullptr, *sctx = nullptr;
    SSL *c = nullptr, *s = nullptr;
};

static Pair make_pair(int max_version, EVP_PKEY *key, X509 *cert)
{
    Pair p;
    p.cctx = SSL_CTX_new(TLS_client_method());
    p.sctx = SSL_CTX_new(TLS_server_method());
    if (p.cctx == nullptr || p.sctx == nullptr) die("SSL_CTX_new");
    SSL_CTX_set_max_proto_version(p.cctx, max_version);
    SSL_CTX_set1_groups_list(p.cctx, "X25519");
    SSL_CTX_set1_groups_list(p.sctx, "X25519");
    if (SSL_CTX_use_certificate(p.sctx, cert) != 1 || SSL_CTX_use_PrivateKey(p.sctx, key) != 1)
        die("server cert");
    p.c = SSL_new(p.cctx);
    p.s = SSL_new(p.sctx);
    BIO *bc = nullptr, *bs = nullptr;
    if (BIO_new_bio_pair(&bc, 0, &bs, 0) != 1) die("BIO_new_bio_pair");
    SSL_set_bio(p.c, bc, bc);
    SSL_set_bio(p.s, bs, bs);
    SSL_set_connect_state(p.c);
    SSL_set_accept_state(p.s);
    return p;
}

static void free_pair(Pair &p)
{
    SSL_free(p.c);
    SSL_free(p.s);
    SSL_CTX_free(p.cctx);
    SSL_CTX_free(p.sctx);
}

// One handshake step: run until the side needs data from the peer (or is done).
static int step(SSL *ssl)
{
    int r = SSL_do_handshake(ssl);
    if (r == 1) return 1;
    if (SSL_get_error(ssl, r) != SSL_ERROR_WANT_READ) die("SSL_do_handshake");
    return 0;
}

static std::string hex(const std::vector<unsigned char> &b, size_t n)
{
    static const char *d = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < n && i < b.size(); ++i) {
        out += d[b[i] >> 4];
        out += d[b[i] & 15];
    }
    return out;
}

// Prints one line for one side and returns X25519(own, peer), empty if not computable.
static std::vector<unsigned char> report(const char *ver, const char *moment, const char *side, SSL *ssl)
{
    EVP_PKEY *own = nullptr, *peer = nullptr;
    SSL_get_tmp_key(ssl, &own);       // up-refs the key: freed below
    SSL_get_peer_tmp_key(ssl, &peer); // same
    std::string own_s = "no", priv_s = "-", peer_s = "no", peer_priv_s = "-", dh_s = "-";
    std::vector<unsigned char> secret;
    if (own != nullptr) {
        own_s = EVP_PKEY_get0_type_name(own);
        size_t len = 0;
        if (EVP_PKEY_get_raw_private_key(own, nullptr, &len) == 1) priv_s = std::to_string(len) + " B";
        else priv_s = "none";
    }
    if (peer != nullptr) {
        peer_s = EVP_PKEY_get0_type_name(peer);
        size_t len = 0;
        if (EVP_PKEY_get_raw_private_key(peer, nullptr, &len) == 1) peer_priv_s = std::to_string(len) + " B";
        else peer_priv_s = "none";
        ERR_clear_error();
    }
    if (own != nullptr && peer != nullptr) {
        EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_from_pkey(nullptr, own, nullptr);
        size_t len = 0;
        if (ctx == nullptr || EVP_PKEY_derive_init(ctx) <= 0 || EVP_PKEY_derive_set_peer(ctx, peer) <= 0
            || EVP_PKEY_derive(ctx, nullptr, &len) <= 0)
            die("derive init");
        secret.resize(len);
        if (EVP_PKEY_derive(ctx, secret.data(), &len) <= 0) die("derive");
        secret.resize(len);
        EVP_PKEY_CTX_free(ctx);
        dh_s = std::to_string(len) + " B " + hex(secret, 6) + "..";
    }
    std::printf("%-7s %-24s %-6s %-6s %-5s %-6s %-5s %s\n", ver, moment, side, own_s.c_str(), priv_s.c_str(),
                peer_s.c_str(), peer_priv_s.c_str(), dh_s.c_str());
    EVP_PKEY_free(own);
    EVP_PKEY_free(peer);
    return secret;
}

static void round_trip(Pair &p)
{
    char buf[16];
    if (SSL_write(p.c, "ping", 4) != 4) die("client write");
    if (SSL_read(p.s, buf, sizeof buf) != 4) die("server read");
    if (SSL_write(p.s, "pong", 4) != 4) die("server write");
    if (SSL_read(p.c, buf, sizeof buf) != 4) die("client read"); // also eats the TLS 1.3 tickets
}

static void shutdown_both(Pair &p)
{
    if (SSL_shutdown(p.c) != 0) die("client shutdown 1");  // sends close_notify
    if (SSL_shutdown(p.s) != 0) die("server shutdown 1");  // sends close_notify
    if (SSL_shutdown(p.s) != 1) die("server shutdown 2");  // reads client's close_notify
    if (SSL_shutdown(p.c) != 1) die("client shutdown 2");  // reads server's close_notify
}

static const char *same(const std::vector<unsigned char> &a, const std::vector<unsigned char> &b)
{
    return (!a.empty() && a == b) ? "yes" : "no";
}

int main()
{
    EVP_PKEY *key = nullptr;
    X509 *cert = nullptr;
    make_cert(&key, &cert);
    std::printf("%-7s %-24s %-6s %-6s %-5s %-6s %-5s %s\n", "version", "moment", "side", "own", "priv",
                "peer", "ppriv", "X25519(own, peer)");

    {
        const char *v = "TLS1.3";
        Pair p = make_pair(TLS1_3_VERSION, key, cert);
        step(p.c);
        report(v, "ClientHello sent", "client", p.c);
        step(p.s);
        report(v, "ServerHello..Fin sent", "server", p.s);
        step(p.c);
        step(p.s);
        if (!SSL_is_init_finished(p.c) || !SSL_is_init_finished(p.s)) die("TLS 1.3 handshake");
        auto c1 = report(v, "handshake done", "client", p.c);
        auto s1 = report(v, "handshake done", "server", p.s);
        const char *cipher = SSL_get_cipher_name(p.c);
        round_trip(p);
        auto c2 = report(v, "after 1 round trip", "client", p.c);
        auto s2 = report(v, "after 1 round trip", "server", p.s);
        shutdown_both(p);
        report(v, "after SSL_shutdown", "client", p.c);
        report(v, "after SSL_shutdown", "server", p.s);
        if (SSL_clear(p.c) != 1 || SSL_clear(p.s) != 1) die("SSL_clear");
        report(v, "after SSL_clear", "client", p.c);
        report(v, "after SSL_clear", "server", p.s);
        std::printf("TLS1.3 client secret == server secret: handshake done %s, after round trip %s, "
                    "unchanged %s\n", same(c1, s1), same(c2, s2), same(c1, c2));
        std::printf("TLS1.3 cipher %s\n", cipher);
        free_pair(p);
    }
    {
        const char *v = "TLS1.2";
        Pair p = make_pair(TLS1_2_VERSION, key, cert);
        step(p.c);
        step(p.s);
        report(v, "ServerKeyExchange sent", "server", p.s);
        step(p.c);
        report(v, "ClientKeyExchange sent", "client", p.c);
        step(p.s);
        step(p.c);
        if (!SSL_is_init_finished(p.c) || !SSL_is_init_finished(p.s)) die("TLS 1.2 handshake");
        report(v, "handshake done", "client", p.c);
        report(v, "handshake done", "server", p.s);
        std::printf("TLS1.2 cipher %s\n", SSL_get_cipher_name(p.c));
        free_pair(p);
    }
    EVP_PKEY_free(key);
    X509_free(cert);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra life.cpp -o life -lssl -lcrypto && ./life
# -> version moment                   side   own    priv  peer   ppriv X25519(own, peer)
# -> TLS1.3  ClientHello sent         client X25519 32 B  no     -     -
# -> TLS1.3  ServerHello..Fin sent    server X25519 32 B  X25519 none  32 B 68de2bac9276..
# -> TLS1.3  handshake done           client X25519 32 B  X25519 none  32 B 68de2bac9276..
# -> TLS1.3  handshake done           server X25519 32 B  X25519 none  32 B 68de2bac9276..
# -> TLS1.3  after 1 round trip       client X25519 32 B  X25519 none  32 B 68de2bac9276..
# -> TLS1.3  after 1 round trip       server X25519 32 B  X25519 none  32 B 68de2bac9276..
# -> TLS1.3  after SSL_shutdown       client X25519 32 B  X25519 none  32 B 68de2bac9276..
# -> TLS1.3  after SSL_shutdown       server X25519 32 B  X25519 none  32 B 68de2bac9276..
# -> TLS1.3  after SSL_clear          client no     -     no     -     -
# -> TLS1.3  after SSL_clear          server no     -     no     -     -
# -> TLS1.3 client secret == server secret: handshake done yes, after round trip yes, unchanged yes
# -> TLS1.3 cipher TLS_AES_256_GCM_SHA384
# -> TLS1.2  ServerKeyExchange sent   server X25519 32 B  no     -     -
# -> TLS1.2  ClientKeyExchange sent   client no     -     X25519 none  -
# -> TLS1.2  handshake done           client no     -     X25519 none  -
# -> TLS1.2  handshake done           server no     -     no     -     -
# -> TLS1.2 cipher ECDHE-ECDSA-AES256-GCM-SHA384
```

</details>

Cột `own` là loại khóa mà `SSL_get_tmp_key` trả về, còn cột `priv` là độ dài phần khóa riêng của nó. Cột `peer` và `ppriv` là cùng hai câu hỏi với `SSL_get_peer_tmp_key`, và `none` nghĩa là chỉ có khóa công khai. Cột cuối là 6 byte đầu của X25519 do chương trình tự tính. Giá trị này đổi ở mỗi lần chạy, chỉ việc các dòng bằng nhau là đáng kể.

- **TLS 1.3 giữ khóa riêng tạm suốt đời đối tượng SSL.** Client có khóa ngay khi gửi ClientHello, trước khi nhận gì từ server ([extensions_clnt.c dòng 605-637](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L605-L637)). Server có khóa khi gửi lượt đầu ([extensions_srvr.c dòng 1659](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1659)). Hai khóa còn nguyên sau handshake, sau một lượt trao đổi dữ liệu, và cả sau `SSL_shutdown`. X25519 tính ở hai phía cho cùng 6 byte `68de2bac9276`, nên đó đúng là cặp khóa tạm của kết nối. Chỉ `SSL_clear` xóa chúng, qua `ssl3_clear` ([s3_lib.c dòng 3374-3385](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L3374-L3385)), hay `SSL_free`, qua `ssl3_free` ([dòng 3343-3353](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L3343-L3353)).
- **TLS 1.2 xóa khóa tạm ngay trong handshake.** Server giữ khóa từ ServerKeyExchange tới khi xử lý ClientKeyExchange, rồi xóa ngay sau khi tính bí mật chung ([statem_srvr.c dòng 3048-3055](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L3048-L3055)). Khóa công khai của client chỉ là biến cục bộ ở đó, nên server cũng không giữ nó. Client không lưu khóa riêng tạm vào đối tượng SSL: khóa được sinh và xóa trong cùng hàm dựng ClientKeyExchange ([statem_clnt.c dòng 2961-3003](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L2961-L3003)). Client vẫn giữ khóa công khai tạm của server ở `s->s3.peer_tmp`, như cột `peer` cho thấy, nhưng khóa công khai không mở được gì khi thiếu khóa riêng. Chứng chỉ của lab dùng khóa Ed25519, và suite vẫn là `ECDHE-ECDSA-*`, vì trong TLS 1.2, ECDHE_ECDSA nhận chứng chỉ có khóa ECDSA hay EdDSA ([RFC 8422 mục 2.1](https://www.rfc-editor.org/rfc/rfc8422#section-2.1)).
- **Pre-master secret bị ghi đè trước khi giải phóng.** `ssl_derive` gọi `OPENSSL_clear_free` cho nó ([s3_lib.c dòng 4822](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L4822)). Hàm này điền byte 0 vào vùng nhớ bằng `OPENSSL_cleanse` rồi mới gọi `OPENSSL_free` ([OPENSSL_malloc(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/OPENSSL_malloc.pod#L99-L102)).

Hình dưới vẽ lại output thành trục thời gian của khóa riêng tạm, theo từng phiên bản và từng phía:

<p align="center">
  <img src="images/key_lifetime.svg" alt="Trục thời gian với các mốc ClientHello, ServerHello hay ServerKeyExchange, ClientKeyExchange, handshake xong, trao đổi dữ liệu, SSL_shutdown, SSL_clear hay SSL_free. TLS 1.3 client: khóa riêng tạm có từ ClientHello tới SSL_clear hay SSL_free. TLS 1.3 server: từ lượt đầu của server tới SSL_clear hay SSL_free. TLS 1.2 server: từ ServerKeyExchange tới lúc xử lý ClientKeyExchange. TLS 1.2 client: chỉ trong lúc dựng ClientKeyExchange.">
</p>

Với OpenSSL 3.0.2, khóa riêng tạm của kết nối TLS 1.3 còn trong bộ nhớ suốt đời đối tượng SSL, không chỉ trong handshake. Lúc kết nối còn mở, kẻ đọc được bộ nhớ đã có traffic key hiện tại, nên đọc được dữ liệu dù khóa tạm còn hay không. Khác biệt nằm sau `SSL_shutdown`. Kết nối đã đóng, nhưng đối tượng SSL vẫn giữ khóa riêng tạm, đủ để tính lại $Z$ rồi mọi khóa của kết nối đã ghi. Vì vậy ứng dụng nên gọi `SSL_free` ngay khi kết nối xong, thay vì giữ đối tượng SSL lại để dùng sau.

Trong TLS 1.2, khóa phiên sinh từ master secret, và master secret nằm trong đối tượng phiên (`SSL_SESSION`), không nằm trong khóa tạm. Mục 6.3 cho thấy server có thể giữ phiên lâu hơn cả đối tượng SSL.

### 6.2. Dùng lại khóa tạm

Dùng lại một khóa tạm cho nhiều kết nối biến nó thành khóa dài hạn trong suốt thời gian dùng lại. Lấy được khóa đó một lần là tính lại được pre-master secret của mọi kết nối đã dùng nó. RFC 8446 không có câu MUST cấm điều này. Nó chỉ viết rằng nếu mỗi kết nối dùng khóa (EC)DHE mới thì các khóa đầu ra có forward secrecy ([RFC 8446 phụ lục E.1](https://www.rfc-editor.org/rfc/rfc8446#appendix-E.1)). RFC 5246 viết rằng với suite DHE, bản cài SHOULD sinh số mũ mới cho mỗi handshake ([RFC 5246 phụ lục F.1.1.3](https://www.rfc-editor.org/rfc/rfc5246#appendix-F.1.1.3)).

Dùng lại khóa tạm từng phổ biến. Springall, Durumeric và Halderman kết nối tới các domain HTTPS trong Alexa Top Million trong 9 tuần, từ 2/3 tới 4/5/2016 ([Springall và cộng sự 2016, mục 3](https://jhalderm.com/pub/papers/forward-secrecy-imc16.pdf#page=4)). Bảng dưới là các tỷ lệ họ đo:

<div align="center">

| Phép đo | DHE | ECDHE | Mục trong bài báo |
|:---|---:|---:|:---|
| Dùng lại trong 10 kết nối liên tiếp, một lần quét | 7.2% | 15.5% | [2.3, Bảng 1](https://jhalderm.com/pub/papers/forward-secrecy-imc16.pdf#page=3) |
| Dùng lại trong 10 kết nối liên tiếp | 4.4% | 14.4% | [4.4](https://jhalderm.com/pub/papers/forward-secrecy-imc16.pdf#page=6) |
| Dùng lại ít nhất 1 ngày | 1.3% | 3.4% | [4.4](https://jhalderm.com/pub/papers/forward-secrecy-imc16.pdf#page=6), [trang 7](https://jhalderm.com/pub/papers/forward-secrecy-imc16.pdf#page=7) |
| Dùng lại ít nhất 7 ngày | 1.2% | 3.0% | [4.4](https://jhalderm.com/pub/papers/forward-secrecy-imc16.pdf#page=6), [trang 7](https://jhalderm.com/pub/papers/forward-secrecy-imc16.pdf#page=7) |
| Dùng lại ít nhất 30 ngày | 0.52% | 1.4% | [4.4](https://jhalderm.com/pub/papers/forward-secrecy-imc16.pdf#page=6), [trang 7](https://jhalderm.com/pub/papers/forward-secrecy-imc16.pdf#page=7) |

</div>

"Dùng lại" nghĩa là server gửi cùng một khóa công khai tạm ít nhất hai lần. Hai dòng đầu dùng hai mẫu số khác nhau. Dòng đầu là Bảng 1 của bài báo: 10 kết nối liên tiếp tới mỗi domain trong một ngày, 14/4/2016 với DHE và 15/4/2016 với ECDHE ([mục 3](https://jhalderm.com/pub/papers/forward-secrecy-imc16.pdf#page=3)). Mẫu số là các domain hỗ trợ suite đó: 18113 trên 252340 domain với DHE, 60370 trên 390120 domain với ECDHE. Bốn dòng sau tính trên 291643 domain có mặt trong Top Million suốt 9 tuần và có chứng chỉ hợp lệ. Ba dòng cuối lấy từ hai bộ quét hằng ngày: bộ của DHE chỉ chào suite DHE, bộ của ECDHE chào ECDHE trước RSA.

Một domain dùng lại khóa ECDHE 30 ngày thì một lần lộ khóa mở được 30 ngày dữ liệu đã ghi. Bài báo viết: nếu giá trị tạm của server không bao giờ đổi, trao đổi khóa có forward secrecy không cho forward secrecy thực sự nào ([Springall và cộng sự 2016, mục 2.3](https://jhalderm.com/pub/papers/forward-secrecy-imc16.pdf#page=3)).

Dùng lại còn mở lại các tấn công cần nhiều handshake với cùng một khóa. Với đường cong NIST, RFC 8422 viết rằng không kiểm khóa công khai của bên kia thì kẻ tấn công lấy được cả khóa riêng sau vài request, nếu khóa đó không thật sự tạm ([RFC 8422 mục 5.11](https://www.rfc-editor.org/rfc/rfc8422#section-5.11)). [ecdh.md](../ecdh/ecdh.md) mục 8.2 chạy tấn công invalid curve đó. OpenSSL từng gặp đúng điều kiện này với DHE, qua tấn công nhóm con nhỏ (small subgroup attack) CVE-2016-0701. Khi tham số DH dựa trên số nguyên tố không an toàn (không "safe"), tấn công này tìm ra số mũ DH riêng của server, với điều kiện server dùng cùng một số mũ qua nhiều handshake. Cơ chế giống tấn công invalid curve ở ecdh.md mục 8.2. Mỗi handshake với một khóa công khai thuộc nhóm con bậc nhỏ $r$ lộ số mũ modulo $r$, rồi định lý số dư Trung Hoa ghép các số dư lại. Trước bản 1.0.2f và 1.0.1r (28/01/2016), server dùng lại số mũ đó suốt đời process, trừ khi ứng dụng bật `SSL_OP_SINGLE_DH_USE`. Từ hai bản đó, tùy chọn này luôn bật và không tắt được ([CHANGES.md dòng 5272-5302](https://github.com/openssl/openssl/blob/openssl-3.0.2/CHANGES.md#L5272-L5302), [dòng 6476-6480](https://github.com/openssl/openssl/blob/openssl-3.0.2/CHANGES.md#L6476-L6480)). Trong OpenSSL 3.0.2, `SSL_OP_SINGLE_DH_USE` và `SSL_OP_SINGLE_ECDH_USE` đều bằng 0, trong nhóm tùy chọn chỉ giữ lại cho tương thích ([ssl.h.in dòng 425-439](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/ssl.h.in#L425-L439)). Server sinh khóa mới ở mỗi handshake, như mục 4.1 trích và lab ở mục 4.3 đo.

### 6.3. Nối lại phiên trong TLS 1.2

TLS 1.2 có hai cách nối lại phiên, session ticket và session cache, và cả hai giữ master secret lâu hơn handshake. Session ticket cho client nối lại phiên mà server không phải nhớ gì. Ticket là trạng thái phiên do server mã hóa, trong đó có master secret ([RFC 5077 mục 4](https://www.rfc-editor.org/rfc/rfc5077#section-4)). Khóa mã hóa ticket (session ticket encryption key, STEK) vì vậy là một bí mật dài hạn mở được master secret, đúng loại mà điều kiện 3 ở mục 2 loại trừ. Trong TLS 1.2, server gửi NewSessionTicket trước ChangeCipherSpec của nó ([statem_srvr.c dòng 650-663](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L650-L663)), tức ở dạng bản rõ. Kẻ ghi lại kết nối vì vậy có luôn ticket.

Trong OpenSSL 3.0.2, mỗi `SSL_CTX` sinh một STEK ngẫu nhiên khi được tạo ([ssl_lib.c dòng 3309-3316](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c#L3309-L3316)). STEK dài 80 byte: 16 byte tên khóa, 32 byte khóa HMAC và 32 byte khóa AES ([s3_lib.c dòng 3808-3830](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L3808-L3830)). Ticket được mã hóa bằng AES-256-CBC và xác thực bằng HMAC-SHA256 ([statem_srvr.c dòng 3767-3821](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L3767-L3821)). Ứng dụng đặt STEK của mình bằng `SSL_CTX_set_tlsext_ticket_keys`, ví dụ khi nhiều server cần dùng chung một STEK.

Khi không dùng ticket, server OpenSSL nhớ phiên theo cách cũ. Nó đặt cho phiên một session ID 32 byte, và lưu cả đối tượng phiên (`SSL_SESSION`), gồm master secret, trong session cache của `SSL_CTX`, để client nối lại bằng session ID đó. Cache của server bật sẵn ([ssl_lib.c dòng 3235](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c#L3235), [SSL_CTX_set_session_cache_mode(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/SSL_CTX_set_session_cache_mode.pod#L59-L65)). Hàm thêm phiên vào cache bỏ qua phiên có session ID rỗng ([ssl_lib.c dòng 3699-3708](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c#L3699-L3708), [dòng 3723-3744](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c#L3723-L3744)). Phiên nằm trong cache tới khi hết timeout.

Chương trình dưới đây đặt một STEK cố định cho server, chạy một phiên TLS 1.2 ECDHE-RSA với x25519 qua một cặp BIO, và ghi mọi byte của hai chiều. Hai bên đóng kết nối bằng `SSL_shutdown` rồi giải phóng đối tượng SSL, và chương trình in số phiên trong cache của server. Phần tấn công thứ nhất chỉ dùng bản ghi và 80 byte STEK. Nó tìm NewSessionTicket, kiểm HMAC, giải mã ticket, đọc master secret, rồi giải mã các record dữ liệu. Phần đối chứng chạy lại phiên với `SSL_OP_NO_TICKET` ở server. Phần tấn công thứ hai đóng vai kẻ đọc được bộ nhớ của server sau khi kết nối đã đóng. Nó lấy session ID từ ServerHello trong bản ghi, tìm phiên đó trong cache, rồi giải mã như phần thứ nhất. Hai lần chạy cuối tắt hẳn session cache, hay giải phóng đối tượng SSL của server mà không gọi `SSL_shutdown`:

<details>
<summary>Code</summary>

```cpp
// A TLS 1.2 session ticket key (STEK) undoes the forward secrecy of ECDHE.
// Client and server run in one process over memory BIOs; every byte up to the
// application data is recorded (the closing alerts are not).
// The attacker then uses only the recording and the 80-byte STEK: it decrypts the
// NewSessionTicket, takes the master secret out of it and decrypts the recorded
// application data. A second run with SSL_OP_NO_TICKET is the control: no ticket, but
// the server keeps the whole SSL_SESSION (master secret included) in its SSL_CTX
// session cache until the session times out, so a second attacker with the recording
// and a read of the server's memory still decrypts it; SSL_CTX_flush_sessions after the
// timeout empties the cache. Control 2 adds SSL_SESS_CACHE_OFF: nothing is kept.
// Control 3 frees the server SSL without SSL_shutdown: OpenSSL drops the cached session.
// Each server SSL_CTX lives until its attackers are done; the cache size is printed
// after the server SSL object is freed.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra ticket.cpp -o ticket -lssl -lcrypto && ./ticket
#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/kdf.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using bytes = std::vector<uint8_t>;

static void die(const char* what) {
    std::fprintf(stderr, "error: %s\n", what);
    ERR_print_errors_fp(stderr);
    std::exit(1);
}

static std::string hex(const uint8_t* p, size_t n, size_t shown = 8) {
    std::string s;
    char b[3];
    for (size_t i = 0; i < n && i < shown; ++i) {
        std::snprintf(b, sizeof b, "%02x", p[i]);
        s += b;
    }
    if (n > shown) s += "...";
    return s;
}

// Test-only STEK: 16-byte key name, 32-byte HMAC key, 32-byte AES key
// (the layout ssl3_ctx_ctrl SSL_CTRL_SET_TLSEXT_TICKET_KEYS copies), from seed 2026.
static bytes make_stek() {
    std::mt19937_64 rng(2026);
    bytes k(80);
    for (auto& x : k) x = static_cast<uint8_t>(rng());
    return k;
}

// Test-only self-signed RSA-2048 certificate for the server.
static void add_test_cert(SSL_CTX* ctx) {
    EVP_PKEY* key = EVP_RSA_gen(2048);
    X509* crt = X509_new();
    if (!key || !crt) die("key/cert");
    X509_set_version(crt, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(crt), 1);
    X509_gmtime_adj(X509_getm_notBefore(crt), 0);
    X509_gmtime_adj(X509_getm_notAfter(crt), 86400);
    X509_NAME* name = X509_get_subject_name(crt);
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                               reinterpret_cast<const unsigned char*>("bank.test"), -1, -1, 0);
    X509_set_issuer_name(crt, name);
    X509_set_pubkey(crt, key);
    if (!X509_sign(crt, key, EVP_sha256())) die("X509_sign");
    if (SSL_CTX_use_certificate(ctx, crt) != 1 || SSL_CTX_use_PrivateKey(ctx, key) != 1)
        die("use cert");
    X509_free(crt);
    EVP_PKEY_free(key);
}

struct Wire {
    bytes c2s, s2c;     // everything each side sent, in order
    bytes client_master; // only for the final comparison
    std::string cipher, group;
    SSL_CTX* sctx; // the server context, freed by main after the attackers
};

// Move pending bytes from one SSL's write BIO to the peer's read BIO, recording them.
static void pump(BIO* from, BIO* to, bytes& rec) {
    char buf[4096];
    int n;
    while ((n = BIO_read(from, buf, sizeof buf)) > 0) {
        rec.insert(rec.end(), buf, buf + n);
        BIO_write(to, buf, n);
    }
}

struct Setup {
    bool tickets;      // false: SSL_OP_NO_TICKET on the server
    bool cache;        // false: SSL_SESS_CACHE_OFF on the server
    bool close_notify; // false: SSL_free without SSL_shutdown
};

static Wire run_session(const bytes& stek, Setup setup) {
    SSL_CTX* sctx = SSL_CTX_new(TLS_server_method());
    SSL_CTX* cctx = SSL_CTX_new(TLS_client_method());
    if (!sctx || !cctx) die("SSL_CTX_new");
    for (SSL_CTX* c : {sctx, cctx}) {
        SSL_CTX_set_min_proto_version(c, TLS1_2_VERSION);
        SSL_CTX_set_max_proto_version(c, TLS1_2_VERSION);
        if (SSL_CTX_set_cipher_list(c, "ECDHE-RSA-AES128-GCM-SHA256") != 1) die("cipher");
        if (SSL_CTX_set1_groups_list(c, "X25519") != 1) die("groups");
    }
    add_test_cert(sctx);
    if (SSL_CTX_set_tlsext_ticket_keys(sctx, const_cast<uint8_t*>(stek.data()), stek.size()) != 1)
        die("ticket keys");
    if (!setup.tickets) SSL_CTX_set_options(sctx, SSL_OP_NO_TICKET);
    if (!setup.cache) SSL_CTX_set_session_cache_mode(sctx, SSL_SESS_CACHE_OFF);

    SSL* srv = SSL_new(sctx);
    SSL* cli = SSL_new(cctx);
    BIO *s_in = BIO_new(BIO_s_mem()), *s_out = BIO_new(BIO_s_mem());
    BIO *c_in = BIO_new(BIO_s_mem()), *c_out = BIO_new(BIO_s_mem());
    SSL_set_bio(srv, s_in, s_out);
    SSL_set_bio(cli, c_in, c_out);
    SSL_set_accept_state(srv);
    SSL_set_connect_state(cli);

    Wire w;
    int cdone = 0, sdone = 0;
    for (int i = 0; i < 20 && !(cdone && sdone); ++i) {
        if (!cdone) cdone = SSL_do_handshake(cli) == 1;
        pump(c_out, s_in, w.c2s);
        if (!sdone) sdone = SSL_do_handshake(srv) == 1;
        pump(s_out, c_in, w.s2c);
    }
    if (!cdone || !sdone) die("handshake");

    const char req[] = "GET /account HTTP/1.0";
    const char resp[] = "HTTP/1.0 200 OK balance=1234";
    char buf[256];
    if (SSL_write(cli, req, sizeof req - 1) <= 0) die("client write");
    pump(c_out, s_in, w.c2s);
    if (SSL_read(srv, buf, sizeof buf) <= 0) die("server read");
    if (SSL_write(srv, resp, sizeof resp - 1) <= 0) die("server write");
    pump(s_out, c_in, w.s2c);
    if (SSL_read(cli, buf, sizeof buf) <= 0) die("client read");

    w.client_master.resize(SSL_MAX_MASTER_KEY_LENGTH);
    w.client_master.resize(SSL_SESSION_get_master_key(SSL_get_session(cli), w.client_master.data(),
                                                      w.client_master.size()));
    w.cipher = SSL_get_cipher_name(cli);
    w.group = OBJ_nid2sn(SSL_get_negotiated_group(cli));

    // Close both ways with close_notify; these alerts are not added to the recording.
    if (setup.close_notify) {
        bytes closing;
        int cs = 0, ss = 0;
        for (int i = 0; i < 4 && !(cs == 1 && ss == 1); ++i) {
            if (cs != 1) cs = SSL_shutdown(cli);
            pump(c_out, s_in, closing);
            if (ss != 1) ss = SSL_shutdown(srv);
            pump(s_out, c_in, closing);
        }
        if (cs != 1 || ss != 1) die("shutdown");
    }
    SSL_free(cli);
    SSL_free(srv); // the connection is gone; its SSL_CTX (and session cache) stays
    SSL_CTX_free(cctx);
    w.sctx = sctx;
    return w;
}

// ---------------- attacker side: the recording ----------------

struct Record {
    uint8_t type;
    uint16_t version;
    bytes body;
};

static std::vector<Record> parse_records(const bytes& wire) {
    std::vector<Record> out;
    for (size_t i = 0; i + 5 <= wire.size();) {
        size_t len = wire[i + 3] << 8 | wire[i + 4];
        if (i + 5 + len > wire.size()) die("truncated record");
        out.push_back({wire[i], static_cast<uint16_t>(wire[i + 1] << 8 | wire[i + 2]),
                       bytes(wire.begin() + i + 5, wire.begin() + i + 5 + len)});
        i += 5 + len;
    }
    return out;
}

struct HsMsg {
    uint8_t type;
    size_t record; // 1-based record number
    bytes body;
};

// Plaintext handshake messages: those in type-22 records before ChangeCipherSpec.
static std::vector<HsMsg> plaintext_handshake(const std::vector<Record>& recs) {
    std::vector<HsMsg> out;
    for (size_t r = 0; r < recs.size() && recs[r].type != 20; ++r) {
        if (recs[r].type != 22) continue;
        const bytes& b = recs[r].body;
        for (size_t i = 0; i + 4 <= b.size();) {
            size_t len = b[i + 1] << 16 | b[i + 2] << 8 | b[i + 3];
            out.push_back({b[i], r + 1, bytes(b.begin() + i + 4, b.begin() + i + 4 + len)});
            i += 4 + len;
        }
    }
    return out;
}

static std::string types(const std::vector<Record>& recs) {
    std::string s;
    for (const auto& r : recs) s += std::to_string(r.type) + " ";
    s.pop_back();
    return s;
}

static bytes tls12_prf_sha256(const bytes& secret, const std::string& label, const bytes& seed1,
                              const bytes& seed2, size_t n) {
    bytes seed(label.begin(), label.end());
    seed.insert(seed.end(), seed1.begin(), seed1.end());
    seed.insert(seed.end(), seed2.begin(), seed2.end());
    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "TLS1-PRF", nullptr);
    EVP_KDF_CTX* kctx = EVP_KDF_CTX_new(kdf);
    OSSL_PARAM p[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, const_cast<char*>("SHA256"), 0),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SECRET, const_cast<uint8_t*>(secret.data()),
                                          secret.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SEED, seed.data(), seed.size()),
        OSSL_PARAM_construct_end()};
    bytes out(n);
    if (!kctx || EVP_KDF_derive(kctx, out.data(), n, p) != 1) die("TLS1-PRF");
    EVP_KDF_CTX_free(kctx);
    EVP_KDF_free(kdf);
    return out;
}

// RFC 5288 record: nonce = implicit IV (4) + explicit nonce (8);
// AAD = seq (8) + type (1) + version (2) + plaintext length (2).
static std::string gcm_open(const Record& r, uint64_t seq, const uint8_t* key, const uint8_t* iv4) {
    const bytes& b = r.body;
    size_t ptlen = b.size() - 8 - 16;
    uint8_t nonce[12], aad[13];
    std::memcpy(nonce, iv4, 4);
    std::memcpy(nonce + 4, b.data(), 8);
    for (int i = 0; i < 8; ++i) aad[i] = static_cast<uint8_t>(seq >> (56 - 8 * i));
    aad[8] = r.type;
    aad[9] = r.version >> 8;
    aad[10] = r.version & 0xff;
    aad[11] = ptlen >> 8;
    aad[12] = ptlen & 0xff;
    std::string pt(ptlen, '\0');
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    int len = 0, ok = EVP_DecryptInit_ex(c, EVP_aes_128_gcm(), nullptr, nullptr, nullptr) &&
                      EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) &&
                      EVP_DecryptInit_ex(c, nullptr, nullptr, key, nonce) &&
                      EVP_DecryptUpdate(c, nullptr, &len, aad, sizeof aad) &&
                      EVP_DecryptUpdate(c, reinterpret_cast<uint8_t*>(pt.data()), &len, b.data() + 8,
                                        ptlen) &&
                      EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_SET_TAG, 16,
                                          const_cast<uint8_t*>(b.data() + 8 + ptlen)) &&
                      EVP_DecryptFinal_ex(c, nullptr, &len) == 1;
    EVP_CIPHER_CTX_free(c);
    if (!ok) die("GCM tag mismatch");
    return pt;
}

// Index of the first application-data record (seq 1: Finished was seq 0).
static size_t first_appdata(const std::vector<Record>& recs) {
    for (size_t i = 0; i < recs.size(); ++i)
        if (recs[i].type == 23) return i;
    die("no application data");
    return 0;
}

// Same steps as the endpoints: key block from the master secret, then AES-128-GCM.
static void decrypt_appdata(const bytes& master, const bytes& client_random,
                            const bytes& server_random, const std::vector<Record>& c2s,
                            const std::vector<Record>& s2c) {
    // AES-128-GCM key block: client key 16, server key 16, client IV 4, server IV 4.
    bytes kb = tls12_prf_sha256(master, "key expansion", server_random, client_random, 40);
    std::printf("  key block (TLS1-PRF SHA-256, \"key expansion\") %zu B: client key %s, client IV %s\n",
                kb.size(), hex(kb.data(), 16).c_str(), hex(kb.data() + 32, 4).c_str());
    size_t ci = first_appdata(c2s), si = first_appdata(s2c);
    std::printf("  client record %zu (type 23, seq 1, %zu B = nonce 8 + data %zu + tag 16): \"%s\"\n",
                ci + 1, c2s[ci].body.size(), c2s[ci].body.size() - 24,
                gcm_open(c2s[ci], 1, kb.data(), kb.data() + 32).c_str());
    std::printf("  server record %zu (type 23, seq 1, %zu B = nonce 8 + data %zu + tag 16): \"%s\"\n",
                si + 1, s2c[si].body.size(), s2c[si].body.size() - 24,
                gcm_open(s2c[si], 1, kb.data() + 16, kb.data() + 36).c_str());
}

// Attacker 1: recording + STEK only.
static void attack(const Wire& w, const bytes& stek) {
    auto c2s = parse_records(w.c2s), s2c = parse_records(w.s2c);
    std::printf("  client->server: %zu records, %zu B, types %s\n", c2s.size(), w.c2s.size(),
                types(c2s).c_str());
    std::printf("  server->client: %zu records, %zu B, types %s\n", s2c.size(), w.s2c.size(),
                types(s2c).c_str());
    auto chs = plaintext_handshake(c2s), shs = plaintext_handshake(s2c);
    bytes client_random(chs.at(0).body.begin() + 2, chs.at(0).body.begin() + 34);
    bytes server_random(shs.at(0).body.begin() + 2, shs.at(0).body.begin() + 34);
    std::printf("  client_random %s  server_random %s\n", hex(client_random.data(), 32).c_str(),
                hex(server_random.data(), 32).c_str());
    for (const auto& m : shs)
        if (m.type == 12) // ServerKeyExchange: curve_type 3, named_curve, point length, point
            std::printf("  ServerKeyExchange: named_curve %u (x25519), ECDHE public %u B %s\n",
                        m.body[1] << 8 | m.body[2], m.body[3], hex(m.body.data() + 4, m.body[3]).c_str());

    const HsMsg* nst = nullptr;
    for (const auto& m : shs)
        if (m.type == 4) nst = &m;
    if (!nst) {
        std::printf("  NewSessionTicket (type 4) in plaintext: none -> nothing to decrypt\n");
        return;
    }
    const bytes& b = nst->body;
    uint32_t hint = b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
    size_t tlen = b[4] << 8 | b[5];
    const uint8_t* t = b.data() + 6;
    size_t ctlen = tlen - 16 - 16 - 32;
    std::printf("  NewSessionTicket in server record %zu (before ChangeCipherSpec): "
                "hint %u s, ticket %zu B\n",
                nst->record, hint, tlen);
    std::printf("  ticket = key name 16 + IV 16 + ciphertext %zu + HMAC 32\n", ctlen);
    std::printf("  key name %s matches STEK: %s\n", hex(t, 16).c_str(),
                std::memcmp(t, stek.data(), 16) == 0 ? "yes" : "no");

    uint8_t mac[32];
    unsigned maclen = 0;
    HMAC(EVP_sha256(), stek.data() + 16, 32, t, 32 + ctlen, mac, &maclen);
    std::printf("  HMAC-SHA256(STEK hmac key, key name + IV + ciphertext): %s\n",
                std::memcmp(mac, t + 32 + ctlen, 32) == 0 ? "ok" : "BAD");

    bytes der(ctlen);
    int l1 = 0, l2 = 0;
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    if (!EVP_DecryptInit_ex(c, EVP_aes_256_cbc(), nullptr, stek.data() + 48, t + 16) ||
        !EVP_DecryptUpdate(c, der.data(), &l1, t + 32, ctlen) ||
        !EVP_DecryptFinal_ex(c, der.data() + l1, &l2))
        die("AES-256-CBC");
    EVP_CIPHER_CTX_free(c);
    der.resize(l1 + l2);
    std::printf("  AES-256-CBC decrypt: %zu B -> %zu B DER SSL_SESSION + %zu B padding\n", ctlen,
                der.size(), ctlen - der.size());

    const uint8_t* p = der.data();
    SSL_SESSION* sess = d2i_SSL_SESSION(nullptr, &p, der.size());
    if (!sess) die("d2i_SSL_SESSION");
    bytes master(SSL_MAX_MASTER_KEY_LENGTH);
    master.resize(SSL_SESSION_get_master_key(sess, master.data(), master.size()));
    std::printf("  d2i_SSL_SESSION: %s, %s, master key %zu B\n",
                SSL_SESSION_get_protocol_version(sess) == TLS1_2_VERSION ? "TLSv1.2" : "?",
                SSL_CIPHER_get_name(SSL_SESSION_get0_cipher(sess)), master.size());
    SSL_SESSION_free(sess);
    std::printf("  master secret from ticket %s  client's %s  equal: %s\n",
                hex(master.data(), master.size()).c_str(),
                hex(w.client_master.data(), w.client_master.size()).c_str(),
                master == w.client_master ? "yes" : "no");
    decrypt_appdata(master, client_random, server_random, c2s, s2c);
}

// ServerHello body: version 2, random 32, session_id length 1, session_id.
static bytes server_session_id(const Wire& w) {
    auto shs = plaintext_handshake(parse_records(w.s2c));
    const bytes& sh = shs.at(0).body;
    return bytes(sh.begin() + 35, sh.begin() + 35 + sh[34]);
}

// ssl.h only declares LHASH_OF(SSL_SESSION); this defines the typed lh_SSL_SESSION_* calls.
DEFINE_LHASH_OF(SSL_SESSION);

struct Lookup {
    bytes id;
    SSL_SESSION* found;
};

static void match_id(SSL_SESSION* s, void* arg) {
    auto* l = static_cast<Lookup*>(arg);
    unsigned len = 0;
    const unsigned char* id = SSL_SESSION_get_id(s, &len);
    if (len == l->id.size() && std::memcmp(id, l->id.data(), len) == 0) l->found = s;
}

// Attacker 2: recording + a read of the server memory (its SSL_CTX session cache).
static void attack_cache(const Wire& w) {
    auto c2s = parse_records(w.c2s), s2c = parse_records(w.s2c);
    auto chs = plaintext_handshake(c2s), shs = plaintext_handshake(s2c);
    bytes client_random(chs.at(0).body.begin() + 2, chs.at(0).body.begin() + 34);
    bytes server_random(shs.at(0).body.begin() + 2, shs.at(0).body.begin() + 34);

    Lookup l{server_session_id(w), nullptr};
    lh_SSL_SESSION_doall_arg(SSL_CTX_sessions(w.sctx), match_id, &l);
    if (!l.found) {
        std::printf("  session ID %s: not in the cache\n", hex(l.id.data(), l.id.size()).c_str());
        return;
    }
    long time0 = SSL_SESSION_get_time(l.found), timeout = SSL_SESSION_get_timeout(l.found);
    std::printf("  session ID %s from ServerHello: SSL_SESSION found in cache, timeout %ld s\n",
                hex(l.id.data(), l.id.size()).c_str(), timeout);
    bytes master(SSL_MAX_MASTER_KEY_LENGTH);
    master.resize(SSL_SESSION_get_master_key(l.found, master.data(), master.size()));
    std::printf("  master secret from cache %s  client's %s  equal: %s\n",
                hex(master.data(), master.size()).c_str(),
                hex(w.client_master.data(), w.client_master.size()).c_str(),
                master == w.client_master ? "yes" : "no");
    decrypt_appdata(master, client_random, server_random, c2s, s2c);

    SSL_CTX_flush_sessions(w.sctx, time0 + timeout);
    long at_timeout = SSL_CTX_sess_number(w.sctx);
    SSL_CTX_flush_sessions(w.sctx, time0 + timeout + 1);
    std::printf("  SSL_CTX_flush_sessions(sctx, t): t = time + %ld -> cache holds %ld, "
                "t = time + %ld -> cache holds %ld\n",
                timeout, at_timeout, timeout + 1, SSL_CTX_sess_number(w.sctx));
}

static void print_cache(const Wire& w) {
    std::printf("  ServerHello session ID %zu B; server SSL_CTX cache after SSL_free(server): "
                "holds %ld\n",
                server_session_id(w).size(), SSL_CTX_sess_number(w.sctx));
}

int main() {
    bytes stek = make_stek();
    std::printf("STEK (test key, mt19937_64 seed 2026): %zu B = key name 16 + HMAC key 32 + AES key 32\n",
                stek.size());
    std::printf("  key name %s\n", hex(stek.data(), 16, 16).c_str());

    Wire w = run_session(stek, {true, true, true});
    std::printf("[session] TLS 1.2 %s, group %s, tickets on; server SSL freed\n", w.cipher.c_str(),
                w.group.c_str());
    print_cache(w);
    std::printf("[attacker: recording + STEK only]\n");
    attack(w, stek);
    SSL_CTX_free(w.sctx);

    Wire n = run_session(stek, {false, true, true});
    std::printf("[control] same session with SSL_OP_NO_TICKET on the server\n");
    print_cache(n);
    attack(n, stek);
    std::printf("[attacker: recording + server session cache]\n");
    attack_cache(n);
    SSL_CTX_free(n.sctx);

    Wire o = run_session(stek, {false, false, true});
    std::printf("[control 2] SSL_OP_NO_TICKET and SSL_SESS_CACHE_OFF on the server\n");
    print_cache(o);
    SSL_CTX_free(o.sctx);

    Wire q = run_session(stek, {false, true, false});
    std::printf("[control 3] SSL_OP_NO_TICKET, server SSL freed without SSL_shutdown (no close_notify)\n");
    print_cache(q);
    SSL_CTX_free(q.sctx);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra ticket.cpp -o ticket -lssl -lcrypto && ./ticket
# -> STEK (test key, mt19937_64 seed 2026): 80 B = key name 16 + HMAC key 32 + AES key 32
# ->   key name 2d08d1ea52599c3d70d419d13f9b2cf1
# -> [session] TLS 1.2 ECDHE-RSA-AES128-GCM-SHA256, group X25519, tickets on; server SSL freed
# ->   ServerHello session ID 0 B; server SSL_CTX cache after SSL_free(server): holds 0
# -> [attacker: recording + STEK only]
# ->   client->server: 5 records, 271 B, types 22 22 20 22 23
# ->   server->client: 8 records, 1359 B, types 22 22 22 22 22 20 22 23
# ->   client_random c883e9c85544839f...  server_random 9b5091f36a07ce11...
# ->   ServerKeyExchange: named_curve 29 (x25519), ECDHE public 32 B 2444f931a3cd187a...
# ->   NewSessionTicket in server record 5 (before ChangeCipherSpec): hint 7200 s, ticket 160 B
# ->   ticket = key name 16 + IV 16 + ciphertext 96 + HMAC 32
# ->   key name 2d08d1ea52599c3d... matches STEK: yes
# ->   HMAC-SHA256(STEK hmac key, key name + IV + ciphertext): ok
# ->   AES-256-CBC decrypt: 96 B -> 93 B DER SSL_SESSION + 3 B padding
# ->   d2i_SSL_SESSION: TLSv1.2, ECDHE-RSA-AES128-GCM-SHA256, master key 48 B
# ->   master secret from ticket 38630cef93531528...  client's 38630cef93531528...  equal: yes
# ->   key block (TLS1-PRF SHA-256, "key expansion") 40 B: client key 237e49b49df0caee..., client IV 86652ede
# ->   client record 5 (type 23, seq 1, 45 B = nonce 8 + data 21 + tag 16): "GET /account HTTP/1.0"
# ->   server record 8 (type 23, seq 1, 52 B = nonce 8 + data 28 + tag 16): "HTTP/1.0 200 OK balance=1234"
# -> [control] same session with SSL_OP_NO_TICKET on the server
# ->   ServerHello session ID 32 B; server SSL_CTX cache after SSL_free(server): holds 1
# ->   client->server: 5 records, 271 B, types 22 22 20 22 23
# ->   server->client: 7 records, 1212 B, types 22 22 22 22 20 22 23
# ->   client_random 111cfb1858571ddc...  server_random c5e8e27eaa989459...
# ->   ServerKeyExchange: named_curve 29 (x25519), ECDHE public 32 B ee582cce8f5a868e...
# ->   NewSessionTicket (type 4) in plaintext: none -> nothing to decrypt
# -> [attacker: recording + server session cache]
# ->   session ID 0008ee245b83e2a7... from ServerHello: SSL_SESSION found in cache, timeout 7200 s
# ->   master secret from cache 908a5a889c2527d1...  client's 908a5a889c2527d1...  equal: yes
# ->   key block (TLS1-PRF SHA-256, "key expansion") 40 B: client key effe4477402d21f3..., client IV 73d89d33
# ->   client record 5 (type 23, seq 1, 45 B = nonce 8 + data 21 + tag 16): "GET /account HTTP/1.0"
# ->   server record 7 (type 23, seq 1, 52 B = nonce 8 + data 28 + tag 16): "HTTP/1.0 200 OK balance=1234"
# ->   SSL_CTX_flush_sessions(sctx, t): t = time + 7200 -> cache holds 1, t = time + 7201 -> cache holds 0
# -> [control 2] SSL_OP_NO_TICKET and SSL_SESS_CACHE_OFF on the server
# ->   ServerHello session ID 0 B; server SSL_CTX cache after SSL_free(server): holds 0
# -> [control 3] SSL_OP_NO_TICKET, server SSL freed without SSL_shutdown (no close_notify)
# ->   ServerHello session ID 32 B; server SSL_CTX cache after SSL_free(server): holds 0
```

</details>

- **Ticket nằm trong record bản rõ thứ 5 của server**, sau ServerHello, Certificate, ServerKeyExchange và ServerHelloDone, trước ChangeCipherSpec (loại record 20). Thời hạn gợi ý 7200 giây là timeout mặc định 2 giờ của phiên trong OpenSSL ([t1_lib.c dòng 101-108](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L101-L108)).
- **Ticket dài 160 = 16 + 16 + 96 + 32 byte**: tên khóa, IV, bản mã và HMAC. Tên khóa khớp STEK và HMAC đúng. 96 byte bản mã giải ra 93 byte phiên dạng DER và 3 byte padding CBC.
- **Phiên DER chứa master secret 48 byte**, bằng master secret thật của client. Nó còn ghi cờ extended master secret và nhóm x25519, nhưng không chứa khóa tạm nào ([ssl_asn1.c dòng 49-78](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_asn1.c#L49-L78)). Kẻ tấn công cũng không cần khóa tạm, vì từ master secret đã tính được key block và giải mã được record như ở mục 3. Request `GET /account HTTP/1.0` dài 21 byte và response `HTTP/1.0 200 OK balance=1234` dài 28 byte đều đọc được.
- **Đối chứng.** Tắt ticket thì chiều server ngắn đi $1359 - 1212 = 147$ byte. Mất record NewSessionTicket dài $175 = 5 + 4 + 6 + 160$ byte: header record, header handshake, 4 byte thời hạn cộng 2 byte độ dài, và ticket. Mất extension `session_ticket` rỗng 4 byte trong ServerHello. Bù lại có session ID 32 byte, vì khi dùng ticket, server gửi session ID rỗng ([ssl_sess.c dòng 374-377](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_sess.c#L374-L377)). Vậy $147 = 175 + 4 - 32$.
- **Session cache giữ master secret khi tắt ticket.** Với ticket, session ID rỗng nên phiên không vào cache, và cache giữ 0 phiên. Tắt ticket thì cache giữ 1 phiên. Kẻ đọc được bộ nhớ của server tìm thấy phiên đó theo session ID trong bản ghi, lấy master secret, và đọc được cùng request và response. Lần này response nằm ở record 7 của server, vì không còn NewSessionTicket.
- **Phiên rời cache khi hết timeout.** Phiên hết hạn khi thời điểm kiểm lớn hơn hẳn thời điểm tạo phiên cộng timeout ([ssl_sess.c dòng 29-35](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_sess.c#L29-L35), [dòng 65](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_sess.c#L65)). `SSL_CTX_flush_sessions` xóa các phiên đã hết hạn ([dòng 1135-1171](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_sess.c#L1135-L1171)). Dòng `SSL_CTX_flush_sessions` của output cho thấy phiên còn ở giây thứ 7200 sau khi tạo, và mất ở giây thứ 7201.
- **Hai lần chạy cuối không để lại phiên nào.** Tắt cả session cache (`SSL_SESS_CACHE_OFF`) thì server gửi session ID rỗng, vì không có cache để nối lại ([statem_srvr.c dòng 2341-2344](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L2341-L2344)). Giải phóng đối tượng SSL mà chưa gửi close_notify thì OpenSSL coi kết nối đóng bất thường và xóa phiên khỏi cache ([ssl_lib.c dòng 1207-1208](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c#L1207-L1208), [ssl_sess.c dòng 1183-1192](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_sess.c#L1183-L1192)). Vậy phiên chỉ ở lại cache khi server đã đóng kết nối bằng close_notify, như ở lần chạy đối chứng.

Với TLS 1.2, phiên ECDHE chỉ có forward secrecy đối với khóa của chứng chỉ. Nó không có forward secrecy đối với STEK, và cả đối với session cache trong thời gian timeout. Springall và cộng sự viết rằng một phiên "forward secret" chưa thật sự forward secret chừng nào STEK đã mã hóa ticket của nó còn tồn tại ([Springall và cộng sự 2016, mục 2.2](https://jhalderm.com/pub/papers/forward-secrecy-imc16.pdf#page=3)). Họ đo được 22% domain dùng cùng một STEK ít nhất 7 ngày, và 10% ít nhất 30 ngày ([Springall và cộng sự 2016, mục 4.3](https://jhalderm.com/pub/papers/forward-secrecy-imc16.pdf#page=5)). Với session cache, 82% domain hỗ trợ nối lại bằng session ID chỉ cho nối lại trong tối đa 1 giờ, và 0.8% cho nối lại sau từ 24 giờ trở lên ([Springall và cộng sự 2016, mục 4.1](https://jhalderm.com/pub/papers/forward-secrecy-imc16.pdf#page=4)). STEK mặc định của OpenSSL sống bằng `SSL_CTX`, tức cả đời process nếu server tạo `SSL_CTX` một lần lúc khởi động. RFC 5077 chỉ ghi rằng khóa nên được đổi định kỳ ([RFC 5077 mục 5.5](https://www.rfc-editor.org/rfc/rfc5077#section-5.5)). RFC 9325 chặt hơn: STEK MUST được đổi định kỳ, ví dụ mỗi tuần, khóa cũ MUST bị hủy, và server TLS 1.2 SHOULD NOT nối lại phiên quá cũ ([RFC 9325 mục 3.4](https://www.rfc-editor.org/rfc/rfc9325#section-3.4)).

### 6.4. Nối lại phiên trong TLS 1.3

TLS 1.3 sửa hai chỗ của mục 6.3. Thứ nhất, NewSessionTicket không còn đi ở dạng bản rõ: nó là thông điệp sau handshake, nên được mã hóa bằng khóa ứng dụng ([RFC 8446 mục 4.6](https://www.rfc-editor.org/rfc/rfc8446#section-4.6)). Thứ hai, ticket không chứa khóa của phiên cũ, mà gắn với một PSK dẫn từ resumption master secret ([RFC 8446 mục 4.6.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.6.1), [resumption.md](../../../network/application/tls/resumption/resumption.md) mục 2). Resumption master secret sinh từ Master Secret bằng Derive-Secret với nhãn `res master` ([RFC 8446 mục 7.1](https://www.rfc-editor.org/rfc/rfc8446#section-7.1)). Đó là HKDF một chiều, nên có PSK cũng không tính ngược ra khóa của phiên đã sinh ra nó.

Nhưng ticket vẫn đi bản rõ một lần. Khi nối lại phiên, client gửi ticket làm định danh (identity) trong extension `pre_shared_key` của ClientHello, và định danh này không được mã hóa ([RFC 8446 mục 4.2.11](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.11), [phụ lục E.1](https://www.rfc-editor.org/rfc/rfc8446#appendix-E.1)). Mặc định OpenSSL dùng ticket stateless: ticket là phiên đã mã hóa bằng STEK, và với TLS 1.3, trường master secret của phiên chứa chính PSK ([statem_srvr.c dòng 3917-3926](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L3917-L3926)). Vậy kẻ có STEK và bản ghi của một kết nối nối lại tính ra PSK của kết nối đó. Với ticket stateful, ticket chỉ là khóa tra cứu, và PSK nằm trong session cache của server như ở mục 6.3 ([SSL_CTX_set_options(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/SSL_CTX_set_options.pod#L280-L293)). PSK mở được hai thứ:

- **Dữ liệu 0-RTT**, vì khóa của nó, client_early_traffic_secret, chỉ sinh từ PSK và ClientHello ([RFC 8446 mục 7.1](https://www.rfc-editor.org/rfc/rfc8446#section-7.1)). RFC 8446 ghi rằng dữ liệu này không có forward secrecy ([RFC 8446 mục 2.3](https://www.rfc-editor.org/rfc/rfc8446#section-2.3), resumption.md mục 4).
- **Kết nối nối lại với `psk_ke`**, vì $Z$ khi đó là Hash.length byte 0 (mục 4.2). RFC 8446 ghi rằng forward secrecy không được thỏa ở chế độ này ([RFC 8446 phụ lục E.1](https://www.rfc-editor.org/rfc/rfc8446#appendix-E.1)).

Chương trình dưới đây kiểm cả hai điều, theo cách của chương trình ở mục 6.3: client và server chạy trong một process, server có STEK cố định, và mọi byte được ghi lại. Kết nối 0 là handshake đầy đủ để client nhận ticket. Ba kết nối sau nối lại phiên bằng ticket mới nhất mà client có:

1. **Kết nối 1** dùng cấu hình mặc định, tức `psk_dhe_ke`.
2. **Kết nối 2** dùng `psk_ke`. Client OpenSSL chỉ đề nghị `psk_ke` khi bật `SSL_OP_ALLOW_NO_DHE_KEX` ([extensions_clnt.c dòng 566-590](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L566-L590)), và server chỉ nhận nó với cùng tùy chọn ([extensions_srvr.c dòng 553-558](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L553-L558)). Ngay cả khi đó, server vẫn chạy (EC)DHE nếu `key_share` của client dùng được. Vì vậy ở kết nối này client chỉ có nhóm X448, còn server chỉ nhận X25519. Không có nhóm chung, nên server không gửi HelloRetryRequest mà nối lại bằng `psk_ke` ([extensions.c dòng 1358-1399](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1358-L1399)).
3. **Kết nối 3** gửi một request bằng 0-RTT, với `psk_dhe_ke`. Server bật `SSL_OP_NO_ANTI_REPLAY`, vì khi cho phép 0-RTT mà thiếu tùy chọn này, OpenSSL 3.0.2 chuyển sang ticket stateful để chống replay ([statem_srvr.c dòng 3951-3959](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L3951-L3959), [SSL_read_early_data(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/SSL_read_early_data.pod#L284-L326)).

Phần tấn công chỉ dùng bản ghi và STEK. Nó tính key schedule của RFC 8446 mục 7.1 như chương trình ở [key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md) mục 4:

<details>
<summary>Code</summary>

```cpp
// TLS 1.3 resumption with OpenSSL stateless tickets: what a stolen STEK opens.
// Client and server run in one process over memory BIOs; every byte is recorded.
// Connection 0 is a full handshake; connections 1-3 resume with the latest ticket
// (1: psk_dhe_ke, 2: psk_ke, 3: psk_dhe_ke with 0-RTT data). The attacker then uses
// only the recordings and the 80-byte STEK: it takes the ticket from the plaintext
// ClientHello, decrypts it, takes the PSK and runs the RFC 8446 key schedule.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra psk13.cpp -o psk13 -lssl -lcrypto && ./psk13
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using bytes = std::vector<uint8_t>;

static void die(const char* what) {
    std::fprintf(stderr, "error: %s\n", what);
    ERR_print_errors_fp(stderr);
    std::exit(1);
}

static std::string hex(const bytes& v, size_t shown = 8) {
    std::string s;
    char b[3];
    for (size_t i = 0; i < v.size() && i < shown; ++i) {
        std::snprintf(b, sizeof b, "%02x", v[i]);
        s += b;
    }
    if (v.size() > shown) s += "...";
    return s;
}

static bytes cat(bytes a, const bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

// Test-only STEK: key name 16, HMAC key 32, AES key 32, from mt19937_64 seed 8446.
static bytes make_stek() {
    std::mt19937_64 rng(8446);
    bytes k(80);
    for (auto& x : k) x = static_cast<uint8_t>(rng());
    return k;
}

// Test-only self-signed RSA-2048 certificate for the server.
static void add_test_cert(SSL_CTX* ctx) {
    EVP_PKEY* key = EVP_RSA_gen(2048);
    X509* crt = X509_new();
    if (!key || !crt) die("key/cert");
    X509_set_version(crt, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(crt), 1);
    X509_gmtime_adj(X509_getm_notBefore(crt), 0);
    X509_gmtime_adj(X509_getm_notAfter(crt), 86400);
    X509_NAME* name = X509_get_subject_name(crt);
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                               reinterpret_cast<const unsigned char*>("bank.test"), -1, -1, 0);
    X509_set_issuer_name(crt, name);
    X509_set_pubkey(crt, key);
    if (!X509_sign(crt, key, EVP_sha256())) die("X509_sign");
    if (SSL_CTX_use_certificate(ctx, crt) != 1 || SSL_CTX_use_PrivateKey(ctx, key) != 1)
        die("use cert");
    X509_free(crt);
    EVP_PKEY_free(key);
}

// ---------------- client and server: one process, memory BIOs ----------------

enum Mode { FULL, DHE, KE, EARLY };

struct Wire {
    bytes c2s, s2c;   // everything each side sent, in order
    bytes client_psk; // check only: master key of the session the client resumed
    int tickets = 0;  // NewSessionTickets the client received
    bool resumed = false;
    std::string early_status;
};

static int tickets_seen = 0;
static int count_ticket(SSL*, SSL_SESSION*) {
    ++tickets_seen;
    return 0;
}

static void pump(BIO* from, BIO* to, bytes& rec) {
    char buf[4096];
    int n;
    while ((n = BIO_read(from, buf, sizeof buf)) > 0) {
        rec.insert(rec.end(), buf, buf + n);
        BIO_write(to, buf, n);
    }
}

static const char req[] = "GET /account HTTP/1.0";
static const char resp[] = "HTTP/1.0 200 OK balance=1234";

static Wire run(SSL_CTX* sctx, SSL_CTX* cctx, SSL_SESSION* resume, Mode mode, SSL_SESSION** next) {
    SSL* srv = SSL_new(sctx);
    SSL* cli = SSL_new(cctx);
    BIO *s_in = BIO_new(BIO_s_mem()), *s_out = BIO_new(BIO_s_mem());
    BIO *c_in = BIO_new(BIO_s_mem()), *c_out = BIO_new(BIO_s_mem());
    SSL_set_bio(srv, s_in, s_out);
    SSL_set_bio(cli, c_in, c_out);
    SSL_set_accept_state(srv);
    SSL_set_connect_state(cli);
    if (mode == KE) { // offer psk_ke too, and no group the server shares
        SSL_set_options(cli, SSL_OP_ALLOW_NO_DHE_KEX);
        if (SSL_set1_groups_list(cli, "X448") != 1) die("client groups");
    }
    Wire w;
    if (resume) {
        if (SSL_set_session(cli, resume) != 1) die("SSL_set_session");
        w.client_psk.resize(EVP_MAX_MD_SIZE);
        w.client_psk.resize(SSL_SESSION_get_master_key(resume, w.client_psk.data(), w.client_psk.size()));
    }
    tickets_seen = 0;
    char buf[256];
    size_t n = 0;
    if (mode == EARLY) {
        if (SSL_write_early_data(cli, req, sizeof req - 1, &n) != 1) die("SSL_write_early_data");
        pump(c_out, s_in, w.c2s);
    }
    std::string early;
    bool sfinish = mode != EARLY;
    int cdone = 0, sdone = 0;
    for (int i = 0; i < 20 && !(cdone && sdone); ++i) {
        if (!sfinish) {
            int r = SSL_read_early_data(srv, buf, sizeof buf, &n);
            if (r == SSL_READ_EARLY_DATA_SUCCESS) early.append(buf, n);
            else if (r == SSL_READ_EARLY_DATA_FINISH) sfinish = true;
            else if (SSL_get_error(srv, 0) != SSL_ERROR_WANT_READ) die("SSL_read_early_data");
        } else if (!sdone) {
            sdone = SSL_do_handshake(srv) == 1;
        }
        pump(s_out, c_in, w.s2c);
        if (!cdone) cdone = SSL_do_handshake(cli) == 1;
        pump(c_out, s_in, w.c2s);
    }
    if (!cdone || !sdone) die("handshake");
    if (mode == EARLY && early != req) die("early data");

    if (mode != EARLY) {
        if (SSL_write(cli, req, sizeof req - 1) <= 0) die("client write");
        pump(c_out, s_in, w.c2s);
        if (SSL_read(srv, buf, sizeof buf) <= 0) die("server read");
    }
    if (SSL_write(srv, resp, sizeof resp - 1) <= 0) die("server write");
    pump(s_out, c_in, w.s2c);
    if (SSL_read(cli, buf, sizeof buf) <= 0) die("client read");

    w.tickets = tickets_seen;
    w.resumed = SSL_session_reused(cli);
    int st = SSL_get_early_data_status(cli);
    if (st == SSL_EARLY_DATA_ACCEPTED) w.early_status = "accepted";
    else if (st == SSL_EARLY_DATA_REJECTED) w.early_status = "rejected";
    else w.early_status = "not sent";
    *next = SSL_get1_session(cli); // the session holding the latest ticket
    // close_notify both ways: SSL_free without it marks the session not resumable
    SSL_shutdown(cli);
    pump(c_out, s_in, w.c2s);
    SSL_shutdown(srv);
    pump(s_out, c_in, w.s2c);
    SSL_free(cli);
    SSL_free(srv);
    return w;
}

// ---------------- attacker side: recordings + STEK only ----------------

struct Record {
    size_t index; // 1-based record number in its direction
    uint8_t type;
    bytes header, body;
};

static std::vector<Record> parse_records(const bytes& wire) {
    std::vector<Record> out;
    for (size_t i = 0; i + 5 <= wire.size();) {
        size_t len = wire[i + 3] << 8 | wire[i + 4];
        if (i + 5 + len > wire.size()) die("truncated record");
        out.push_back({out.size() + 1, wire[i], bytes(wire.begin() + i, wire.begin() + i + 5),
                       bytes(wire.begin() + i + 5, wire.begin() + i + 5 + len)});
        i += 5 + len;
    }
    return out;
}

// Handshake messages (4-byte header included) packed in one record body.
static std::vector<bytes> split_messages(const bytes& b) {
    std::vector<bytes> out;
    for (size_t i = 0; i + 4 <= b.size();) {
        size_t len = b[i + 1] << 16 | b[i + 2] << 8 | b[i + 3];
        out.emplace_back(b.begin() + i, b.begin() + i + 4 + len);
        i += 4 + len;
    }
    return out;
}

static const char* msg_name(uint8_t t) {
    switch (t) {
    case 4: return "NewSessionTicket";
    case 5: return "EndOfEarlyData";
    case 8: return "EncryptedExtensions";
    case 11: return "Certificate";
    case 15: return "CertificateVerify";
    case 20: return "Finished";
    default: return "?";
    }
}

static const char* group_name(unsigned g) {
    return g == 0x1d ? "x25519" : g == 0x1e ? "x448" : g == 0x17 ? "secp256r1" : "?";
}

// Extensions of a ClientHello or ServerHello body (handshake header removed).
static std::vector<std::pair<unsigned, bytes>> extensions(const bytes& m, bool client) {
    size_t i = 2 + 32;
    i += 1 + m[i]; // legacy_session_id
    if (client) {
        i += 2 + (m[i] << 8 | m[i + 1]); // cipher_suites
        i += 1 + m[i];                   // legacy_compression_methods
    } else {
        i += 2 + 1; // cipher_suite, legacy_compression_method
    }
    size_t end = i + 2 + (m[i] << 8 | m[i + 1]);
    std::vector<std::pair<unsigned, bytes>> out;
    for (i += 2; i + 4 <= end;) {
        unsigned type = m[i] << 8 | m[i + 1];
        size_t len = m[i + 2] << 8 | m[i + 3];
        out.emplace_back(type, bytes(m.begin() + i + 4, m.begin() + i + 4 + len));
        i += 4 + len;
    }
    return out;
}

static const bytes* find_ext(const std::vector<std::pair<unsigned, bytes>>& exts, unsigned type) {
    for (const auto& e : exts)
        if (e.first == type) return &e.second;
    return nullptr;
}

struct Suite {
    const char* name;
    const EVP_MD* md;
    const EVP_CIPHER* aead;
    size_t keylen;
};

static Suite suite(unsigned id) {
    if (id == 0x1301) return {"TLS_AES_128_GCM_SHA256", EVP_sha256(), EVP_aes_128_gcm(), 16};
    if (id == 0x1302) return {"TLS_AES_256_GCM_SHA384", EVP_sha384(), EVP_aes_256_gcm(), 32};
    if (id == 0x1303) return {"TLS_CHACHA20_POLY1305_SHA256", EVP_sha256(), EVP_chacha20_poly1305(), 32};
    die("cipher suite");
    return {};
}

// HKDF (RFC 5869) and the TLS 1.3 labels (RFC 8446 section 7.1) with the suite's hash.
static bytes hmac(const Suite& s, const bytes& key, const bytes& data) {
    uint8_t out[EVP_MAX_MD_SIZE];
    unsigned len = 0;
    HMAC(s.md, key.data(), key.size(), data.data(), data.size(), out, &len);
    return bytes(out, out + len);
}
static bytes hash(const Suite& s, const bytes& data) {
    uint8_t out[EVP_MAX_MD_SIZE];
    unsigned len = 0;
    EVP_Digest(data.data(), data.size(), out, &len, s.md, nullptr);
    return bytes(out, out + len);
}
static size_t hlen(const Suite& s) { return EVP_MD_get_size(s.md); }
static bytes extract(const Suite& s, const bytes& salt, const bytes& ikm) { return hmac(s, salt, ikm); }
static bytes expand_label(const Suite& s, const bytes& secret, const std::string& label, const bytes& ctx,
                          size_t length) {
    std::string full = "tls13 " + label;
    bytes info{static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length),
               static_cast<uint8_t>(full.size())};
    info.insert(info.end(), full.begin(), full.end());
    info.push_back(static_cast<uint8_t>(ctx.size()));
    info = cat(info, ctx);
    bytes out, t;
    for (uint8_t n = 1; out.size() < length; ++n) {
        t = hmac(s, secret, cat(cat(t, info), bytes{n}));
        out = cat(out, t);
    }
    out.resize(length);
    return out;
}
static bytes derive_secret(const Suite& s, const bytes& secret, const std::string& label, const bytes& msgs) {
    return expand_label(s, secret, label, hash(s, msgs), hlen(s));
}

struct Traffic {
    bytes key, iv;
    uint64_t seq;
};
static Traffic traffic(const Suite& s, const bytes& secret) {
    return {expand_label(s, secret, "key", {}, s.keylen), expand_label(s, secret, "iv", {}, 12), 0};
}

// RFC 8446 section 5.2/5.3: nonce = iv XOR seq, AAD = 5-byte record header,
// plaintext = content, inner type, zero padding. False if the tag check fails.
static bool open13(const Suite& s, Traffic& t, const Record& r, uint8_t& type, bytes& pt) {
    if (r.body.size() < 17) return false;
    uint8_t nonce[12];
    std::memcpy(nonce, t.iv.data(), 12);
    for (int i = 0; i < 8; ++i) nonce[4 + i] ^= static_cast<uint8_t>(t.seq >> (56 - 8 * i));
    size_t ctlen = r.body.size() - 16;
    pt.assign(ctlen, 0);
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    int len = 0;
    bool ok = EVP_DecryptInit_ex(c, s.aead, nullptr, nullptr, nullptr) &&
              EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_IVLEN, 12, nullptr) &&
              EVP_DecryptInit_ex(c, nullptr, nullptr, t.key.data(), nonce) &&
              EVP_DecryptUpdate(c, nullptr, &len, r.header.data(), 5) &&
              EVP_DecryptUpdate(c, pt.data(), &len, r.body.data(), ctlen) &&
              EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_TAG, 16,
                                  const_cast<uint8_t*>(r.body.data() + ctlen)) &&
              EVP_DecryptFinal_ex(c, nullptr, &len) == 1;
    EVP_CIPHER_CTX_free(c);
    if (!ok) return false;
    while (!pt.empty() && pt.back() == 0) pt.pop_back();
    if (pt.empty()) return false;
    type = pt.back();
    pt.pop_back();
    ++t.seq;
    return true;
}

// Ticket as ticket.cpp: key name 16 + IV 16 + AES-256-CBC(DER SSL_SESSION) + HMAC-SHA256 32.
static bytes psk_from_ticket(const bytes& t, const bytes& stek, std::string& info) {
    size_t ctlen = t.size() - 16 - 16 - 32;
    uint8_t mac[32];
    unsigned maclen = 0;
    HMAC(EVP_sha256(), stek.data() + 16, 32, t.data(), 32 + ctlen, mac, &maclen);
    if (std::memcmp(t.data(), stek.data(), 16) != 0 || std::memcmp(mac, t.data() + 32 + ctlen, 32) != 0)
        die("ticket key name or HMAC");
    bytes der(ctlen);
    int l1 = 0, l2 = 0;
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    if (!EVP_DecryptInit_ex(c, EVP_aes_256_cbc(), nullptr, stek.data() + 48, t.data() + 16) ||
        !EVP_DecryptUpdate(c, der.data(), &l1, t.data() + 32, ctlen) ||
        !EVP_DecryptFinal_ex(c, der.data() + l1, &l2))
        die("AES-256-CBC");
    EVP_CIPHER_CTX_free(c);
    der.resize(l1 + l2);
    const uint8_t* p = der.data();
    SSL_SESSION* sess = d2i_SSL_SESSION(nullptr, &p, der.size());
    if (!sess) die("d2i_SSL_SESSION");
    bytes psk(EVP_MAX_MD_SIZE);
    psk.resize(SSL_SESSION_get_master_key(sess, psk.data(), psk.size()));
    info = std::to_string(der.size()) + " B DER, " +
           (SSL_SESSION_get_protocol_version(sess) == TLS1_3_VERSION ? "TLSv1.3 " : "? ") +
           SSL_CIPHER_get_name(SSL_SESSION_get0_cipher(sess));
    SSL_SESSION_free(sess);
    return psk;
}

static void attack(const Wire& w, const bytes& stek) {
    auto c2s = parse_records(w.c2s), s2c = parse_records(w.s2c);
    bytes ch = split_messages(c2s.at(0).body).at(0), sh = split_messages(s2c.at(0).body).at(0);
    auto cx = extensions(bytes(ch.begin() + 4, ch.end()), true);
    auto sx = extensions(bytes(sh.begin() + 4, sh.end()), false);

    std::string modes, shares;
    if (const bytes* e = find_ext(cx, 45))
        for (size_t i = 1; i <= e->at(0); ++i) modes += (*e)[i] == 1 ? " psk_dhe_ke" : " psk_ke";
    if (const bytes* e = find_ext(cx, 51))
        for (size_t i = 2; i + 4 <= e->size(); i += 4 + ((*e)[i + 2] << 8 | (*e)[i + 3]))
            shares += std::string(" ") + group_name((*e)[i] << 8 | (*e)[i + 1]);
    const bytes* pk = find_ext(cx, 41);
    if (!pk) die("no pre_shared_key");
    size_t ids = (*pk)[0] << 8 | (*pk)[1], tlen = (*pk)[2] << 8 | (*pk)[3];
    bytes ticket(pk->begin() + 4, pk->begin() + 4 + tlen);
    bool early = find_ext(cx, 42) != nullptr;
    std::printf("  ClientHello: psk modes%s; key_share%s; early_data %s; PSK identities %zu B, "
                "ticket %zu B\n", modes.c_str(), shares.c_str(), early ? "yes" : "no", ids, tlen);

    std::string info;
    bytes psk = psk_from_ticket(ticket, stek, info);
    std::printf("  ticket: key name = STEK's, HMAC ok, AES-256-CBC -> %s\n", info.c_str());
    std::printf("  PSK = session master key, %zu B %s; PSK from ticket equals client's: %s\n", psk.size(),
                hex(psk).c_str(), psk == w.client_psk ? "yes" : "no");

    static const bytes hrr_random = {0xcf, 0x21, 0xad, 0x74, 0xe5, 0x9a, 0x61, 0x11, 0xbe, 0x1d, 0x8c,
                                     0x02, 0x1e, 0x65, 0xb8, 0x91, 0xc2, 0xa2, 0x11, 0x16, 0x7a, 0xbb,
                                     0x8c, 0x5e, 0x07, 0x9e, 0x09, 0xe2, 0xc8, 0xa8, 0x33, 0x9c};
    bool hrr = bytes(sh.begin() + 6, sh.begin() + 38) == hrr_random;
    unsigned cs_id = sh[4 + 2 + 32 + 1 + sh[4 + 34]] << 8 | sh[4 + 2 + 32 + 1 + sh[4 + 34] + 1];
    Suite s = suite(cs_id);
    const bytes* sks = find_ext(sx, 51);
    const bytes* spk = find_ext(sx, 41);
    std::string ks = sks ? group_name((*sks)[0] << 8 | (*sks)[1]) : "absent";
    std::string sel = spk ? "identity " + std::to_string((*spk)[0] << 8 | (*spk)[1]) : "absent";
    std::printf("  ServerHello: %s, pre_shared_key %s, key_share %s; HelloRetryRequest: %s\n", s.name,
                sel.c_str(), ks.c_str(), hrr ? "yes" : "no");

    std::vector<const Record*> enc_c, enc_s; // encrypted records; CCS (type 20) skipped
    for (const auto& r : c2s)
        if (r.type == 23) enc_c.push_back(&r);
    for (const auto& r : s2c)
        if (r.type == 23) enc_s.push_back(&r);
    size_t ic = 0, is = 0;
    uint8_t type;
    bytes pt;

    bytes zeros(hlen(s), 0);
    bytes es = extract(s, zeros, psk); // Early Secret: the PSK is the only input
    if (early) {
        Traffic ce = traffic(s, derive_secret(s, es, "c e traffic", ch));
        for (bool eoed = false; !eoed && ic < enc_c.size();) {
            const Record& r = *enc_c[ic++];
            if (!open13(s, ce, r, type, pt)) die("early data");
            eoed = type == 22 && pt.at(0) == 5;
            std::string what = msg_name(pt[0]);
            if (type == 23) what = "data \"" + std::string(pt.begin(), pt.end()) + "\"";
            std::printf("  client record %zu, client_early_traffic_secret: %s\n", r.index, what.c_str());
        }
    }

    // RFC 8446 7.1: Z is the (EC)DHE secret, or Hash.length zeros if there is none.
    // Without key_share Z is known; with it the attacker can only try the same zeros.
    bytes hs = extract(s, derive_secret(s, es, "derived", {}), zeros);
    bytes transcript = cat(ch, sh);
    bytes c_hs = derive_secret(s, hs, "c hs traffic", transcript);
    bytes s_hs = derive_secret(s, hs, "s hs traffic", transcript);
    Traffic sht = traffic(s, s_hs), cht = traffic(s, c_hs);
    std::string names;
    bool fin = false, verify_ok = false;
    while (!fin) {
        const Record& r = *enc_s.at(is++);
        if (!open13(s, sht, r, type, pt)) {
            std::printf("  server record %zu (1st encrypted), handshake key from Z = %zu zero bytes: "
                        "AEAD tag check failed, Z unknown\n",
                        r.index, zeros.size());
            return;
        }
        for (const bytes& m : split_messages(pt)) {
            names += std::string(" ") + msg_name(m[0]);
            if (m[0] == 20) {
                bytes fk = expand_label(s, s_hs, "finished", {}, hlen(s));
                verify_ok = bytes(m.begin() + 4, m.end()) == hmac(s, fk, hash(s, transcript));
                fin = true;
            }
            transcript = cat(transcript, m);
        }
    }
    std::printf("  Z = %zu zero bytes; server, handshake key:%s (verify_data %s)\n", zeros.size(),
                names.c_str(), verify_ok ? "ok" : "BAD");
    bytes ms = extract(s, derive_secret(s, hs, "derived", {}), zeros);
    Traffic cap = traffic(s, derive_secret(s, ms, "c ap traffic", transcript));
    Traffic sap = traffic(s, derive_secret(s, ms, "s ap traffic", transcript));

    // Decrypt the rest of one direction: handshake key until Finished, then the application key.
    auto show = [&](const char* who, const std::vector<const Record*>& recs, size_t i, Traffic& hsk,
                    Traffic& ap) {
        std::string line;
        bool app = &hsk == &ap;
        for (; i < recs.size(); ++i) {
            Traffic& t = app ? ap : hsk;
            if (!open13(s, t, *recs[i], type, pt)) die("record");
            if (type == 23) line += " \"" + std::string(pt.begin(), pt.end()) + "\"";
            else if (type == 21) line += pt.size() == 2 && pt[1] == 0 ? " close_notify" : " alert";
            else
                for (const bytes& m : split_messages(pt)) line += std::string(" ") + msg_name(m[0]);
            if (!app && type == 22 && pt[0] == 20) {
                std::printf("  %s, handshake key:%s\n", who, line.c_str());
                line.clear();
                app = true;
            }
        }
        std::printf("  %s, application key:%s\n", who, line.c_str());
    };
    show("client", enc_c, ic, cht, cap);
    show("server", enc_s, is, sap, sap);
}

int main() {
    bytes stek = make_stek();
    SSL_CTX* sctx = SSL_CTX_new(TLS_server_method());
    SSL_CTX* cctx = SSL_CTX_new(TLS_client_method());
    if (!sctx || !cctx) die("SSL_CTX_new");
    for (SSL_CTX* c : {sctx, cctx}) {
        SSL_CTX_set_min_proto_version(c, TLS1_3_VERSION);
        SSL_CTX_set_max_proto_version(c, TLS1_3_VERSION);
        if (SSL_CTX_set1_groups_list(c, "X25519") != 1) die("groups");
    }
    add_test_cert(sctx);
    if (SSL_CTX_set_tlsext_ticket_keys(sctx, stek.data(), stek.size()) != 1) die("ticket keys");
    // Early data on; without SSL_OP_NO_ANTI_REPLAY OpenSSL 3.0.2 then issues stateful
    // tickets (a session ID kept in the server cache) instead of encrypted sessions.
    // SSL_OP_ALLOW_NO_DHE_KEX: accept psk_ke when the client offers it.
    SSL_CTX_set_max_early_data(sctx, 16384);
    SSL_CTX_set_options(sctx, SSL_OP_NO_ANTI_REPLAY | SSL_OP_ALLOW_NO_DHE_KEX);
    SSL_CTX_set_session_cache_mode(cctx, SSL_SESS_CACHE_CLIENT);
    SSL_CTX_sess_set_new_cb(cctx, count_ticket);
    std::printf("STEK (test key, mt19937_64 seed 8446): %zu B; server: TLS 1.3 only, groups X25519, "
                "max_early_data 16384,\n  SSL_OP_NO_ANTI_REPLAY, SSL_OP_ALLOW_NO_DHE_KEX\n", stek.size());

    const char* titles[] = {"full handshake, X25519", "resumption, default client",
                            "resumption, psk_ke allowed, client X448", "resumption, 0-RTT request"};
    Mode modes[] = {FULL, DHE, KE, EARLY};
    std::vector<Wire> wires;
    SSL_SESSION* sess = nullptr;
    for (int i = 0; i < 4; ++i) {
        SSL_SESSION* next = nullptr;
        wires.push_back(run(sctx, cctx, sess, modes[i], &next));
        const Wire& w = wires.back();
        std::printf("[conn %d] %s: resumed %s, early data %s, NewSessionTickets %d\n", i, titles[i],
                    w.resumed ? "yes" : "no", w.early_status.c_str(), w.tickets);
        SSL_SESSION_free(sess);
        sess = next;
    }
    SSL_SESSION_free(sess);
    SSL_CTX_free(cctx);
    SSL_CTX_free(sctx); // the server is gone; only the STEK copy and the recordings remain

    for (int i = 1; i < 4; ++i) {
        std::printf("[attacker, conn %d: recording + STEK only]\n", i);
        attack(wires[i], stek);
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra psk13.cpp -o psk13 -lssl -lcrypto && ./psk13
# -> STEK (test key, mt19937_64 seed 8446): 80 B; server: TLS 1.3 only, groups X25519, max_early_data 16384,
# ->   SSL_OP_NO_ANTI_REPLAY, SSL_OP_ALLOW_NO_DHE_KEX
# -> [conn 0] full handshake, X25519: resumed no, early data not sent, NewSessionTickets 2
# -> [conn 1] resumption, default client: resumed yes, early data not sent, NewSessionTickets 1
# -> [conn 2] resumption, psk_ke allowed, client X448: resumed yes, early data not sent, NewSessionTickets 1
# -> [conn 3] resumption, 0-RTT request: resumed yes, early data accepted, NewSessionTickets 1
# -> [attacker, conn 1: recording + STEK only]
# ->   ClientHello: psk modes psk_dhe_ke; key_share x25519; early_data no; PSK identities 214 B, ticket 208 B
# ->   ticket: key name = STEK's, HMAC ok, AES-256-CBC -> 135 B DER, TLSv1.3 TLS_AES_256_GCM_SHA384
# ->   PSK = session master key, 48 B 79c1ead2a2cc358c...; PSK from ticket equals client's: yes
# ->   ServerHello: TLS_AES_256_GCM_SHA384, pre_shared_key identity 0, key_share x25519; HelloRetryRequest: no
# ->   server record 3 (1st encrypted), handshake key from Z = 48 zero bytes: AEAD tag check failed, Z unknown
# -> [attacker, conn 2: recording + STEK only]
# ->   ClientHello: psk modes psk_dhe_ke psk_ke; key_share x448; early_data no; PSK identities 214 B, ticket 208 B
# ->   ticket: key name = STEK's, HMAC ok, AES-256-CBC -> 135 B DER, TLSv1.3 TLS_AES_256_GCM_SHA384
# ->   PSK = session master key, 48 B 669881455817c09f...; PSK from ticket equals client's: yes
# ->   ServerHello: TLS_AES_256_GCM_SHA384, pre_shared_key identity 0, key_share absent; HelloRetryRequest: no
# ->   Z = 48 zero bytes; server, handshake key: EncryptedExtensions Finished (verify_data ok)
# ->   client, handshake key: Finished
# ->   client, application key: "GET /account HTTP/1.0" close_notify
# ->   server, application key: NewSessionTicket "HTTP/1.0 200 OK balance=1234" close_notify
# -> [attacker, conn 3: recording + STEK only]
# ->   ClientHello: psk modes psk_dhe_ke; key_share x25519; early_data yes; PSK identities 214 B, ticket 208 B
# ->   ticket: key name = STEK's, HMAC ok, AES-256-CBC -> 136 B DER, TLSv1.3 TLS_AES_256_GCM_SHA384
# ->   PSK = session master key, 48 B a52269f9bf65a36b...; PSK from ticket equals client's: yes
# ->   ServerHello: TLS_AES_256_GCM_SHA384, pre_shared_key identity 0, key_share x25519; HelloRetryRequest: no
# ->   client record 3, client_early_traffic_secret: data "GET /account HTTP/1.0"
# ->   client record 4, client_early_traffic_secret: EndOfEarlyData
# ->   server record 3 (1st encrypted), handshake key from Z = 48 zero bytes: AEAD tag check failed, Z unknown
```

</details>

Dòng `NewSessionTickets` là số ticket client nhận ở mỗi kết nối: OpenSSL gửi hai ticket sau handshake đầy đủ và một ticket sau mỗi lần nối lại (resumption.md mục 2).

- **Ticket đi bản rõ trong ClientHello.** `pre_shared_key` mang 214 byte định danh: 2 byte độ dài, ticket 208 byte và 4 byte `obfuscated_ticket_age` ([RFC 8446 mục 4.2.11](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.11)). Ticket dài 208 = 16 + 16 + 144 + 32 byte: tên khóa, IV, bản mã và HMAC, cùng định dạng với mục 6.3. 144 byte bản mã là phiên dạng DER, dài 135 hay 136 byte tùy lần chạy, cộng padding CBC. PSK dài 48 byte, bằng Hash.length của SHA-384, hàm băm của suite `TLS_AES_256_GCM_SHA384`. Ở cả ba kết nối, PSK lấy từ ticket bằng PSK mà client giữ.
- **`psk_dhe_ke` giữ kín dữ liệu.** ServerHello của kết nối 1 có `key_share` x25519, nên $Z$ là bí mật của một lần ECDHE mới. Kẻ tấn công thử $Z$ toàn byte 0, và record mã hóa đầu tiên của server sai tag AEAD. Record đó là record thứ 3, sau ServerHello và record ChangeCipherSpec của chế độ tương thích middlebox.
- **`psk_ke` mở cả kết nối.** ServerHello của kết nối 2 không có `key_share`. Với $Z$ là 48 byte 0, kẻ tấn công tính được mọi secret. Nó giải mã EncryptedExtensions và Finished của server, thấy `verify_data` của Finished đúng, rồi đọc request, response, NewSessionTicket mới và alert `close_notify`.
- **0-RTT lộ cả khi có `psk_dhe_ke`.** Kết nối 3 vẫn chạy ECDHE, nên phần sau handshake vẫn kín như kết nối 1. Nhưng record 3 và 4 của client, mã hóa bằng khóa sinh từ client_early_traffic_secret, đọc được: request 0-RTT và thông điệp EndOfEarlyData.

Với `psk_dhe_ke`, kết nối nối lại chạy một lần ECDHE mới, nên dữ liệu sau handshake vẫn an toàn khi PSK hay STEK lộ về sau. RFC 9325 vì vậy khuyên server SHOULD chọn `psk_dhe_ke` và trả `key_share` ở mỗi lần nối lại ([RFC 9325 mục 3.4](https://www.rfc-editor.org/rfc/rfc9325#section-3.4)). ClientHello của curl với OpenSSL 3.0.2 chỉ đề nghị `psk_dhe_ke` ([client-hello.md](../../../network/application/tls/message/client-hello/client-hello.md) mục 4.8).

## 7. Chi phí trong handshake

Với ECDHE, mỗi bên làm bốn bước cho mỗi handshake: sinh khóa, chuyển khóa công khai thành byte của `key_share` (encode), đọc `key_share` của bên kia thành khóa (decode), và derive. Chương trình dưới đây đo bốn bước đó như libssl làm, tức tạo mới mọi context ở mỗi lần, cho bảy nhóm. Để so sánh, nó đo thêm các phép tính bất đối xứng khác của server: giải mã RSA-2048 của RSA key transport, chữ ký RSA-PSS 2048 bit và chữ ký ECDSA P-256. Cách đo giống [ecdh.md](../ecdh/ecdh.md) mục 9.1. Số chu kỳ đếm bằng một chuỗi lệnh `xor` phụ thuộc nhau. Chương trình chạy ghim trên CPU 2, một P-core, trong khi CPU 1, luồng còn lại của cùng lõi, để rảnh. Mỗi dòng là trung vị của 5 lần đo, mỗi lần 10 đoạn 50 ms, kèm min và max:

<details>
<summary>Code</summary>

```cpp
// CPU cost of the (EC)DHE work one side does in one TLS 1.3 handshake, per
// group, step by step as libssl 3.0 does it on the client (ssl/s3_lib.c
// ssl_generate_pkey_group and ssl_derive, ssl/statem/extensions_clnt.c):
//   keygen: new context from the group name + EVP_PKEY_keygen (per handshake),
//   encode: EVP_PKEY_get1_encoded_public_key (the key_share bytes),
//   decode: EVP_PKEY_new + EVP_PKEY_copy_parameters + set1_encoded_public_key,
//   derive: new derive context + EVP_PKEY_derive_set_peer + EVP_PKEY_derive.
// EVP_PKEY_derive_set_peer runs EVP_PKEY_public_check on the peer key; the
// "(check)" line times that part of derive alone; total does not add it again.
// For comparison: RSA-2048 decryption of a 48-byte premaster (TLS 1.2 RSA key
// transport), RSA-2048 rsa_pss_rsae_sha256 and ECDSA P-256 SHA-256 signatures
// of a TLS 1.3 CertificateVerify input, each with fresh contexts as libssl.
// Clock: a chain of dependent xor instructions (about one cycle each), timed
// right before and after every 50 ms slice. Each line: 5 runs of 10 slices,
// median and min-max of cycles per operation, and microseconds per operation
// (median run). Also reports how busy the other hardware thread of the same
// core was meanwhile. All keys come from OpenSSL's RNG: test keys only.
//   g++ -std=c++17 -O2 -Wall -Wextra cost.cpp -o cost -lcrypto
//   taskset -c 2 ./cost
#define OPENSSL_SUPPRESS_DEPRECATED  // EC_GROUP_method_of() is deprecated in 3.0
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/dh.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <sched.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using clk = std::chrono::steady_clock;
static double since(clk::time_point t0) { return std::chrono::duration<double>(clk::now() - t0).count(); }

// Cycles per second, from 8 million xor instructions in one dependency chain.
static double hz() {
    const long iters = 1000000;
    long c = iters, x = 1, y = 3;
    const auto t0 = clk::now();
    asm volatile("1:\n\t.rept 8\n\txor %2, %1\n\t.endr\n\tdec %0\n\tjnz 1b" : "+r"(c), "+r"(x) : "r"(y));
    return 8.0 * iters / since(t0);
}

// The other CPUs (hardware threads) of the core that runs this program.
static std::vector<int> siblings() {
    const int self = sched_getcpu();
    std::ifstream f("/sys/devices/system/cpu/cpu" + std::to_string(self) + "/topology/thread_siblings_list");
    std::string list;
    std::getline(f, list);
    std::vector<int> out;
    std::stringstream ss(list);
    for (std::string part; std::getline(ss, part, ',');) {
        const std::size_t dash = part.find('-');
        const int lo = std::stoi(part.substr(0, dash));
        const int hi = dash == std::string::npos ? lo : std::stoi(part.substr(dash + 1));
        for (int c = lo; c <= hi; ++c)
            if (c != self) out.push_back(c);
    }
    return out;
}

// Busy and total time of one CPU so far, in clock ticks, from /proc/stat.
static std::pair<long, long> ticks(int cpu) {
    std::ifstream f("/proc/stat");
    const std::string tag = "cpu" + std::to_string(cpu);
    for (std::string line; std::getline(f, line);) {
        std::istringstream in(line);
        std::string name;
        in >> name;
        if (name != tag) continue;
        long v[8] = {}, total = 0;
        for (long& x : v) {
            in >> x;
            total += x;
        }
        return {total - v[3] - v[4], total};  // fields 4 and 5 are idle and iowait
    }
    return {0, 0};
}

static double clock_lo = 1e30, clock_hi = 0;

// One output line: cycles per operation, median (min, max) of 5 runs, and
// microseconds per operation of the median run.
template <class Op>
static void measure(const char* group, const char* step, Op op) {
    std::vector<double> per_op, us;
    for (int run = 0; run < 5; ++run) {
        double cycles = 0, ops = 0, secs = 0;
        for (int slice = 0; slice < 10; ++slice) {
            const double f0 = hz();
            const auto t0 = clk::now();
            double s = 0;
            do {
                op();
                ops += 1;
                s = since(t0);
            } while (s < 0.05);
            cycles += s * (f0 + hz()) / 2;
            secs += s;
        }
        per_op.push_back(cycles / ops);
        us.push_back(1e6 * secs / ops);
        clock_lo = std::min(clock_lo, cycles / secs);
        clock_hi = std::max(clock_hi, cycles / secs);
    }
    std::sort(per_op.begin(), per_op.end());
    std::sort(us.begin(), us.end());
    std::printf("%-10s %-8s median %9.0f cycles (min %9.0f, max %9.0f) %9.1f us\n", group, step, per_op[2],
                per_op[0], per_op[4], us[2]);
}

static void need(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "failed: %s\n", what);
        std::exit(1);
    }
}

struct group {
    const char* name;       // TLS name, as in providers/common/capabilities.c
    const char* algorithm;  // EVP_PKEY algorithm
    const char* realname;   // group name passed to EVP_PKEY_CTX_set_group_name
};

// ssl_generate_pkey_group: a fresh key for the group.
static EVP_PKEY* keygen(const group& g) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, g.algorithm, nullptr);
    EVP_PKEY* key = nullptr;
    need(ctx && EVP_PKEY_keygen_init(ctx) > 0 && EVP_PKEY_CTX_set_group_name(ctx, g.realname) > 0 &&
             EVP_PKEY_keygen(ctx, &key) > 0,
         "keygen");
    EVP_PKEY_CTX_free(ctx);
    return key;
}

// The key_share bytes of a key.
static std::vector<unsigned char> encode(EVP_PKEY* key) {
    unsigned char* p = nullptr;
    const std::size_t n = EVP_PKEY_get1_encoded_public_key(key, &p);
    need(n > 0, "encode");
    std::vector<unsigned char> out(p, p + n);
    OPENSSL_free(p);
    return out;
}

// extensions_clnt.c: the peer key from its key_share bytes, with the group
// parameters copied from the own key.
static EVP_PKEY* decode(EVP_PKEY* own, const std::vector<unsigned char>& share) {
    EVP_PKEY* peer = EVP_PKEY_new();
    need(peer && EVP_PKEY_copy_parameters(peer, own) > 0 &&
             EVP_PKEY_set1_encoded_public_key(peer, share.data(), share.size()) > 0,
         "decode");
    return peer;
}

// ssl_derive: a new derive context each time; DH output padded to the size of p.
static std::vector<unsigned char> derive(EVP_PKEY* own, EVP_PKEY* peer) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_pkey(nullptr, own, nullptr);
    std::size_t n = 0;
    need(ctx && EVP_PKEY_derive_init(ctx) > 0 && EVP_PKEY_derive_set_peer(ctx, peer) > 0 &&
             EVP_PKEY_derive(ctx, nullptr, &n) > 0,
         "derive init");
    if (EVP_PKEY_is_a(own, "DH")) EVP_PKEY_CTX_set_dh_pad(ctx, 1);
    unsigned char* pms = static_cast<unsigned char*>(OPENSSL_malloc(n));
    need(pms && EVP_PKEY_derive(ctx, pms, &n) > 0, "derive");
    std::vector<unsigned char> out(pms, pms + n);
    OPENSSL_clear_free(pms, n);
    EVP_PKEY_CTX_free(ctx);
    return out;
}

// The check that EVP_PKEY_derive_set_peer runs (crypto/evp/exchange.c).
static void public_check(EVP_PKEY* peer) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_pkey(nullptr, peer, nullptr);
    need(ctx && EVP_PKEY_public_check(ctx) > 0, "public check");
    EVP_PKEY_CTX_free(ctx);
}

static int bn_bits(EVP_PKEY* key, const char* param) {
    BIGNUM* bn = nullptr;
    need(EVP_PKEY_get_bn_param(key, param, &bn) > 0, "bn param");
    const int bits = BN_num_bits(bn);
    BN_clear_free(bn);
    return bits;
}

// TLS 1.3 CertificateVerify input: 64 spaces, context string, 0, transcript hash.
static std::vector<unsigned char> cert_verify_tbs() {
    std::vector<unsigned char> tbs(64, 0x20);
    const char ctx[] = "TLS 1.3, server CertificateVerify";
    tbs.insert(tbs.end(), ctx, ctx + sizeof ctx);  // includes the 0 byte
    for (int i = 0; i < 32; ++i) tbs.push_back(static_cast<unsigned char>(i));
    return tbs;
}

// statem_lib.c tls_construct_cert_verify: DigestSign with a fresh context.
static std::size_t sign(EVP_PKEY* key, bool pss, const std::vector<unsigned char>& tbs, unsigned char* sig) {
    EVP_MD_CTX* md = EVP_MD_CTX_new();
    EVP_PKEY_CTX* pctx = nullptr;
    need(md && EVP_DigestSignInit_ex(md, &pctx, "SHA256", nullptr, nullptr, key, nullptr) > 0, "sign init");
    if (pss)
        need(EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING) > 0 &&
                 EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST) > 0,
             "pss");
    std::size_t n = 0;
    need(EVP_DigestSign(md, nullptr, &n, tbs.data(), tbs.size()) > 0 && n <= 512 &&
             EVP_DigestSign(md, sig, &n, tbs.data(), tbs.size()) > 0,
         "sign");
    EVP_MD_CTX_free(md);
    return n;
}

// statem_srvr.c tls_process_cke_rsa: PKCS#1 v1.5 with the TLS padding mode.
static void rsa_decrypt(EVP_PKEY* key, const std::vector<unsigned char>& ct, unsigned char out[48]) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_pkey(nullptr, key, nullptr);
    unsigned int version = 0x0303;
    OSSL_PARAM params[] = {OSSL_PARAM_construct_uint(OSSL_ASYM_CIPHER_PARAM_TLS_CLIENT_VERSION, &version),
                           OSSL_PARAM_construct_end()};
    std::size_t n = 48;
    need(ctx && EVP_PKEY_decrypt_init(ctx) > 0 &&
             EVP_PKEY_CTX_set_rsa_padding(ctx, RSA_PKCS1_WITH_TLS_PADDING) > 0 &&
             EVP_PKEY_CTX_set_params(ctx, params) > 0 &&
             EVP_PKEY_decrypt(ctx, out, &n, ct.data(), ct.size()) > 0 && n == 48,
         "rsa decrypt");
    EVP_PKEY_CTX_free(ctx);
}

int main() {
    const std::vector<int> sib = siblings();
    std::vector<std::pair<long, long>> before;
    for (int c : sib) before.push_back(ticks(c));

    const group groups[] = {{"X25519", "X25519", "X25519"},       {"X448", "X448", "X448"},
                            {"P-256", "EC", "prime256v1"},         {"P-384", "EC", "secp384r1"},
                            {"P-521", "EC", "secp521r1"},          {"ffdhe2048", "DH", "ffdhe2048"},
                            {"ffdhe3072", "DH", "ffdhe3072"}};

    std::printf("%s; 5 runs x 10 slices of 50 ms per line\n", OpenSSL_version(OPENSSL_VERSION));
    const EC_METHOD* m256 = EC_GROUP_method_of(EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1));
    const EC_METHOD* m384 = EC_GROUP_method_of(EC_GROUP_new_by_curve_name(NID_secp384r1));
    const EC_METHOD* m521 = EC_GROUP_method_of(EC_GROUP_new_by_curve_name(NID_secp521r1));
    std::printf("EC_METHOD: P-256 mont %s nistp256 %s; P-384 mont %s; P-521 nistp521 %s\n",
                m256 == EC_GFp_mont_method() ? "yes" : "no", m256 == EC_GFp_nistp256_method() ? "yes" : "no",
                m384 == EC_GFp_mont_method() ? "yes" : "no", m521 == EC_GFp_nistp521_method() ? "yes" : "no");

    // Sizes and a correctness check: both sides of each group get the same secret.
    std::string shares = "key_share bytes:", secrets = "shared secret bytes:", exps;
    bool agree = true;
    for (const group& g : groups) {
        EVP_PKEY* a = keygen(g);
        EVP_PKEY* b = keygen(g);
        EVP_PKEY* pb = decode(a, encode(b));
        EVP_PKEY* pa = decode(b, encode(a));
        const std::vector<unsigned char> za = derive(a, pb), zb = derive(b, pa);
        agree = agree && za == zb;
        shares += " " + std::string(g.name) + " " + std::to_string(encode(a).size()) + ",";
        secrets += " " + std::string(g.name) + " " + std::to_string(za.size()) + ",";
        if (EVP_PKEY_is_a(a, "DH"))
            exps += std::string(exps.empty() ? "DH private key bits:" : ";") + " " + g.name + " " +
                    std::to_string(bn_bits(a, OSSL_PKEY_PARAM_PRIV_KEY)) + " (q " +
                    std::to_string(bn_bits(a, OSSL_PKEY_PARAM_FFC_Q)) + ")";
        EVP_PKEY_free(a);
        EVP_PKEY_free(b);
        EVP_PKEY_free(pa);
        EVP_PKEY_free(pb);
    }
    shares.pop_back();
    secrets.pop_back();
    std::printf("%s\n%s\n%s\n", shares.c_str(), secrets.c_str(), exps.c_str());
    std::printf("both sides derive the same secret in all 7 groups: %s\n", agree ? "yes" : "NO");

    for (const group& g : groups) {
        EVP_PKEY* own = keygen(g);
        EVP_PKEY* peer_key = keygen(g);
        const std::vector<unsigned char> share = encode(peer_key);
        EVP_PKEY* peer = decode(own, share);
        measure(g.name, "keygen", [&] { EVP_PKEY_free(keygen(g)); });
        measure("", "encode", [&] { encode(own); });
        measure("", "decode", [&] { EVP_PKEY_free(decode(own, share)); });
        measure("", "derive", [&] { derive(own, peer); });
        measure("", "(check)", [&] { public_check(peer); });
        measure("", "total", [&] {
            EVP_PKEY* k = keygen(g);
            encode(k);
            EVP_PKEY* p = decode(k, share);
            derive(k, p);
            EVP_PKEY_free(p);
            EVP_PKEY_free(k);
        });
        EVP_PKEY_free(peer);
        EVP_PKEY_free(peer_key);
        EVP_PKEY_free(own);
    }

    EVP_PKEY* rsa = EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", static_cast<std::size_t>(2048));
    EVP_PKEY* ecdsa = EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256");
    need(rsa && ecdsa, "signing keys");
    unsigned char pm[48], out[48], sig[512];
    pm[0] = 3;
    pm[1] = 3;
    for (int i = 2; i < 48; ++i) pm[i] = static_cast<unsigned char>(i * 37);
    EVP_PKEY_CTX* ectx = EVP_PKEY_CTX_new_from_pkey(nullptr, rsa, nullptr);
    std::vector<unsigned char> ct(256);
    std::size_t ctlen = ct.size();
    need(ectx && EVP_PKEY_encrypt_init(ectx) > 0 && EVP_PKEY_CTX_set_rsa_padding(ectx, RSA_PKCS1_PADDING) > 0 &&
             EVP_PKEY_encrypt(ectx, ct.data(), &ctlen, pm, sizeof pm) > 0 && ctlen == 256,
         "rsa encrypt");
    EVP_PKEY_CTX_free(ectx);
    rsa_decrypt(rsa, ct, out);
    need(std::memcmp(out, pm, 48) == 0, "premaster round trip");
    const std::vector<unsigned char> tbs = cert_verify_tbs();
    measure("RSA-2048", "decrypt", [&] { rsa_decrypt(rsa, ct, out); });
    measure("RSA-2048", "PSS sign", [&] { sign(rsa, true, tbs, sig); });
    measure("P-256", "ECDSA", [&] { sign(ecdsa, false, tbs, sig); });
    std::printf("clock from the xor chain: %.2f to %.2f GHz\n", clock_lo / 1e9, clock_hi / 1e9);

    for (std::size_t i = 0; i < sib.size(); ++i) {
        const auto after = ticks(sib[i]);
        std::printf("sibling cpu%d busy %.1f%% meanwhile\n", sib[i],
                    100.0 * (after.first - before[i].first) / std::max(1L, after.second - before[i].second));
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra cost.cpp -o cost -lcrypto
taskset -c 2 ./cost
# -> OpenSSL 3.0.2 15 Mar 2022; 5 runs x 10 slices of 50 ms per line
# -> EC_METHOD: P-256 mont no nistp256 no; P-384 mont yes; P-521 nistp521 yes
# -> key_share bytes: X25519 32, X448 56, P-256 65, P-384 97, P-521 133, ffdhe2048 256, ffdhe3072 384
# -> shared secret bytes: X25519 32, X448 56, P-256 32, P-384 48, P-521 66, ffdhe2048 256, ffdhe3072 384
# -> DH private key bits: ffdhe2048 224 (q 2047); ffdhe3072 274 (q 3071)
# -> both sides derive the same secret in all 7 groups: yes
# -> X25519     keygen   median    138512 cycles (min    138136, max    139023)      30.2 us
# ->            encode   median       421 cycles (min       420, max       422)       0.1 us
# ->            decode   median      4974 cycles (min      4948, max      4985)       1.1 us
# ->            derive   median    122635 cycles (min    121993, max    122772)      26.9 us
# ->            (check)  median      3475 cycles (min      3459, max      3487)       0.8 us
# ->            total    median    267279 cycles (min    266343, max    269443)      59.6 us
# -> X448       keygen   median    628746 cycles (min    624898, max    632425)     143.0 us
# ->            encode   median       424 cycles (min       421, max       425)       0.1 us
# ->            decode   median      4675 cycles (min      4601, max      4696)       1.1 us
# ->            derive   median    594525 cycles (min    593703, max    596475)     142.2 us
# ->            (check)  median      2841 cycles (min      2818, max      2870)       0.7 us
# ->            total    median   1238898 cycles (min   1228903, max   1243155)     291.6 us
# -> P-256      keygen   median     87220 cycles (min     85956, max     87936)      20.9 us
# ->            encode   median     17194 cycles (min     17155, max     17302)       3.9 us
# ->            decode   median     16284 cycles (min     15286, max     16494)       3.9 us
# ->            derive   median    388044 cycles (min    385909, max    388692)      89.0 us
# ->            (check)  median    190084 cycles (min    189786, max    192854)      44.1 us
# ->            total    median    511715 cycles (min    511011, max    518850)     120.7 us
# -> P-384      keygen   median   2245117 cycles (min   2221764, max   2254989)     540.0 us
# ->            encode   median      4303 cycles (min      4241, max      4344)       1.0 us
# ->            decode   median     16485 cycles (min     16429, max     16569)       3.9 us
# ->            derive   median   3552496 cycles (min   3537750, max   3576227)     849.8 us
# ->            (check)  median   1385335 cycles (min   1367713, max   1394185)     327.5 us
# ->            total    median   5844490 cycles (min   5807133, max   5910011)    1388.7 us
# -> P-521      keygen   median    574089 cycles (min    570233, max    580817)     133.2 us
# ->            encode   median     56331 cycles (min     56074, max     56790)      13.1 us
# ->            decode   median     15991 cycles (min     15831, max     16139)       3.8 us
# ->            derive   median   1996669 cycles (min   1994390, max   2006420)     467.0 us
# ->            (check)  median    999942 cycles (min    990221, max   1002099)     231.9 us
# ->            total    median   2651832 cycles (min   2643296, max   2673109)     614.1 us
# -> ffdhe2048  keygen   median   1060340 cycles (min   1056905, max   1067390)     244.2 us
# ->            encode   median      2334 cycles (min      2325, max      2348)       0.5 us
# ->            decode   median      8019 cycles (min      7988, max      8044)       1.9 us
# ->            derive   median   7796282 cycles (min   7765904, max   7837575)    1782.3 us
# ->            (check)  median   6772982 cycles (min   6668177, max   6795174)    1549.2 us
# ->            total    median   8848153 cycles (min   8816064, max   8883400)    2027.7 us
# -> ffdhe3072  keygen   median   2665168 cycles (min   2661840, max   2672743)     606.5 us
# ->            encode   median      3014 cycles (min      2995, max      3028)       0.7 us
# ->            decode   median      8227 cycles (min      8194, max      8268)       1.9 us
# ->            derive   median  24798951 cycles (min  24695188, max  24815217)    5634.5 us
# ->            (check)  median  22114650 cycles (min  21851363, max  22306578)    5033.9 us
# ->            total    median  27497513 cycles (min  27399823, max  27690093)    6293.2 us
# -> RSA-2048   decrypt  median   2075595 cycles (min   2065737, max   2088092)     478.1 us
# -> RSA-2048   PSS sign median   2100421 cycles (min   2087178, max   2109647)     481.7 us
# -> P-256      ECDSA    median     89260 cycles (min     89133, max     90402)      20.6 us
# -> clock from the xor chain: 4.02 to 4.61 GHz
# -> sibling cpu1 busy 0.5% meanwhile
```

</details>

Bảng dưới gom trung vị của tổng bốn bước, kèm kích thước `key_share` ở mục 4.3. Cột cuối tính bằng lệnh ngay sau bảng:

<div align="center">

| Nhóm | `key_share` (byte) | Tổng (chu kỳ) | Tổng (µs) | So với X25519 |
|:---|---:|---:|---:|---:|
| X25519 | 32 | 267279 | 59.6 | 1 |
| P-256 | 65 | 511715 | 120.7 | 1.9 |
| X448 | 56 | 1238898 | 291.6 | 4.6 |
| P-521 | 133 | 2651832 | 614.1 | 9.9 |
| P-384 | 97 | 5844490 | 1388.7 | 21.9 |
| ffdhe2048 | 256 | 8848153 | 2027.7 | 33.1 |
| ffdhe3072 | 384 | 27497513 | 6293.2 | 102.9 |

</div>

<details>
<summary>Output</summary>

```bash
python3 -c 'x = 267279; t = {"X448": 1238898, "P-256": 511715, "P-384": 5844490, "P-521": 2651832, "ffdhe2048": 8848153, "ffdhe3072": 27497513}; print("total / X25519: " + ", ".join("%s %.1f" % (k, v / x) for k, v in t.items())); d = {"P-256": (190084, 388044), "ffdhe2048": (6772982, 7796282), "ffdhe3072": (22114650, 24798951)}; print("check / derive: " + ", ".join("%s %.2f" % (k, c / v) for k, (c, v) in d.items()) + "; P-256 derive - check = %d" % (388044 - 190084)); rsa, pss, ecdsa = 2075595, 2100421, 89260; print("RSA-2048 decrypt / X25519 total: %.2f" % (rsa / x)); print("server per handshake: RSA key transport %d, ECDHE_RSA %d (%.2f of RSA), ECDHE_ECDSA %d (%.2f of RSA)" % (rsa, pss + x, (pss + x) / rsa, ecdsa + x, (ecdsa + x) / rsa)); print("X25519 keygen / RSA-PSS sign: %.3f" % (138512 / pss))'
# -> total / X25519: X448 4.6, P-256 1.9, P-384 21.9, P-521 9.9, ffdhe2048 33.1, ffdhe3072 102.9
# -> check / derive: P-256 0.49, ffdhe2048 0.87, ffdhe3072 0.89; P-256 derive - check = 197960
# -> RSA-2048 decrypt / X25519 total: 7.77
# -> server per handshake: RSA key transport 2075595, ECDHE_RSA 2367700 (1.14 of RSA), ECDHE_ECDSA 356539 (0.17 of RSA)
# -> X25519 keygen / RSA-PSS sign: 0.066
```

</details>

- **X25519 rẻ nhất: 267279 chu kỳ, 59.6 µs cho mỗi bên.** Sinh khóa tốn 138512 chu kỳ, nhiều hơn derive (122635). OpenSSL tính khóa công khai X25519 bằng phép nhân điểm sinh trên đường cong Edwards tương đương, viết bằng C với mỗi phần tử của trường là mười số nguyên 32 bit, còn derive dùng bản assembly ([ecdh.md](../ecdh/ecdh.md) mục 9.1).
- **P-256 tốn gấp 1.9 lần, vì derive còn kiểm khóa của bên kia.** Derive tốn 388044 chu kỳ, trong đó bước kiểm, dòng `(check)`, tốn 190084. `EVP_PKEY_derive_set_peer` luôn gọi bước kiểm khóa công khai đầy đủ ([exchange.c dòng 398-403](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/exchange.c#L398-L403), [dòng 500-503](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/exchange.c#L500-L503)). Với đường cong, bước này nhân khóa công khai với bậc $n$ và đòi ra điểm vô cực ([ec_key.c dòng 490-491](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_key.c#L490-L491), [ecdh.md](../ecdh/ecdh.md) mục 8.1). Đó là một phép nhân vô hướng thứ hai, chiếm 49% derive. Phần còn lại, 197960 chu kỳ, gần với khoảng 183 nghìn chu kỳ mà ecdh.md mục 9.1 đo cho derive P-256 với context chuẩn bị sẵn. Ngược lại, sinh khóa P-256 rẻ hơn cả X25519, 87220 chu kỳ, vì bản cài nistz256 nhân điểm sinh bằng một bảng các bội của $G$ tính sẵn (ecdh.md mục 9.1).
- **Decode của nhóm đường cong NIST tốn khoảng 16 nghìn chu kỳ**, so với 4974 của X25519, vì OpenSSL kiểm điểm nằm trên đường cong ngay khi đọc ([ecp_oct.c dòng 358-363](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_oct.c#L358-L363), [ec_lib.c dòng 875-878](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_lib.c#L875-L878)). Đó là bước 3 trong bốn bước kiểm ở ecdh.md mục 8.1.
- **ffdhe tốn hơn hẳn**: gấp 33.1 lần X25519 với ffdhe2048 và 102.9 lần với ffdhe3072. Phần lớn nằm ở bước kiểm khóa của bên kia, tính $Y^{q} \bmod p$ với $q$ dài 2047 hay 3071 bit ([ffc_key_validate.c dòng 78-80](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ffc/ffc_key_validate.c#L78-L80)). Bước này chiếm 87% và 89% derive. Khóa riêng thì ngắn, 224 và 274 bit ở lần đo này (dòng `DH private key bits`), nên sinh khóa rẻ hơn bước kiểm. Lab ở cuối mục giải thích độ dài đó.
- **P-384 tốn hơn P-521.** OpenSSL 3.0.2 không có bản cài riêng cho P-384 trên x86-64, nên dùng phương thức Montgomery tổng quát, như dòng `EC_METHOD` của output cho thấy ([ec_curve.c dòng 2838-2843](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_curve.c#L2838-L2843)). P-521 có bản cài `nistp521` ([dòng 2846-2853](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_curve.c#L2846-L2853)), còn P-256 có `nistz256` viết bằng assembly ([dòng 2859-2861](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_curve.c#L2859-L2861)).
- **Phần đắt là phép tính với khóa riêng RSA, không phải ECDHE.** Giải mã RSA-2048 tốn 2075595 chu kỳ, gấp 7.77 lần cả phần ECDHE X25519 của một bên. Tính cho server mỗi handshake, RSA key transport tốn một lần giải mã RSA. ECDHE_RSA tốn một chữ ký RSA-PSS cộng X25519, tức 2367700 chu kỳ, gấp 1.14 lần RSA key transport. ECDHE_ECDSA tốn 356539 chu kỳ, bằng 0.17 lần. Vậy với chứng chỉ RSA, forward secrecy làm server tốn thêm 14%, còn đổi sang chứng chỉ ECDSA thì rẻ hơn cả RSA key transport. [handshake.md](../../../network/application/tls/handshake/handshake.md) mục 6 đo các phép này trong một handshake đầy đủ.
- **So bằng chu kỳ, không bằng µs.** Đồng hồ suy ra từ chuỗi `xor` dao động từ 4.02 tới 4.61 GHz giữa các lần đo.

Về kích thước, `key_share` của ffdhe2048 dài 256 byte, gấp 8 lần X25519, và ClientHello lớn lên đúng bằng phần chênh (mục 4.3). Client đoán sai nhóm thì mất thêm một lượt đi về vì HelloRetryRequest ([handshake.md](../../../network/application/tls/handshake/handshake.md) mục 4).

Ba nhóm dòng khác của output cần lab riêng: encode của ba nhóm đường cong NIST, bước kiểm của X25519, và độ dài khóa riêng ffdhe. Chương trình dưới đây kiểm từng nhóm, với cùng cách đo và cùng CPU như chương trình trên. Với P-256, P-384 và P-521, nó đo encode trên khóa vừa sinh và trên cùng khóa công khai vừa decode, rồi đo riêng bước đổi điểm sang tọa độ affine với $Z = 1$ và $Z \ne 1$. Nó còn đọc tọa độ $Z$ của điểm sau keygen. Với X25519, nó đo bước kiểm cùng context, rồi đo riêng việc tạo và hủy context. Với ffdhe, nó sinh 1000 khóa mỗi nhóm và đếm độ dài bit của khóa riêng:

<details>
<summary>Code</summary>

```cpp
// Three lines of the cost table, each checked by a measurement:
//  1. EC encode (EVP_PKEY_get1_encoded_public_key): a key fresh from keygen
//     vs the same public key decoded from its own encoding, whose point is
//     affine (Z = 1). Z = 1 is read from the point that EC_KEY_generate_key
//     makes (the call the provider's keygen makes) and from a decoded point.
//     "to affine" times EC_POINT_get_affine_coordinates (x = X/Z^2,
//     y = Y/Z^3) alone, on a decoded point (Z = 1) and on twice the public
//     point (EC_POINT_dbl, a Jacobian point with Z != 1).
//  2. X25519 peer check: EVP_PKEY_public_check with its own context, as
//     EVP_PKEY_derive_set_peer runs it, vs creating and freeing the context.
//  3. ffdhe2048 and ffdhe3072: bit length of 1000 private keys (no timing).
// Clock and statistics as in cost.cpp: a chain of dependent xor instructions
// (about one cycle each) timed around every 50 ms slice; each line is 5 runs
// of 10 slices, median and min-max of cycles per operation, and microseconds
// per operation (median run). Keys come from OpenSSL's RNG: test keys only.
//   g++ -std=c++17 -O2 -Wall -Wextra costcheck.cpp -o costcheck -lcrypto
//   taskset -c 2 ./costcheck
#define OPENSSL_SUPPRESS_DEPRECATED  // EC_POINT_get_Jprojective_coordinates_GFp is deprecated in 3.0
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <sched.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using clk = std::chrono::steady_clock;
static double since(clk::time_point t0) { return std::chrono::duration<double>(clk::now() - t0).count(); }

// Cycles per second, from 8 million xor instructions in one dependency chain.
static double hz() {
    const long iters = 1000000;
    long c = iters, x = 1, y = 3;
    const auto t0 = clk::now();
    asm volatile("1:\n\t.rept 8\n\txor %2, %1\n\t.endr\n\tdec %0\n\tjnz 1b" : "+r"(c), "+r"(x) : "r"(y));
    return 8.0 * iters / since(t0);
}

// The other CPUs (hardware threads) of the core that runs this program.
static std::vector<int> siblings() {
    const int self = sched_getcpu();
    std::ifstream f("/sys/devices/system/cpu/cpu" + std::to_string(self) + "/topology/thread_siblings_list");
    std::string list;
    std::getline(f, list);
    std::vector<int> out;
    std::stringstream ss(list);
    for (std::string part; std::getline(ss, part, ',');) {
        const std::size_t dash = part.find('-');
        const int lo = std::stoi(part.substr(0, dash));
        const int hi = dash == std::string::npos ? lo : std::stoi(part.substr(dash + 1));
        for (int c = lo; c <= hi; ++c)
            if (c != self) out.push_back(c);
    }
    return out;
}

// Busy and total time of one CPU so far, in clock ticks, from /proc/stat.
static std::pair<long, long> ticks(int cpu) {
    std::ifstream f("/proc/stat");
    const std::string tag = "cpu" + std::to_string(cpu);
    for (std::string line; std::getline(f, line);) {
        std::istringstream in(line);
        std::string name;
        in >> name;
        if (name != tag) continue;
        long v[8] = {}, total = 0;
        for (long& x : v) {
            in >> x;
            total += x;
        }
        return {total - v[3] - v[4], total};  // fields 4 and 5 are idle and iowait
    }
    return {0, 0};
}

static double clock_lo = 1e30, clock_hi = 0;

// One output line: cycles per operation, median (min, max) of 5 runs, and
// microseconds per operation of the median run.
template <class Op>
static void measure(const char* group, const char* step, Op op) {
    std::vector<double> per_op, us;
    for (int run = 0; run < 5; ++run) {
        double cycles = 0, ops = 0, secs = 0;
        for (int slice = 0; slice < 10; ++slice) {
            const double f0 = hz();
            const auto t0 = clk::now();
            double s = 0;
            do {
                op();
                ops += 1;
                s = since(t0);
            } while (s < 0.05);
            cycles += s * (f0 + hz()) / 2;
            secs += s;
        }
        per_op.push_back(cycles / ops);
        us.push_back(1e6 * secs / ops);
        clock_lo = std::min(clock_lo, cycles / secs);
        clock_hi = std::max(clock_hi, cycles / secs);
    }
    std::sort(per_op.begin(), per_op.end());
    std::sort(us.begin(), us.end());
    std::printf("%-6s %-14s median %6.0f cycles (min %6.0f, max %6.0f) %5.1f us\n", group, step, per_op[2],
                per_op[0], per_op[4], us[2]);
}

static void need(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "failed: %s\n", what);
        std::exit(1);
    }
}

// As cost.cpp: a fresh key for the group from a new context.
static EVP_PKEY* keygen(const char* algorithm, const char* group) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, algorithm, nullptr);
    EVP_PKEY* key = nullptr;
    need(ctx && EVP_PKEY_keygen_init(ctx) > 0 && EVP_PKEY_CTX_set_group_name(ctx, group) > 0 &&
             EVP_PKEY_keygen(ctx, &key) > 0,
         "keygen");
    EVP_PKEY_CTX_free(ctx);
    return key;
}

// As cost.cpp: the key_share bytes of a key.
static std::vector<unsigned char> encode(EVP_PKEY* key) {
    unsigned char* p = nullptr;
    const std::size_t n = EVP_PKEY_get1_encoded_public_key(key, &p);
    need(n > 0, "encode");
    std::vector<unsigned char> out(p, p + n);
    OPENSSL_free(p);
    return out;
}

// As cost.cpp: a peer key from key_share bytes, parameters copied from own.
static EVP_PKEY* decode(EVP_PKEY* own, const std::vector<unsigned char>& share) {
    EVP_PKEY* peer = EVP_PKEY_new();
    need(peer && EVP_PKEY_copy_parameters(peer, own) > 0 &&
             EVP_PKEY_set1_encoded_public_key(peer, share.data(), share.size()) > 0,
         "decode");
    return peer;
}

// Whether the point's Jacobian Z coordinate is 1, i.e. the point is affine.
static bool z_is_one(const EC_GROUP* g, const EC_POINT* pt) {
    BIGNUM *x = BN_new(), *y = BN_new(), *z = BN_new();
    need(EC_POINT_get_Jprojective_coordinates_GFp(g, pt, x, y, z, nullptr) > 0, "Jprojective");
    const bool one = BN_is_one(z);
    BN_free(x);
    BN_free(y);
    BN_free(z);
    return one;
}

static int bn_bits(EVP_PKEY* key, const char* param) {
    BIGNUM* bn = nullptr;
    need(EVP_PKEY_get_bn_param(key, param, &bn) > 0, "bn param");
    const int bits = BN_num_bits(bn);
    BN_clear_free(bn);
    return bits;
}

int main() {
    const std::vector<int> sib = siblings();
    std::vector<std::pair<long, long>> before;
    for (int c : sib) before.push_back(ticks(c));
    std::printf("%s; 5 runs x 10 slices of 50 ms per line\n", OpenSSL_version(OPENSSL_VERSION));

    struct curve {
        const char* name;
        const char* realname;
        int nid;
    };
    const curve curves[] = {{"P-256", "prime256v1", NID_X9_62_prime256v1},
                            {"P-384", "secp384r1", NID_secp384r1},
                            {"P-521", "secp521r1", NID_secp521r1}};

    // 1a. Z = 1 after keygen and after decode, one key per curve.
    std::string fresh = "point Z = 1 after keygen:", decoded = "; after decode:";
    for (const curve& c : curves) {
        EC_KEY* k = EC_KEY_new_by_curve_name(c.nid);
        need(k && EC_KEY_generate_key(k) > 0, "EC_KEY_generate_key");
        const EC_GROUP* g = EC_KEY_get0_group(k);
        unsigned char* buf = nullptr;
        const std::size_t n = EC_KEY_key2buf(k, POINT_CONVERSION_UNCOMPRESSED, &buf, nullptr);
        EC_POINT* pt = EC_POINT_new(g);
        need(n > 0 && pt && EC_POINT_oct2point(g, pt, buf, n, nullptr) > 0, "oct2point");
        fresh += std::string(" ") + c.name + (z_is_one(g, EC_KEY_get0_public_key(k)) ? " yes," : " no,");
        decoded += std::string(" ") + c.name + (z_is_one(g, pt) ? " yes," : " no,");
        OPENSSL_free(buf);
        EC_POINT_free(pt);
        EC_KEY_free(k);
    }
    fresh.pop_back();
    decoded.pop_back();
    std::printf("%s%s\n", fresh.c_str(), decoded.c_str());

    // 1b. Encode cost: fresh key vs decoded key; affine conversion alone.
    BN_CTX* bnctx = BN_CTX_new();
    BIGNUM *x = BN_new(), *y = BN_new();
    for (const curve& c : curves) {
        EVP_PKEY* own = keygen("EC", c.realname);
        EVP_PKEY* same = decode(own, encode(own));
        need(encode(same) == encode(own), "decoded key encodes the same");
        EC_KEY* k = EC_KEY_new_by_curve_name(c.nid);
        need(k && EC_KEY_generate_key(k) > 0, "EC_KEY_generate_key");
        const EC_GROUP* g = EC_KEY_get0_group(k);
        const std::vector<unsigned char> bytes = encode(own);
        EC_POINT* aff = EC_POINT_new(g);
        EC_POINT* jac = EC_POINT_new(g);
        need(aff && jac && EC_POINT_oct2point(g, aff, bytes.data(), bytes.size(), bnctx) > 0 &&
                 z_is_one(g, aff) && EC_POINT_dbl(g, jac, EC_KEY_get0_public_key(k), bnctx) > 0 &&
                 !z_is_one(g, jac),
             "affine and Jacobian points");
        const auto to_affine = [&](const EC_POINT* pt) {
            need(EC_POINT_get_affine_coordinates(g, pt, x, y, bnctx) > 0, "affine");
        };
        measure(c.name, "encode fresh", [&] { encode(own); });
        measure("", "encode decoded", [&] { encode(same); });
        measure("", "to affine Z=1", [&] { to_affine(aff); });
        measure("", "to affine Z!=1", [&] { to_affine(jac); });
        EC_POINT_free(aff);
        EC_POINT_free(jac);
        EC_KEY_free(k);
        EVP_PKEY_free(same);
        EVP_PKEY_free(own);
    }
    BN_free(x);
    BN_free(y);
    BN_CTX_free(bnctx);

    // 2. X25519: what EVP_PKEY_derive_set_peer runs (crypto/evp/exchange.c) vs the context alone.
    EVP_PKEY* own = keygen("X25519", "X25519");
    EVP_PKEY* peer_key = keygen("X25519", "X25519");
    EVP_PKEY* peer = decode(own, encode(peer_key));
    measure("X25519", "check + ctx", [&] {
        EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_pkey(nullptr, peer, nullptr);
        need(ctx && EVP_PKEY_public_check(ctx) > 0, "public check");
        EVP_PKEY_CTX_free(ctx);
    });
    measure("", "ctx only", [&] {
        EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_pkey(nullptr, peer, nullptr);
        need(ctx != nullptr, "ctx");
        EVP_PKEY_CTX_free(ctx);
    });
    EVP_PKEY_free(peer);
    EVP_PKEY_free(peer_key);
    EVP_PKEY_free(own);

    // 3. DH private key bit lengths over 1000 keys per group.
    for (const char* group : {"ffdhe2048", "ffdhe3072"}) {
        std::map<int, int> count;
        int qbits = 0;
        for (int i = 0; i < 1000; ++i) {
            EVP_PKEY* k = keygen("DH", group);
            ++count[bn_bits(k, OSSL_PKEY_PARAM_PRIV_KEY)];
            qbits = bn_bits(k, OSSL_PKEY_PARAM_FFC_Q);
            EVP_PKEY_free(k);
        }
        const int top = count.rbegin()->first;
        const int less = 1000 - count[top] - count[top - 1] - count[top - 2];
        std::printf("%s 1000 private keys: max %d bits; %d: %d, %d: %d, %d: %d, less: %d (q %d bits)\n",
                    group, top, top, count[top], top - 1, count[top - 1], top - 2, count[top - 2], less,
                    qbits);
    }

    std::printf("clock from the xor chain: %.2f to %.2f GHz\n", clock_lo / 1e9, clock_hi / 1e9);
    for (std::size_t i = 0; i < sib.size(); ++i) {
        const auto after = ticks(sib[i]);
        std::printf("sibling cpu%d busy %.1f%% meanwhile\n", sib[i],
                    100.0 * (after.first - before[i].first) / std::max(1L, after.second - before[i].second));
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra costcheck.cpp -o costcheck -lcrypto
taskset -c 2 ./costcheck
# -> OpenSSL 3.0.2 15 Mar 2022; 5 runs x 10 slices of 50 ms per line
# -> point Z = 1 after keygen: P-256 no, P-384 yes, P-521 no; after decode: P-256 yes, P-384 yes, P-521 yes
# -> P-256  encode fresh   median  17216 cycles (min  17029, max  17357)   3.8 us
# ->        encode decoded median  17178 cycles (min  17068, max  17394)   3.8 us
# ->        to affine Z=1  median  14411 cycles (min  14234, max  14452)   3.1 us
# ->        to affine Z!=1 median  14236 cycles (min  14128, max  14395)   3.2 us
# -> P-384  encode fresh   median   4281 cycles (min   4265, max   4316)   1.0 us
# ->        encode decoded median   4192 cycles (min   4161, max   4225)   1.0 us
# ->        to affine Z=1  median    887 cycles (min    875, max    893)   0.2 us
# ->        to affine Z!=1 median  96051 cycles (min  95925, max  97389)  23.9 us
# -> P-521  encode fresh   median  56044 cycles (min  55700, max  56323)  13.5 us
# ->        encode decoded median  55813 cycles (min  55450, max  56064)  13.5 us
# ->        to affine Z=1  median  49740 cycles (min  49451, max  50639)  12.4 us
# ->        to affine Z!=1 median  50238 cycles (min  49402, max  50377)  12.5 us
# -> X25519 check + ctx    median   3330 cycles (min   3318, max   3369)   0.9 us
# ->        ctx only       median   3296 cycles (min   3258, max   3309)   0.8 us
# -> ffdhe2048 1000 private keys: max 225 bits; 225: 489, 224: 253, 223: 143, less: 115 (q 2047 bits)
# -> ffdhe3072 1000 private keys: max 275 bits; 275: 488, 274: 251, 273: 138, less: 123 (q 3071 bits)
# -> clock from the xor chain: 3.71 to 4.61 GHz
# -> sibling cpu1 busy 0.8% meanwhile
```

</details>

- **Encode của P-256 và P-521 tốn một phép nghịch đảo trên trường.** Encode cần tọa độ affine của điểm ([ecp_oct.c dòng 214](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_oct.c#L214)). Bản cài nistz256 của P-256 và nistp521 của P-521 nghịch đảo $Z$ mỗi lần đổi sang affine, kể cả khi $Z = 1$ ([ecp_nistz256.c dòng 1198](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_nistz256.c#L1198), [ecp_nistp521.c dòng 1856](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_nistp521.c#L1856)). Vì vậy encode khóa vừa decode, vốn có $Z = 1$, tốn bằng encode khóa vừa sinh, và bước đổi sang affine chiếm 14411 trong 17216 chu kỳ với P-256, 49740 trong 56044 chu kỳ với P-521. Phần còn lại là việc chép tọa độ ra byte.
- **Encode của P-384 rẻ vì khóa vừa sinh đã ở tọa độ affine.** Phương thức tổng quát của P-384 sinh khóa bằng Montgomery ladder ([ec_mult.c dòng 444-453](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_mult.c#L444-L453)). Bước cuối của ladder nghịch đảo một lần rồi đặt $Z = 1$ ([ecp_smpl.c dòng 1702](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_smpl.c#L1702), [dòng 1709-1717](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_smpl.c#L1709-L1717)), như dòng đầu của output cho thấy. Khi $Z = 1$, phương thức này bỏ qua phép nghịch đảo ([dòng 540](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_smpl.c#L540)), nên đổi sang affine chỉ tốn 887 chu kỳ. Với $Z \ne 1$ nó tốn 96051 chu kỳ, và phép nghịch đảo đó đã nằm trong 2245117 chu kỳ sinh khóa P-384.
- **Bước kiểm của X25519 gần như chỉ là chi phí context.** Hàm kiểm của provider chỉ xem khóa có đúng độ dài và có phần công khai không, không kiểm giá trị điểm ([ecx_kmgmt.c dòng 748-766](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/keymgmt/ecx_kmgmt.c#L748-L766)). Cả bước kiểm tốn 3330 chu kỳ, còn riêng việc tạo và hủy context đã tốn 3296.
- **Khóa riêng ffdhe có trần 225 và 275 bit.** Trong 1000 khóa, khóa dài nhất có đúng 225 và 275 bit. Khoảng một nửa số khóa dài đúng bằng trần, một phần tư ngắn hơn một bit, và cứ thế, đúng như một số ngẫu nhiên đều dưới $2^{225}$ hay $2^{275}$. 225 và 275 bit là độ dài tối thiểu mà RFC 7919 khuyên cho số mũ ngắn của ffdhe2048 và ffdhe3072 ([RFC 7919 phụ lục A.1](https://www.rfc-editor.org/rfc/rfc7919#appendix-A.1), [A.2](https://www.rfc-editor.org/rfc/rfc7919#appendix-A.2)). OpenSSL dùng các độ dài đó từ bản 3.0.6 ([CHANGES.md của 3.0.13](https://github.com/openssl/openssl/blob/openssl-3.0.13/CHANGES.md#L566-L570), [ffc_dh.c của 3.0.13 dòng 66-67](https://github.com/openssl/openssl/blob/openssl-3.0.13/crypto/ffc/ffc_dh.c#L66-L67)). Bản gốc 3.0.2 thì sinh khóa riêng dài tới số bit của $q$ ([ffc_dh.c dòng 58-59](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ffc/ffc_dh.c#L58-L59), [ffc_key_generate.c dòng 29-30](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ffc/ffc_key_generate.c#L29-L30)). Gói 3.0.2 của Ubuntu dùng trong lab cư xử như bản 3.0.6 trở đi, nên số đo ffdhe ở đây không áp dụng cho bản gốc 3.0.2.

## 8. Trao đổi khóa lai hậu lượng tử

Forward secrecy giả định bài toán logarit rời rạc khó mãi. Thuật toán Shor trên một máy tính lượng tử đủ lớn giải được bài toán đó. RFC 7748 ghi rằng máy như vậy, nếu được chế tạo, sẽ phá cả curve25519 lẫn curve448 ([RFC 7748 mục 7](https://www.rfc-editor.org/rfc/rfc7748#section-7), [ecdh.md](../ecdh/ecdh.md) mục 10). Bản ghi của một phiên ECDHE chứa cả $Q_S$ lẫn $Q_C$. Kẻ ghi lại hôm nay chỉ cần chờ máy đó để tính $k_S$ từ $Q_S$, rồi ra pre-master secret, mà không cần khóa nào của server. RFC 9954 gọi mối đe dọa này là giải mã hồi tố (retroactive decryption), còn gọi là "harvest-now-decrypt-later" ([RFC 9954 mục 1.2](https://www.rfc-editor.org/rfc/rfc9954#section-1.2)).

TLS 1.3 chống lại nó bằng trao đổi khóa lai (hybrid key exchange): ghép ECDHE với một cơ chế đóng gói khóa (key encapsulation mechanism, KEM) hậu lượng tử. Với KEM, client chạy thuật toán sinh khóa (KeyGen) của KEM để có một cặp khóa: khóa đóng gói (encapsulation key) gửi trong `key_share`, và khóa giải đóng gói (decapsulation key) giữ lại ([RFC 9954 mục 3.2](https://www.rfc-editor.org/rfc/rfc9954#section-3.2)). Server không sinh cặp khóa KEM. Nó dùng khóa đóng gói để sinh một bí mật ngẫu nhiên kèm bản mã, rồi gửi bản mã trong `key_share` của mình ([RFC 10024 mục 4.2](https://www.rfc-editor.org/rfc/rfc10024#section-4.2)). Client giải bản mã bằng khóa giải đóng gói để ra cùng bí mật. RFC 9954 khuyên không dùng lại khóa công khai KEM, vì dùng lại thì forward secrecy bị giới hạn, như với khóa ECDHE ở mục 6.2 ([RFC 9954 mục 2](https://www.rfc-editor.org/rfc/rfc9954#section-2)). Cơ chế bên trong của ML-KEM là chủ đề riêng, sẽ được viết ở `security/kem/ml-kem/`.

RFC 9954 ghép các thành phần theo hai quy tắc ([RFC 9954 mục 3.2](https://www.rfc-editor.org/rfc/rfc9954#section-3.2), [RFC 9954 mục 3.3](https://www.rfc-editor.org/rfc/rfc9954#section-3.3)):

- `key_exchange` của một nhóm lai là các `key_exchange` thành phần ghép liền nhau.
- Bí mật chung là các bí mật thành phần ghép liền nhau. Chuỗi đó thay $Z$ ở HKDF-Extract của Handshake Secret (mục 4.2).

RFC 9954 mục 6 ghi rằng bí mật chung nên đạt tính chất lai: an toàn khi ít nhất một thành phần chưa bị phá. Cách ghép nối ở trên giữ được tính chất đó với giả định hàm băm của HKDF là dual-PRF ([RFC 9954 mục 6](https://www.rfc-editor.org/rfc/rfc9954#section-6)). Cả hai thành phần đều tạm, nên forward secrecy theo nghĩa ở mục 2 vẫn còn. OpenSSL 3.0.2 đã có nhánh xử lý KEM trong `key_share` ở phía server ([extensions_srvr.c dòng 1664-1675](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1664-L1675)), nhưng chưa có KEM hậu lượng tử nào.

RFC 10024 định nghĩa ba nhóm lai với ML-KEM của FIPS 203 ([RFC 10024 mục 4.1-4.3](https://www.rfc-editor.org/rfc/rfc10024#section-4)). Mã nhóm và cột khuyên dùng lấy từ registry của IANA ([TLS Supported Groups](https://www.iana.org/assignments/tls-parameters/tls-parameters.xhtml#tls-parameters-8)):

<div align="center">

| Nhóm | Mã | Share của client (byte) | Share của server (byte) | Bí mật (byte) | IANA khuyên dùng |
|:---|:---|---:|---:|---:|:---:|
| X25519MLKEM768 | `0x11EC` | 1216 = 1184 + 32 | 1120 = 1088 + 32 | 64 = 32 + 32 | Y |
| SecP256r1MLKEM768 | `0x11EB` | 1249 = 65 + 1184 | 1153 = 65 + 1088 | 64 = 32 + 32 | N |
| SecP384r1MLKEM1024 | `0x11ED` | 1665 = 97 + 1568 | 1665 = 97 + 1568 | 80 = 48 + 32 | N |
| x25519, để so sánh | `0x001D` | 32 | 32 | 32 | Y |

</div>

Hình dưới vẽ hai share và bí mật chung của X25519MLKEM768. Ba hàng đầu dùng cùng một tỷ lệ độ dài, nên phần X25519 chỉ là một khe hẹp ở cuối mỗi share:

<p align="center">
  <img src="images/hybrid_share.svg" alt="Ba thanh theo cùng tỷ lệ. Client 1216 byte: khóa đóng gói ML-KEM-768 1184 byte rồi X25519 32 byte. Server 1120 byte: bản mã ML-KEM-768 1088 byte rồi X25519 32 byte. x25519 riêng: 32 byte ở cả hai chiều. Hàng dưới, không theo tỷ lệ: bí mật chung 64 byte gồm bí mật ML-KEM 32 byte rồi bí mật X25519 32 byte, đi vào HKDF-Extract ra Handshake Secret.">
</p>

Thứ tự ghép khác nhau giữa các nhóm. X25519MLKEM768 đặt phần ML-KEM trước, hai nhóm còn lại đặt phần ECDHE trước. RFC 10024 mục 5 giải thích bằng quy định của NIST. SP 800-56C chấp thuận HKDF trên hai bí mật ghép, với điều kiện bí mật đứng đầu đến từ một cơ chế được FIPS chấp thuận, và FIPS còn đòi bản cài của cơ chế đó được chứng nhận. Bản cài được chứng nhận cho secp256r1 sẽ còn phổ biến hơn trong những năm tới. Vì vậy hai nhóm secp đặt ECDHE trước, và chỉ cần bản cài ECDHE được chứng nhận. X25519MLKEM768 đặt ML-KEM trước, nên bản cài ML-KEM của nó phải được chứng nhận ([RFC 10024 mục 5](https://www.rfc-editor.org/rfc/rfc10024#section-5)). Tên X25519MLKEM768 ghi ngược thứ tự ghép, vì lý do lịch sử ([RFC 10024 mục 4.1](https://www.rfc-editor.org/rfc/rfc10024#section-4.1)).

Bên nhận kiểm ba điều ([RFC 10024 mục 4.2](https://www.rfc-editor.org/rfc/rfc10024#section-4.2)):

- **Server MUST kiểm khóa đóng gói của client** theo FIPS 203 mục 7.2, và gửi alert `illegal_parameter` nếu khóa sai. Bước kiểm có hai phần: khóa dài đúng $384k + 32$ byte, và mọi hệ số 12 bit trong $384k$ byte đầu nhỏ hơn $q = 3329$ ([FIPS 203 mục 7.2](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.203.pdf#page=45)).
- **Client MUST kiểm bản mã có đúng độ dài của nhóm**, sai cũng là `illegal_parameter`. Giải đóng gói lỗi vì lý do khác thì là `internal_error`. Bản mã đúng độ dài nhưng bị sửa thì giải đóng gói không báo lỗi. ML-KEM trả về một bí mật giả ngẫu nhiên $J(z \| c)$ thay cho bí mật thật, gọi là implicit rejection ([FIPS 203, Algorithm 18](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.203.pdf#page=43)).
- **Phần ECDHE** được kiểm như ở nhóm ECDHE thường.

Kích thước của ML-KEM tính được từ FIPS 203. Khóa đóng gói dài $384k + 32$ byte ([FIPS 203, Algorithm 16](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.203.pdf#page=41)). Bản mã dài $32(d_u k + d_v)$ byte ([Algorithm 14](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.203.pdf#page=39)). ML-KEM-768 có $k = 3$, $d_u = 10$ và $d_v = 4$. ML-KEM-1024 có $k = 4$, $d_u = 11$ và $d_v = 5$ ([Bảng 2](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.203.pdf#page=48)). Lệnh cuối dưới đây tính ra các kích thước ML-KEM của bảng trên, khớp Bảng 3 của FIPS 203. Hai lệnh đầu cho thấy OpenSSL 3.0.2 không biết nhóm lai, và danh sách KEM của nó chỉ có RSA:

<details>
<summary>Output</summary>

```bash
openssl s_client -connect 127.0.0.1:47340 -groups X25519MLKEM768 </dev/null 2>&1 | head -1
# -> Call to SSL_CONF_cmd(-groups, X25519MLKEM768) failed
openssl list -kem-algorithms
# ->   { 1.2.840.113549.1.1.1, 2.5.8.1.1, RSA, rsaEncryption } @ default
python3 -c 'p = {"ML-KEM-768": (3, 10, 4), "ML-KEM-1024": (4, 11, 5)}; [print("%s: ek %d ct %d" % (n, 384 * k + 32, 32 * (du * k + dv))) for n, (k, du, dv) in p.items()]; ek, ct = 384 * 3 + 32, 32 * (10 * 3 + 4); print("X25519MLKEM768: client", ek + 32, "server", ct + 32, "secret", 32 + 32, "| client/X25519 %.0fx" % ((ek + 32) / 32))'
# -> ML-KEM-768: ek 1184 ct 1088
# -> ML-KEM-1024: ek 1568 ct 1568
# -> X25519MLKEM768: client 1216 server 1120 secret 64 | client/X25519 38x
```

</details>

OpenSSL 3.5.0 thêm ML-KEM và ba nhóm lai ([CHANGES.md của OpenSSL 3.5.0, dòng 82-87](https://github.com/openssl/openssl/blob/openssl-3.5.0/CHANGES.md#L82-L87)), và mặc định gửi hai key share là X25519MLKEM768 và X25519 ([NEWS.md, dòng 37-42](https://github.com/openssl/openssl/blob/openssl-3.5.0/NEWS.md#L37-L42)). Script dưới đây chạy `s_server` và `s_client` của OpenSSL 3.5.9 trong container `alpine:3.24`, trên loopback của container, và đọc `key_share` từ output `-msg` như script ở mục 4.3. Phần 1 dùng cấu hình mặc định của hai bên. Phần 2 chạy thêm hai kết nối để so khóa của client. Phần 3 cho cả hai bên chỉ nhận X25519MLKEM768, đặt một relay Python ở giữa như ở mục 5.2, và cho relay sửa share để chạy từng bước kiểm ở trên:

<details>
<summary>Code</summary>

```bash
# Shows the X25519MLKEM768 key shares of OpenSSL 3.5 on the wire, then breaks
# them one way at a time between openssl s_client and openssl s_server and shows
# which side refuses and with which alert.
# Run (OpenSSL 3.5 and python3 in an Alpine container, ports 47360-47361 on the
# container's loopback):
#   docker run --rm --cpuset-cpus 3-11 -v "$PWD":/lab -w /lab alpine:3.24 \
#     sh -c 'apk add --no-cache openssl python3 >/dev/null && sh hybrid.sh'
# The certificate and key are throwaway test keys made by this script.
set -u
dir=$(mktemp -d)
pids=""
cleanup() { for p in $pids; do kill "$p" 2>/dev/null; done; rm -rf "$dir"; }
trap cleanup EXIT

openssl version
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 1 \
  -subj /CN=server.test -keyout "$dir/key.pem" -out "$dir/cert.pem" 2>/dev/null

# Relay: 127.0.0.1:47360 -> 127.0.0.1:47361, one connection. It reassembles the
# cleartext handshake of each direction, prints the key shares (modes show,
# size, keys) or rewrites one handshake message (modes ek, ct, cut).
relay() {
python3 - "$1" <<'EOF'
import select, socket, sys
mode = sys.argv[1]
NAMES = {0x11ec: "X25519MLKEM768", 0x11eb: "SecP256r1MLKEM768", 0x11ed: "SecP384r1MLKEM1024",
         0x001d: "x25519", 0x001e: "x448", 0x0017: "secp256r1", 0x0018: "secp384r1",
         0x0019: "secp521r1", 0x0100: "ffdhe2048", 0x0101: "ffdhe3072", 0x0102: "ffdhe4096"}
HYBRID, EK, CT = 0x11ec, 1184, 1088

def u(b, i, n):
    return int.from_bytes(b[i:i + n], "big")

def extensions(msg):
    # (type, offset of the extension header, length) of each extension, and the
    # offset of the extensions block length; msg starts with the 4-byte header
    p = 4 + 2 + 32
    p += 1 + msg[p]                                  # legacy_session_id
    if msg[0] == 1:
        p += 2 + u(msg, p, 2)                        # cipher_suites
        p += 1 + msg[p]                              # legacy_compression_methods
    else:
        p += 2 + 1                                   # cipher_suite, compression
    blk, end, p, out = p, p + 2 + u(msg, p, 2), p + 2, []
    while p < end:
        out.append((u(msg, p, 2), p, u(msg, p + 2, 2)))
        p += 4 + u(msg, p + 2, 2)
    return blk, out

def shares(msg):
    # (group, offset of key_exchange, length) of each KeyShareEntry
    _, exts = extensions(msg)
    (e, el), = [(e, el) for t, e, el in exts if t == 51]
    p, end = e + 4, e + 4 + el
    if msg[0] == 1:
        p += 2
    out = []
    while p < end:
        out.append((u(msg, p, 2), p + 4, u(msg, p + 2, 2)))
        p += 4 + u(msg, p + 2, 2)
    return out

def show_ch(msg):
    _, exts = extensions(msg)
    size = {t: el + 4 for t, _, el in exts}
    print("ClientHello %d bytes (4-byte header included); extensions with their 4-byte header:"
          % len(msg))
    print("  key_share %d, supported_groups %d, signature_algorithms %d, other %d extensions %d"
          % (size[51], size[10], size[13], len(exts) - 3,
             sum(size.values()) - size[51] - size[10] - size[13]))
    if mode != "show":
        return
    (e, el), = [(e, el) for t, e, el in exts if t == 10]
    groups = [u(msg, i, 2) for i in range(e + 6, e + 4 + el, 2)]
    print("supported_groups: " + " ".join(NAMES.get(g, "0x%04x" % g) for g in groups))
    ks = {g: msg[k:k + n] for g, k, n in shares(msg)}
    for g, v in ks.items():
        split = " = %d ML-KEM ek + %d X25519" % (EK, len(v) - EK) if g == HYBRID else ""
        print("key_share 0x%04x %s: %d bytes%s" % (g, NAMES.get(g, "?"), len(v), split))
    print("last 32 bytes of the hybrid share equal the x25519 share: "
          + ("yes" if ks[HYBRID][-32:] == ks[0x001d] else "no"))

def show_sh(msg):
    (g, k, n), = shares(msg)
    print("ServerHello %d bytes: key_share 0x%04x %s, %d bytes = %d ML-KEM ciphertext + %d X25519"
          % (len(msg), g, NAMES.get(g, "?"), n, CT, n - CT))

def rewrite(msg):
    # returns the new message, prints the change
    (g, k, n), = shares(msg)
    if msg[0] == 1 and mode == "ek":
        old = u(msg, k, 2)
        b0, b1 = msg[k], msg[k + 1]
        msg[k], msg[k + 1] = 0xff, (b1 & 0xf0) | 0x0f   # 12-bit coefficient 0 -> 4095
        print("relay: ClientHello key_share 0x%04x, ek bytes 0-1 (message offset %d): %02x %02x -> "
              "%02x %02x" % (g, k, b0, b1, msg[k], msg[k + 1]))
        print("relay: ek coefficient 0 = byte0 + 256 * (byte1 & 15): %d -> %d (q = 3329)"
              % (b0 + 256 * (b1 & 15), msg[k] + 256 * (msg[k + 1] & 15)))
    elif msg[0] == 2 and mode == "ct":
        old = msg[k]
        msg[k] ^= 0x01
        print("relay: ServerHello key_share 0x%04x, ciphertext byte 0 (message offset %d): "
              "0x%02x -> 0x%02x" % (g, k, old, msg[k]))
    elif msg[0] == 2 and mode == "cut":
        blk, exts = extensions(msg)
        (e, el), = [(e, el) for t, e, el in exts if t == 51]
        cut = k + CT - 1
        print("relay: ServerHello, removes ciphertext byte %d (message offset %d, 0x%02x)"
              % (CT - 1, cut, msg[cut]))
        fields = [("key_exchange", k - 2, 2), ("extension", e + 2, 2),
                  ("extensions", blk, 2), ("handshake", 1, 3)]
        changes = []
        for name, off, w in fields:
            v = u(msg, off, w)
            msg[off:off + w] = (v - 1).to_bytes(w, "big")
            changes.append("%s %d->%d" % (name, v, v - 1))
        del msg[cut]
        print("relay: lengths " + ", ".join(changes))
    else:
        return None
    return msg

class Flow:
    def __init__(self, name, src, dst):
        self.name, self.src, self.dst = name, src, dst
        self.buf, self.hs, self.pos, self.held = bytearray(), bytearray(), 0, []
        self.clear, self.open = True, True

    def feed(self, data):
        self.buf += data
        while len(self.buf) >= 5 and len(self.buf) >= 5 + u(self.buf, 3, 2):
            n = 5 + u(self.buf, 3, 2)
            rec = self.buf[:n]
            del self.buf[:n]
            if self.clear and rec[0] == 22:
                self.held.append((rec, len(self.hs)))
                self.hs += rec[5:]
                self.parse()
            else:
                if rec[0] in (20, 23):   # ChangeCipherSpec or encrypted: handshake no longer clear
                    self.clear = False
                self.flush()
                self.dst.sendall(rec)

    def parse(self):
        while self.pos + 4 <= len(self.hs):
            m = self.pos
            mlen = u(self.hs, m + 1, 3)
            if m + 4 + mlen > len(self.hs):
                return                   # message continues in a later record: hold
            msg = bytearray(self.hs[m:m + 4 + mlen])
            if msg[0] == 1 and mode in ("show", "size"):
                show_ch(msg)
            elif msg[0] == 1 and mode == "keys":
                (g, k, n), = [s for s in shares(msg) if s[0] == HYBRID]
                print("ML-KEM ek %s...  X25519 part %s..."
                      % (msg[k:k + 8].hex(), msg[k + EK:k + EK + 8].hex()))
            elif msg[0] == 2 and mode == "show":
                show_sh(msg)
            elif msg[0] in (1, 2):
                new = rewrite(msg)
                if new is not None:
                    i = [j for j, (r, s) in enumerate(self.held) if s == m]
                    rec, start = self.held[i[0]]
                    assert len(rec) - 5 == 4 + mlen, "message is not alone in its record"
                    if len(new) != len(msg) or mode == "cut":
                        print("relay: record length %d->%d" % (len(rec) - 5, len(new)))
                    self.held[i[0]] = (bytearray(rec[:3]) + len(new).to_bytes(2, "big") + new,
                                       start)
            self.pos = m + 4 + mlen
        self.flush()

    def flush(self):
        for rec, _ in self.held:
            self.dst.sendall(rec)
        self.held = []

ls = socket.socket()
ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
ls.bind(("127.0.0.1", 47360))
ls.listen(1)
print("ready", file=sys.stderr, flush=True)
c, _ = ls.accept()
s = socket.create_connection(("127.0.0.1", 47361))
flows = {c: Flow("c2s", c, s), s: Flow("s2c", s, c)}
while any(f.open for f in flows.values()):
    for sock in select.select([x for x, f in flows.items() if f.open], [], [])[0]:
        f = flows[sock]
        try:
            data = sock.recv(65536)
        except ConnectionResetError:
            data = b""
        if data:
            f.feed(data)
        else:
            f.open = False
            f.flush()
            try:
                f.dst.shutdown(socket.SHUT_WR)
            except OSError:
                pass
EOF
}

# Wait (at most 5 s) until file $2 contains $1.
wait_for() {
  for _ in $(seq 100); do grep -q "$1" "$2" 2>/dev/null && return; sleep 0.05; done
  echo "timeout waiting for $1"; exit 1
}

# One connection: fresh s_server (one connection), relay, s_client through it.
# $1 = relay mode, $2 = s_server options, $3 = s_client options ("" = defaults)
run() {
  (cd "$dir" && exec openssl s_server -accept 127.0.0.1:47361 -naccept 1 -cert cert.pem \
     -key key.pem $2 -rev -msg </dev/null >srv.out 2>srv.err) &
  spid=$!; pids="$pids $spid"
  wait_for ACCEPT "$dir/srv.out"
  relay "$1" >"$dir/relay.out" 2>"$dir/relay.err" &
  rpid=$!; pids="$pids $rpid"
  wait_for ready "$dir/relay.err"
  (cd "$dir" && exec openssl s_client -connect 127.0.0.1:47360 -CAfile cert.pem $3 -brief -msg \
     </dev/null >cli.out 2>cli.err)
  wait "$rpid"
  for _ in $(seq 40); do kill -0 "$spid" 2>/dev/null || break; sleep 0.05; done
  kill "$spid" 2>/dev/null; wait "$spid" 2>/dev/null
  cat "$dir/relay.out"; grep -v '^ready$' "$dir/relay.err"
}

# Fatal alerts each side sent (from -msg), each side's error lines reduced to
# reason, file:line and extra data, and the result of the handshake.
outcome() {
  grep -h '>>> .*Alert.*fatal' "$dir/cli.out" | sed 's/^>>> .*fatal /client sent: fatal /'
  grep -h '>>> .*Alert.*fatal' "$dir/srv.out" | sed 's/^>>> .*fatal /server sent: fatal /'
  for side in cli srv; do
    who=client; [ "$side" = srv ] && who=server
    grep ':error:' "$dir/$side.err" | awk -F: -v who="$who" '{
      x = $9; for (i = 10; i <= NF; i++) x = x ":" $i; sub(/:$/, "", x)
      s = who ": " $6 " (" $7 ":" $8 ")"
      if (x == "") print s; else if (length(s ", " x) <= 100) print s ", " x
      else { print s; print "  " x } }'
  done
  if grep -q '^CONNECTION ESTABLISHED' "$dir/cli.err"; then
    echo "client: handshake done, $(sed -n 's/^Protocol version: //p' "$dir/cli.err")," \
         "$(sed -n 's/^Ciphersuite: //p' "$dir/cli.err"), group" \
         "$(sed -n 's/^Negotiated TLS1.3 group: //p' "$dir/cli.err")"
  fi
}

echo "== 1. default s_client -> default s_server"
run show "" ""
outcome
echo "-- same client with -groups X25519, for comparison"
run size "" "-groups X25519"

echo "== 2. two more default connections: the client's hybrid share"
k1=$(run keys "" ""); echo "conn 1: $k1"
k2=$(run keys "" ""); echo "conn 2: $k2"
set -- $k1 $k2
[ "$3" != "$9" ] && d1=yes || d1=no
[ "$6" != "${12}" ] && d2=yes || d2=no
echo "differ: ML-KEM ek $d1, X25519 part $d2"

G="-groups X25519MLKEM768"
echo "== 3a. both sides $G, relay changes nothing"
run none "$G" "$G"; outcome
echo "== 3b. encapsulation key coefficient 0 set to 4095 (>= q)"
run ek "$G" "$G"; outcome
echo "== 3c. one bit of the ML-KEM ciphertext flipped"
run ct "$G" "$G"; outcome
echo "== 3d. last ciphertext byte removed, all lengths fixed"
run cut "$G" "$G"; outcome
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --cpuset-cpus 3-11 -v "$PWD":/lab -w /lab alpine:3.24 sh -c 'apk add --no-cache openssl python3 >/dev/null && sh hybrid.sh'
# -> OpenSSL 3.5.9 29 Sep 2026 (Library: OpenSSL 3.5.9 29 Sep 2026)
# -> == 1. default s_client -> default s_server
# -> ClientHello 1519 bytes (4-byte header included); extensions with their 4-byte header:
# ->   key_share 1262, supported_groups 22, signature_algorithms 58, other 7 extensions 40
# -> supported_groups: X25519MLKEM768 x25519 secp256r1 x448 secp384r1 secp521r1 ffdhe2048 ffdhe3072
# -> key_share 0x11ec X25519MLKEM768: 1216 bytes = 1184 ML-KEM ek + 32 X25519
# -> key_share 0x001d x25519: 32 bytes
# -> last 32 bytes of the hybrid share equal the x25519 share: no
# -> ServerHello 1210 bytes: key_share 0x11ec X25519MLKEM768, 1120 bytes = 1088 ML-KEM ciphertext + 32 X25519
# -> client: handshake done, TLSv1.3, TLS_AES_256_GCM_SHA384, group X25519MLKEM768
# -> -- same client with -groups X25519, for comparison
# -> ClientHello 285 bytes (4-byte header included); extensions with their 4-byte header:
# ->   key_share 42, supported_groups 8, signature_algorithms 58, other 7 extensions 40
# -> == 2. two more default connections: the client's hybrid share
# -> conn 1: ML-KEM ek 85d374b9b1325696...  X25519 part 9c88d07887d23219...
# -> conn 2: ML-KEM ek ccb0653f12b82e28...  X25519 part 49b5987a0421d953...
# -> differ: ML-KEM ek yes, X25519 part yes
# -> == 3a. both sides -groups X25519MLKEM768, relay changes nothing
# -> client: handshake done, TLSv1.3, TLS_AES_256_GCM_SHA384, group X25519MLKEM768
# -> == 3b. encapsulation key coefficient 0 set to 4095 (>= q)
# -> relay: ClientHello key_share 0x11ec, ek bytes 0-1 (message offset 245): 71 20 -> ff 2f
# -> relay: ek coefficient 0 = byte0 + 256 * (byte1 & 15): 113 -> 4095 (q = 3329)
# -> server sent: fatal illegal_parameter
# -> client: ssl/tls alert illegal parameter (ssl/record/rec_layer_s3.c:918), SSL alert number 47
# -> server: invalid key (crypto/ml_kem/ml_kem.c:1632), ML-KEM-768 invalid public 't' vector
# -> server: bad ecpoint (ssl/statem/extensions_srvr.c:637)
# -> == 3c. one bit of the ML-KEM ciphertext flipped
# -> relay: ServerHello key_share 0x11ec, ciphertext byte 0 (message offset 90): 0xc7 -> 0xc6
# -> client sent: fatal bad_record_mac
# -> client: decryption failed or bad record mac (ssl/record/methods/tls_common.c:873)
# -> client: record layer failure (ssl/record/rec_layer_s3.c:698)
# -> server: ssl/tls alert bad record mac (ssl/record/rec_layer_s3.c:918), SSL alert number 20
# -> == 3d. last ciphertext byte removed, all lengths fixed
# -> relay: ServerHello, removes ciphertext byte 1087 (message offset 1177, 0xdb)
# -> relay: lengths key_exchange 1120->1119, extension 1124->1123, extensions 1134->1133, handshake 1206->1205
# -> relay: record length 1210->1209
# -> client sent: fatal internal_error
# -> client: wrong ciphertext size (providers/implementations/kem/mlx_kem.c:305)
# ->   wrong decapsulation input ciphertext size: 1119
# -> client: internal error (ssl/s3_lib.c:5491)
# -> server: tlsv1 alert internal error (ssl/record/rec_layer_s3.c:918), SSL alert number 80
```

</details>

- **Share lai trên dây đúng như RFC 10024.** `key_share` của ClientHello mặc định có hai entry: `0x11ec` dài 1216 = 1184 + 32 byte, khóa đóng gói ML-KEM-768 trước rồi tới khóa X25519, và `0x001d` dài 32 byte. Server chọn X25519MLKEM768, nhóm đứng đầu danh sách mặc định ([t1_lib.c của 3.5.9, dòng 204-205](https://github.com/openssl/openssl/blob/openssl-3.5.9/ssl/t1_lib.c#L204-L205)). Share của server dài 1120 = 1088 + 32 byte: bản mã ML-KEM-768 rồi khóa X25519.
- **OpenSSL 3.5.9 không dùng chung khóa X25519 giữa hai entry.** RFC 9954 cho phép điều đó. Nó nới yêu cầu "sinh độc lập" của RFC 8446 mục 4.2.8 cho đúng trường hợp này: cùng một thuật toán được dùng lại `key_exchange` giữa các entry trong cùng một ClientHello ([RFC 9954 mục 3.2](https://www.rfc-editor.org/rfc/rfc9954#section-3.2)). OpenSSL 3.5.9 không dùng quyền đó. Nó sinh một cặp khóa riêng cho mỗi nhóm có key share ([extensions_clnt.c của 3.5.9, dòng 640-662](https://github.com/openssl/openssl/blob/openssl-3.5.9/ssl/statem/extensions_clnt.c#L640-L662)), nên 32 byte cuối của share lai khác share x25519. Hai kết nối của phần 2 cũng có khóa đóng gói và khóa X25519 khác nhau: cả hai thành phần đều tạm.
- **ClientHello lớn lên bằng entry thêm vào.** ClientHello mặc định dài 1519 byte, so với 285 byte khi cùng client chỉ gửi x25519. Phần chênh $1519 - 285 = 1234 = 1220 + 14$ byte là entry lai, $4 + 1216$ byte trong `key_share`, cộng 7 mã nhóm thêm trong `supported_groups`. Share của client gấp 38 lần share X25519.
- **Ca 3b: hệ số vượt $q$ bị server chặn.** Relay đặt hệ số đầu của khóa đóng gói thành 4095, lớn hơn $q = 3329$, mà không đổi độ dài. Hàm đọc khóa ML-KEM từ chối mọi hệ số từ $q$ trở lên ([ml_kem.c của 3.5.9, dòng 1064-1068](https://github.com/openssl/openssl/blob/openssl-3.5.9/crypto/ml_kem/ml_kem.c#L1064-L1068)), và server gửi `illegal_parameter` ([extensions_srvr.c của 3.5.9, dòng 633-637](https://github.com/openssl/openssl/blob/openssl-3.5.9/ssl/statem/extensions_srvr.c#L633-L637)), đúng RFC 10024.
- **Ca 3c: sửa một bit của bản mã không làm giải đóng gói báo lỗi.** Client nhận bí mật giả của implicit rejection ([ml_kem.c của 3.5.9, dòng 1827-1880](https://github.com/openssl/openssl/blob/openssl-3.5.9/crypto/ml_kem/ml_kem.c#L1827-L1880)), nên khóa handshake của hai bên khác nhau. Lỗi chỉ hiện ở record mã hóa đầu tiên, EncryptedExtensions: client gửi `bad_record_mac`, như ca 3 ở mục 5.2. Byte bị sửa nằm ở offset 90, tính như ở ca 3 đó.
- **Ca 3d: OpenSSL 3.5.9 gửi sai alert khi bản mã ngắn.** Relay bỏ byte cuối của bản mã và sửa mọi trường độ dài, từ `key_exchange` tới header record. RFC 10024 đòi client gửi `illegal_parameter`, nhưng client 3.5.9 gửi `internal_error`. Client đưa thẳng bản mã vào giải đóng gói mà không kiểm độ dài trước ([extensions_clnt.c của 3.5.9, dòng 2027-2034](https://github.com/openssl/openssl/blob/openssl-3.5.9/ssl/statem/extensions_clnt.c#L2027-L2034)). Provider ML-KEM báo sai kích thước bản mã ([mlx_kem.c dòng 304-309](https://github.com/openssl/openssl/blob/openssl-3.5.9/providers/implementations/kem/mlx_kem.c#L304-L309)), và `ssl_decapsulate` biến lỗi đó thành `internal_error` ([s3_lib.c dòng 5490-5491](https://github.com/openssl/openssl/blob/openssl-3.5.9/ssl/s3_lib.c#L5490-L5491)). Kết nối vẫn bị hủy, chỉ có alert là sai.

## 9. Sai lầm thường gặp

1. **Coi suite ECDHE là đủ forward secrecy khi nối lại phiên trong TLS 1.2.** STEK giải mã được mọi phiên có ticket mã hóa bằng nó, và session cache giữ master secret tới hết timeout (mục 6.3). Đổi STEK định kỳ và hủy khóa cũ theo RFC 9325, hoặc tắt ticket. Khi tắt ticket, giữ timeout của session cache ngắn, hay tắt cả cache nếu không cần nối lại phiên.
2. **Bật suite RSA key transport cạnh suite ECDHE.** Khi hai bên không có nhóm chung, server OpenSSL bỏ qua suite ECDHE và chọn suite RSA key transport mà không báo lỗi (mục 4.1).
3. **Dùng lại khóa tạm để đỡ tốn CPU.** Phần tiết kiệm nhỏ: sinh khóa X25519 tốn 138512 chu kỳ, bằng 0.066 lần chữ ký RSA-PSS mà server ECDHE_RSA vẫn làm ở mỗi handshake (mục 7). Đổi lại, cửa sổ lộ khóa dài bằng cả thời gian dùng lại (mục 6.2).
4. **Khóa tạm không được ký, hay chữ ký không phủ dữ liệu mới của client.** Kẻ ở giữa thay được khóa, hay phát lại một khóa cũ đã lộ (mục 5.1).
5. **Cho phép `psk_ke`, hay gửi dữ liệu nhạy cảm bằng 0-RTT.** Cả hai chỉ phụ thuộc PSK và không có forward secrecy (mục 6.4).
6. **Giữ đối tượng SSL lâu sau khi kết nối xong.** OpenSSL 3.0.2 giữ khóa riêng tạm của kết nối TLS 1.3 tới `SSL_free` hay `SSL_clear` (mục 6.1).
7. **Bật key log trên hệ thống thật.** File key log chứa secret của từng kết nối, đủ để giải mã bản ghi, như bước đối chứng ở mục 3 ([key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md) mục 5).
8. **Nghĩ forward secrecy chống được máy tính lượng tử.** Bản ghi chứa cả hai khóa công khai tạm, đủ để máy lượng tử tính lại bí mật về sau (mục 8).

## 10. Tóm tắt nhanh (cheat sheet)

<div align="center">

| | RSA key transport | ECDH tĩnh | ECDHE TLS 1.2 | ECDHE TLS 1.3 |
|:---|:---|:---|:---|:---|
| Khóa của chứng chỉ dùng để | Giải mã pre-master secret | Làm khóa ECDH | Ký ServerKeyExchange | Ký CertificateVerify |
| Khóa tạm của server đi trong | Không có | Không có | ServerKeyExchange | `key_share` của ServerHello |
| Khóa tạm của client đi trong | Không có | ClientKeyExchange | ClientKeyExchange | `key_share` của ClientHello |
| Chữ ký phủ | Không có | Không có | Hai random và tham số ECDHE | Transcript từ ClientHello tới Certificate |
| Forward secrecy | Không | Không | Có, nếu STEK và session cache không lộ | Có, trừ 0-RTT và `psk_ke` |
| Trạng thái | Bỏ ở TLS 1.3 | Bỏ ở RFC 8422 | Dùng được | Duy nhất, ngoài PSK |

</div>

- Forward secrecy cần ba điều: khóa tạm mới cho mỗi kết nối, khóa tạm và khóa phiên bị xóa, và không bí mật dài hạn nào khác mở được khóa phiên.
- $\text{pms}_{\text{ECDHE}} = \text{X25519}(k_S, Q_C) = \text{X25519}(k_C, Q_S)$: bản ghi có $Q_S$ và $Q_C$, không có $k_S$ hay $k_C$.
- `key_share` dài 32 byte với X25519, 65 với P-256, 256 với ffdhe2048, 1216 với X25519MLKEM768. OpenSSL 3.0.2 chỉ gửi một share. OpenSSL 3.5 mặc định gửi hai share, X25519MLKEM768 và X25519.
- Server TLS 1.2 của OpenSSL chọn nhóm theo thứ tự của client, trừ khi bật `SSL_OP_CIPHER_SERVER_PREFERENCE`. Không có nhóm chung thì suite ECDHE bị bỏ qua.
- Chi phí ECDHE mỗi bên trong gói OpenSSL 3.0.2 của Ubuntu, trên P-core: X25519 khoảng 267 nghìn chu kỳ, P-256 khoảng 512 nghìn, ffdhe2048 khoảng 8.8 triệu. Giải mã RSA-2048 tốn khoảng 2.1 triệu.
- OpenSSL 3.0.2 giữ khóa riêng tạm TLS 1.3 tới `SSL_clear` hay `SSL_free`, và xóa khóa tạm TLS 1.2 ngay trong handshake.

## 11. Nguồn tham khảo

- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018, mục 1.2, 2.3, 4.1.2, 4.1.3, 4.2.8, 4.2.8.1, 4.2.8.2, 4.2.9, 4.2.11, 4.4.3, 4.6, 4.6.1, 7.1, 7.4.1 và phụ lục E.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- E. Rescorla, RFC 9846, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2026, bản thay RFC 8446, RFC 5246, RFC 5077, RFC 7627 và RFC 8422. Note trích RFC 8446, bản mà OpenSSL 3.0.2 cài. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9846)
- T. Dierks, E. Rescorla, RFC 5246, *The Transport Layer Security (TLS) Protocol Version 1.2*, 2008, mục 4.7, 6.3, 7.4.7.1, 8.1, 8.1.2 và phụ lục F.1.1.2, F.1.1.3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5246)
- Y. Nir, S. Josefsson, M. Pegourie-Gonnard, RFC 8422, *Elliptic Curve Cryptography (ECC) Cipher Suites for Transport Layer Security (TLS) Versions 1.2 and Earlier*, 2018, mục 2, 2.1, 5.1, 5.4, 5.7, 5.10, 5.11 và phụ lục B. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8422)
- K. Bhargavan và cộng sự, RFC 7627, *Transport Layer Security (TLS) Session Hash and Extended Master Secret Extension*, 2015, mục 4 và 5.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7627)
- J. Salowey, A. Choudhury, D. McGrew, RFC 5288, *AES Galois Counter Mode (GCM) Cipher Suites for TLS*, 2008, mục 3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5288)
- E. Rescorla, RFC 5289, *TLS Elliptic Curve Cipher Suites with SHA-256/384 and AES Galois Counter Mode (GCM)*, 2008, mục 3.2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5289)
- J. Salowey, H. Zhou, P. Eronen, H. Tschofenig, RFC 5077, *Transport Layer Security (TLS) Session Resumption without Server-Side State*, 2008, mục 4 và 5.5. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5077)
- Y. Sheffer, P. Saint-Andre, T. Fossati, RFC 9325 (BCP 195), *Recommendations for Secure Use of Transport Layer Security (TLS) and Datagram Transport Layer Security (DTLS)*, 2022, mục 3.4 và 4.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9325)
- R. Shirey, RFC 4949, *Internet Security Glossary, Version 2*, 2007, mục từ "perfect forward secrecy". [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4949)
- A. Langley, M. Hamburg, S. Turner, RFC 7748, *Elliptic Curves for Security*, 2016, mục 5 và 7. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7748)
- D. Gillmor, RFC 7919, *Negotiated Finite Field Diffie-Hellman Ephemeral Parameters for Transport Layer Security (TLS)*, 2016, phụ lục A.1 và A.2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7919)
- D. Stebila, S. Fluhrer, S. Gueron, RFC 9954, *Hybrid Key Exchange in TLS 1.3*, 2026, mục 1.2, 2, 3.2, 3.3 và 6. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9954)
- K. Kwiatkowski, P. Kampanakis, B. E. Westerbaan, D. Stebila, RFC 10024, *Post-Quantum Traditional (PQ/T) Hybrid Key Agreement Mechanisms for TLS 1.3*, 2026, mục 4.1-4.3 và 5. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc10024)
- NIST, FIPS 203, *Module-Lattice-Based Key-Encapsulation Mechanism Standard*, 2024, mục 7.2, Algorithm 14, Algorithm 16, Algorithm 18, Bảng 2 và Bảng 3. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.203.pdf)
- IANA, *Transport Layer Security (TLS) Parameters*, registry TLS Supported Groups, tra ngày 19/11/2026. [iana.org](https://www.iana.org/assignments/tls-parameters/tls-parameters.xhtml#tls-parameters-8)
- D. Springall, Z. Durumeric, J. A. Halderman, *Measuring the Security Harm of TLS Crypto Shortcuts*, ACM IMC 2016, mục 2.2, 2.3, 3, 4.1, 4.3, 4.4 và Bảng 1. [jhalderm.com](https://jhalderm.com/pub/papers/forward-secrecy-imc16.pdf)
- OpenSSL 3.0.2, mã nguồn ở tag `openssl-3.0.2`: [s3_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c), [ssl_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c), [ssl_sess.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_sess.c), [ssl_conf.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_conf.c), [t1_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c), [ssl_asn1.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_asn1.c), [extensions.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c), [extensions_clnt.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c), [extensions_srvr.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c), [statem_clnt.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c), [statem_srvr.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c), [ssl3_record.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c), [rec_layer_s3.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c), [ssl.h.in](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/ssl.h.in), [exchange.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/exchange.c), [ec_key.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_key.c), [ec_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_lib.c), [ec_mult.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_mult.c), [ec_curve.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_curve.c), [ecp_oct.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_oct.c), [ecp_smpl.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_smpl.c), [ecp_nistz256.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_nistz256.c), [ecp_nistp521.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_nistp521.c), [ecx_kmgmt.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/keymgmt/ecx_kmgmt.c), [ffc_dh.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ffc/ffc_dh.c), [ffc_key_generate.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ffc/ffc_key_generate.c), [ffc_key_validate.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ffc/ffc_key_validate.c), [capabilities.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/common/capabilities.c), [CHANGES.md](https://github.com/openssl/openssl/blob/openssl-3.0.2/CHANGES.md). Man page: [OPENSSL_malloc(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/OPENSSL_malloc.pod), [SSL_CTX_set_options(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/SSL_CTX_set_options.pod), [SSL_CTX_set_session_cache_mode(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/SSL_CTX_set_session_cache_mode.pod), [SSL_read_early_data(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/SSL_read_early_data.pod).
- OpenSSL 3.0.13, [CHANGES.md](https://github.com/openssl/openssl/blob/openssl-3.0.13/CHANGES.md) (mục của bản 3.0.6) và [ffc_dh.c](https://github.com/openssl/openssl/blob/openssl-3.0.13/crypto/ffc/ffc_dh.c). OpenSSL 3.5.0, [CHANGES.md](https://github.com/openssl/openssl/blob/openssl-3.5.0/CHANGES.md) dòng 82-87 và [NEWS.md](https://github.com/openssl/openssl/blob/openssl-3.5.0/NEWS.md) dòng 37-42.
- OpenSSL 3.5.9, mã nguồn ở tag `openssl-3.5.9`: [t1_lib.c](https://github.com/openssl/openssl/blob/openssl-3.5.9/ssl/t1_lib.c), [s3_lib.c](https://github.com/openssl/openssl/blob/openssl-3.5.9/ssl/s3_lib.c), [extensions_clnt.c](https://github.com/openssl/openssl/blob/openssl-3.5.9/ssl/statem/extensions_clnt.c), [extensions_srvr.c](https://github.com/openssl/openssl/blob/openssl-3.5.9/ssl/statem/extensions_srvr.c), [ml_kem.c](https://github.com/openssl/openssl/blob/openssl-3.5.9/crypto/ml_kem/ml_kem.c), [mlx_kem.c](https://github.com/openssl/openssl/blob/openssl-3.5.9/providers/implementations/kem/mlx_kem.c).
