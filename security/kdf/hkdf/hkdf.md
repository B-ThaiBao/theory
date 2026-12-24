# HKDF (HMAC-based Extract-and-Expand Key Derivation Function)

> Đọc sau [hmac.md](../../hash/hmac/hmac.md) mục 3 (cấu trúc HMAC và khóa $K_0$), mục 5 (các khóa HMAC tương đương) và mục 8 (đếm lần nén, giá các cách gọi HMAC của OpenSSL). Note này nói HKDF biến một bí mật chung thành các khóa cần dùng ra sao. Nội dung gồm hai bước Extract và Expand, từng quy tắc của RFC 5869 kèm cách OpenSSL 3.0.2 cài nó, cách các giao thức thiết kế tham số `info`, và các cách dùng sai hay gặp. Vì sao bí mật Diffie-Hellman không dùng thẳng làm khóa được có ở [ecdh.md](../../key-exchange/ecdh/ecdh.md) mục 7. Ứng dụng lớn nhất của HKDF là key schedule của TLS 1.3, ở [key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md).
>
> Điều đáng ngạc nhiên nhất: với cùng đầu vào và cùng nhãn ngữ cảnh, khóa 16 byte chính là 16 byte đầu của khóa 32 byte, vì HKDF-Expand không biết nó đang sinh bao nhiêu byte (mục 4.3).
>
> Số đo lấy trên Ubuntu 22.04 (kernel 6.8), OpenSSL 3.0.2 (gói Ubuntu 3.0.2-0ubuntu1.30), g++ 11.4 và CPU Intel Core Ultra 7 165H. Phần lớn chương trình dùng [code/hkdf.hpp](code/hkdf.hpp), dựng trên [hmac.hpp](../../hash/hmac/code/hmac.hpp) và thư viện SHA tự cài của các note SHA. Chương trình nào include các file đó thì lưu vào thư mục của note, cạnh `hkdf.md`, vì đường dẫn include là tương đối.

## 1. Ý chính cần nắm

> HKDF là hai bước HMAC. Extract tính khóa giả ngẫu nhiên (pseudorandom key, PRK) $\mathrm{PRK} = \mathrm{HMAC}(\mathrm{salt}, \mathrm{IKM})$, với salt làm khóa HMAC và vật liệu khóa đầu vào (input keying material, IKM) làm message. PRK dài HashLen byte, tức độ dài digest của hàm băm. Expand dùng PRK làm khóa HMAC, nối các khối $T(i) = \mathrm{HMAC}(\mathrm{PRK}, T(i-1) \,\|\, \mathrm{info} \,\|\, i)$ rồi giữ $L$ byte đầu. Byte đếm $i$ chỉ dài một byte, nên đầu ra dài tối đa $255 \cdot \mathrm{HashLen}$ byte. Các khóa sinh từ cùng một PRK chỉ khác nhau nhờ `info`, nên mỗi khóa cần một `info` riêng, mã hóa không mập mờ. HKDF không làm chậm việc đoán, nên không dùng cho mật khẩu.

