# HMAC (Hash-based Message Authentication Code)

> Đọc sau [sha1.md](../sha/sha1/sha1.md) mục 2 và mục 3 (tính chất an toàn của hàm băm, cấu trúc Merkle-Damgård) và [sha256.md](../sha/sha256/sha256.md) mục 8 (length extension). Note này nói HMAC dựng một MAC từ hàm băm thế nào, vì sao cấu trúc hai lần băm của nó an toàn, cách cài và kiểm nó, và TLS dùng nó ở đâu. Mục 7 và mục 8 đo chu kỳ CPU theo cách ở [sha256.md](../sha/sha256/sha256.md) mục 9.1. Mục 9 dùng các khái niệm handshake, record, cipher suite và AEAD của TLS, có ở [tls.md](../../../network/application/tls/tls.md) và các note con của nó.
>
> Điều đáng ngạc nhiên nhất: một bản cài HMAC băm khóa khi khóa dài đúng một block, thay vì chỉ khi dài hơn, vẫn qua cả 28 vector chuẩn của RFC 2202 và RFC 4231. Không vector nào có khóa dài đúng một block, nên chỉ phép so với một bản cài độc lập mới bắt được lỗi này (mục 4.2). Cũng đáng ngạc nhiên: `Jefe` và `Jefe` nối thêm một byte `00` là cùng một khóa HMAC, và hai mật khẩu khác hẳn nhau cho cùng khóa PBKDF2 (mục 5).
>
> Số đo lấy trên Ubuntu 22.04 (kernel 6.8), OpenSSL 3.0.2 (gói Ubuntu 3.0.2-0ubuntu1.30), glibc 2.35, g++ 11.4, gdb 12.1 và CPU Intel Core Ultra 7 165H. Các chương trình dùng [code/hmac.hpp](code/hmac.hpp) cùng thư viện SHA tự cài của các note SHA. Mọi chương trình lưu vào thư mục của note, cạnh `hmac.md`, vì chúng include `code/hmac.hpp` và `../sha/.../code/*.hpp` theo đường dẫn tương đối.

## 1. Ý chính cần nắm

> HMAC băm hai lần, và khóa đi vào cả hai lần. Khóa được đưa về đúng một block, gọi là $K_0$. Lần băm trong (inner hash) băm block $K_0 \oplus \mathrm{ipad}$ nối với message. Lần băm ngoài (outer hash) băm block $K_0 \oplus \mathrm{opad}$ nối với kết quả của lần băm trong, và cho ra tag. Kết quả của lần băm trong không bao giờ được gửi đi. Lần băm ngoài luôn nhận một chuỗi dài cố định, 96 byte với SHA-256, nên nén tiếp từ tag không cho ra tag của message nào. Độ an toàn của HMAC dựa vào việc hàm nén là hàm giả ngẫu nhiên (pseudo-random function, PRF), không dựa vào kháng va chạm. Vì vậy va chạm của SHA-1 không phá HMAC-SHA1.

