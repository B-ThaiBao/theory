# Record layer của TLS (TLS record layer)

> Đọc sau [key-schedule.md](../key-schedule/key-schedule.md). Note đó nói các traffic secret sinh ra thế nào. Note này nói chúng được dùng ra sao: dữ liệu được cắt thành record, mỗi record được mã hóa và gắn tag thế nào, kích thước record ảnh hưởng tới độ trễ ra sao, và kết nối đổi khóa hay đóng lại thế nào.
>
> Điều đáng ngạc nhiên nhất: cùng một trang 96 KiB, cùng một đường truyền, byte đầu tiên về chậm hơn một RTT chỉ vì record lớn. Client phải có cả record 16 KiB mới giải mã được byte nào, mà đợt segment đầu của TCP chưa đủ một record (mục 4).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, OpenSSL 3.0.2, curl 7.81, g++ 11.4 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` nếu kernel chưa nạp ([sch_api.c dòng 1266-1278](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_api.c#L1266-L1278)).

## 1. Ý chính cần nắm

> Mọi thứ TLS gửi đi nằm trong record: header 5 byte rồi tối đa 16 KiB dữ liệu. Sau ServerHello, mỗi record được mã hóa bằng AEAD với key của chiều gửi và một nonce sinh từ IV và số thứ tự record, còn header làm dữ liệu kèm theo được bảo vệ. Loại nội dung thật nằm bên trong phần mã hóa. Số thứ tự không đi trên đường truyền, nên mất, lặp hay đảo một record đều làm giải mã thất bại.

- **Là gì**: tầng dưới của TLS, định nghĩa ở RFC 8446 mục 5, nhận dữ liệu từ handshake, alert và ứng dụng, cắt thành record, mã hóa, rồi ghi xuống TCP.
- **Để làm gì**: bảo đảm bảo mật và toàn vẹn cho từng mẩu dữ liệu, và để bên nhận biết ranh giới các mẩu đó trong dòng byte TCP.
- **Vì sao cần hiểu**: kích thước record quyết định độ trễ của byte đầu tiên, giới hạn của AEAD quyết định khi nào phải đổi khóa, và cách đóng kết nối quyết định client có biết dữ liệu bị cắt cụt hay không.

## 2. Cấu trúc một record

Hình dưới là record chở request GET trong lab ở [tls.md](../tls.md) mục 3:

<p align="center">
  <img src="images/record_format.svg" alt="Một record 111 byte. Trên đường truyền: header 5 byte gồm 17 là loại 23, 03 03 là phiên bản cũ, 00 6a là độ dài 106, header này cũng là AAD; rồi bản mã 90 byte không đọc được nếu không có khóa; rồi tag 16 byte kiểm toàn vẹn của cả record. Sau khi giải mã, 90 byte bản mã thành request HTTP 89 byte, GET /index.html HTTP/1.1, và một byte 17 là loại nội dung thật. Ghi chú: AES-256-GCM với key bằng HKDF-Expand-Label của CLIENT_TRAFFIC_SECRET_0 nhãn key dài 32; nonce bằng iv XOR số thứ tự của record trong chiều này, ở đây là 0, số thứ tự không đi trên đường truyền; sau byte loại thật có thể thêm byte 0 để giấu độ dài, record này không đệm">
</p>

<div align="center">

| Phần | Độ dài | Nội dung |
|:---|---:|:---|
| Loại (opaque type) | 1 byte | Luôn là 23, application_data, với record đã mã hóa |
| Phiên bản | 2 byte | Luôn là `03 03`, giữ cho middlebox cũ |
| Độ dài | 2 byte | Độ dài phần còn lại, tối đa 2¹⁴ + 256 |
| Dữ liệu | tối đa 16384 byte | Dữ liệu của ứng dụng, handshake hay alert |
| Loại thật | 1 byte | 21 alert, 22 handshake, 23 application data |
| Padding | 0 byte trở lên | Toàn byte 0, để giấu độ dài thật |
| Tag | 16 byte | Tag của AEAD |

</div>

Một record không đệm tốn đúng 22 byte ngoài dữ liệu: 5 byte header, 1 byte loại thật, 16 byte tag. Request 89 byte thành record 111 byte.

Loại thật được mã hóa cùng dữ liệu. Người đứng giữa đường thấy mọi record mã hóa sau ServerHello đều là application_data, nên không phân biệt được handshake, alert hay dữ liệu bên trong, như cửa sổ không có key log ở [tls.md](../tls.md) mục 3. Sau ServerHello vẫn còn vài record bản rõ: Change Cipher Spec của chế độ tương thích middlebox, và alert mà client gửi trước khi đổi khóa gửi ([handshake.md](../handshake/handshake.md) mục 5). Chỉ độ dài và thời điểm còn lộ. Padding cho phép giấu cả độ dài, nhưng OpenSSL mặc định không đệm.

## 3. Mã hóa một record

TLS 1.3 chỉ dùng mã hóa AEAD (authenticated encryption with associated data): AES-128-GCM, AES-256-GCM hay ChaCha20-Poly1305. Một phép AEAD vừa mã hóa vừa tạo tag. Bên nhận kiểm tag trước, sai một bit ở bất kỳ đâu là bỏ cả record. Mỗi record dùng bốn đầu vào:

<div align="center">

| Đầu vào | Giá trị | Vì sao |
|:---|:---|:---|
| Key | `HKDF-Expand-Label(traffic secret, "key", "", độ dài khóa)` | Mỗi chiều và mỗi giai đoạn một khóa ([key-schedule.md](../key-schedule/key-schedule.md) mục 3) |
| Nonce | IV XOR số thứ tự 64 bit của record, đệm 0 bên trái cho đủ 12 byte | Không bao giờ dùng lại một nonce với cùng khóa |
| Dữ liệu kèm theo (AAD) | 5 byte header của record | Sửa header là tag sai |
| Bản rõ | dữ liệu, loại thật, padding | |

</div>

Số thứ tự bắt đầu từ 0 với mỗi khóa mới và tăng 1 sau mỗi record. Hai bên tự đếm, không ai gửi nó. Kẻ ở giữa bỏ, lặp hay đổi chỗ một record thì bên nhận dùng sai nonce, tag sai, và kết nối đóng.

Chương trình dưới đây làm lại việc Wireshark làm với key log, từng bước. Nó đọc `https.pcap` và `https.keys` của lab ở [tls.md](../tls.md) mục 3, ghép payload TCP của từng chiều, cắt thành record, tự sinh key và IV từ traffic secret, rồi giải mã từng record bằng AES-GCM. Nó đổi sang khóa ứng dụng của mỗi chiều sau Finished của chiều đó.

<details>
<summary>Code</summary>

```cpp
// Decrypt a TLS 1.3 connection by hand from a capture and a key log, record
// by record, in the order the frames were captured. For each encrypted
// record the program derives key and IV from the traffic secret of the key
// log, builds the nonce from the IV and the record's sequence number, uses
// the 5-byte record header as additional data, and opens it with AES-GCM.
// A KeyUpdate moves its sender to the next traffic secret. Supports
// TLS_AES_128_GCM_SHA256 and TLS_AES_256_GCM_SHA384, one connection with
// server port 443, no lost or repeated segments.
//   g++ -std=c++17 -O2 -Wall -Wextra records.cpp -o records -lcrypto
//   ./records https.pcap https.keys
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;
static const EVP_MD* hash_fn = EVP_sha384();
static const EVP_CIPHER* aead = EVP_aes_256_gcm();