- **Là gì**: một hàm dẫn xuất khóa (key derivation function, KDF) dựng trên HMAC, định nghĩa ở [RFC 5869 mục 2](https://www.rfc-editor.org/rfc/rfc5869#section-2) năm 2010, theo mô hình extract-then-expand.
- **Để làm gì**: biến một bí mật chung, như bí mật Diffie-Hellman, thành một hay nhiều khóa có độ dài cần dùng, mỗi khóa gắn với một ngữ cảnh. TLS 1.3, QUIC, HPKE và content coding aes128gcm của HTTP sinh khóa bằng HKDF. IKEv2 dùng cùng cấu trúc từ trước khi có RFC 5869 (mục 6).
- **Vì sao cần hiểu cơ chế**: cơ chế giải thích vì sao khóa AES-128 là nửa đầu của khóa AES-256 khi hai khóa dùng chung `info` (mục 7.2). Nó cũng giải thích vì sao đổi chỗ salt với IKM không gây lỗi nào cho tới lúc giải mã hỏng (mục 7.1). Cơ chế của HMAC giải thích vì sao với SHA-256, salt rỗng, salt 32 byte `00` và salt 64 byte `00` cho cùng PRK (mục 3.2). Trên mật khẩu, HKDF cho phép thử khoảng 638 000 mật khẩu mỗi giây trên một lõi (mục 7.4).

## 2. Bài toán dẫn xuất khóa

Một KDF nhận vật liệu khóa ban đầu và sinh ra một hay nhiều khóa bí mật đủ mạnh ([RFC 5869 mục 1](https://www.rfc-editor.org/rfc/rfc5869#section-1)). Ba yêu cầu khiến việc này không chỉ là băm bí mật một lần:

- **Đầu vào không đều.** Bí mật Diffie-Hellman là một phần tử của nhóm, không phải chuỗi byte ngẫu nhiên đều. Bit cao nhất của bí mật X25519 luôn bằng 0, và chỉ khoảng một nửa số phần tử của trường P-256 là hoành độ của một điểm trên đường cong ([ecdh.md](../../key-exchange/ecdh/ecdh.md) mục 7 đếm cả hai). RFC 5869 mục 1 thêm rằng kẻ tấn công có thể biết một phần đầu vào, như với giá trị Diffie-Hellman.
- **Cần nhiều khóa, mỗi khóa một độ dài.** Một chiều của kết nối TLS 1.3 với AES-128-GCM cần khóa 16 byte và IV 12 byte ([key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md) mục 3). Trao đổi khóa chỉ cho một bí mật.
- **Mỗi khóa gắn với một ngữ cảnh.** Cùng một bí mật dùng ở hai nơi phải cho hai khóa không liên quan ([RFC 5869 mục 3.2](https://www.rfc-editor.org/rfc/rfc5869#section-3.2)).

HKDF tách việc này thành hai bước, theo mô hình extract-then-expand ([RFC 5869 mục 1](https://www.rfc-editor.org/rfc/rfc5869#section-1)). Extract cô đặc độ ngẫu nhiên đang rải rác trong IKM thành một khóa ngắn nhưng mạnh, là PRK. Expand kéo PRK thành bao nhiêu byte khóa cũng được, khác nhau theo `info`. Khi đầu vào đã là một khóa ngẫu nhiên tốt thì bỏ được Extract (mục 3.4). Bài báo của Krawczyk phân tích HKDF dựa trên hai tính chất của HMAC: trích độ ngẫu nhiên (extraction) và giả ngẫu nhiên (pseudorandomness) ([Krawczyk 2010](https://eprint.iacr.org/2010/264), phần tóm tắt). Extract dựa vào tính chất thứ nhất: HMAC với salt làm khóa biến một IKM không đều thành PRK trông ngẫu nhiên đều. Expand dựa vào tính chất thứ hai: HMAC với khóa ngẫu nhiên đều là một hàm giả ngẫu nhiên (pseudorandom function, PRF) ([hmac.md](../../hash/hmac/hmac.md) mục 6.2). Vì vậy các khối sinh từ PRK với các message khác nhau trông như ngẫu nhiên và độc lập.

Bảng dưới ghi các đại lượng của HKDF theo [RFC 5869 mục 2.2, 2.3](https://www.rfc-editor.org/rfc/rfc5869#section-2.2) và [RFC 5869 mục 3.1](https://www.rfc-editor.org/rfc/rfc5869#section-3.1). HashLen là độ dài digest của hàm băm: 20 byte với SHA-1, 32 byte với SHA-256, 48 byte với SHA-384.

<div align="center">

| Đại lượng | Vai trò | Độ dài | Bí mật |
|:---|:---|:---|:---:|
| IKM | Vật liệu khóa đầu vào, như bí mật ECDHE | Tùy ý | Có |
| salt | Khóa HMAC của Extract, tùy chọn | Tùy ý, lý tưởng là HashLen byte ngẫu nhiên | Không cần |
| PRK | Đầu ra của Extract, khóa HMAC của Expand | HashLen byte | Có |
| `info` | Ngữ cảnh: giao thức, thuật toán, nhãn | Tùy ý trong RFC, có thể rỗng | Không |
| $L$ | Số byte cần sinh | Tối đa $255 \cdot \mathrm{HashLen}$ | Không |
| OKM (output keying material) | Các khóa cần dùng | $L$ byte | Có |

</div>

Hình dưới vẽ hai bước với số byte của ca kiểm thử (test vector) A.1, ca đầu trong bảy ca ở phụ lục A của RFC 5869 (mục 5). Ca này có salt 13 byte, IKM 22 byte, `info` 10 byte và $L = 42$. Mỗi ô tím là một lần gọi HMAC-SHA256:

<p align="center">
  <img src="images/hkdf_flow.svg" alt="Sơ đồ HKDF-SHA256 với ca A.1. Bước 1, Extract: salt 13 byte công khai đi vào HMAC ở vị trí khóa, IKM 22 byte bí mật đi vào ở vị trí message, ra PRK 32 byte bí mật. Bước 2, Expand: PRK là khóa HMAC của hai lần gọi. T(1) là HMAC của PRK trên info nối byte 01, message 11 byte. T(2) là HMAC của PRK trên T(1) nối info nối byte 02, message 43 byte. info 10 byte đi vào cả hai lần gọi. Bước 3: OKM 42 byte gồm 32 byte của T(1) và 10 byte đầu của T(2); 22 byte cuối của T(2) bị bỏ.">
</p>

Ba điều đọc được từ hình:

- **Salt đứng ở vị trí khóa của HMAC, IKM ở vị trí message.** RFC 5869 mục 2.1 nhắc riêng điều này, vì tên IKM (input keying material) có chữ "key" nhưng IKM không phải khóa HMAC (mục 7.1).
- **PRK là khóa HMAC của mọi khối Expand.** `info` và byte đếm nằm trong message, sau khối trước.
- **Expand sinh theo khối 32 byte rồi cắt.** 42 byte cần hai khối, và 22 byte cuối của $T(2)$ bị bỏ.

## 3. HKDF-Extract

### 3.1. Định nghĩa

Extract là một lần gọi HMAC, với $H$ là hàm băm của HKDF ([RFC 5869 mục 2.2](https://www.rfc-editor.org/rfc/rfc5869#section-2.2)):

$$
\mathrm{PRK} = \mathrm{HMAC}_{H}(\mathrm{salt}, \mathrm{IKM})
$$

Đối số đầu của HMAC là khóa. PRK dài HashLen byte, dù IKM dài bao nhiêu. Trong [code/hkdf.hpp](code/hkdf.hpp#L42-L45), Extract là hai dòng:

```cpp
inline bytes hkdf_extract(const hkdf_hash& hf, const bytes& salt, const bytes& ikm) {
    const bytes key = salt.empty() ? bytes(hf.hash_len, 0x00) : salt;
    return hmac(hf.h, hf.block_size, key, ikm);
}
```

Salt và IKM đi vào HMAC nguyên văn, không kèm trường độ dài hay dấu phân cách nào. Vì vậy mọi quy tắc còn lại của Extract là quy tắc của HMAC: khóa được đưa về đúng một block, gọi là $K_0$ ([hmac.md](../../hash/hmac/hmac.md) mục 3.1). Hai salt cho cùng $K_0$ thì cho cùng PRK (mục 3.2 và 3.3).

Salt khác IKM ở hai điểm: nó không cần giữ bí mật, và dùng lại được ([RFC 5869 mục 3.1](https://www.rfc-editor.org/rfc/rfc5869#section-3.1)). RFC 5869 mục 3.1 viết rằng salt làm HKDF mạnh lên đáng kể, và khuyến khích ứng dụng đưa salt vào khi có. Mục đó cũng nói vài ứng dụng có sẵn salt bí mật, và khi đó HKDF còn bảo đảm an toàn mạnh hơn. HPKE dùng đúng cách này (mục 6). Dù công khai hay bí mật, salt phải độc lập với IKM, và kẻ tấn công không được chọn hay sửa nó. Ví dụ, IKE lấy salt từ nonce của hai bên, nên phải xác thực các nonce đó trước khi dùng ([RFC 5869 mục 3.4](https://www.rfc-editor.org/rfc/rfc5869#section-3.4)).

Chương trình dưới đây chạy ca A.1 và ca A.2 của RFC 5869 qua `code/hkdf.hpp`, từng lần gọi HMAC một. Nó đọc đầu vào và kết quả mong đợi từ file RFC. Với mỗi lần gọi HMAC, nó in khóa và message dạng hex dump, rồi đếm số lần nén SHA-256 bằng callback `on_block` như [hmac.md](../../hash/hmac/hmac.md) mục 8. Mục này dùng phần Extract của Output, mục 4.1 dùng phần Expand.

<details>
<summary>Code</summary>

```cpp
// HKDF-SHA256 one HMAC call at a time on RFC 5869 Appendix A.1 and A.2, read
// from rfc5869.txt: the key and message of every HMAC call, its output, and
// the number of SHA-256 compression-function calls of its inner and outer
// hash, each next to the count from the padding rule.
// Build and run:
//   curl -s -O https://www.rfc-editor.org/rfc/rfc5869.txt
//   g++ -std=c++17 -O2 -Wall -Wextra trace.cpp -o trace && ./trace rfc5869.txt

#include <cstdio>
#include <fstream>
#include <map>
#include <regex>
#include <string>

#include "../../hash/sha/sha256/code/sha256.hpp"
#include "code/hkdf.hpp"

using u64 = unsigned long long;
using vectors = std::map<int, std::map<std::string, std::string>>;

// Appendix A: "   IKM  = 0x0b0b... (22 octets)". A hex value may go on over
// lines indented by 10 spaces; "0x" and "(N octets)" are dropped.
vectors read_vectors(const char* path) {
    vectors cases;
    std::ifstream in(path);
    const std::regex head(R"(^A\.(\d)\.  Test Case)");
    const std::regex field(R"(^   (\w+) *= (.*?) *(\(\d+ octets\))?$)");
    const std::regex more(R"(^ {10}([0-9a-f]+)( \(\d+ octets\))?$)");
    std::smatch m;
    std::string line, name;
    int id = 0;
    while (std::getline(in, line)) {
        if (std::regex_search(line, m, head)) {
            id = std::stoi(m[1]);
        } else if (id > 0 && std::regex_match(line, m, field)) {
            name = m[1];
            const std::string v = m[2];
            cases[id][name] = v.rfind("0x", 0) == 0 ? v.substr(2) : v;
        } else if (id > 0 && std::regex_match(line, m, more)) {
            cases[id][name] += m[1];
        }
    }
    return cases;
}

bytes from_hex(const std::string& hex) {
    bytes b;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
        b.push_back(static_cast<std::uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
    return b;
}

std::string hex(const bytes& b) {
    std::string s;
    char two[3];
    for (std::uint8_t x : b) {
        std::snprintf(two, sizeof two, "%02x", x);
        s += two;
    }
    return s;
}

// Offset-annotated hex dump, 16 bytes per line.
void dump(const bytes& b) {
    for (std::size_t i = 0; i < b.size(); i += 16) {
        std::printf("    %3zu:", i);
        for (std::size_t j = i; j < b.size() && j < i + 16; ++j)
            std::printf(" %02x", b[j]);
        std::printf("\n");
    }
}

const char* yes_no(bool ok) { return ok ? "yes" : "no"; }

// Compressions of every SHA-256 call, in call order.
std::vector<u64> calls;

hash_func counting_sha256() {
    return [](const bytes& data) {
        sha256 ctx;
        u64 n = 0;
        ctx.on_block = [&n](std::uint64_t, const sha256::state&) { ++n; };
        ctx.update(data.data(), data.size());
        const auto d = ctx.finish();
        calls.push_back(n);
        return bytes(d.begin(), d.end());
    };
}

// SHA-256 pads a message of len bytes with 0x80 and an 8-byte length.
u64 blocks_of(u64 len) { return (len + 9 + 63) / 64; }

// The SHA-256 calls of one HMAC from calls[first] on: a key longer than the
// 64-byte block is hashed first, then the inner hash (one key block + msg)
// and the outer hash (one key block + 32-byte inner digest).
u64 hmac_cost(std::size_t first, std::size_t key_len, std::size_t msg_len) {
    u64 total = 0;
    std::printf("  compressions:");
    if (key_len > 64) {
        std::printf(" key hash %llu [ceil((%zu+9)/64) = %llu] +", calls[first], key_len,
                    blocks_of(key_len));
        total += calls[first++];
    }
    std::printf(" inner %llu [1 + ceil((%zu+9)/64) = %llu] + outer %llu [1 + ceil((32+9)/64) = %llu] = %llu\n",
                calls[first], msg_len, 1 + blocks_of(msg_len), calls[first + 1], 1 + blocks_of(32),
                total + calls[first] + calls[first + 1]);
    return total + calls[first] + calls[first + 1];
}

// Byte ranges of T(i-1), info and the counter in the message of T(i).
void legend(std::size_t i, std::size_t t_len, std::size_t info_len) {
    std::printf("  T(%zu) ", i - 1);
    if (t_len == 0)
        std::printf("0 bytes");
    else
        std::printf("0-%zu", t_len - 1);
    std::printf(", info ");
    if (info_len == 0)
        std::printf("0 bytes");
    else
        std::printf("%zu-%zu", t_len, t_len + info_len - 1);
    std::printf(", counter %zu\n", t_len + info_len);
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s rfc5869.txt\n", argv[0]);
        return 1;
    }
    vectors cases = read_vectors(argv[1]);
    const hkdf_hash sha = {counting_sha256(), sha256::block_size, sha256::digest_size};

    auto& a1 = cases[1];
    const bytes ikm = from_hex(a1["IKM"]), salt = from_hex(a1["salt"]), info = from_hex(a1["info"]);
    const std::size_t len = std::stoul(a1["L"]), hash_len = sha.hash_len;
    std::printf("== A.1, Hash = %s, HashLen %zu, L %zu\n", a1["Hash"].c_str(), hash_len, len);

    std::printf("Extract: PRK = HMAC(key = salt, msg = IKM)\n");
    std::printf("  key = salt, %zu bytes\n", salt.size());
    dump(salt);
    std::printf("  msg = IKM, %zu bytes\n", ikm.size());
    dump(ikm);
    calls.clear();
    const bytes prk = hkdf_extract(sha, salt, ikm);
    std::printf("  PRK = %s (%zu bytes)\n", hex(prk).c_str(), prk.size());
    u64 a1_total = hmac_cost(0, salt.size(), ikm.size());

    const std::size_t n = (len + hash_len - 1) / hash_len;
    std::printf("Expand: N = ceil(%zu/%zu) = %zu, key = PRK (%zu bytes)\n", len, hash_len, n, prk.size());
    calls.clear();
    const auto steps = *hkdf_expand_steps(sha, prk, info, len);
    bytes okm;
    for (std::size_t i = 1; i <= steps.size(); ++i) {
        const expand_block& b = steps[i - 1];
        const std::size_t t_len = i == 1 ? 0 : hash_len;
        std::printf("T(%zu) = HMAC(PRK, T(%zu) | info | %02zx), msg %zu bytes\n", i, i - 1, i, b.msg.size());
        legend(i, t_len, info.size());
        dump(b.msg);
        std::printf("  T(%zu) = %s\n", i, hex(b.t).c_str());
        a1_total += hmac_cost(2 * (i - 1), prk.size(), b.msg.size());
        okm.insert(okm.end(), b.t.begin(), b.t.end());
    }
    const std::size_t made = okm.size();
    okm.resize(len);
    const std::size_t from_last = len - (n - 1) * hash_len;
    std::printf("OKM = T(1) | first %zu bytes of T(2), %zu bytes; %zu made, %zu of T(2) dropped\n",
                from_last, okm.size(), made, made - len);
    std::printf("  OKM = %s\n", hex(okm).c_str());
    std::printf("  match RFC: PRK %s, OKM %s\n", yes_no(prk == from_hex(a1["PRK"])),
                yes_no(okm == from_hex(a1["OKM"])));

    auto& a2 = cases[2];
    const bytes ikm2 = from_hex(a2["IKM"]), salt2 = from_hex(a2["salt"]), info2 = from_hex(a2["info"]);
    const std::size_t len2 = std::stoul(a2["L"]), n2 = (len2 + hash_len - 1) / hash_len;
    std::printf("== A.2, Hash = %s, IKM %zu, salt %zu, info %zu bytes, L %zu, N = ceil(%zu/%zu) = %zu\n",
                a2["Hash"].c_str(), ikm2.size(), salt2.size(), info2.size(), len2, len2, hash_len, n2);
    calls.clear();
    const bytes prk2 = hkdf_extract(sha, salt2, ikm2);
    std::printf("Extract: key = salt %zu bytes > block 64, msg = IKM %zu bytes\n", salt2.size(), ikm2.size());
    u64 a2_total = hmac_cost(0, salt2.size(), ikm2.size());
    calls.clear();
    const auto steps2 = *hkdf_expand_steps(sha, prk2, info2, len2);
    bytes okm2;
    for (std::size_t i = 1; i <= steps2.size(); ++i) {
        const expand_block& b = steps2[i - 1];
        const std::size_t t_len = i == 1 ? 0 : hash_len;
        std::printf("T(%zu): msg %zu bytes = T(%zu) %zu + info %zu + counter 1\n", i, b.msg.size(), i - 1,
                    t_len, info2.size());
        a2_total += hmac_cost(2 * (i - 1), prk2.size(), b.msg.size());
        okm2.insert(okm2.end(), b.t.begin(), b.t.end());
    }
    const std::size_t made2 = okm2.size();
    okm2.resize(len2);
    std::printf("OKM: %zu bytes made, %zu kept, %zu of T(%zu) dropped; match RFC: PRK %s, OKM %s\n", made2,
                len2, made2 - len2, n2, yes_no(prk2 == from_hex(a2["PRK"])),
                yes_no(okm2 == from_hex(a2["OKM"])));
    std::printf("== SHA-256 compressions in total: A.1 %llu, A.2 %llu\n", a1_total, a2_total);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://www.rfc-editor.org/rfc/rfc5869.txt
g++ -std=c++17 -O2 -Wall -Wextra trace.cpp -o trace && ./trace rfc5869.txt
# -> == A.1, Hash = SHA-256, HashLen 32, L 42
# -> Extract: PRK = HMAC(key = salt, msg = IKM)
# ->   key = salt, 13 bytes
# ->       0: 00 01 02 03 04 05 06 07 08 09 0a 0b 0c
# ->   msg = IKM, 22 bytes
# ->       0: 0b 0b 0b 0b 0b 0b 0b 0b 0b 0b 0b 0b 0b 0b 0b 0b
# ->      16: 0b 0b 0b 0b 0b 0b
# ->   PRK = 077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5 (32 bytes)
# ->   compressions: inner 2 [1 + ceil((22+9)/64) = 2] + outer 2 [1 + ceil((32+9)/64) = 2] = 4
# -> Expand: N = ceil(42/32) = 2, key = PRK (32 bytes)
# -> T(1) = HMAC(PRK, T(0) | info | 01), msg 11 bytes
# ->   T(0) 0 bytes, info 0-9, counter 10
# ->       0: f0 f1 f2 f3 f4 f5 f6 f7 f8 f9 01
# ->   T(1) = 3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf
# ->   compressions: inner 2 [1 + ceil((11+9)/64) = 2] + outer 2 [1 + ceil((32+9)/64) = 2] = 4
# -> T(2) = HMAC(PRK, T(1) | info | 02), msg 43 bytes
# ->   T(1) 0-31, info 32-41, counter 42
# ->       0: 3c b2 5f 25 fa ac d5 7a 90 43 4f 64 d0 36 2f 2a
# ->      16: 2d 2d 0a 90 cf 1a 5a 4c 5d b0 2d 56 ec c4 c5 bf
# ->      32: f0 f1 f2 f3 f4 f5 f6 f7 f8 f9 02
# ->   T(2) = 34007208d5b887185865b4b0a85a993b89b9b65683d60f0106d28fff039d0b6f
# ->   compressions: inner 2 [1 + ceil((43+9)/64) = 2] + outer 2 [1 + ceil((32+9)/64) = 2] = 4
# -> OKM = T(1) | first 10 bytes of T(2), 42 bytes; 64 made, 22 of T(2) dropped
# ->   OKM = 3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865
# ->   match RFC: PRK yes, OKM yes
# -> == A.2, Hash = SHA-256, IKM 80, salt 80, info 80 bytes, L 82, N = ceil(82/32) = 3
# -> Extract: key = salt 80 bytes > block 64, msg = IKM 80 bytes
# ->   compressions: key hash 2 [ceil((80+9)/64) = 2] + inner 3 [1 + ceil((80+9)/64) = 3] + outer 2 [1 + ceil((32+9)/64) = 2] = 7
# -> T(1): msg 81 bytes = T(0) 0 + info 80 + counter 1
# ->   compressions: inner 3 [1 + ceil((81+9)/64) = 3] + outer 2 [1 + ceil((32+9)/64) = 2] = 5
# -> T(2): msg 113 bytes = T(1) 32 + info 80 + counter 1
# ->   compressions: inner 3 [1 + ceil((113+9)/64) = 3] + outer 2 [1 + ceil((32+9)/64) = 2] = 5
# -> T(3): msg 113 bytes = T(2) 32 + info 80 + counter 1
# ->   compressions: inner 3 [1 + ceil((113+9)/64) = 3] + outer 2 [1 + ceil((32+9)/64) = 2] = 5
# -> OKM: 96 bytes made, 82 kept, 14 of T(3) dropped; match RFC: PRK yes, OKM yes
# -> == SHA-256 compressions in total: A.1 12, A.2 22
```

</details>

- **Khóa HMAC là 13 byte salt, message là 22 byte IKM.** PRK `07770936...` khớp với RFC.
- **Extract của A.1 tốn 4 lần nén.** Lần băm trong nén block $K_0 \oplus \mathrm{ipad}$, rồi 22 byte IKM cùng 9 byte padding trong một block. Lần băm ngoài nén block $K_0 \oplus \mathrm{opad}$, rồi 32 byte inner digest cùng padding. Công thức đếm có ở [hmac.md](../../hash/hmac/hmac.md) mục 8.
- **Extract của A.2 tốn 7 lần nén.** Salt 80 byte dài hơn block 64 byte, nên HMAC băm salt trước, mất 2 lần nén. IKM 80 byte cần thêm một block ở lần băm trong.

### 3.2. Salt mặc định

Không có salt thì salt là chuỗi HashLen byte 0 ([RFC 5869 mục 2.2](https://www.rfc-editor.org/rfc/rfc5869#section-2.2)). Với HMAC, salt HashLen byte 0 cho cùng PRK với salt rỗng, vì salt ngắn hơn block được đệm byte `00` tới đủ block. Với SHA-256, block dài 64 byte, nên không có salt, salt rỗng, salt 32 byte `00` và salt 64 byte `00` đều thành $K_0$ là 64 byte `00`. SP 800-56C Rev. 2 chọn salt mặc định là chuỗi byte 0 dài đúng một block của hàm băm, thay vì HashLen byte ([SP 800-56C Rev. 2 mục 5.1](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-56Cr2.pdf#page=26)). Hai lựa chọn vẫn cho cùng $K_0$, nên cho cùng PRK. Salt 65 byte `00` dài hơn block, bị băm, nên cho $K_0$ khác.

Hình dưới gom các salt theo khóa $K_0$ mà chúng tạo ra. Các PRK trong hình lấy từ Output của chương trình ở cuối mục này:

<p align="center">
  <img src="images/salt_k0.svg" alt="Sơ đồ ba cột: salt, khóa K0 64 byte, và 8 byte đầu của PRK, với HMAC-SHA256 và IKM 22 byte 0b. Nhóm 1: không có salt (thay bằng 32 byte 00), salt rỗng, 32 byte 00 và 64 byte 00 cùng đi vào một K0 là 64 byte 00, ra PRK 19ef24a32c717b16. Nhóm 2: salt 65 byte 00 dài hơn block nên bị băm, K0 là SHA256 của salt nối 32 byte 00, ra PRK 5a29d697f98416e4. Nhóm 3: salt S 80 byte của ca A.2 và salt SHA256(S) 32 byte cùng cho K0 là SHA256(S) nối 32 byte 00, ra PRK 910bca1aa6586452. Nhóm 4: salt S 64 byte 00 01 đến 3f được dùng nguyên làm K0, ra PRK 4aae8adc0ad51887, còn SHA256(S) cho K0 khác và PRK e8fa0c8a68aa4dcb.">
</p>

OpenSSL 3.0.2 đi tới cùng kết quả qua ba bước. Provider HKDF chỉ chép tham số salt khi nó dài hơn 0 byte, nên salt 0 byte bị bỏ qua và salt trong context vẫn là NULL ([hkdf.c dòng 234-242](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L234-L242)). `HKDF_Extract()` gọi `EVP_Q_mac()` với khóa NULL dài 0 byte ([hkdf.c dòng 418-420](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L418-L420)). `EVP_Q_mac()` thay khóa NULL bằng con trỏ tới message, ở đây là IKM, chỉ để có một con trỏ khác NULL, còn độ dài khóa vẫn là 0 ([mac_lib.c dòng 278-284](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/mac_lib.c#L278-L284)). Cuối cùng `HMAC_Init_ex()` đệm khóa rỗng bằng byte 0 tới đủ block ([hmac.c dòng 66-77](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/hmac/hmac.c#L66-L77)).

Chương trình dưới đây kiểm các quy tắc về salt ở mục này và mục 3.3. Phần E1 đổi độ dài salt quanh độ dài block, phần E2 so một salt với bản băm của nó, và phần E3 dùng lại một context của OpenSSL. Mọi PRK được tính bằng `code/hkdf.hpp` và bằng KDF `HKDF` của OpenSSL (`EVP_KDF`), và chương trình in hai bên có khớp nhau không.

<details>
<summary>Code</summary>

```cpp
// HKDF-Extract salt rules, each shown by changing one input: the default
// salt (RFC 5869 section 2.2) and a salt longer than the hash block, which
// HMAC replaces by its hash (RFC 2104 section 2); then an OpenSSL pitfall:
// a zero-length salt on a reused EVP_KDF_CTX. Every value from
// code/hkdf.hpp is also derived with OpenSSL's EVP_KDF "HKDF".
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra extract.cpp -o extract -lcrypto && ./extract
#include "../../hash/sha/sha1/code/sha1.hpp"
#include "../../hash/sha/sha256/code/sha256.hpp"
#include "../../hash/sha/sha384/code/sha384.hpp"
#include "code/hkdf.hpp"

#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/kdf.h>
#include <openssl/params.h>

#include <cstdio>
#include <string>

bytes zeros(std::size_t n) { return bytes(n, 0x00); }

bytes cat(bytes a, const bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

bytes seq(std::uint8_t first, std::size_t n) {
    bytes b(n);
    for (std::size_t i = 0; i < n; ++i)
        b[i] = static_cast<std::uint8_t>(first + i);
    return b;
}

bytes from_hex(const std::string& hex) {
    bytes b;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
        b.push_back(static_cast<std::uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
    return b;
}

// The first n bytes in hex.
std::string hex(const bytes& b, std::size_t n = 8) {
    std::string s;
    char buf[3];
    for (std::size_t i = 0; i < b.size() && i < n; ++i) {
        std::snprintf(buf, sizeof buf, "%02x", b[i]);
        s += buf;
    }
    return s;
}

const char* yes_no(bool ok) { return ok ? "yes" : "no"; }

struct ossl_result {
    int ret;
    bytes out;
};

// OpenSSL's HKDF. A null key, salt or info leaves that parameter out.
ossl_result ossl_hkdf(const char* digest, const char* mode, const bytes* key, const bytes* salt,
                      const bytes* info, std::size_t len) {
    static std::uint8_t none = 0;
    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "HKDF", nullptr);
    EVP_KDF_CTX* ctx = EVP_KDF_CTX_new(kdf);
    std::vector<OSSL_PARAM> params = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_MODE, const_cast<char*>(mode), 0),
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, const_cast<char*>(digest), 0)};
    auto add = [&](const char* name, const bytes* b) {
        if (b)
            params.push_back(OSSL_PARAM_construct_octet_string(
                name, b->empty() ? &none : const_cast<std::uint8_t*>(b->data()), b->size()));
    };
    add(OSSL_KDF_PARAM_KEY, key);
    add(OSSL_KDF_PARAM_SALT, salt);
    add(OSSL_KDF_PARAM_INFO, info);
    params.push_back(OSSL_PARAM_construct_end());
    ERR_clear_error();
    ossl_result r;
    r.out.resize(len);
    r.ret = EVP_KDF_derive(ctx, r.out.data(), len, params.data());
    EVP_KDF_CTX_free(ctx);
    EVP_KDF_free(kdf);
    return r;
}

const hkdf_hash h1 = hkdf_hash_of<sha1>();
const hkdf_hash h256 = hkdf_hash_of<sha256>();
const hkdf_hash h384 = hkdf_hash_of<sha384>();

// RFC 5869 A.1.
const bytes ikm = bytes(22, 0x0b);
const bytes salt = seq(0x00, 13);

bytes sha256_of(const bytes& b) { return h256.h(b); }

// Extract with the note's code and with OpenSSL; null salt = not provided.
// Sets *agree to false when the two differ.
bytes extract_both(const hkdf_hash& hf, const char* digest, const bytes* s, const bytes& in, bool* agree) {
    const bytes prk = hkdf_extract(hf, s ? *s : bytes(), in);
    const ossl_result r = ossl_hkdf(digest, "EXTRACT_ONLY", &in, s, nullptr, hf.hash_len);
    if (r.ret != 1 || r.out != prk)
        *agree = false;
    return prk;
}

void e1_default_salt() {
    std::printf("== E1 default salt, SHA-256, IKM 22 x 0b (A.1)\n");
    struct row {
        const char* name;
        bool given;
        bytes s;
    };
    const row rows[] = {{"not provided", false, {}},   {"0 bytes", true, {}},
                        {"32 x 00", true, zeros(32)},   {"64 x 00", true, zeros(64)},
                        {"65 x 00", true, zeros(65)},   {"31 x 00 + 01", true, cat(zeros(31), {0x01})}};
    bool agree = true;
    bytes none_prk;
    std::printf("  salt          PRK[0..8)         same as no salt  K0 = 64 x 00\n");
    for (const row& r : rows) {
        const bytes prk = extract_both(h256, "SHA256", r.given ? &r.s : nullptr, ikm, &agree);
        if (!r.given)
            none_prk = prk;
        const bytes key = r.given ? r.s : zeros(32);
        std::printf("  %-13s %s  %-16s %s\n", r.name, hex(prk).c_str(), yes_no(prk == none_prk),
                    yes_no(hmac_k0(h256.h, 64, key) == zeros(64)));
    }
    std::printf("  no salt PRK = A.3 PRK 19ef24a3...: %s\n",
                yes_no(none_prk == from_hex("19ef24a32c717b167f33a91d6f648bdf96596776afdb6377ac434c1c293ccb04")));

    const bytes ikm7(22, 0x0c);
    const bytes s20 = zeros(20), s64 = zeros(64), s65 = zeros(65);
    const bytes p1 = extract_both(h1, "SHA1", nullptr, ikm7, &agree);
    std::printf("  SHA-1, IKM 22 x 0c (A.7): no salt = A.7 PRK %s; same as no salt: 20 x 00 %s, "
                "64 x 00 %s, 65 x 00 %s\n",
                yes_no(p1 == from_hex("2adccada18779e7c2077ad2eb19d3f3e731385dd")),
                yes_no(extract_both(h1, "SHA1", &s20, ikm7, &agree) == p1),
                yes_no(extract_both(h1, "SHA1", &s64, ikm7, &agree) == p1),
                yes_no(extract_both(h1, "SHA1", &s65, ikm7, &agree) == p1));
    const bytes s48 = zeros(48), s128 = zeros(128), s129 = zeros(129);
    const bytes p3 = extract_both(h384, "SHA384", nullptr, ikm, &agree);
    std::printf("  SHA-384, IKM 22 x 0b: same as no salt: 48 x 00 %s, 128 x 00 %s, 129 x 00 %s\n",
                yes_no(extract_both(h384, "SHA384", &s48, ikm, &agree) == p3),
                yes_no(extract_both(h384, "SHA384", &s128, ikm, &agree) == p3),
                yes_no(extract_both(h384, "SHA384", &s129, ikm, &agree) == p3));
    std::printf("  all E1 PRKs agree with OpenSSL: %s\n", yes_no(agree));
}

void e2_long_salt() {
    std::printf("== E2 salt S vs salt SHA256(S), SHA-256 block 64 bytes\n");
    std::printf("  |S|  PRK(S)[0..8)      PRK(H(S))[0..8)   equal  K0(S) = K0(H(S))\n");
    bool agree = true;
    for (std::size_t n : {63, 64, 65, 80}) {
        const bytes s = n == 80 ? seq(0x60, 80) : seq(0x00, n);
        const bytes hs = sha256_of(s);
        const bytes a = extract_both(h256, "SHA256", &s, ikm, &agree);
        const bytes b = extract_both(h256, "SHA256", &hs, ikm, &agree);
        std::printf("  %3zu  %s  %s  %-5s  %s\n", n, hex(a).c_str(), hex(b).c_str(), yes_no(a == b),
                    yes_no(hmac_k0(h256.h, 64, s) == hmac_k0(h256.h, 64, hs)));
    }
    std::printf("  all E2 PRKs agree with OpenSSL: %s\n", yes_no(agree));
}

// EXTRACT_ONLY with SHA-256 and the A.1 IKM on an existing context.
bytes derive_on(EVP_KDF_CTX* ctx, const bytes& s) {
    static std::uint8_t none = 0;
    const OSSL_PARAM params[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_MODE, const_cast<char*>("EXTRACT_ONLY"), 0),
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, const_cast<char*>("SHA256"), 0),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, const_cast<std::uint8_t*>(ikm.data()), ikm.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, s.empty() ? &none : const_cast<std::uint8_t*>(s.data()),
                                          s.size()),
        OSSL_PARAM_construct_end()};
    bytes out(32);
    if (EVP_KDF_derive(ctx, out.data(), out.size(), params) != 1)
        out.clear();
    return out;
}

void e3_reused_ctx() {
    std::printf("== E3 reused EVP_KDF_CTX, EXTRACT_ONLY, SHA-256, IKM 22 x 0b\n");
    const bytes salted = hkdf_extract(h256, salt, ikm), unsalted = hkdf_extract(h256, {}, ikm);
    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "HKDF", nullptr);
    EVP_KDF_CTX* ctx = EVP_KDF_CTX_new(kdf);
    const bytes first = derive_on(ctx, salt);
    const bytes second = derive_on(ctx, {});
    std::printf("  same ctx: salt A.1 %s..., then 0-byte salt %s...: = salted PRK %s, = no-salt PRK %s\n",
                hex(first).c_str(), hex(second).c_str(), yes_no(second == salted), yes_no(second == unsalted));
    EVP_KDF_CTX* fresh = EVP_KDF_CTX_new(kdf);
    const bytes from_fresh = derive_on(fresh, {});
    EVP_KDF_CTX_reset(ctx);
    const bytes from_reset = derive_on(ctx, {});
    std::printf("  0-byte salt on a fresh ctx %s...: = no-salt PRK %s; after EVP_KDF_CTX_reset %s...: = no-salt PRK %s\n",
                hex(from_fresh).c_str(), yes_no(from_fresh == unsalted), hex(from_reset).c_str(),
                yes_no(from_reset == unsalted));
    EVP_KDF_CTX_free(fresh);
    EVP_KDF_CTX_free(ctx);
    EVP_KDF_free(kdf);
}

int main() {
    e1_default_salt();
    e2_long_salt();
    e3_reused_ctx();
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra extract.cpp -o extract -lcrypto && ./extract
# -> == E1 default salt, SHA-256, IKM 22 x 0b (A.1)
# ->   salt          PRK[0..8)         same as no salt  K0 = 64 x 00
# ->   not provided  19ef24a32c717b16  yes              yes
# ->   0 bytes       19ef24a32c717b16  yes              yes
# ->   32 x 00       19ef24a32c717b16  yes              yes
# ->   64 x 00       19ef24a32c717b16  yes              yes
# ->   65 x 00       5a29d697f98416e4  no               no
# ->   31 x 00 + 01  1a22dac33e03eb3f  no               no
# ->   no salt PRK = A.3 PRK 19ef24a3...: yes
# ->   SHA-1, IKM 22 x 0c (A.7): no salt = A.7 PRK yes; same as no salt: 20 x 00 yes, 64 x 00 yes, 65 x 00 no
# ->   SHA-384, IKM 22 x 0b: same as no salt: 48 x 00 yes, 128 x 00 yes, 129 x 00 no
# ->   all E1 PRKs agree with OpenSSL: yes
# -> == E2 salt S vs salt SHA256(S), SHA-256 block 64 bytes
# ->   |S|  PRK(S)[0..8)      PRK(H(S))[0..8)   equal  K0(S) = K0(H(S))
# ->    63  78103b739c9a4dba  d20142dde5dc5607  no     no
# ->    64  4aae8adc0ad51887  e8fa0c8a68aa4dcb  no     no
# ->    65  5019158b13cb26b9  5019158b13cb26b9  yes    yes
# ->    80  910bca1aa6586452  910bca1aa6586452  yes    yes
# ->   all E2 PRKs agree with OpenSSL: yes
# -> == E3 reused EVP_KDF_CTX, EXTRACT_ONLY, SHA-256, IKM 22 x 0b
# ->   same ctx: salt A.1 077709362c2e32df..., then 0-byte salt 077709362c2e32df...: = salted PRK yes, = no-salt PRK no
# ->   0-byte salt on a fresh ctx 19ef24a32c717b16...: = no-salt PRK yes; after EVP_KDF_CTX_reset 19ef24a32c717b16...: = no-salt PRK yes
```

</details>

- **Bốn salt đầu của phần E1 cho cùng PRK `19ef24a3...`, cũng là PRK của ca A.3.** A.3 dùng cùng IKM và salt rỗng. Cột cuối cho thấy cả bốn salt cùng thành $K_0$ là 64 byte `00`.
- **Salt 65 byte `00` cho PRK khác.** Nó dài hơn block, nên $K_0$ là SHA-256 của salt nối 32 byte `00`. Salt 31 byte `00` nối byte `01` khác $K_0$ ở đúng một byte, và cho PRK khác hẳn.
- **SHA-1 và SHA-384 theo cùng quy tắc với block của chúng.** Block của SHA-1 dài 64 byte, nên 20 và 64 byte `00` cho cùng PRK với không có salt, còn 65 byte thì không. Block của SHA-384 dài 128 byte, nên ranh giới nằm giữa 128 và 129.
- **Trên một context dùng lại, salt rỗng không xóa salt cũ (E3).** Lần derive thứ hai truyền salt 0 byte nhưng vẫn ra PRK có salt `07770936...`, vì tham số salt 0 byte bị bỏ qua như trên. Context mới hay `EVP_KDF_CTX_reset()` thì cho đúng PRK không salt. Hàm reset giải phóng salt rồi xóa cả context, kể cả mode và digest, nên phải đặt lại mọi tham số ([hkdf.c dòng 113-127](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L113-L127)).

> Với OpenSSL 3.0.2, muốn bỏ salt trên một context đã có salt thì gọi `EVP_KDF_CTX_reset()` hay tạo context mới. Truyền salt rỗng không có tác dụng.

### 3.3. Salt dài hơn block

Salt dài hơn block được băm trước, và $K_0$ là $H(\mathrm{salt})$ nối byte `00` tới đủ block ([hmac.md](../../hash/hmac/hmac.md) mục 3.1). Vì vậy salt $S$ và salt $H(S)$ cho cùng PRK khi $\lvert S \rvert$ lớn hơn block, tức lớn hơn 64 byte với SHA-256 và lớn hơn 128 byte với SHA-384. Salt dài đúng một block được dùng nguyên.

Phần E2 của Output ở mục 3.2 so PRK với salt $S$ và với salt $\mathrm{SHA256}(S)$, với $S$ dài 63, 64, 65 và 80 byte. Hai PRK chỉ bằng nhau khi $S$ dài 65 hay 80 byte. Hình ở mục 3.2 vẽ ca 80 byte và ca 64 byte ở hai nhóm cuối. Salt thường công khai, nên việc $S$ và $H(S)$ tương đương không làm lộ gì. Tương đương này chỉ có nghĩa là salt 100 byte tác động như bản băm 32 byte của chính salt đó.

Một bản cài HMAC sai đúng ở ranh giới này vẫn qua cả bảy ca kiểm thử của RFC 5869. Đó là bản e ở [hmac.md](../../hash/hmac/hmac.md) mục 4.2: nó so độ dài khóa bằng `>=` thay vì `>`, nên băm cả khóa dài đúng một block. Bảy ca có salt dài 13, 80 hay 0 byte hoặc không có salt, còn PRK, khóa HMAC của Expand, dài 32 hay 20 byte. Không khóa HMAC nào dài đúng 64 byte, nên bản e cho đúng mọi OKM. Lab ở mục 5 chạy HKDF trên bản e: nó qua cả bảy ca, và chỉ lệch OpenSSL khi salt dài đúng 64 byte.

### 3.4. Bỏ qua Extract

[RFC 5869 mục 3.3](https://www.rfc-editor.org/rfc/rfc5869#section-3.3) nói khi nào được bỏ Extract và khi nào không. Bảng dưới gom năm quy tắc của mục đó, thêm quy tắc về độ dài PRK ở [RFC 5869 mục 2.3](https://www.rfc-editor.org/rfc/rfc5869#section-2.3). Cột cuối chỉ phần Output kiểm quy tắc đó, trong chương trình ở cuối mục này:

<div align="center">

| Trường hợp | Quy tắc | Lab liên quan |
|:---|:---|:---|
| IKM đã là khóa mạnh, như premaster secret của TLS RSA | Được bỏ Extract, dùng thẳng IKM làm khóa HMAC của Expand | E6 |
| IKM là giá trị Diffie-Hellman | Không nên bỏ (SHOULD NOT), vì $g^{xy}$ không phải chuỗi ngẫu nhiên đều | [ecdh.md](../../key-exchange/ecdh/ecdh.md) mục 7 |
| IKM ngẫu nhiên nhưng dài hơn HashLen | Extract rút IKM về HashLen byte, nhưng không bắt buộc: HMAC nhận khóa dài, và băm khóa dài hơn block | E6 |
| $L$ không quá HashLen | Không khuyến nghị (NOT RECOMMENDED) dùng thẳng PRK làm OKM, vì như vậy bỏ mất `info` | E7 |
| Muốn thêm ngữ cảnh | Không nên đưa `info` vào Extract | Không có lab |
| Bỏ Extract, ứng dụng tự đưa PRK vào | PRK dài ít nhất HashLen byte | E5 |

</div>

OpenSSL tách hai bước thành ba mode của KDF `HKDF` ([kdf.h dòng 62-64](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/kdf.h#L62-L64), [hkdf.c dòng 155-185](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L155-L185)). Bỏ Extract là chọn mode `EXPAND_ONLY`, với tham số `key` là PRK. Trước khi vào mode nào, provider kiểm ba điều theo thứ tự: có digest, có `key`, và độ dài đầu ra $L$ khác 0 ([hkdf.c dòng 158-170](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L158-L170)). Bảng dưới ghi thêm điều mỗi mode kiểm riêng:

<div align="center">

| Mode | Hằng số | Tham số `key` | Đầu ra | Kiểm riêng |
|:---|---:|:---|:---|:---|
| `EXTRACT_AND_EXPAND` (mặc định) | 0 | IKM | OKM, $L$ byte | $L \le 255 \cdot \mathrm{HashLen}$ |
| `EXTRACT_ONLY` | 1 | IKM | PRK | $L$ đúng bằng HashLen |
| `EXPAND_ONLY` | 2 | PRK | OKM, $L$ byte | $L \le 255 \cdot \mathrm{HashLen}$. Không kiểm độ dài PRK |

</div>

Chương trình dưới đây chạy ba mode với đầu vào của ca A.1. Phần E4 bỏ từng tham số một để thấy từng phép kiểm chung, rồi thử độ dài đầu ra của `EXTRACT_ONLY`. Phần E5 tới E7 kiểm các dòng của bảng quy tắc ở đầu mục. Mọi giá trị được tính bằng `code/hkdf.hpp` và bằng OpenSSL. Sau mỗi lời gọi OpenSSL ở phần E4, chương trình in cả hàng đợi lỗi (error queue), hay `(empty)` khi hàng đợi rỗng.

<details>
<summary>Code</summary>

```cpp
// OpenSSL's HKDF modes against RFC 5869: the checks the provider makes
// before any HMAC and the EXTRACT_ONLY output length (E4), EXPAND_ONLY with
// a PRK shorter than HashLen (E5, section 2.3), skipping Extract with a
// long IKM (E6, section 3.3), and using the PRK directly as a key (E7).
// Every value from code/hkdf.hpp is also derived with OpenSSL's EVP_KDF
// "HKDF".
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra modes.cpp -o modes -lcrypto && ./modes
#include "../../hash/sha/sha256/code/sha256.hpp"
#include "code/hkdf.hpp"

#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/kdf.h>
#include <openssl/params.h>

#include <cstdio>
#include <string>

bytes cat(bytes a, const bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

bytes seq(std::uint8_t first, std::size_t n) {
    bytes b(n);
    for (std::size_t i = 0; i < n; ++i)
        b[i] = static_cast<std::uint8_t>(first + i);
    return b;
}

bytes str_bytes(const std::string& s) { return bytes(s.begin(), s.end()); }

// The first n bytes in hex.
std::string hex(const bytes& b, std::size_t n = 8) {
    std::string s;
    char buf[3];
    for (std::size_t i = 0; i < b.size() && i < n; ++i) {
        std::snprintf(buf, sizeof buf, "%02x", b[i]);
        s += buf;
    }
    return s;
}

const char* yes_no(bool ok) { return ok ? "yes" : "no"; }

// Print and empty OpenSSL's error queue.
void print_errors() {
    const char *file, *func, *data;
    int line, flags;
    bool any = false;
    while (unsigned long e = ERR_get_error_all(&file, &line, &func, &data, &flags)) {
        std::printf("      queue: %s: %s (%s:%d)\n", ERR_lib_error_string(e), ERR_reason_error_string(e),
                    file, line);
        any = true;
    }
    if (!any)
        std::printf("      queue: (empty)\n");
}

struct ossl_result {
    int ret;
    bytes out;
};

// OpenSSL's HKDF. A null digest, key, salt or info leaves that parameter out.
ossl_result ossl_hkdf(const char* digest, const char* mode, const bytes* key, const bytes* salt,
                      const bytes* info, std::size_t len) {
    static std::uint8_t none = 0;
    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "HKDF", nullptr);
    EVP_KDF_CTX* ctx = EVP_KDF_CTX_new(kdf);
    std::vector<OSSL_PARAM> params = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_MODE, const_cast<char*>(mode), 0)};
    if (digest)
        params.push_back(OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, const_cast<char*>(digest), 0));
    auto add = [&](const char* name, const bytes* b) {
        if (b)
            params.push_back(OSSL_PARAM_construct_octet_string(
                name, b->empty() ? &none : const_cast<std::uint8_t*>(b->data()), b->size()));
    };
    add(OSSL_KDF_PARAM_KEY, key);
    add(OSSL_KDF_PARAM_SALT, salt);
    add(OSSL_KDF_PARAM_INFO, info);
    params.push_back(OSSL_PARAM_construct_end());
    ERR_clear_error();
    ossl_result r;
    r.out.resize(len);
    r.ret = EVP_KDF_derive(ctx, r.out.data(), len, params.data());
    EVP_KDF_CTX_free(ctx);
    EVP_KDF_free(kdf);
    return r;
}

const hkdf_hash h256 = hkdf_hash_of<sha256>();

// RFC 5869 A.1.
const bytes ikm = bytes(22, 0x0b);
const bytes salt = seq(0x00, 13);
const bytes info = seq(0xf0, 10);

bytes sha256_of(const bytes& b) { return h256.h(b); }

void e4_checks() {
    std::printf("== E4 checks before any HMAC, SHA-256, A.1 inputs, EXTRACT_AND_EXPAND, L 42, one change per row\n");
    struct row {
        const char* name;
        const char* digest;
        const bytes* key;
        std::size_t len;
    };
    const row rows[] = {{"all parameters", "SHA256", &ikm, 42},
                        {"no digest", nullptr, &ikm, 42},
                        {"no key", "SHA256", nullptr, 42},
                        {"L 0", "SHA256", &ikm, 0}};
    for (const row& r : rows) {
        const auto mine = hkdf(h256, salt, ikm, info, r.len);
        const ossl_result o = ossl_hkdf(r.digest, "EXTRACT_AND_EXPAND", r.key, &salt, &info, r.len);
        std::printf("  %-14s: derive returns %d", r.name, o.ret);
        if (o.ret == 1)
            std::printf(", OKM %s..., = this code: %s", hex(o.out).c_str(), yes_no(mine && *mine == o.out));
        if (r.len == 0 && mine)
            std::printf("; this code's hkdf(): ok, %zu bytes", mine->size());
        if (r.len == 0 && !mine)
            std::printf("; this code's hkdf(): rejected");
        std::printf("\n");
        print_errors();
    }

    std::printf("  EXTRACT_ONLY, output length vs HashLen 32:\n");
    const bytes prk = hkdf_extract(h256, salt, ikm);
    for (std::size_t len : {31, 32, 33}) {
        const ossl_result r = ossl_hkdf("SHA256", "EXTRACT_ONLY", &ikm, &salt, nullptr, len);
        std::printf("  keylen %zu: derive returns %d", len, r.ret);
        if (r.ret == 1)
            std::printf(", PRK %s..., same as this code: %s", hex(r.out).c_str(), yes_no(r.out == prk));
        std::printf("\n");
        print_errors();
    }
}

// Expand of section 2.3 without the "PRK at least HashLen" check.
bytes expand_unchecked(const hkdf_hash& hf, const bytes& prk, const bytes& in, std::size_t len) {
    bytes okm, t;
    for (std::uint8_t i = 1; okm.size() < len; ++i) {
        t = hmac(hf.h, hf.block_size, prk, cat(cat(t, in), {i}));
        okm = cat(okm, t);
    }
    okm.resize(len);
    return okm;
}

void e5_short_prk() {
    std::printf("== E5 EXPAND_ONLY with a short PRK, SHA-256, info A.1, L 42\n");
    const bytes full = hkdf_extract(h256, salt, ikm);
    struct row {
        const char* name;
        bytes prk;
    };
    const row rows[] = {{"0 bytes", {}}, {"31 bytes", bytes(full.begin(), full.begin() + 31)}, {"32 bytes", full}};
    for (const row& r : rows) {
        const auto mine = hkdf_expand(h256, r.prk, info, 42);
        const ossl_result o = ossl_hkdf("SHA256", "EXPAND_ONLY", &r.prk, nullptr, &info, 42);
        std::printf("  PRK %-8s: this code %s; OpenSSL returns %d", r.name, mine ? "ok" : "rejected", o.ret);
        if (o.ret == 1)
            std::printf(", OKM %s...", hex(o.out).c_str());
        if (o.ret == 1)
            std::printf(", = 2.3 without the check: %s", yes_no(expand_unchecked(h256, r.prk, info, 42) == o.out));
        if (mine && o.ret == 1)
            std::printf(", = this code: %s", yes_no(*mine == o.out));
        std::printf("\n");
        if (o.ret != 1)
            print_errors();
    }
}

void e6_skip_extract() {
    std::printf("== E6 IKM used directly as PRK vs PRK = SHA256(IKM), SHA-256, info A.1, L 42\n");
    for (std::size_t n : {66, 64}) {
        const bytes raw = seq(0x00, n);
        const bytes hashed = sha256_of(raw);
        const ossl_result a = ossl_hkdf("SHA256", "EXPAND_ONLY", &raw, nullptr, &info, 42);
        const ossl_result b = ossl_hkdf("SHA256", "EXPAND_ONLY", &hashed, nullptr, &info, 42);
        const bool agree = a.ret == 1 && b.ret == 1 && *hkdf_expand(h256, raw, info, 42) == a.out &&
                           *hkdf_expand(h256, hashed, info, 42) == b.out;
        std::printf("  IKM %zu bytes: Expand(IKM) %s..., Expand(SHA256(IKM)) %s..., equal: %s, OpenSSL agrees: %s\n",
                    n, hex(a.out).c_str(), hex(b.out).c_str(), yes_no(a.out == b.out), yes_no(agree));
    }
}

void e7_prk_as_key() {
    std::printf("== E7 PRK as the key vs Expand(PRK, info, 32), SHA-256, A.1 salt and IKM\n");
    const bytes prk = hkdf_extract(h256, salt, ikm);
    const bytes enc = str_bytes("enc"), mac = str_bytes("mac");
    const bytes k_enc = *hkdf_expand(h256, prk, enc, 32), k_mac = *hkdf_expand(h256, prk, mac, 32);
    const ossl_result o_enc = ossl_hkdf("SHA256", "EXPAND_ONLY", &prk, nullptr, &enc, 32);
    const ossl_result o_mac = ossl_hkdf("SHA256", "EXPAND_ONLY", &prk, nullptr, &mac, 32);
    const bytes raw_enc = prk, raw_mac = prk;
    std::printf("  key = PRK:    \"enc\" %s...  \"mac\" %s...  same key: %s\n", hex(raw_enc).c_str(),
                hex(raw_mac).c_str(), yes_no(raw_enc == raw_mac));
    std::printf("  key = Expand: \"enc\" %s...  \"mac\" %s...  same key: %s\n", hex(k_enc).c_str(),
                hex(k_mac).c_str(), yes_no(k_enc == k_mac));
    std::printf("  OpenSSL agrees: %s\n", yes_no(o_enc.out == k_enc && o_mac.out == k_mac));
}

int main() {
    e4_checks();
    e5_short_prk();
    e6_skip_extract();
    e7_prk_as_key();
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra modes.cpp -o modes -lcrypto && ./modes
# -> == E4 checks before any HMAC, SHA-256, A.1 inputs, EXTRACT_AND_EXPAND, L 42, one change per row
# ->   all parameters: derive returns 1, OKM 3cb25f25faacd57a..., = this code: yes
# ->       queue: (empty)
# ->   no digest     : derive returns 0
# ->       queue: Provider routines: missing message digest (../providers/implementations/kdfs/hkdf.c:160)
# ->   no key        : derive returns 0
# ->       queue: Provider routines: missing key (../providers/implementations/kdfs/hkdf.c:164)
# ->   L 0           : derive returns 0; this code's hkdf(): ok, 0 bytes
# ->       queue: Provider routines: invalid key length (../providers/implementations/kdfs/hkdf.c:168)
# ->   EXTRACT_ONLY, output length vs HashLen 32:
# ->   keylen 31: derive returns 0
# ->       queue: Provider routines: wrong output buffer size (../providers/implementations/kdfs/hkdf.c:414)
# ->   keylen 32: derive returns 1, PRK 077709362c2e32df..., same as this code: yes
# ->       queue: (empty)
# ->   keylen 33: derive returns 0
# ->       queue: Provider routines: wrong output buffer size (../providers/implementations/kdfs/hkdf.c:414)
# -> == E5 EXPAND_ONLY with a short PRK, SHA-256, info A.1, L 42
# ->   PRK 0 bytes : this code rejected; OpenSSL returns 1, OKM 07aac46a4c17071c..., = 2.3 without the check: yes
# ->   PRK 31 bytes: this code rejected; OpenSSL returns 1, OKM ace95a5840d048d2..., = 2.3 without the check: yes
# ->   PRK 32 bytes: this code ok; OpenSSL returns 1, OKM 3cb25f25faacd57a..., = 2.3 without the check: yes, = this code: yes
# -> == E6 IKM used directly as PRK vs PRK = SHA256(IKM), SHA-256, info A.1, L 42
# ->   IKM 66 bytes: Expand(IKM) 5c225b25403875b1..., Expand(SHA256(IKM)) 5c225b25403875b1..., equal: yes, OpenSSL agrees: yes
# ->   IKM 64 bytes: Expand(IKM) 8423ee1e206da245..., Expand(SHA256(IKM)) 94d99a9267f0394b..., equal: no, OpenSSL agrees: yes
# -> == E7 PRK as the key vs Expand(PRK, info, 32), SHA-256, A.1 salt and IKM
# ->   key = PRK:    "enc" 077709362c2e32df...  "mac" 077709362c2e32df...  same key: yes
# ->   key = Expand: "enc" 82db9b38f2dcbf79...  "mac" 4e3cb41f6fb908cd...  same key: no
# ->   OpenSSL agrees: yes
```

</details>

- **Mỗi phép kiểm chung cho một lỗi riêng (E4).** Thiếu digest cho `missing message digest`, thiếu `key` cho `missing key`, và $L = 0$ cho `invalid key length`. Ba lỗi đến từ dòng 160, 164 và 168 của hkdf.c. Đủ tham số thì OKM `3cb25f25...` đúng là OKM của ca A.1. Trong tên lỗi `invalid key length`, chữ "key" chỉ đầu ra của KDF, vì `EVP_KDF_derive()` gọi vùng đầu ra là `key`.
- **$L = 0$ là chỗ OpenSSL và RFC khác nhau.** RFC 5869 mục 2.3 chỉ đặt cận trên cho $L$. `code/hkdf.hpp` theo RFC, tính $N = 0$ và trả về OKM rỗng, còn OpenSSL từ chối.
- **`EXTRACT_ONLY` đòi độ dài đầu ra đúng bằng HashLen (E4).** Xin 31 hay 33 byte thì nhận lỗi `wrong output buffer size`, từ phép so `prk_len != sz` trong `HKDF_Extract()` ([hkdf.c dòng 404-422](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L404-L422)). Xin 32 byte thì nhận đúng PRK của A.1.
- **`EXPAND_ONLY` nhận PRK ngắn hơn HashLen (E5).** RFC 5869 mục 2.3 đòi PRK dài ít nhất HashLen byte, và `code/hkdf.hpp` từ chối PRK 0 byte và 31 byte ([hkdf.hpp dòng 58](code/hkdf.hpp#L58)). OpenSSL không kiểm độ dài PRK: mode này gọi thẳng `HKDF_Expand()` với khóa đó ([hkdf.c dòng 182-184](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L182-L184)). Vì vậy OpenSSL trả về 1, và OKM khớp với Expand của RFC 5869 mục 2.3 chạy không có phép kiểm (cột `= 2.3 without the check`).
- **IKM dài hơn block cho cùng OKM với bản băm của nó (E6).** Dùng thẳng một IKM 66 byte làm PRK cho cùng OKM với PRK là SHA-256 của IKM đó. Lý do là HMAC băm mọi khóa dài hơn block. IKM 64 byte được dùng nguyên, nên hai OKM khác nhau. Phép băm khóa này chỉ rút ngắn khóa, không thay được Extract. Với bí mật Diffie-Hellman, như bí mật P-521 dài 66 byte, RFC 5869 mục 3.3 dặn không bỏ Extract (dòng thứ hai của bảng quy tắc).
- **Dùng PRK làm khóa thì `info` mất tác dụng (E7).** Hai ngữ cảnh `enc` và `mac` nhận cùng khóa `07770936...`. Qua Expand, chúng nhận `82db9b38...` và `4e3cb41f...`.

Trang man [EVP_KDF-HKDF(7) bản 3.0](https://docs.openssl.org/3.0/man7/EVP_KDF-HKDF/), ở phần mô tả mode `EXTRACT_AND_EXPAND`, ghi rằng mode này cần đặt digest, key, salt và info trước khi derive. Source chỉ đòi tham số digest và key ([hkdf.c dòng 155-185](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L155-L185)), và ca A.7 ở mục 5 chạy đúng khi không truyền salt.

## 4. HKDF-Expand

### 4.1. Chuỗi khối T(i)

Expand nối các khối $T(i)$, mỗi khối là một lần gọi HMAC với PRK làm khóa ([RFC 5869 mục 2.3](https://www.rfc-editor.org/rfc/rfc5869#section-2.3)):

$$
\begin{aligned}
N &= \lceil L / \mathrm{HashLen} \rceil \\
T(0) &= \text{empty string} \\
T(i) &= \mathrm{HMAC}_{H}(\mathrm{PRK},\ T(i-1) \,\|\, \mathrm{info} \,\|\, i), \quad i = 1, \ldots, N \\
\mathrm{OKM} &= \text{first } L \text{ bytes of } T(1) \,\|\, T(2) \,\|\, \cdots \,\|\, T(N)
\end{aligned}
$$

$i$ là một byte, từ `01` tới `ff`. Message của mỗi lần gọi HMAC gồm ba trường, nối liền không có trường độ dài:

<div align="center">

| Trường | Offset (byte) | Độ dài (byte) | Giá trị ở A.1, khối $T(2)$ |
|:---|---:|---:|:---|
| $T(i-1)$ | 0 | 0 khi $i = 1$, HashLen khi $i > 1$ | `3c b2 5f 25 ...`, tức $T(1)$ |
| `info` | 0 khi $i = 1$, HashLen khi $i > 1$ | $\lvert \mathrm{info} \rvert$ | `f0 f1 ... f9` |
| Byte đếm $i$ | Byte cuối | 1 | `02` |

</div>

Ranh giới giữa $T(i-1)$ và `info` cố định chỉ vì $T(i-1)$ luôn dài HashLen byte. Vòng lặp trong [code/hkdf.hpp](code/hkdf.hpp#L62-L70) dựng đúng message đó:

```cpp
for (std::size_t i = 1; i <= n; ++i) {
    expand_block b;
    b.msg = prev;
    b.msg.insert(b.msg.end(), info.begin(), info.end());
    b.msg.push_back(static_cast<std::uint8_t>(i));
    b.t = hmac(hf.h, hf.block_size, prk, b.msg);
    prev = b.t;
    blocks.push_back(b);
}
```

Phần Expand của Output ở mục 3.1 in đúng các message này:

- **Message của $T(1)$ dài 11 byte**: 0 byte của $T(0)$, 10 byte `info` ở offset 0-9, byte đếm `01` ở offset 10. **Message của $T(2)$ dài 43 byte**: $T(1)$ ở offset 0-31, `info` ở 32-41, byte đếm `02` ở 42.
- **Mỗi khối của A.1 tốn 4 lần nén.** 43 byte cùng 9 byte padding vẫn vừa một block, nên lần băm trong chỉ có block khóa và một block message. Lần băm ngoài luôn tốn 2 lần nén.
- **A.2 cần 3 khối.** $\lceil 82/32 \rceil = 3$. Message dài $0 + 80 + 1 = 81$ byte rồi $32 + 80 + 1 = 113$ byte, mỗi khối tốn 5 lần nén. 96 byte được sinh, 14 byte cuối của $T(3)$ bị bỏ.
- **A.1 tốn tổng 12 lần nén, A.2 tốn 22.** Bản cài của note nén lại hai block khóa của PRK ở mỗi khối. OpenSSL nén chúng một lần cho cả Expand (mục 8).

Cấu trúc này có trước RFC 5869. Hàm prf+ của IKEv2 tính $T_1 = \mathrm{prf}(K, S \,\|\, \texttt{0x01})$, $T_2 = \mathrm{prf}(K, T_1 \,\|\, S \,\|\, \texttt{0x02})$, và cứ thế tiếp ([RFC 7296 mục 2.13](https://www.rfc-editor.org/rfc/rfc7296#section-2.13)). Khi prf là HMAC, đó đúng là HKDF-Expand với $S$ ở vị trí `info`. [RFC 5869 mục 1](https://www.rfc-editor.org/rfc/rfc5869#section-1) ghi IKEv2 là một trong các giao thức đã dùng HKDF trước khi nó được viết thành RFC riêng.

### 4.2. Giới hạn độ dài đầu ra

$L$ không được quá $255 \cdot \mathrm{HashLen}$, vì byte đếm chỉ dài một byte ([RFC 5869 mục 2.3](https://www.rfc-editor.org/rfc/rfc5869#section-2.3)). Giới hạn là 5100 byte với SHA-1, 8160 byte với SHA-256 và 12240 byte với SHA-384. prf+ của IKEv2 có cùng giới hạn: hằng số nối sau mỗi lần gọi prf là một octet, và prf+ không được định nghĩa quá 255 lần độ dài đầu ra của prf ([RFC 7296 mục 2.13](https://www.rfc-editor.org/rfc/rfc7296#section-2.13)).

Chương trình dưới đây kiểm các quy tắc của Expand ở mục này và hai mục sau, với PRK và `info` của A.1. Phần X1 thử giới hạn độ dài với ba hàm băm. Phần X2 kiểm tính chất tiền tố, phần X3 đổi một bit của `info`, và phần X4 thử độ dài `info` mà OpenSSL nhận. Như ở mục 3.2, mọi giá trị được tính bằng `code/hkdf.hpp` và bằng OpenSSL.

<details>
<summary>Code</summary>

```cpp
// HKDF-Expand rules (RFC 5869 section 2.3): the output length limit
// L <= 255*HashLen, the prefix property (a shorter OKM is the start of a
// longer one unless L is part of info, as in TLS 1.3 HKDF-Expand-Label),
// and how one flipped info bit changes the whole OKM; then (X4) how many
// info bytes OpenSSL accepts in one derive call, given as one or two INFO
// parameters. Every value from code/hkdf.hpp is also derived with
// OpenSSL's EVP_KDF "HKDF".
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra expand.cpp -o expand -lcrypto && ./expand
#include "../../hash/sha/sha1/code/sha1.hpp"
#include "../../hash/sha/sha256/code/sha256.hpp"
#include "../../hash/sha/sha384/code/sha384.hpp"
#include "code/hkdf.hpp"

#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/kdf.h>
#include <openssl/params.h>

#include <algorithm>
#include <cstdio>
#include <random>
#include <string>

bytes seq(std::uint8_t first, std::size_t n) {
    bytes b(n);
    for (std::size_t i = 0; i < n; ++i)
        b[i] = static_cast<std::uint8_t>(first + i);
    return b;
}

bytes str_bytes(const std::string& s) { return bytes(s.begin(), s.end()); }

// The first n bytes in hex.
std::string hex(const bytes& b, std::size_t n = 8) {
    std::string s;
    char buf[3];
    for (std::size_t i = 0; i < b.size() && i < n; ++i) {
        std::snprintf(buf, sizeof buf, "%02x", b[i]);
        s += buf;
    }
    return s;
}

const char* yes_no(bool ok) { return ok ? "yes" : "no"; }

bool is_prefix(const bytes& a, const bytes& b) {
    return a.size() <= b.size() && std::equal(a.begin(), a.end(), b.begin());
}

// Print and empty OpenSSL's error queue.
void print_errors() {
    const char *file, *func, *data;
    int line, flags;
    bool any = false;
    while (unsigned long e = ERR_get_error_all(&file, &line, &func, &data, &flags)) {
        std::printf("      queue: %s: %s (%s:%d)\n", ERR_lib_error_string(e), ERR_reason_error_string(e),
                    file, line);
        any = true;
    }
    if (!any)
        std::printf("      queue: (empty)\n");
}

struct ossl_result {
    int ret;
    bytes out;
};

// OpenSSL's KDF `name` with the given parameters plus the output length.
ossl_result ossl_derive(const char* name, std::vector<OSSL_PARAM> params, std::size_t len) {
    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, name, nullptr);
    EVP_KDF_CTX* ctx = EVP_KDF_CTX_new(kdf);
    params.push_back(OSSL_PARAM_construct_end());
    ERR_clear_error();
    ossl_result r;
    r.out.resize(len);
    r.ret = EVP_KDF_derive(ctx, r.out.data(), len, params.data());
    EVP_KDF_CTX_free(ctx);
    EVP_KDF_free(kdf);
    return r;
}

OSSL_PARAM str_param(const char* name, const char* s) {
    return OSSL_PARAM_construct_utf8_string(name, const_cast<char*>(s), 0);
}

OSSL_PARAM oct_param(const char* name, const bytes& b) {
    return OSSL_PARAM_construct_octet_string(name, const_cast<std::uint8_t*>(b.data()), b.size());
}

ossl_result ossl_hkdf(const char* digest, const char* mode, const bytes& key, const bytes& salt,
                      const bytes& info, std::size_t len) {
    std::vector<OSSL_PARAM> p = {str_param(OSSL_KDF_PARAM_MODE, mode), str_param(OSSL_KDF_PARAM_DIGEST, digest),
                                 oct_param(OSSL_KDF_PARAM_KEY, key), oct_param(OSSL_KDF_PARAM_INFO, info)};
    if (!salt.empty())
        p.push_back(oct_param(OSSL_KDF_PARAM_SALT, salt));
    return ossl_derive("HKDF", p, len);
}

// RFC 5869 A.1.
const bytes ikm = bytes(22, 0x0b);
const bytes salt = seq(0x00, 13);
const bytes info = seq(0xf0, 10);

const hkdf_hash h256 = hkdf_hash_of<sha256>();

void x1_limit(const char* name, const char* digest, const hkdf_hash& hf) {
    const bytes prk = hkdf_extract(hf, salt, ikm);
    const std::size_t max = 255 * hf.hash_len;
    std::printf("  %s, HashLen %zu, max L = 255*%zu = %zu\n", name, hf.hash_len, hf.hash_len, max);
    for (std::size_t len : {max, max + 1}) {
        const auto steps = hkdf_expand_steps(hf, prk, info, len);
        const auto mine = hkdf_expand(hf, prk, info, len);
        const ossl_result o = ossl_hkdf(digest, "EXTRACT_AND_EXPAND", ikm, salt, info, len);
        const std::size_t n = (len + hf.hash_len - 1) / hf.hash_len;
        std::printf("    L %zu: N %zu; this code: %s (%zu HMAC calls); OpenSSL returns %d", len, n,
                    mine ? "ok" : "rejected", steps ? steps->size() : 0, o.ret);
        if (mine && o.ret == 1)
            std::printf(", same bytes: %s", yes_no(*mine == o.out));
        std::printf("\n");
        if (steps)
            std::printf("      last counter byte %02x, T has %zu bytes before truncation to %zu\n",
                        steps->back().msg.back(), steps->size() * hf.hash_len, len);
        if (o.ret != 1)
            print_errors();
    }
}

// TLS 1.3 HkdfLabel (RFC 8446 section 7.1): uint16 length, then
// opaque label<7..255> = "tls13 " + label, then opaque context<0..255>.
bytes hkdf_label(std::size_t len, const std::string& label, const bytes& context) {
    const std::string full = "tls13 " + label;
    bytes b = {static_cast<std::uint8_t>(len >> 8), static_cast<std::uint8_t>(len)};
    b.push_back(static_cast<std::uint8_t>(full.size()));
    b.insert(b.end(), full.begin(), full.end());
    b.push_back(static_cast<std::uint8_t>(context.size()));
    b.insert(b.end(), context.begin(), context.end());
    return b;
}

void x2_prefix() {
    std::printf("== X2 prefix property, SHA-256, PRK and info of A.1\n");
    const bytes prk = hkdf_extract(h256, salt, ikm);
    const bytes full = *hkdf_expand(h256, prk, info, 8160);
    std::size_t checked = 0, failures = 0;
    for (std::size_t len = 1; len <= 8160; ++len) {
        ++checked;
        if (!is_prefix(*hkdf_expand(h256, prk, info, len), full))
            ++failures;
    }
    std::printf("  this code: OKM(L) prefix of OKM(8160) for L = 1..8160: %zu checked, %zu failures\n",
                checked, failures);
    std::printf("  OpenSSL EXPAND_ONLY, OKM(L) prefix of OKM(8160):");
    for (std::size_t len : {16, 32, 42, 100}) {
        const ossl_result o = ossl_hkdf("SHA256", "EXPAND_ONLY", prk, {}, info, len);
        std::printf(" L %zu %s", len, yes_no(o.ret == 1 && is_prefix(o.out, full)));
    }
    std::printf("\n");

    std::printf("  TLS 1.3 HKDF-Expand-Label(PRK, \"key\", \"\", L), L inside info:\n");
    const bytes info16 = hkdf_label(16, "key", {}), info32 = hkdf_label(32, "key", {});
    const bytes k16 = *hkdf_expand(h256, prk, info16, 16), k32 = *hkdf_expand(h256, prk, info32, 32);
    std::printf("    info L 16 = %s\n", hex(info16, 64).c_str());
    std::printf("    info L 32 = %s\n", hex(info32, 64).c_str());
    std::printf("    key16 %s...  key32 %s...  key16 prefix of key32: %s\n", hex(k16).c_str(),
                hex(k32).c_str(), yes_no(is_prefix(k16, k32)));
    bool agree = true;
    for (std::size_t len : {16, 32}) {
        const bytes& in = len == 16 ? info16 : info32;
        const bytes& mine = len == 16 ? k16 : k32;
        const bytes label = str_bytes("key"), prefix = str_bytes("tls13 ");
        const ossl_result a = ossl_hkdf("SHA256", "EXPAND_ONLY", prk, {}, in, len);
        const ossl_result b = ossl_derive("TLS13-KDF",
                                          {str_param(OSSL_KDF_PARAM_MODE, "EXPAND_ONLY"),
                                           str_param(OSSL_KDF_PARAM_DIGEST, "SHA256"),
                                           oct_param(OSSL_KDF_PARAM_KEY, prk), oct_param(OSSL_KDF_PARAM_PREFIX, prefix),
                                           oct_param(OSSL_KDF_PARAM_LABEL, label)},
                                          len);
        agree = agree && a.ret == 1 && b.ret == 1 && a.out == mine && b.out == mine;
    }
    std::printf("    OpenSSL HKDF and TLS13-KDF give the same keys: %s\n", yes_no(agree));
}

std::size_t equal_positions(const bytes& a, const bytes& b) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        n += a[i] == b[i];
    return n;
}

void x3_info_bits() {
    std::printf("== X3 one flipped info bit, SHA-256, PRK of A.1, L 32\n");
    const bytes prk = hkdf_extract(h256, salt, ikm);
    const bytes base = str_bytes("tls13 key");
    bytes flipped = base;
    flipped[0] ^= 0x01;
    const bytes a = *hkdf_expand(h256, prk, base, 32), b = *hkdf_expand(h256, prk, flipped, 32);
    const bool agree = ossl_hkdf("SHA256", "EXPAND_ONLY", prk, {}, base, 32).out == a &&
                       ossl_hkdf("SHA256", "EXPAND_ONLY", prk, {}, flipped, 32).out == b;
    std::printf("  \"%s\" %s...  \"%s\" %s...  equal positions %zu of 32, OpenSSL agrees: %s\n",
                std::string(base.begin(), base.end()).c_str(), hex(a).c_str(),
                std::string(flipped.begin(), flipped.end()).c_str(), hex(b).c_str(), equal_positions(a, b),
                yes_no(agree));

    const std::size_t trials = 10000;
    std::mt19937 rng(5869);
    bytes long_info(trials / 8);
    for (auto& x : long_info)
        x = static_cast<std::uint8_t>(rng());
    const bytes ref = *hkdf_expand(h256, prk, long_info, 32);
    std::size_t total = 0, none_equal = 0, disagree = 0;
    for (std::size_t bit = 0; bit < trials; ++bit) {
        bytes in = long_info;
        in[bit / 8] ^= static_cast<std::uint8_t>(1u << (bit % 8));
        const bytes okm = *hkdf_expand(h256, prk, in, 32);
        if (ossl_hkdf("SHA256", "EXPAND_ONLY", prk, {}, in, 32).out != okm)
            ++disagree;
        const std::size_t eq = equal_positions(ref, okm);
        total += eq;
        none_equal += eq == 0;
    }
    double p_none = 1.0;
    for (int i = 0; i < 32; ++i)
        p_none *= 255.0 / 256.0;
    std::printf("  info %zu bytes (mt19937 seed 5869), each of its %zu bits flipped once:\n", long_info.size(),
                trials);
    std::printf("    mean equal positions %.4f (expected 32/256 = %.4f)\n", double(total) / trials, 32.0 / 256);
    std::printf("    OKMs with no equal position %zu (expected %zu*(255/256)^32 = %.0f)\n", none_equal, trials,
                trials * p_none);
    std::printf("    OpenSSL disagrees on %zu of %zu\n", disagree, trials);
}

void x4_info_buffer() {
    std::printf("== X4 OpenSSL info buffer, EXPAND_ONLY, SHA-256, PRK of A.1, L 32, "
                "first INFO bytes 0x61, second 0x62\n");
    const bytes prk = hkdf_extract(h256, salt, ikm);
    struct row {
        std::size_t first;
        std::size_t second;
    };
    const row rows[] = {{1024, 0}, {2048, 0}, {2049, 0}, {1024, 1024}, {1024, 1025}};
    for (const row& r : rows) {
        const bytes a(r.first, 0x61), b(r.second, 0x62);
        std::vector<OSSL_PARAM> p = {str_param(OSSL_KDF_PARAM_MODE, "EXPAND_ONLY"),
                                     str_param(OSSL_KDF_PARAM_DIGEST, "SHA256"), oct_param(OSSL_KDF_PARAM_KEY, prk),
                                     oct_param(OSSL_KDF_PARAM_INFO, a)};
        if (r.second > 0) {
            p.push_back(oct_param(OSSL_KDF_PARAM_INFO, b));
            std::printf("  two INFO, %zu + %zu bytes", r.first, r.second);
        } else {
            std::printf("  one INFO, %zu bytes", r.first);
        }
        const ossl_result o = ossl_derive("HKDF", p, 32);
        std::printf(": derive returns %d", o.ret);
        if (o.ret == 1) {
            bytes both = a;
            both.insert(both.end(), b.begin(), b.end());
            std::printf(", = this code's Expand on the %zu info bytes: %s", both.size(),
                        yes_no(*hkdf_expand(h256, prk, both, 32) == o.out));
        }
        std::printf("\n");
        if (o.ret != 1)
            print_errors();
    }
}

int main() {
    std::printf("== X1 output length limit, A.1 inputs\n");
    x1_limit("SHA-1", "SHA1", hkdf_hash_of<sha1>());
    x1_limit("SHA-256", "SHA256", h256);
    x1_limit("SHA-384", "SHA384", hkdf_hash_of<sha384>());
    x2_prefix();
    x3_info_bits();
    x4_info_buffer();
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra expand.cpp -o expand -lcrypto && ./expand
# -> == X1 output length limit, A.1 inputs
# ->   SHA-1, HashLen 20, max L = 255*20 = 5100
# ->     L 5100: N 255; this code: ok (255 HMAC calls); OpenSSL returns 1, same bytes: yes
# ->       last counter byte ff, T has 5100 bytes before truncation to 5100
# ->     L 5101: N 256; this code: rejected (0 HMAC calls); OpenSSL returns 0
# ->       queue: (empty)
# ->   SHA-256, HashLen 32, max L = 255*32 = 8160
# ->     L 8160: N 255; this code: ok (255 HMAC calls); OpenSSL returns 1, same bytes: yes
# ->       last counter byte ff, T has 8160 bytes before truncation to 8160
# ->     L 8161: N 256; this code: rejected (0 HMAC calls); OpenSSL returns 0
# ->       queue: (empty)
# ->   SHA-384, HashLen 48, max L = 255*48 = 12240
# ->     L 12240: N 255; this code: ok (255 HMAC calls); OpenSSL returns 1, same bytes: yes
# ->       last counter byte ff, T has 12240 bytes before truncation to 12240
# ->     L 12241: N 256; this code: rejected (0 HMAC calls); OpenSSL returns 0
# ->       queue: (empty)
# -> == X2 prefix property, SHA-256, PRK and info of A.1
# ->   this code: OKM(L) prefix of OKM(8160) for L = 1..8160: 8160 checked, 0 failures
# ->   OpenSSL EXPAND_ONLY, OKM(L) prefix of OKM(8160): L 16 yes L 32 yes L 42 yes L 100 yes
# ->   TLS 1.3 HKDF-Expand-Label(PRK, "key", "", L), L inside info:
# ->     info L 16 = 001009746c733133206b657900
# ->     info L 32 = 002009746c733133206b657900
# ->     key16 f65b14c6c59da737...  key32 1174d8bbf4c8aca9...  key16 prefix of key32: no
# ->     OpenSSL HKDF and TLS13-KDF give the same keys: yes
# -> == X3 one flipped info bit, SHA-256, PRK of A.1, L 32
# ->   "tls13 key" 7453022cc5741d71...  "uls13 key" 3053691299e75ae5...  equal positions 1 of 32, OpenSSL agrees: yes
# ->   info 1250 bytes (mt19937 seed 5869), each of its 10000 bits flipped once:
# ->     mean equal positions 0.1239 (expected 32/256 = 0.1250)
# ->     OKMs with no equal position 8835 (expected 10000*(255/256)^32 = 8823)
# ->     OpenSSL disagrees on 0 of 10000
# -> == X4 OpenSSL info buffer, EXPAND_ONLY, SHA-256, PRK of A.1, L 32, first INFO bytes 0x61, second 0x62
# ->   one INFO, 1024 bytes: derive returns 1, = this code's Expand on the 1024 info bytes: yes
# ->   one INFO, 2048 bytes: derive returns 1, = this code's Expand on the 2048 info bytes: yes
# ->   one INFO, 2049 bytes: derive returns 0
# ->       queue: (empty)
# ->   two INFO, 1024 + 1024 bytes: derive returns 1, = this code's Expand on the 2048 info bytes: yes
# ->   two INFO, 1024 + 1025 bytes: derive returns 0
# ->       queue: (empty)
```

</details>

- **Ở độ dài tối đa, Expand tính đủ 255 khối và không cắt byte nào.** $255 \cdot \mathrm{HashLen}$ là bội của HashLen, nên khối cuối được dùng hết. Byte đếm của khối cuối là `ff`.
- **Thêm một byte là cần khối thứ 256.** Byte đếm không biểu diễn được 256, nên `code/hkdf.hpp` từ chối trước khi gọi HMAC lần nào.
- **OpenSSL trả về 0 và hàng đợi lỗi rỗng.** `HKDF_Expand()` kiểm `n > 255` rồi trả về 0 mà không gọi `ERR_raise()` ([hkdf.c dòng 479-485](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L479-L485)). Bên gọi đọc hàng đợi lỗi để biết lý do sẽ không thấy gì.

> Với OpenSSL 3.0.2, tự kiểm $L \le 255 \cdot \mathrm{HashLen}$ trước khi gọi `EVP_KDF_derive()`, để có thông báo lỗi rõ ràng.

Thư viện khác đặt cùng giới hạn. `hkdf.Expand` của Go 1.24 trả lỗi `hkdf: requested key length too large` ([hkdf.go dòng 48-51](https://github.com/golang/go/blob/go1.24.0/src/crypto/hkdf/hkdf.go#L48-L51)). Tài liệu của Node.js 22 ghi rằng `keylen` tối đa bằng 255 lần độ dài digest ([Node.js v22 crypto.hkdf](https://nodejs.org/docs/latest-v22.x/api/crypto.html#cryptohkdfdigest-ikm-salt-info-keylen-callback)).

### 4.3. Tính chất tiền tố

$T(i)$ chỉ phụ thuộc PRK, `info` và $i$, không phụ thuộc $L$. OKM là $L$ byte đầu của cùng một chuỗi khối. Vì vậy với cùng PRK và cùng `info`, OKM dài $L_1$ là tiền tố của OKM dài $L_2$ khi $L_1 < L_2$. Phần X2 của Output ở mục 4.2 kiểm mọi $L$ từ 1 tới 8160 và không thấy ngoại lệ nào. OpenSSL cho cùng kết quả ở 4 độ dài thử.

Tính chất này gây hại khi hai khóa khác độ dài dùng chung `info`. Khóa AES-128 khi đó là 16 byte đầu của khóa AES-256, nên lộ khóa ngắn là lộ nửa khóa dài (mục 7.2). Cách chặn là đưa $L$ vào `info`, như [RFC 5869 mục 3.2](https://www.rfc-editor.org/rfc/rfc5869#section-3.2) gợi ý. HkdfLabel của TLS 1.3 mở đầu bằng độ dài đầu ra 2 byte ([RFC 9846 mục 7.1](https://www.rfc-editor.org/rfc/rfc9846#section-7.1)). `labeled_info` của HPKE mở đầu bằng $\mathrm{I2OSP}(L, 2)$, tức $L$ ghi thành 2 byte ([RFC 9180 mục 4](https://www.rfc-editor.org/rfc/rfc9180#section-4)). Dòng TLS 1.3 của X2 cho thấy hai `info` chỉ khác nhau ở byte 0-1, `0010` và `0020`, nhưng khóa 16 byte `f65b14c6...` không còn là tiền tố của khóa 32 byte `1174d8bb...`. KDF `TLS13-KDF` của OpenSSL cho đúng hai khóa này.

### 4.4. Tham số info

`info` gắn khóa sinh ra với ngữ cảnh của ứng dụng, như số hiệu giao thức, tên thuật toán hay danh tính người dùng ([RFC 5869 mục 3.2](https://www.rfc-editor.org/rfc/rfc5869#section-3.2)). Nhờ vậy cùng một IKM dùng ở hai ngữ cảnh không cho cùng khóa. Yêu cầu kỹ thuật duy nhất RFC đặt cho `info` là `info` nên độc lập với giá trị của IKM. `info` không bí mật. OKM bí mật chỉ nhờ PRK.

Phần X3 của Output ở mục 4.2 cho thấy đổi một bit của `info` cho một khóa khác hẳn. `tls13 key` và `uls13 key` khác nhau ở bit thấp của byte đầu, và hai OKM 32 byte chỉ trùng 1 vị trí. Với 10000 lần lật từng bit của một `info` 1250 byte, số vị trí trùng trung bình là 0.1239. Hai chuỗi ngẫu nhiên độc lập dài 32 byte trùng trung bình $32/256 = 0.125$ vị trí, và không trùng vị trí nào với xác suất $(255/256)^{32}$, tức khoảng 8823 trên 10000 lần. Lab đếm được 8835.

Mỗi lần gọi đặt tham số có `info`, provider HKDF của OpenSSL xóa `info` cũ, khác với salt ở mục 3.2. Trong cùng một lần gọi, mọi tham số `info` được nối liền nhau, không có ranh giới ([hkdf.c dòng 258-273](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L258-L273)). Mục 7.3 cho thấy hệ quả của việc nối này.

Tổng độ dài các `info` của một lần gọi không được quá 2048 byte. Provider chép `info` vào một mảng cố định `info[HKDF_MAXBUF]`, với `HKDF_MAXBUF` bằng 2048 ([hkdf.c dòng 34](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L34), [dòng 85](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L85)). Mỗi tham số chỉ được chép tối đa phần còn trống của mảng ([dòng 266-271](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L266-L271)). Phần X4 của Output ở mục 4.2 cho thấy ranh giới đó. Một tham số 2048 byte, hay hai tham số 1024 byte, được nhận. Với 2049 byte, hay 1024 cộng 1025 byte, `EVP_KDF_derive()` trả về 0 và hàng đợi lỗi rỗng. Cả hkdf.c lẫn hàm đọc tham số đều trả về 0 mà không gọi `ERR_raise()` ([params.c dòng 1107-1108](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/params.c#L1107-L1108)). Trang man [EVP_KDF-HKDF(7) bản 3.0](https://docs.openssl.org/3.0/man7/EVP_KDF-HKDF/) lại ghi giới hạn là 1024 byte. `info` 1250 byte của X3 vượt con số đó nhưng vẫn chạy, vì giới hạn thật là 2048 byte. `crypto.hkdf` của Node.js 22 giới hạn `info` ở 1024 byte ([Node.js v22 crypto.hkdf](https://nodejs.org/docs/latest-v22.x/api/crypto.html#cryptohkdfdigest-ikm-salt-info-keylen-callback)).

> Với OpenSSL 3.0.2, tự kiểm tổng độ dài `info` không quá 2048 byte trước khi gọi `EVP_KDF_derive()`, vì vượt giới hạn thì lời gọi thất bại mà không để lại lý do.

## 5. Ca kiểm thử của RFC 5869

[RFC 5869 phụ lục A](https://www.rfc-editor.org/rfc/rfc5869#appendix-A.1) có bảy ca: A.1 tới A.3 với SHA-256, A.4 tới A.7 với SHA-1. Mỗi hàm băm có một ca cơ bản, một ca với IKM, salt và `info` 80 byte, và một ca với salt và `info` rỗng. Ca A.7 không có salt, nên salt lấy giá trị mặc định HashLen byte 0.

Chương trình dưới đây đọc cả bảy ca từ file RFC và tính chúng bằng bốn cách. Cách thứ nhất là `code/hkdf.hpp`. Ba cách còn lại là KDF `HKDF` của OpenSSL ở ba mode. `EXTRACT_ONLY` cho PRK. `EXPAND_ONLY` nhận PRK in trong RFC làm `key`, nên kiểm riêng Expand. `EXTRACT_AND_EXPAND` cho OKM. Salt rỗng của A.3 và A.6 được truyền thành tham số dài 0 byte, còn A.7 không truyền tham số salt. Cột cuối chạy HKDF trên bản e ở [hmac.md](../../hash/hmac/hmac.md) mục 4.2, một bản HMAC lỗi băm cả khóa dài đúng một block (mục 3.3). Dòng `not in RFC` chạy cả hai bản cài với một salt 64 byte không có trong RFC, rồi so với OpenSSL. Sau chương trình là ba lệnh `openssl kdf`, cách tính HKDF từ shell.

<details>
<summary>Code</summary>

```cpp
// All seven HKDF test cases of RFC 5869 Appendix A, read from rfc5869.txt,
// recomputed with code/hkdf.hpp and with OpenSSL's EVP_KDF "HKDF" in its
// three modes (extract only, expand only from the RFC's PRK, both), each
// result compared with the PRK or OKM printed in the RFC. Each case is also
// run on an HKDF whose HMAC has bug e of hmac.md section 4.2 (a key of exactly
// one block is hashed), and one case not in the RFC, A.1 with a salt of
// exactly 64 bytes, compares both HKDFs with OpenSSL.
// Build and run:
//   curl -s -O https://www.rfc-editor.org/rfc/rfc5869.txt
//   g++ -std=c++17 -O2 -Wall -Wextra vectors.cpp -o vectors -lcrypto && ./vectors rfc5869.txt

#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/kdf.h>
#include <openssl/params.h>

#include <cstdio>
#include <fstream>
#include <map>
#include <regex>
#include <string>

#include "../../hash/sha/sha1/code/sha1.hpp"
#include "../../hash/sha/sha256/code/sha256.hpp"
#include "code/hkdf.hpp"

// One test case: the text after "=" with "0x" removed, and the length the
// RFC states as "(N octets)", per field (Hash, IKM, salt, info, L, PRK, OKM).
struct test_case {
    int id = 0;
    std::map<std::string, std::string> text;
    std::map<std::string, std::size_t> stated;
};

// "   IKM  = 0x0b0b... (22 octets)"; a hex value may go on over lines
// indented by 10 spaces, and its last line carries "(N octets)".
std::vector<test_case> read_cases(const char* path) {
    std::vector<test_case> cases;
    std::ifstream in(path);
    const std::regex head(R"(^A\.(\d)\.  Test Case)");
    const std::regex field(R"(^   (\w+) *= (.*?) *(\((\d+) octets\))?$)");
    const std::regex more(R"(^ {10}([0-9a-f]+)( \((\d+) octets\))?$)");
    std::smatch m;
    std::string line, name;
    while (std::getline(in, line)) {
        if (std::regex_search(line, m, head)) {
            cases.push_back({});
            cases.back().id = std::stoi(m[1]);
            continue;
        }
        if (cases.empty())
            continue;
        test_case& c = cases.back();
        std::string count;
        if (std::regex_match(line, m, field)) {
            name = m[1];
            const std::string v = m[2];
            c.text[name] = v.rfind("0x", 0) == 0 ? v.substr(2) : v;
            count = m[4];
        } else if (std::regex_match(line, m, more)) {
            c.text[name] += m[1];
            count = m[3];
        }
        if (!count.empty())
            c.stated[name] = std::stoul(count);
    }
    return cases;
}

bytes from_hex(const std::string& hex) {
    bytes b;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
        b.push_back(static_cast<std::uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
    return b;
}

const char* yes_no(bool ok) { return ok ? "yes" : "no"; }

void print_errors(const char* what, int ret) {
    std::printf("  OpenSSL %s returned %d\n", what, ret);
    const char *file = nullptr, *func = nullptr, *data = nullptr;
    int line = 0, flags = 0;
    unsigned long e;
    while ((e = ERR_get_error_all(&file, &line, &func, &data, &flags)) != 0) {
        const char* lib = ERR_lib_error_string(e);
        const char* reason = ERR_reason_error_string(e);
        std::printf("    %s: %s (%s:%d)\n", lib ? lib : "?", reason ? reason : "?", file, line);
    }
}

// EVP_KDF "HKDF" in one mode. key is IKM, or PRK in EXPAND_ONLY, which takes
// no salt. With salt == nullptr the SALT parameter is not passed at all.
bytes openssl_hkdf(const char* mode, const char* digest, const bytes& key, const bytes* salt,
                   const bytes& info, std::size_t len) {
    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "HKDF", nullptr);
    EVP_KDF_CTX* ctx = EVP_KDF_CTX_new(kdf);
    std::vector<OSSL_PARAM> params = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_MODE, const_cast<char*>(mode), 0),
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, const_cast<char*>(digest), 0),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, const_cast<std::uint8_t*>(key.data()), key.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, const_cast<std::uint8_t*>(info.data()), info.size())};
    if (salt != nullptr)
        params.push_back(OSSL_PARAM_construct_octet_string(
            OSSL_KDF_PARAM_SALT, const_cast<std::uint8_t*>(salt->data()), salt->size()));
    params.push_back(OSSL_PARAM_construct_end());
    bytes out(len);
    const int ret = EVP_KDF_derive(ctx, out.data(), out.size(), params.data());
    if (ret != 1) {
        print_errors(mode, ret);
        out.clear();
    }
    EVP_KDF_CTX_free(ctx);
    EVP_KDF_free(kdf);
    return out;
}

// HMAC with bug e of hmac.md section 4.2: the key is hashed when size >= block_size.
bytes hmac_bug_e(const hash_func& h, std::size_t block_size, const bytes& key, const bytes& msg) {
    bytes k0 = key.size() >= block_size ? h(key) : key;
    k0.resize(block_size, 0x00);
    bytes inner_in = key_block(k0, ipad);
    inner_in.insert(inner_in.end(), msg.begin(), msg.end());
    const bytes inner = h(inner_in);
    bytes outer_in = key_block(k0, opad);
    outer_in.insert(outer_in.end(), inner.begin(), inner.end());
    return h(outer_in);
}

// HKDF of RFC 5869 section 2 on hmac_bug_e; an empty salt means HashLen zero octets.
bytes hkdf_bug_e(const hkdf_hash& hf, const bytes& salt, const bytes& ikm, const bytes& info, std::size_t len) {
    const bytes key = salt.empty() ? bytes(hf.hash_len, 0x00) : salt;
    const bytes prk = hmac_bug_e(hf.h, hf.block_size, key, ikm);
    bytes okm, t;
    for (std::size_t i = 1; okm.size() < len; ++i) {
        bytes msg = t;
        msg.insert(msg.end(), info.begin(), info.end());
        msg.push_back(static_cast<std::uint8_t>(i));
        t = hmac_bug_e(hf.h, hf.block_size, prk, msg);
        okm.insert(okm.end(), t.begin(), t.end());
    }
    okm.resize(len);
    return okm;
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s rfc5869.txt\n", argv[0]);
        return 1;
    }
    const std::vector<test_case> cases = read_cases(argv[1]);
    std::size_t values = 0, stated_ok = 0;
    for (const test_case& c : cases)
        for (const auto& [name, n] : c.stated) {
            ++values;
            stated_ok += from_hex(c.text.at(name)).size() == n;
        }
    std::printf("parsed %zu test cases; %zu of %zu hex values have the length stated as (N octets)\n",
                cases.size(), stated_ok, values);

    for (const test_case& c : cases) {
        const std::string hash = c.text.at("Hash");
        const bool sha1_case = hash == "SHA-1";
        hkdf_hash hf = hkdf_hash_of<sha256>();
        const char* digest = "SHA256";
        if (sha1_case) {
            hf = hkdf_hash_of<sha1>();
            digest = "SHA1";
        }
        const bytes ikm = from_hex(c.text.at("IKM")), info = from_hex(c.text.at("info"));
        const bool salt_given = c.text.at("salt").rfind("not provided", 0) != 0;
        const bytes salt = salt_given ? from_hex(c.text.at("salt")) : bytes();
        const bytes rfc_prk = from_hex(c.text.at("PRK")), rfc_okm = from_hex(c.text.at("OKM"));
        const std::size_t len = std::stoul(c.text.at("L"));
        const std::size_t n = (len + hf.hash_len - 1) / hf.hash_len;

        const bytes prk = hkdf_extract(hf, salt, ikm);
        const auto okm = hkdf_expand(hf, prk, info, len);
        const bytes bug_okm = hkdf_bug_e(hf, salt, ikm, info, len);

        const bytes* salt_param = salt_given ? &salt : nullptr;
        const bytes ext = openssl_hkdf("EXTRACT_ONLY", digest, ikm, salt_param, info, hf.hash_len);
        const bytes exp = openssl_hkdf("EXPAND_ONLY", digest, rfc_prk, nullptr, info, len);
        const bytes both = openssl_hkdf("EXTRACT_AND_EXPAND", digest, ikm, salt_param, info, len);

        std::string salt_len = "none";
        if (salt_given)
            salt_len = std::to_string(salt.size());
        std::printf("A.%d %-7s IKM %2zu salt %4s info %2zu L %2zu N %zu | own PRK %s OKM %s | "
                    "OpenSSL extract %s expand %s both %s | bug e OKM %s\n",
                    c.id, hash.c_str(), ikm.size(), salt_len.c_str(), info.size(), len, n,
                    yes_no(prk == rfc_prk), yes_no(okm && *okm == rfc_okm), yes_no(ext == rfc_prk),
                    yes_no(exp == rfc_okm), yes_no(both == rfc_okm), yes_no(bug_okm == rfc_okm));
    }

    const test_case& a1 = cases.at(0);
    const hkdf_hash hf = hkdf_hash_of<sha256>();
    const bytes ikm = from_hex(a1.text.at("IKM")), info = from_hex(a1.text.at("info"));
    bytes salt(64);
    for (std::size_t i = 0; i < salt.size(); ++i)
        salt[i] = static_cast<std::uint8_t>(i);
    const std::size_t len = 42;
    const auto okm = hkdf(hf, salt, ikm, info, len);
    const bytes bug_okm = hkdf_bug_e(hf, salt, ikm, info, len);
    const bytes both = openssl_hkdf("EXTRACT_AND_EXPAND", "SHA256", ikm, &salt, info, len);
    std::printf("not in RFC: A.%d SHA-256 IKM %zu info %zu, salt %zu (00..3f), L %zu | own OKM = OpenSSL %s | "
                "bug e OKM = OpenSSL %s\n",
                a1.id, ikm.size(), info.size(), salt.size(), len, yes_no(okm && *okm == both),
                yes_no(bug_okm == both));
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://www.rfc-editor.org/rfc/rfc5869.txt
g++ -std=c++17 -O2 -Wall -Wextra vectors.cpp -o vectors -lcrypto && ./vectors rfc5869.txt
# -> parsed 7 test cases; 34 of 34 hex values have the length stated as (N octets)
# -> A.1 SHA-256 IKM 22 salt   13 info 10 L 42 N 2 | own PRK yes OKM yes | OpenSSL extract yes expand yes both yes | bug e OKM yes
# -> A.2 SHA-256 IKM 80 salt   80 info 80 L 82 N 3 | own PRK yes OKM yes | OpenSSL extract yes expand yes both yes | bug e OKM yes
# -> A.3 SHA-256 IKM 22 salt    0 info  0 L 42 N 2 | own PRK yes OKM yes | OpenSSL extract yes expand yes both yes | bug e OKM yes
# -> A.4 SHA-1   IKM 11 salt   13 info 10 L 42 N 3 | own PRK yes OKM yes | OpenSSL extract yes expand yes both yes | bug e OKM yes
# -> A.5 SHA-1   IKM 80 salt   80 info 80 L 82 N 5 | own PRK yes OKM yes | OpenSSL extract yes expand yes both yes | bug e OKM yes
# -> A.6 SHA-1   IKM 22 salt    0 info  0 L 42 N 3 | own PRK yes OKM yes | OpenSSL extract yes expand yes both yes | bug e OKM yes
# -> A.7 SHA-1   IKM 22 salt none info  0 L 42 N 3 | own PRK yes OKM yes | OpenSSL extract yes expand yes both yes | bug e OKM yes
# -> not in RFC: A.1 SHA-256 IKM 22 info 10, salt 64 (00..3f), L 42 | own OKM = OpenSSL yes | bug e OKM = OpenSSL no
openssl kdf -keylen 42 -kdfopt digest:SHA256 -kdfopt hexkey:0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b -kdfopt hexsalt:000102030405060708090a0b0c -kdfopt hexinfo:f0f1f2f3f4f5f6f7f8f9 HKDF
# -> 3C:B2:5F:25:FA:AC:D5:7A:90:43:4F:64:D0:36:2F:2A:2D:2D:0A:90:CF:1A:5A:4C:5D:B0:2D:56:EC:C4:C5:BF:34:00:72:08:D5:B8:87:18:58:65
# ->
openssl kdf -keylen 32 -kdfopt mode:EXTRACT_ONLY -kdfopt digest:SHA256 -kdfopt hexkey:0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b -kdfopt hexsalt:000102030405060708090a0b0c HKDF
# -> 07:77:09:36:2C:2E:32:DF:0D:DC:3F:0D:C4:7B:BA:63:90:B6:C7:3B:B5:0F:9C:31:22:EC:84:4A:D7:C2:B3:E5
# ->
openssl kdf -keylen 42 -kdfopt digest:SHA1 -kdfopt hexkey:0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c HKDF
# -> 2C:91:11:72:04:D7:45:F3:50:0D:63:6A:62:F6:4F:0A:B3:BA:E5:48:AA:53:D4:23:B0:D1:F2:7E:BB:A6:F5:E5:67:3A:08:1D:70:CC:E7:AC:FC:48
# ->
```

</details>

- **Dòng đầu đếm 34 giá trị hex có độ dài ghi sẵn.** Mỗi ca ghi "(N octets)" sau IKM, salt, `info`, PRK và OKM, trừ salt của A.7, vì ca đó không có salt. Vậy có $7 \cdot 5 - 1 = 34$ giá trị, và cả 34 dài đúng như RFC ghi.
- **Cả bảy ca khớp ở cả bốn cách tính.** Với SHA-1, 42 byte cần $\lceil 42/20 \rceil = 3$ khối và 82 byte cần 5 khối. Với SHA-256 là 2 và 3 khối.
- **OpenSSL coi salt rỗng của A.3, A.6 và salt vắng mặt của A.7 như nhau.** Cả hai thành khóa HMAC rỗng, rồi thành $K_0$ toàn byte 0 (mục 3.2).
- **HKDF trên bản e cũng qua cả bảy ca.** Bản e chỉ khác bản đúng ở khóa dài đúng 64 byte. Bảy ca không có khóa HMAC nào như vậy: salt dài 13, 80 hay 0 byte hoặc không có, còn PRK dài 32 hay 20 byte. Dòng `not in RFC` dùng IKM và `info` của A.1 với salt 64 byte `00 01 ... 3f`. Ở đó `code/hkdf.hpp` cho cùng OKM với OpenSSL, còn bản e thì không, vì nó băm salt 64 byte này.
- **`openssl kdf` in hex chữ hoa ngăn bởi dấu hai chấm, rồi một dòng trống.** Dòng trống đó là dòng `# ->` không có nội dung. Danh sách tùy chọn của [openssl-kdf(1) bản 3.0](https://docs.openssl.org/3.0/man1/openssl-kdf/) có `hexkey`, nhưng không có `hexsalt`, `hexinfo` hay `mode`. `hexsalt` và `hexinfo` chỉ xuất hiện trong các ví dụ SSKDF của trang đó. Chúng chạy được với HKDF nhờ quy tắc chung: tên bắt đầu bằng `hex` được đọc thành chuỗi byte từ hex ([params_from_text.c dòng 35-41](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/params_from_text.c#L35-L41)). `mode` chạy được vì provider nhận mode dạng chuỗi ([hkdf.c dòng 200-224](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L200-L224)).

Bảy ca không phủ mọi nhánh. Không ca nào có salt dài đúng một block (mục 3.3), $L$ ở giới hạn (mục 4.2) hay PRK ngắn hơn HashLen (mục 3.4). Cũng không ca nào có `info` dài hơn 2048 byte (mục 4.4) hay context dùng lại với salt rỗng (mục 3.2). Các lab ở mục 3 và 4 thử những nhánh đó.

## 6. Thiết kế info trong giao thức

Các giao thức dưới đây khác nhau ở chỗ đặt bí mật, salt và ngữ cảnh. Bảng tóm tắt từng thiết kế, và mỗi ca bên dưới dạy một điều:

<div align="center">

| Giao thức | Salt | IKM | `info` |
|:---|:---|:---|:---|
| IKEv2 | Nonce của hai bên, $N_i \,\|\, N_r$ | Bí mật Diffie-Hellman $g^{ir}$ | Nonce và SPI. Một lần Expand cho mọi khóa |
| TLS 1.3 | Chuỗi byte 0 ở bước đầu. Ở mỗi bước sau là Derive-Secret của secret bước trước với nhãn `derived` | PSK, bí mật (EC)DHE, hay chuỗi byte 0 | HkdfLabel: độ dài, `tls13 ` nối nhãn, context |
| QUIC v1, gói Initial | Hằng số `38762cf7...` của phiên bản | Destination Connection ID, công khai | HkdfLabel với nhãn `client in`, `quic key`, ... |
| HPKE | Rỗng. Riêng lần tính `secret` là shared_secret | `HPKE-v1`, suite_id, nhãn, rồi đối số `ikm` như bí mật DH hay psk | Độ dài, `HPKE-v1`, suite_id, nhãn, rồi context |
| aes128gcm | 16 byte ngẫu nhiên trong header của mỗi message | Khóa chung của hai bên | Chuỗi ASCII cố định kết thúc bằng byte `00` |

</div>

1. **IKEv2: một lần Expand cho mọi khóa, cắt theo thứ tự.** $\mathrm{SKEYSEED} = \mathrm{prf}(N_i \,\|\, N_r, g^{ir})$ là Extract với salt là nonce. prf+ với $N_i \,\|\, N_r \,\|\, \mathrm{SPI}_i \,\|\, \mathrm{SPI}_r$ là Expand, và các khóa SK_d, SK_ai, ..., SK_pr được cắt lần lượt từ cùng một chuỗi đầu ra ([RFC 7296 mục 2.13, 2.14](https://www.rfc-editor.org/rfc/rfc7296#section-2.14)). Mỗi khóa là một đoạn riêng của chuỗi, vì thứ tự và độ dài đã cố định theo bộ thuật toán đã thỏa thuận. `info` chung ở đây không phải sai lầm ở mục 7.2: Expand chỉ chạy một lần, các khóa nối tiếp nhau trên chuỗi đầu ra, và không đoạn nào chồng lên đoạn nào.
2. **TLS 1.3: độ dài và nhãn nằm trong `info`.** HKDF-Expand-Label đặt độ dài đầu ra, tiền tố `tls13 ` cùng nhãn, và một context như bản băm transcript vào `info` ([RFC 9846 mục 7.1](https://www.rfc-editor.org/rfc/rfc9846#section-7.1)). Độ dài chặn tính chất tiền tố (mục 4.3), còn context gắn khóa với đúng một handshake. Byte của HkdfLabel có ở [key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md) mục 2. RFC 9846 thay RFC 8446 từ tháng 7/2026 và giữ nguyên HKDF-Expand-Label. OpenSSL 3.0.2 cài theo RFC 8446, với tiền tố `tls13 ` ở [tls13_enc.c dòng 21-25](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L21-L25).
3. **QUIC Initial: HKDF không làm khóa bí mật hơn đầu vào.** Salt là hằng số công khai của phiên bản, và IKM là Connection ID gửi rõ trên dây, nên ai thấy gói tin cũng tính được khóa. RFC 9001 mục 5 viết rằng khóa của gói Initial dễ tính ra, nên các gói này không được coi là có bảo mật hay toàn vẹn ([RFC 9001 mục 5](https://www.rfc-editor.org/rfc/rfc9001#section-5)). Salt riêng cho mỗi phiên bản để một middlebox chỉ biết một phiên bản không đọc hay sửa được gói của phiên bản sau ([RFC 9001 mục 5.2](https://www.rfc-editor.org/rfc/rfc9001#section-5.2)). QUIC v2 đổi cả salt lẫn nhãn ([RFC 9369 mục 3.3.1, 3.3.2](https://www.rfc-editor.org/rfc/rfc9369#section-3.3.1)).
4. **HPKE: nhãn đi vào cả Extract lẫn Expand.** LabeledExtract đặt `HPKE-v1`, suite_id và nhãn trước đối số `ikm`, còn LabeledExpand đặt độ dài, `HPKE-v1`, suite_id và nhãn trước `info` ([RFC 9180 mục 4](https://www.rfc-editor.org/rfc/rfc9180#section-4)). suite_id bắt đầu bằng `KEM` trong các lời gọi của KEM, và bằng `HPKE` trong key schedule. Vì vậy không lời gọi nào của KEM có cùng đầu vào với một lời gọi của key schedule, tức hai nhóm được tách miền (domain separation). Chuỗi `HPKE-v1` gắn mọi secret với tên và phiên bản của lược đồ ([RFC 9180 mục 9.6](https://www.rfc-editor.org/rfc/rfc9180#section-9.6)).
5. **aes128gcm: salt ngẫu nhiên thay cho ngữ cảnh.** `info` chỉ là hai chuỗi cố định, `Content-Encoding: aes128gcm` cho khóa và `Content-Encoding: nonce` cho nonce, mỗi chuỗi kết thúc bằng byte `00` ([RFC 8188 mục 2.2, 2.3](https://www.rfc-editor.org/rfc/rfc8188#section-2.2)). Mỗi message mang salt 16 byte riêng trong header, và RFC cấm dùng lại một salt cho hai payload có cùng IKM ([RFC 8188 mục 2.1](https://www.rfc-editor.org/rfc/rfc8188#section-2.1)). Vì vậy mỗi message có PRK, khóa và nonce riêng.

Chương trình dưới đây tính lại ba ca cuối từ văn bản RFC, với HKDF của `code/hkdf.hpp` và X25519 của OpenSSL. Ca QUIC dùng [RFC 9001 phụ lục A.1](https://www.rfc-editor.org/rfc/rfc9001#appendix-A.1). Ca HPKE dùng [RFC 9180 phụ lục A.1.1](https://www.rfc-editor.org/rfc/rfc9180#appendix-A.1.1), bộ DHKEM(X25519, HKDF-SHA256), HKDF-SHA256, AES-128-GCM ở chế độ base. Ca aes128gcm dùng ví dụ ở [RFC 8188 mục 3.1](https://www.rfc-editor.org/rfc/rfc8188#section-3.1). Chương trình in `info` của một lần dẫn xuất ở mỗi ca, và so mọi giá trị với giá trị RFC in ra.

<details>
<summary>Code</summary>

```cpp
// How three protocols build the salt and info of HKDF-SHA256, recomputed from
// the RFC texts: QUIC v1 Initial keys (RFC 9001), HPKE base mode with
// DHKEM(X25519) and AES-128-GCM (RFC 9180), and the aes128gcm content coding
// (RFC 8188). Inputs, labels, sizes and expected values are all read from the
// three RFC files; the program prints each derived value with "match RFC" and
// the exact info bytes of one derivation per protocol.
// Build and run:
//   curl -s https://www.rfc-editor.org/rfc/rfc9001.txt -o rfc9001.txt
//   curl -s https://www.rfc-editor.org/rfc/rfc9180.txt -o rfc9180.txt
//   curl -s https://www.rfc-editor.org/rfc/rfc8188.txt -o rfc8188.txt
//   g++ -std=c++17 -O2 -Wall -Wextra protocols.cpp -o protocols -lcrypto
//   ./protocols rfc9001.txt rfc9180.txt rfc8188.txt
#include <openssl/evp.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <regex>
#include <string>
#include <utility>
#include <vector>

#include "../../hash/sha/sha256/code/sha256.hpp"
#include "code/hkdf.hpp"

using lines = std::vector<std::string>;
using part = std::pair<std::string, bytes>;  // what the bytes are, the bytes
using parts = std::vector<part>;

static const hkdf_hash sha = hkdf_hash_of<sha256>();

static lines read_lines(const char* path) {
    lines t;
    std::ifstream in(path);
    for (std::string l; std::getline(in, l);)
        t.push_back(l);
    return t;
}

static void fail(const std::string& what) {
    fprintf(stderr, "not found: %s\n", what.c_str());
    exit(1);
}

// First line at or after FROM that contains S.
static size_t find(const lines& t, size_t from, const std::string& s) {
    for (size_t i = from; i < t.size(); i++)
        if (t[i].find(s) != std::string::npos)
            return i;
    fail(s);
    return 0;
}

// A section heading: the whole line, so the table of contents never matches.
static size_t heading(const lines& t, const std::string& s) {
    for (size_t i = 0; i < t.size(); i++)
        if (t[i] == s)
            return i;
    fail(s);
    return 0;
}

// Text from heading FROM up to heading TO, lines joined by one space.
static std::string section_text(const lines& t, const std::string& from, const std::string& to) {
    std::string s;
    for (size_t i = heading(t, from) + 1; t[i] != to; i++)
        s += t[i] + " ";
    return s;
}

static std::string match1(const std::string& text, const std::string& re) {
    std::smatch m;
    if (!std::regex_search(text, m, std::regex(re)))
        fail(re);
    return m[1];
}

static bytes from_hex(const std::string& s) {
    std::string digits;
    for (char c : s)
        if (isxdigit(static_cast<unsigned char>(c)))
            digits += c;
    bytes out;
    for (size_t i = 0; i + 1 < digits.size(); i += 2)
        out.push_back(static_cast<std::uint8_t>(std::stoi(digits.substr(i, 2), nullptr, 16)));
    return out;
}

// base64url without padding (RFC 4648 section 5); whitespace is skipped.
static bytes from_base64url(const std::string& s) {
    static const std::string abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    bytes out;
    unsigned acc = 0;
    int bits = 0;
    for (char c : s) {
        const size_t v = abc.find(c);
        if (v == std::string::npos)
            continue;
        acc = (acc << 6) | static_cast<unsigned>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>(acc >> bits));
        }
    }
    return out;
}

static std::string hex(const bytes& b, size_t n = SIZE_MAX) {
    std::string s;
    char buf[3];
    for (size_t i = 0; i < b.size() && i < n; i++) {
        snprintf(buf, sizeof buf, "%02x", b[i]);
        s += buf;
    }
    return s;
}

static bytes str_bytes(const std::string& s) { return bytes(s.begin(), s.end()); }

static bytes u16(size_t v) { return {static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v)}; }

static bytes join(const parts& ps) {
    bytes out;
    for (const part& p : ps)
        out.insert(out.end(), p.second.begin(), p.second.end());
    return out;
}

static bytes expand(const bytes& prk, const bytes& info, size_t len) { return *hkdf_expand(sha, prk, info, len); }

static void show(const std::string& name, const bytes& v, const bytes& rfc) {
    printf("  %-24s %s...  match RFC %s\n", name.c_str(), hex(v, 8).c_str(), v == rfc ? "yes" : "no");
}

static void show_parts(const parts& ps) {
    for (const part& p : ps)
        printf("    %-22s %s\n", p.first.c_str(), hex(p.second).c_str());
}

// ---- QUIC v1 (RFC 9001) ----

// HkdfLabel of RFC 8446 section 7.1 with an empty context, as QUIC uses it:
// uint16 length, then "tls13 " + label and the context, each behind a
// one-byte length.
static parts tls_label(const std::string& label, size_t len) {
    const std::string full = "tls13 " + label;
    return {{"length", u16(len)},
            {"label length", {static_cast<std::uint8_t>(full.size())}},
            {"\"" + full + "\"", str_bytes(full)},
            {"context length", {0x00}}};
}

static bytes expand_label(const bytes& secret, const std::string& label, size_t len) {
    return expand(secret, join(tls_label(label, len)), len);
}

// The value printed under the formula line MARK of appendix A.1: "= hex",
// possibly continued on the next lines.
static bytes quic_value(const lines& t, size_t a1, const std::string& mark) {
    static const std::regex value(R"(^\s+(= )?([0-9a-f]+)\s*$)");
    std::string digits;
    std::smatch m;
    for (size_t i = find(t, a1, mark) + 1; i < t.size() && std::regex_match(t[i], m, value); i++)
        digits += m[2];
    return from_hex(digits);
}

static void quic(const lines& t) {
    const bytes salt = from_hex(match1(t[find(t, heading(t, "5.2.  Initial Secrets"), "initial_salt = 0x")],
                                       "0x([0-9a-f]+)"));
    const size_t app = heading(t, "Appendix A.  Sample Packet Protection");
    const bytes dcid = from_hex(match1(t[find(t, app, "of 0x")], "of 0x([0-9a-f]+)"));
    const size_t a1 = heading(t, "A.1.  Keys");
    printf("QUIC v1 Initial (RFC 9001 5.2, A.1)\n");
    printf("  salt = initial_salt %s, IKM = client DCID %s\n", hex(salt).c_str(), hex(dcid).c_str());

    const bytes initial = hkdf_extract(sha, salt, dcid);
    show("initial_secret", initial, quic_value(t, a1, "initial_secret = HKDF-Extract(initial_salt, cid)"));
    for (const std::string side : {"client", "server"}) {
        const bytes secret = expand_label(initial, side + " in", 32);
        show(side + "_initial_secret", secret,
             quic_value(t, a1, "HKDF-Expand-Label(initial_secret, \"" + side + " in\", \"\", 32)"));
        const std::vector<std::pair<std::string, size_t>> keys = {{"key", 16}, {"iv", 12}, {"hp", 16}};
        for (const auto& [name, len] : keys) {
            const std::string label = "quic " + name;
            const std::string mark = "HKDF-Expand-Label(" + side + "_initial_secret, \"" + label + "\", \"\", " +
                                     std::to_string(len) + ")";
            show(side + " " + name, expand_label(secret, label, len), quic_value(t, a1, mark));
        }
    }
    const std::vector<std::pair<std::string, size_t>> labels = {
        {"client in", 32}, {"server in", 32}, {"quic key", 16}, {"quic iv", 12}, {"quic hp", 16}};
    for (const auto& [label, len] : labels) {
        const bytes info = join(tls_label(label, len));
        const std::string line = t[find(t, a1, "   " + label + ":")];
        const bytes rfc = from_hex(line.substr(line.find(':') + 1));
        printf("  info %-10s %-40s match RFC %s\n", label.c_str(), hex(info).c_str(), info == rfc ? "yes" : "no");
    }
    printf("  info of \"client in\" = HkdfLabel:\n");
    show_parts(tls_label("client in", 32));
}

// ---- HPKE (RFC 9180) ----

// Fields "name: value" of one test-vector subsection, from heading FROM to
// heading TO; a hex value may continue on the following lines.
static std::map<std::string, std::string> fields(const lines& t, const std::string& from, const std::string& to) {
    static const std::regex field(R"(^\s+(\w+):\s*([0-9a-f]*)\s*$)");
    static const std::regex more(R"(^\s+([0-9a-f]+)\s*$)");
    std::map<std::string, std::string> f;
    std::string last;
    std::smatch m;
    for (size_t i = heading(t, from) + 1; t[i] != to; i++) {
        if (std::regex_match(t[i], m, field)) {
            last = m[1];
            f[last] = m[2];
        } else if (std::regex_match(t[i], m, more)) {
            f[last] += m[1];
        }
    }
    return f;
}

// Column COL of the row of identifier ID in the table under heading H
// (section 7): Nsecret, Nh, or Nk with Nn in the next column.
static size_t table_cell(const lines& t, const std::string& h, unsigned id, int col) {
    char key[16];
    snprintf(key, sizeof key, "0x%04X |", id);
    std::string row = t[find(t, heading(t, h), key)];
    for (int c = 0; c < col; c++)
        row = row.substr(row.find('|') + 1);
    return std::stoul(row);
}

static parts labeled_ikm(const bytes& suite_id, const std::string& label, const bytes& ikm) {
    return {{"\"HPKE-v1\"", str_bytes("HPKE-v1")},
            {"suite_id", suite_id},
            {"label \"" + label + "\"", str_bytes(label)},
            {"ikm", ikm}};
}

static parts labeled_info(const bytes& suite_id, const std::string& label, const bytes& info, size_t len) {
    return {{"I2OSP(L, 2)", u16(len)},
            {"\"HPKE-v1\"", str_bytes("HPKE-v1")},
            {"suite_id", suite_id},
            {"label \"" + label + "\"", str_bytes(label)},
            {"info", info}};
}

static bytes labeled_extract(const bytes& suite_id, const bytes& salt, const std::string& label, const bytes& ikm) {
    return hkdf_extract(sha, salt, join(labeled_ikm(suite_id, label, ikm)));
}

static bytes labeled_expand(const bytes& suite_id, const bytes& prk, const std::string& label, const bytes& info,
                            size_t len) {
    return expand(prk, join(labeled_info(suite_id, label, info, len)), len);
}

static bytes x25519(const bytes& sk, const bytes& pk) {
    EVP_PKEY* mine = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, sk.data(), sk.size());
    EVP_PKEY* peer = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, pk.data(), pk.size());
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new(mine, nullptr);
    bytes out(32);
    size_t len = out.size();
    EVP_PKEY_derive_init(ctx);
    EVP_PKEY_derive_set_peer(ctx, peer);
    EVP_PKEY_derive(ctx, out.data(), &len);
    EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(peer);
    EVP_PKEY_free(mine);
    return out;
}

struct hpke_ctx {
    bytes ksc, secret, key, base_nonce, exporter;
};

// KeySchedule of section 5.1 with psk and psk_id empty (mode_base).
static hpke_ctx key_schedule(const bytes& suite_id, std::uint8_t mode, const bytes& shared, const bytes& info,
                             size_t nk, size_t nn, size_t nh) {
    const bytes psk, psk_id;
    hpke_ctx c;
    c.ksc = {mode};
    const bytes psk_id_hash = labeled_extract(suite_id, {}, "psk_id_hash", psk_id);
    const bytes info_hash = labeled_extract(suite_id, {}, "info_hash", info);
    c.ksc.insert(c.ksc.end(), psk_id_hash.begin(), psk_id_hash.end());
    c.ksc.insert(c.ksc.end(), info_hash.begin(), info_hash.end());
    c.secret = labeled_extract(suite_id, shared, "secret", psk);
    c.key = labeled_expand(suite_id, c.secret, "key", c.ksc, nk);
    c.base_nonce = labeled_expand(suite_id, c.secret, "base_nonce", c.ksc, nn);
    c.exporter = labeled_expand(suite_id, c.secret, "exp", c.ksc, nh);
    return c;
}

static void hpke(const lines& t) {
    auto f = fields(t, "A.1.1.  Base Setup Information", "A.1.1.1.  Encryptions");
    const unsigned kem_id = std::stoul(f["kem_id"]);
    const unsigned kdf_id = std::stoul(f["kdf_id"]);
    const unsigned aead_id = std::stoul(f["aead_id"]);
    const auto mode = static_cast<std::uint8_t>(std::stoul(f["mode"]));
    const std::string kems = "7.1.  Key Encapsulation Mechanisms (KEMs)";
    const std::string kdfs = "7.2.  Key Derivation Functions (KDFs)";
    const std::string aeads = "7.3.  Authenticated Encryption with Associated Data (AEAD) Functions";
    const size_t nsecret = table_cell(t, kems, kem_id, 3);
    const size_t nh = table_cell(t, kdfs, kdf_id, 3);
    printf("HPKE base mode (RFC 9180 4, 4.1, 5.1, A.1.1)\n");
    printf("  kem_id 0x%04x, kdf_id 0x%04x, aead_id 0x%04x\n", kem_id, kdf_id, aead_id);

    // DHKEM Decap/Encap (section 4.1), suite_id = "KEM" || I2OSP(kem_id, 2)
    bytes kem_suite = str_bytes("KEM");
    const bytes kem_id2 = u16(kem_id);
    kem_suite.insert(kem_suite.end(), kem_id2.begin(), kem_id2.end());
    const bytes enc = from_hex(f["enc"]);
    const bytes pkrm = from_hex(f["pkRm"]);
    const bytes dh = x25519(from_hex(f["skEm"]), pkrm);
    bytes kem_context = enc;
    kem_context.insert(kem_context.end(), pkrm.begin(), pkrm.end());
    const bytes eae_prk = labeled_extract(kem_suite, {}, "eae_prk", dh);
    const bytes shared = labeled_expand(kem_suite, eae_prk, "shared_secret", kem_context, nsecret);
    parts ikm = labeled_ikm(kem_suite, "eae_prk", dh);
    ikm.back().first = "ikm = dh";
    printf("  labeled_ikm of eae_prk (%zu bytes), salt empty:\n", join(ikm).size());
    show_parts(ikm);
    show("shared_secret", shared, from_hex(f["shared_secret"]));

    // Key schedule (section 5.1), suite_id = "HPKE" || kem_id || kdf_id || aead_id
    auto suite_of = [&](unsigned aead) {
        bytes s = str_bytes("HPKE");
        for (unsigned id : {kem_id, kdf_id, aead}) {
            const bytes b = u16(id);
            s.insert(s.end(), b.begin(), b.end());
        }
        return s;
    };
    const bytes suite = suite_of(aead_id);
    const bytes info = from_hex(f["info"]);
    const size_t nk = table_cell(t, aeads, aead_id, 3);
    const size_t nn = table_cell(t, aeads, aead_id, 4);
    const hpke_ctx c = key_schedule(suite, mode, shared, info, nk, nn, nh);
    show("key_schedule_context", c.ksc, from_hex(f["key_schedule_context"]));
    printf("  labeled_ikm of secret = %s (salt shared_secret)\n", hex(join(labeled_ikm(suite, "secret", {}))).c_str());
    show("secret", c.secret, from_hex(f["secret"]));
    show("key", c.key, from_hex(f["key"]));
    show("base_nonce", c.base_nonce, from_hex(f["base_nonce"]));
    show("exporter_secret", c.exporter, from_hex(f["exporter_secret"]));

    parts li = labeled_info(suite, "key", c.ksc, nk);
    li.pop_back();
    printf("  labeled_info of key (%zu bytes):\n", join(li).size() + c.ksc.size());
    show_parts(li);
    show_parts({{"info: mode", bytes(c.ksc.begin(), c.ksc.begin() + 1)},
                {"info: psk_id_hash", bytes(c.ksc.begin() + 1, c.ksc.begin() + 1 + nh)},
                {"info: info_hash", bytes(c.ksc.begin() + 1 + nh, c.ksc.end())}});

    // Same shared_secret and info, AEAD 0x0002 (AES-256-GCM)
    const unsigned aead256 = 0x0002;
    const size_t nk256 = table_cell(t, aeads, aead256, 3);
    const hpke_ctx c256 = key_schedule(suite_of(aead256), mode, shared, info, nk256, nn, nh);
    const bool prefix = bytes(c256.key.begin(), c256.key.begin() + nk) == c.key;
    printf("  aead_id 0x%04x: key (%zu bytes) %s...  AES-128 key is its prefix: %s\n", aead256, nk256,
           hex(c256.key, 8).c_str(), prefix ? "yes" : "no");
}

// ---- aes128gcm content coding (RFC 8188) ----

static void aes128gcm(const lines& t) {
    const std::string s22 = section_text(t, "2.2.  Content-Encryption Key Derivation", "2.3.  Nonce Derivation");
    const std::string s23 = section_text(t, "2.3.  Nonce Derivation", "3.  Examples");
    const std::string ex = section_text(t, "3.1.  Encryption of a Response", "3.2.  Encryption with Multiple Records");
    const std::string cek_label = match1(s22, R"re(cek_info = "([^"]+)" \|\| 0x00)re");
    const std::string nonce_label = match1(s23, R"re(nonce_info = "([^"]+)" \|\| 0x00)re");
    const bytes ikm = from_base64url(match1(ex, R"re(material is the value "([^"]+)")re"));
    const bytes salt = from_base64url(match1(ex, R"(salt \(from header\) = (\S+))"));
    printf("aes128gcm (RFC 8188 2.2, 2.3, 3.1)\n");
    printf("  salt = header salt %s, IKM = key %s\n", hex(salt).c_str(), hex(ikm).c_str());

    const parts cek_info = {{"text", str_bytes(cek_label)}, {"0x00", {0x00}}};
    const parts nonce_info = {{"text", str_bytes(nonce_label)}, {"0x00", {0x00}}};
    const bytes prk = hkdf_extract(sha, salt, ikm);
    show("PRK", prk, from_base64url(match1(ex, R"(PRK = (\S+))")));
    show("CEK", expand(prk, join(cek_info), 16), from_base64url(match1(ex, R"(CEK = (\S+))")));
    show("NONCE (SEQ 0)", expand(prk, join(nonce_info), 12), from_base64url(match1(ex, R"(NONCE = (\S+))")));
    printf("  cek_info (%zu bytes) = \"%s\" || 0x00:\n", join(cek_info).size(), cek_label.c_str());
    show_parts(cek_info);
    printf("  nonce_info (%zu bytes) = %s\n", join(nonce_info).size(), hex(join(nonce_info)).c_str());
}

int main(int argc, char** argv) {
    if (argc != 4) {
        fprintf(stderr, "usage: %s rfc9001.txt rfc9180.txt rfc8188.txt\n", argv[0]);
        return 1;
    }
    quic(read_lines(argv[1]));
    printf("\n");
    hpke(read_lines(argv[2]));
    printf("\n");
    aes128gcm(read_lines(argv[3]));
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s https://www.rfc-editor.org/rfc/rfc9001.txt -o rfc9001.txt
curl -s https://www.rfc-editor.org/rfc/rfc9180.txt -o rfc9180.txt
curl -s https://www.rfc-editor.org/rfc/rfc8188.txt -o rfc8188.txt
g++ -std=c++17 -O2 -Wall -Wextra protocols.cpp -o protocols -lcrypto
./protocols rfc9001.txt rfc9180.txt rfc8188.txt
# -> QUIC v1 Initial (RFC 9001 5.2, A.1)
# ->   salt = initial_salt 38762cf7f55934b34d179ae6a4c80cadccbb7f0a, IKM = client DCID 8394c8f03e515708
# ->   initial_secret           7db5df06e7a69e43...  match RFC yes
# ->   client_initial_secret    c00cf151ca5be075...  match RFC yes
# ->   client key               1f369613dd76d546...  match RFC yes
# ->   client iv                fa044b2f42a3fd3b...  match RFC yes
# ->   client hp                9f50449e04a0e810...  match RFC yes
# ->   server_initial_secret    3c199828fd139efd...  match RFC yes
# ->   server key               cf3a5331653c364c...  match RFC yes
# ->   server iv                0ac1493ca1905853...  match RFC yes
# ->   server hp                c206b8d9b9f0f376...  match RFC yes
# ->   info client in  00200f746c73313320636c69656e7420696e00   match RFC yes
# ->   info server in  00200f746c7331332073657276657220696e00   match RFC yes
# ->   info quic key   00100e746c7331332071756963206b657900     match RFC yes
# ->   info quic iv    000c0d746c733133207175696320697600       match RFC yes
# ->   info quic hp    00100d746c733133207175696320687000       match RFC yes
# ->   info of "client in" = HkdfLabel:
# ->     length                 0020
# ->     label length           0f
# ->     "tls13 client in"      746c73313320636c69656e7420696e
# ->     context length         00
# ->
# -> HPKE base mode (RFC 9180 4, 4.1, 5.1, A.1.1)
# ->   kem_id 0x0020, kdf_id 0x0001, aead_id 0x0001
# ->   labeled_ikm of eae_prk (51 bytes), salt empty:
# ->     "HPKE-v1"              48504b452d7631
# ->     suite_id               4b454d0020
# ->     label "eae_prk"        6561655f70726b
# ->     ikm = dh               b3b5c19eab3f088ac18f23f774ff6414ba4fde45404d10085efc3e4dc9c72e35
# ->   shared_secret            fe0e18c9f024ce43...  match RFC yes
# ->   key_schedule_context     00725611c9d98c07...  match RFC yes
# ->   labeled_ikm of secret = 48504b452d763148504b45002000010001736563726574 (salt shared_secret)
# ->   secret                   12fff91991e93b48...  match RFC yes
# ->   key                      4531685d41d65f03...  match RFC yes
# ->   base_nonce               56d890e5accaaf01...  match RFC yes
# ->   exporter_secret          45ff1c2e220db587...  match RFC yes
# ->   labeled_info of key (87 bytes):
# ->     I2OSP(L, 2)            0010
# ->     "HPKE-v1"              48504b452d7631
# ->     suite_id               48504b45002000010001
# ->     label "key"            6b6579
# ->     info: mode             00
# ->     info: psk_id_hash      725611c9d98c07c03f60095cd32d400d8347d45ed67097bbad50fc56da742d07
# ->     info: info_hash        cb6cffde367bb0565ba28bb02c90744a20f5ef37f30523526106f637abb05449
# ->   aead_id 0x0002: key (32 bytes) a2863277956ec56c...  AES-128 key is its prefix: no
# ->
# -> aes128gcm (RFC 8188 2.2, 2.3, 3.1)
# ->   salt = header salt 23506cc6d16db65bf7bbf3a8f78c679b, IKM = key caa76567eb587a67e88129afed6b393d
# ->   PRK                      cf2787e6986c22c8...  match RFC yes
# ->   CEK                      ff09e2cad07ea1fb...  match RFC yes
# ->   NONCE (SEQ 0)            05cb3c82421128b2...  match RFC yes
# ->   cek_info (28 bytes) = "Content-Encoding: aes128gcm" || 0x00:
# ->     text                   436f6e74656e742d456e636f64696e673a2061657331323867636d
# ->     0x00                   00
# ->   nonce_info (24 bytes) = 436f6e74656e742d456e636f64696e673a206e6f6e636500
```

</details>

- **23 giá trị khớp RFC.** QUIC có 9 secret, khóa, IV và khóa header protection, cùng 5 chuỗi `info` mà RFC in sẵn. HPKE có 6 giá trị, aes128gcm có 3.
- **`info` của `client in` dài 19 byte**: độ dài `0020`, độ dài nhãn `0f`, 15 byte `tls13 client in`, độ dài context `00`.
- **`labeled_info` của khóa HPKE dài 87 byte**: $2 + 7 + 10 + 3 + 65$. 65 byte cuối là key_schedule_context, gồm mode 1 byte và hai bản băm 32 byte.
- **Lần Extract tính `secret` nhận bí mật qua salt.** [RFC 9180 mục 5.1](https://www.rfc-editor.org/rfc/rfc9180#section-5.1) tính `secret` bằng LabeledExtract với salt là shared_secret và đối số `ikm` là psk. Ở chế độ base, psk rỗng, nên IKM chỉ gồm `HPKE-v1`, suite_id và nhãn `secret`, tổng 23 byte công khai. Cách đặt này ngược với vai trò thường gặp ở bảng mục 2 nhưng vẫn đúng. shared_secret là đầu ra của KEM, tính bằng LabeledExtract rồi LabeledExpand trên bí mật DH ([RFC 9180 mục 4.1](https://www.rfc-editor.org/rfc/rfc9180#section-4.1)), nên đã là khóa giả ngẫu nhiên đều. HMAC với một khóa như vậy là PRF, đúng tính chất mà Expand dựa vào (mục 2), nên `secret` vẫn bí mật dù message công khai. RFC 5869 cũng cho phép salt bí mật (mục 3.1). Ở chế độ PSK, psk nằm ở IKM, và theo [RFC 9180 mục 9.1.2](https://www.rfc-editor.org/rfc/rfc9180#section-9.1.2) nó chỉ thêm vật liệu khóa vào key schedule.
- **Đổi aead_id sang AES-256-GCM cho khóa 32 byte không liên quan tới khóa 16 byte.** suite_id và $L$ trong `labeled_info` đều đổi. RFC không có ca kiểm thử cho bộ này, nên dòng đó chỉ là giá trị tính ra, không có gì để so.
- **`cek_info` dài 28 byte**: 27 byte ASCII và byte `00`. Khóa chỉ cần 16 byte, tức một khối, nên [RFC 8188 mục 2.2](https://www.rfc-editor.org/rfc/rfc8188#section-2.2) viết CEK là 16 byte đầu của một lần HMAC. Chương trình dùng HKDF-Expand đầy đủ với $L = 16$ và ra cùng kết quả.

## 7. Dùng sai

### 7.1. Đổi chỗ salt và IKM

Đổi chỗ salt và IKM không gây lỗi nào ở KDF. Kết quả vẫn là 32 byte trông ngẫu nhiên, chỉ khác giá trị đúng, và lỗi chỉ lộ ra khi bên kia giải mã. Chương trình dưới đây cho thấy điều đó, cùng hai cách dùng sai ở mục 7.2 và 7.3. Phần M1 tính PRK của A.1 với salt và IKM đổi chỗ, bằng `code/hkdf.hpp` và bằng OpenSSL với hai tham số `key` và `salt` đổi chỗ. Rồi một bên gửi sinh khóa AES-128-GCM đúng cách, mã hóa một message, và một bên nhận sinh khóa với hai đối số đổi chỗ.

<details>
<summary>Code</summary>

```cpp
// Three ways to misuse HKDF that no API rejects: salt and IKM swapped, the
// same info for two keys, and info built by plain concatenation. Each case
// shows the wrong and the fixed call side by side; the swapped arguments
// are then made visible as an AES-128-GCM tag failure, and OpenSSL's
// several INFO parameters are shown to concatenate without boundaries. Every value from
// code/hkdf.hpp is also derived with OpenSSL's EVP_KDF "HKDF".
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra misuse.cpp -o misuse -lcrypto && ./misuse
#include "../../hash/sha/sha256/code/sha256.hpp"
#include "code/hkdf.hpp"

#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/params.h>

#include <algorithm>
#include <cstdio>
#include <string>

bytes seq(std::uint8_t first, std::size_t n) {
    bytes b(n);
    for (std::size_t i = 0; i < n; ++i)
        b[i] = static_cast<std::uint8_t>(first + i);
    return b;
}

bytes str_bytes(const std::string& s) { return bytes(s.begin(), s.end()); }

bytes cat(bytes a, const bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

// One length byte, then the field.
bytes field(const std::string& s) { return cat({static_cast<std::uint8_t>(s.size())}, str_bytes(s)); }

// The first n bytes in hex.
std::string hex(const bytes& b, std::size_t n = 8) {
    std::string s;
    char buf[3];
    for (std::size_t i = 0; i < b.size() && i < n; ++i) {
        std::snprintf(buf, sizeof buf, "%02x", b[i]);
        s += buf;
    }
    return s;
}

const char* yes_no(bool ok) { return ok ? "yes" : "no"; }

// Print and empty OpenSSL's error queue.
void print_errors() {
    const char *file, *func, *data;
    int line, flags;
    bool any = false;
    while (unsigned long e = ERR_get_error_all(&file, &line, &func, &data, &flags)) {
        std::printf("      queue: %s: %s (%s:%d)\n", ERR_lib_error_string(e), ERR_reason_error_string(e),
                    file, line);
        any = true;
    }
    if (!any)
        std::printf("      queue: (empty)\n");
}

struct ossl_result {
    int ret;
    bytes out;
};

// OpenSSL's HKDF in mode EXTRACT_ONLY, EXPAND_ONLY or EXTRACT_AND_EXPAND.
// The error queue is left for the caller.
ossl_result ossl_hkdf(const char* mode, const bytes& key, const bytes& salt, const bytes& info, std::size_t len) {
    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "HKDF", nullptr);
    EVP_KDF_CTX* ctx = EVP_KDF_CTX_new(kdf);
    const OSSL_PARAM params[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_MODE, const_cast<char*>(mode), 0),
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, const_cast<char*>("SHA256"), 0),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, const_cast<std::uint8_t*>(key.data()), key.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, const_cast<std::uint8_t*>(salt.data()), salt.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, const_cast<std::uint8_t*>(info.data()), info.size()),
        OSSL_PARAM_construct_end()};
    ERR_clear_error();
    ossl_result r;
    r.out.resize(len);
    r.ret = EVP_KDF_derive(ctx, r.out.data(), len, params);
    EVP_KDF_CTX_free(ctx);
    EVP_KDF_free(kdf);
    return r;
}

// OpenSSL's HKDF EXPAND_ONLY with one OSSL_KDF_PARAM_INFO entry per part.
bytes ossl_hkdf_infos(const bytes& prk, const std::vector<bytes>& parts, std::size_t len) {
    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "HKDF", nullptr);
    EVP_KDF_CTX* ctx = EVP_KDF_CTX_new(kdf);
    std::vector<OSSL_PARAM> params = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_MODE, const_cast<char*>("EXPAND_ONLY"), 0),
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, const_cast<char*>("SHA256"), 0),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, const_cast<std::uint8_t*>(prk.data()), prk.size())};
    for (const bytes& part : parts)
        params.push_back(
            OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, const_cast<std::uint8_t*>(part.data()), part.size()));
    params.push_back(OSSL_PARAM_construct_end());
    bytes out(len);
    if (EVP_KDF_derive(ctx, out.data(), out.size(), params.data()) != 1)
        out.clear();
    EVP_KDF_CTX_free(ctx);
    EVP_KDF_free(kdf);
    return out;
}

const hkdf_hash h256 = hkdf_hash_of<sha256>();

// RFC 5869 A.1.
const bytes ikm = bytes(22, 0x0b);
const bytes salt = seq(0x00, 13);
const bytes info = seq(0xf0, 10);

// Expand with this code and with OpenSSL; *agree turns false when they differ.
bytes expand_both(const bytes& prk, const bytes& in, std::size_t len, bool* agree) {
    const bytes okm = *hkdf_expand(h256, prk, in, len);
    if (ossl_hkdf("EXPAND_ONLY", prk, {}, in, len).out != okm)
        *agree = false;
    return okm;
}

const bytes iv = seq(0x00, 12);

bytes gcm_encrypt(const bytes& key, const bytes& plain, bytes* tag) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    bytes out(plain.size());
    int n = 0;
    EVP_EncryptInit_ex(ctx, EVP_aes_128_gcm(), nullptr, key.data(), iv.data());
    EVP_EncryptUpdate(ctx, out.data(), &n, plain.data(), static_cast<int>(plain.size()));
    EVP_EncryptFinal_ex(ctx, out.data() + n, &n);
    tag->resize(16);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16, tag->data());
    EVP_CIPHER_CTX_free(ctx);
    return out;
}

// Returns what EVP_DecryptFinal_ex returns; *plain gets the decrypted bytes.
int gcm_decrypt(const bytes& key, const bytes& ct, bytes tag, bytes* plain) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    plain->resize(ct.size());
    int n = 0;
    EVP_DecryptInit_ex(ctx, EVP_aes_128_gcm(), nullptr, key.data(), iv.data());
    EVP_DecryptUpdate(ctx, plain->data(), &n, ct.data(), static_cast<int>(ct.size()));
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16, tag.data());
    ERR_clear_error();
    const int ret = EVP_DecryptFinal_ex(ctx, plain->data() + n, &n);
    EVP_CIPHER_CTX_free(ctx);
    return ret;
}

void m1_swapped() {
    std::printf("== M1 salt and IKM swapped, A.1 inputs (salt 13 bytes, IKM 22 x 0b)\n");
    const bytes prk = hkdf_extract(h256, salt, ikm);
    const bytes swapped = hkdf_extract(h256, ikm, salt);
    std::printf("  correct PRK = HMAC(salt, IKM) %s...\n", hex(prk).c_str());
    std::printf("  swapped PRK = HMAC(IKM, salt) %s...\n", hex(swapped).c_str());
    const ossl_result o = ossl_hkdf("EXTRACT_ONLY", salt, ikm, {}, 32);
    std::printf("  OpenSSL with KEY = salt, SALT = IKM: returns %d, = swapped PRK: %s\n", o.ret,
                yes_no(o.out == swapped));
    print_errors();

    const bytes label = str_bytes("key");
    const bytes plain = str_bytes("attack at dawn");
    bool agree = true;
    const bytes k_send = expand_both(prk, label, 16, &agree);
    const bytes k_bad = expand_both(swapped, label, 16, &agree);
    agree = agree && ossl_hkdf("EXTRACT_AND_EXPAND", ikm, salt, label, 16).out == k_send &&
            ossl_hkdf("EXTRACT_AND_EXPAND", salt, ikm, label, 16).out == k_bad;
    std::printf("  AES-128-GCM key, info \"key\", L 16: sender %s, swapped receiver %s, OpenSSL agrees: %s\n",
                hex(k_send, 16).c_str(), hex(k_bad, 16).c_str(), yes_no(agree));
    bytes tag;
    const bytes ct = gcm_encrypt(k_send, plain, &tag);
    std::printf("  sender: \"%s\" -> ct %s, tag %s\n", std::string(plain.begin(), plain.end()).c_str(),
                hex(ct, 16).c_str(), hex(tag, 16).c_str());
    for (const bytes* k : {&k_bad, &k_send}) {
        bytes out;
        const int ret = gcm_decrypt(*k, ct, tag, &out);
        std::printf("  receiver with the %s key: EVP_DecryptFinal_ex returns %d", k == &k_bad ? "swapped" : "correct",
                    ret);
        if (ret == 1)
            std::printf(", plaintext \"%s\"", std::string(out.begin(), out.end()).c_str());
        std::printf("\n");
        print_errors();
    }
}

void m2_same_info() {
    std::printf("== M2 the same info for two keys, PRK of A.1\n");
    const bytes prk = hkdf_extract(h256, salt, ikm);
    const bytes enc = str_bytes("enc"), mac = str_bytes("mac");
    bool agree = true;
    const bytes k16 = expand_both(prk, enc, 16, &agree), k32 = expand_both(prk, enc, 32, &agree);
    std::printf("  info \"enc\": AES-128 key %s\n", hex(k16, 16).c_str());
    std::printf("               AES-256 key %s\n", hex(k32, 32).c_str());
    std::printf("               AES-128 key = first half of AES-256 key: %s\n",
                yes_no(std::equal(k16.begin(), k16.end(), k32.begin())));
    const bytes k_enc = expand_both(prk, enc, 32, &agree), k_mac = expand_both(prk, enc, 32, &agree);
    std::printf("  info \"enc\" for both: enc key %s..., MAC key %s..., identical: %s\n", hex(k_enc).c_str(),
                hex(k_mac).c_str(), yes_no(k_enc == k_mac));
    const bytes f_mac = expand_both(prk, mac, 32, &agree);
    std::printf("  fix, info \"enc\" / \"mac\": enc key %s..., MAC key %s..., identical: %s\n", hex(k_enc).c_str(),
                hex(f_mac).c_str(), yes_no(k_enc == f_mac));
    const bytes i16 = cat({0x00, 0x10}, enc), i32 = cat({0x00, 0x20}, enc);
    const bytes f16 = expand_both(prk, i16, 16, &agree), f32 = expand_both(prk, i32, 32, &agree);
    std::printf("  fix, L in info (%s / %s): AES-128 %s..., AES-256 %s..., first half: %s\n", hex(i16).c_str(),
                hex(i32).c_str(), hex(f16).c_str(), hex(f32).c_str(),
                yes_no(std::equal(f16.begin(), f16.end(), f32.begin())));
    std::printf("  OpenSSL agrees on all M2 keys: %s\n", yes_no(agree));
}

void m3_concat() {
    std::printf("== M3 info = label || context, PRK of A.1, L 32\n");
    const bytes prk = hkdf_extract(h256, salt, ikm);
    bool agree = true;
    const bytes a = cat(str_bytes("key"), str_bytes("abc")), b = cat(str_bytes("keya"), str_bytes("bc"));
    const bytes oa = expand_both(prk, a, 32, &agree), ob = expand_both(prk, b, 32, &agree);
    std::printf("  plain            (\"key\", \"abc\") info %-16s OKM %s...\n", hex(a, 16).c_str(), hex(oa).c_str());
    std::printf("                   (\"keya\", \"bc\") info %-16s OKM %s...  same OKM: %s\n", hex(b, 16).c_str(),
                hex(ob).c_str(), yes_no(oa == ob));
    const bytes pa = cat(field("key"), field("abc")), pb = cat(field("keya"), field("bc"));
    const bytes opa = expand_both(prk, pa, 32, &agree), opb = expand_both(prk, pb, 32, &agree);
    std::printf("  length-prefixed  (\"key\", \"abc\") info %-16s OKM %s...\n", hex(pa, 16).c_str(),
                hex(opa).c_str());
    std::printf("                   (\"keya\", \"bc\") info %-16s OKM %s...  same OKM: %s\n", hex(pb, 16).c_str(),
                hex(opb).c_str(), yes_no(opa == opb));
    std::printf("  OpenSSL agrees on all M3 OKMs: %s\n", yes_no(agree));
    const bytes one = ossl_hkdf_infos(prk, {str_bytes("keyabc")}, 32);
    const bytes two = ossl_hkdf_infos(prk, {str_bytes("key"), str_bytes("abc")}, 32);
    const bytes two_b = ossl_hkdf_infos(prk, {str_bytes("keya"), str_bytes("bc")}, 32);
    std::printf("  OpenSSL INFO params (\"key\",\"abc\") %s..., (\"keyabc\") %s..., (\"keya\",\"bc\") %s..., "
                "all = plain OKM: %s\n",
                hex(two).c_str(), hex(one).c_str(), hex(two_b).c_str(), yes_no(one == oa && two == oa && two_b == oa));
}

int main() {
    m1_swapped();
    m2_same_info();
    m3_concat();
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra misuse.cpp -o misuse -lcrypto && ./misuse
# -> == M1 salt and IKM swapped, A.1 inputs (salt 13 bytes, IKM 22 x 0b)
# ->   correct PRK = HMAC(salt, IKM) 077709362c2e32df...
# ->   swapped PRK = HMAC(IKM, salt) 5b88c5bf03ab7cd3...
# ->   OpenSSL with KEY = salt, SALT = IKM: returns 1, = swapped PRK: yes
# ->       queue: (empty)
# ->   AES-128-GCM key, info "key", L 16: sender 61222c33c932d703e6fe960de76a3883, swapped receiver 31cca3a8676c9a2babfdb3e69bee9be7, OpenSSL agrees: yes
# ->   sender: "attack at dawn" -> ct 74c9f85b9ebf9f406a7ffde42430, tag 8b6e108ad7d2d2bcec88fc31bdf62b3f
# ->   receiver with the swapped key: EVP_DecryptFinal_ex returns 0
# ->       queue: (empty)
# ->   receiver with the correct key: EVP_DecryptFinal_ex returns 1, plaintext "attack at dawn"
# ->       queue: (empty)
# -> == M2 the same info for two keys, PRK of A.1
# ->   info "enc": AES-128 key 82db9b38f2dcbf791c325f68d163fa6b
# ->                AES-256 key 82db9b38f2dcbf791c325f68d163fa6b64f45aac14747f7f3bbcc80b19c91a8f
# ->                AES-128 key = first half of AES-256 key: yes
# ->   info "enc" for both: enc key 82db9b38f2dcbf79..., MAC key 82db9b38f2dcbf79..., identical: yes
# ->   fix, info "enc" / "mac": enc key 82db9b38f2dcbf79..., MAC key 4e3cb41f6fb908cd..., identical: no
# ->   fix, L in info (0010656e63 / 0020656e63): AES-128 5abdf4ee24607a05..., AES-256 36658bd03cba2a9f..., first half: no
# ->   OpenSSL agrees on all M2 keys: yes
# -> == M3 info = label || context, PRK of A.1, L 32
# ->   plain            ("key", "abc") info 6b6579616263     OKM c7b83c7212566a6a...
# ->                    ("keya", "bc") info 6b6579616263     OKM c7b83c7212566a6a...  same OKM: yes
# ->   length-prefixed  ("key", "abc") info 036b657903616263 OKM 6d1215af0a8c50b2...
# ->                    ("keya", "bc") info 046b657961026263 OKM 801a2534c717b02b...  same OKM: no
# ->   OpenSSL agrees on all M3 OKMs: yes
# ->   OpenSSL INFO params ("key","abc") c7b83c7212566a6a..., ("keyabc") c7b83c7212566a6a..., ("keya","bc") c7b83c7212566a6a..., all = plain OKM: yes
```

</details>

- **OpenSSL nhận hai tham số đổi chỗ, trả về 1 và để hàng đợi lỗi rỗng.** PRK sai `5b88c5bf...` trùng với bản tính của `code/hkdf.hpp`. KDF không có cách nào biết hai tham số bị đổi chỗ.
- **Lỗi lộ ra ở bước giải mã.** Bên nhận có khóa `31cca3a8...` thay vì `61222c33...`, và `EVP_DecryptFinal_ex()` trả về 0 vì tag sai ([aes-gcm.md](../../encryption/aes-gcm/aes-gcm.md) mục 7.2). Hàng đợi lỗi vẫn rỗng, nên log chỉ thấy một message hỏng, không thấy lỗi dẫn xuất khóa.

Lỗi này dễ mắc vì thứ tự đối số mỗi nơi một kiểu. RFC viết $\mathrm{HKDF\text{-}Extract}(\mathrm{salt}, \mathrm{IKM})$, salt trước. `hkdf.Extract` của Go nhận `secret` trước `salt` ([hkdf.go dòng 21-27](https://github.com/golang/go/blob/go1.24.0/src/crypto/hkdf/hkdf.go#L21-L27)). `crypto.hkdf` của Node.js nhận `ikm` trước `salt` ([Node.js v22 crypto.hkdf](https://nodejs.org/docs/latest-v22.x/api/crypto.html#cryptohkdfdigest-ikm-salt-info-keylen-callback)). OpenSSL gọi IKM là `key`, trong khi khóa của HMAC ở bước Extract lại là salt. Chính RFC 5869 cũng ghi riêng rằng ở bước Extract, IKM là message của HMAC, không phải khóa ([RFC 5869 mục 2.1](https://www.rfc-editor.org/rfc/rfc5869#section-2.1)). Sơ đồ key schedule của TLS 1.3 vẽ salt đi vào HKDF-Extract từ trên và IKM từ bên trái ([RFC 9846 mục 7.1](https://www.rfc-editor.org/rfc/rfc9846#section-7.1)). Vì vậy secret đứng trên ô Extract là salt, còn bí mật đi vào từ bên trái, như PSK hay bí mật (EC)DHE, là IKM ([key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md) mục 3).

Đổi chỗ còn đặt bí mật Diffie-Hellman vào vị trí khóa HMAC. RFC 5869 mục 3.3 tránh đúng việc này ở Expand, vì giá trị đó không phải chuỗi ngẫu nhiên đều (mục 3.4). Ca A.1 bắt được lỗi ngay, vì PRK đổi hẳn.

### 7.2. Cùng info cho hai khóa

Cùng PRK và cùng `info` thì khóa ngắn là tiền tố của khóa dài (mục 4.3). Phần M2 của Output ở mục 7.1 dựng hai tình huống thật, mỗi tình huống gọi Expand hai lần với cùng `info`:

- **Khóa AES-128 và khóa AES-256 cùng `info` `enc`.** Khóa AES-128 `82db9b38...63fa6b` đúng là 16 byte đầu của khóa AES-256. Lộ khóa 16 byte là lộ nửa khóa 32 byte.
- **Khóa mã hóa và khóa MAC cùng `info`, cùng 32 byte.** Hai khóa giống hệt nhau, nên một khóa dùng cho hai thuật toán.

Cách chặn là mỗi khóa một `info` riêng, như `enc` và `mac`, hay đưa $L$ vào `info`. Dòng thứ hai của phần sửa dùng `info` `0010656e63` và `0020656e63`, tức $L$ 2 byte nối `enc`, và hai khóa không còn liên quan. Cách thứ ba, như IKEv2 ở mục 6, là gọi Expand một lần cho tổng độ dài rồi cắt OKM thành các đoạn liền nhau, theo thứ tự và độ dài cố định. Khi đó mọi khóa dùng chung một `info` nhưng không đoạn nào chồng lên đoạn nào.

### 7.3. Ghép info không có ranh giới

`info` ghép từ nhiều trường mà không có ranh giới thì hai bộ trường khác nhau có thể cho cùng chuỗi byte. Phần M3 của Output ở mục 7.1 ghép nhãn và context: (`key`, `abc`) và (`keya`, `bc`) cùng thành `6b6579616263`, nên cùng OKM `c7b83c72...`. Đặt một byte độ dài trước mỗi trường thì hai `info` thành `036b657903616263` và `046b657961026263`, và hai OKM khác nhau.

HkdfLabel của TLS 1.3 làm đúng như vậy: nhãn và context là hai trường, mỗi trường có byte độ dài riêng ([RFC 9846 mục 7.1](https://www.rfc-editor.org/rfc/rfc9846#section-7.1)). HPKE chọn các giá trị suite_id sao cho không giá trị nào là tiền tố của giá trị khác ([RFC 9180 mục 9.6](https://www.rfc-editor.org/rfc/rfc9180#section-9.6)). Dòng cuối của M3 cho thấy API của OpenSSL tự ghép không ranh giới: hai tham số `info` là `key` và `abc` cho cùng OKM với một tham số `keyabc` (mục 4.4).

### 7.4. HKDF trên mật khẩu

Mật khẩu có ít entropy, và Extract chỉ cô đặc được entropy sẵn có, không tăng được nó ([RFC 5869 mục 4](https://www.rfc-editor.org/rfc/rfc5869#section-4)). KDF cho mật khẩu chống đoán bằng hai thứ: salt, và phép tính cố ý chậm. HKDF có salt nhưng không có phần làm chậm, nên RFC 5869 khuyên xem xét PBKDF2 của PKCS #5. PBKDF2 lặp HMAC $c$ lần cho mỗi khối đầu ra, nên giá một lần đoán tăng theo $c$ ([RFC 8018 mục 5.2](https://www.rfc-editor.org/rfc/rfc8018#section-5.2)). [RFC 8018 mục 4.2](https://www.rfc-editor.org/rfc/rfc8018#section-4.2) khuyến nghị $c$ ít nhất 1000, còn OWASP khuyến nghị 600 000 lần với PBKDF2-HMAC-SHA256 ([OWASP Password Storage Cheat Sheet](https://cheatsheetseries.owasp.org/cheatsheets/Password_Storage_Cheat_Sheet.html#pbkdf2)).

Chương trình dưới đây đo giá một lần đoán của kẻ tấn công. Mỗi lần đoán dẫn xuất khóa 32 byte từ một mật khẩu 8 ký tự và salt 16 byte, bằng HKDF-SHA256 hay bằng `PKCS5_PBKDF2_HMAC()` với $c$ bằng 1000 và 600 000. HKDF dùng lại một `EVP_KDF_CTX` cho mọi lần gọi, cách rẻ nhất qua API này. Thời gian là nano giây theo đồng hồ `CLOCK_MONOTONIC`. Cách đo theo [sha384.md](../../hash/sha/sha384/sha384.md) mục 8.3: chương trình được ghim vào CPU 2, một luồng của P-core, bằng `taskset`. Mỗi con số là trung vị (median) và khoảng min-max của 5 lần chạy, mỗi lần 10 đoạn ít nhất 50 ms. Xung nhịp của mỗi dòng đo bằng chuỗi lệnh `xor` của [sha256.md](../../hash/sha/sha256/sha256.md) mục 9.1. Hai dòng `/proc/loadavg` ghi tải của máy trước và sau khi đo. Chương trình còn đọc `/proc/stat` để in phần trăm thời gian bận của CPU 1, luồng cùng lõi với CPU 2, trong lúc đo.

<details>
<summary>Code</summary>

```cpp
// The attacker's cost per password guess when a key is derived from a
// password with HKDF-SHA256 and with PBKDF2-HMAC-SHA256 (OpenSSL 3.0.2).
// Every call derives 32 bytes from a new 8-character candidate password and
// the same 16-byte salt:
//   HKDF: EVP_KDF "HKDF", extract and expand, info "enc", one EVP_KDF_CTX
//     reused across calls; each call passes only the new password (key) to
//     EVP_KDF_derive(). This is the cheapest way through this API.
//   PBKDF2: PKCS5_PBKDF2_HMAC() with c = 1000 (RFC 8018 section 4.2) and
//     c = 600000 (OWASP Password Storage Cheat Sheet, PBKDF2-HMAC-SHA256).
// SHA-256 compressions per derivation, read from the OpenSSL 3.0.2 sources:
//   HKDF (providers/implementations/kdfs/hkdf.c): Extract (lines 404-424) is
//     HMAC with key = salt: 2 key blocks + 1 block for the 8-byte IKM + 1
//     outer = 4. Expand (lines 463-529) keys the HMAC with the PRK once (2)
//     and computes T(1) over "enc" | 0x01, 4 bytes: 1 inner + 1 outer = 2.
//     Total 8.
//   PBKDF2 (providers/implementations/kdfs/pbkdf2.c lines 314-352): the
//     password keys a template HMAC_CTX once (2). Each of the c iterations
//     copies the template and hashes salt | INT(1) (20 bytes) or the previous
//     32-byte U, 1 inner + 1 outer. Total 2 + 2c.
// Time is wall-clock nanoseconds per derivation from std::chrono::steady_clock
// (clock_gettime(CLOCK_MONOTONIC) in libstdc++). The timing loop is the one of
// sha384.md section 8.3 (median and min-max of 5 runs of 10 slices of at least
// 50 ms; a slice runs whole derivations, so a c = 600000 slice is one or two
// derivations). The xor-chain clock of sha256.md section 9.1 runs before and
// after each slice and gives the core clock of each run, printed per row.
// Outputs are first checked against HKDF and PBKDF2 built from one-shot HMAC().
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra password.cpp -o password -lcrypto
//   taskset -c 2 ./password

#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/kdf.h>
#include <sched.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;
using clk = std::chrono::steady_clock;
static double since(clk::time_point t0) { return std::chrono::duration<double>(clk::now() - t0).count(); }

static double hz() {
    const long iters = 1000000;
    long c = iters, x = 1, y = 3;
    const auto t0 = clk::now();
    asm volatile("1:\n\t.rept 8\n\txor %2, %1\n\t.endr\n\tdec %0\n\tjnz 1b" : "+r"(c), "+r"(x) : "r"(y));
    return 8.0 * iters / since(t0);
}

// Median, min and max over 5 runs of the nanoseconds per call, then median,
// min and max of the mean core clock (Hz) of each run.
template <class F>
static std::vector<double> measure(F f) {
    std::vector<double> runs, clocks;
    for (int run = 0; run < 5; ++run) {
        double secs = 0, cycles = 0, calls = 0;
        for (int slice = 0; slice < 10; ++slice) {
            const double f0 = hz();
            const auto t0 = clk::now();
            double s = 0;
            do {
                f();
                calls += 1;
                s = since(t0);
            } while (s < 0.05);
            secs += s;
            cycles += s * (f0 + hz()) / 2;
        }
        runs.push_back(1e9 * secs / calls);
        clocks.push_back(cycles / secs);
    }
    std::sort(runs.begin(), runs.end());
    std::sort(clocks.begin(), clocks.end());
    return {runs[2], runs[0], runs[4], clocks[2], clocks[0], clocks[4]};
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

// x with 3 significant digits.
static std::string sig3(double x) {
    const int digits = static_cast<int>(std::floor(std::log10(x)));
    const double p = std::pow(10.0, digits - 2);
    char buf[32];
    if (digits >= 2)
        std::snprintf(buf, sizeof buf, "%.0f", std::round(x / p) * p);
    else
        std::snprintf(buf, sizeof buf, "%.*f", 2 - digits, x);
    return buf;
}

static bytes hmac(const bytes& key, const bytes& msg) {
    unsigned char out[32];
    unsigned int len = 0;
    HMAC(EVP_sha256(), key.data(), key.size(), msg.data(), msg.size(), out, &len);
    return bytes(out, out + len);
}

// RFC 5869 section 2 for L = 32 (one block T(1)) with one-shot HMAC().
static bytes ref_hkdf(const bytes& salt, const bytes& ikm, const bytes& info) {
    bytes msg = info;
    msg.push_back(1);
    return hmac(hmac(salt, ikm), msg);
}

// RFC 8018 section 5.2 for dkLen = 32 (one block T_1) with one-shot HMAC().
static bytes ref_pbkdf2(const bytes& pass, const bytes& salt, int c) {
    bytes u = salt;
    u.insert(u.end(), {0, 0, 0, 1});
    u = hmac(pass, u);
    bytes t = u;
    for (int j = 1; j < c; ++j) {
        u = hmac(pass, u);
        for (size_t k = 0; k < t.size(); ++k)
            t[k] ^= u[k];
    }
    return t;
}

// The next 8-character candidate, a to z in every position.
static void next(unsigned char* pw) {
    for (int i = 7; i >= 0; --i) {
        if (pw[i] != 'z') {
            ++pw[i];
            return;
        }
        pw[i] = 'a';
    }
}

struct row {
    const char* what;
    std::vector<double> ns;
    double comp;
};

int main() {
    long t0 = 0, t1 = 0;
    const long b0 = busy_jiffies(1, &t0);
    const bytes salt(16, 0x73), info = {'e', 'n', 'c'};
    unsigned char pw[8] = {'a', 'a', 'a', 'a', 'a', 'a', 'a', 'a'};
    unsigned char out[32];
    const int owasp = 600000;

    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "HKDF", nullptr);
    EVP_KDF_CTX* ctx = EVP_KDF_CTX_new(kdf);
    char digest[] = "SHA2-256";
    int mode = EVP_KDF_HKDF_MODE_EXTRACT_AND_EXPAND;
    OSSL_PARAM setup[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, digest, 0),
        OSSL_PARAM_construct_int(OSSL_KDF_PARAM_MODE, &mode),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, const_cast<unsigned char*>(salt.data()), salt.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, const_cast<unsigned char*>(info.data()), info.size()),
        OSSL_PARAM_construct_end()};
    EVP_KDF_CTX_set_params(ctx, setup);
    OSSL_PARAM key[] = {OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, pw, sizeof pw),
                        OSSL_PARAM_construct_end()};

    auto hkdf = [&] {
        next(pw);
        EVP_KDF_derive(ctx, out, sizeof out, key);
    };
    auto pbkdf2 = [&](int c) {
        return [&, c] {
            next(pw);
            PKCS5_PBKDF2_HMAC(reinterpret_cast<const char*>(pw), sizeof pw, salt.data(), salt.size(), c,
                              EVP_sha256(), sizeof out, out);
        };
    };

    hkdf();
    bool same = bytes(out, out + 32) == ref_hkdf(salt, bytes(pw, pw + 8), info);
    pbkdf2(1000)();
    same = same && bytes(out, out + 32) == ref_pbkdf2(bytes(pw, pw + 8), salt, 1000);
    std::printf("HKDF and PBKDF2 (c 1000) outputs equal the one-shot HMAC() builds: %s\n", same ? "yes" : "no");

    std::vector<row> rows;
    rows.push_back({"HKDF-SHA256, reused EVP_KDF_CTX", measure(hkdf), 8});
    rows.push_back({"PBKDF2-HMAC-SHA256, c 1000", measure(pbkdf2(1000)), 2 + 2.0 * 1000});
    rows.push_back({"PBKDF2-HMAC-SHA256, c 600000", measure(pbkdf2(owasp)), 2 + 2.0 * owasp});
    const long b1 = busy_jiffies(1, &t1);

    std::printf("one core, 32-byte key from an 8-character password, 3 significant digits\n");
    std::printf("%-30s %10s %21s %10s %10s %8s %10s\n", "ns per derivation", "median", "(min-max)", "per second",
                "ns / HKDF", "compr", "compr/HKDF");
    const double base = rows[0].ns[0];
    for (const row& r : rows) {
        const std::string range = "(" + sig3(r.ns[1]) + "-" + sig3(r.ns[2]) + ")";
        std::printf("%-30s %10s %21s %10s %10s %8.0f %10s\n", r.what, sig3(r.ns[0]).c_str(), range.c_str(),
                    sig3(1e9 / r.ns[0]).c_str(), sig3(r.ns[0] / base).c_str(), r.comp,
                    sig3(r.comp / rows[0].comp).c_str());
    }
    std::printf("compressions per derivation: HKDF 4 + 4 = 8, PBKDF2 2 + 2c\n");
    std::printf("time for 1e9 candidates on one core (1e9 * ns per derivation):\n");
    for (const row& r : rows) {
        const double secs = r.ns[0];
        const double hours = secs / 3600;
        const double years = secs / (365.25 * 24 * 3600);
        if (years < 1)
            std::printf("  %-31s %10s s = %s hours\n", r.what, sig3(secs).c_str(), sig3(hours).c_str());
        else
            std::printf("  %-31s %10s s = %s years\n", r.what, sig3(secs).c_str(), sig3(years).c_str());
    }
    std::printf("xor-chain clock of the 5 runs, GHz, median (min-max):\n");
    for (const row& r : rows)
        std::printf("  %-31s %.2f (%.2f-%.2f)\n", r.what, r.ns[3] / 1e9, r.ns[4] / 1e9, r.ns[5] / 1e9);
    const double iter_ns = rows[2].ns[0] / owasp, ghz = rows[2].ns[3] / 1e9;
    std::printf("PBKDF2 c 600000 per iteration: %s ns = %s cycles at that row's %.2f GHz\n", sig3(iter_ns).c_str(),
                sig3(iter_ns * ghz).c_str(), ghz);
    std::printf("cpu %d, cpu 1 busy %.0f%%\n", sched_getcpu(), 100.0 * (b1 - b0) / std::max(1L, t1 - t0));

    EVP_KDF_CTX_free(ctx);
    EVP_KDF_free(kdf);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra password.cpp -o password -lcrypto
cut -d' ' -f1-3 /proc/loadavg
# -> 3.46 3.06 3.35
taskset -c 2 ./password
# -> HKDF and PBKDF2 (c 1000) outputs equal the one-shot HMAC() builds: yes
# -> one core, 32-byte key from an 8-character password, 3 significant digits
# -> ns per derivation                  median             (min-max) per second  ns / HKDF    compr compr/HKDF
# -> HKDF-SHA256, reused EVP_KDF_CTX       1570           (1560-1580)     638000       1.00        8       1.00
# -> PBKDF2-HMAC-SHA256, c 1000         194000       (193000-196000)       5160        124     2002        250
# -> PBKDF2-HMAC-SHA256, c 600000    116000000 (115000000-117000000)       8.65      73700  1200002     150000
# -> compressions per derivation: HKDF 4 + 4 = 8, PBKDF2 2 + 2c
# -> time for 1e9 candidates on one core (1e9 * ns per derivation):
# ->   HKDF-SHA256, reused EVP_KDF_CTX       1570 s = 0.436 hours
# ->   PBKDF2-HMAC-SHA256, c 1000          194000 s = 53.9 hours
# ->   PBKDF2-HMAC-SHA256, c 600000     116000000 s = 3.66 years
# -> xor-chain clock of the 5 runs, GHz, median (min-max):
# ->   HKDF-SHA256, reused EVP_KDF_CTX 4.49 (4.36-4.49)
# ->   PBKDF2-HMAC-SHA256, c 1000      4.47 (4.46-4.48)
# ->   PBKDF2-HMAC-SHA256, c 600000    4.44 (4.39-4.45)
# -> PBKDF2 c 600000 per iteration: 193 ns = 855 cycles at that row's 4.44 GHz
# -> cpu 2, cpu 1 busy 1%
cut -d' ' -f1-3 /proc/loadavg
# -> 3.43 3.07 3.35
```

</details>

- **HKDF cho phép thử 638 000 mật khẩu mỗi giây trên một lõi.** Một tỷ mật khẩu ứng viên tốn 0.436 giờ.
- **PBKDF2 với 600 000 lần lặp chậm hơn 73 700 lần.** Một lần đoán tốn 116 ms, và một tỷ ứng viên tốn 3.66 năm trên một lõi. Với 1000 lần lặp, một tỷ ứng viên tốn 53.9 giờ.
- **Cột `compr` đếm lần nén SHA-256 theo source.** HKDF tốn 8 lần nén: 4 cho Extract, 2 cho block khóa của PRK và 2 cho $T(1)$. PBKDF2 tốn $2 + 2c$ lần nén, vì OpenSSL nạp khóa mật khẩu vào HMAC một lần cho mọi lần lặp ([pbkdf2.c dòng 314-352](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/pbkdf2.c#L314-L352)).
- **Tỷ lệ thời gian, 73 700, chỉ bằng khoảng nửa tỷ lệ số lần nén, 150 000.** Lý do là tính trên mỗi lần nén, HKDF tốn khoảng gấp đôi số chu kỳ của PBKDF2. Một lần gọi HKDF tốn $1570\ \text{ns} \times 4.49\ \text{GHz} \approx 7050$ chu kỳ cho 8 lần nén, tức khoảng $7050 / 8 \approx 880$ chu kỳ mỗi lần nén. Một lần lặp PBKDF2 tốn 855 chu kỳ cho 2 lần nén, tức khoảng 430 chu kỳ mỗi lần nén. Phần lớn chu kỳ của HKDF nằm ngoài các lần nén. Mục 8 đo 137 chu kỳ một lần nén, nên 8 lần nén chỉ chiếm $8 \times 137 \approx 1100$ chu kỳ.
- **Con số chỉ đúng cho điều kiện đo.** Thời gian theo nano giây đổi theo xung nhịp, ở đây khoảng 4.4-4.5 GHz trên P-core. CPU 1, luồng cùng lõi với CPU 2, bận 1% trong lúc đo. Với bản cài không qua `EVP_KDF`, như bản cài trên GPU, thời gian một lần đoán gần bằng tổng giá các lần nén. Khi đó tỷ lệ giữa hai cách sẽ gần tỷ lệ số lần nén, 150 000 lần với $c$ bằng 600 000. Đây là suy luận từ số lần nén, lab không đo bản cài nào như vậy.

Với mật khẩu, dùng PBKDF2 với số lần lặp như trên, hay Argon2id, một hàm tốn nhiều bộ nhớ (memory-hard) ([RFC 9106 mục 1](https://www.rfc-editor.org/rfc/rfc9106#section-1)). Cơ chế của PBKDF2 và Argon2 sẽ có note riêng ở `security/kdf/pbkdf2/` và `security/kdf/argon2/`. Đầu ra của KDF cho mật khẩu đã là chuỗi giả ngẫu nhiên đều, nên HKDF-Expand chia được nó thành nhiều khóa mà không cần Extract (mục 3.4). Các khóa đó vẫn chỉ khó đoán bằng mật khẩu.

## 8. Chi phí

Chi phí của HKDF tính bằng số lần nén của hàm băm. Theo source OpenSSL 3.0.2, Extract là một lần HMAC qua `EVP_Q_mac()`: 2 block khóa, các block của IKM, rồi 1 lần nén ngoài ([hkdf.c dòng 404-422](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L404-L422)). Expand nạp PRK vào một `HMAC_CTX` một lần, tốn 2 lần nén cho hai block khóa ([hkdf.c dòng 487-491](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L487-L491)). Mỗi khối sau đó bắt đầu lại từ trạng thái đã lưu bằng `HMAC_Init_ex()` với khóa NULL ([dòng 493-513](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L493-L513)). Khi message $T(i-1) \,\|\, \mathrm{info} \,\|\, i$ cùng 9 byte padding vừa một block, tức `info` không quá 22 byte với SHA-256, mỗi khối tốn 1 lần nén trong và 1 lần nén ngoài. Vậy Expand tốn $2 + 2N$ lần nén.

Chương trình dưới đây đo số chu kỳ của KDF `HKDF` với SHA-256 ở ba mode, với các độ dài $L$ từ 16 tới 8160 byte. Mỗi dòng dùng một `EVP_KDF_CTX` đã đặt sẵn tham số, và chỉ đo `EVP_KDF_derive()`. Một dòng thêm cả fetch, tạo và hủy context ở mỗi lần gọi. Các dòng `e` đo giá một lần nén SHA-256 để quy đổi. Cách đo như ở mục 7.4, nhưng tính bằng chu kỳ CPU đo bằng chuỗi `xor`. Cột `compr` là số lần nén theo công thức trên, cột `worth` là số chu kỳ chia cho giá một lần nén.

<details>
<summary>Code</summary>

```cpp
// What one HKDF-SHA256 call of OpenSSL 3.0.2 costs, in CPU cycles per call,
// and how much of that is SHA-256 compressions. Rows:
//   e. one SHA-256 compression: a reused EVP_MD_CTX on 55 and 119 bytes
//      (1 and 2 blocks with padding), and 16 KiB per 64-byte block;
//   EVP_KDF "HKDF", digest SHA2-256, one EVP_KDF_CTX whose parameters are set
//   once, then only EVP_KDF_derive() is timed:
//      extract only: salt 32 bytes, IKM 32 bytes, output 32 bytes;
//      expand only: PRK 32 bytes, info 10 bytes, L = 16 ... 8160 bytes;
//      extract and expand: salt and IKM 32 bytes, info 10 bytes, L = 32, 8160;
//   the same extract-and-expand L = 32 call when every call also does
//   EVP_KDF_fetch, EVP_KDF_CTX_new, EVP_KDF_CTX_set_params and the frees.
// Compressions per call, read from providers/implementations/kdfs/hkdf.c:
//   Extract (lines 404-424) is one EVP_Q_mac() HMAC with key = salt:
//     2 key blocks + ceil((32 + 9) / 64) = 1 message block + 1 outer = 4.
//     EVP_Q_mac() also fetches HMAC and SHA-256 by name and creates and
//     frees its contexts on every call.
//   Expand (lines 463-529) keys one HMAC_CTX once (line 490: 2 key blocks).
//     Each T(i), i = 1..N with N = ceil(L / 32), restarts from the stored
//     inner state (HMAC_Init_ex with a NULL key, line 499). Its message
//     T(i-1) | info | i has at most 32 + 10 + 1 = 43 bytes, and 43 + 9 <= 64,
//     so T(i) costs 1 inner + 1 outer compression. Expand = 2 + 2N.
//   Extract and expand (lines 353-377) = 4 + 2 + 2N.
// The count is checked at the block boundary: expand only, L = 8160, with
// info 22 bytes (T(i) message 32 + 22 + 1 = 55 bytes, 1 block) and info 23
// bytes (56 bytes, 55 + 9 > 64, so 2 blocks for T(2) ... T(255); T(1) has 24
// bytes, 1 block). The second costs 254 compressions more: 2 + 2 + 254 * 3.
// The cycle difference divided by 254 should be one compression.
// The model is checked by a least-squares fit of cycles = a + b * N over the
// expand-only rows: b is the cost of one T(i), compared with 2 compressions
// of the e rows. "worth" = cycles / cycles of one compression (16 KiB row).
// The clock is the method of sha256.md section 9.1: a chain of dependent xor
// instructions timed right before and after each 50 ms slice. The timing code
// is the one of sha384.md section 8.3 (median and min-max of 5 runs of 10
// slices of 50 ms); hz, measure and busy_jiffies are identical there.
// Every output is first checked against HKDF built from one-shot HMAC().
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra cost.cpp -o cost -lcrypto
//   taskset -c 2 ./cost

#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/kdf.h>
#include <sched.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;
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

static bytes hmac(const bytes& key, const bytes& msg) {
    unsigned char out[32];
    unsigned int len = 0;
    HMAC(EVP_sha256(), key.data(), key.size(), msg.data(), msg.size(), out, &len);
    return bytes(out, out + len);
}

// RFC 5869 section 2.3 with one-shot HMAC(), the reference for every output.
static bytes ref_expand(const bytes& prk, const bytes& info, size_t len) {
    bytes okm, t;
    for (int i = 1; okm.size() < len; ++i) {
        bytes msg = t;
        msg.insert(msg.end(), info.begin(), info.end());
        msg.push_back(static_cast<unsigned char>(i));
        t = hmac(prk, msg);
        okm.insert(okm.end(), t.begin(), t.end());
    }
    okm.resize(len);
    return okm;
}

static EVP_KDF_CTX* hkdf_ctx(int mode, const bytes& salt, const bytes& key, const bytes& info) {
    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "HKDF", nullptr);
    EVP_KDF_CTX* ctx = EVP_KDF_CTX_new(kdf);
    EVP_KDF_free(kdf);
    char digest[] = "SHA2-256";
    OSSL_PARAM p[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, digest, 0),
        OSSL_PARAM_construct_int(OSSL_KDF_PARAM_MODE, &mode),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, const_cast<unsigned char*>(key.data()), key.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, const_cast<unsigned char*>(salt.data()), salt.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, const_cast<unsigned char*>(info.data()), info.size()),
        OSSL_PARAM_construct_end()};
    EVP_KDF_CTX_set_params(ctx, p);
    return ctx;
}

static double compression = 0;

static void show(const char* what, const std::vector<double>& r, long comp) {
    std::printf("%-40s %7.0f (%6.0f-%6.0f) %6ld %8.1f\n", what, r[0], r[1], r[2], comp, r[0] / compression);
}

int main() {
    long t0 = 0, t1 = 0;
    const long b0 = busy_jiffies(1, &t0);
    const bytes salt(32, 0x73), ikm(32, 0x69), info(10, 0x6e);
    const bytes prk = hmac(salt, ikm);
    static unsigned char out[8160];
    const size_t lens[] = {16, 32, 64, 256, 1024, 8160};

    EVP_KDF_CTX* extract = hkdf_ctx(EVP_KDF_HKDF_MODE_EXTRACT_ONLY, salt, ikm, info);
    EVP_KDF_CTX* expand = hkdf_ctx(EVP_KDF_HKDF_MODE_EXPAND_ONLY, salt, prk, info);
    EVP_KDF_CTX* both = hkdf_ctx(EVP_KDF_HKDF_MODE_EXTRACT_AND_EXPAND, salt, ikm, info);

    bool same = EVP_KDF_derive(extract, out, 32, nullptr) == 1 && bytes(out, out + 32) == prk;
    for (size_t len : lens) {
        same = same && EVP_KDF_derive(expand, out, len, nullptr) == 1;
        same = same && bytes(out, out + len) == ref_expand(prk, info, len);
    }
    for (size_t len : {32, 8160}) {
        same = same && EVP_KDF_derive(both, out, len, nullptr) == 1;
        same = same && bytes(out, out + len) == ref_expand(prk, info, len);
    }
    std::printf("every EVP_KDF output equals HKDF built from one-shot HMAC(): %s\n", same ? "yes" : "no");

    EVP_MD* md = EVP_MD_fetch(nullptr, "SHA2-256", nullptr);
    EVP_MD_CTX* dctx = EVP_MD_CTX_new();
    const bytes big(16384, 0x61);
    unsigned int dlen = 0;
    auto digest = [&](size_t n) {
        return [&, n] {
            EVP_DigestInit_ex2(dctx, md, nullptr);
            EVP_DigestUpdate(dctx, big.data(), n);
            EVP_DigestFinal_ex(dctx, out, &dlen);
        };
    };
    const auto per_block = measure(digest(16384));
    compression = per_block[0] / (16384 / 64);
    const auto one = measure(digest(55));
    const auto two = measure(digest(119));
    std::printf("%-40s %7s %15s\n", "SHA-256 through EVP_Digest, cycles", "median", "(min-max)");
    std::printf("%-40s %7.0f (%6.0f-%6.0f)\n", "e. 16 KiB, per 64-byte block", compression,
                per_block[1] / 256, per_block[2] / 256);
    std::printf("%-40s %7.0f (%6.0f-%6.0f)\n", "e. 55 bytes (1 block)", one[0], one[1], one[2]);
    std::printf("%-40s %7.0f (%6.0f-%6.0f)\n", "e. 119 bytes (2 blocks)", two[0], two[1], two[2]);

    std::printf("%-40s %7s %15s %6s %8s\n", "HKDF-SHA256 via EVP_KDF, cycles per call", "median", "(min-max)",
                "compr", "worth");
    show("extract only, salt 32, IKM 32", measure([&] { EVP_KDF_derive(extract, out, 32, nullptr); }), 4);

    std::vector<double> xs, ys;
    for (size_t len : lens) {
        const long n = static_cast<long>((len + 31) / 32);
        const auto r = measure([&, len] { EVP_KDF_derive(expand, out, len, nullptr); });
        char what[64];
        std::snprintf(what, sizeof what, "expand only, L %4zu (N %3ld)", len, n);
        show(what, r, 2 + 2 * n);
        xs.push_back(n);
        ys.push_back(r[0]);
    }

    std::vector<double> edge;
    for (size_t len : {22, 23}) {
        const bytes inf(len, 0x6e);
        EVP_KDF_CTX* c = hkdf_ctx(EVP_KDF_HKDF_MODE_EXPAND_ONLY, salt, prk, inf);
        bool ok = EVP_KDF_derive(c, out, 8160, nullptr) == 1;
        ok = ok && bytes(out, out + 8160) == ref_expand(prk, inf, 8160);
        const auto r = measure([&] { EVP_KDF_derive(c, out, 8160, nullptr); });
        char what[64];
        std::snprintf(what, sizeof what, "expand only, L 8160, info %zu%s", len, ok ? "" : " WRONG");
        long comp = 512;
        if (len == 23)
            comp = 2 + 2 + 254 * 3;
        show(what, r, comp);
        edge.push_back(r[0]);
        EVP_KDF_CTX_free(c);
    }

    std::vector<double> both_rows;
    for (size_t len : {32, 8160}) {
        const long n = static_cast<long>((len + 31) / 32);
        const auto r = measure([&, len] { EVP_KDF_derive(both, out, len, nullptr); });
        char what[64];
        std::snprintf(what, sizeof what, "extract and expand, L %4zu (N %3ld)", len, n);
        show(what, r, 6 + 2 * n);
        both_rows.push_back(r[0]);
    }

    auto fresh = [&] {
        EVP_KDF_CTX* c = hkdf_ctx(EVP_KDF_HKDF_MODE_EXTRACT_AND_EXPAND, salt, ikm, info);
        EVP_KDF_derive(c, out, 32, nullptr);
        EVP_KDF_CTX_free(c);
    };
    show("fetch + new + set + derive + free, L 32", measure(fresh), 8);
    const long b1 = busy_jiffies(1, &t1);

    const double n = xs.size();
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (size_t i = 0; i < xs.size(); ++i) {
        sx += xs[i];
        sy += ys[i];
        sxx += xs[i] * xs[i];
        sxy += xs[i] * ys[i];
    }
    const double b = (n * sxy - sx * sy) / (n * sxx - sx * sx);
    const double a = (sy - b * sx) / n;
    std::printf("fit over expand-only medians: cycles = %.0f + %.0f * N\n", a, b);
    std::printf("one T(i) = %.0f cycles = %.1f compressions of %.0f cycles; 2 compressions = %.0f cycles\n", b,
                b / compression, compression, 2 * compression);
    for (size_t i = 0; i < xs.size(); ++i) {
        const double fit = a + b * xs[i];
        std::printf("  N %3.0f: measured %7.0f, fit %7.0f, measured - fit %+6.0f (%+.1f%%)\n", xs[i], ys[i], fit,
                    ys[i] - fit, 100 * (ys[i] - fit) / fit);
    }
    std::printf("info 23 - info 22: %.0f cycles / 254 = %.0f cycles per extra block; one compression %.0f\n",
                edge[1] - edge[0], (edge[1] - edge[0]) / 254, compression);
    std::printf("extract and expand - expand only: L 32 %.0f, L 8160 %.0f cycles\n", both_rows[0] - ys[1],
                both_rows[1] - ys[5]);
    std::printf("cpu %d, cpu 1 busy %.0f%%\n", sched_getcpu(), 100.0 * (b1 - b0) / std::max(1L, t1 - t0));

    EVP_KDF_CTX_free(extract);
    EVP_KDF_CTX_free(expand);
    EVP_KDF_CTX_free(both);
    EVP_MD_CTX_free(dctx);
    EVP_MD_free(md);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra cost.cpp -o cost -lcrypto
cut -d' ' -f1-3 /proc/loadavg
# -> 2.45 2.83 3.32
taskset -c 2 ./cost
# -> every EVP_KDF output equals HKDF built from one-shot HMAC(): yes
# -> SHA-256 through EVP_Digest, cycles        median       (min-max)
# -> e. 16 KiB, per 64-byte block                 137 (   137-   138)
# -> e. 55 bytes (1 block)                        387 (   386-   388)
# -> e. 119 bytes (2 blocks)                      537 (   535-   539)
# -> HKDF-SHA256 via EVP_KDF, cycles per call  median       (min-max)  compr    worth
# -> extract only, salt 32, IKM 32               4421 (  4380-  4454)      4     32.2
# -> expand only, L   16 (N   1)                 2294 (  2285-  2300)      4     16.7
# -> expand only, L   32 (N   1)                 2298 (  2292-  2311)      4     16.8
# -> expand only, L   64 (N   2)                 2986 (  2965-  3002)      6     21.8
# -> expand only, L  256 (N   8)                 6938 (  6873-  7029)     18     50.6
# -> expand only, L 1024 (N  32)                22844 ( 22769- 22941)     66    166.6
# -> expand only, L 8160 (N 255)               170209 (169467-170843)    512   1241.3
# -> expand only, L 8160, info 22              171233 (169270-171490)    512   1248.8
# -> expand only, L 8160, info 23              214131 (213872-214846)    766   1561.6
# -> extract and expand, L   32 (N   1)          6760 (  6692-  6818)      8     49.3
# -> extract and expand, L 8160 (N 255)        173831 (173002-175085)    516   1267.7
# -> fetch + new + set + derive + free, L 32     9302 (  9264-  9346)      8     67.8
# -> fit over expand-only medians: cycles = 1654 + 661 * N
# -> one T(i) = 661 cycles = 4.8 compressions of 137 cycles; 2 compressions = 274 cycles
# ->   N   1: measured    2294, fit    2315, measured - fit    -21 (-0.9%)
# ->   N   1: measured    2298, fit    2315, measured - fit    -17 (-0.7%)
# ->   N   2: measured    2986, fit    2976, measured - fit    +10 (+0.4%)
# ->   N   8: measured    6938, fit    6942, measured - fit     -4 (-0.1%)
# ->   N  32: measured   22844, fit   22807, measured - fit    +37 (+0.2%)
# ->   N 255: measured  170209, fit  170213, measured - fit     -4 (-0.0%)
# -> info 23 - info 22: 42899 cycles / 254 = 169 cycles per extra block; one compression 137
# -> extract and expand - expand only: L 32 4463, L 8160 3622 cycles
# -> cpu 2, cpu 1 busy 0%
cut -d' ' -f1-3 /proc/loadavg
# -> 2.90 2.90 3.32
```

</details>

- **Mỗi khối Expand tốn 661 chu kỳ, gấp $661 / 274 \approx 2.4$ lần giá 2 lần nén.** Đường thẳng $1654 + 661 N$ khớp các dòng `expand only` với sai số dưới 1%. Mỗi khối chép trạng thái lần băm trong, nén 2 lần, rồi chép trạng thái lần băm ngoài. Đó đúng là `HMAC_Init_ex()` với khóa NULL, cách gọi tốn 700 chu kỳ ở [hmac.md](../../hash/hmac/hmac.md) mục 8. 2 lần nén chỉ chiếm 274 chu kỳ, phần còn lại là chép trạng thái và kết thúc băm.
- **Phần cố định 1654 chu kỳ gần bằng giá nạp khóa HMAC.** `HMAC_Init_ex()` với khóa tốn 1660 chu kỳ ở [hmac.md](../../hash/hmac/hmac.md) mục 8. Đây là so sánh hai số đo, lab không tách riêng phần này.
- **Ranh giới block được kiểm bằng số đo.** Với `info` 23 byte, message của 254 khối $T(2)$ tới $T(255)$ dài $32 + 23 + 1 = 56$ byte, và cùng 9 byte padding thì vượt một block. Số lần nén tăng từ 512 lên 766, và số chu kỳ tăng 42 899, tức 169 chu kỳ cho mỗi block thêm. 169 chu kỳ gần với 150 chu kỳ hơn là với 137 chu kỳ. 150 chu kỳ là chênh lệch $537 - 387$ giữa băm 119 byte (2 block) và 55 byte (1 block) ở hai dòng `e`. 137 chu kỳ là giá mỗi block khi băm 16 KiB.
- **Extract tốn 4421 chu kỳ cho 4 lần nén.** `EVP_Q_mac()` tìm HMAC và SHA-256 theo tên rồi tạo và hủy context ở mỗi lần gọi. Giá này gần bằng một lần `HMAC()`, 4405 chu kỳ ở [hmac.md](../../hash/hmac/hmac.md) mục 8, vì `HMAC()` cũng đi qua `EVP_Q_mac()`.
- **Hiệu giữa `extract and expand` và `expand only` là giá của Extract trong lời gọi đầy đủ.** Với $L = 32$, hiệu 4463 chu kỳ khớp dòng `extract only`, 4421 chu kỳ. Với $L = 8160$, hiệu 3622 chu kỳ là hiệu của hai số cỡ 170 000 chu kỳ, nên nằm trong độ dao động của chúng. Theo min-max của hai dòng, hiệu có thể nằm đâu đó từ $173002 - 170843 = 2159$ tới $175085 - 169467 = 5618$ chu kỳ.
- **Fetch KDF ở mỗi lần gọi tốn thêm 2542 chu kỳ, tức 38%.** Một lần Extract and Expand cho khóa 32 byte tốn 6760 chu kỳ với context dùng lại. Khi fetch, tạo và hủy context ở mỗi lần gọi, nó tốn 9302 chu kỳ, hơn $9302 - 6760 = 2542$ chu kỳ.

Số đo lấy với CPU 1, luồng cùng lõi với CPU 2, bận 0%. Load average 1 phút là 2.45 trước khi đo và 2.90 sau khi đo. Kết luận chỉ đúng cho OpenSSL 3.0.2 trên P-core của CPU đo.

## 9. Sai lầm thường gặp

1. **Dùng HKDF cho mật khẩu.** HKDF không làm chậm việc đoán, nên cho phép thử khoảng 638 000 mật khẩu mỗi giây trên một lõi. Dùng PBKDF2 với số lần lặp lớn hay Argon2id (mục 7.4).
2. **Đổi chỗ salt và IKM.** Không lớp nào báo lỗi, chỉ có giải mã hỏng ở bên kia. Kiểm bằng ca A.1 và đối chiếu thứ tự đối số của thư viện (mục 7.1).
3. **Gọi Expand hai lần với cùng `info` cho hai khóa.** Khóa ngắn là tiền tố của khóa dài, và hai khóa cùng độ dài thì giống hệt nhau. Mỗi khóa một `info`, có $L$ trong đó, hay cắt mọi khóa từ một lần Expand như IKEv2 (mục 4.3, 6, 7.2).
4. **Ghép `info` từ nhiều trường mà không có ranh giới.** Hai bộ trường khác nhau cho cùng khóa. Đặt độ dài trước mỗi trường, như HkdfLabel (mục 7.3).
5. **Bỏ Extract với bí mật Diffie-Hellman, hay dùng thẳng PRK làm khóa.** Cách đầu dùng một chuỗi không đều làm khóa HMAC. Cách sau bỏ mất `info` (mục 3.4).
6. **Tin rằng OpenSSL 3.0.2 kiểm đủ điều kiện và báo rõ lỗi.** `EXPAND_ONLY` nhận PRK ngắn hơn HashLen. $L$ quá giới hạn và `info` dài quá 2048 byte đều làm `EVP_KDF_derive()` trả về 0 với hàng đợi lỗi rỗng. Salt rỗng không xóa salt cũ trên context dùng lại (mục 3.2, 3.4, 4.2, 4.4).
7. **Chỉ kiểm bản cài bằng bảy ca kiểm thử của RFC.** Không ca nào có khóa HMAC dài đúng một block hay $L$ ở giới hạn. Một bản HMAC lỗi ở ranh giới block vẫn qua cả bảy ca (mục 3.3, 5).
8. **Fetch KDF và tạo context ở mỗi lần dẫn xuất.** Mỗi lần gọi tốn thêm khoảng 2500 chu kỳ (mục 8).

## 10. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Tham số | Giá trị |
|:---|:---|
| Extract | $\mathrm{PRK} = \mathrm{HMAC}(\mathrm{salt}, \mathrm{IKM})$: salt là khóa HMAC, PRK dài HashLen byte |
| Expand | $T(i) = \mathrm{HMAC}(\mathrm{PRK}, T(i-1) \,\|\, \mathrm{info} \,\|\, i)$, $T(0)$ rỗng, $i$ một byte. OKM là $L$ byte đầu |
| Salt mặc định | HashLen byte `00`. Cho cùng PRK với salt rỗng và mọi chuỗi byte `00` không dài quá một block |
| Giới hạn $L$ | $255 \cdot \mathrm{HashLen}$: 5100 (SHA-1), 8160 (SHA-256), 12240 (SHA-384) byte |
| Số lần gọi HMAC | $1 + N$, với $N = \lceil L / \mathrm{HashLen} \rceil$ |
| Lần nén với OpenSSL, SHA-256 | Extract 4 khi salt không quá 64 byte và IKM không quá 55 byte. Expand $2 + 2N$ khi `info` không quá 22 byte |
| Ca A.1 | PRK `07770936...`, OKM 42 byte `3cb25f25...` |
| OpenSSL | `EVP_KDF` `HKDF`, mode `EXTRACT_AND_EXPAND`, `EXTRACT_ONLY` (đầu ra đúng HashLen) hay `EXPAND_ONLY` (`key` là PRK) |
| Dòng lệnh | `openssl kdf -keylen 42 -kdfopt digest:SHA256 -kdfopt hexkey:... -kdfopt hexsalt:... -kdfopt hexinfo:... HKDF` |

</div>

- Có salt thì đưa vào. Salt không cần bí mật, dùng lại được, nhưng không để kẻ tấn công chọn.
- Mỗi khóa một `info` riêng, có $L$, mỗi trường có độ dài: HkdfLabel của TLS 1.3 là mẫu tốt.
- OKM chỉ bí mật khi IKM hay salt bí mật: khóa Initial của QUIC ai cũng tính được.
- Với OpenSSL 3.0.2: tự kiểm $L$, độ dài PRK và tổng độ dài `info` (tối đa 2048 byte), và gọi `EVP_KDF_CTX_reset()` thay vì truyền salt rỗng.

## 11. Nguồn tham khảo

- H. Krawczyk, P. Eronen, RFC 5869, *HMAC-based Extract-and-Expand Key Derivation Function (HKDF)*, 2010, mục 1, 2.1 tới 2.3, 3.1 tới 3.4, 4 và phụ lục A. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5869)
- H. Krawczyk, *Cryptographic Extraction and Key Derivation: The HKDF Scheme*, CRYPTO 2010, bản trên Cryptology ePrint Archive 2010/264, phần tóm tắt. [eprint.iacr.org](https://eprint.iacr.org/2010/264)
- C. Kaufman, P. Hoffman, Y. Nir, P. Eronen, T. Kivinen, RFC 7296, *Internet Key Exchange Protocol Version 2 (IKEv2)*, 2014, mục 2.13 và 2.14. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7296)
- E. Rescorla, RFC 9846, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2026, mục 7.1 (HKDF-Expand-Label, HkdfLabel, sơ đồ key schedule). RFC này thay RFC 8446 (2018), có cùng định nghĩa ở mục 7.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9846)
- M. Thomson, S. Turner, RFC 9001, *Using TLS to Secure QUIC*, 2021, mục 5, 5.1, 5.2 và phụ lục A.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9001)
- M. Duke, RFC 9369, *QUIC Version 2*, 2023, mục 3.3.1 và 3.3.2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9369)
- R. Barnes, K. Bhargavan, B. Lipp, C. Wood, RFC 9180, *Hybrid Public Key Encryption*, 2022, mục 4, 4.1, 5.1, 9.1.2, 9.6 và phụ lục A.1.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9180)
- M. Thomson, RFC 8188, *Encrypted Content-Encoding for HTTP*, 2017, mục 2.1 tới 2.3 và 3.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8188)
- K. Moriarty, B. Kaliski, A. Rusch, RFC 8018, *PKCS #5: Password-Based Cryptography Specification Version 2.1*, 2017, mục 4.2 và 5.2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8018)
- A. Biryukov, D. Dinu, D. Khovratovich, S. Josefsson, RFC 9106, *Argon2 Memory-Hard Function for Password Hashing and Proof-of-Work Applications*, 2021, mục 1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9106)
- OWASP, *Password Storage Cheat Sheet*, bản truy cập ngày 22/11/2026, phần PBKDF2. [cheatsheetseries.owasp.org](https://cheatsheetseries.owasp.org/cheatsheets/Password_Storage_Cheat_Sheet.html)
- E. Barker, L. Chen, R. Davis, *NIST SP 800-56C Rev. 2, Recommendation for Key-Derivation Methods in Key-Establishment Schemes*, 2020, mục 5.1 (salt mặc định). [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-56Cr2.pdf)
- OpenSSL, *EVP_KDF-HKDF(7)*, trang man của phiên bản 3.0, đối chiếu với bản trong source 3.0.2 (2022), phần tham số `info` và các mode. [docs.openssl.org](https://docs.openssl.org/3.0/man7/EVP_KDF-HKDF/)
- OpenSSL, *openssl-kdf(1)*, trang man của phiên bản 3.0, đối chiếu với bản trong source 3.0.2 (2022), phần danh sách tùy chọn và ví dụ. [docs.openssl.org](https://docs.openssl.org/3.0/man1/openssl-kdf/)
- OpenSSL, source tại tag openssl-3.0.2 (2022): `providers/implementations/kdfs/hkdf.c`, `providers/implementations/kdfs/pbkdf2.c`, `include/openssl/kdf.h`, `crypto/evp/mac_lib.c`, `crypto/hmac/hmac.c`, `crypto/params.c`, `crypto/params_from_text.c`, `ssl/tls13_enc.c`. [github.com](https://github.com/openssl/openssl/tree/openssl-3.0.2)
- The Go Authors, package `crypto/hkdf`, source tại tag go1.24.0 (2025), `src/crypto/hkdf/hkdf.go`. [github.com](https://github.com/golang/go/blob/go1.24.0/src/crypto/hkdf/hkdf.go)
- Node.js, *Crypto*, tài liệu của phiên bản 22 (v22.11.0, 2024), `crypto.hkdf()`. [nodejs.org](https://nodejs.org/docs/latest-v22.x/api/crypto.html#cryptohkdfdigest-ikm-salt-info-keylen-callback)