- **Là gì**: một MAC (message authentication code) dựng từ một hàm băm lặp như SHA-256, định nghĩa ở [RFC 2104](https://www.rfc-editor.org/rfc/rfc2104#section-2) năm 1997 và [FIPS 198-1](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.198-1.pdf#page=10) năm 2008. Tag dài bằng digest của hàm băm.
- **Để làm gì**: để bên nhận biết message do người giữ khóa gửi và không bị sửa trên đường. TLS 1.3 sinh mọi khóa bằng [HKDF](../../kdf/hkdf/hkdf.md), tức bằng HMAC, và Finished cũng là một HMAC. TLS 1.2 dùng HMAC trong PRF và trong MAC của record CBC (mục 9).
- **Vì sao cần hiểu cơ chế**: cơ chế giải thích vì sao hai khóa khác nhau có thể cho cùng tag (mục 5), và vì sao so tag bằng `memcmp()` hay `==` là lỗi (mục 7). Nó cũng giải thích vì sao HMAC-SHA1 trên 56 byte dữ liệu tốn 5 lần nén còn trên 55 byte chỉ tốn 4, khác biệt mà tấn công Lucky Thirteen khai thác (mục 8, mục 9.3).

## 2. MAC và yêu cầu an toàn

MAC là một hàm nhận khóa bí mật $K$ và message $m$, cho ra một chuỗi ngắn gọi là tag. Bên gửi gửi cặp $(m, t)$ với $t = \mathrm{MAC}(K, m)$. Bên nhận có cùng $K$, tự tính tag của message nhận được, rồi so với tag nhận được. Bằng nhau thì chấp nhận, khác thì bỏ message.

Yêu cầu an toàn đặt theo kẻ tấn công mạnh nhất. Kẻ tấn công được xin tag của bao nhiêu message tùy ý, do chính họ chọn, từ người giữ khóa. Họ thắng nếu đưa ra được một cặp $(m', t')$ đúng, với $m'$ chưa từng được xin tag. MAC an toàn khi không kẻ tấn công nào thắng với xác suất đáng kể hơn đoán bừa. Đoán bừa một tag dài $\lambda$ bit thì mỗi lần đúng với xác suất $2^{-\lambda}$ (mục 6.4). Tên tiếng Anh của yêu cầu này là existential unforgeability under chosen-message attack.

MAC chỉ bảo đảm message đến từ người giữ khóa và không bị sửa. Ba điều nó không làm:

- **Không chống chối bỏ (non-repudiation).** Bên nhận giữ cùng khóa, nên cũng tự tạo được mọi tag. Bên thứ ba không biết tag do bên nào tạo ra. Cần chống chối bỏ thì dùng chữ ký số ([public-key.md](../../rsa/public-key/public-key.md) mục 10).
- **Không chống gửi lại (replay).** Một cặp $(m, t)$ cũ vẫn đúng với khóa đó. Giao thức phải đưa số thứ tự hay thời gian vào phần được MAC. TLS 1.2 đưa số thứ tự của record vào MAC để phát hiện record bị mất, bị thêm hay bị gửi lại ([RFC 5246 mục 6.2.3](https://www.rfc-editor.org/rfc/rfc5246#section-6.2.3)).
- **Không giữ bí mật.** Message đi nguyên văn, tag không che gì.

Ba cách dựng MAC dưới đây đều kém HMAC. Hai cách đầu bị giả mạo ngay với SHA-256. Cách thứ ba bị giả mạo ngay khi tìm được một va chạm của hàm băm, việc làm được offline mà không cần khóa. Trong bảng, $H$ là hàm băm, như SHA-256, và $\|$ là phép nối chuỗi:

<div align="center">

| Cách dựng | Vì sao hỏng | Lab |
|:---|:---|:---|
| $H(m)$ | Không có khóa. Ai sửa $m$ cũng tính lại được tag | Không cần |
| $H(K \,\|\, m)$ | Length extension: từ tag và độ dài của $K \,\|\, m$, kẻ tấn công tính được tag của $m \,\|\, g \,\|\, x$, với $g$ là padding cũ và $x$ tùy chọn | [sha256.md](../sha/sha256/sha256.md) mục 8.2 |
| $H(m \,\|\, K)$ | Hai message cùng độ dài, dài đúng bội số của block, mà nén ra cùng chaining value thì cho cùng tag, vì phần đi sau là $K$ và padding giống nhau. Cặp như vậy tìm offline được, không cần $K$ | Mục 6.3, với một hàm băm đồ chơi 32 bit |

</div>

HMAC đặt khóa ở đầu cả lần băm trong lẫn lần băm ngoài (mục 3). Chứng minh an toàn của nó chỉ cần hàm nén là hàm giả ngẫu nhiên (mục 6.2).

## 3. Cấu trúc HMAC

HMAC nhận một hàm băm $H$ có block dài $B$ byte và digest dài $L$ byte. Bảng dưới ghi $B$ và $L$ của các hàm băm trong các note SHA, theo [FIPS 180-4 Figure 1](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.180-4.pdf#page=8). Cột padding là số byte tối thiểu hàm băm thêm vào cuối dữ liệu: byte `80` cùng trường độ dài 8 byte hay 16 byte ([FIPS 180-4 mục 5.1.1 và 5.1.2](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.180-4.pdf#page=18)).

<div align="center">

| Hàm băm | $B$ (byte) | $L$ (byte) | Padding tối thiểu (byte) | Lớp trong thư viện |
|:---|---:|---:|---:|:---|
| SHA-1 | 64 | 20 | 9 | `sha1` |
| SHA-256 | 64 | 32 | 9 | `sha256` |
| SHA-384 | 128 | 48 | 17 | `sha384` |
| SHA-512 | 128 | 64 | 17 | `sha512` |

</div>

HMAC lắp được với mọi hàm băm mật mã, kể cả SHA-3. [RFC 2104 mục 1](https://www.rfc-editor.org/rfc/rfc2104#section-1) nêu MD5, SHA-1 và RIPEMD, còn [FIPS 198-1 mục 1](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.198-1.pdf#page=8) đòi một hàm băm đã được NIST duyệt. OpenSSL dành cho khóa một bộ đệm 144 byte, đúng block của SHA3-224, block lớn nhất trong các hàm băm nó hỗ trợ ([hmac_local.h dòng 13-14](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/hmac/hmac_local.h#L13-L14)).

SHA-3 không bị length extension ([sha256.md](../sha/sha256/sha256.md) mục 8.3). KMAC, hàm có khóa mà NIST định nghĩa trên KECCAK ([SP 800-185 mục 4.1](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-185.pdf#page=16)), chỉ băm một lần: khóa được mã hóa, đệm thành block và đặt trước message, rồi cả chuỗi đi qua cSHAKE ([mục 4.3](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-185.pdf#page=16)).

### 3.1. Khóa K0

Bước đầu tiên đưa khóa $K$ về đúng một block $B$ byte, gọi là $K_0$ ([FIPS 198-1 mục 4](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.198-1.pdf#page=10), bước 1 tới 3):

<div align="center">

| Độ dài khóa $\lvert K \rvert$ | $K_0$ |
|:---|:---|
| Bằng $B$ | $K$ |
| Lớn hơn $B$ | $H(K)$ nối $B - L$ byte `00` |
| Nhỏ hơn $B$ | $K$ nối $B - \lvert K \rvert$ byte `00` |

</div>

[RFC 2104 mục 2](https://www.rfc-editor.org/rfc/rfc2104#section-2) viết cùng quy tắc: khóa dài hơn $B$ byte thì băm trước, rồi khóa được đệm byte `00` ở cuối cho đủ $B$ byte. Trong [code/hmac.hpp](code/hmac.hpp#L42-L46), quy tắc này là hai dòng:

```cpp
inline bytes hmac_k0(const hash_func& h, std::size_t block_size, const bytes& key) {
    bytes k0 = key.size() > block_size ? h(key) : key;
    k0.resize(block_size, 0x00);
    return k0;
}
```

Phép so là `>`, không phải `>=`, nên khóa dài đúng $B$ byte được dùng nguyên. Viết nhầm `>=` thì vector chuẩn không bắt được (mục 4.2). Quy tắc này cũng biến nhiều khóa khác nhau thành cùng một $K_0$, tức cùng một khóa HMAC (mục 5).

### 3.2. Lần băm trong và lần băm ngoài

Từ $K_0$, HMAC dựng hai block khóa bằng hai hằng số. ipad là byte `36` lặp $B$ lần, opad là byte `5c` lặp $B$ lần ([FIPS 198-1 mục 2.3](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.198-1.pdf#page=9)). Tag tính theo bước 4 tới 9 của [FIPS 198-1 mục 4](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.198-1.pdf#page=10):

$$
\mathrm{HMAC}(K, m) = H\big((K_0 \oplus \mathrm{opad}) \,\|\, H((K_0 \oplus \mathrm{ipad}) \,\|\, m)\big)
$$

Lần băm trong nhận block $K_0 \oplus \mathrm{ipad}$ rồi tới message, cho ra $L$ byte gọi là inner digest. Lần băm ngoài nhận block $K_0 \oplus \mathrm{opad}$ rồi tới inner digest, cho ra tag. Đầu vào của lần băm ngoài luôn dài $B + L$ byte, tức 96 byte với SHA-256, dù message dài bao nhiêu. ipad và opad khác nhau ở mọi byte, nên hai block khóa cũng khác nhau ở mọi byte.

Hình dưới vẽ hai lần băm thành hai chuỗi lần gọi hàm nén $f$, với số byte của ca tính ở mục 3.3. Mỗi ô $f$ nhận chaining value từ bên trái và một block 64 byte từ phía trên:

<p align="center">
  <img src="images/hmac_structure.svg" alt="Sơ đồ HMAC-SHA-256 cho khóa Jefe và message 28 byte. Bên trái, khóa K 4 byte được đệm 60 byte 00 thành K0 64 byte. K0 XOR ipad là block đầu của lần băm trong, K0 XOR opad là block đầu của lần băm ngoài. Lần băm trong: IV qua hàm nén f với block K0 XOR ipad ra chaining value k2, chỉ phụ thuộc khóa; k2 qua f với block gồm message 28 byte và padding 36 byte ra inner digest 32 byte, không gửi đi. Lần băm ngoài: IV qua f với block K0 XOR opad ra k1, chỉ phụ thuộc khóa; k1 qua f với block gồm inner digest 32 byte và padding 32 byte ra tag 32 byte. Đầu vào lần băm ngoài luôn dài 96 byte.">
</p>

Hai điều đọc được từ hình:

- **Block đầu của mỗi lần băm chỉ phụ thuộc khóa.** Chaining value sau block đó, $k_2$ ở lần băm trong và $k_1$ ở lần băm ngoài, vì vậy giống nhau cho mọi message. Hai tên này lấy theo công thức NMAC ở mục 6.2, trong đó $k_1$ là khóa của hàm ngoài. Mục 8 tính trước chúng một lần cho mỗi khóa.
- **Inner digest không rời khỏi bên tính.** Trên dây chỉ có message và tag. Tag là chaining value cuối của lần băm ngoài, nên nén tiếp từ tag chỉ kéo dài lần băm ngoài (mục 6.1).

Trong [code/hmac.hpp](code/hmac.hpp#L62-L73), `hmac_steps()` làm đúng các bước trên và giữ lại $K_0$, inner digest và tag cho các lab:

```cpp
inline hmac_trace hmac_steps(const hash_func& h, std::size_t block_size, const bytes& key,
                             const bytes& msg) {
    hmac_trace t;
    t.k0 = hmac_k0(h, block_size, key);
    bytes inner_in = key_block(t.k0, ipad);
    inner_in.insert(inner_in.end(), msg.begin(), msg.end());
    t.inner = h(inner_in);
    bytes outer_in = key_block(t.k0, opad);
    outer_in.insert(outer_in.end(), t.inner.begin(), t.inner.end());
    t.tag = h(outer_in);
    return t;
}
```

### 3.3. Ví dụ ca 2 của RFC 4231

Chương trình dưới đây tính HMAC-SHA-256 của ca 2 trong [RFC 4231 mục 4.3](https://www.rfc-editor.org/rfc/rfc4231#section-4.3): khóa `Jefe` (4 byte), dữ liệu `what do ya want for nothing?` (28 byte). Nó in $K_0$, hai block khóa, số lần gọi hàm nén và chaining value sau block đầu của mỗi lần băm, rồi so tag với giá trị trong RFC. Hàm băm truyền vào `hmac_steps()` là một lambda gắn callback `on_block` để đếm lần nén. Phần sau chạy cùng ca với HMAC-SHA-384. Hai lệnh `openssl mac` cuối Output là nguồn thứ ba cho cùng tag, độc lập với cả RFC lẫn thư viện của note.

<details>
<summary>Code</summary>

```cpp
// HMAC-SHA-256 step by step on RFC 4231 Test Case 2 (key "Jefe"): K0, the two
// key blocks, the inner and outer hash with their compression calls, and the
// tag against the RFC; then the same case with HMAC-SHA-384. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra steps.cpp -o steps && ./steps

#include <cstdio>
#include <string>

#include "../sha/sha256/code/sha256.hpp"
#include "../sha/sha384/code/sha384.hpp"
#include "code/hmac.hpp"

// What one call of the hash function did.
struct hash_call {
    std::size_t input_len = 0;
    int compressions = 0;
    std::string first_chain;  // H0..H7 after block 0
};

std::string hex(const bytes& b) {
    std::string s;
    char buf[3];
    for (auto x : b) {
        std::snprintf(buf, sizeof buf, "%02x", x);
        s += buf;
    }
    return s;
}

// A hash_func that hashes with Hash and records every call in log.
template <class Hash>
hash_func traced(std::vector<hash_call>& log) {
    return [&log](const bytes& data) {
        hash_call c;
        c.input_len = data.size();
        Hash ctx;
        ctx.on_block = [&c](std::uint64_t i, const typename Hash::state& h) {
            ++c.compressions;
            if (i == 0)
                for (auto w : h) {
                    char buf[17];
                    std::snprintf(buf, sizeof buf, "%0*llx", int(2 * sizeof w),
                                  static_cast<unsigned long long>(w));
                    c.first_chain += c.first_chain.empty() ? buf : std::string(" ") + buf;
                }
        };
        ctx.update(data.data(), data.size());
        const auto d = ctx.finish();
        log.push_back(c);
        return bytes(d.begin(), d.end());
    };
}

void print_rows(const char* name, const bytes& b) {
    std::printf("%s\n", name);
    for (std::size_t off = 0; off < b.size(); off += 16) {
        std::printf("  %2zu:", off);
        for (std::size_t i = off; i < off + 16; ++i)
            std::printf(" %02x", b[i]);
        std::printf("\n");
    }
}

int main() {
    const std::string key_s = "Jefe", msg_s = "what do ya want for nothing?";
    const bytes key(key_s.begin(), key_s.end()), msg(msg_s.begin(), msg_s.end());
    // From RFC 4231 section 4.3 (Test Case 2).
    const std::string rfc_256 = "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843";
    const std::string rfc_384 =
        "af45d2e376484031617f78d2b58a6b1b9c7ef464f5a01b47e42ec3736322445e"
        "8e2240ca5e69e2c78b3239ecfab21649";

    std::printf("== HMAC-SHA-256, key %zu bytes, data %zu bytes\n", key.size(), msg.size());
    std::vector<hash_call> log;
    const hmac_trace t = hmac_steps(traced<sha256>(log), sha256::block_size, key, msg);
    print_rows("K0", t.k0);
    print_rows("K0 ^ ipad", key_block(t.k0, ipad));
    print_rows("K0 ^ opad", key_block(t.k0, opad));
    const char* names[] = {"inner", "outer"};
    for (int i = 0; i < 2; ++i) {
        std::printf("%s hash: input %zu bytes, %d compressions\n", names[i], log[i].input_len,
                    log[i].compressions);
        std::printf("  chain after block 0: %s\n", log[i].first_chain.c_str());
        std::printf("  %s: %s\n", i == 0 ? "inner digest" : "tag",
                    hex(i == 0 ? t.inner : t.tag).c_str());
    }
    std::printf("RFC 4231 TC2 HMAC-SHA-256 match: %s\n", hex(t.tag) == rfc_256 ? "yes" : "no");

    std::printf("== HMAC-SHA-384\n");
    std::vector<hash_call> log384;
    const hmac_trace u = hmac_steps(traced<sha384>(log384), sha384::block_size, key, msg);
    std::printf("K0: %zu bytes\n", u.k0.size());
    for (int i = 0; i < 2; ++i)
        std::printf("%s hash: input %zu bytes, %d compressions\n", names[i],
                    log384[i].input_len, log384[i].compressions);
    std::printf("tag: %s\n", hex(u.tag).c_str());
    std::printf("RFC 4231 TC2 HMAC-SHA-384 match: %s\n", hex(u.tag) == rfc_384 ? "yes" : "no");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra steps.cpp -o steps && ./steps
# -> == HMAC-SHA-256, key 4 bytes, data 28 bytes
# -> K0
# ->    0: 4a 65 66 65 00 00 00 00 00 00 00 00 00 00 00 00
# ->   16: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# ->   32: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# ->   48: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> K0 ^ ipad
# ->    0: 7c 53 50 53 36 36 36 36 36 36 36 36 36 36 36 36
# ->   16: 36 36 36 36 36 36 36 36 36 36 36 36 36 36 36 36
# ->   32: 36 36 36 36 36 36 36 36 36 36 36 36 36 36 36 36
# ->   48: 36 36 36 36 36 36 36 36 36 36 36 36 36 36 36 36
# -> K0 ^ opad
# ->    0: 16 39 3a 39 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c
# ->   16: 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c
# ->   32: 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c
# ->   48: 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c 5c
# -> inner hash: input 92 bytes, 2 compressions
# ->   chain after block 0: 655da7fa cc434b37 5a1cd5cb 0692ee0e a47a23d3 4c3af449 dba21ae2 78c7500c
# ->   inner digest: a2e485863d27f9d864ac8d802432a1ed477d8c4c6f349d16d4e7e917c629cad7
# -> outer hash: input 96 bytes, 2 compressions
# ->   chain after block 0: 0eafe3d5 13412e6c 6a6a2feb 2d375acc 51a4fd47 6db095e8 23bfa18a 52f141d5
# ->   tag: 5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843
# -> RFC 4231 TC2 HMAC-SHA-256 match: yes
# -> == HMAC-SHA-384
# -> K0: 128 bytes
# -> inner hash: input 156 bytes, 2 compressions
# -> outer hash: input 176 bytes, 2 compressions
# -> tag: af45d2e376484031617f78d2b58a6b1b9c7ef464f5a01b47e42ec3736322445e8e2240ca5e69e2c78b3239ecfab21649
# -> RFC 4231 TC2 HMAC-SHA-384 match: yes
printf '%s' 'what do ya want for nothing?' | openssl mac -digest SHA256 -macopt key:Jefe HMAC
# -> 5BDCC146BF60754E6A042426089575C75A003F089D2739839DEC58B964EC3843
printf '%s' 'what do ya want for nothing?' | openssl mac -digest SHA384 -macopt key:Jefe HMAC
# -> AF45D2E376484031617F78D2B58A6B1B9C7EF464F5A01B47E42EC3736322445E8E2240CA5E69E2C78B3239ECFAB21649
```

</details>

Bảng dưới đọc 64 byte của $K_0$ và hai block khóa:

<div align="center">

| Offset | Độ dài | $K_0$ | $K_0 \oplus \mathrm{ipad}$ | $K_0 \oplus \mathrm{opad}$ | Ý nghĩa |
|---:|---:|:---|:---|:---|:---|
| 0 | 4 | `4a 65 66 65` | `7c 53 50 53` | `16 39 3a 39` | Khóa `Jefe`. Ví dụ `4a` XOR `36` = `7c`, `4a` XOR `5c` = `16` |
| 4 | 60 | `00` | `36` | `5c` | Byte đệm. `00` XOR một byte thì giữ nguyên byte đó |

</div>

- **Lần băm trong nhận 92 byte và gọi hàm nén 2 lần.** 92 = 64 + 28. Thêm ít nhất 9 byte padding thì được 101 byte, vừa trong 2 block 64 byte.
- **Lần băm ngoài nhận 96 byte**, gồm 64 byte block khóa và 32 byte inner digest. 96 + 9 = 105 byte, cũng vừa 2 block. Cả HMAC tốn 4 lần nén.
- **Hai dòng `chain after block 0` chỉ phụ thuộc khóa**, vì block 0 của mỗi lần băm là block khóa, chưa có byte nào của message. Đó là $k_2$ và $k_1$ của hình ở mục 3.2.
- **HMAC-SHA-384 cũng tốn 4 lần nén.** Block dài 128 byte, nên $K_0$ dài 128 byte. Lần băm trong nhận 128 + 28 = 156 byte, lần băm ngoài nhận 128 + 48 = 176 byte. Padding của SHA-384 tối thiểu 17 byte, nên 173 byte và 193 byte đều vừa 2 block 128 byte.
- **Ba nguồn cho cùng tag.** `openssl mac` in hex chữ hoa, còn chương trình in chữ thường.

## 4. Vector kiểm thử

### 4.1. Vector của RFC 2202 và RFC 4231

Hai RFC cho vector chuẩn của HMAC. [RFC 2202 mục 3](https://www.rfc-editor.org/rfc/rfc2202#section-3) có 7 ca cho HMAC-SHA-1. [RFC 4231 mục 4](https://www.rfc-editor.org/rfc/rfc4231#section-4) có 7 ca, mỗi ca cho cả HMAC-SHA-224, -256, -384 và -512. Ca 5 cắt tag, chỉ giữ các bit bên trái: 96 bit trong RFC 2202, 128 bit trong RFC 4231 ([RFC 2202 mục 1](https://www.rfc-editor.org/rfc/rfc2202#section-1), [RFC 4231 mục 4.6](https://www.rfc-editor.org/rfc/rfc4231#section-4.6)). Ca 6 và 7 dùng khóa dài hơn block. Khóa đó dài 80 byte trong RFC 2202, và 131 byte trong RFC 4231, dài hơn cả block 128 byte của SHA-384 và SHA-512.

Chương trình dưới đây đọc thẳng hai file RFC và chạy mọi ca với `code/hmac.hpp`. Sau đó nó chạy sáu bản cài có lỗi, mỗi bản sai đúng một quy tắc của mục 3. Cuối cùng nó so từng bản với `HMAC()` của OpenSSL, trên mọi độ dài khóa từ 0 tới 300 byte và sáu độ dài message: 0, 1, 55, 56, 64 và 200 byte. Mỗi độ dài khóa dùng một khóa giả ngẫu nhiên, sinh từ seed cố định. Thư viện không có SHA-224, nên các ca HMAC-SHA-224 bị bỏ qua. Văn bản RFC 2202 mục 3 in lặp phần cuối của ca 5 cùng cả ca 6 và ca 7, nên chương trình kiểm các bản lặp trùng nhau rồi bỏ chúng.

<details>
<summary>Code</summary>

```cpp
// Runs code/hmac.hpp against every HMAC-SHA-1 vector of RFC 2202 section 3 and
// every HMAC-SHA-256/384/512 vector of RFC 4231 section 4, parsed from the RFC
// texts; shows which vectors catch six one-rule bugs; then compares the correct
// code and each bug with OpenSSL's HMAC() for key lengths 0..300. Build and run:
//   curl -s -O https://www.rfc-editor.org/rfc/rfc2202.txt
//   curl -s -O https://www.rfc-editor.org/rfc/rfc4231.txt
//   g++ -std=c++17 -O2 -Wall -Wextra vectors.cpp -o vectors -lcrypto && ./vectors

#include "../sha/sha1/code/sha1.hpp"
#include "../sha/sha256/code/sha256.hpp"
#include "../sha/sha384/code/sha384.hpp"
#include "code/hmac.hpp"

#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <random>
#include <regex>
#include <string>

struct hash_info {
    const char* name;
    hash_func h;
    std::size_t block_size;
    const EVP_MD* (*evp)();
};

const hash_info hashes[] = {
    {"SHA-1", hash_of<sha1>(), sha1::block_size, EVP_sha1},
    {"SHA-256", hash_of<sha256>(), sha256::block_size, EVP_sha256},
    {"SHA-384", hash_of<sha384>(), sha384::block_size, EVP_sha384},
    {"SHA-512", hash_of<sha512>(), sha512::block_size, EVP_sha512},
};

// ---- the correct HMAC is hmac() from code/hmac.hpp; each bug breaks one rule

using hmac_fn = bytes (*)(const hash_func&, std::size_t, const bytes&, const bytes&);

// H((K0 ^ out_pad) || H((K0 ^ in_pad) || msg)) for a K0 built by the caller.
bytes tag_from_k0(const hash_func& h, const bytes& k0, std::uint8_t in_pad, std::uint8_t out_pad,
                  const bytes& msg) {
    bytes inner = key_block(k0, in_pad);
    inner.insert(inner.end(), msg.begin(), msg.end());
    const bytes d = h(inner);
    bytes outer = key_block(k0, out_pad);
    outer.insert(outer.end(), d.begin(), d.end());
    return h(outer);
}

// a. B = 64 for every hash (SHA-384 and SHA-512 have B = 128).
bytes bug_a(const hash_func& h, std::size_t, const bytes& key, const bytes& msg) {
    return hmac(h, 64, key, msg);
}

// b. A key longer than B is cut to B bytes instead of hashed.
bytes bug_b(const hash_func& h, std::size_t b, const bytes& key, const bytes& msg) {
    bytes k0(key.begin(), key.begin() + std::min(key.size(), b));
    k0.resize(b, 0x00);
    return tag_from_k0(h, k0, ipad, opad, msg);
}

// c. ipad and opad swapped.
bytes bug_c(const hash_func& h, std::size_t b, const bytes& key, const bytes& msg) {
    return tag_from_k0(h, hmac_k0(h, b, key), opad, ipad, msg);
}

// d. The zeros go before the key instead of after it.
bytes bug_d(const hash_func& h, std::size_t b, const bytes& key, const bytes& msg) {
    const bytes k = key.size() > b ? h(key) : key;
    bytes k0(b - k.size(), 0x00);
    k0.insert(k0.end(), k.begin(), k.end());
    return tag_from_k0(h, k0, ipad, opad, msg);
}

// e. The key is hashed when its length is >= B instead of > B.
bytes bug_e(const hash_func& h, std::size_t b, const bytes& key, const bytes& msg) {
    bytes k0 = key.size() >= b ? h(key) : key;
    k0.resize(b, 0x00);
    return tag_from_k0(h, k0, ipad, opad, msg);
}

// f. The key is taken as a C string, so it ends at its first 0x00 byte.
bytes bug_f(const hash_func& h, std::size_t b, const bytes& key, const bytes& msg) {
    return hmac(h, b, bytes(key.begin(), std::find(key.begin(), key.end(), 0x00)), msg);
}

const std::pair<const char*, hmac_fn> variants[] = {
    {"correct", hmac}, {"a B=64", bug_a},     {"b cut key", bug_b}, {"c pads swap", bug_c},
    {"d zeros left", bug_d}, {"e hash K>=B", bug_e}, {"f C-string key", bug_f},
};

// ---- parsing the RFC texts

void check(bool ok, const std::string& what) {
    if (!ok) {
        std::printf("parse error: %s\n", what.c_str());
        std::exit(1);
    }
}

bytes from_hex(const std::string& s) {
    bytes out;
    for (std::size_t i = 0; i + 1 < s.size(); i += 2)
        out.push_back(std::stoul(s.substr(i, 2), nullptr, 16));
    return out;
}

// The lines from the one starting with `first` up to the one starting with `last`.
std::vector<std::string> section(const char* file, const std::string& first, const std::string& last) {
    std::ifstream in(file);
    check(in.good(), std::string("cannot open ") + file);
    std::vector<std::string> lines;
    bool inside = false;
    for (std::string line; std::getline(in, line);) {
        if (line.rfind(first, 0) == 0)
            inside = true;
        else if (line.rfind(last, 0) == 0)
            break;
        if (inside)
            lines.push_back(line);
    }
    return lines;
}

struct test_case {
    int number;
    bytes key, data;
    std::vector<bytes> expected;  // full and truncated digests, compared as prefixes
};

// RFC 2202 values: 0x<hex>, 0x<byte> repeated <n> times, or "<text>".
bytes rfc2202_value(const std::string& v) {
    std::smatch m;
    if (std::regex_match(v, m, std::regex("0x([0-9a-f]{2}) repeated (\\d+) times")))
        return bytes(std::stoul(m[2]), std::stoul(m[1], nullptr, 16));
    if (v.rfind("0x", 0) == 0)
        return from_hex(v.substr(2));
    return bytes(v.begin() + 1, v.end() - 1);
}

// RFC 2202 section 3 prints cases 5-7 a second time, with a stray tail of
// case 5 in front. A field that is already set starts a new record, so the
// stray lines form a record without test_case.
std::vector<test_case> parse_rfc2202() {
    using record = std::map<std::string, std::string>;
    const auto lines = section("rfc2202.txt", "3. Test Cases for HMAC-SHA-1", "4. ");
    const std::regex field_re("([a-z0-9_-]+) += +(.*\\S) *");
    std::vector<record> records;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        std::smatch m;
        if (!std::regex_match(lines[i], m, field_re))
            continue;
        const std::string name = m[1];
        std::string value = m[2];
        while (value[0] == '"' && (value.size() == 1 || value.back() != '"')) {
            const std::string next = lines.at(++i);
            value += " " + next.substr(next.find_first_not_of(' '));
        }
        if (name == "test_case" || records.empty() || records.back().count(name))
            records.push_back({});
        records.back()[name] = value;
    }

    std::map<int, record> cases;
    std::vector<int> repeated;
    for (const auto& r : records) {
        if (!r.count("test_case")) {
            std::string fields;
            for (const auto& [name, value] : r)
                fields += " " + name;
            for (const auto& [n, c] : cases)
                if (std::all_of(r.begin(), r.end(),
                                [&](const auto& f) { return c.count(f.first) && c.at(f.first) == f.second; }))
                    std::printf("rfc2202: stray lines%s equal case %d, dropped\n", fields.c_str(), n);
            continue;
        }
        const int n = std::stoi(r.at("test_case"));
        if (cases.count(n)) {
            check(cases[n] == r, "two different copies of case " + std::to_string(n));
            repeated.push_back(n);
        } else {
            cases[n] = r;
        }
    }
    std::string list;
    for (int n : repeated)
        list += " " + std::to_string(n);
    std::printf("rfc2202: %zu cases; printed twice, copies equal:%s\n", cases.size(), list.c_str());

    std::vector<test_case> out;
    for (auto& [n, r] : cases) {
        test_case t{n, rfc2202_value(r["key"]), rfc2202_value(r["data"]), {rfc2202_value(r["digest"])}};
        if (r.count("digest-96"))
            t.expected.push_back(rfc2202_value(r["digest-96"]));
        check(t.key.size() == std::stoul(r["key_len"]), "key_len of case " + std::to_string(n));
        check(t.data.size() == std::stoul(r["data_len"]), "data_len of case " + std::to_string(n));
        out.push_back(t);
    }
    return out;
}

// RFC 4231 section 4: hex over several lines, comments in parentheses, and
// no "=" after "Key" in test case 3. Returns name -> cases, name being Key,
// Data or HMAC-SHA-nnn.
std::map<std::string, std::map<int, bytes>> parse_rfc4231() {
    const auto lines = section("rfc4231.txt", "4.2.  Test Case 1", "5.  ");
    const std::regex case_re("4\\.\\d+\\.  Test Case (\\d+)");
    const std::regex field_re("   (Key|Data|HMAC-SHA-\\d+)( +=)? +([0-9a-f]+) *(\\(.*\\))?");
    const std::regex more_re(" +([0-9a-f]+) *(\\(.*\\))?");
    const std::regex count_re("\\((\\d+) bytes\\)");
    std::map<std::string, std::map<int, bytes>> fields;
    int number = 0;
    bytes* open = nullptr;
    for (const auto& line : lines) {
        std::smatch m, c;
        std::string comment;
        if (std::regex_match(line, m, case_re)) {
            number = std::stoi(m[1]);
            open = nullptr;
            continue;
        }
        if (std::regex_match(line, m, field_re)) {
            open = &fields[m[1]][number];
            const bytes b = from_hex(m[3]);
            open->insert(open->end(), b.begin(), b.end());
            comment = m[4];
        } else if (open && std::regex_match(line, m, more_re)) {
            const bytes b = from_hex(m[1]);
            open->insert(open->end(), b.begin(), b.end());
            comment = m[2];
        } else {
            open = nullptr;
        }
        if (std::regex_search(comment, c, count_re))
            check(open->size() == std::stoul(c[1]), "byte count in case " + std::to_string(number));
    }
    return fields;
}

// ---- checks

bool passes(const hash_info& hi, const test_case& t, hmac_fn f) {
    const bytes tag = f(hi.h, hi.block_size, t.key, t.data);
    for (const auto& e : t.expected)
        if (tag.size() < e.size() || !tags_equal(bytes(tag.begin(), tag.begin() + e.size()), e))
            return false;
    return true;
}

// Key lengths 3,4,5,9 as "3-5,9".
std::string ranges(const std::vector<bool>& set) {
    std::string out;
    for (std::size_t i = 0; i < set.size(); ++i) {
        if (!set[i])
            continue;
        std::size_t j = i;
        while (j + 1 < set.size() && set[j + 1])
            ++j;
        out += (out.empty() ? "" : ",") + std::to_string(i) + (j > i ? "-" + std::to_string(j) : "");
        i = j;
    }
    return out.empty() ? "none" : out;
}

// One matrix row: a label, then one column per hash.
void print_row(const std::string& label, const std::vector<std::string>& cells) {
    std::string line = label;
    line.resize(18, ' ');
    for (const auto& c : cells)
        line += " " + c + std::string(c.size() < 13 ? 13 - c.size() : 0, ' ');
    std::printf("%s\n", line.substr(0, line.find_last_not_of(' ') + 1).c_str());
}

const std::vector<std::string> hash_names = {"SHA-1", "SHA-256", "SHA-384", "SHA-512"};

int main() {
    // Part 1: the RFC vectors. vectors[i] belongs to hashes[i].
    std::vector<test_case> vectors[4];
    vectors[0] = parse_rfc2202();
    auto f4231 = parse_rfc4231();
    std::printf("rfc4231: %zu cases; HMAC-SHA-224 skipped (no sha224 class)\n", f4231["Key"].size());
    for (int i = 1; i < 4; ++i)
        for (const auto& [n, key] : f4231["Key"])
            vectors[i].push_back({n, key, f4231["Data"][n], {f4231[std::string("HMAC-") + hashes[i].name][n]}});

    int total = 0, passed = 0;
    for (int i = 0; i < 4; ++i)
        for (const auto& t : vectors[i]) {
            std::string compared;
            for (const auto& e : t.expected)
                compared += (compared.empty() ? "" : "+") + std::to_string(e.size());
            const bool ok = passes(hashes[i], t, hmac);
            std::printf("%-7s case %d  key %3zu  data %3zu  compared %-5s  %s\n", hashes[i].name, t.number,
                        t.key.size(), t.data.size(), compared.c_str(), ok ? "pass" : "FAIL");
            ++total;
            passed += ok;
        }
    std::printf("total: %d of %d pass\n\n", passed, total);

    // Part 2: which RFC cases each bug fails.
    print_row("failing RFC cases", hash_names);
    for (std::size_t v = 1; v < std::size(variants); ++v) {
        std::vector<std::string> cells;
        for (int i = 0; i < 4; ++i) {
            std::vector<bool> failing(8, false);
            for (const auto& t : vectors[i])
                failing[t.number] = !passes(hashes[i], t, variants[v].second);
            cells.push_back(ranges(failing));
        }
        print_row(variants[v].first, cells);
    }

    // Part 3: differential test against OpenSSL HMAC(), one fresh
    // pseudo-random key per key length.
    std::mt19937 rng(1);
    std::vector<bytes> keys(301);
    std::vector<bool> has_zero(301);
    for (std::size_t k = 0; k <= 300; ++k) {
        for (std::size_t j = 0; j < k; ++j)
            keys[k].push_back(rng() & 0xff);
        has_zero[k] = std::count(keys[k].begin(), keys[k].end(), 0x00) > 0;
    }
    bytes msg_pool(200);
    for (auto& b : msg_pool)
        b = rng() & 0xff;
    const std::size_t msg_lens[] = {0, 1, 55, 56, 64, 200};
    std::printf("\nvs OpenSSL HMAC(): 301 key lengths (0-300) x 6 message lengths (0,1,55,56,64,200)"
                " = %zu tags per hash\n", 301 * std::size(msg_lens));

    std::vector<bool> bad[std::size(variants)][4];
    int mismatches[std::size(variants)][4] = {};
    for (int i = 0; i < 4; ++i) {
        for (auto& v : bad)
            v[i].assign(301, false);
        for (std::size_t k = 0; k <= 300; ++k)
            for (std::size_t m : msg_lens) {
                const bytes msg(msg_pool.begin(), msg_pool.begin() + m);
                unsigned char out[EVP_MAX_MD_SIZE];
                unsigned int out_len = 0;
                check(HMAC(hashes[i].evp(), keys[k].data(), int(k), msg_pool.data(), m, out, &out_len) != nullptr,
                      "OpenSSL HMAC failed");
                const bytes ref(out, out + out_len);
                for (std::size_t v = 0; v < std::size(variants); ++v)
                    if (variants[v].second(hashes[i].h, hashes[i].block_size, keys[k], msg) != ref) {
                        ++mismatches[v][i];
                        bad[v][i][k] = true;
                    }
            }
    }
    print_row("mismatches", hash_names);
    for (std::size_t v = 0; v < std::size(variants); ++v) {
        std::vector<std::string> cells;
        for (int i = 0; i < 4; ++i)
            cells.push_back(std::to_string(mismatches[v][i]));
        print_row(variants[v].first, cells);
    }
    print_row("key lengths", hash_names);
    for (std::size_t v = 0; v + 1 < std::size(variants); ++v) {
        std::vector<std::string> cells;
        for (int i = 0; i < 4; ++i)
            cells.push_back(ranges(bad[v][i]));
        print_row(variants[v].first, cells);
    }
    const auto zero_keys = std::count(has_zero.begin(), has_zero.end(), true);
    const bool same = std::all_of(std::begin(bad[6]), std::end(bad[6]), [&](const auto& b) { return b == has_zero; });
    std::printf("f C-string key     the %ld keys that hold a 0x00 byte (shortest: %ld bytes), all hashes: %s\n",
                long(zero_keys), long(std::find(has_zero.begin(), has_zero.end(), true) - has_zero.begin()),
                same ? "yes" : "NO");
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://www.rfc-editor.org/rfc/rfc2202.txt
curl -s -O https://www.rfc-editor.org/rfc/rfc4231.txt
g++ -std=c++17 -O2 -Wall -Wextra vectors.cpp -o vectors -lcrypto && ./vectors
# -> rfc2202: stray lines data_len digest digest-96 equal case 5, dropped
# -> rfc2202: 7 cases; printed twice, copies equal: 6 7
# -> rfc4231: 7 cases; HMAC-SHA-224 skipped (no sha224 class)
# -> SHA-1   case 1  key  20  data   8  compared 20     pass
# -> SHA-1   case 2  key   4  data  28  compared 20     pass
# -> SHA-1   case 3  key  20  data  50  compared 20     pass
# -> SHA-1   case 4  key  25  data  50  compared 20     pass
# -> SHA-1   case 5  key  20  data  20  compared 20+12  pass
# -> SHA-1   case 6  key  80  data  54  compared 20     pass
# -> SHA-1   case 7  key  80  data  73  compared 20     pass
# -> SHA-256 case 1  key  20  data   8  compared 32     pass
# -> SHA-256 case 2  key   4  data  28  compared 32     pass
# -> SHA-256 case 3  key  20  data  50  compared 32     pass
# -> SHA-256 case 4  key  25  data  50  compared 32     pass
# -> SHA-256 case 5  key  20  data  20  compared 16     pass
# -> SHA-256 case 6  key 131  data  54  compared 32     pass
# -> SHA-256 case 7  key 131  data 152  compared 32     pass
# -> SHA-384 case 1  key  20  data   8  compared 48     pass
# -> SHA-384 case 2  key   4  data  28  compared 48     pass
# -> SHA-384 case 3  key  20  data  50  compared 48     pass
# -> SHA-384 case 4  key  25  data  50  compared 48     pass
# -> SHA-384 case 5  key  20  data  20  compared 16     pass
# -> SHA-384 case 6  key 131  data  54  compared 48     pass
# -> SHA-384 case 7  key 131  data 152  compared 48     pass
# -> SHA-512 case 1  key  20  data   8  compared 64     pass
# -> SHA-512 case 2  key   4  data  28  compared 64     pass
# -> SHA-512 case 3  key  20  data  50  compared 64     pass
# -> SHA-512 case 4  key  25  data  50  compared 64     pass
# -> SHA-512 case 5  key  20  data  20  compared 16     pass
# -> SHA-512 case 6  key 131  data  54  compared 64     pass
# -> SHA-512 case 7  key 131  data 152  compared 64     pass
# -> total: 28 of 28 pass
# ->
# -> failing RFC cases  SHA-1         SHA-256       SHA-384       SHA-512
# -> a B=64             none          none          1-7           1-7
# -> b cut key          6-7           6-7           6-7           6-7
# -> c pads swap        1-7           1-7           1-7           1-7
# -> d zeros left       1-7           1-7           1-7           1-7
# -> e hash K>=B        none          none          none          none
# -> f C-string key     none          none          none          none
# ->
# -> vs OpenSSL HMAC(): 301 key lengths (0-300) x 6 message lengths (0,1,55,56,64,200) = 1806 tags per hash
# -> mismatches         SHA-1         SHA-256       SHA-384       SHA-512
# -> correct            0             0             0             0
# -> a B=64             0             0             1806          1806
# -> b cut key          1416          1416          1032          1032
# -> c pads swap        1806          1806          1806          1806
# -> d zeros left       1794          1794          1794          1794
# -> e hash K>=B        6             6             6             6
# -> f C-string key     750           750           750           750
# -> key lengths        SHA-1         SHA-256       SHA-384       SHA-512
# -> correct            none          none          none          none
# -> a B=64             none          none          0-300         0-300
# -> b cut key          65-300        65-300        129-300       129-300
# -> c pads swap        0-300         0-300         0-300         0-300
# -> d zeros left       1-63,65-300   1-63,65-300   1-127,129-300 1-127,129-300
# -> e hash K>=B        64            64            128           128
# -> f C-string key     the 125 keys that hold a 0x00 byte (shortest: 27 bytes), all hashes: yes
```

</details>

Cả 28 ca đều qua. Ca 5 của RFC 2202 ghi `compared 20+12`: chương trình so cả digest đầy đủ lẫn 12 byte bên trái mà RFC ghi riêng. Ca 7 của RFC 4231 có dữ liệu 152 byte, dài hơn một block của mọi hàm băm trong bảng.

### 4.2. Lỗi cài đặt

Bảng dưới tóm tắt sáu bản lỗi trong Output trên. Cột cuối là các độ dài khóa mà bản lỗi cho tag khác OpenSSL, với HMAC-SHA-256:

<div align="center">

| Bản lỗi | Quy tắc bị sai | Ca RFC bắt được | Độ dài khóa cho tag sai, SHA-256 |
|:---|:---|:---|:---|
| a | $B$ = 64 cho cả SHA-384 và SHA-512 | Mọi ca của SHA-384 và SHA-512 | Không có, vì $B$ của SHA-256 đúng là 64 |
| b | Khóa dài hơn $B$ bị cắt thay vì băm | Ca 6, 7 | 65 tới 300 |
| c | Đổi chỗ ipad và opad | Mọi ca | Mọi độ dài |
| d | Đệm `00` vào bên trái khóa | Mọi ca | Mọi độ dài trừ 0 và 64 |
| e | Băm khóa khi dài từ $B$ byte (`>=` thay vì `>`) | Không ca nào | Đúng 64 |
| f | Đọc khóa như chuỗi C, dừng ở byte `00` đầu tiên | Không ca nào | Mọi khóa chứa byte `00` |

</div>

- **Bản e và f qua cả 28 ca.** Khóa của RFC 2202 dài 20, 4, 20, 25, 20, 80 và 80 byte. Khóa của RFC 4231 dài 20, 4, 20, 25, 20, 131 và 131 byte. Không khóa nào dài đúng 64 hay 128 byte, và không khóa nào chứa byte `00`.
- **Phép so với OpenSSL bắt được cả hai.** Bản e chỉ sai ở đúng một độ dài khóa: 64 với SHA-1 và SHA-256, 128 với SHA-384 và SHA-512. Đó là 6 tag mỗi hàm băm, một độ dài khóa nhân sáu message. Bản f sai 750 tag, tức 125 khóa chứa byte `00` nhân sáu message. Một khóa giả ngẫu nhiên dài $k$ byte chứa ít nhất một byte `00` với xác suất $1 - (255/256)^{k}$. Cộng xác suất đó cho $k$ từ 0 tới 300 được 123.8 khóa, gần với 125 (lệnh ở cuối danh sách này).
- **Bản b sai từ khóa 65 byte.** Với SHA-256 có 300 - 64 = 236 độ dài khóa bị cắt, nên 236 × 6 = 1416 tag sai. Với SHA-384, (300 - 128) × 6 = 1032.
- **Bản d đúng ở hai độ dài.** Khóa rỗng cho $K_0$ toàn `00` dù đệm bên nào, và khóa dài đúng $B$ byte thì không cần đệm. Vì vậy có 1806 - 2 × 6 = 1794 tag sai.
- **Bản a không sai với SHA-1 và SHA-256**, vì block của chúng đúng là 64 byte. [RFC 2104 mục 2](https://www.rfc-editor.org/rfc/rfc2104#section-2) ghi $B$ = 64 cho mọi hàm băm nó xét, nên con số này dễ bị chép nhầm sang SHA-384.

Lệnh dưới đây tính số khóa chứa byte `00` mong đợi ở bản f:

<details>
<summary>Output</summary>

```bash
python3 -c "print(round(sum(1 - (255/256)**k for k in range(301)), 1))"
# -> 123.8
```

</details>

> Vector chuẩn chỉ phủ vài độ dài khóa. Một bản cài HMAC mới phải được so với một bản cài độc lập trên mọi độ dài khóa quanh $B$: 0, $B - 1$, $B$, $B + 1$ và vài khóa dài hơn $B$ nhiều byte, kể cả khóa chứa byte `00`.

## 5. Tính chất của khóa

Tag chỉ phụ thuộc khóa qua $K_0$. Hai khóa cho cùng $K_0$ thì cho cùng tag với mọi message, và quy tắc ở mục 3.1 tạo ra nhiều cặp như vậy. Chương trình dưới đây tính các cặp đó bằng `code/hmac.hpp` và bằng `HMAC()` của OpenSSL. Message của các ca 1 tới 4 là chuỗi `message`. Mỗi tag chỉ in 8 byte đầu, còn phép so dùng cả tag. Ca 5 tính PBKDF2 của hai mật khẩu bằng `PKCS5_PBKDF2_HMAC()` của OpenSSL. Ca 6 dùng hai file PDF của SHAttered làm khóa, tải như ở [sha1.md](../sha/sha1/sha1.md) mục 8.1.

<details>
<summary>Code</summary>

```cpp
// Pairs of different HMAC keys that give the same tag, and where that stops:
// FIPS 198-1 section 4 steps 1-3 turn every key into one block K0, and the
// tag depends on the key only through K0. Each pair is computed with
// code/hmac.hpp and with OpenSSL's HMAC(), an independent implementation;
// case 5 shows the same effect on PBKDF2-HMAC-SHA-1 passwords, and case 6
// uses the two SHAttered PDFs (one SHA-1 collision) as HMAC keys.
// Download, build and run:
//   curl -s -O https://raw.githubusercontent.com/cr-marcstevens/sha1collisiondetection/a06f1adbe5522f3c939cd6a3f13d5ec7f4c1a988/test/shattered-1.pdf
//   curl -s -O https://raw.githubusercontent.com/cr-marcstevens/sha1collisiondetection/a06f1adbe5522f3c939cd6a3f13d5ec7f4c1a988/test/shattered-2.pdf
//   g++ -std=c++17 -O2 -Wall -Wextra keys.cpp -o keys -lcrypto && ./keys

#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#include "../sha/sha1/code/sha1.hpp"
#include "../sha/sha256/code/sha256.hpp"
#include "../sha/sha384/code/sha384.hpp"
#include "code/hmac.hpp"

static bytes str(const std::string& s) { return bytes(s.begin(), s.end()); }

static bytes read_file(const char* path) {
    std::ifstream f(path, std::ios::binary);
    return bytes(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

static bytes cat(bytes a, const bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

// Key bytes 00 01 02 ... (n-1) mod 256.
static bytes counting_key(std::size_t n) {
    bytes k(n);
    for (std::size_t i = 0; i < n; ++i)
        k[i] = static_cast<std::uint8_t>(i);
    return k;
}

static std::string hex(const bytes& b, std::size_t n) {
    std::string s;
    char buf[3];
    for (std::size_t i = 0; i < n && i < b.size(); ++i) {
        std::snprintf(buf, sizeof buf, "%02x", b[i]);
        s += buf;
    }
    return s;
}

static bytes openssl_hmac(const EVP_MD* md, const bytes& key, const bytes& msg) {
    static const unsigned char no_key = 0;  // HMAC() wants a non-NULL key, even of length 0
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    if (!HMAC(md, key.empty() ? &no_key : key.data(), static_cast<int>(key.size()), msg.data(),
              msg.size(), out, &len))
        return {};
    return bytes(out, out + len);
}

static bool all_ok = true;

// Prints one key pair: whether K0 is the same, then the first 8 bytes of
// both tags from each implementation. 8 bytes (64 bits) are enough to tell
// these tags apart by eye; the verdict compares the full tags.
template <class Hash>
static void compare(const char* label, const EVP_MD* md, const char* name_a, const bytes& a,
                    const char* name_b, const bytes& b) {
    const bytes msg = str("message");
    const hash_func h = hash_of<Hash>();
    const std::size_t block = Hash::block_size;
    const bytes own_a = hmac(h, block, a, msg), own_b = hmac(h, block, b, msg);
    const bytes ssl_a = openssl_hmac(md, a, msg), ssl_b = openssl_hmac(md, b, msg);
    const bool k0_same = hmac_k0(h, block, a) == hmac_k0(h, block, b);
    std::printf("%s, B = %zu\n", label, block);
    std::printf("  key a = %s (%zu bytes), key b = %s (%zu bytes)\n", name_a, a.size(), name_b,
                b.size());
    std::printf("  K0(a) vs K0(b): %s\n", k0_same ? "same" : "different");
    std::printf("  own     %s.. %s.. %s\n", hex(own_a, 8).c_str(), hex(own_b, 8).c_str(),
                tags_equal(own_a, own_b) ? "same" : "different");
    std::printf("  openssl %s.. %s.. %s\n", hex(ssl_a, 8).c_str(), hex(ssl_b, 8).c_str(),
                tags_equal(ssl_a, ssl_b) ? "same" : "different");
    all_ok = all_ok && own_a == ssl_a && own_b == ssl_b &&
             k0_same == tags_equal(own_a, own_b);
}

int main() {
    const EVP_MD* s256 = EVP_sha256();
    const bytes jefe = str("Jefe");
    compare<sha256>("case 1a: HMAC-SHA-256", s256, "\"Jefe\"", jefe, "\"Jefe\" 00",
                    cat(jefe, {0}));
    compare<sha256>("case 1b: HMAC-SHA-256", s256, "\"Jefe\"", jefe, "\"Jefe\" 00 00",
                    cat(jefe, {0, 0}));
    compare<sha256>("case 2: HMAC-SHA-256", s256, "empty", bytes{}, "64 x 00", bytes(64, 0));

    const bytes k63 = counting_key(63), k64 = counting_key(64);
    compare<sha256>("case 3a: HMAC-SHA-256", s256, "K = bytes 00..3e", k63, "K 00",
                    cat(k63, {0}));
    compare<sha256>("case 3b: HMAC-SHA-256", s256, "K = bytes 00..3f", k64, "K 00",
                    cat(k64, {0}));

    const bytes k100 = counting_key(100), k200 = counting_key(200);
    compare<sha256>("case 4a: HMAC-SHA-256", s256, "K = bytes 00..63", k100, "SHA-256(K)",
                    hash_of<sha256>()(k100));
    compare<sha384>("case 4b: HMAC-SHA-384", EVP_sha384(), "K = bytes 00..c7", k200,
                    "SHA-384(K)", hash_of<sha384>()(k200));

    // PBKDF2 (RFC 8018 section 5.2) uses the password as the HMAC key.
    const std::string long_pw = "plnlrtfpijpuhqylxbgqiiyipieyxvfsavzgxbbcfusqkozwpngsyejqlmjsytrmd";
    const std::string short_pw = "eBkXQTfuBqp'cTcar&g*";
    const bytes digest = hash_of<sha1>()(str(long_pw));
    std::printf("case 5: PBKDF2-HMAC-SHA-1, salt \"salt\", 1000 iterations, 32-byte output\n");
    std::printf("  long  password (%zu bytes) %s\n", long_pw.size(), long_pw.c_str());
    std::printf("  short password (%zu bytes) %s\n", short_pw.size(), short_pw.c_str());
    std::printf("  SHA-1(long) = %s\n", hex(digest, digest.size()).c_str());
    std::printf("  short bytes = %s\n", hex(str(short_pw), short_pw.size()).c_str());
    std::printf("  SHA-1(long) == short: %s\n", digest == str(short_pw) ? "yes" : "no");
    unsigned char dk_long[32], dk_short[32];
    const unsigned char salt[] = {'s', 'a', 'l', 't'};
    const bool ran =
        PKCS5_PBKDF2_HMAC(long_pw.data(), static_cast<int>(long_pw.size()), salt, sizeof salt,
                          1000, EVP_sha1(), 32, dk_long) == 1 &&
        PKCS5_PBKDF2_HMAC(short_pw.data(), static_cast<int>(short_pw.size()), salt, sizeof salt,
                          1000, EVP_sha1(), 32, dk_short) == 1;
    const bytes dk_a(dk_long, dk_long + 32), dk_b(dk_short, dk_short + 32);
    std::printf("  DK(long)  = %s\n", hex(dk_a, 32).c_str());
    std::printf("  DK(short) = %s\n", hex(dk_b, 32).c_str());
    std::printf("  DK(long) == DK(short): %s\n", ran && dk_a == dk_b ? "yes" : "no");

    // Two different keys longer than B with the same SHA-1 hash, so the same
    // HMAC-SHA-1 K0; their SHA-256 hashes differ.
    const bytes pdf1 = read_file("shattered-1.pdf"), pdf2 = read_file("shattered-2.pdf");
    if (pdf1.empty() || pdf2.empty()) {
        std::printf("shattered-1.pdf or shattered-2.pdf missing\n");
        return 1;
    }
    std::size_t differ = 0;
    for (std::size_t i = 0; i < pdf1.size() && i < pdf2.size(); ++i)
        differ += pdf1[i] != pdf2[i];
    const bytes sha1_1 = hash_of<sha1>()(pdf1), sha1_2 = hash_of<sha1>()(pdf2);
    const bytes sha256_1 = hash_of<sha256>()(pdf1), sha256_2 = hash_of<sha256>()(pdf2);
    std::printf("case 6: SHAttered PDFs, %zu and %zu bytes, %zu bytes differ\n", pdf1.size(),
                pdf2.size(), differ);
    std::printf("  SHA-1   %s %s %s\n", hex(sha1_1, 20).c_str(), hex(sha1_2, 20).c_str(),
                sha1_1 == sha1_2 ? "same" : "different");
    std::printf("  SHA-256 %s.. %s.. %s\n", hex(sha256_1, 8).c_str(), hex(sha256_2, 8).c_str(),
                sha256_1 == sha256_2 ? "same" : "different");
    compare<sha1>("case 6a: HMAC-SHA-1", EVP_sha1(), "shattered-1.pdf", pdf1, "shattered-2.pdf",
                  pdf2);
    compare<sha256>("case 6b: HMAC-SHA-256", EVP_sha256(), "shattered-1.pdf", pdf1,
                    "shattered-2.pdf", pdf2);

    std::printf("own == openssl on every full tag, and tags equal exactly when K0 is equal: %s\n",
                all_ok ? "yes" : "no");
    return all_ok ? 0 : 1;
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://raw.githubusercontent.com/cr-marcstevens/sha1collisiondetection/a06f1adbe5522f3c939cd6a3f13d5ec7f4c1a988/test/shattered-1.pdf
curl -s -O https://raw.githubusercontent.com/cr-marcstevens/sha1collisiondetection/a06f1adbe5522f3c939cd6a3f13d5ec7f4c1a988/test/shattered-2.pdf
g++ -std=c++17 -O2 -Wall -Wextra keys.cpp -o keys -lcrypto && ./keys
# -> case 1a: HMAC-SHA-256, B = 64
# ->   key a = "Jefe" (4 bytes), key b = "Jefe" 00 (5 bytes)
# ->   K0(a) vs K0(b): same
# ->   own     3fb788de423849ae.. 3fb788de423849ae.. same
# ->   openssl 3fb788de423849ae.. 3fb788de423849ae.. same
# -> case 1b: HMAC-SHA-256, B = 64
# ->   key a = "Jefe" (4 bytes), key b = "Jefe" 00 00 (6 bytes)
# ->   K0(a) vs K0(b): same
# ->   own     3fb788de423849ae.. 3fb788de423849ae.. same
# ->   openssl 3fb788de423849ae.. 3fb788de423849ae.. same
# -> case 2: HMAC-SHA-256, B = 64
# ->   key a = empty (0 bytes), key b = 64 x 00 (64 bytes)
# ->   K0(a) vs K0(b): same
# ->   own     eb08c1f56d5ddee0.. eb08c1f56d5ddee0.. same
# ->   openssl eb08c1f56d5ddee0.. eb08c1f56d5ddee0.. same
# -> case 3a: HMAC-SHA-256, B = 64
# ->   key a = K = bytes 00..3e (63 bytes), key b = K 00 (64 bytes)
# ->   K0(a) vs K0(b): same
# ->   own     b86ea50d9f23f008.. b86ea50d9f23f008.. same
# ->   openssl b86ea50d9f23f008.. b86ea50d9f23f008.. same
# -> case 3b: HMAC-SHA-256, B = 64
# ->   key a = K = bytes 00..3f (64 bytes), key b = K 00 (65 bytes)
# ->   K0(a) vs K0(b): different
# ->   own     eb97f15211c02e38.. 26c80fe5236713ac.. different
# ->   openssl eb97f15211c02e38.. 26c80fe5236713ac.. different
# -> case 4a: HMAC-SHA-256, B = 64
# ->   key a = K = bytes 00..63 (100 bytes), key b = SHA-256(K) (32 bytes)
# ->   K0(a) vs K0(b): same
# ->   own     db6809271b5ef15f.. db6809271b5ef15f.. same
# ->   openssl db6809271b5ef15f.. db6809271b5ef15f.. same
# -> case 4b: HMAC-SHA-384, B = 128
# ->   key a = K = bytes 00..c7 (200 bytes), key b = SHA-384(K) (48 bytes)
# ->   K0(a) vs K0(b): same
# ->   own     7ccf0e0f613c44fa.. 7ccf0e0f613c44fa.. same
# ->   openssl 7ccf0e0f613c44fa.. 7ccf0e0f613c44fa.. same
# -> case 5: PBKDF2-HMAC-SHA-1, salt "salt", 1000 iterations, 32-byte output
# ->   long  password (65 bytes) plnlrtfpijpuhqylxbgqiiyipieyxvfsavzgxbbcfusqkozwpngsyejqlmjsytrmd
# ->   short password (20 bytes) eBkXQTfuBqp'cTcar&g*
# ->   SHA-1(long) = 65426b585154667542717027635463617226672a
# ->   short bytes = 65426b585154667542717027635463617226672a
# ->   SHA-1(long) == short: yes
# ->   DK(long)  = 6c3e2eb0732802503663acc32b7bf39207b7f65a5a219cf2aa76af3a1ce36a6e
# ->   DK(short) = 6c3e2eb0732802503663acc32b7bf39207b7f65a5a219cf2aa76af3a1ce36a6e
# ->   DK(long) == DK(short): yes
# -> case 6: SHAttered PDFs, 422435 and 422435 bytes, 62 bytes differ
# ->   SHA-1   38762cf7f55934b34d179ae6a4c80cadccbb7f0a 38762cf7f55934b34d179ae6a4c80cadccbb7f0a same
# ->   SHA-256 2bb787a73e37352f.. d4488775d29bdef7.. different
# -> case 6a: HMAC-SHA-1, B = 64
# ->   key a = shattered-1.pdf (422435 bytes), key b = shattered-2.pdf (422435 bytes)
# ->   K0(a) vs K0(b): same
# ->   own     55ca33dec641b1eb.. 55ca33dec641b1eb.. same
# ->   openssl 55ca33dec641b1eb.. 55ca33dec641b1eb.. same
# -> case 6b: HMAC-SHA-256, B = 64
# ->   key a = shattered-1.pdf (422435 bytes), key b = shattered-2.pdf (422435 bytes)
# ->   K0(a) vs K0(b): different
# ->   own     f3224fa19fdc3596.. de5d701fc32c386d.. different
# ->   openssl f3224fa19fdc3596.. de5d701fc32c386d.. different
# -> own == openssl on every full tag, and tags equal exactly when K0 is equal: yes
```

</details>

Các cặp khóa tương đương trong Output:

<div align="center">

| Cặp khóa | Điều kiện | Ca trong Output |
|:---|:---|:---|
| $K$ và $K$ nối $n$ byte `00` | $\lvert K \rvert + n \le B$ | 1a, 1b, 3a |
| Khóa rỗng và $B$ byte `00` | Luôn đúng | 2 |
| $K$ và $H(K)$ | $\lvert K \rvert > B$ | 4a, 4b |
| Hai khóa dài hơn $B$ có cùng $H(K)$ | $H$ va chạm | 6a |

</div>

- **Ranh giới nằm ở $B$.** Khóa 63 byte nối thêm `00` thành 64 byte vẫn tương đương (ca 3a). Khóa 64 byte nối thêm `00` thành 65 byte thì bị băm, nên cho tag khác hẳn (ca 3b).
- **Với khóa không dài quá $B$ byte, hai khóa khác nhau cùng độ dài luôn cho $K_0$ khác nhau.** Các cặp tương đương của hai dòng đầu bảng đều nối hai khóa khác độ dài. Vì vậy, với khóa ngẫu nhiên có độ dài cố định, không quá $B$ byte, tính chất này không bớt đi khóa nào mà kẻ tấn công phải thử.
- **Khóa dài hơn $B$ byte tương đương nhau khi $H$ va chạm.** Hai file SHAttered cùng dài 422435 byte và có cùng SHA-1, nên chúng là hai khóa HMAC-SHA1 cho cùng tag (ca 6a). Với HMAC-SHA-256 thì hai file đó là hai khóa khác nhau (ca 6b). Số $K_0$ khác nhau của mọi khóa dài hơn $B$ không vượt quá số digest, $2^{8L}$.
- **Mật khẩu là chỗ tính chất này lộ ra.** PBKDF2 dùng mật khẩu làm khóa HMAC ([RFC 8018 mục 5.2](https://www.rfc-editor.org/rfc/rfc8018#section-5.2) và [phụ lục B.1.1](https://www.rfc-editor.org/rfc/rfc8018#appendix-B.1.1)). Mật khẩu 65 ký tự dài hơn block 64 byte của SHA-1, nên HMAC thay nó bằng SHA-1 của nó. 20 byte SHA-1 đó đều là ký tự in được, `eBkXQTfuBqp'cTcar&g*`, nên chuỗi này là mật khẩu thứ hai cho cùng khóa dẫn xuất ([Bynens 2014](https://mathiasbynens.be/notes/pbkdf2-hmac)). Đây không phải lỗ hổng: muốn biết mật khẩu thứ hai thì phải biết SHA-1 của mật khẩu thứ nhất.

Độ dài khóa nên dùng, theo các nguồn:

<div align="center">

| Nguồn | Quy định |
|:---|:---|
| [RFC 2104 mục 3](https://www.rfc-editor.org/rfc/rfc2104#section-3) | Khóa ngắn hơn $L$ byte bị khuyên mạnh là không dùng (strongly discouraged). Khóa dài hơn $L$ byte được, nhưng không tăng độ an toàn đáng kể. Khóa phải ngẫu nhiên và được thay định kỳ |
| [SP 800-107r1 mục 5.3.4](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-107r1.pdf#page=17) | Độ an toàn hiệu dụng của khóa HMAC là min(độ an toàn của $K$, $2C$), với $C$ là số bit của chaining value, 256 với SHA-256. Không nên sinh khóa dài hơn block, vì khóa đó bị băm thành $L$ byte |
| [SP 800-224 bản nháp, R2](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-224.ipd.pdf#page=15) | Khóa dài ít nhất 128 bit (shall). Nên tránh khóa dài hơn block |
| [RFC 7518 mục 3.2](https://www.rfc-editor.org/rfc/rfc7518#section-3.2) (JWT) | Khóa của HS256 dài ít nhất 256 bit (MUST) |
| [RFC 4226 mục 4](https://www.rfc-editor.org/rfc/rfc4226#section-4) (HOTP) | Secret dài ít nhất 128 bit (MUST), nên dùng 160 bit |

</div>

SP 800-224 là bản nháp NIST công bố năm 2024 để thay FIPS 198-1 và gộp các yêu cầu HMAC của SP 800-107r1 ([trang của NIST](https://csrc.nist.gov/pubs/sp/800/224/ipd)).

## 6. Độ an toàn

### 6.1. Length extension

Với $H(K \,\|\, m)$, tag chính là chaining value sau khi băm xong $K \,\|\, m$ cùng padding. Kẻ tấn công nạp tag làm chaining value rồi nén tiếp, như đang băm một chuỗi dài hơn ([sha256.md](../sha/sha256/sha256.md) mục 8.1). Với HMAC, chaining value sau $(K_0 \oplus \mathrm{ipad}) \,\|\, m$ chỉ nằm trong lần băm trong. Tag là chaining value cuối của lần băm ngoài, và lần băm ngoài luôn nhận đúng $B + L$ byte.

Chương trình dưới đây làm lại tấn công của [sha256.md](../sha/sha256/sha256.md) mục 8.2 trên HMAC-SHA-256, cùng khóa 16 byte và cùng message `user=bob&role=user`, nhưng in từng giá trị trung gian. Nó có ba phần:

1. Kẻ tấn công nối tiếp lần băm ngoài từ tag $T$. Đầu vào của lần băm ngoài dài 96 byte, và padding đưa nó lên 128 byte. Vì vậy kẻ tấn công nạp $T$ làm chaining value như thể đã băm 128 byte, nén tiếp phần `&role=admin`, và được giá trị $X$.
2. Chương trình làm lại lab của sha256.md. Ở đó kẻ tấn công không biết phần bí mật đứng trước message dài bao nhiêu, nên đoán độ dài $p$ từ 1 tới 64 byte, rồi dựng một message giả và một tag giả cho mỗi $p$. Với HMAC, phần đứng trước message là block $K_0 \oplus \mathrm{ipad}$, dài đúng 64 byte. Bên kiểm có khóa, và dùng `HMAC()` của OpenSSL để tính tag thật của từng message giả.
3. Chương trình in inner digest, giá trị mà kẻ tấn công thật sự cần.

<details>
<summary>Code</summary>

```cpp
// Length extension against HMAC-SHA-256: resuming SHA-256 from the tag does
// extend the outer hash, but the result is never the HMAC tag of a message.
//   g++ -std=c++17 -O2 -Wall -Wextra extend.cpp -o extend -lcrypto && ./extend
#include "../sha/sha256/code/sha256.hpp"
#include "code/hmac.hpp"
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <cstdio>
#include <string>

static const std::string key_text = "k7#Qp!2vX9@mL4s&";  // only the verifier reads this
static const bytes key(key_text.begin(), key_text.end());

static bytes str(const std::string& s) { return bytes(s.begin(), s.end()); }
static bytes cat(bytes a, const bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}
static void print_hex(const char* label, const bytes& b) {
    std::printf("%s", label);
    for (auto x : b) std::printf("%02x", x);
    std::printf("\n");
}
static const char* yes_no(bool b) { return b ? "yes" : "no"; }

static bytes sha(const bytes& data) { return hash_of<sha256>()(data); }

// Reference HMAC from OpenSSL, independent of hmac.hpp.
static bytes openssl_hmac(const bytes& msg) {
    unsigned char out[32];
    unsigned int len = 0;
    HMAC(EVP_sha256(), key.data(), int(key.size()), msg.data(), msg.size(), out, &len);
    return bytes(out, out + len);
}

// Load d as the chaining value after done bytes, then hash ext and finish.
static bytes extend(const bytes& d, std::uint64_t done, const bytes& ext) {
    sha256::digest cv;
    std::copy(d.begin(), d.end(), cv.begin());
    sha256 ctx;
    ctx.resume(cv, done);
    ctx.update(ext.data(), ext.size());
    const auto out = ctx.finish();
    return bytes(out.begin(), out.end());
}

int main() {
    const bytes msg = str("user=bob&role=user"), ext = str("&role=admin");
    const hmac_trace tr = hmac_steps(hash_of<sha256>(), 64, key, msg);
    const bytes& tag = tr.tag;
    print_hex("T = HMAC(K, msg):  ", tag);
    std::printf("  equal to OpenSSL HMAC(): %s\n", yes_no(tag == openssl_hmac(msg)));

    std::printf("1. Extend the outer hash from T\n");
    const bytes outer_in = cat(key_block(tr.k0, opad), tr.inner);
    const bytes glue96 = sha256::padding(outer_in.size());
    std::printf("  outer input K0^opad || inner: %zu bytes, glue96: %zu bytes\n", outer_in.size(),
                glue96.size());
    print_hex("  glue96: ", glue96);
    const std::uint64_t done = outer_in.size() + glue96.size();
    const bytes x = extend(tag, done, ext);
    std::printf("  attacker: resume(T, %llu), then ext\n", (unsigned long long)done);
    print_hex("    X:                  ", x);
    const bytes direct_in = cat(cat(outer_in, glue96), ext);
    const bytes direct = sha(direct_in);
    std::printf("  verifier: SHA-256(K0^opad || inner || glue96 || ext), %zu bytes\n", direct_in.size());
    print_hex("    SHA-256 of them:    ", direct);
    std::printf("    equal to X: %s\n", yes_no(direct == x));

    std::printf("2. HMAC(K, m') for m' = msg || pad(p + 18) || ext, p = 1..64\n");
    int equal_x = 0, equal_forged = 0, forged_is_x_from = 0;
    for (std::size_t p = 1; p <= 64; ++p) {
        const bytes glue = sha256::padding(p + msg.size());
        const bytes forged_msg = cat(cat(msg, glue), ext);
        const bytes forged_tag = extend(tag, p + msg.size() + glue.size(), ext);
        const bytes real_tag = openssl_hmac(forged_msg);
        equal_x += real_tag == x;
        equal_forged += real_tag == forged_tag;
        if (forged_tag == x && forged_is_x_from == 0) forged_is_x_from = int(p);
        if (p != 64) continue;
        std::printf("  p = 64 (true inner prefix): glue %zu bytes, m' %zu bytes\n", glue.size(),
                    forged_msg.size());
        print_hex("    glue: ", glue);
        print_hex("    HMAC(K, m'): ", real_tag);
        print_hex("    X:           ", x);
    }
    std::printf("  forged tag of guess p equals X for p = %d..64\n", forged_is_x_from);
    std::printf("  HMAC(K, m') == X: %d of 64\n", equal_x);
    std::printf("  HMAC(K, m') == forged tag of guess p: %d of 64\n", equal_forged);

    std::printf("3. What the attacker would need: the inner digest\n");
    print_hex("  inner of msg:                 ", tr.inner);
    std::printf("  inner == T: %s\n", yes_no(tr.inner == tag));
    const bytes forged_msg = cat(cat(msg, sha256::padding(64 + msg.size())), ext);
    const hmac_trace tf = hmac_steps(hash_of<sha256>(), 64, key, forged_msg);
    const bytes inner_ext = extend(tr.inner, 128, ext);
    print_hex("  resume(inner, 128), then ext: ", inner_ext);
    print_hex("  inner of m' (hmac_steps):     ", tf.inner);
    std::printf("  equal: %s\n", yes_no(inner_ext == tf.inner));
    print_hex("  SHA-256(K0^opad || inner of m'): ", tf.tag);
    std::printf("  equal to OpenSSL HMAC(K, m'): %s\n", yes_no(tf.tag == openssl_hmac(forged_msg)));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra extend.cpp -o extend -lcrypto && ./extend
# -> T = HMAC(K, msg):  f0e4b2295246c780e3290622869cf133948e9e3447b84628221bc122830b0f58
# ->   equal to OpenSSL HMAC(): yes
# -> 1. Extend the outer hash from T
# ->   outer input K0^opad || inner: 96 bytes, glue96: 32 bytes
# ->   glue96: 8000000000000000000000000000000000000000000000000000000000000300
# ->   attacker: resume(T, 128), then ext
# ->     X:                  144e345dc5a9e733691004cb005c92634ec679b5fc888497524711b2d7816feb
# ->   verifier: SHA-256(K0^opad || inner || glue96 || ext), 139 bytes
# ->     SHA-256 of them:    144e345dc5a9e733691004cb005c92634ec679b5fc888497524711b2d7816feb
# ->     equal to X: yes
# -> 2. HMAC(K, m') for m' = msg || pad(p + 18) || ext, p = 1..64
# ->   p = 64 (true inner prefix): glue 46 bytes, m' 75 bytes
# ->     glue: 80000000000000000000000000000000000000000000000000000000000000000000000000000000000000000290
# ->     HMAC(K, m'): 57147b9de38294af8a14744243b4a58363c6d0b25bd590469c496d7e4cf0dd66
# ->     X:           144e345dc5a9e733691004cb005c92634ec679b5fc888497524711b2d7816feb
# ->   forged tag of guess p equals X for p = 38..64
# ->   HMAC(K, m') == X: 0 of 64
# ->   HMAC(K, m') == forged tag of guess p: 0 of 64
# -> 3. What the attacker would need: the inner digest
# ->   inner of msg:                 d04f8200236fcd6f21c1e0ae290e4cc78c72bdb0aed62a919a615ed102955c50
# ->   inner == T: no
# ->   resume(inner, 128), then ext: e17b5e0a7499c877d96adaf1a11205b2dba4d0d45e93f8041f5ff88be0500e45
# ->   inner of m' (hmac_steps):     e17b5e0a7499c877d96adaf1a11205b2dba4d0d45e93f8041f5ff88be0500e45
# ->   equal: yes
# ->   SHA-256(K0^opad || inner of m'): 57147b9de38294af8a14744243b4a58363c6d0b25bd590469c496d7e4cf0dd66
# ->   equal to OpenSSL HMAC(K, m'): yes
```

</details>

- **Kẻ tấn công nối tiếp được lần băm ngoài.** $X$ đúng là SHA-256 của 139 byte: 96 byte đầu vào của lần băm ngoài, 32 byte padding của nó (dòng `glue96`), rồi 11 byte `&role=admin`. `glue96` gồm byte `80`, 23 byte `00` và trường độ dài `0x300` = 768 bit = 96 byte.
- **Nhưng $X$ không phải tag của message nào.** Mọi tag HMAC-SHA-256 là SHA-256 của đúng 96 byte. $X$ là SHA-256 của 139 byte, nên $X$ bằng một tag chỉ khi SHA-256 có va chạm giữa hai đầu vào đó. Không message giả nào trong 64 lần đoán có tag bằng $X$.
- **Dòng `p = 38..64` không mâu thuẫn với dòng trên.** Với $p$ từ 38 tới 64, $p + 18$ byte cùng padding cần đúng 2 block, tức 128 byte như ở phần 1. Tag giả của các lần đoán đó vì vậy trùng với $X$. Tag thật của các message giả đó vẫn khác $X$.
- **Thứ kẻ tấn công cần là inner digest.** Phần 3 của Output cho thấy nối tiếp từ inner digest của `msg` ra đúng inner digest của message giả, `e17b...`. Nhưng inner digest không bao giờ được gửi đi. Muốn đi tiếp tới tag còn cần chaining value sau block $K_0 \oplus \mathrm{opad}$, cũng là một giá trị bí mật.

### 6.2. Chứng minh dựa trên PRF

Hàm nén $f$ nhận một chaining value và một block. Coi chaining value là khóa thì $f$ là một hàm có khóa. $f$ là hàm giả ngẫu nhiên (PRF) khi người không biết khóa không phân biệt được $f$ với một hàm chọn ngẫu nhiên, dù được hỏi giá trị tại bao nhiêu block tùy ý.

[Bellare, Canetti và Krawczyk (1996) mục 4.1](https://cseweb.ucsd.edu/~mihir/papers/kmd5.pdf#page=10) định nghĩa NMAC với hai khóa độc lập $k_1, k_2$:

$$
\mathrm{NMAC}_{k_1, k_2}(x) = F_{k_1}\big(F_{k_2}(x)\big)
$$

Trong công thức, $F_k$ là hàm băm lặp với chaining value đầu là $k$ thay cho IV. HMAC là NMAC với $k_2 = f(\mathrm{IV}, K_0 \oplus \mathrm{ipad})$ và $k_1 = f(\mathrm{IV}, K_0 \oplus \mathrm{opad})$ ([cùng bài, mục 5.2](https://cseweb.ucsd.edu/~mihir/papers/kmd5.pdf#page=14)). Đó chính là hai dòng `chain after block 0` ở mục 3.3. Phép chứng minh cho NMAC coi $k_1, k_2$ là hai khóa ngẫu nhiên độc lập. Áp nó cho HMAC cần thêm giả thiết: $k_1, k_2$ sinh từ một khóa $K$ như trên không phân biệt được với hai khóa ngẫu nhiên.

Hai kết quả chính, theo thời gian:

<div align="center">

| Kết quả | Giả thiết về hàm nén và hàm băm | Kết luận |
|:---|:---|:---|
| [Bellare, Canetti, Krawczyk 1996, định lý 4.1](https://cseweb.ucsd.edu/~mihir/papers/kmd5.pdf#page=10) | $f$ là MAC an toàn trên một block, và hàm băm lặp kháng va chạm yếu (weakly collision-resistant): khó tìm va chạm khi IV bí mật | NMAC là MAC an toàn |
| [Bellare 2006](https://eprint.iacr.org/2006/043) | Chỉ cần $f$ là PRF | NMAC và HMAC là PRF |

</div>

Phần tóm tắt của Bellare (2006) viết rằng các tấn công va chạm vào MD5 và SHA-1 làm giả thiết kháng va chạm yếu sai, nên chứng minh năm 1996 không còn đỡ cho HMAC-MD5 và HMAC-SHA1. Chứng minh năm 2006 bỏ hẳn giả thiết đó. Va chạm SHAttered cần biết chaining value trước các block va chạm ([sha1.md](../sha/sha1/sha1.md) mục 8.3). Trong HMAC, chaining value đó phụ thuộc khóa, nên kẻ tấn công không tự tính được hàm băm nào offline. [RFC 2104 mục 6](https://www.rfc-editor.org/rfc/rfc2104#section-6) tách hẳn hai loại tấn công. Tìm va chạm hàm băm không cần khóa và chạy song song offline được. Tấn công vào HMAC cần tag do chính người giữ khóa tính.

Các văn bản về sau giữ kết luận đó:

- [RFC 6194 mục 3.3 và mục 4](https://www.rfc-editor.org/rfc/rfc6194#section-3.3) (2011): chưa có dấu hiệu tấn công vào SHA-1 mở rộng được sang HMAC-SHA-1, và HMAC-SHA-1 vẫn an toàn.
- [RFC 6151 mục 2.3](https://www.rfc-editor.org/rfc/rfc6151#section-2.3) (2011): tấn công vào HMAC-MD5 chưa cho thấy lỗ hổng thực tế khi dùng làm MAC. Thiết kế giao thức mới không nên dùng HMAC-MD5, và có thể chọn HMAC-SHA256.
- [SP 800-107r1, chú thích ở trang 17](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-107r1.pdf#page=17): tấn công va chạm vào HMAC-SHA-1 cần thu ít nhất $2^{80}$ cặp message chọn trước cùng tag của chúng.
- OpenSSL 3.0 tính HMAC-SHA1 là 160 bit an toàn, trong khi tính chữ ký SHA-1 chỉ là 63 hay 64 bit ([sha1.md](../sha/sha1/sha1.md) mục 10.3).

> HMAC-SHA1 trong hệ thống cũ không cần thay gấp. Hệ thống mới nên chọn HMAC-SHA-256 trở lên, như RFC 6151 khuyên khi bỏ HMAC-MD5.

### 6.3. Va chạm trong

[RFC 2104 mục 6](https://www.rfc-editor.org/rfc/rfc2104#section-6) ghi rằng, vào năm 1997, tấn công mạnh nhất đã biết vào HMAC dựa trên nghịch lý ngày sinh (birthday paradox). Tấn công này không lộ khóa, chỉ giả được tag ([Bellare, Canetti, Krawczyk 1996, trang 16](https://cseweb.ucsd.edu/~mihir/papers/kmd5.pdf#page=16)). Nó áp dụng cho mọi MAC lặp (iterated MAC), không riêng HMAC ([Preneel và van Oorschot 1995](https://doi.org/10.1007/3-540-44750-4_1) mục 3).

Gọi $n$ là số bit của chaining value. Kẻ tấn công xin tag của nhiều message một block khác nhau. Va chạm trong (internal collision) xảy ra khi hai message $m_i$ và $m_j$ cho cùng chaining value sau $(K_0 \oplus \mathrm{ipad}) \,\|\, m$. Từ đó mọi đuôi chung $y$ giữ hai chaining value bằng nhau, nên $m_i \,\|\, y$ và $m_j \,\|\, y$ có cùng tag. Kẻ tấn công xin tag của $m_i \,\|\, y$, rồi đưa nó làm tag của $m_j \,\|\, y$, một message chưa ai xin tag (bổ đề 1 của bài báo). Theo nghịch lý ngày sinh, va chạm trong xuất hiện sau cỡ $2^{n/2}$ message (mệnh đề 2).

Kẻ tấn công không thấy chaining value, chỉ thấy tag. Hai tag bằng nhau có thể do va chạm trong, hoặc do va chạm ngoài (external collision): chaining value khác nhau, nhưng giá trị đi sau, như inner digest hay tag, lại trùng. Kẻ tấn công phân biệt hai loại bằng hai lần xin tag nữa, với một đuôi chung $x$: chỉ va chạm trong giữ $m_i \,\|\, x$ và $m_j \,\|\, x$ cùng tag. Hình dưới vẽ hai loại va chạm:

<p align="center">
  <img src="images/internal_collision.svg" alt="Hai sơ đồ cạnh nhau. Bên trái là va chạm trong: hai message m_i và m_j đi qua hàm nén sau block khóa và ra cùng chaining value c; nối thêm cùng đuôi y thì phần còn lại của hai lần tính giống hệt nhau, nên tag của m_i nối y bằng tag của m_j nối y, và kẻ tấn công giả được tag. Bên phải là va chạm ngoài: m_i và m_j ra hai chaining value khác nhau c_i và c_j, chỉ tag cuối trùng nhau; nối thêm đuôi x thì hai tag khác nhau, nên va chạm này không dùng để giả mạo được.">
</p>

Với HMAC-SHA-256, $n$ = 256, nên tấn công cần cỡ $2^{128}$ tag cùng một khóa. Chương trình dưới đây chạy đúng tấn công đó trên một hàm băm đồ chơi `toy32`. Hàm này là Merkle-Damgård như SHA-256, cùng block và padding, nhưng chaining value chỉ 32 bit. Mỗi lần nén chạy hàm nén SHA-256 từ trạng thái $(c, \mathrm{IV}_1, \ldots, \mathrm{IV}_7)$, với $c$ là chaining value 32 bit và $\mathrm{IV}_i$ là các word IV của SHA-256, rồi chỉ giữ word đầu. HMAC-toy32 vì vậy có chaining value và tag đều 32 bit.

Kẻ tấn công chỉ gọi một hàm trả tag (oracle). Các dòng `internal check` là chương trình nhìn trộm giá trị bên trong để giải thích, kẻ tấn công không thấy chúng. Chương trình chạy tấn công với 20 khóa khác nhau. Cột `q_first_tag` là số message tới va chạm tag đầu tiên, `tag_coll` và `external` là số va chạm tag và số va chạm ngoài tới khi gặp va chạm trong đầu tiên. Cột `q_internal` là số message tới va chạm trong đó, còn `total` đếm cả các lần xin tag để phân loại và để giả mạo.

<details>
<summary>Code</summary>

```cpp
// Generic forgery on an iterated MAC from an internal collision (Preneel and
// van Oorschot 1995), run on HMAC over a toy hash with a 32-bit chaining value.
// The attacker only asks a tag oracle; lines marked "internal check" peek at
// the key to explain what happened. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra collide.cpp -o collide && ./collide

#include "../sha/sha256/code/sha256.hpp"
#include "code/hmac.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <set>
#include <string>
#include <unordered_map>

// SHA-256's Merkle-Damgard with a 32-bit chaining value c: a block is
// compressed from the state (c, IV[1..7]) and only word 0 of the result is kept.
struct toy32 {
    static constexpr std::size_t block_size = 64;
    static constexpr std::uint32_t iv = sha256::iv[0];

    static std::uint32_t compress(std::uint32_t c, const std::uint8_t* block) {
        sha256::state st = sha256::iv;
        st[0] = c;
        sha256::digest d;
        for (std::size_t i = 0; i < 32; ++i)
            d[i] = static_cast<std::uint8_t>(st[i / 4] >> (24 - 8 * (i % 4)));
        sha256 s;
        s.resume(d, 0);
        std::uint32_t out = 0;
        s.on_block = [&out](std::uint64_t, const sha256::state& h) { out = h[0]; };
        s.update(block, block_size);
        return out;
    }

    // Chaining value after the whole blocks of data, starting from c.
    static std::uint32_t chain(std::uint32_t c, const bytes& data) {
        for (std::size_t i = 0; i + block_size <= data.size(); i += block_size)
            c = compress(c, data.data() + i);
        return c;
    }

    static std::array<std::uint8_t, 4> hash(const std::uint8_t* data, std::size_t len) {
        bytes m(data, data + len);
        const auto pad = sha256::padding(len);
        m.insert(m.end(), pad.begin(), pad.end());
        const std::uint32_t c = chain(iv, m);
        return {std::uint8_t(c >> 24), std::uint8_t(c >> 16), std::uint8_t(c >> 8), std::uint8_t(c)};
    }
};

std::uint32_t be32(const bytes& b) { return std::uint32_t(b[0]) << 24 | b[1] << 16 | b[2] << 8 | b[3]; }

bytes concat(const bytes& a, const bytes& b) {
    bytes r = a;
    r.insert(r.end(), b.begin(), b.end());
    return r;
}

// The key holder. tag() counts every request and remembers the message.
class oracle {
public:
    explicit oracle(const bytes& k) : key(k) {}
    bytes tag(const bytes& m) {
        ++queries;
        asked.insert(m);
        return hmac(hash_of<toy32>(), toy32::block_size, key, m);
    }
    bool verify(const bytes& m, const bytes& t) const {
        return tags_equal(hmac(hash_of<toy32>(), toy32::block_size, key, m), t);
    }
    bool was_asked(const bytes& m) const { return asked.count(m) != 0; }
    long queries = 0;

    // Internal check only: inner chaining value after K0^ipad || m, and the inner digest.
    std::uint32_t peek_chain(const bytes& m) const {
        return toy32::chain(toy32::iv, concat(key_block(hmac_k0(hash_of<toy32>(), toy32::block_size, key), ipad), m));
    }
    std::uint32_t peek_inner(const bytes& m) const {
        return be32(hmac_steps(hash_of<toy32>(), toy32::block_size, key, m).inner);
    }

private:
    bytes key;
    std::set<bytes> asked;
};

// One-block message number i: the counter big-endian in bytes 0..7, zeros after.
bytes block_no(std::uint64_t i) {
    bytes m(64, 0);
    for (int b = 0; b < 8; ++b)
        m[b] = static_cast<std::uint8_t>(i >> (56 - 8 * b));
    return m;
}

struct run_result {
    long q_first_tag = 0, tag_coll = 0, external = 0, q_internal = 0, total = 0;
    bool forged = false;
};

int main() {
    const bytes abc = {'a', 'b', 'c'};
    std::printf("toy32(\"abc\") = %08x, SHA-256(\"abc\") word 0 = ba7816bf (FIPS 180-2 B.1): %s\n",
                be32(hash_of<toy32>()(abc)),
                be32(hash_of<toy32>()(abc)) == 0xba7816bf ? "match" : "MISMATCH");

    const bytes x(64, 'x'), y(64, 'y');
    const int runs = 20;
    std::vector<run_result> res;
    long agree = 0, all_coll = 0, ext_inner = 0, ext_outer = 0;

    std::string run1;
    std::printf("run  q_first_tag  tag_coll  external  q_internal   total  forged\n");
    for (int r = 0; r < runs; ++r) {
        std::mt19937_64 rng(1000 + r);
        bytes key(32);
        for (auto& b : key)
            b = static_cast<std::uint8_t>(rng());
        oracle o(key);
        run_result rr;
        std::unordered_map<std::uint32_t, std::uint64_t> seen;  // tag -> first message number
        for (std::uint64_t j = 0;; ++j) {
            const bytes mj = block_no(j);
            const std::uint32_t t = be32(o.tag(mj));
            const auto it = seen.find(t);
            if (it == seen.end()) {
                seen.emplace(t, j);
                continue;
            }
            if (rr.tag_coll++ == 0)
                rr.q_first_tag = long(j) + 1;
            const bytes mi = block_no(it->second);
            const bool internal = tags_equal(o.tag(concat(mi, x)), o.tag(concat(mj, x)));

            // Internal check: classify the collision from the hidden values.
            const bool chain_eq = o.peek_chain(mi) == o.peek_chain(mj);
            ++all_coll;
            agree += chain_eq == internal;
            if (!chain_eq)
                ++(o.peek_inner(mi) == o.peek_inner(mj) ? ext_inner : ext_outer);

            if (!internal) {
                ++rr.external;
                continue;
            }
            rr.q_internal = long(j) + 1;
            const bytes forged_tag = o.tag(concat(mi, y));
            const bytes target = concat(mj, y);
            rr.total = o.queries;
            rr.forged = !o.was_asked(target) && o.verify(target, forged_tag);
            if (r == 0) {
                char line[256];
                std::snprintf(line, sizeof line,
                              "run 1: m_i = block %llu, m_j = block %llu, tag(m_i||y) = %08x, presented for m_j||y\n"
                              "run 1 internal check: chain(K0^ipad||m_i) = %08x, chain(K0^ipad||m_j) = %08x\n"
                              "run 1 control: same tag presented for block %llu || y: %s\n",
                              (unsigned long long)it->second, (unsigned long long)j, be32(forged_tag),
                              o.peek_chain(mi), o.peek_chain(mj), (unsigned long long)j + 1,
                              o.verify(concat(block_no(j + 1), y), forged_tag) ? "accepted" : "rejected");
                run1 = line;
            }
            break;
        }
        std::printf("%3d  %11ld  %8ld  %8ld  %10ld  %6ld  %s\n", r + 1, rr.q_first_tag, rr.tag_coll,
                    rr.external, rr.q_internal, rr.total, rr.forged ? "yes" : "no");
        res.push_back(rr);
    }

    long ext = 0, forged = 0;
    std::vector<long> qi;
    double sum = 0;
    for (const auto& rr : res) {
        ext += rr.external;
        forged += rr.forged;
        qi.push_back(rr.q_internal);
        sum += rr.q_internal;
    }
    std::sort(qi.begin(), qi.end());
    std::printf("%s", run1.c_str());
    std::printf("forgeries accepted: %ld of %d\n", forged, runs);
    std::printf("internal check: suffix test agreed with inner chaining values in %ld of %ld tag collisions\n",
                agree, all_coll);
    std::printf("internal check: external collisions from the inner digest %ld, from the outer digest %ld\n",
                ext_inner, ext_outer);
    std::printf("tag collisions: %ld, internal %d, fraction %.3f (predicted 1/3 = 0.333)\n", all_coll, runs,
                double(runs) / all_coll);
    std::printf("external per run: mean %.2f (predicted (1 - 1/3) / (1/3) = 2)\n", double(ext) / runs);

    const double space32 = std::ldexp(1.0, 32), pi = std::acos(-1.0);
    const auto mean_of = [&](double space) { return std::sqrt(pi / 2 * space); };
    const auto quantile = [&](double space, double q) { return std::sqrt(-2 * std::log(1 - q) * space); };
    long first_sum = 0;
    for (const auto& rr : res)
        first_sum += rr.q_first_tag;
    std::printf("queries to first tag collision: mean %.0f, predicted sqrt(pi/2 * 2^32 / 3) = %.0f\n",
                double(first_sum) / runs, mean_of(space32 / 3));
    std::printf("queries to first internal collision: median %ld, min %ld, max %ld, mean %.0f\n",
                (qi[runs / 2 - 1] + qi[runs / 2]) / 2, qi.front(), qi.back(), sum / runs);
    std::printf("predicted: mean sqrt(pi/2 * 2^32) = %.0f, median sqrt(2 ln 2 * 2^32) = %.0f, "
                "5%%..95%% range %.0f..%.0f\n",
                mean_of(space32), quantile(space32, 0.5), quantile(space32, 0.05), quantile(space32, 0.95));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra collide.cpp -o collide && ./collide
# -> toy32("abc") = ba7816bf, SHA-256("abc") word 0 = ba7816bf (FIPS 180-2 B.1): match
# -> run  q_first_tag  tag_coll  external  q_internal   total  forged
# ->   1        41529         1         0       41529   41532  yes
# ->   2        24851         1         0       24851   24854  yes
# ->   3        42625         4         3       93285   93294  yes
# ->   4        44259         3         2       70839   70846  yes
# ->   5        32286         1         0       32286   32289  yes
# ->   6        28798         7         6      100556  100571  yes
# ->   7        61846         3         2       98714   98721  yes
# ->   8        44998         3         2       63071   63078  yes
# ->   9         3069         2         1       24272   24277  yes
# ->  10        44073         1         0       44073   44076  yes
# ->  11        49680         1         0       49680   49683  yes
# ->  12        69736         1         0       69736   69739  yes
# ->  13        75592         1         0       75592   75595  yes
# ->  14        39197         1         0       39197   39200  yes
# ->  15        36769         1         0       36769   36772  yes
# ->  16        38246         1         0       38246   38249  yes
# ->  17       105912         4         3      119421  119430  yes
# ->  18        93715         2         1      103105  103110  yes
# ->  19        32323         8         7      169777  169794  yes
# ->  20        63062         2         1       72058   72063  yes
# -> run 1: m_i = block 4797, m_j = block 41528, tag(m_i||y) = e6026e51, presented for m_j||y
# -> run 1 internal check: chain(K0^ipad||m_i) = 3b11c26c, chain(K0^ipad||m_j) = 3b11c26c
# -> run 1 control: same tag presented for block 41529 || y: rejected
# -> forgeries accepted: 20 of 20
# -> internal check: suffix test agreed with inner chaining values in 48 of 48 tag collisions
# -> internal check: external collisions from the inner digest 16, from the outer digest 12
# -> tag collisions: 48, internal 20, fraction 0.417 (predicted 1/3 = 0.333)
# -> external per run: mean 1.40 (predicted (1 - 1/3) / (1/3) = 2)
# -> queries to first tag collision: mean 48628, predicted sqrt(pi/2 * 2^32 / 3) = 47422
# -> queries to first internal collision: median 66403, min 24272, max 169777, mean 68353
# -> predicted: mean sqrt(pi/2 * 2^32) = 82137, median sqrt(2 ln 2 * 2^32) = 77163, 5%..95% range 20991..160416
```

</details>

- **Dòng đầu kiểm hàm nén được gọi đúng.** Message một block của `toy32` bắt đầu từ đúng IV của SHA-256, nên `toy32("abc")` phải bằng word đầu của SHA-256 của `abc`, `ba7816bf`.
- **Cả 20 lần giả mạo đều được chấp nhận.** Ở lần 1, message 4797 và 41528 cho cùng chaining value `3b11c26c`. Tag của message 4797 nối $y$ được chấp nhận làm tag của message 41528 nối $y$. Cùng tag đó đưa cho message 41529 nối $y$ thì bị từ chối.
- **Một phần ba số va chạm tag là va chạm trong.** Mỗi message đi qua ba giá trị 32 bit nối tiếp nhau: chaining value $c$ sau block message, inner digest $d$ sau block padding, và tag $t$. Tag trùng khi $c$ trùng, hoặc $c$ khác mà $d$ trùng, hoặc $d$ khác mà $t$ trùng. Mỗi khả năng có xác suất cỡ $2^{-32}$ cho một cặp message, nên va chạm tag đến nhanh gấp ba va chạm trong. Lab đếm được 20 va chạm trong trên 48 va chạm tag, tức 0.417. 28 va chạm ngoài còn lại gồm 16 lần $d$ trùng và 12 lần $t$ trùng. Hai khả năng này có cùng xác suất, nên dự đoán là chia đôi. Số va chạm ngoài gặp trước va chạm trong đầu tiên theo phân phối hình học với xác suất 1/3, nên trung bình là (1 - 1/3) / (1/3) = 2 mỗi lần chạy. Lab được 28 / 20 = 1.40. 48 va chạm là mẫu nhỏ, nên các số này chỉ ủng hộ, chưa xác nhận các dự đoán.
- **Số message khớp với nghịch lý ngày sinh.** Số lần rút cho tới va chạm đầu tiên giữa các giá trị $n$ bit có trung bình cỡ $\sqrt{\pi/2 \cdot 2^{n}}$. Xác suất chưa có va chạm sau $q$ lần rút xấp xỉ $e^{-q^{2}/2^{n+1}}$, nên phân vị $x$ của số lần rút là $\sqrt{-2 \ln(1 - x) \cdot 2^{n}}$, và trung vị là $\sqrt{2 \ln 2 \cdot 2^{n}}$. Va chạm tag đầu tiên cần trung bình 48 628 message. Dự đoán là 47 422, tính với không gian $2^{32}/3$ giá trị, vì va chạm tag đến nhanh gấp ba. Va chạm trong đầu tiên có trung vị 66 403, dự đoán là 77 163. 19 trong 20 lần chạy nằm giữa phân vị 5% và 95%, tức từ 20 991 tới 160 416. Lần 19, với 169 777 message, nằm trên khoảng đó.

Cùng công thức đó cho HMAC-SHA-256 là cỡ $\sqrt{\pi/2} \cdot 2^{128}$ tag cùng một khóa. [RFC 2104 mục 6](https://www.rfc-editor.org/rfc/rfc2104#section-6) tính cho MD5, với $L$ = 16 byte: cần cỡ $2^{64}$ tag, tức 250 000 năm trên một đường truyền 1 Gbps chạy liên tục, không đổi khóa.

Va chạm trong của HMAC phải dò bằng tag do người giữ khóa tính. Với $H(m \,\|\, K)$ của mục 2, va chạm tìm được offline. Chương trình dưới đây dùng lại `toy32`. Kẻ tấn công băm các message một block từ IV, không cần khóa, tới khi hai message $m_1$ và $m_2$ cho cùng chaining value. Sau đó họ xin đúng một tag, của $m_1$, và đưa nó làm tag của $m_2$. Cùng cặp đó được thử với HMAC-toy32 và cùng các khóa.

<details>
<summary>Code</summary>

```cpp
// The secret-suffix MAC tag(m) = H(m || K) falls to an offline collision of H:
// a birthday search with no key and no oracle gives m1 != m2 with the same
// chaining value, one tag query for m1 is then a valid tag for m2 under every
// key. HMAC over the same toy hash rejects the same pair. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra prefix.cpp -o prefix && ./prefix

#include "../sha/sha256/code/sha256.hpp"
#include "code/hmac.hpp"

#include <cmath>
#include <cstdio>
#include <random>
#include <set>
#include <unordered_map>

// SHA-256's Merkle-Damgard with a 32-bit chaining value c: a block is
// compressed from the state (c, IV[1..7]) and only word 0 of the result is kept.
struct toy32 {
    static constexpr std::size_t block_size = 64;
    static constexpr std::uint32_t iv = sha256::iv[0];

    static std::uint32_t compress(std::uint32_t c, const std::uint8_t* block) {
        sha256::state st = sha256::iv;
        st[0] = c;
        sha256::digest d;
        for (std::size_t i = 0; i < 32; ++i)
            d[i] = static_cast<std::uint8_t>(st[i / 4] >> (24 - 8 * (i % 4)));
        sha256 s;
        s.resume(d, 0);
        std::uint32_t out = 0;
        s.on_block = [&out](std::uint64_t, const sha256::state& h) { out = h[0]; };
        s.update(block, block_size);
        return out;
    }

    // Chaining value after the whole blocks of data, starting from c.
    static std::uint32_t chain(std::uint32_t c, const bytes& data) {
        for (std::size_t i = 0; i + block_size <= data.size(); i += block_size)
            c = compress(c, data.data() + i);
        return c;
    }

    static std::array<std::uint8_t, 4> hash(const std::uint8_t* data, std::size_t len) {
        bytes m(data, data + len);
        const auto pad = sha256::padding(len);
        m.insert(m.end(), pad.begin(), pad.end());
        const std::uint32_t c = chain(iv, m);
        return {std::uint8_t(c >> 24), std::uint8_t(c >> 16), std::uint8_t(c >> 8), std::uint8_t(c)};
    }
};

std::uint32_t be32(const bytes& b) { return std::uint32_t(b[0]) << 24 | b[1] << 16 | b[2] << 8 | b[3]; }

bytes concat(const bytes& a, const bytes& b) {
    bytes r = a;
    r.insert(r.end(), b.begin(), b.end());
    return r;
}

// One-block message number i: the counter big-endian in bytes 0..7, zeros after.
bytes block_no(std::uint64_t i) {
    bytes m(64, 0);
    for (int b = 0; b < 8; ++b)
        m[b] = static_cast<std::uint8_t>(i >> (56 - 8 * b));
    return m;
}

bytes suffix_mac(const bytes& key, const bytes& m) { return hash_of<toy32>()(concat(m, key)); }

bytes hmac_toy(const bytes& key, const bytes& m) { return hmac(hash_of<toy32>(), toy32::block_size, key, m); }

// The key holder for one MAC. tag() counts every request and remembers the message.
class oracle {
public:
    oracle(bytes (*f)(const bytes&, const bytes&), const bytes& k) : mac(f), key(k) {}
    bytes tag(const bytes& m) {
        ++queries;
        asked.insert(m);
        return mac(key, m);
    }
    bool verify(const bytes& m, const bytes& t) const { return tags_equal(mac(key, m), t); }
    bool was_asked(const bytes& m) const { return asked.count(m) != 0; }
    long queries = 0;

private:
    bytes (*mac)(const bytes&, const bytes&);
    bytes key;
    std::set<bytes> asked;
};

int main() {
    const bytes abc = {'a', 'b', 'c'};
    std::printf("toy32(\"abc\") = %08x, SHA-256(\"abc\") word 0 = ba7816bf (FIPS 180-2 B.1): %s\n",
                be32(hash_of<toy32>()(abc)),
                be32(hash_of<toy32>()(abc)) == 0xba7816bf ? "match" : "MISMATCH");

    // Step 1, offline: no key, no oracle, only the public compression function.
    std::unordered_map<std::uint32_t, std::uint64_t> seen;  // chaining value -> message number
    std::uint64_t n1 = 0, n2 = 0, compressions = 0;
    std::uint32_t common = 0;
    for (std::uint64_t j = 0;; ++j) {
        const std::uint32_t c = toy32::compress(toy32::iv, block_no(j).data());
        ++compressions;
        const auto it = seen.emplace(c, j);
        if (!it.second) {
            n1 = it.first->second, n2 = j, common = c;
            break;
        }
    }
    const bytes m1 = block_no(n1), m2 = block_no(n2);
    const double pi = std::acos(-1.0), space32 = std::ldexp(1.0, 32);
    std::printf("offline: m1 = block %llu, m2 = block %llu, chain(IV, m1) = chain(IV, m2) = %08x\n",
                (unsigned long long)n1, (unsigned long long)n2, common);
    std::printf("offline: %llu compressions, predicted mean sqrt(pi/2 * 2^32) = %.0f, "
                "5%%..95%% range %.0f..%.0f\n",
                (unsigned long long)compressions, std::sqrt(pi / 2 * space32),
                std::sqrt(-2 * std::log(0.95) * space32), std::sqrt(-2 * std::log(0.05) * space32));
    std::printf("offline: toy32(m1) = %08x, toy32(m2) = %08x\n", be32(hash_of<toy32>()(m1)),
                be32(hash_of<toy32>()(m2)));

    // Steps 2 and 3: one tag query for m1 per key, the tag presented for m2.
    const int keys = 5;
    std::vector<bytes> key(keys, bytes(16));
    for (int k = 0; k < keys; ++k) {
        std::mt19937_64 rng(2000 + k);
        for (auto& b : key[k])
            b = static_cast<std::uint8_t>(rng());
    }
    const bytes other(64, 'z');
    long accepted = 0, rejected_other = 0, queries = 0;
    for (int k = 0; k < keys; ++k) {
        oracle o(suffix_mac, key[k]);
        const bytes t = o.tag(m1);
        const bool ok = !o.was_asked(m2) && o.verify(m2, t);
        const bool other_ok = o.verify(other, t);
        accepted += ok;
        rejected_other += !other_ok;
        queries += o.queries;
        if (k == 0)
            std::printf("toy32(m || K), key 1: tag(m1) = %08x presented for m2 (never asked): %s; "
                        "for 64 x 'z': %s\n",
                        be32(t), ok ? "accepted" : "rejected", other_ok ? "accepted" : "rejected");
    }
    std::printf("toy32(m || K): forged tag for m2 accepted for %ld of %d keys, control rejected %ld of %d, "
                "tag queries %ld\n",
                accepted, keys, rejected_other, keys, queries);

    // Step 4: the same pair and keys against HMAC-toy32.
    long hmac_accepted = 0;
    for (int k = 0; k < keys; ++k) {
        oracle o(hmac_toy, key[k]);
        const bytes t = o.tag(m1);
        const bool ok = !o.was_asked(m2) && o.verify(m2, t);
        hmac_accepted += ok;
        if (k == 0)
            std::printf("HMAC-toy32, key 1: tag(m1) = %08x presented for m2: %s (internal check: tag(m2) = %08x)\n",
                        be32(t), ok ? "accepted" : "rejected", be32(hmac_toy(key[k], m2)));
    }
    std::printf("HMAC-toy32: forged tag for m2 accepted for %ld of %d keys\n", hmac_accepted, keys);
    const bytes in_block = key_block(hmac_k0(hash_of<toy32>(), toy32::block_size, key[0]), ipad);
    std::printf("internal check, key 1: chain(IV, K0^ipad) = %08x, chain(.., m1) = %08x, chain(.., m2) = %08x\n",
                toy32::chain(toy32::iv, in_block), toy32::chain(toy32::iv, concat(in_block, m1)),
                toy32::chain(toy32::iv, concat(in_block, m2)));

    std::printf("summary: toy32(m || K) costs %llu offline compressions + 1 tag query per key; "
                "the pair forges HMAC-toy32 for %ld of %d keys\n",
                (unsigned long long)compressions, hmac_accepted, keys);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra prefix.cpp -o prefix && ./prefix
# -> toy32("abc") = ba7816bf, SHA-256("abc") word 0 = ba7816bf (FIPS 180-2 B.1): match
# -> offline: m1 = block 45501, m2 = block 62569, chain(IV, m1) = chain(IV, m2) = 80949d09
# -> offline: 62570 compressions, predicted mean sqrt(pi/2 * 2^32) = 82137, 5%..95% range 20991..160416
# -> offline: toy32(m1) = 47b17cba, toy32(m2) = 47b17cba
# -> toy32(m || K), key 1: tag(m1) = 412537fd presented for m2 (never asked): accepted; for 64 x 'z': rejected
# -> toy32(m || K): forged tag for m2 accepted for 5 of 5 keys, control rejected 5 of 5, tag queries 5
# -> HMAC-toy32, key 1: tag(m1) = 368eca85 presented for m2: rejected (internal check: tag(m2) = e8afa8e3)
# -> HMAC-toy32: forged tag for m2 accepted for 0 of 5 keys
# -> internal check, key 1: chain(IV, K0^ipad) = 1a3c7759, chain(.., m1) = 5ba02251, chain(.., m2) = 9e48a2ea
# -> summary: toy32(m || K) costs 62570 offline compressions + 1 tag query per key; the pair forges HMAC-toy32 for 0 of 5 keys
```

</details>

- **Tìm cặp va chạm tốn 62 570 lần nén, không cần khóa.** Con số nằm giữa phân vị 5% và 95% của nghịch lý ngày sinh. Hai message cùng dài 64 byte, nên `toy32` của chúng cũng trùng.
- **Một tag giả được $H(m \,\|\, K)$ với mọi khóa.** $m_1 \,\|\, K$ và $m_2 \,\|\, K$ cùng dài 80 byte. Sau block đầu, hai chaining value bằng nhau, và phần còn lại là $K$ cùng padding giống hệt nhau. Năm khóa, năm lần xin tag, năm lần giả mạo được chấp nhận.
- **Cùng cặp đó không giả được HMAC-toy32.** Lần băm trong nén $m_1$ và $m_2$ từ chaining value sau block $K_0 \oplus \mathrm{ipad}$, không từ IV, và chaining value đó phụ thuộc khóa. Dòng `internal check` cho thấy hai chaining value sau $m_1$ và $m_2$ khác nhau.
- **Hai tấn công cùng tốn cỡ $2^{16}$ việc, nhưng khác loại việc.** Với $H(m \,\|\, K)$, đó là 62 570 lần nén offline, chạy song song được, cộng một tag. Với HMAC, đó là trung vị 66 403 tag do người giữ khóa tính với cùng một khóa (lab trước). Đây là khác biệt mà RFC 2104 mục 6 nêu (mục 6.2).

Con số $2C$ ở mục 5 nói về độ an toàn của khóa. Tấn công ở mục này không tìm khóa mà giả tag, và cần cỡ $2^{n/2}$ tag do chính người giữ khóa tính, nên hai con số đo hai việc khác nhau.

### 6.4. Cắt ngắn tag

HMAC cho phép chỉ gửi $\lambda$ bit bên trái của tag ([RFC 2104 mục 5](https://www.rfc-editor.org/rfc/rfc2104#section-5), [FIPS 198-1 mục 5](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.198-1.pdf#page=11)). Tag ngắn hơn làm việc đoán bừa dễ hơn: mỗi lần đoán đúng với xác suất $2^{-\lambda}$. Nó không làm tấn công ở mục 6.3 rẻ đi, vì tấn công đó cần va chạm của chaining value $n$ bit, không phụ thuộc $\lambda$.

<div align="center">

| Nguồn | Độ dài tag tối thiểu |
|:---|:---|
| [RFC 2104 mục 5](https://www.rfc-editor.org/rfc/rfc2104#section-5) | Không dưới nửa digest và không dưới 80 bit. Tên gọi là HMAC-H-t, như HMAC-SHA1-80 |
| [SP 800-107r1 mục 5.3.3 và 5.3.5](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-107r1.pdf#page=17) | Ít nhất 32 bit. 64 bit là độ dài thường chấp nhận được, dưới 64 bit thì không khuyến khích |
| [SP 800-224 bản nháp, R7 và R8](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-224.ipd.pdf#page=16) | Ít nhất 32 bit, giữ nguyên suốt đời khóa. Dưới 64 bit chỉ dùng sau khi phân tích rủi ro. Hệ thống phải đặt số lần kiểm sai tối đa cho mỗi khóa |

</div>

[SP 800-107r1 mục 5.3.5](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-107r1.pdf#page=18) tính xác suất chấp nhận một tag giả là $2^{-(\lambda - t)}$, với $2^{t}$ là số lần kiểm sai mà hệ thống cho phép với mỗi khóa. Ví dụ của chính tài liệu: tag 32 bit, cho phép $2^{12}$ lần kiểm sai, thì xác suất là $2^{-20}$. Giới hạn số lần kiểm sai vì vậy quan trọng ngang độ dài tag. Độ dài tag cũng phải cố định theo khóa, như R7 của SP 800-224 đòi. Bên kiểm lấy độ dài theo tag nhận được thì một tag 1 byte qua được sau tối đa 256 lần thử.

Note này gặp ba chỗ cắt tag: `verify_data` 12 byte của Finished trong TLS 1.2 (mục 9.2), ca 5 của RFC 2202 và RFC 4231 (mục 4.1), và mã HOTP chỉ giữ 31 bit rồi lấy 6 chữ số thập phân (mục 10.1).

Cắt tag HMAC khác với việc SHA-384 cắt chaining value. SHA-384 bỏ 128 bit của chaining value 512 bit, và nhờ đó chặn được length extension ([sha384.md](../sha/sha384/sha384.md) mục 7). HMAC không cần giấu bit nào cho việc đó, vì tag đã là kết quả của lần băm ngoài.

## 7. So sánh tag

Bên nhận phải so tag nhận được với tag tự tính trong thời gian không phụ thuộc vị trí byte khác đầu tiên. Vòng so dừng ở byte khác đầu tiên chạy lâu hơn khi phần đầu của tag gửi tới đúng nhiều byte hơn. Kẻ tấn công đo được thời gian đó thì dò ra tag đúng từng byte một.

> So tag bằng hàm có thời gian không phụ thuộc nội dung, như `CRYPTO_memcmp()` hay `hmac.compare_digest()`. `memcmp()` và `==` không hứa điều đó, kể cả khi đo thấy thời gian phẳng ở 32 byte.

Các nguồn đều nói rõ điều này:

- Man page `memcmp(3)` của Ubuntu 22.04, mục NOTES: không dùng `memcmp()` để so dữ liệu bí mật, vì thời gian CPU phụ thuộc số byte bằng nhau ([manpages.ubuntu.com](https://manpages.ubuntu.com/manpages/jammy/man3/memcmp.3.html)).
- `CRYPTO_memcmp()` của OpenSSL tốn thời gian phụ thuộc độ dài, không phụ thuộc nội dung ([CRYPTO_memcmp(3)](https://docs.openssl.org/3.0/man3/CRYPTO_memcmp/)). Python có `hmac.compare_digest()`, và từ bản 3.10 hàm này dùng `CRYPTO_memcmp()` khi có ([tài liệu Python 3.10](https://docs.python.org/3.10/library/hmac.html#hmac.compare_digest)).
- JWS dùng HMAC bắt buộc (MUST) so tag trong thời gian hằng ([RFC 7518 mục 3.2](https://www.rfc-editor.org/rfc/rfc7518#section-3.2)). GitHub khuyên không dùng `==` khi kiểm chữ ký webhook ([GitHub Docs](https://docs.github.com/en/webhooks/using-webhooks/validating-webhook-deliveries)).

`tags_equal()` trong [code/hmac.hpp](code/hmac.hpp#L111-L120) làm như bản C của `CRYPTO_memcmp()` ([cpuid.c dòng 175-195](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/cpuid.c#L175-L195)). Nó OR mọi hiệu XOR lại rồi kiểm một lần ở cuối. Con trỏ `volatile` buộc compiler đọc đủ mọi byte. Comment trong cpuid.c ghi rằng chuẩn C không bắt buộc điều này, nhưng các compiler làm vậy trong thực tế ([dòng 176-179](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/cpuid.c#L176-L179)). Lab dưới đây cho thấy, với g++ 11 và `-O2`, thời gian của `tags_equal()` không đổi theo vị trí.

Chương trình dưới đây đo thời gian so hai tag HMAC-SHA-256 32 byte, theo vị trí byte khác đầu tiên, với bốn hàm: vòng dừng sớm tự viết, `tags_equal()`, `CRYPTO_memcmp()` và `memcmp()` của glibc. Cách đo theo [sha256.md](../sha/sha256/sha256.md) mục 9.1: đếm chu kỳ CPU bằng một chuỗi lệnh `xor` phụ thuộc nhau, và chạy trên CPU 2, một luồng của P-core. CPU 1 là luồng còn lại của cùng lõi. Tác vụ chạy trên CPU 1 tranh đơn vị thực thi với lab và làm số chu kỳ tăng, nên dòng cuối của Output in mức bận của CPU 1 trong lúc đo. Mỗi con số là trung vị (median) của 5 lần chạy, mỗi lần 4 đoạn 50 ms, và mỗi lần gọi đo so cùng một cặp 1000 lần. Cột `early exit` ghi thêm khoảng min-max của 5 lần chạy. Ba cột còn lại chỉ ghi trung vị, và độ dao động lớn nhất của từng cột nằm ở bốn dòng ngay sau bảng. Phần cuối đo riêng `memcmp()` trên 1024 byte, kèm khoảng min-max.

<details>
<summary>Code</summary>

```cpp
// Time to compare two HMAC-SHA-256 tags (32 bytes) against the index of the
// first differing byte, for an early-exit loop, tags_equal() from
// code/hmac.hpp, OpenSSL CRYPTO_memcmp and glibc memcmp; then memcmp alone on
// 1024 bytes. Cycles use the xor-chain clock of sha256.md 9.1: median and
// min-max of 5 runs of 4 slices of 50 ms, one slice = many calls of
// 1000 comparisons of one pair.
//   g++ -std=c++17 -O2 -Wall -Wextra compare.cpp -o compare -lcrypto
//   taskset -c 2 ./compare
#include "code/hmac.hpp"
#include "../sha/sha256/code/sha256.hpp"
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <sched.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using clk = std::chrono::steady_clock;
static double since(clk::time_point t0) { return std::chrono::duration<double>(clk::now() - t0).count(); }

static double hz() {
    const long iters = 1000000;
    long c = iters, x = 1, y = 3;
    const auto t0 = clk::now();
    asm volatile("1:\n\t.rept 8\n\txor %2, %1\n\t.endr\n\tdec %0\n\tjnz 1b" : "+r"(c), "+r"(x) : "r"(y));
    return 8.0 * iters / since(t0);
}

const int reps = 1000;

// Cycles per comparison: median, min, max of 5 runs.
template <class F>
static std::vector<double> measure(F f) {
    std::vector<double> runs;
    for (int run = 0; run < 5; ++run) {
        double cycles = 0, calls = 0;
        for (int slice = 0; slice < 4; ++slice) {
            const double f0 = hz();
            const auto t0 = clk::now();
            double s = 0;
            do {
                f();
                calls += reps;
                s = since(t0);
            } while (s < 0.05);
            cycles += s * (f0 + hz()) / 2;
        }
        runs.push_back(cycles / calls);
    }
    std::sort(runs.begin(), runs.end());
    return {runs[2], runs[0], runs[4]};
}

static long busy_jiffies(int cpu, long* total) {
    std::ifstream in("/proc/stat");
    std::string line, name = "cpu" + std::to_string(cpu);
    while (std::getline(in, line)) {
        std::istringstream s(line);
        std::string n;
        s >> n;
        if (n != name)
            continue;
        long v[8] = {}, t = 0;
        for (long& x : v) {
            s >> x;
            t += x;
        }
        *total = t;
        return t - v[3] - v[4];
    }
    return 0;
}

// How a naive verifier writes it. noinline keeps it one function, so
// objdump shows its loop and every call runs the same code.
__attribute__((noinline)) static bool early_exit(const bytes& a, const bytes& b) {
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i] != b[i])
            return false;
    return true;
}
static bool crypto_memcmp(const bytes& a, const bytes& b) { return CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0; }
// The size is not a compile-time constant, so g++ cannot expand memcmp
// inline: every call goes through the PLT to the glibc IFUNC target.
static bool glibc_memcmp(const bytes& a, const bytes& b) { return std::memcmp(a.data(), b.data(), a.size()) == 0; }

using compare_func = bool (*)(const bytes&, const bytes&);

// Repeats one comparison reps times. The empty asm takes the result as an
// input, so the comparison cannot be dropped, and clobbers "memory", so the
// compiler must assume both tags changed and cannot hoist the comparison
// out of the loop or merge two iterations.
static std::vector<double> time_pair(compare_func f, const bytes& a, const bytes& b) {
    return measure([&] {
        for (int r = 0; r < reps; ++r) {
            const bool eq = f(a, b);
            asm volatile("" : : "r"(eq) : "memory");
        }
    });
}

// Copy of a with byte i flipped; i = size means an equal copy.
static bytes differ_at(const bytes& a, std::size_t i) {
    bytes b = a;
    if (i < b.size())
        b[i] ^= 0x01;
    return b;
}

int main() {
    long t0 = 0, t1 = 0;
    const long b0 = busy_jiffies(1, &t0);
    const char* names[] = {"early exit", "tags_equal", "CRYPTO_memcmp", "memcmp"};
    const compare_func funcs[] = {early_exit, tags_equal, crypto_memcmp, glibc_memcmp};

    const bytes key(32, 0x0b), msg = {'H', 'i', ' ', 'T', 'h', 'e', 'r', 'e'};
    const bytes tag = hmac(hash_of<sha256>(), sha256::block_size, key, msg);
    unsigned char ref[32];
    unsigned int len = 0;
    HMAC(EVP_sha256(), key.data(), key.size(), msg.data(), msg.size(), ref, &len);
    std::printf("tag is HMAC-SHA-256, %zu bytes, same as OpenSSL HMAC(): %s\n", tag.size(),
                len == tag.size() && std::memcmp(ref, tag.data(), len) == 0 ? "yes" : "no");

    bool agree = true;
    for (std::size_t i = 0; i <= tag.size(); ++i)
        for (compare_func f : funcs)
            agree &= f(tag, differ_at(tag, i)) == (i == tag.size());
    std::printf("each function says equal only for the equal copy: %s\n", agree ? "yes" : "no");

    std::vector<std::vector<double>> med(4), lo(4), hi(4);
    std::printf("cycles per comparison: median (min-max of 5 runs) for the early exit, median for the others\n");
    std::printf("first diff  %-20s %13s %13s %13s\n", names[0], names[1], names[2], names[3]);
    for (std::size_t i = 0; i <= tag.size(); ++i) {
        const bytes other = differ_at(tag, i);
        std::string row = i == tag.size() ? "equal" : std::to_string(i);
        std::printf("%-11s", row.c_str());
        for (int k = 0; k < 4; ++k) {
            const auto r = time_pair(funcs[k], tag, other);
            med[k].push_back(r[0]);
            lo[k].push_back(r[1]);
            hi[k].push_back(r[2]);
            if (k == 0)
                std::printf(" %5.1f (%4.1f-%4.1f)  ", r[0], r[1], r[2]);
            else
                std::printf(" %13.1f", r[0]);
        }
        std::printf("\n");
    }
    for (int k = 0; k < 4; ++k) {
        double spread = 0;
        for (std::size_t j = 0; j < med[k].size(); ++j)
            spread = std::max(spread, (hi[k][j] - lo[k][j]) / med[k][j]);
        std::printf("%-13s 5-run min-max at most %.1f%% of median, slope 0..31: %+.2f cycles/byte\n", names[k],
                    100 * spread, (med[k][31] - med[k][0]) / 31);
    }

    bytes big(1024);
    for (std::size_t i = 0; i < big.size(); ++i)
        big[i] = static_cast<std::uint8_t>(tag[i % 32] + i / 32);
    std::printf("memcmp on %zu bytes, first byte at address mod 32 = %zu, first diff -> cycles (min-max)\n",
                big.size(), reinterpret_cast<std::uintptr_t>(big.data()) % 32);
    for (std::size_t i : {0, 31, 32, 64, 96, 128, 255, 256, 384, 512, 768, 1023, 1024}) {
        const auto r = time_pair(glibc_memcmp, big, differ_at(big, i));
        std::string row = i == big.size() ? "equal" : std::to_string(i);
        std::printf("  %-6s %6.1f (%.1f-%.1f)\n", row.c_str(), r[0], r[1], r[2]);
    }

    const long b1 = busy_jiffies(1, &t1);
    std::printf("cpu %d, cpu 1 busy %.0f%%\n", sched_getcpu(), 100.0 * (b1 - b0) / std::max(1L, t1 - t0));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra compare.cpp -o compare -lcrypto
taskset -c 2 ./compare
# -> tag is HMAC-SHA-256, 32 bytes, same as OpenSSL HMAC(): yes
# -> each function says equal only for the equal copy: yes
# -> cycles per comparison: median (min-max of 5 runs) for the early exit, median for the others
# -> first diff  early exit              tags_equal CRYPTO_memcmp        memcmp
# -> 0             6.6 ( 6.3- 6.7)            46.1          55.7          10.1
# -> 1             7.8 ( 7.8- 7.9)            46.0          55.7          10.1
# -> 2            10.0 (10.0-10.1)            45.7          56.0          10.1
# -> 3            11.6 (11.5-11.6)            46.0          56.0          10.1
# -> 4            15.3 (15.0-15.4)            46.0          56.0          10.1
# -> 5            13.7 (13.6-13.8)            46.1          55.3          10.1
# -> 6            15.3 (15.2-15.4)            45.8          55.2          10.1
# -> 7            16.3 (16.3-16.4)            46.0          55.0          10.1
# -> 8            19.5 (19.4-19.6)            46.2          55.2          10.1
# -> 9            20.4 (18.8-20.6)            46.0          54.9          10.1
# -> 10           22.1 (19.6-24.7)            46.1          55.2          10.1
# -> 11           28.6 (22.2-29.1)            46.3          55.2          10.1
# -> 12           29.7 (29.6-29.9)            46.2          55.1          10.2
# -> 13           22.8 (22.4-22.9)            46.1          55.1          10.1
# -> 14           23.5 (23.3-23.7)            45.9          55.0          10.1
# -> 15           26.6 (24.6-27.0)            46.4          55.3          10.1
# -> 16           25.7 (25.4-25.7)            46.2          55.1          10.1
# -> 17           26.8 (26.5-27.2)            46.2          55.0          10.1
# -> 18           27.9 (27.8-28.0)            46.1          54.9          10.1
# -> 19           29.2 (28.9-29.7)            46.0          55.2          10.0
# -> 20           30.3 (29.9-30.7)            46.3          55.2          10.1
# -> 21           31.2 (31.0-31.4)            46.1          55.4          10.1
# -> 22           32.3 (32.1-32.8)            46.2          55.2          10.2
# -> 23           33.3 (33.2-33.3)            46.2          55.3          10.1
# -> 24           34.4 (34.3-34.8)            46.0          55.4          10.1
# -> 25           35.5 (35.1-35.6)            45.8          55.2          10.1
# -> 26           37.0 (36.5-37.9)            46.4          55.2          10.1
# -> 27           37.4 (37.2-37.6)            46.3          54.9          10.1
# -> 28           38.8 (38.5-39.6)            46.1          55.2          10.1
# -> 29           39.6 (39.5-39.7)            46.3          54.9          10.1
# -> 30           40.5 (40.4-40.9)            45.9          55.1          10.2
# -> 31           41.9 (41.5-42.4)            46.0          55.5          10.1
# -> equal        44.0 (43.8-44.2)            46.2          54.8          10.1
# -> early exit    5-run min-max at most 24.1% of median, slope 0..31: +1.14 cycles/byte
# -> tags_equal    5-run min-max at most 11.0% of median, slope 0..31: -0.00 cycles/byte
# -> CRYPTO_memcmp 5-run min-max at most 2.9% of median, slope 0..31: -0.01 cycles/byte
# -> memcmp        5-run min-max at most 6.2% of median, slope 0..31: -0.00 cycles/byte
# -> memcmp on 1024 bytes, first byte at address mod 32 = 16, first diff -> cycles (min-max)
# ->   0        10.0 (10.0-10.2)
# ->   31       10.1 (9.9-10.1)
# ->   32       11.2 (11.1-11.3)
# ->   64       13.0 (12.8-13.1)
# ->   96       15.3 (15.1-15.8)
# ->   128      22.1 (21.8-22.3)
# ->   255      28.0 (27.7-28.1)
# ->   256      28.0 (27.9-28.1)
# ->   384      34.1 (33.8-34.3)
# ->   512      40.8 (40.5-41.2)
# ->   768      52.2 (52.0-52.5)
# ->   1023     59.8 (58.8-59.9)
# ->   equal    58.8 (58.7-59.1)
# -> cpu 2, cpu 1 busy 0%
```

</details>

Lệnh dưới đây in hàm `early_exit` đã dịch, tới lệnh `ret` đầu tiên, để thấy vòng lặp từng byte:

<details>
<summary>Output</summary>

```bash
objdump -d --no-show-raw-insn compare | awk '/<_ZL10early_exit.*>:$/,/ret/' | expand | sed 's/ *$//'
# -> 00000000000037f0 <_ZL10early_exitRKSt6vectorIhSaIhEES3_>:
# ->     37f0:       endbr64
# ->     37f4:       mov    (%rdi),%r8
# ->     37f7:       mov    0x8(%rdi),%rax
# ->     37fb:       xor    %r9d,%r9d
# ->     37fe:       mov    (%rsi),%rcx
# ->     3801:       mov    0x8(%rsi),%rdx
# ->     3805:       sub    %r8,%rax
# ->     3808:       sub    %rcx,%rdx
# ->     380b:       cmp    %rax,%rdx
# ->     380e:       jne    3836 <_ZL10early_exitRKSt6vectorIhSaIhEES3_+0x46>
# ->     3810:       test   %rdx,%rdx
# ->     3813:       je     3840 <_ZL10early_exitRKSt6vectorIhSaIhEES3_+0x50>
# ->     3815:       xor    %eax,%eax
# ->     3817:       jmp    3829 <_ZL10early_exitRKSt6vectorIhSaIhEES3_+0x39>
# ->     3819:       nopl   0x0(%rax)
# ->     3820:       add    $0x1,%rax
# ->     3824:       cmp    %rdx,%rax
# ->     3827:       je     3840 <_ZL10early_exitRKSt6vectorIhSaIhEES3_+0x50>
# ->     3829:       movzbl (%rcx,%rax,1),%esi
# ->     382d:       cmp    %sil,(%r8,%rax,1)
# ->     3831:       je     3820 <_ZL10early_exitRKSt6vectorIhSaIhEES3_+0x30>
# ->     3833:       xor    %r9d,%r9d
# ->     3836:       mov    %r9d,%eax
# ->     3839:       ret
```

</details>

Lệnh dưới đây kiểm `memcmp()` của glibc chạy bản cài nào trên CPU đo. Điểm dừng chỉ bắt các lần gọi so 32 byte: `$rdx` là tham số thứ ba, độ dài, theo quy ước gọi hàm x86-64.

<details>
<summary>Output</summary>

```bash
gdb -q -batch -ex 'set breakpoint pending on' -ex 'break __memcmp_avx2_movbe if $rdx == 32' -ex run -ex 'bt 2' ./compare 2>&1 | grep -E '^(Breakpoint 1,|#)'
# -> Breakpoint 1, __memcmp_avx2_movbe () at ../sysdeps/x86_64/multiarch/memcmp-avx2-movbe.S:71
# -> #0  __memcmp_avx2_movbe () at ../sysdeps/x86_64/multiarch/memcmp-avx2-movbe.S:71
# -> #1  0x000055555555680b in main ()
```

</details>

- **Vòng dừng sớm tăng trung bình 1.14 chu kỳ mỗi byte**, từ 6.6 chu kỳ khi byte 0 khác tới 41.9 chu kỳ khi byte 31 khác. Phép tính (41.9 - 6.6) / 31 = 1.14 cho đúng số ở dòng `slope` của Output. Output của `objdump` ở trên cho thấy thân vòng là 6 lệnh mỗi byte, từ địa chỉ `3820` tới `3831`. Lệnh `je` ở `3831` quay về đầu vòng khi hai byte bằng nhau, còn khi chúng khác nhau thì hàm trả về ngay. Các bước không đều của đường cong được xét ngay sau danh sách này.
- **`tags_equal()` và `CRYPTO_memcmp()` không đổi theo vị trí**: trung vị nằm trong 45.7-46.4 và 54.8-56.0 chu kỳ ở cả 33 dòng, độ dốc -0.00 và -0.01 chu kỳ mỗi byte. Bản assembly x86-64 của `CRYPTO_memcmp()` chỉ có nhánh riêng cho độ dài 16 byte ([x86_64cpuid.pl dòng 288-297](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/x86_64cpuid.pl#L288-L297)). Với 32 byte, nó chạy một vòng lặp từng byte không có lối thoát giữa chừng ([dòng 300-309](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/x86_64cpuid.pl#L300-L309)).
- **`memcmp()` trên 32 byte cũng không đổi theo vị trí, nhưng chỉ do cách cài.** Trung vị của nó nằm trong 10.0-10.2 chu kỳ ở cả 33 dòng. glibc 2.35 chọn bản cài `memcmp()` theo tính năng của CPU ([ifunc-memcmp.h dòng 22-57](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86_64/multiarch/ifunc-memcmp.h#L22-L57)), và trên CPU đo, gdb cho thấy bản được chọn là `__memcmp_avx2_movbe`. Bản này so cả 32 byte trong một thanh ghi vector, không có nhánh nào theo vị trí byte khác ([memcmp-avx2-movbe.S dòng 81-92](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86_64/multiarch/memcmp-avx2-movbe.S#L81-L92)). Khi có byte khác, nó tìm byte đầu tiên bằng `tzcnt` ([dòng 153-167](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86_64/multiarch/memcmp-avx2-movbe.S#L153-L167)). Khi hai tag bằng nhau, nó so lại đúng vector đó một lần nữa ([dòng 334-340](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86_64/multiarch/memcmp-avx2-movbe.S#L334-L340)).
- **Trên 1024 byte, `memcmp()` lộ vị trí theo từng khối.** Bốn vector 32 byte đầu được so riêng từng cái, nên thời gian tăng theo từng vector ở 128 byte đầu ([dòng 81-117](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86_64/multiarch/memcmp-avx2-movbe.S#L81-L117)). Sau đó vòng lặp chính so 128 byte mỗi vòng, bắt đầu từ byte 128 nhưng với địa chỉ làm tròn xuống bội của 32 ([dòng 236-271](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86_64/multiarch/memcmp-avx2-movbe.S#L236-L271)). Địa chỉ đầu ở đây lệch 16 byte so với bội của 32 (dòng `address mod 32 = 16`), nên byte 128 được làm tròn về byte 112. Các cửa sổ 128 byte vì vậy bắt đầu ở byte 112, 240, 368 và cứ thế, và vòng đầu so lại 16 byte từ 112 tới 127. Byte 255 và 256 cùng nằm trong cửa sổ từ byte 240, nên tốn như nhau.
- **Mỗi cửa sổ 128 byte thêm khoảng 6 chu kỳ.** Từ byte 128 tới byte 768 có 5 bước cửa sổ, và (52.2 - 22.1) / 5 ≈ 6.0 chu kỳ mỗi bước. `memcmp()` không hứa thời gian hằng, và độ phẳng ở 32 byte chỉ đúng cho bản cài, độ dài và CPU đã đo.

Đường cong của vòng dừng sớm không tăng đều ở từng bước. Khoảng min-max cho thấy đó không phải nhiễu. Cả 5 lần chạy ở vị trí 12 (29.6-29.9 chu kỳ) đều chậm hơn mọi lần chạy ở vị trí 13 (22.4-22.9). Tương tự, vị trí 5 (13.6-13.8) nhanh hơn vị trí 4 (15.0-15.4) ở mọi lần chạy. Lệnh dưới đây kiểm xem các bước giảm này đến từ phép so hay từ bản build. Nó build lại cùng mã nguồn với hai giá trị khác của cờ căn lề vòng lặp `-falign-loops` của g++. Với bản gốc và hai bản mới, nó in địa chỉ lệnh `add` đầu vòng và lệnh `cmp` so byte trong `early_exit`. Sau đó nó chạy từng bản trên CPU 2, và chỉ giữ các vị trí 4, 5, 10 tới 14, 22 tới 24 và 31 của cột `early exit`, cùng dòng độ dốc:

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra compare.cpp -o compare -lcrypto
g++ -std=c++17 -O2 -Wall -Wextra -falign-loops=1 compare.cpp -o compare_a1 -lcrypto
g++ -std=c++17 -O2 -Wall -Wextra -falign-loops=64 compare.cpp -o compare_a64 -lcrypto
for b in compare compare_a1 compare_a64; do objdump -d --no-show-raw-insn $b | awk '/<_ZL10early_exit.*>:$/,/ret/' | grep -E 'add +\$0x1,%rax|cmp +%sil' | expand | sed 's/ *$//'; done
# ->     3820:       add    $0x1,%rax
# ->     382d:       cmp    %sil,(%r8,%rax,1)
# ->     3810:       add    $0x1,%rax
# ->     381d:       cmp    %sil,(%r8,%rax,1)
# ->     38b0:       add    $0x1,%rax
# ->     38bd:       cmp    %sil,(%r8,%rax,1)
taskset -c 2 ./compare | awk '/^(4|5|10|11|12|13|14|22|23|24|31) /{print substr($0,1,29)} /^early exit |busy/'
# -> 4            15.3 (15.0-15.4)
# -> 5            13.7 (13.6-13.8)
# -> 10           22.1 (19.6-24.7)
# -> 11           28.6 (22.2-29.1)
# -> 12           29.7 (29.6-29.9)
# -> 13           22.8 (22.4-22.9)
# -> 14           23.5 (23.3-23.7)
# -> 22           32.3 (32.1-32.8)
# -> 23           33.3 (33.2-33.3)
# -> 24           34.4 (34.3-34.8)
# -> 31           41.9 (41.5-42.4)
# -> early exit    5-run min-max at most 24.1% of median, slope 0..31: +1.14 cycles/byte
# -> cpu 2, cpu 1 busy 0%
taskset -c 2 ./compare_a1 | awk '/^(4|5|10|11|12|13|14|22|23|24|31) /{print substr($0,1,29)} /^early exit |busy/'
# -> 4            15.3 (15.2-15.5)
# -> 5            13.6 (13.6-13.7)
# -> 10           24.6 (22.2-24.7)
# -> 11           28.8 (28.1-29.0)
# -> 12           30.0 (29.8-30.1)
# -> 13           22.6 (22.5-22.7)
# -> 14           23.6 (23.4-23.8)
# -> 22           32.0 (31.3-32.2)
# -> 23           33.0 (32.5-33.5)
# -> 24           34.6 (34.3-35.6)
# -> 31           41.9 (41.7-42.0)
# -> early exit    5-run min-max at most 9.9% of median, slope 0..31: +1.14 cycles/byte
# -> cpu 2, cpu 1 busy 0%
taskset -c 2 ./compare_a64 | awk '/^(4|5|10|11|12|13|14|22|23|24|31) /{print substr($0,1,29)} /^early exit |busy/'
# -> 4            17.3 (17.2-17.5)
# -> 5            19.3 (19.2-19.4)
# -> 10           31.9 (31.5-32.0)
# -> 11           36.4 (36.1-36.6)
# -> 12           34.2 (33.7-34.4)
# -> 13           36.1 (36.0-36.3)
# -> 14           38.2 (37.9-38.4)
# -> 22           55.3 (55.2-55.7)
# -> 23           70.7 (66.4-71.6)
# -> 24           85.9 (84.9-86.8)
# -> 31           90.6 (89.8-91.0)
# -> early exit    5-run min-max at most 7.3% of median, slope 0..31: +2.70 cycles/byte
# -> cpu 2, cpu 1 busy 0%
```

</details>

- **Bản `-falign-loops=1` giữ nguyên hình.** Vòng dời từ `3820` về `3810`, nhưng vị trí 12 vẫn chậm hơn vị trí 13 (30.0 so với 22.6 chu kỳ). Vị trí 5 vẫn nhanh hơn vị trí 4 (13.6 so với 15.3), và độ dốc vẫn +1.14.
- **Bản `-falign-loops=64` cho hình khác hẳn.** Vòng nằm ở `38b0`. Bước giảm nay ở từ vị trí 11 sang 12 (36.4 xuống 34.2), không còn ở 4 sang 5 hay 12 sang 13. Từ vị trí 22 tới 24, mỗi bước tăng khoảng 15 chu kỳ (55.3, 70.7, 85.9), và độ dốc lên +2.70.
- **Ở cả ba bản, thời gian tăng theo vị trí byte khác đầu tiên**, trung bình từ 1.14 tới 2.70 chu kỳ mỗi byte. Ba bản cùng mã nguồn và cùng dữ liệu, chỉ khác một cờ compiler làm code dời chỗ. Các bước giảm vì vậy là đặc điểm của bản build, không phải của phép so. Lab không đọc được bộ đếm hiệu năng (performance counter) của CPU, vì `perf_event_paranoid` bằng 4 ([sha256.md](../sha/sha256/sha256.md) mục 9.1), nên note không chỉ ra bộ phận nào của CPU gây ra chúng.

Vòng dừng sớm cho kẻ tấn công dò từng byte. Họ giữ phần đầu đã biết và thử cả 256 giá trị của byte kế tiếp. 255 giá trị sai dừng vòng ở cùng một vị trí, còn giá trị đúng đẩy chỗ dừng sang vị trí sau, nên thời gian kiểm của nó khác 255 giá trị kia. Trong Output đầu tiên của mục này, 28 trên 31 bước từ một vị trí sang vị trí kế tiếp làm thời gian tăng, và tính cả 31 bước thì thời gian tăng trung bình 1.14 chu kỳ mỗi bước. Bước giảm lớn nhất, từ vị trí 12 sang 13, làm thời gian giảm 29.7 - 22.8 = 6.9 chu kỳ. Kẻ tấn công không cần biết chiều, chỉ cần tìm giá trị có thời gian khác các giá trị còn lại. Một tag 32 byte vì vậy cần tối đa 32 × 256 = 8192 giá trị thử, thay vì $2^{256}$. Mỗi giá trị phải thử lặp nhiều lần để chênh lệch cỡ một chu kỳ nổi lên trên nhiễu đo. Lab không đo mức nhiễu đó, nên note không ước lượng số lần lặp.

## 8. Chi phí và tính trước

Chi phí của HMAC đếm bằng số lần gọi hàm nén. Gọi $\ell$ là độ dài message tính bằng byte, cột `len` trong Output dưới đây. Với SHA-256 và khóa không dài hơn block:

$$
\begin{aligned}
\text{inner} &= 1 + \lceil (\ell + 9) / 64 \rceil \\
\text{outer} &= 1 + 1 \\
\text{full} &= \text{inner} + \text{outer}
\end{aligned}
$$

Số 1 đầu tiên của mỗi lần băm là block khóa. Lần băm ngoài chỉ thêm một block, vì 32 byte inner digest cùng 9 byte padding vừa trong 64 byte. Với SHA-384, thay 9 bằng 17 và 64 bằng 128. Khóa dài hơn block tốn thêm $\lceil (\lvert K \rvert + 9) / 64 \rceil$ lần nén để băm khóa, ở mỗi lần tính.

Hai block khóa chỉ phụ thuộc khóa. [RFC 2104 mục 4](https://www.rfc-editor.org/rfc/rfc2104#section-4) và [FIPS 198-1 mục 6](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.198-1.pdf#page=12) cho phép tính trước chaining value sau $K_0 \oplus \mathrm{ipad}$ và sau $K_0 \oplus \mathrm{opad}$, một lần cho mỗi khóa. Mọi lần băm sau đó bắt đầu từ hai giá trị này, và mỗi message tiết kiệm 2 lần nén. Hai tài liệu cũng đòi giữ hai giá trị đã lưu bí mật như khóa. Lý do: chúng là $k_2$ và $k_1$ của NMAC ở mục 6.2, nên ai có chúng thì tính được tag mà không cần $K$.

`hmac_precomputed` trong [code/hmac.hpp](code/hmac.hpp#L83-L105) làm đúng việc này. Hàm khởi tạo nén hai block khóa vào `inner_start` và `outer_start`. Mỗi lần tính tag, nó chép hai trạng thái đó rồi nén tiếp:

```cpp
bytes tag(const bytes& msg) const {
    Hash inner = inner_start;
    inner.update(msg.data(), msg.size());
    const auto d = inner.finish();
    Hash outer = outer_start;
    outer.update(d.data(), d.size());
    const auto t = outer.finish();
    return bytes(t.begin(), t.end());
}
```

Chương trình dưới đây đếm số lần nén bằng `on_block`, với HMAC đầy đủ và với `hmac_precomputed`, ở các độ dài message quanh ranh giới block. Với bản tính trước, `on_block` được gắn vào `inner_start` và `outer_start` sau khi khởi tạo, nên chỉ đếm các block nén cho một message. Cột `from block` là số thứ tự, đếm từ 0, của block đầu tiên mà bản chép nén. Mỗi số đếm được in cạnh số tính bằng công thức. Phần cuối là MAC của record CBC trong TLS 1.2, dùng ở mục 9.3.

<details>
<summary>Code</summary>

```cpp
// Counts SHA compression-function calls in HMAC: the full HMAC (inner and
// outer hash), HMAC with the two key blocks precomputed (RFC 2104 section 4),
// a key longer than the block, and the TLS 1.2 CBC record MAC of Lucky
// Thirteen. Every count is checked against a formula from the padding rule.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra blocks.cpp -o blocks && ./blocks

#include <cstdio>

#include "../sha/sha1/code/sha1.hpp"
#include "../sha/sha256/code/sha256.hpp"
#include "../sha/sha384/code/sha384.hpp"
#include "code/hmac.hpp"

using u64 = unsigned long long;

// ceil(a / b) for b > 0, also for negative a.
long long ceil_div(long long a, long long b) { return a / b + (a % b > 0); }

// A hash_func that appends the number of blocks it compressed to calls.
template <class Hash>
hash_func counting(std::vector<u64>& calls) {
    return [&calls](const bytes& data) {
        Hash ctx;
        u64 count = 0;
        ctx.on_block = [&count](std::uint64_t, const auto&) { ++count; };
        ctx.update(data.data(), data.size());
        const auto d = ctx.finish();
        calls.push_back(count);
        return bytes(d.begin(), d.end());
    };
}

bool all_match = true;

const char* verdict(bool ok) {
    all_match = all_match && ok;
    return ok ? "yes" : "no";
}

// One HMAC with a counting hash and one with precomputed key blocks.
// pad_min = 9 for SHA-256 (0x80 + 8-byte length), 17 for SHA-384.
template <class Hash>
void row(std::size_t key_len, std::size_t len, long long pad_min) {
    const long long b = Hash::block_size;
    const bytes key(key_len, 0x0b), msg(len, 'a');

    std::vector<u64> calls;
    const bytes tag = hmac(counting<Hash>(calls), b, key, msg);
    const bool long_key = calls.size() == 3;
    const u64 key_hash = long_key ? calls[0] : 0;
    const u64 inner = calls[calls.size() - 2], outer = calls.back();

    // Set after construction, so only the blocks of one message are counted.
    hmac_precomputed<Hash> pre(key);
    u64 pre_inner = 0, pre_outer = 0, first_inner = 0, first_outer = 0;
    pre.inner_start.on_block = [&](std::uint64_t i, const auto&) {
        if (pre_inner++ == 0) first_inner = i;
    };
    pre.outer_start.on_block = [&](std::uint64_t i, const auto&) {
        if (pre_outer++ == 0) first_outer = i;
    };
    const bool same_tag = tags_equal(pre.tag(msg), tag);

    const long long kl = key_len, ml = len;
    const long long p_key = kl > b ? ceil_div(kl + pad_min, b) : 0;
    const long long p_inner = 1 + ceil_div(ml + pad_min, b);
    const long long p_pre = ceil_div(ml + pad_min, b) + 1;
    const bool ok = (long long)key_hash == p_key && (long long)inner == p_inner &&
                    outer == 2 && (long long)(pre_inner + pre_outer) == p_pre && first_inner == 1 &&
                    first_outer == 1 && same_tag;

    const u64 full = key_hash + inner + outer, per_msg = pre_inner + pre_outer;
    std::printf("key %3zu  len %4zu  key hash %llu/%lld  inner %2llu/%-2lld  outer %llu/2  full %2llu  "
                "precomputed %2llu/%-2lld from block %llu,%llu  saved %llu  match %s\n",
                key_len, len, key_hash, p_key, inner, p_inner, outer, full, per_msg, p_pre,
                first_inner, first_outer, full - per_msg, verdict(ok));
}

// TLS 1.2 CBC record MAC (HMAC-SHA-1): input = seq_num(8) || type(1) ||
// version(2) || length(2) || plaintext(p), so len = 13 + p bytes.
void tls_row(std::size_t p, bool show_header) {
    bytes in = {0, 0, 0, 0, 0, 0, 0, 1, 0x17, 0x03, 0x03,
                std::uint8_t(p >> 8), std::uint8_t(p)};
    in.insert(in.end(), p, 'a');
    const long long len = in.size();

    if (show_header) {
        std::printf("MAC header for p %zu: seq_num ", p);
        for (int i = 0; i < 13; ++i)
            std::printf(i == 8 ? " | type %02x | version " : i == 11 ? " | length %02x" : "%02x", in[i]);
        std::puts("");
    }

    std::vector<u64> calls;
    hmac(counting<sha1>(calls), sha1::block_size, bytes(20, 0x0b), in);
    const u64 inner = calls[0], total = calls[0] + calls[1];
    const long long p_inner = 1 + ceil_div(len + 9, 64);
    const long long paper = ceil_div(len - 55, 64) + 4;
    std::printf("p %3zu  len = 13+p = %3lld  inner %llu (pred 1+ceil((len+9)/64) = %lld)  "
                "total %llu (paper ceil((len-55)/64)+4 = %lld)  match %s\n",
                p, len, inner, p_inner, total, paper,
                verdict((long long)inner == p_inner && (long long)total == paper));
}

int main() {
    std::puts("compressions as counted/predicted; \"from block\" = index of the first block a copy compresses");
    std::puts("HMAC-SHA-256 (block 64, padding >= 9 bytes), len = message bytes");
    for (std::size_t len : {0, 55, 56, 64, 119, 120, 1000})
        row<sha256>(32, len, 9);
    std::puts("HMAC-SHA-256, key of exactly one block and key longer than the block");
    row<sha256>(64, 0, 9);
    row<sha256>(100, 0, 9);
    std::puts("HMAC-SHA-384 (block 128, padding >= 17 bytes), len = message bytes");
    for (std::size_t len : {0, 111, 112, 128, 239, 240})
        row<sha384>(48, len, 17);
    std::puts("TLS 1.2 CBC record MAC, HMAC-SHA-1, p = plaintext bytes, len = MAC input bytes");
    for (std::size_t p : {0, 42, 43, 44, 55, 56, 106, 107})
        tls_row(p, p == 43);
    std::printf("all counts match the formulas and all tags agree: %s\n", all_match ? "yes" : "no");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra blocks.cpp -o blocks && ./blocks
# -> compressions as counted/predicted; "from block" = index of the first block a copy compresses
# -> HMAC-SHA-256 (block 64, padding >= 9 bytes), len = message bytes
# -> key  32  len    0  key hash 0/0  inner  2/2   outer 2/2  full  4  precomputed  2/2  from block 1,1  saved 2  match yes
# -> key  32  len   55  key hash 0/0  inner  2/2   outer 2/2  full  4  precomputed  2/2  from block 1,1  saved 2  match yes
# -> key  32  len   56  key hash 0/0  inner  3/3   outer 2/2  full  5  precomputed  3/3  from block 1,1  saved 2  match yes
# -> key  32  len   64  key hash 0/0  inner  3/3   outer 2/2  full  5  precomputed  3/3  from block 1,1  saved 2  match yes
# -> key  32  len  119  key hash 0/0  inner  3/3   outer 2/2  full  5  precomputed  3/3  from block 1,1  saved 2  match yes
# -> key  32  len  120  key hash 0/0  inner  4/4   outer 2/2  full  6  precomputed  4/4  from block 1,1  saved 2  match yes
# -> key  32  len 1000  key hash 0/0  inner 17/17  outer 2/2  full 19  precomputed 17/17 from block 1,1  saved 2  match yes
# -> HMAC-SHA-256, key of exactly one block and key longer than the block
# -> key  64  len    0  key hash 0/0  inner  2/2   outer 2/2  full  4  precomputed  2/2  from block 1,1  saved 2  match yes
# -> key 100  len    0  key hash 2/2  inner  2/2   outer 2/2  full  6  precomputed  2/2  from block 1,1  saved 4  match yes
# -> HMAC-SHA-384 (block 128, padding >= 17 bytes), len = message bytes
# -> key  48  len    0  key hash 0/0  inner  2/2   outer 2/2  full  4  precomputed  2/2  from block 1,1  saved 2  match yes
# -> key  48  len  111  key hash 0/0  inner  2/2   outer 2/2  full  4  precomputed  2/2  from block 1,1  saved 2  match yes
# -> key  48  len  112  key hash 0/0  inner  3/3   outer 2/2  full  5  precomputed  3/3  from block 1,1  saved 2  match yes
# -> key  48  len  128  key hash 0/0  inner  3/3   outer 2/2  full  5  precomputed  3/3  from block 1,1  saved 2  match yes
# -> key  48  len  239  key hash 0/0  inner  3/3   outer 2/2  full  5  precomputed  3/3  from block 1,1  saved 2  match yes
# -> key  48  len  240  key hash 0/0  inner  4/4   outer 2/2  full  6  precomputed  4/4  from block 1,1  saved 2  match yes
# -> TLS 1.2 CBC record MAC, HMAC-SHA-1, p = plaintext bytes, len = MAC input bytes
# -> p   0  len = 13+p =  13  inner 2 (pred 1+ceil((len+9)/64) = 2)  total 4 (paper ceil((len-55)/64)+4 = 4)  match yes
# -> p  42  len = 13+p =  55  inner 2 (pred 1+ceil((len+9)/64) = 2)  total 4 (paper ceil((len-55)/64)+4 = 4)  match yes
# -> MAC header for p 43: seq_num 0000000000000001 | type 17 | version 0303 | length 002b
# -> p  43  len = 13+p =  56  inner 3 (pred 1+ceil((len+9)/64) = 3)  total 5 (paper ceil((len-55)/64)+4 = 5)  match yes
# -> p  44  len = 13+p =  57  inner 3 (pred 1+ceil((len+9)/64) = 3)  total 5 (paper ceil((len-55)/64)+4 = 5)  match yes
# -> p  55  len = 13+p =  68  inner 3 (pred 1+ceil((len+9)/64) = 3)  total 5 (paper ceil((len-55)/64)+4 = 5)  match yes
# -> p  56  len = 13+p =  69  inner 3 (pred 1+ceil((len+9)/64) = 3)  total 5 (paper ceil((len-55)/64)+4 = 5)  match yes
# -> p 106  len = 13+p = 119  inner 3 (pred 1+ceil((len+9)/64) = 3)  total 5 (paper ceil((len-55)/64)+4 = 5)  match yes
# -> p 107  len = 13+p = 120  inner 4 (pred 1+ceil((len+9)/64) = 4)  total 6 (paper ceil((len-55)/64)+4 = 6)  match yes
# -> all counts match the formulas and all tags agree: yes
```

</details>

- **Ranh giới của SHA-256 nằm ở 55 và 56 byte.** 55 + 9 = 64 byte vừa một block, còn 56 + 9 = 65 byte cần hai. Ranh giới kế tiếp là 119 và 120 byte. Message 1000 byte cần $\lceil 1009 / 64 \rceil$ = 16 block, nên lần băm trong tốn 17 lần nén và cả HMAC tốn 19.
- **Bản tính trước luôn tiết kiệm đúng 2 lần nén** với khóa không dài hơn block. Cột `from block` bằng 1 ở cả hai bản chép, tức block khóa đã nằm sẵn trong trạng thái.
- **Khóa 100 byte tốn thêm 2 lần nén** mỗi lần gọi HMAC đầy đủ, vì $\lceil (100 + 9) / 64 \rceil$ = 2. Bản tính trước chỉ trả phần này một lần cho mỗi khóa, nên mỗi message tiết kiệm 4 lần nén.
- **Ranh giới của SHA-384 nằm ở 111 và 112 byte**, vì 111 + 17 = 128. Ranh giới kế tiếp là 239 và 240 byte.

OpenSSL giữ hai trạng thái tính trước trong `HMAC_CTX`, với tên `i_ctx` và `o_ctx` ([hmac_local.h dòng 16-21](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/hmac/hmac_local.h#L16-L21)). `HMAC_Init_ex()` băm khóa khi khóa dài hơn block ([hmac.c dòng 52-71](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/hmac/hmac.c#L52-L71)). Sau đó nó đệm khóa, XOR với `0x36` và `0x5c`, và nạp đúng một block vào mỗi context ([dòng 72-88](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/hmac/hmac.c#L72-L88)). Cuối hàm, nó chép `i_ctx` sang `md_ctx`, context sẽ nhận message ([dòng 89-98](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/hmac/hmac.c#L89-L98)). Gọi `HMAC_Init_ex()` với khóa NULL thì bỏ qua cả phần dựng block khóa ([dòng 52](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/hmac/hmac.c#L52)) và chỉ chép lại `i_ctx`. `HMAC_Final()` lấy inner digest từ `md_ctx`, chép `o_ctx` vào `md_ctx`, nạp inner digest rồi lấy tag ([dòng 125-132](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/hmac/hmac.c#L125-L132)).

Chương trình dưới đây đo HMAC-SHA-256 của OpenSSL 3.0.2 trên 32 byte dữ liệu với khóa 32 byte, theo năm cách gọi a, b, c, d và f. Nó kiểm năm cách cho cùng tag với `hmac()` của note. Ba dòng `e` không phải cách gọi HMAC mà đo SHA-256, để biết giá một lần nén. Cách đo theo [sha256.md](../sha/sha256/sha256.md) mục 9.1 như ở mục 7, còn mã đo lấy từ [sha384.md](../sha/sha384/sha384.md) mục 8.3: mỗi con số là trung vị và khoảng min-max của 5 lần chạy, mỗi lần 10 đoạn 50 ms. Ba dòng `EVP_MAC_init` và `second tag` là một ca lỗi của OpenSSL 3.0.2, giải thích ở dưới.

Lệnh `./rekey count` không đo giờ mà đếm số lần OpenSSL cấp phát và giải phóng bộ nhớ trong mỗi lần gọi, trung bình qua 1000 lần gọi. Trước mọi lời gọi OpenSSL khác, chương trình cài hàm đếm bằng `CRYPTO_set_mem_functions()`. Hàm này chỉ nhận hàm mới khi OpenSSL chưa cấp phát lần nào ([mem.c dòng 61-62](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/mem.c#L61-L62) và [dòng 181-187](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/mem.c#L181-L187)). Sau đó `CRYPTO_malloc()` và `CRYPTO_free()` chuyển mọi lần cấp phát và giải phóng sang hàm đếm, kể cả các lần qua `OPENSSL_zalloc()` ([dòng 171-197](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/mem.c#L171-L197) và [dòng 250-256](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/mem.c#L250-L256)). `OPENSSL_secure_malloc()` cũng gọi `CRYPTO_malloc()` khi chương trình chưa khởi tạo secure heap ([mem_sec.c dòng 132-133](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/mem_sec.c#L132-L133)).

<details>
<summary>Code</summary>

```cpp
// What the precomputed key states (i_ctx, o_ctx) save in OpenSSL 3.0.2, and
// one API trap. Part 1 times HMAC-SHA-256 with a 32-byte key over 32 bytes, in
// CPU cycles per call:
//   a. HMAC() one-shot;
//   b. one EVP_MAC_CTX, EVP_MAC_init() with the key on every call: the two
//      key blocks are compressed again each time (4 compressions per call);
//   c. legacy HMAC_CTX keyed once, HMAC_Init_ex(ctx, NULL, ...) per call
//      restarts from i_ctx (2 compressions per call);
//   d. EVP_MAC_CTX_dup() of a context keyed once, then update, final, free;
//   f. HMAC_CTX with HMAC_Init_ex() and the key on every call: b without the
//      EVP_MAC layer, so b - f is that layer and f - c is the re-keying;
//   e. one SHA-256 compression: a reused EVP_MD_CTX on 55 and 119 bytes
//      (1 and 2 blocks with padding), and 16 KiB per 64-byte block.
// The clock is the method of sha256.md section 9.1: a chain of dependent xor
// instructions timed right before and after each 50 ms slice. The timing code
// is the one of sha384.md section 8.3 (median and min-max of 5 runs of 10
// slices of 50 ms); hz, measure and busy_jiffies are identical there.
// Part 2 calls EVP_MAC_init(ctx, NULL, 0, NULL) after a complete tag and
// checks what the next tag is.
// "./rekey count" times nothing: it installs counting hooks with
// CRYPTO_set_mem_functions() before any OpenSSL call, then prints the heap
// allocations (malloc and realloc hook calls) and frees (free hook calls with
// a non-NULL pointer) per call of a, b, c, d and f, averaged over 1000 calls.
//   g++ -std=c++17 -O2 -Wall -Wextra rekey.cpp -o rekey -lcrypto
//   taskset -c 2 ./rekey
//   ./rekey count

// HMAC_CTX_new, HMAC_Init_ex, HMAC_Update and HMAC_Final are deprecated in
// OpenSSL 3.0, but variant c measures exactly them: they are the public calls
// that restart from the stored i_ctx without hashing the key again.
#define OPENSSL_SUPPRESS_DEPRECATED
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <sched.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "../sha/sha256/code/sha256.hpp"
#include "code/hmac.hpp"

using clk = std::chrono::steady_clock;
static double since(clk::time_point t0) { return std::chrono::duration<double>(clk::now() - t0).count(); }

static double hz() {
    const long iters = 1000000;
    long c = iters, x = 1, y = 3;
    const auto t0 = clk::now();
    asm volatile("1:\n\t.rept 8\n\txor %2, %1\n\t.endr\n\tdec %0\n\tjnz 1b" : "+r"(c), "+r"(x) : "r"(y));
    return 8.0 * iters / since(t0);
}

template <class F>
static std::vector<double> measure(F f) {
    std::vector<double> runs;
    for (int run = 0; run < 5; ++run) {
        double cycles = 0, calls = 0;
        for (int slice = 0; slice < 10; ++slice) {
            const double f0 = hz();
            const auto t0 = clk::now();
            double s = 0;
            do {
                f();
                calls += 1;
                s = since(t0);
            } while (s < 0.05);
            cycles += s * (f0 + hz()) / 2;
        }
        runs.push_back(cycles / calls);
    }
    std::sort(runs.begin(), runs.end());
    return {runs[2], runs[0], runs[4]};
}

static long busy_jiffies(int cpu, long* total) {
    std::ifstream in("/proc/stat");
    std::string line, name = "cpu" + std::to_string(cpu);
    while (std::getline(in, line)) {
        std::istringstream s(line);
        std::string n;
        s >> n;
        if (n != name)
            continue;
        long v[8] = {}, t = 0;
        for (long& x : v) {
            s >> x;
            t += x;
        }
        *total = t;
        return t - v[3] - v[4];
    }
    return 0;
}

static void show(const char* what, const std::vector<double>& r, double per = 1) {
    std::printf("%-52s %6.0f (%5.0f-%5.0f)\n", what, r[0] / per, r[1] / per, r[2] / per);
}

static long n_malloc, n_realloc, n_free;
static void* count_malloc(size_t n, const char*, int) {
    ++n_malloc;
    return std::malloc(n);
}
static void* count_realloc(void* p, size_t n, const char*, int) {
    ++n_realloc;
    return std::realloc(p, n);
}
static void count_free(void* p, const char*, int) {
    n_free += p != nullptr;
    std::free(p);
}

int main(int argc, char** argv) {
    const bool counting = argc > 1 && std::strcmp(argv[1], "count") == 0;
    if (counting && !CRYPTO_set_mem_functions(count_malloc, count_realloc, count_free)) {
        std::printf("CRYPTO_set_mem_functions failed: OpenSSL has already allocated\n");
        return 1;
    }
    long t0 = 0, t1 = 0;
    const long b0 = busy_jiffies(1, &t0);
    const bytes key(32, 0x6b), msg(32, 0x61), msg2(32, 0x62);
    unsigned char out[32];
    unsigned int len = 0;
    size_t mlen = 0;

    EVP_MAC* mac = EVP_MAC_fetch(nullptr, "HMAC", nullptr);
    EVP_MAC_CTX* mctx = EVP_MAC_CTX_new(mac);
    EVP_MAC_CTX* keyed = EVP_MAC_CTX_new(mac);
    char digest_name[] = "SHA2-256";
    OSSL_PARAM mparams[] = {OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_DIGEST, digest_name, 0),
                            OSSL_PARAM_construct_end()};
    EVP_MAC_CTX_set_params(mctx, mparams);
    EVP_MAC_init(keyed, key.data(), key.size(), mparams);
    EVP_MD* md = EVP_MD_fetch(nullptr, "SHA2-256", nullptr);
    HMAC_CTX* hctx = HMAC_CTX_new();
    HMAC_Init_ex(hctx, key.data(), key.size(), md, nullptr);

    auto one_shot = [&] { HMAC(EVP_sha256(), key.data(), key.size(), msg.data(), msg.size(), out, &len); };
    auto rekey = [&] {
        EVP_MAC_init(mctx, key.data(), key.size(), nullptr);
        EVP_MAC_update(mctx, msg.data(), msg.size());
        EVP_MAC_final(mctx, out, &mlen, sizeof out);
    };
    auto legacy = [&] {
        HMAC_Init_ex(hctx, nullptr, 0, nullptr, nullptr);
        HMAC_Update(hctx, msg.data(), msg.size());
        HMAC_Final(hctx, out, &len);
    };
    auto legacy_rekey = [&] {
        HMAC_Init_ex(hctx, key.data(), key.size(), md, nullptr);
        HMAC_Update(hctx, msg.data(), msg.size());
        HMAC_Final(hctx, out, &len);
    };
    auto dup = [&] {
        EVP_MAC_CTX* c = EVP_MAC_CTX_dup(keyed);
        EVP_MAC_update(c, msg.data(), msg.size());
        EVP_MAC_final(c, out, &mlen, sizeof out);
        EVP_MAC_CTX_free(c);
    };

    // Each variant runs twice so the compared tag comes from a reused context.
    const bytes ref = hmac(hash_of<sha256>(), sha256::block_size, key, msg);
    auto check = [&](const auto& f) {
        f();
        f();
        return bytes(out, out + 32) == ref;
    };
    const bool same = check(one_shot) && check(rekey) && check(legacy) && check(dup) && check(legacy_rekey);
    std::printf("tags of a, b, c, d, f equal hmac.hpp's hmac(): %s\n", same ? "yes" : "no");

    if (counting) {
        auto count = [&](const char* what, const auto& f) {
            n_malloc = n_realloc = n_free = 0;
            for (int i = 0; i < 1000; ++i)
                f();
            std::printf("%-52s %7.2f %7.2f %7.2f\n", what, n_malloc / 1000.0, n_realloc / 1000.0, n_free / 1000.0);
        };
        std::printf("%-52s %7s %7s %7s\n", "heap calls per call, mean of 1000 calls", "malloc", "realloc", "free");
        count("a. HMAC() one-shot", one_shot);
        count("b. reused EVP_MAC_CTX, EVP_MAC_init with the key", rekey);
        count("c. HMAC_CTX keyed once, HMAC_Init_ex(NULL key)", legacy);
        count("d. EVP_MAC_CTX_dup of a keyed context", dup);
        count("f. HMAC_CTX, HMAC_Init_ex with the key", legacy_rekey);
        return 0;
    }

    show("a. HMAC() one-shot", measure(one_shot));
    show("b. reused EVP_MAC_CTX, EVP_MAC_init with the key", measure(rekey));
    show("c. HMAC_CTX keyed once, HMAC_Init_ex(NULL key)", measure(legacy));
    show("d. EVP_MAC_CTX_dup of a keyed context", measure(dup));

    EVP_MD_CTX* dctx = EVP_MD_CTX_new();
    const bytes big(16384, 0x61);
    auto digest = [&](size_t n) {
        return [&, n] {
            EVP_DigestInit_ex2(dctx, md, nullptr);
            EVP_DigestUpdate(dctx, big.data(), n);
            EVP_DigestFinal_ex(dctx, out, &len);
        };
    };
    show("e. SHA-256 of 55 bytes (1 block)", measure(digest(55)));
    show("e. SHA-256 of 119 bytes (2 blocks)", measure(digest(119)));
    show("e. SHA-256 of 16 KiB, per 64 bytes", measure(digest(16384)), 16384 / 64);
    show("f. HMAC_CTX, HMAC_Init_ex with the key", measure(legacy_rekey));
    const long b1 = busy_jiffies(1, &t1);
    std::printf("cpu %d, cpu 1 busy %.0f%%\n", sched_getcpu(), 100.0 * (b1 - b0) / std::max(1L, t1 - t0));

    // Part 2: a complete tag over msg, then EVP_MAC_init(ctx, NULL, 0, NULL).
    unsigned char tag1[32], tag2[32];
    EVP_MAC_init(mctx, key.data(), key.size(), nullptr);
    EVP_MAC_update(mctx, msg.data(), msg.size());
    EVP_MAC_final(mctx, tag1, &mlen, sizeof tag1);
    const int r_init = EVP_MAC_init(mctx, nullptr, 0, nullptr);
    const int r_update = EVP_MAC_update(mctx, msg2.data(), msg2.size());
    const int r_final = EVP_MAC_final(mctx, tag2, &mlen, sizeof tag2);
    unsigned char ref2[32];
    HMAC(EVP_sha256(), key.data(), key.size(), msg2.data(), msg2.size(), ref2, &len);
    std::printf("EVP_MAC_init(NULL key) after a tag: init %d, update %d, final %d\n", r_init, r_update, r_final);
    std::printf("second tag == HMAC(key, msg2): %s\n", std::memcmp(tag2, ref2, 32) == 0 ? "yes" : "no");

    // Prediction: md_ctx still holds the outer hash of the first tag after its
    // final (chaining value = tag1, 64 + 32 = 96 bytes counted, buffer empty),
    // so msg2 continues that hash and its padding encodes 96 + 32 bytes.
    sha256 cont;
    sha256::digest t1d;
    std::copy(tag1, tag1 + 32, t1d.begin());
    cont.resume(t1d, 0);
    sha256::state x{};
    cont.on_block = [&](std::uint64_t, const sha256::state& h) { x = h; };
    bytes block = msg2, pad = sha256::padding(msg2.size());
    block.insert(block.end(), pad.begin(), pad.end());
    for (int i = 0; i < 8; ++i)
        block[56 + i] = static_cast<std::uint8_t>(std::uint64_t{(96 + 32) * 8} >> (56 - 8 * i));
    cont.update(block.data(), block.size());
    bytes inner;
    for (auto w : x)
        for (int s = 24; s >= 0; s -= 8)
            inner.push_back(static_cast<std::uint8_t>(w >> s));
    sha256 outer = hmac_precomputed<sha256>(key).outer_start;
    outer.update(inner.data(), inner.size());
    const auto predicted = outer.finish();
    std::printf("second tag == H((K0 ^ opad) || SHA-256 continued from tag1 over msg2): %s\n",
                std::memcmp(tag2, predicted.data(), 32) == 0 ? "yes" : "no");

    HMAC_CTX_free(hctx);
    EVP_MAC_CTX_free(keyed);
    EVP_MAC_CTX_free(mctx);
    EVP_MAC_free(mac);
    EVP_MD_CTX_free(dctx);
    EVP_MD_free(md);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra rekey.cpp -o rekey -lcrypto
taskset -c 2 ./rekey
# -> tags of a, b, c, d, f equal hmac.hpp's hmac(): yes
# -> a. HMAC() one-shot                                     4405 ( 4314- 4444)
# -> b. reused EVP_MAC_CTX, EVP_MAC_init with the key       1846 ( 1834- 1852)
# -> c. HMAC_CTX keyed once, HMAC_Init_ex(NULL key)          700 (  697-  701)
# -> d. EVP_MAC_CTX_dup of a keyed context                  1765 ( 1758- 1778)
# -> e. SHA-256 of 55 bytes (1 block)                        387 (  385-  387)
# -> e. SHA-256 of 119 bytes (2 blocks)                      542 (  538-  545)
# -> e. SHA-256 of 16 KiB, per 64 bytes                      138 (  138-  139)
# -> f. HMAC_CTX, HMAC_Init_ex with the key                 1660 ( 1658- 1665)
# -> cpu 2, cpu 1 busy 0%
# -> EVP_MAC_init(NULL key) after a tag: init 1, update 1, final 1
# -> second tag == HMAC(key, msg2): no
# -> second tag == H((K0 ^ opad) || SHA-256 continued from tag1 over msg2): yes
./rekey count
# -> tags of a, b, c, d, f equal hmac.hpp's hmac(): yes
# -> heap calls per call, mean of 1000 calls               malloc realloc    free
# -> a. HMAC() one-shot                                     13.00    0.00   13.00
# -> b. reused EVP_MAC_CTX, EVP_MAC_init with the key        5.00    0.00    5.00
# -> c. HMAC_CTX keyed once, HMAC_Init_ex(NULL key)          2.00    0.00    2.00
# -> d. EVP_MAC_CTX_dup of a keyed context                  11.00    0.00   11.00
# -> f. HMAC_CTX, HMAC_Init_ex with the key                  4.00    0.00    4.00
```

</details>

Bảng dưới đây gom hai lần chạy và xếp theo chi phí giảm dần. Cột cấp phát lấy từ lần chạy `./rekey count`. Mỗi cách gọi giải phóng đúng số vùng nhớ nó cấp phát.

<div align="center">

| Cách gọi | Chu kỳ (trung vị) | Lần cấp phát | Mỗi lần gọi làm gì |
|:---|---:|---:|:---|
| a. `HMAC()` | 4405 | 13 | Tìm (fetch) HMAC và SHA-256 theo tên, tạo context, tính tag rồi hủy context, qua `EVP_Q_mac()` ([hmac.c dòng 231-233](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/hmac/hmac.c#L231-L233), [mac_lib.c dòng 249-301](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/mac_lib.c#L249-L301)) |
| b. `EVP_MAC_init()` với khóa | 1846 | 5 | Chép khóa, dựng lại và nén lại hai block khóa ([hmac_prov.c dòng 150-170](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/macs/hmac_prov.c#L150-L170)) |
| d. `EVP_MAC_CTX_dup()` | 1765 | 11 | Tạo context mới, chép mọi trạng thái và khóa của một bản đã có khóa ([hmac_prov.c dòng 102-134](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/macs/hmac_prov.c#L102-L134)) |
| f. `HMAC_Init_ex()` với khóa | 1660 | 4 | Dựng lại và nén lại hai block khóa ([hmac.c dòng 72-88](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/hmac/hmac.c#L72-L88)) |
| c. `HMAC_Init_ex()` với khóa NULL | 700 | 2 | Chép `i_ctx`, nén 2 block, chép `o_ctx` |

</div>

Mỗi lần cấp phát thuộc một trong năm loại ở bảng dưới. Hai loại cuối nằm trong hai hàm chung của OpenSSL. `EVP_DigestInit_ex()` trên context đã có trạng thái SHA-256 giải phóng trạng thái cũ rồi cấp phát trạng thái mới ([digest.c dòng 172-180](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/digest.c#L172-L180) và [dòng 275-276](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/digest.c#L275-L276)). `EVP_MD_CTX_copy_ex()` giải phóng trạng thái của context đích rồi cấp phát bản chép ([dòng 549](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/digest.c#L549) và [dòng 561-562](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/digest.c#L561-L562)). Ở b, c và f, mỗi bản mới thay một bản cũ, và bản cũ được giải phóng ngay. a và d hủy cả context ở cuối lần gọi ([mac_lib.c dòng 40-49](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/mac_lib.c#L40-L49)).

<div align="center">

| Loại cấp phát | a | b | c | d | f |
|:---|---:|---:|---:|---:|---:|
| Chép tạm tên thuật toán khi fetch ([core_namemap.c dòng 180-185](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/core_namemap.c#L180-L185)) | 2 | 0 | 0 | 0 | 0 |
| Tạo `EVP_MAC_CTX`, context HMAC, `HMAC_CTX` và ba `EVP_MD_CTX` ([mac_lib.c dòng 24](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/mac_lib.c#L24), [hmac_prov.c dòng 73-88](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/macs/hmac_prov.c#L73-L88), [hmac.c dòng 145-192](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/hmac/hmac.c#L145-L192)) | 6 | 0 | 0 | 6 | 0 |
| Bản chép của khóa | 1 | 1 | 0 | 1 | 0 |
| Trạng thái SHA-256 mới khi nạp khóa | 2 | 2 | 0 | 0 | 2 |
| Bản chép của một trạng thái SHA-256 | 2 | 2 | 2 | 4 | 2 |
| Tổng, bằng dòng `./rekey count` | 13 | 5 | 2 | 11 | 4 |

</div>

- **Một lần nén SHA-256 tốn khoảng 138 tới 155 chu kỳ.** 138 là giá mỗi 64 byte khi băm 16 KiB. 155 = 542 - 387 là chênh lệch giữa băm 119 byte (2 block) và băm 55 byte (1 block).
- **Cách c tốn 700 chu kỳ.** Trong đó 2 lần nén tốn 2 × 138 = 276 tới 2 × 155 = 310 chu kỳ. Phần còn lại, 700 - 310 = 390 tới 700 - 276 = 424 chu kỳ, là hai lần chép trạng thái SHA-256 và các bước kết thúc băm.
- **f - c = 1660 - 700 = 960 chu kỳ là giá của việc nạp lại khóa.** Phần này gồm 2 lần nén block khóa và hai lần `EVP_DigestInit_ex()`, mỗi lần kèm một trạng thái SHA-256 mới. Nó còn gồm hai vòng XOR 144 byte và các lần xóa bộ đệm ([hmac.c dòng 72-97](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/hmac/hmac.c#L72-L97)).
- **b - f = 1846 - 1660 = 186 chu kỳ là phần `hmac_setkey()` làm thêm.** Hàm này giải phóng bản khóa cũ, cấp phát vùng mới và chép khóa vào, rồi gọi đúng `HMAC_Init_ex()` như f ([hmac_prov.c dòng 155-167](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/macs/hmac_prov.c#L155-L167)). a - b = 4405 - 1846 = 2559 chu kỳ là phần `EVP_Q_mac()` làm thêm: fetch theo tên, tạo rồi hủy context, cùng hiện tượng mà [sha384.md](../sha/sha384/sha384.md) mục 8.3 đo với SHA-384. Hai hiệu này là suy luận từ source, vì lab chỉ đo tổng của từng cách gọi. Bảng cấp phát khớp với cách chia đó: b hơn f đúng một bản chép của khóa, và a hơn b 8 lần cấp phát cho phần fetch và tạo context.
- **Cách d đúng nhưng chỉ rẻ hơn b 81 chu kỳ (1846 - 1765), và đắt hơn f 105 chu kỳ (1765 - 1660).** d bỏ được 2 lần nén block khóa nhưng phải chép cả context. `EVP_MAC_CTX_dup()` cấp phát `EVP_MAC_CTX` mới ([mac_lib.c dòng 58](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/mac_lib.c#L58)), rồi `hmac_dup()` tạo context HMAC mới, chép ba trạng thái SHA-256 qua `HMAC_CTX_copy()` và chép khóa ([hmac_prov.c dòng 102-134](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/macs/hmac_prov.c#L102-L134), [hmac.c dòng 204-219](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/hmac/hmac.c#L204-L219)). Mỗi lần gọi d vì vậy cấp phát rồi giải phóng 11 vùng nhớ, so với 5 của b. Lab không đo riêng giá của một lần cấp phát, nên note không chia 1765 chu kỳ của d ra từng phần.

> Trên OpenSSL 3.0.2, `EVP_MAC_init(ctx, NULL, 0, NULL)` sau một tag trả về 1 mà không khởi tạo lại HMAC. Tag kế tiếp sai, và không hàm nào báo lỗi.

Ba dòng `EVP_MAC_init` và `second tag` của Output cho thấy lỗi này trên gói 3.0.2-0ubuntu1.30. Ở bản 3.0.2, `hmac_init()` của provider HMAC chỉ nạp tham số khi khóa là NULL, rồi trả về 1 ([hmac_prov.c dòng 172-183](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/macs/hmac_prov.c#L172-L183)). `md_ctx` vì vậy vẫn là lần băm ngoài vừa kết thúc. Hàm kết thúc của SHA-256 không xóa chaining value và bộ đếm độ dài ([md32_common.h dòng 191-222](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/crypto/md32_common.h#L191-L222)). Message thứ hai vì vậy được băm tiếp từ chaining value bằng tag thứ nhất, với bộ đếm 96 byte. Gọi $X$ là kết quả của lần băm tiếp đó. `md_ctx` đang đóng vai lần băm trong, nên $X$ thế chỗ inner digest đúng. Bước kết thúc vẫn chép `o_ctx` như bình thường, nên tag sai là $H\big((K_0 \oplus \mathrm{opad}) \,\|\, X\big)$. Dòng `second tag` thứ hai cho thấy chương trình dựng lại đúng giá trị sai đó từ tag thứ nhất và message thứ hai. Mã nguồn bản 3.0.13 thêm lệnh khởi tạo lại cho trường hợp này ([hmac_prov.c dòng 184-185](https://github.com/openssl/openssl/blob/openssl-3.0.13/providers/implementations/macs/hmac_prov.c#L184-L185)). Note chỉ đo trên 3.0.2, nên điều nói về 3.0.13 ở đây chỉ dựa vào source.

Trên OpenSSL 3.0.2, cách dùng lại khóa vừa đúng vừa rẻ là `HMAC_CTX` với `HMAC_Init_ex()` và khóa NULL, dù API này bị đánh dấu deprecated từ 3.0. `TLS1-PRF` của OpenSSL cũng dùng lại khóa, bằng `EVP_MAC_CTX_dup()` (mục 9.2).

## 9. HMAC trong TLS

### 9.1. HKDF và Finished của TLS 1.3

TLS 1.3 không dùng HMAC cho từng record, vì mọi cipher suite của nó là AEAD ([RFC 9846 mục 5.2](https://www.rfc-editor.org/rfc/rfc9846#section-5.2)). HMAC xuất hiện ở hai chỗ khác:

- **HKDF.** Key schedule của TLS 1.3 là chuỗi bước đi từ bí mật (EC)DHE và PSK tới khóa của từng record, và mọi bước của nó gọi HKDF ([key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md) mục 2). HKDF-Extract là một lần HMAC, với salt làm khóa và bí mật đầu vào làm message. Kết quả là khóa giả ngẫu nhiên (pseudorandom key, PRK) dài bằng digest ([hkdf.md](../../kdf/hkdf/hkdf.md) mục 3). HKDF-Expand dùng PRK làm khóa và nối các khối $T(i) = \mathrm{HMAC}(\mathrm{PRK}, T(i-1) \,\|\, \mathrm{info} \,\|\, i)$, mỗi khối một lần HMAC ([hkdf.md](../../kdf/hkdf/hkdf.md) mục 4.1). TLS 1.3 không gọi thẳng HKDF-Expand mà gọi HKDF-Expand-Label, với `info` là cấu trúc HkdfLabel gồm độ dài đầu ra, nhãn và context ([RFC 9846 mục 7.1](https://www.rfc-editor.org/rfc/rfc9846#section-7.1), [key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md) mục 2.1). Giới hạn 12 ký tự cho nhãn ở mục 7.1 đó khớp với ranh giới 55 và 56 byte của mục 8, áp vào HMAC của Derive-Secret với SHA-256 ([key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md) mục 2.3).
- **Finished.** `verify_data` là HMAC trên bản băm transcript, với khóa `finished_key` sinh bằng HKDF-Expand-Label ([RFC 9846 mục 4.5.3](https://www.rfc-editor.org/rfc/rfc9846#section-4.5.3)). Bên nhận bắt buộc (MUST) kiểm nó, và gửi alert `decrypt_error` nếu sai. [authentication.md](../../../network/application/tls/message/authentication/authentication.md) mục 4.2 tính lại Finished từ capture, và bảng ở mục 4.1 của note đó cho thấy OpenSSL so `verify_data` bằng `CRYPTO_memcmp()`.

### 9.2. PRF của TLS 1.2

TLS 1.2 sinh master secret, key block và `verify_data` bằng cùng một PRF dựng trên HMAC. [RFC 5246 mục 5](https://www.rfc-editor.org/rfc/rfc5246#section-5) định nghĩa PRF đó:

$$
\begin{aligned}
A(0) &= \mathrm{seed}, \qquad A(i) = \mathrm{HMAC}(\mathrm{secret}, A(i-1)) \\
P_{\mathrm{hash}}(\mathrm{secret}, \mathrm{seed}) &= \mathrm{HMAC}(\mathrm{secret}, A(1) \,\|\, \mathrm{seed}) \,\|\, \mathrm{HMAC}(\mathrm{secret}, A(2) \,\|\, \mathrm{seed}) \,\|\, \ldots \\
\mathrm{PRF}(\mathrm{secret}, \mathrm{label}, \mathrm{seed}) &= P_{\mathrm{hash}}(\mathrm{secret}, \mathrm{label} \,\|\, \mathrm{seed})
\end{aligned}
$$

Mọi cipher suite định nghĩa trong RFC 5246 dùng PRF này với SHA-256, còn cipher suite mới phải ghi rõ PRF của mình. Suite có đuôi `_SHA384` dùng $P_{\mathrm{SHA384}}$ ([sha384.md](../sha/sha384/sha384.md) mục 9.4). Mỗi khối đầu ra dài bằng digest, 32 byte với SHA-256 và 48 byte với SHA-384, và tốn hai lần HMAC: một cho $A(i)$, một cho chính khối đó. HKDF-Expand ở mục 9.1 chỉ tốn một lần HMAC mỗi khối, vì nó đưa khối trước, `info` và byte đếm vào cùng một lần HMAC.

Bảng dưới ghi đầu vào của các lần gọi PRF trong một handshake TLS 1.2 đầy đủ:

<div align="center">

| Đầu ra | Secret | Nhãn | Seed | Độ dài (byte) |
|:---|:---|:---|:---|---:|
| master secret ([RFC 5246 mục 8.1](https://www.rfc-editor.org/rfc/rfc5246#section-8.1)) | pre-master secret | `master secret` | Client random nối server random | 48 |
| master secret khi dùng extended master secret ([RFC 7627 mục 4](https://www.rfc-editor.org/rfc/rfc7627#section-4)) | pre-master secret | `extended master secret` | Hash của các thông điệp handshake, từ ClientHello tới hết ClientKeyExchange | 48 |
| key block ([RFC 5246 mục 6.3](https://www.rfc-editor.org/rfc/rfc5246#section-6.3)) | master secret | `key expansion` | Server random nối client random | Tùy suite |
| `verify_data` ([RFC 5246 mục 7.4.9](https://www.rfc-editor.org/rfc/rfc5246#section-7.4.9)) | master secret | `client finished` hay `server finished` | Hash của các thông điệp handshake trước Finished đó | 12 |

</div>

Hai random đi theo hai thứ tự ngược nhau: client random đứng trước ở master secret, server random đứng trước ở key block. Hash là hàm băm của PRF, tức SHA-256 với các suite của RFC 5246 ([RFC 5246 mục 7.4.9](https://www.rfc-editor.org/rfc/rfc5246#section-7.4.9), [RFC 7627 mục 3](https://www.rfc-editor.org/rfc/rfc7627#section-3)). OpenSSL truyền các đầu vào này đúng như bảng, với nhãn là seed đầu tiên ([t1_enc.c dòng 91-96](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_enc.c#L91-L96), [dòng 627-629](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_enc.c#L627-L629) và [dòng 657-677](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_enc.c#L657-L677)).

Chương trình dưới đây cài PRF bằng `code/hmac.hpp`, tính hai đầu ra rồi so với KDF `TLS1-PRF` của OpenSSL. `TLS1-PRF` không có tham số nhãn mà nối mọi tham số seed theo thứ tự truyền vào ([tls1_prf.c dòng 198-212](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/tls1_prf.c#L198-L212)), nên chương trình truyền nhãn làm seed đầu tiên như OpenSSL. Hàm `p_sha256()` đếm số lần gọi HMAC cho $A(i)$ và cho các khối đầu ra.

<details>
<summary>Code</summary>

```cpp
// The TLS 1.2 PRF with P_SHA256 (RFC 5246 section 5) on top of code/hmac.hpp,
// checked against OpenSSL's EVP_KDF "TLS1-PRF", with the number of HMAC calls
// counted. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra prf.cpp -o prf -lcrypto && ./prf
#include "../sha/sha256/code/sha256.hpp"
#include "code/hmac.hpp"

#include <openssl/core_names.h>
#include <openssl/kdf.h>
#include <openssl/params.h>

#include <cstdio>
#include <string>
#include <vector>

constexpr std::size_t hash_len = sha256::digest_size;  // 32

int a_calls = 0, out_calls = 0;

bytes hmac_sha256(const bytes& key, const bytes& msg) {
    return hmac(hash_of<sha256>(), sha256::block_size, key, msg);
}

bytes cat(bytes a, const bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

bytes str_bytes(const std::string& s) { return bytes(s.begin(), s.end()); }

bytes seq(std::uint8_t first, std::size_t n) {
    bytes b(n);
    for (std::size_t i = 0; i < n; ++i)
        b[i] = static_cast<std::uint8_t>(first + i);
    return b;
}

// Hex, 32 bytes per line; continuation lines start with `indent` spaces.
void print_hex(const char* label, const bytes& b, int indent) {
    std::printf("%s", label);
    for (std::size_t i = 0; i < b.size(); ++i) {
        if (i > 0 && i % 32 == 0)
            std::printf("\n%*s", indent, "");
        std::printf("%02x", b[i]);
    }
    std::printf("\n");
}

const char* yes_no(bool ok) { return ok ? "yes" : "no"; }

// P_hash(secret, seed) = HMAC(secret, A(1) + seed) + HMAC(secret, A(2) + seed) + ...
// A(0) = seed, A(i) = HMAC(secret, A(i-1)); the last chunk is cut to len.
bytes p_sha256(const bytes& secret, const bytes& seed, std::size_t len) {
    bytes out, a = seed;
    while (out.size() < len) {
        a = hmac_sha256(secret, a);
        ++a_calls;
        out = cat(out, hmac_sha256(secret, cat(a, seed)));
        ++out_calls;
    }
    out.resize(len);
    return out;
}

// PRF(secret, label, seed) = P_SHA256(secret, label + seed).
bytes prf(const bytes& secret, const std::string& label, const bytes& seed, std::size_t len) {
    return p_sha256(secret, cat(str_bytes(label), seed), len);
}

// OpenSSL has no label parameter: every "seed" parameter is appended to the
// seed, and ssl/t1_enc.c passes the label as the first one.
bytes openssl_tls1_prf(const bytes& secret, const std::vector<bytes>& seeds, std::size_t len) {
    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "TLS1-PRF", nullptr);
    EVP_KDF_CTX* ctx = EVP_KDF_CTX_new(kdf);
    std::vector<OSSL_PARAM> params = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, const_cast<char*>("SHA256"), 0),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SECRET, const_cast<std::uint8_t*>(secret.data()), secret.size())};
    for (const bytes& s : seeds)
        params.push_back(OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SEED, const_cast<std::uint8_t*>(s.data()), s.size()));
    params.push_back(OSSL_PARAM_construct_end());
    bytes out(len);
    if (EVP_KDF_derive(ctx, out.data(), out.size(), params.data()) != 1)
        out.clear();
    EVP_KDF_CTX_free(ctx);
    EVP_KDF_free(kdf);
    return out;
}

void prf_case(const char* name, const bytes& secret, const std::string& label,
              const std::vector<bytes>& seed_parts, std::size_t len) {
    bytes seed;
    for (const bytes& s : seed_parts)
        seed = cat(seed, s);
    a_calls = out_calls = 0;
    const bytes out = prf(secret, label, seed, len);
    std::vector<bytes> openssl_seeds = {str_bytes(label)};
    openssl_seeds.insert(openssl_seeds.end(), seed_parts.begin(), seed_parts.end());
    const bytes ref = openssl_tls1_prf(secret, openssl_seeds, len);
    const std::size_t blocks = (len + hash_len - 1) / hash_len;
    std::printf("%s: label \"%s\" (%zu bytes) + seed %zu bytes, %zu bytes out\n", name, label.c_str(),
                label.size(), seed.size(), len);
    print_hex("  out = ", out, 8);
    std::printf("  blocks = ceil(%zu/32) = %zu, %zu bytes made, %zu cut\n", len, blocks,
                blocks * hash_len, blocks * hash_len - len);
    std::printf("  HMAC calls: A(i) %d + output %d = %d (2 x blocks = %zu)\n", a_calls, out_calls,
                a_calls + out_calls, 2 * blocks);
    std::printf("  match OpenSSL TLS1-PRF: %s\n", yes_no(out == ref));
}

int main() {
    std::printf("== TLS 1.2 PRF with P_SHA256, RFC 5246 section 5\n");
    const bytes master_secret = seq(0x00, 48);
    prf_case("(a) verify_data", master_secret, "client finished", {seq(0x30, 32)}, 12);
    prf_case("(b) key_block", master_secret, "key expansion", {seq(0x50, 32), seq(0x70, 32)}, 104);
    std::printf("  key_block split for AES_256_CBC with HMAC-SHA1: 20 + 20 + 32 + 32 = 104\n");
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra prf.cpp -o prf -lcrypto && ./prf
# -> == TLS 1.2 PRF with P_SHA256, RFC 5246 section 5
# -> (a) verify_data: label "client finished" (15 bytes) + seed 32 bytes, 12 bytes out
# ->   out = b508c5c480c541ec53c34199
# ->   blocks = ceil(12/32) = 1, 32 bytes made, 20 cut
# ->   HMAC calls: A(i) 1 + output 1 = 2 (2 x blocks = 2)
# ->   match OpenSSL TLS1-PRF: yes
# -> (b) key_block: label "key expansion" (13 bytes) + seed 64 bytes, 104 bytes out
# ->   out = 780d2ba05a26f703af3cef6f4b4b7176cf7b565ba40acf285ea28cc8b8f27ad2
# ->         071311dbbefdf85cc054050b181a2811cf40e131f5b135f7f0df0a3481577580
# ->         3ec3f270aaac3e83db69165832dd15fdba4bfa656071000b510337c6505eeee5
# ->         f7189c792758dd97
# ->   blocks = ceil(104/32) = 4, 128 bytes made, 24 cut
# ->   HMAC calls: A(i) 4 + output 4 = 8 (2 x blocks = 8)
# ->   match OpenSSL TLS1-PRF: yes
# ->   key_block split for AES_256_CBC with HMAC-SHA1: 20 + 20 + 32 + 32 = 104
```

</details>

Cả hai đầu ra khớp với `TLS1-PRF`, và số lần gọi HMAC đếm được bằng 2 lần số khối:

- **(a) 12 byte có dạng `verify_data`.** Nhãn `client finished`, secret 48 byte và seed 32 byte là các byte cố định do chương trình chọn, không lấy từ handshake thật. Một khối 32 byte là đủ, nên tốn 2 lần HMAC và bỏ 20 byte.
- **(b) 104 byte là key block** của `TLS_RSA_WITH_AES_256_CBC_SHA`: hai khóa HMAC-SHA1 20 byte rồi hai khóa AES 32 byte. Đuôi `_SHA` của suite này chỉ hàm băm của MAC record, còn PRF vẫn là $P_{\mathrm{SHA256}}$ như mọi suite của RFC 5246. Hai khối seed 32 byte cố định đứng ở chỗ của server random và client random. Key block không chứa IV, vì [RFC 5246 mục 6.3](https://www.rfc-editor.org/rfc/rfc5246#section-6.3) chỉ sinh IV cho AEAD. $\lceil 104 / 32 \rceil$ = 4 khối, nên tốn 8 lần HMAC và bỏ 24 byte.

`TLS1-PRF` của OpenSSL nạp secret làm khóa HMAC một lần. Mỗi lần HMAC sau đó bắt đầu từ một bản chép của context đã có khóa, tạo bằng `EVP_MAC_CTX_dup()`. Bản chép để tính $A(i+1)$ lấy từ context đã nạp $A(i)$, vì $A(i+1)$ và khối thứ $i$ đều là HMAC của một chuỗi bắt đầu bằng $A(i)$ ([tls1_prf.c dòng 296-341](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/tls1_prf.c#L296-L341)). Đó là cách d ở mục 8: hai block khóa chỉ được nén một lần, nhưng mỗi bản chép là một context mới. Với khóa và dữ liệu 32 byte, lab ở mục 8 đo cách d tốn 1765 chu kỳ mỗi tag, nhiều hơn 1660 chu kỳ của cách nạp lại khóa bằng `HMAC_Init_ex()`. [message.md](../../../network/application/tls/message/message.md) mục 8.2 tính lại hai `verify_data` của một handshake TLS 1.2 thật, từ master secret trong key log, bằng `TLS1-PRF`.

`verify_data` của TLS 1.2 dài 12 byte, trừ khi cipher suite ghi độ dài khác, và độ dài đó không được dưới 12 byte ([RFC 5246 mục 7.4.9](https://www.rfc-editor.org/rfc/rfc5246#section-7.4.9)). Ví dụ, các suite GOST kiểu CTR_OMAC dùng 32 byte ([RFC 9189 mục 4.2.6](https://www.rfc-editor.org/rfc/rfc9189#section-4.2.6)). TLS 1.3 dùng cả đầu ra HMAC, 32 byte với SHA-256 và 48 byte với SHA-384 ([RFC 9846 mục 4.5.3](https://www.rfc-editor.org/rfc/rfc9846#section-4.5.3)).

### 9.3. MAC của record CBC

Suite CBC của TLS 1.2, như `TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA`, tính HMAC trên plaintext rồi mới mã hóa (MAC-then-encrypt). Dữ liệu được MAC gồm 13 byte header nối với plaintext ([RFC 5246 mục 6.2.3.1](https://www.rfc-editor.org/rfc/rfc5246#section-6.2.3.1)). Bảng dưới ghi các trường, các byte mà lab ở mục 8 đưa vào HMAC ở dòng `p 43`, và chỗ bên nhận lấy giá trị của từng trường khi kiểm MAC:

<div align="center">

| Offset | Độ dài (byte) | Trường | Byte trong lab | Ý nghĩa | Bên nhận lấy từ |
|---:|---:|:---|:---|:---|:---|
| 0 | 8 | `seq_num` | `00 00 00 00 00 00 00 01` | Số thứ tự record, uint64, không quay vòng ([RFC 5246 mục 6.1](https://www.rfc-editor.org/rfc/rfc5246#section-6.1)) | Bộ đếm của chính nó, không có trên dây |
| 8 | 1 | `type` | `17` | Loại nội dung, `0x17` = 23 là `application_data` ([RFC 5246 mục 6.2.1](https://www.rfc-editor.org/rfc/rfc5246#section-6.2.1)) | Header record nhận được |
| 9 | 2 | `version` | `03 03` | Phiên bản giao thức, `03 03` là TLS 1.2 ([RFC 5246 mục 6.2.1](https://www.rfc-editor.org/rfc/rfc5246#section-6.2.1)) | Header record nhận được |
| 11 | 2 | `length` | `00 2b` | Độ dài plaintext, `0x2b` = 43 byte | Độ dài phần còn lại sau khi bỏ padding và MAC |
| 13 | `length` | `fragment` | 43 byte | Plaintext | Phần giải mã còn lại sau khi bỏ padding và MAC |

</div>

Hai trường `seq_num` và `length` không chép từ header record trên dây. `seq_num` giữ riêng cho chiều đọc và chiều ghi, về 0 khi một trạng thái kết nối (connection state) bắt đầu được dùng, và tăng 1 sau mỗi record (RFC 5246 mục 6.1). Nhờ số thứ tự nằm trong MAC, record bị mất, bị thêm hay bị lặp lại đều bị phát hiện ([RFC 5246 mục 6.2.3](https://www.rfc-editor.org/rfc/rfc5246#section-6.2.3)). Trường `length` trên dây là độ dài cả fragment đã mã hóa, gồm IV, plaintext, MAC, padding và byte `padding_length` ([RFC 5246 mục 6.2.3.2](https://www.rfc-editor.org/rfc/rfc5246#section-6.2.3.2)). OpenSSL dựng 13 byte header của MAC trong `tls1_mac()` ([ssl3_record.c dòng 1412-1455](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L1412-L1455)). Riêng `version`, hàm này ghi phiên bản đã thương lượng, vì OpenSSL đã từ chối record mang phiên bản khác ngay khi đọc header ([dòng 308-333](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L308-L333)).

Thời gian kiểm MAC của record CBC lộ thông tin về các byte cuối của plaintext, vì bên nhận chỉ biết dữ liệu được MAC dài bao nhiêu sau khi bỏ padding. Bên gửi nối MAC, padding và byte `padding_length` vào sau plaintext, rồi mã hóa cả khối. Mỗi byte padding mang đúng giá trị của `padding_length` ([RFC 5246 mục 6.2.3.2](https://www.rfc-editor.org/rfc/rfc5246#section-6.2.3.2)). Bên nhận giải mã, đọc `padding_length` ở byte cuối, kiểm và bỏ padding, rồi mới tính MAC trên phần còn lại.

Khi padding sai, bên nhận phải (MUST) báo lỗi bằng `bad_record_mac`, cùng alert với MAC sai ([RFC 5246 mục 6.2.3.2](https://www.rfc-editor.org/rfc/rfc5246#section-6.2.3.2)). Phần Implementation note của mục đó còn đòi (MUST) thời gian xử lý record gần như bằng nhau dù padding đúng hay sai. Cách RFC khuyên là vẫn tính MAC khi padding sai rồi mới bỏ record, chẳng hạn coi như padding dài 0. RFC thừa nhận cách này còn một kênh thời gian nhỏ, vì thời gian tính MAC phụ thuộc phần nào vào độ dài dữ liệu. RFC cho rằng kênh đó không đủ lớn để khai thác, vì block của các MAC hiện có lớn và tín hiệu thời gian nhỏ ([RFC 5246 mục 6.2.3.2](https://www.rfc-editor.org/rfc/rfc5246#section-6.2.3.2), Implementation note).

Kẻ tấn công đổi được padding đã giải mã mà không cần khóa. Với CBC, mỗi block plaintext là kết quả giải mã block ciphertext tương ứng, XOR với block ciphertext đứng trước ([SP 800-38A mục 6.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=17)). XOR một mặt nạ vào block ciphertext đứng trước thì block plaintext đổi đúng theo mặt nạ đó, kể cả các byte padding.

Lucky Thirteen ([AlFardan và Paterson 2013, mục 2.1](https://www.isg.rhul.ac.uk/tls/TLStiming.pdf#page=5)) dùng đúng kênh thời gian đó. Với HMAC-SHA1, dữ liệu được MAC dài tới 55 byte tốn 4 lần nén, còn từ 56 tới 119 byte tốn 5 lần. Bài báo cho công thức $\lceil (\ell - 55)/64 \rceil + 4$, với $\ell$ là độ dài dữ liệu được MAC. Vì $\lceil (\ell - 55)/64 \rceil = \lceil (\ell + 9)/64 \rceil - 1$, đây chính là công thức $3 + \lceil (\ell + 9)/64 \rceil$ của mục 8. Các dòng TLS ở cuối Output mục 8 đếm số lần nén thật của HMAC-SHA1 và khớp cả hai cách viết.

Bài báo gửi tới bên nhận một record gồm IV tường minh và 4 block ciphertext AES, tức 64 byte plaintext sau khi giải mã ([mục 4.1 và 4.2](https://www.isg.rhul.ac.uk/tls/TLStiming.pdf#page=7)). Block cuối là block $C^{*}$ cần đoán, và block đứng trước nó bị XOR thêm mặt nạ $\Delta$, nên block plaintext cuối là $P^{*} \oplus \Delta$, với $P^{*}$ là plaintext thật của $C^{*}$. Bên nhận bỏ padding, coi 20 byte kế tiếp là tag HMAC-SHA1, rồi MAC 13 byte header nối với phần còn lại. Khi padding sai, bài báo giả định bên nhận làm theo khuyến nghị của RFC ở trên. Bên nhận khi đó không bỏ byte nào, kể cả byte `padding_length`, và coi 20 byte cuối là tag ([mục 2](https://www.isg.rhul.ac.uk/tls/TLStiming.pdf#page=5)). Bảng dưới ghi ba trường hợp của đuôi $P^{*} \oplus \Delta$:

<div align="center">

| Đuôi của $P^{*} \oplus \Delta$ | Byte bị bỏ | Phần còn lại | Dữ liệu được MAC | Lần nén |
|:---|:---|---:|---:|---:|
| `00` | 1 byte padding | 64 - 1 - 20 = 43 byte | 56 byte | 5 |
| Padding hợp lệ dài từ 2 byte, như `01 01` | Từ 2 byte padding | Tối đa 42 byte | Tối đa 55 byte | 4 |
| Mọi mẫu khác | Không byte nào, coi như padding dài 0 | 64 - 20 = 44 byte | 57 byte | 5 |

</div>

Chỉ trường hợp thứ hai nhanh hơn một lần nén. Khi đo thấy nó, kẻ tấn công kết luận $P^{*} \oplus \Delta$ nhiều khả năng kết thúc bằng `01 01`. Với plaintext không có cấu trúc riêng, các mẫu padding dài hơn hiếm hơn khoảng 256 lần. Từ $\Delta$, họ tính được hai byte cuối của $P^{*}$. Đổi thêm byte thứ ba từ cuối của $\Delta$ rồi đo lại sẽ tách hẳn `01 01` khỏi các mẫu dài hơn ([trang 8](https://www.isg.rhul.ac.uk/tls/TLStiming.pdf#page=8)). Byte đó nằm ngoài `01 01` nhưng thuộc mọi mẫu dài từ 3 byte, nên sau khi đổi, padding chỉ còn hợp lệ nếu đuôi là `01 01`. Bài báo nêu rõ cặp 13 byte header và 20 byte tag tạo ra khác biệt này ([trang 8](https://www.isg.rhul.ac.uk/tls/TLStiming.pdf#page=8)), và tên bài lấy từ 13 byte đó ([trang 2](https://www.isg.rhul.ac.uk/tls/TLStiming.pdf#page=2)). Các dòng `p 42`, `p 43` và `p 44` ở Output mục 8 là ba độ dài 55, 56 và 57 byte.

Có hai cách chặn:

- **Tính MAC trong thời gian hằng.** Khi nhận record CBC dùng MAC-then-encrypt, `tls1_mac()` của OpenSSL truyền thêm cho provider HMAC độ dài gốc của record ([ssl3_record.c dòng 1457-1474](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L1457-L1474)). Provider khi đó tính MAC bằng `ssl3_cbc_digest_record()` ([hmac_prov.c dòng 190-214](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/macs/hmac_prov.c#L190-L214)). Hàm này coi độ dài sau khi bỏ padding là bí mật và độ dài cả record là công khai ([s3_cbc.c dòng 149-152](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_cbc.c#L149-L152)), và xử lý riêng các block cuối để không lộ chỗ dữ liệu kết thúc ([dòng 309-315](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_cbc.c#L309-L315)).
- **Đổi giao thức.** Với mã hóa rồi mới MAC (encrypt-then-MAC), MAC tính trên IV và ciphertext. Bên nhận phải (SHALL) kiểm MAC trước mọi bước khác, kể cả giải mã ([RFC 7366 mục 3](https://www.rfc-editor.org/rfc/rfc7366#section-3)). Độ dài dữ liệu được MAC khi đó chỉ phụ thuộc độ dài record trên dây, vốn công khai. Cách khác là dùng AEAD như mọi suite của TLS 1.3.

Byte thật của một record CBC TLS 1.2, cùng ca lỗi `bad_record_mac`, sẽ được viết ở [record.md](../../../network/application/tls/record/record.md), cạnh record AEAD của TLS 1.3. Suite có đuôi `_SHA` dùng HMAC-SHA1 cho record, và OpenSSL vẫn tính nó là 160 bit an toàn ([sha1.md](../sha/sha1/sha1.md) mục 10.3).

## 10. HMAC ngoài TLS

### 10.1. HOTP và TOTP

HOTP biến HMAC-SHA-1 của một bộ đếm thành một mã 6 chữ số ([RFC 4226 mục 5.3](https://www.rfc-editor.org/rfc/rfc4226#section-5.3)). Khóa là secret chung giữa máy chủ và ứng dụng sinh mã, bộ đếm $C$ là số 8 byte big-endian. TOTP là HOTP với bộ đếm lấy từ thời gian ([RFC 6238 mục 4.2](https://www.rfc-editor.org/rfc/rfc6238#section-4.2)):

$$
T = \left\lfloor \frac{t - T_0}{X} \right\rfloor
$$

Ở đây $t$ là Unix time tính bằng giây, $T_0$ = 0 và bước $X$ = 30 giây theo mặc định ([RFC 6238 mục 4.1](https://www.rfc-editor.org/rfc/rfc6238#section-4.1)). TOTP được phép dùng HMAC-SHA-256 hay HMAC-SHA-512 thay HMAC-SHA-1 ([RFC 6238 mục 1.2](https://www.rfc-editor.org/rfc/rfc6238#section-1.2)).

Bước cắt động (dynamic truncation) chọn 4 byte trong tag ([RFC 4226 mục 5.3](https://www.rfc-editor.org/rfc/rfc4226#section-5.3)):

1. offset là 4 bit thấp của byte cuối, nên nằm trong khoảng 0 tới 15.
2. Lấy 4 byte bắt đầu từ offset, đọc theo big-endian, xóa bit cao nhất, được một số 31 bit.
3. Mã là số đó modulo $10^{6}$, in đủ 6 chữ số.

RFC giải thích rằng bit cao nhất bị xóa để tránh nhầm lẫn giữa phép modulo có dấu và không dấu, vốn khác nhau giữa các bộ xử lý.

Chương trình dưới đây chạy ví dụ ở [RFC 4226 mục 5.4](https://www.rfc-editor.org/rfc/rfc4226#section-5.4), mười giá trị ở [phụ lục D](https://www.rfc-editor.org/rfc/rfc4226#appendix-D), rồi 18 giá trị TOTP ở [RFC 6238 phụ lục B](https://www.rfc-editor.org/rfc/rfc6238#appendix-B). Hai bảng được đọc thẳng từ file RFC. Cuối cùng là một ca lỗi: secret 20 byte dùng cho SHA-256 và SHA-512.

<details>
<summary>Code</summary>

```cpp
// HOTP dynamic truncation (RFC 4226 section 5.3) and TOTP (RFC 6238 section 4)
// on top of hmac.hpp, checked against RFC 4226 section 5.4 and Appendix D and
// RFC 6238 Appendix B. The test tables are read from rfc4226.txt and
// rfc6238.txt in the current directory; the section 5.4 HMAC value is copied
// from rfc4226.txt. Download, build and run:
//   curl -s -O https://www.rfc-editor.org/rfc/rfc4226.txt
//   curl -s -O https://www.rfc-editor.org/rfc/rfc6238.txt
//   g++ -std=c++17 -O2 -Wall -Wextra totp.cpp -o totp && ./totp
#include <cinttypes>
#include <cstdio>
#include <fstream>
#include <regex>
#include <string>
#include <vector>

#include "../sha/sha1/code/sha1.hpp"
#include "../sha/sha256/code/sha256.hpp"
#include "../sha/sha384/code/sha384.hpp"
#include "code/hmac.hpp"

static bytes from_hex(const std::string& hex) {
    bytes out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
        out.push_back(static_cast<std::uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
    return out;
}

static std::string to_hex(const bytes& b) {
    std::string s;
    char buf[3];
    for (auto x : b) {
        std::snprintf(buf, sizeof buf, "%02x", x);
        s += buf;
    }
    return s;
}

static bytes ascii(const std::string& s) { return bytes(s.begin(), s.end()); }

// The 8-byte big-endian counter of RFC 4226 section 5.2 (also T in TOTP).
static bytes counter_bytes(std::uint64_t c) {
    bytes out(8);
    for (int i = 7; i >= 0; --i, c >>= 8)
        out[i] = static_cast<std::uint8_t>(c);
    return out;
}

// Dynamic truncation: offset from the low 4 bits of the LAST byte of the
// digest, 4 bytes from there, top bit cleared (RFC 6238 Appendix A uses
// hash[hash.length - 1], so the same code works for 32- and 64-byte digests).
struct truncation {
    unsigned offset;
    std::uint32_t p;       // the 4 bytes at the offset, big-endian
    std::uint32_t masked;  // p & 0x7fffffff
};

static truncation truncate(const bytes& hs) {
    truncation t{};
    t.offset = hs.back() & 0x0f;
    for (unsigned i = 0; i < 4; ++i)
        t.p = (t.p << 8) | hs[t.offset + i];
    t.masked = t.p & 0x7fffffff;
    return t;
}

static std::uint32_t ten_to(int digits) {
    std::uint32_t m = 1;
    while (digits-- > 0)
        m *= 10;
    return m;
}

// The capture groups of every line of a file that matches re.
static std::vector<std::vector<std::string>> rows(const char* file, const std::regex& re) {
    std::vector<std::vector<std::string>> out;
    std::ifstream in(file);
    std::string line;
    std::smatch m;
    while (std::getline(in, line))
        if (std::regex_match(line, m, re))
            out.emplace_back(m.begin(), m.end());
    return out;
}

struct mode {
    const char* name;
    hash_func h;
    std::size_t block_size;
};

// T = (time - T0) / X with T0 = 0 and X = 30 (RFC 6238 section 4.2).
static std::uint64_t time_step(std::uint64_t time) { return (time - 0) / 30; }

static std::uint32_t totp(const mode& m, const bytes& seed, std::uint64_t t) {
    return truncate(hmac(m.h, m.block_size, seed, counter_bytes(t))).masked % ten_to(8);
}

static int mode_index(const std::string& name) {
    if (name == "SHA1")
        return 0;
    return name == "SHA256" ? 1 : 2;
}

int main() {
    std::printf("[1] RFC 4226 section 5.4: truncating a given HMAC-SHA-1 value\n");
    const bytes hs = from_hex("1f8698690e02ca16618550ef7f19da8e945b555a");
    std::printf("index    ");
    for (int i = 0; i < 20; ++i)
        std::printf(" %02d", i);
    std::printf("\nHS       ");
    for (auto b : hs)
        std::printf(" %02x", b);
    const truncation t = truncate(hs);
    const std::uint32_t code = t.masked % ten_to(6);
    std::printf("\nlast byte HS[19] = 0x%02x, offset = 0x%02x & 0xf = %u\n", hs[19], hs[19], t.offset);
    std::printf("HS[%u..%u] = %02x %02x %02x %02x -> P = 0x%08x\n", t.offset, t.offset + 3, hs[t.offset],
                hs[t.offset + 1], hs[t.offset + 2], hs[t.offset + 3], t.p);
    std::printf("P & 0x7fffffff = 0x%08x = %u\n", t.masked, t.masked);
    std::printf("HOTP = %u mod 10^6 = %06u (RFC: offset 10, DBC 0x50ef7f19, 872921) %s\n", t.masked, code,
                t.offset == 10 && t.masked == 0x50ef7f19 && code == 872921 ? "match" : "MISMATCH");

    std::printf("\n[2] RFC 4226 Appendix D: secret \"12345678901234567890\", counters 0-9\n");
    const auto hmac_rows = rows("rfc4226.txt", std::regex(R"(\s+(\d)\s+([0-9a-f]{40})\s*)"));
    const auto trunc_rows =
        rows("rfc4226.txt", std::regex(R"(\s+(\d)\s+([0-9a-f]{7,8})\s+(\d+)\s+(\d{6})\s*)"));
    std::printf("rows read from rfc4226.txt: Table 1 %zu, Table 2 %zu\n", hmac_rows.size(), trunc_rows.size());
    std::printf("C  HMAC-SHA-1(secret, C)                     off  P         P&mask    decimal     HOTP\n");
    const bytes secret20 = ascii("12345678901234567890");
    int ok = 0;
    for (std::uint64_t c = 0; c < hmac_rows.size() && c < trunc_rows.size(); ++c) {
        const bytes h = hmac(hash_of<sha1>(), sha1::block_size, secret20, counter_bytes(c));
        const truncation tr = truncate(h);
        const std::uint32_t hotp = tr.masked % ten_to(6);
        const bool match = to_hex(h) == hmac_rows[c][2] &&
                           tr.masked == std::stoul(trunc_rows[c][2], nullptr, 16) &&
                           tr.masked == std::stoul(trunc_rows[c][3]) &&
                           hotp == std::stoul(trunc_rows[c][4]);
        ok += match;
        std::printf("%" PRIu64 "  %s  %2u   %08x  %08x  %10u  %06u  %s\n", c, to_hex(h).c_str(), tr.offset, tr.p,
                    tr.masked, tr.masked, hotp, match ? "match" : "MISMATCH");
    }
    std::printf("Appendix D: %d/%zu rows match (HMAC, truncated hex, decimal, HOTP)\n", ok, hmac_rows.size());

    std::printf("\n[3] RFC 6238 Appendix B: X = 30, T0 = 0, 8 digits\n");
    const auto totp_rows = rows(
        "rfc6238.txt",
        std::regex(R"(\s*\|\s*(\d+)\s*\|[^|]*\|\s*([0-9A-F]{16})\s*\|\s*(\d{8})\s*\|\s*(SHA\d+)\s*\|)"));
    std::printf("rows read from rfc6238.txt: %zu\n", totp_rows.size());
    const mode modes[] = {{"SHA1", hash_of<sha1>(), sha1::block_size},
                          {"SHA256", hash_of<sha256>(), sha256::block_size},
                          {"SHA512", hash_of<sha512>(), sha512::block_size}};
    // Seeds of the reference code in RFC 6238 Appendix A (erratum 2866).
    const bytes seeds[] = {ascii("12345678901234567890"), ascii("12345678901234567890123456789012"),
                           ascii("1234567890123456789012345678901234567890123456789012345678901234")};
    std::printf("seed bytes: SHA1 %zu, SHA256 %zu, SHA512 %zu\n", seeds[0].size(), seeds[1].size(),
                seeds[2].size());
    std::printf("time         T (hex)           mode    TOTP      table\n");
    ok = 0;
    for (const auto& r : totp_rows) {
        const std::uint64_t time = std::stoull(r[1]);
        const int k = mode_index(r[4]);
        const std::uint64_t t_steps = time_step(time);
        const std::uint32_t got = totp(modes[k], seeds[k], t_steps);
        char t_hex[17];
        std::snprintf(t_hex, sizeof t_hex, "%016" PRIX64, t_steps);
        const bool match = r[2] == t_hex && got == std::stoul(r[3]);
        ok += match;
        std::printf("%-11" PRIu64 "  %s  %-6s  %08u  %s %s\n", time, t_hex, modes[k].name, got, r[3].c_str(),
                    match ? "match" : "MISMATCH");
    }
    std::printf("Appendix B: %d/%zu rows match (T and TOTP)\n", ok, totp_rows.size());

    std::printf("\n[4] SHA256 and SHA512 rows with the 20-byte seed of the Appendix B prose\n");
    int tried = 0;
    ok = 0;
    for (const auto& r : totp_rows) {
        if (r[4] == "SHA1")
            continue;
        const int k = mode_index(r[4]);
        const std::uint32_t got = totp(modes[k], seeds[0], time_step(std::stoull(r[1])));
        const bool match = got == std::stoul(r[3]);
        ++tried;
        ok += match;
        std::printf("%-11s  %-6s  %08u  %s %s\n", r[1].c_str(), modes[k].name, got, r[3].c_str(),
                    match ? "match" : "MISMATCH");
    }
    std::printf("20-byte seed: %d/%d SHA256 and SHA512 rows match\n", ok, tried);
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://www.rfc-editor.org/rfc/rfc4226.txt
curl -s -O https://www.rfc-editor.org/rfc/rfc6238.txt
g++ -std=c++17 -O2 -Wall -Wextra totp.cpp -o totp && ./totp
# -> [1] RFC 4226 section 5.4: truncating a given HMAC-SHA-1 value
# -> index     00 01 02 03 04 05 06 07 08 09 10 11 12 13 14 15 16 17 18 19
# -> HS        1f 86 98 69 0e 02 ca 16 61 85 50 ef 7f 19 da 8e 94 5b 55 5a
# -> last byte HS[19] = 0x5a, offset = 0x5a & 0xf = 10
# -> HS[10..13] = 50 ef 7f 19 -> P = 0x50ef7f19
# -> P & 0x7fffffff = 0x50ef7f19 = 1357872921
# -> HOTP = 1357872921 mod 10^6 = 872921 (RFC: offset 10, DBC 0x50ef7f19, 872921) match
# ->
# -> [2] RFC 4226 Appendix D: secret "12345678901234567890", counters 0-9
# -> rows read from rfc4226.txt: Table 1 10, Table 2 10
# -> C  HMAC-SHA-1(secret, C)                     off  P         P&mask    decimal     HOTP
# -> 0  cc93cf18508d94934c64b65d8ba7667fb7cde4b0   0   cc93cf18  4c93cf18  1284755224  755224  match
# -> 1  75a48a19d4cbe100644e8ac1397eea747a2d33ab  11   c1397eea  41397eea  1094287082  287082  match
# -> 2  0bacb7fa082fef30782211938bc1c5e70416ff44   4   082fef30  082fef30   137359152  359152  match
# -> 3  66c28227d03a2d5529262ff016a1e6ef76557ece  14   e6ef7655  66ef7655  1726969429  969429  match
# -> 4  a904c900a64b35909874b33e61c5938a8e15ed1c  12   61c5938a  61c5938a  1640338314  338314  match
# -> 5  a37e783d7b7233c083d4f62926c7a25f238d0316   6   33c083d4  33c083d4   868254676  254676  match
# -> 6  bc9cd28561042c83f219324d3c607256c03272ae  14   7256c032  7256c032  1918287922  287922  match
# -> 7  a4fb960c0bc06e1eabb804e5b397cdc4b45596fa  10   04e5b397  04e5b397    82162583  162583  match
# -> 8  1b3c89f65e6c9e883012052823443f048b4332db  11   2823443f  2823443f   673399871  399871  match
# -> 9  1637409809a679dc698207310c8c7fc07290d9e5   5   a679dc69  2679dc69   645520489  520489  match
# -> Appendix D: 10/10 rows match (HMAC, truncated hex, decimal, HOTP)
# ->
# -> [3] RFC 6238 Appendix B: X = 30, T0 = 0, 8 digits
# -> rows read from rfc6238.txt: 18
# -> seed bytes: SHA1 20, SHA256 32, SHA512 64
# -> time         T (hex)           mode    TOTP      table
# -> 59           0000000000000001  SHA1    94287082  94287082 match
# -> 59           0000000000000001  SHA256  46119246  46119246 match
# -> 59           0000000000000001  SHA512  90693936  90693936 match
# -> 1111111109   00000000023523EC  SHA1    07081804  07081804 match
# -> 1111111109   00000000023523EC  SHA256  68084774  68084774 match
# -> 1111111109   00000000023523EC  SHA512  25091201  25091201 match
# -> 1111111111   00000000023523ED  SHA1    14050471  14050471 match
# -> 1111111111   00000000023523ED  SHA256  67062674  67062674 match
# -> 1111111111   00000000023523ED  SHA512  99943326  99943326 match
# -> 1234567890   000000000273EF07  SHA1    89005924  89005924 match
# -> 1234567890   000000000273EF07  SHA256  91819424  91819424 match
# -> 1234567890   000000000273EF07  SHA512  93441116  93441116 match
# -> 2000000000   0000000003F940AA  SHA1    69279037  69279037 match
# -> 2000000000   0000000003F940AA  SHA256  90698825  90698825 match
# -> 2000000000   0000000003F940AA  SHA512  38618901  38618901 match
# -> 20000000000  0000000027BC86AA  SHA1    65353130  65353130 match
# -> 20000000000  0000000027BC86AA  SHA256  77737706  77737706 match
# -> 20000000000  0000000027BC86AA  SHA512  47863826  47863826 match
# -> Appendix B: 18/18 rows match (T and TOTP)
# ->
# -> [4] SHA256 and SHA512 rows with the 20-byte seed of the Appendix B prose
# -> 59           SHA256  32247374  46119246 MISMATCH
# -> 59           SHA512  69342147  90693936 MISMATCH
# -> 1111111109   SHA256  34756375  68084774 MISMATCH
# -> 1111111109   SHA512  63049338  25091201 MISMATCH
# -> 1111111111   SHA256  74584430  67062674 MISMATCH
# -> 1111111111   SHA512  54380122  99943326 MISMATCH
# -> 1234567890   SHA256  42829826  91819424 MISMATCH
# -> 1234567890   SHA512  76671578  93441116 MISMATCH
# -> 2000000000   SHA256  78428693  90698825 MISMATCH
# -> 2000000000   SHA512  56464532  38618901 MISMATCH
# -> 20000000000  SHA256  24142410  77737706 MISMATCH
# -> 20000000000  SHA512  69481994  47863826 MISMATCH
# -> 20-byte seed: 0/12 SHA256 and SHA512 rows match
```

</details>

Bảng dưới đọc bước cắt của ví dụ ở RFC 4226 mục 5.4 từ phần `[1]` của Output:

<div align="center">

| Bước | Giá trị |
|:---|:---|
| Byte cuối, `HS[19]` | `5a` |
| offset = `5a` AND `0f` | 10 |
| `HS[10]` tới `HS[13]` | `50 ef 7f 19` |
| Xóa bit cao nhất | `50ef7f19` = 1357872921, bit cao vốn bằng 0 |
| 1357872921 mod $10^{6}$ | 872921 |

</div>

- **Bước xóa bit cao có tác dụng ở bộ đếm 0, 1, 3 và 9** của phụ lục D, nơi byte đầu của 4 byte được chọn từ `80` trở lên. Với bộ đếm 0, `cc93cf18` thành `4c93cf18` = 1284755224, cho mã 755224.
- **TOTP khớp cả 18 giá trị.** Ở giây 59, $T = \lfloor 59 / 30 \rfloor$ = 1. Với SHA-256 và SHA-512, offset lấy từ byte cuối của digest 32 hay 64 byte, như mã Java ở [RFC 6238 phụ lục A](https://www.rfc-editor.org/rfc/rfc6238#appendix-A), và mã có 8 chữ số.
- **Secret của SHA-256 và SHA-512 dài 32 và 64 byte.** Văn bản phụ lục B ghi một secret 20 byte cho cả ba hàm băm, nhưng mã Java ở phụ lục A dùng ba secret dài 20, 32 và 64 byte. Errata 2866, đã được xác nhận, sửa văn bản theo mã ([rfc-editor.org](https://www.rfc-editor.org/errata/eid2866)). Dùng secret 20 byte thì không dòng SHA-256 hay SHA-512 nào khớp, vì $K_0$ khác.

Secret của HOTP phải dài ít nhất 128 bit, và RFC khuyên 160 bit ([RFC 4226 mục 4](https://www.rfc-editor.org/rfc/rfc4226#section-4)). Mã 6 chữ số chỉ có $10^{6}$ giá trị, nên một lần đoán bừa đúng với xác suất khoảng $10^{-6}$.

### 10.2. Các ca khác

- **JWT với HS256** ([RFC 7518 mục 3.2](https://www.rfc-editor.org/rfc/rfc7518#section-3.2)): chữ ký của token là HMAC-SHA-256. Khóa phải dài ít nhất bằng đầu ra của hàm băm, tức 256 bit với HS256 (MUST), và phép so tag phải chạy trong thời gian hằng (MUST).
- **AWS Signature Version 4** ([AWS IAM User Guide](https://docs.aws.amazon.com/IAM/latest/UserGuide/create-signed-request.html)): khóa ký sinh bằng bốn lần HMAC-SHA256 nối tiếp, với dữ liệu lần lượt là ngày, region, tên dịch vụ và chuỗi `aws4_request`. Khóa của lần đầu là secret access key có tiền tố `AWS4`. Chữ ký là HMAC-SHA256 của chuỗi cần ký với khóa ký đó, in hex chữ thường. Khóa ký vì vậy chỉ dùng được cho một ngày, một region và một dịch vụ.
- **Webhook của GitHub** ([GitHub Docs](https://docs.github.com/en/webhooks/using-webhooks/validating-webhook-deliveries)): header `X-Hub-Signature-256` chứa `sha256=` nối với hex của HMAC-SHA256 trên payload, tính bằng secret của webhook. Header cũ `X-Hub-Signature` dùng HMAC-SHA1 và chỉ còn để tương thích.
- **PBKDF2** ([RFC 8018 mục 5.2](https://www.rfc-editor.org/rfc/rfc8018#section-5.2)): HMAC làm PRF, với mật khẩu làm khóa HMAC, lặp $c$ lần cho mỗi khối đầu ra (mục 5).

## 11. Sai lầm thường gặp

1. **So tag bằng `memcmp()`, `==` hay vòng lặp dừng sớm.** Thời gian lộ số byte đúng ở đầu tag. Dùng `CRYPTO_memcmp()` hay `hmac.compare_digest()` (mục 7).
2. **Tự dựng MAC bằng $H(K \,\|\, m)$ hay $H(m \,\|\, K)$.** Cách đầu bị length extension, cách sau chỉ an toàn khi hàm băm còn kháng va chạm (mục 2). Dùng HMAC.
3. **Chỉ kiểm bản cài bằng vector của RFC.** Lỗi `>=` khi quyết định băm khóa và lỗi đọc khóa như chuỗi C đều qua cả 28 vector (mục 4.2). So với một bản cài độc lập trên mọi độ dài khóa quanh $B$.
4. **Lấy $B$ = 64 cho mọi hàm băm.** SHA-384 và SHA-512 có block 128 byte. Sai $B$ thì mọi tag sai (mục 4.2).
5. **Dùng lại `EVP_MAC_CTX` bằng `EVP_MAC_init(ctx, NULL, 0, NULL)` trên OpenSSL 3.0.2.** Hàm trả về 1, nhưng tag kế tiếp sai (mục 8).
6. **Dùng khóa ngắn, hay dùng thẳng mật khẩu làm khóa MAC.** Khóa phải ngẫu nhiên, dài ít nhất $L$ byte theo RFC 2104 và ít nhất 128 bit theo bản nháp SP 800-224 (mục 5). Mật khẩu không phải khóa ngẫu nhiên, nên phải đi qua một KDF như PBKDF2 trước (mục 10.2).
7. **Cắt tag mà không giới hạn số lần kiểm sai.** Với tag $\lambda$ bit và $2^{t}$ lần kiểm sai được phép, xác suất chấp nhận tag giả là $2^{-(\lambda - t)}$ (mục 6.4).
8. **Lấy độ dài tag theo tag nhận được.** Bên kiểm làm vậy thì một tag 1 byte qua được sau tối đa 256 lần thử. Cố định $\lambda$ cho mỗi khóa (mục 6.4).
9. **Nghĩ MAC chống được gửi lại hay chống chối bỏ.** Giao thức phải đưa số thứ tự vào phần được MAC. Cần chống chối bỏ thì dùng chữ ký số (mục 2).
10. **Nghĩ HMAC-SHA1 đã bị phá vì SHA-1 có va chạm.** HMAC không cần kháng va chạm (mục 6.2). Hệ thống mới vẫn nên chọn HMAC-SHA-256.

## 12. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Tham số | Giá trị |
|:---|:---|
| Công thức | $H\big((K_0 \oplus \mathrm{opad}) \,\|\, H((K_0 \oplus \mathrm{ipad}) \,\|\, m)\big)$ |
| ipad, opad | Byte `36` và byte `5c`, mỗi byte lặp $B$ lần |
| $K_0$ | Khóa dài hơn $B$: $H(K)$ đệm `00` tới $B$ byte. Còn lại: $K$ đệm `00` tới $B$ byte |
| $B$, $L$ (byte) | SHA-1: 64, 20. SHA-256: 64, 32. SHA-384: 128, 48. SHA-512: 128, 64 |
| Số lần nén, SHA-256, message $\ell$ byte | $3 + \lceil (\ell + 9)/64 \rceil$; tính trước block khóa thì $1 + \lceil (\ell + 9)/64 \rceil$ |
| Vector thử | RFC 2202 cho SHA-1, RFC 4231 cho SHA-224 tới SHA-512. Ca 2, HMAC-SHA-256: `5bdcc146...` |
| Khóa tương đương | $K$ và $K$ nối byte `00` khi vẫn không quá $B$ byte; $K$ và $H(K)$ khi $K$ dài hơn $B$ |

</div>

- An toàn: HMAC là PRF nếu hàm nén là PRF (Bellare 2006). Kháng va chạm không cần, nên HMAC-SHA1 vẫn đứng vững.
- Tấn công tổng quát cần cỡ $2^{n/2}$ tag cùng một khóa, $n$ là số bit của chaining value: $2^{128}$ với SHA-256.
- Cắt tag: RFC 2104 đòi không dưới nửa digest và không dưới 80 bit. NIST cho phép từ 32 bit, kèm giới hạn số lần kiểm sai.
- So tag bằng `CRYPTO_memcmp()` hay `hmac.compare_digest()`, không dùng `memcmp()`.
- TLS 1.3: HKDF ([hkdf.md](../../kdf/hkdf/hkdf.md)) và Finished. TLS 1.2: PRF, và MAC của record CBC. Với HMAC-SHA1, dữ liệu được MAC dài 55 byte tốn 4 lần nén, 56 byte tốn 5, và Lucky Thirteen đo chênh lệch đó.
- OpenSSL 3.0.2: dùng lại khóa bằng `HMAC_Init_ex()` với khóa NULL, không bằng `EVP_MAC_init()` với khóa NULL.

## 13. Nguồn tham khảo

- H. Krawczyk, M. Bellare, R. Canetti, RFC 2104, *HMAC: Keyed-Hashing for Message Authentication*, 1997, mục 1 tới 6. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2104)
- NIST, *FIPS PUB 198-1, The Keyed-Hash Message Authentication Code (HMAC)*, 2008, mục 1 (hàm băm được duyệt), 2.3 (ký hiệu), 3, 4 (bước 1 tới 9), 5 (cắt ngắn) và 6 (tính trước). [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.198-1.pdf)
- NIST, *FIPS PUB 180-4, Secure Hash Standard (SHS)*, 2015, mục 1 (Figure 1), 5.1.1 và 5.1.2 (padding). [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.180-4.pdf)
- Q. Dang, *NIST SP 800-107 Rev. 1, Recommendation for Applications Using Approved Hash Algorithms*, 2012, mục 5.3.2 tới 5.3.5 và chú thích ở trang 17. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-107r1.pdf)
- M. Sönmez Turan, L. Brandão, *NIST SP 800-224 (Initial Public Draft), Keyed-Hash Message Authentication Code (HMAC): Specification of HMAC and Recommendations for Message Authentication*, 2024, mục 3 (R2, R7, R8). [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-224.ipd.pdf)
- J. Kelsey, S. Chang, R. Perlner, *NIST SP 800-185, SHA-3 Derived Functions: cSHAKE, KMAC, TupleHash and ParallelHash*, 2016, mục 4.1 và 4.3 (KMAC). [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-185.pdf)
- P. Cheng, R. Glenn, RFC 2202, *Test Cases for HMAC-MD5 and HMAC-SHA-1*, 1997, mục 1 và 3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2202)
- M. Nystrom, RFC 4231, *Identifiers and Test Vectors for HMAC-SHA-224, HMAC-SHA-256, HMAC-SHA-384, and HMAC-SHA-512*, 2005, mục 4, gồm mục 4.6 (cắt còn 128 bit). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4231)
- M. Bellare, R. Canetti, H. Krawczyk, *Keying Hash Functions for Message Authentication*, CRYPTO 1996, bản đầy đủ tháng 6/1996. Phần được dùng: mục 4.1 (NMAC, định lý 4.1), mục 5.2 (HMAC là NMAC), trang 15 và 16 (tấn công ngày sinh: số tag cần có, và chỉ giả mạo, không lộ khóa). [cseweb.ucsd.edu](https://cseweb.ucsd.edu/~mihir/papers/kmd5.pdf)
- M. Bellare, *New Proofs for NMAC and HMAC: Security without Collision-Resistance*, CRYPTO 2006, phần tóm tắt của bản trên Cryptology ePrint Archive 2006/043. [eprint.iacr.org](https://eprint.iacr.org/2006/043)
- B. Preneel, P. van Oorschot, *MDx-MAC and Building Fast MACs from Hash Functions*, CRYPTO 1995, LNCS 963, mục 1 và 3 (bổ đề 1, mệnh đề 2). [doi.org](https://doi.org/10.1007/3-540-44750-4_1)
- S. Turner, L. Chen, RFC 6151, *Updated Security Considerations for the MD5 Message-Digest and the HMAC-MD5 Algorithms*, 2011, mục 2 và 2.3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6151)
- T. Polk, L. Chen, S. Turner, P. Hoffman, RFC 6194, *Security Considerations for the SHA-0 and SHA-1 Message-Digest Algorithms*, 2011, mục 3.3 và 4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6194)
- N. AlFardan, K. Paterson, *Lucky Thirteen: Breaking the TLS and DTLS Record Protocols*, IEEE Symposium on Security and Privacy 2013, bản của tác giả ngày 27/2/2013, mục 1.1, 2, 2.1, 4.1 và 4.2. [isg.rhul.ac.uk](https://www.isg.rhul.ac.uk/tls/TLStiming.pdf)
- T. Dierks, E. Rescorla, RFC 5246, *The Transport Layer Security (TLS) Protocol Version 1.2*, 2008, mục 5 (PRF), 6.1, 6.2.1, 6.2.3, 6.2.3.1, 6.2.3.2 (gồm Implementation note), 6.3 (key block), 7.4.9 và 8.1 (master secret). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5246)
- K. Bhargavan, A. Delignat-Lavaud, A. Pironti, A. Langley, M. Ray, RFC 7627, *Transport Layer Security (TLS) Session Hash and Extended Master Secret Extension*, 2015, mục 3 và 4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7627)
- M. Dworkin, *NIST SP 800-38A, Recommendation for Block Cipher Modes of Operation: Methods and Techniques*, 2001, mục 6.2 (giải mã CBC). [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf)
- E. Rescorla, RFC 9846, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2026, mục 4.5.3 (Finished), 5.2 (AEAD) và 7.1 (key schedule, HKDF-Expand-Label, độ dài nhãn). RFC này thay RFC 8446 (2018), nơi Finished nằm ở mục 4.4.4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9846)
- S. Smyshlyaev, D. Belyavskiy, E. Alekseev, RFC 9189, *GOST Cipher Suites for Transport Layer Security (TLS) Protocol Version 1.2*, 2022, mục 4.2.6. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9189)
- P. Gutmann, RFC 7366, *Encrypt-then-MAC for Transport Layer Security (TLS) and Datagram Transport Layer Security (DTLS)*, 2014, phần tóm tắt và mục 3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7366)
- D. M'Raihi, M. Bellare, F. Hoornaert, D. Naccache, O. Ranen, RFC 4226, *HOTP: An HMAC-Based One-Time Password Algorithm*, 2005, mục 4 (R6), 5.3, 5.4 và phụ lục D. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4226)
- D. M'Raihi, S. Machani, M. Pei, J. Rydell, RFC 6238, *TOTP: Time-Based One-Time Password Algorithm*, 2011, mục 1.2, 4.1, 4.2, phụ lục A và B, cùng Errata ID 2866. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6238)
- M. Jones, RFC 7518, *JSON Web Algorithms (JWA)*, 2015, mục 3.2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7518)
- K. Moriarty, B. Kaliski, A. Rusch, RFC 8018, *PKCS #5: Password-Based Cryptography Specification Version 2.1*, 2017, mục 5.2 và phụ lục B.1.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8018)
- M. Bynens, *PBKDF2+HMAC hash collisions explained*, 2014, cặp mật khẩu ví dụ. [mathiasbynens.be](https://mathiasbynens.be/notes/pbkdf2-hmac)
- Amazon Web Services, *Create a signed AWS API request*, IAM User Guide, bản truy cập năm 2026, phần tính khóa ký và chữ ký. [docs.aws.amazon.com](https://docs.aws.amazon.com/IAM/latest/UserGuide/create-signed-request.html)
- GitHub, *Validating webhook deliveries*, GitHub Docs, bản truy cập năm 2026, header `X-Hub-Signature-256` và lời khuyên về phép so. [docs.github.com](https://docs.github.com/en/webhooks/using-webhooks/validating-webhook-deliveries)
- Linux man-pages, *memcmp(3)*, bản 5.10 trong gói manpages-dev của Ubuntu 22.04, mục NOTES. [manpages.ubuntu.com](https://manpages.ubuntu.com/manpages/jammy/man3/memcmp.3.html)
- OpenSSL, *CRYPTO_memcmp(3)* và *openssl-mac(1)*, trang man của phiên bản 3.0 (2021). [docs.openssl.org](https://docs.openssl.org/3.0/man3/CRYPTO_memcmp/)
- Python Software Foundation, *hmac, Keyed-Hashing for Message Authentication*, tài liệu Python 3.10 (2021), `hmac.compare_digest()`. [docs.python.org](https://docs.python.org/3.10/library/hmac.html#hmac.compare_digest)
- OpenSSL, source tại tag openssl-3.0.2 (2022): `crypto/hmac/hmac.c`, `crypto/hmac/hmac_local.h`, `crypto/evp/mac_lib.c`, `crypto/cpuid.c`, `crypto/x86_64cpuid.pl`, `include/crypto/md32_common.h`, `providers/implementations/macs/hmac_prov.c`, `providers/implementations/kdfs/tls1_prf.c`, `ssl/s3_cbc.c`, `ssl/t1_enc.c`, `ssl/record/ssl3_record.c`; và `providers/implementations/macs/hmac_prov.c` tại tag openssl-3.0.13. [github.com](https://github.com/openssl/openssl/tree/openssl-3.0.2)
- GNU C Library, source tại tag glibc-2.35 (2022): `sysdeps/x86_64/multiarch/ifunc-memcmp.h` và `sysdeps/x86_64/multiarch/memcmp-avx2-movbe.S`. [github.com](https://github.com/bminor/glibc/tree/glibc-2.35)