static bytes hkdf_expand_label(const bytes& secret, const std::string& label, size_t length) {
    std::string full = "tls13 " + label;               // length is at most one hash, so T(1) is enough
    bytes info{0, static_cast<unsigned char>(length), static_cast<unsigned char>(full.size())};
    info.insert(info.end(), full.begin(), full.end());
    info.push_back(0);                                // empty context
    info.push_back(1);
    unsigned char out[64];
    unsigned int len = 0;
    HMAC(hash_fn, secret.data(), secret.size(), info.data(), info.size(), out, &len);
    return bytes(out, out + length);
}

struct Direction {
    explicit Direction(const char* n) : name(n) {}
    const char* name;
    bytes stream;                                     // TCP payload not yet cut into records
    bytes secret, key, iv;
    unsigned long long seq = 0;
    std::string key_name;
    void use(const bytes& traffic_secret, const std::string& what) {
        secret = traffic_secret;
        key = hkdf_expand_label(secret, "key", EVP_CIPHER_key_length(aead));
        iv = hkdf_expand_label(secret, "iv", 12);
        seq = 0;                                      // every new key starts again at 0
        key_name = what;
    }
};

static const char* handshake_name(int type) {
    switch (type) {
        case 1: return "ClientHello";
        case 2: return "ServerHello";
        case 4: return "NewSessionTicket";
        case 8: return "EncryptedExtensions";
        case 11: return "Certificate";
        case 15: return "CertificateVerify";
        case 20: return "Finished";
        case 24: return "KeyUpdate";
    }
    return "?";
}

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    std::map<std::string, bytes> secrets;
    std::ifstream keys(argv[2]);
    for (std::string line; std::getline(keys, line);) {
        if (line.empty() || line[0] == '#') continue;  // OpenSSL starts the file with a comment
        std::istringstream fields(line);
        std::string label, random, hex;
        fields >> label >> random >> hex;
        bytes s;
        for (size_t i = 0; i + 1 < hex.size(); i += 2) s.push_back(std::stoi(hex.substr(i, 2), nullptr, 16));
        secrets[label] = s;
    }
    std::ifstream in(argv[1], std::ios::binary);
    bytes pcap((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    Direction client{"client"}, server{"server"};
    size_t pos = 24;                                  // pcap file header
    for (int frame = 1; pos + 16 <= pcap.size(); frame++) {
        size_t caplen = pcap[pos + 8] | pcap[pos + 9] << 8 | pcap[pos + 10] << 16 | pcap[pos + 11] << 24;
        const unsigned char* eth = &pcap[pos + 16];
        pos += 16 + caplen;
        const unsigned char* ip = eth + 14;
        const unsigned char* tcp = ip + (ip[0] & 15) * 4;
        size_t total = ip[2] << 8 | ip[3], header = (ip[0] & 15) * 4 + (tcp[12] >> 4) * 4;
        if (ip[9] != 6 || total <= header) continue;  // not TCP, or no payload
        Direction& d = (tcp[2] << 8 | tcp[3]) == 443 ? client : server;
        d.stream.insert(d.stream.end(), tcp + (tcp[12] >> 4) * 4, ip + total);

        while (d.stream.size() >= 5 && d.stream.size() >= 5u + (d.stream[3] << 8 | d.stream[4])) {
            int type = d.stream[0];
            size_t length = d.stream[3] << 8 | d.stream[4];
            bytes header5(d.stream.begin(), d.stream.begin() + 5);
            bytes body(d.stream.begin() + 5, d.stream.begin() + 5 + length);
            d.stream.erase(d.stream.begin(), d.stream.begin() + 5 + length);
            printf("frame %-2d %-6s record type %d, %4zu bytes: ", frame, d.name, type, length);
            if (type == 22) {                         // plaintext handshake: ClientHello or ServerHello
                printf("plaintext %s", handshake_name(body[0]));
                if (body[0] == 2) {                   // the server chose the cipher suite
                    int suite = body[39 + body[38]] << 8 | body[40 + body[38]];
                    printf(", cipher suite 0x%04x", suite);
                    if (suite == 0x1301) hash_fn = EVP_sha256(), aead = EVP_aes_128_gcm();
                    server.use(secrets["SERVER_HANDSHAKE_TRAFFIC_SECRET"], "server handshake key");
                    client.use(secrets["CLIENT_HANDSHAKE_TRAFFIC_SECRET"], "client handshake key");
                }
                printf("\n");
                continue;
            }
            if (type != 23) {
                printf("change_cipher_spec, not encrypted\n");
                continue;
            }
            bytes nonce = d.iv;
            for (int i = 0; i < 8; i++) nonce[4 + i] ^= d.seq >> (56 - 8 * i);
            bytes plain(length - 16);
            int n = 0, ok = 0;
            EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
            EVP_DecryptInit_ex(ctx, aead, nullptr, d.key.data(), nonce.data());
            EVP_DecryptUpdate(ctx, nullptr, &n, header5.data(), 5);
            EVP_DecryptUpdate(ctx, plain.data(), &n, body.data(), length - 16);
            EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16, body.data() + length - 16);
            ok = EVP_DecryptFinal_ex(ctx, nullptr, &n);
            EVP_CIPHER_CTX_free(ctx);
            printf("seq %llu, %s: ", d.seq, d.key_name.c_str());
            d.seq++;
            if (!ok) {
                printf("tag does not match\n");
                continue;
            }
            while (!plain.empty() && plain.back() == 0) plain.pop_back();   // padding
            int inner = plain.back();
            plain.pop_back();
            printf("%zu bytes of type %d, ", plain.size(), inner);
            if (inner == 22) {
                bool finished = false, update = false;
                for (size_t p = 0; p + 4 <= plain.size(); p += 4 + (plain[p + 1] << 16 | plain[p + 2] << 8 | plain[p + 3])) {
                    printf("%s ", handshake_name(plain[p]));
                    finished |= plain[p] == 20;
                    update |= plain[p] == 24;
                }
                printf("\n");
                if (update)                           // next secret = HKDF-Expand-Label(secret, "traffic upd")
                    d.use(hkdf_expand_label(d.secret, "traffic upd", EVP_MD_size(hash_fn)),
                          std::string(d.name) + " key after KeyUpdate");
                if (finished && &d == &server && server.key_name == "server handshake key")
                    server.use(secrets["SERVER_TRAFFIC_SECRET_0"], "server application key");
                if (finished && &d == &client)
                    client.use(secrets["CLIENT_TRAFFIC_SECRET_0"], "client application key");
            } else if (inner == 23) {
                std::string text(plain.begin(), plain.end());
                printf("data \"%s\"\n", text.substr(0, text.find_first_of("\r\n")).c_str());
            } else {
                printf("alert %d %d\n", plain[0], plain[1]);
            }
        }
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra records.cpp -o records -lcrypto
./records https.pcap https.keys
# -> frame 4  client record type 22,  512 bytes: plaintext ClientHello
# -> frame 6  server record type 22,  122 bytes: plaintext ServerHello, cipher suite 0x1302
# -> frame 6  server record type 20,    1 bytes: change_cipher_spec, not encrypted
# -> frame 6  server record type 23,   23 bytes: seq 0, server handshake key: 6 bytes of type 22, EncryptedExtensions 
# -> frame 6  server record type 23, 1044 bytes: seq 1, server handshake key: 1027 bytes of type 22, Certificate 
# -> frame 6  server record type 23,   96 bytes: seq 2, server handshake key: 79 bytes of type 22, CertificateVerify 
# -> frame 6  server record type 23,   69 bytes: seq 3, server handshake key: 52 bytes of type 22, Finished 
# -> frame 8  client record type 20,    1 bytes: change_cipher_spec, not encrypted
# -> frame 8  client record type 23,   69 bytes: seq 0, client handshake key: 52 bytes of type 22, Finished 
# -> frame 9  client record type 23,  106 bytes: seq 0, client application key: 89 bytes of type 23, data "GET /index.html HTTP/1.1"
# -> frame 10 server record type 23,  250 bytes: seq 0, server application key: 233 bytes of type 22, NewSessionTicket 
# -> frame 11 server record type 23,  250 bytes: seq 1, server application key: 233 bytes of type 22, NewSessionTicket 
# -> frame 12 server record type 23,   78 bytes: seq 2, server application key: 61 bytes of type 23, data "HTTP/1.0 200 ok"
# -> frame 13 server record type 23,   19 bytes: seq 3, server application key: 2 bytes of type 21, alert 1 0
# -> frame 15 client record type 23,   19 bytes: seq 1, client application key: 2 bytes of type 21, alert 1 0
```

</details>

- **Hai record đầu là bản rõ.** ClientHello và ServerHello đi trước khi có khóa. ServerHello chọn cipher suite 0x1302, TLS_AES_256_GCM_SHA384, nên chương trình dùng SHA-384 và khóa 32 byte.
- **Record change_cipher_spec không được mã hóa và không có số thứ tự.** Nó chỉ để middlebox cũ yên tâm ([handshake.md](../handshake/handshake.md) mục 2).
- **Mỗi chiều đếm riêng.** Server mã hóa bốn record handshake với số thứ tự 0 tới 3, rồi bắt đầu lại từ 0 với khóa ứng dụng. Client mã hóa Finished với số 0 của khóa handshake, rồi request GET với số 0 của khóa ứng dụng.
- **NewSessionTicket là handshake nằm trong khóa ứng dụng.** Loại thật của frame 10 và 11 là 22, dù chúng đến sau handshake.
- **close_notify là alert mức 1, mã 0.** Hai record cuối, mỗi bên một cái, chỉ chở 2 byte.

AES-GCM có giới hạn: mã hóa quá nhiều record với một khóa thì độ an toàn giảm. RFC 8446 mục 5.5 cho phép tối đa khoảng $2^{24.5}$ record đầy, tức khoảng 24 triệu record hay 362 GiB, trước khi phải đổi khóa bằng KeyUpdate (mục 5).

## 4. Kích thước record và byte đầu tiên

Bên nhận chỉ giải mã được một record khi có đủ cả record, vì tag nằm ở cuối. Record lớn vì vậy giữ dữ liệu đầu tiên lại cho tới khi byte cuối của record tới. TCP lúc mới mở chỉ gửi khoảng 10 segment trong RTT đầu ([congestion.md](../../../transport/tcp/congestion/congestion.md)), nên một record 16 KiB không vừa đợt đầu đó.

Lab dưới đây cho web server phục vụ một trang 96 KiB, lần đầu với record tối đa 16 KiB, mặc định của OpenSSL, lần sau với record tối đa 1 KiB. Laptop tải trang mỗi lần và in lúc handshake xong, lúc byte đầu của trang tới, lúc byte cuối tới. Lab dùng `office.sh` của [tls.md](../tls.md) mục 3 và `tlsnet.sh` của [handshake.md](../handshake/handshake.md) mục 3.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The web server serves a
# 96 KiB page, first with records of up to 16 KiB, the default of OpenSSL,
# then with records of up to 1 KiB. The laptop fetches it each time and
# prints when the handshake finished, when the first byte of the page
# arrived, and when the last byte did. Frames on the laptop are saved in
# frag16384.pcap and frag1024.pcap. gso_max_segs 1 makes the web server send
# each TCP segment as its own frame, as a real network card does. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash firstbyte.sh
. ./office.sh
. ./tlsnet.sh
ip -n web link set eth0 gso_max_segs 1
head -c 73728 /dev/urandom | base64 -w 0 > /run/tls/htdocs/page.html   # 96 KiB of text
for frag in 16384 1024; do
    tls_server -max_send_frag $frag
    ./capture laptop:eth0 600 frag$frag.pcap & capture=$!
    sleep 0.2
    echo "== records of up to $frag bytes"
    https https://www.example.net/page.html -o /dev/null -w '%{time_appconnect} %{time_starttransfer} %{time_total}\n' |
        LC_ALL=C awk '{ printf "   handshake %.1f ms   first byte %.1f ms   last byte %.1f ms\n", $1 * 1000, $2 * 1000, $3 * 1000 }'
    wait $capture
    tls_stop
done
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash firstbyte.sh
# -> == records of up to 16384 bytes
# ->    handshake 46.0 ms   first byte 86.4 ms   last byte 126.5 ms
# -> == records of up to 1024 bytes
# ->    handshake 46.2 ms   first byte 66.6 ms   last byte 126.8 ms
```

</details>

Hình dưới là các segment có dữ liệu mà server gửi trong lần đầu:

<p align="center">
  <img src="images/record_firstbyte.svg" alt="Cửa sổ Wireshark mở frag16384.pcap với filter tcp.srcport == 443 && tcp.len > 0 && frame.number <= 31, có cột TCP payload và Record. Frame 6 ở giây 0.0438: handshake 1389 byte. Frame 10 và 11 ở giây 0.066: hai record 250 byte. Frame 13 tới 23 ở giây 0.0662: tám segment 1448 byte, chưa có record nào kết thúc. Frame 25 tới 31 ở giây 0.0862: thêm các segment 1448 byte; frame 29 kết thúc record 16401 byte, Application Data">
</p>

- **Đợt đầu chở 11584 byte dữ liệu.** Tám segment 1448 byte tới ở 66.2 ms, cùng hai NewSessionTicket, đúng khoảng 10 segment TCP được gửi trước khi chờ ACK. Record đầu cần 16406 byte nên chưa giải mã được.
- **Record đầu chỉ đủ ở đợt sau.** Frame 29 tới ở 86.3 ms mang phần cuối của record 16401 byte, một RTT sau. curl đo byte đầu ở 86.4 ms.
- **Record 1 KiB cho byte đầu sớm hơn đúng một RTT.** Record đầu nằm gọn trong segment đầu, và byte đầu tới ở 66.6 ms. Byte cuối thì gần như cùng lúc ở hai lần, vì tổng lượng dữ liệu không đổi.

Record nhỏ tốn thêm 22 byte mỗi KiB, khoảng 2%, và thêm CPU cho mỗi record. Vì vậy server thường bắt đầu kết nối với record nhỏ để byte đầu tới sớm, rồi tăng lên 16 KiB khi đã gửi được nhiều dữ liệu, gọi là dynamic record sizing. nginx có `ssl_buffer_size`, mặc định 16k, và tài liệu của nó gợi ý 4k nếu muốn giảm thời gian tới byte đầu tiên.

## 5. KeyUpdate

Mỗi bên có thể đổi khóa gửi của mình bất kỳ lúc nào sau handshake, bằng một thông điệp KeyUpdate. Traffic secret mới sinh từ cái cũ:

$$\mathrm{secret}_{n+1} = \mathrm{HKDFExpandLabel}(\mathrm{secret}_n, \texttt{"traffic upd"}, \texttt{""}, \mathrm{Hash.length})$$

Rồi key, IV sinh lại từ secret mới, và số thứ tự quay về 0. Không có trao đổi khóa mới, nên KeyUpdate không cần thêm RTT nào.

Lab dưới đây cho web server chạy `openssl s_server -rev`, gửi lại mỗi dòng nhận được theo thứ tự ngược. Laptop chạy `openssl s_client`, gửi `hello`, rồi lệnh `k` khiến s_client gửi KeyUpdate, rồi `bye`. Chương trình ở mục 3 giải mã capture, đổi sang secret mới khi gặp KeyUpdate.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The web server runs
# openssl s_server -rev, which sends every line back reversed. The laptop
# runs openssl s_client, sends "hello", then the command k, which makes
# s_client send a KeyUpdate, then "bye". Frames on the laptop are saved in
# keyupdate.pcap, the client's secrets in keyupdate.keys. Needs no root:
#   unshare --user --map-root-user --net --mount bash keyupdate.sh
. ./office.sh
. ./tlsnet.sh
ip netns exec web openssl s_server -rev -accept 443 -cert /run/tls/www.pem -key /run/tls/www.key \
    -cert_chain /run/tls/issuing.pem > /run/tls/server.log 2>&1 &
until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
./capture laptop:eth0 1200 keyupdate.pcap & capture=$!
sleep 0.2
(printf 'hello\n'; sleep 0.3; printf 'k\n'; sleep 0.3; printf 'bye\n'; sleep 0.3) |
    ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile /run/tls/root.pem -keylogfile keyupdate.keys > /run/tls/client.log 2>&1 || true
wait $capture
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash keyupdate.sh
./records keyupdate.pcap keyupdate.keys
# -> frame 4  client record type 22,  312 bytes: plaintext ClientHello
# -> frame 6  server record type 22,  122 bytes: plaintext ServerHello, cipher suite 0x1302
# -> frame 6  server record type 20,    1 bytes: change_cipher_spec, not encrypted
# -> frame 6  server record type 23,   23 bytes: seq 0, server handshake key: 6 bytes of type 22, EncryptedExtensions 
# -> frame 6  server record type 23, 1045 bytes: seq 1, server handshake key: 1028 bytes of type 22, Certificate 
# -> frame 6  server record type 23,   97 bytes: seq 2, server handshake key: 80 bytes of type 22, CertificateVerify 
# -> frame 6  server record type 23,   69 bytes: seq 3, server handshake key: 52 bytes of type 22, Finished 
# -> frame 8  client record type 20,    1 bytes: change_cipher_spec, not encrypted
# -> frame 8  client record type 23,   69 bytes: seq 0, client handshake key: 52 bytes of type 22, Finished 
# -> frame 9  client record type 23,   23 bytes: seq 0, client application key: 6 bytes of type 23, data "hello"
# -> frame 10 server record type 23,  250 bytes: seq 0, server application key: 233 bytes of type 22, NewSessionTicket 
# -> frame 11 server record type 23,  250 bytes: seq 1, server application key: 233 bytes of type 22, NewSessionTicket 
# -> frame 13 server record type 23,   23 bytes: seq 2, server application key: 6 bytes of type 23, data "olleh"
# -> frame 15 client record type 23,   22 bytes: seq 1, client application key: 5 bytes of type 22, KeyUpdate 
# -> frame 17 client record type 23,   21 bytes: seq 0, client key after KeyUpdate: 4 bytes of type 23, data "bye"
# -> frame 19 client record type 23,   19 bytes: seq 1, client key after KeyUpdate: 2 bytes of type 21, alert 1 0
```

</details>

- **KeyUpdate đi bằng khóa cũ.** Frame 15 dùng khóa ứng dụng ban đầu của client, số thứ tự 1, ngay sau `hello` với số 0.
- **Record sau đó dùng khóa mới, bắt đầu lại từ số 0.** `bye` ở frame 17 chỉ giải mã được bằng khóa sinh từ nhãn `traffic upd`. Key log không có secret mới này: Wireshark và chương trình ở mục 3 đều tự tính nó.
- **Chỉ chiều client đổi khóa.** Server vẫn dùng khóa cũ của nó. Lệnh `K` của s_client thì gửi KeyUpdate có cờ yêu cầu bên kia đổi theo.

Ứng dụng hiếm khi phải tự gọi KeyUpdate. Nó cần cho kết nối sống rất lâu, như kết nối giữa hai data center chở nhiều trăm GiB, trước khi chạm giới hạn của AES-GCM ở mục 3. Đổi khóa định kỳ còn làm việc lộ một khóa chỉ ảnh hưởng một đoạn dữ liệu.

## 6. Đóng kết nối

Bên nào gửi xong thì gửi alert `close_notify` trước khi đóng TCP, như frame 13 và 15 ở mục 3. Nếu kết nối TCP đóng mà chưa có `close_notify`, bên nhận không biết đó là hết dữ liệu hay kẻ ở giữa đã cắt cụt kết nối bằng một FIN giả (RFC 8446 mục 6.1).

Điều này quan trọng khi ranh giới dữ liệu do việc đóng kết nối quyết định. Response HTTP/1.0 trong lab không có `Content-Length`, nên body kết thúc khi kết nối đóng. Client bỏ qua chuyện thiếu `close_notify` sẽ nhận một trang thiếu phần cuối mà tưởng là đủ. HTTP/1.1 với `Content-Length` hay chunked encoding, và HTTP/2, tự biết dữ liệu dài bao nhiêu, nên ít phụ thuộc vào `close_notify` hơn.

## 7. Sai lầm thường gặp

1. **Dùng record 16 KiB cho mọi response.** Byte đầu tiên của kết nối mới về chậm một RTT (mục 4).
2. **Tự viết giao thức với nonce đếm theo cách riêng.** Dùng lại một nonce với cùng khóa AES-GCM là lộ dữ liệu và giả được tag. TLS 1.3 tránh bằng số thứ tự ngầm XOR với IV (mục 3).
3. **Coi FIN của TCP là hết dữ liệu.** Không có `close_notify` thì không phân biệt được đóng bình thường với bị cắt cụt (mục 6).
4. **Nghĩ người đứng giữa đường phân biệt được record handshake và record dữ liệu.** Loại thật nằm trong phần mã hóa, chỉ độ dài và thời điểm lộ ra (mục 2).
5. **Giữ một kết nối AES-GCM chở hàng trăm GiB mà không KeyUpdate.** Giới hạn của AEAD là khoảng 24 triệu record đầy cho một khóa (mục 3, mục 5).

## 8. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Giới hạn kích thước record của server | `openssl s_server -max_send_frag 1024`, nginx `ssl_buffer_size 4k` |
| Gửi KeyUpdate từ s_client | gõ `k`, hay `K` để yêu cầu bên kia đổi theo |
| Lọc record theo loại thật trong Wireshark, cần key log | `tls.record.content_type == 21` cho alert |
| Xem độ dài record | cột `tls.record.length` |

</div>

<div align="center">

| Con số | Giá trị |
|:---|:---|
| Header | 5 byte, loại luôn là 23 sau ServerHello, phiên bản luôn `03 03` |
| Dữ liệu tối đa mỗi record | 16384 byte |
| Overhead mỗi record không đệm | 22 byte |
| Nonce | IV 12 byte XOR số thứ tự 64 bit |
| Giới hạn AES-GCM mỗi khóa | khoảng 24 triệu record đầy, 362 GiB |
| Nhãn sinh secret mới khi KeyUpdate | `traffic upd` |

</div>

- Có đủ cả record mới giải mã được byte đầu của nó.
- Số thứ tự không đi trên đường truyền, nên mất hay lặp record đều làm tag sai.
- `close_notify` cho biết dữ liệu hết thật, không phải bị cắt.

## 9. Nguồn tham khảo

- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018, mục 5 về record, mục 5.5 về giới hạn khóa, mục 4.6.3 về KeyUpdate, mục 6.1 về close_notify. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- D. McGrew, RFC 5116, *An Interface and Algorithms for Authenticated Encryption*, 2008. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5116)
- I. Grigorik, *High Performance Browser Networking*, chương Transport Layer Security, mục Optimize TLS record size. [hpbn.co](https://hpbn.co/transport-layer-security-tls/)
- nginx, [`ssl_buffer_size`](https://nginx.org/en/docs/http/ngx_http_ssl_module.html#ssl_buffer_size).
- OpenSSL, [openssl-s_server(1ssl)](https://www.openssl.org/docs/man3.0/man1/openssl-s_server.html) về `-max_send_frag` và `-rev`, [openssl-s_client(1ssl)](https://www.openssl.org/docs/man3.0/man1/openssl-s_client.html) về lệnh `k` và `K`, [EVP_EncryptInit(3)](https://www.openssl.org/docs/man3.0/man3/EVP_EncryptInit.html) về AES-GCM.
- Linux kernel v6.8, mã nguồn. [net/sched/sch_api.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_api.c) về việc `tc` tự nạp module của qdisc.
