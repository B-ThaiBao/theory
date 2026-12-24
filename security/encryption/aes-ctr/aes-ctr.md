# AES-CTR (Counter Mode)

> Đọc sau [aes.md](../aes/aes.md). Note đó nói AES mã hóa một block 16 byte thế nào. Note này nói chế độ CTR dùng AES để mã hóa dữ liệu dài bao nhiêu cũng được. CTR cũng là phần mã hóa của AES-GCM, chế độ của cipher suite bắt buộc trong TLS 1.3 (mục 9).
>
> Điều đáng ngạc nhiên nhất: trong CTR, dữ liệu không bao giờ đi qua AES. AES chỉ mã hóa các counter block, còn dữ liệu chỉ được XOR với kết quả. Vì vậy hai message dùng chung counter block thì XOR hai bản mã (ciphertext) ra đúng XOR hai bản rõ (plaintext). Lab ở mục 5 lấy lại cả mật khẩu trong một request đăng nhập mà không cần khóa. Cũng vì vậy, kẻ tấn công đổi `amount=100` thành `amount=999` chỉ bằng cách XOR 3 byte của bản mã (mục 6).
>
> Số đo lấy trên Ubuntu 22.04 (kernel 6.8), OpenSSL 3.0.2, g++ 11.4, Python 3.10, pdftotext 22.02 (poppler-utils), gdb 12.1, objdump 2.38 (binutils) và CPU Intel Core Ultra 7 165H. CPU này là x86-64, có AES-NI, và có hai loại lõi là P-core và E-core. Các chương trình cần AES tự cài dùng thư viện [code/ctr.hpp](code/ctr.hpp), dựng trên [aes.hpp](../aes/code/aes.hpp) của note AES. Mọi chương trình lưu vào thư mục của note, cạnh `aes-ctr.md`. Chương trình include `code/ctr.hpp` theo đường dẫn tương đối, và `ctr.hpp` include `../../aes/code/aes.hpp`, nên vị trí này là bắt buộc.

## 1. Ý chính cần nắm

> CTR biến AES thành một stream cipher. Block thứ $j$ của keystream là $O_j = E_K(T_j)$, với $T_j$ là counter block thứ $j$, và bản mã là bản rõ XOR keystream. Giải mã là đúng phép đó, nên CTR chỉ dùng chiều mã hóa của AES. Block cuối chỉ dùng số byte keystream cần, nên không cần padding. Dưới cùng một khóa, mọi counter block của mọi message phải khác nhau. CTR không phát hiện bản mã bị sửa, nên phải đi kèm MAC, hoặc nằm trong một chế độ AEAD (Authenticated Encryption with Associated Data) như GCM.

- **Là gì**: một chế độ hoạt động (mode of operation) của block cipher, chuẩn hóa trong NIST SP 800-38A năm 2001. Counter block thường ghép một nonce riêng cho mỗi message với một số đếm tăng theo từng block.
- **Để làm gì**: mã hóa dữ liệu dài tùy ý bằng AES. AES-GCM, chế độ của cipher suite bắt buộc trong TLS 1.3 ([RFC 8446 mục 9.1](https://www.rfc-editor.org/rfc/rfc8446#section-9.1)), mã hóa dữ liệu bằng đúng CTR (mục 9).
- **Vì sao cần hiểu cơ chế**: mã hóa và giải mã dùng cùng một keystream, nên phép thử "mã hóa rồi giải mã lại" không bắt được lỗi nào của keystream. Dùng lại counter block (mục 5), tăng sai phần counter (mục 4.2) hay bắt đầu counter lệch một bước (mục 4.1, mục 9) đều qua phép thử đó. Cơ chế cũng giải thích vì sao với AES-NI, AES-128 của OpenSSL trên P-core tốn 6.29 chu kỳ mỗi block ở CTR, còn 33.8 ở CBC khi mã hóa (mục 7).

## 2. Chế độ hoạt động

AES là một hoán vị trên block 16 byte ([aes.md](../aes/aes.md) mục 2). Muốn mã hóa dữ liệu dài hơn một block thì cần một chế độ hoạt động: quy tắc nói đưa gì vào $E_K$ và ghép các đầu ra thế nào. [SP 800-38A mục 3](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=8) định nghĩa năm chế độ cho tính bảo mật (confidentiality): ECB, CBC, CFB, OFB và CTR.

ECB áp $E_K$ lên từng block bản rõ một cách riêng rẽ. Dưới một khóa, cùng một block bản rõ luôn ra cùng một block bản mã ([SP 800-38A mục 6.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=16)). CBC XOR mỗi block bản rõ với block bản mã trước rồi mới mã hóa ([SP 800-38A mục 6.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=17)). Block đứng trước block đầu là $C_0 = \mathit{IV}$, block khởi tạo (initialization vector):

$$
C_j = E_K(P_j \oplus C_{j-1}), \qquad P_j = D_K(C_j) \oplus C_{j-1}
$$

CTR làm khác: AES mã hóa counter block $T_j$ chứ không mã hóa bản rõ, rồi bản rõ được XOR với kết quả. Các counter block khác nhau, nên hai block bản rõ giống nhau vẫn ra hai block bản mã khác nhau.

Các lệnh dưới đây dựng lại 32 byte của lab ở aes.md mục 2: block bản rõ đầu tiên trong các ví dụ của SP 800-38A phụ lục F, viết hai lần. Chúng mã hóa 32 byte đó bằng ECB, rồi bằng CTR với khóa và counter block đầu của [ví dụ F.5.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=62):

<details>
<summary>Output</summary>

```bash
printf '6bc1bee22e409f96e93d7e117393172a6bc1bee22e409f96e93d7e117393172a' | xxd -r -p > two.bin
openssl enc -aes-128-ecb -nopad -K 2b7e151628aed2a6abf7158809cf4f3c -in two.bin | xxd -p -c 16
# -> 3ad77bb40d7a3660a89ecaf32466ef97
# -> 3ad77bb40d7a3660a89ecaf32466ef97
openssl enc -aes-128-ctr -K 2b7e151628aed2a6abf7158809cf4f3c -iv f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff -in two.bin | xxd -p -c 16
# -> 874d6191b620e3261bef6864990db6ce
# -> 5deac2de4933cef5f19d09c68fc36484
openssl enc -aes-128-ctr -K 2b7e151628aed2a6abf7158809cf4f3c -iv f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff -in two.bin | python3 -c 'import sys; c = sys.stdin.buffer.read(); print(bytes(a ^ b for a, b in zip(c[:16], c[16:])).hex())'
# -> daa7a34fff132dd3ea7261a216ced24a
python3 -c 'p, o1, o2 = 0x6bc1bee22e409f96e93d7e117393172a, 0xec8cdf7398607cb0f2d21675ea9ea1e4, 0x362b7c3c6773516318a077d7fc5073ae; print(f"{p ^ o2:032x}"); print(f"{o1 ^ o2:032x}")'
# -> 5deac2de4933cef5f19d09c68fc36484
# -> daa7a34fff132dd3ea7261a216ced24a
```

</details>

- **ECB** cho hai dòng giống hệt nhau, như ở aes.md.
- **CTR** cho hai dòng khác nhau. Dòng đầu, `874d6191...`, đúng là block bản mã đầu tiên của F.5.1, vì cùng khóa, cùng $T_1$ và cùng block bản rõ. Dòng thứ hai là block bản rõ đó XOR $O_2$, block keystream thứ hai mà F.5.1 ghi là `362b7c3c...`. Lệnh `python3` cuối tính lại phép XOR này.
- **XOR của hai dòng CTR** bằng $O_1 \oplus O_2$, vì phần bản rõ giống nhau triệt tiêu. Người chỉ có bản mã nhận được $O_1 \oplus O_2$, và không có dấu hiệu nào cho biết hai block bản rõ bằng nhau.
- `openssl enc` dùng 16 byte của `-iv` làm counter block đầu $T_1$. CTR không thêm padding: 32 byte vào, 32 byte ra, nên không cần cờ `-nopad`.

## 3. Mã hóa và giải mã

[SP 800-38A mục 6.5](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=22) định nghĩa CTR như sau. Bản rõ gồm $n$ block: $P_1, \ldots, P_{n-1}$ dài đủ 128 bit, còn block cuối $P_n^*$ dài $u$ bit, có thể ngắn hơn 128 bit. $T_1, \ldots, T_n$ là các counter block:

$$
\begin{aligned}
O_j &= E_K(T_j) && j = 1, \ldots, n \\
C_j &= P_j \oplus O_j && j = 1, \ldots, n - 1 \\
C_n^* &= P_n^* \oplus \mathrm{MSB}_u(O_n)
\end{aligned}
$$

$O_j$ là block thứ $j$ của keystream. $\mathrm{MSB}_u(O_n)$ là $u$ bit đầu của $O_n$, và các bit còn lại của $O_n$ bị bỏ. Giải mã dùng cùng các công thức, chỉ đổi chỗ $P$ và $C$: $P_j = C_j \oplus O_j$. Cả hai chiều đều gọi hàm mã hóa $E_K$ trên từng counter block, không gọi hàm giải mã $D_K$. GCM và CCM, hai chế độ AEAD dựng trên CTR (mục 9), cũng vậy. [SP 800-38D mục 5.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=15) ghi "GCM does not employ the inverse cipher function", và [SP 800-38C mục 5.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=13) ghi "the CCM mode does not require the inverse cipher function".

Hình dưới đây vẽ phép mã hóa 37 byte đầu của ví dụ F.5.1: hai block đủ 16 byte và một block 5 byte. Các giá trị hex là giá trị thật của ví dụ đó:

<p align="center">
  <img src="images/ctr_mode.svg" alt="Ba cột, mỗi cột một block. Counter block T1, T2, T3 tăng dần một đơn vị, mỗi block đi qua AES thành keystream O1, O2, O3. Bản rõ P1, P2 dài 16 byte và P3 dài 5 byte được XOR với keystream thành bản mã C1, C2, C3. Block thứ ba chỉ dùng 5 byte đầu của O3 và bỏ 11 byte còn lại">
</p>

Công thức có bốn hệ quả trực tiếp:

1. **Mã hóa và giải mã là một hàm.** Hàm đó nhận bản rõ thì trả về bản mã, nhận bản mã thì trả về bản rõ.
2. **Không cần padding.** Bản mã dài đúng bằng bản rõ.
3. **Truy cập ngẫu nhiên.** Biết $T_j$ là giải mã được block $j$ mà không cần các block khác.
4. **Tính song song và tính trước được.** $O_j$ không phụ thuộc dữ liệu. [SP 800-38A mục 6.5](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=22) ghi: "the forward cipher functions can be applied to the counters prior to the availability of the plaintext or ciphertext data". Mục 7 đo hệ quả này.

Thư viện [code/ctr.hpp](code/ctr.hpp) cài đúng các công thức trên. Đây là hàm chính ([ctr.hpp dòng 49-58](code/ctr.hpp#L49-L58)):

```cpp
inline void xor_stream(const aes& k, block t, const std::uint8_t* in, std::uint8_t* out,
                       std::size_t len, next_fn next = inc128) {
    for (std::size_t done = 0; done < len; done += aes::block_size) {
        const block o = k.encrypt(t);
        const std::size_t n = std::min(aes::block_size, len - done);
        for (std::size_t i = 0; i < n; ++i)
            out[done + i] = in[done + i] ^ o[i];
        next(t);
    }
}
```

`t` giữ $T_j$, `o` là $O_j$, và `next` là hàm tăng counter, mặc định là `inc128` (mục 4.2). Biến `n` cắt block cuối: vòng XOR chỉ chạy tới `n`, nên các byte keystream thừa bị bỏ.

`ctr.hpp` cài hai hàm tăng counter: `inc128` cộng 1 vào cả 16 byte, còn `inc32` chỉ cộng vào 4 byte cuối và quấn 4 byte đó về 0 khi tràn. Mục 4.2 nói chuẩn nào dùng hàm nào. Lab dưới còn dùng `inc_last(t, 1)`, chỉ cộng vào byte cuối và bỏ phần nhớ, làm ví dụ một hàm tăng sai.

Chương trình dưới đây kiểm thư viện. Nó đọc sáu ví dụ CTR ở [SP 800-38A phụ lục F.5](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=62) từ văn bản do `pdftotext -layout` sinh ra, rồi so từng counter block, từng block keystream và kết quả. Nó in hai block đầu của F.5.1, thử ba hàm tăng counter, và đếm số lần gọi AES bằng callback `on_step` của aes.hpp. Cuối cùng nó mã hóa một bản rõ 37 byte, giải mã riêng một block, và so với OpenSSL EVP trên dữ liệu ngẫu nhiên:

<details>
<summary>Code</summary>

```cpp
// CTR in ctr.hpp against SP 800-38A F.5.1-F.5.6, wrong counter rules, AES
// call counts, a partial last block, random access and OpenSSL EVP aes-*-ctr.
//   g++ -std=c++17 -O2 -Wall -Wextra vectors.cpp -o vectors -lcrypto && ./vectors
#include "code/ctr.hpp"

#include <openssl/evp.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <random>
#include <sstream>
#include <tuple>

using bytes = std::vector<std::uint8_t>;
using fields = std::map<std::string, std::vector<std::string>>;  // label -> hex, one per block

// Reads the examples F.5.1-F.5.6 from the text of pdftotext -layout.
std::vector<std::pair<std::string, fields>> parse(const char* path) {
    std::vector<std::pair<std::string, fields>> ex;
    std::ifstream file(path);
    std::string line, label;
    while (std::getline(file, line)) {
        std::istringstream in(line);
        std::vector<std::string> w;
        for (std::string s; in >> s;) w.push_back(s);
        if (w.size() == 2 && w[0].rfind("F.5.", 0) == 0) {
            ex.push_back({w[0] + " " + w[1], {}});
        } else if (!ex.empty() && !w.empty() && w.back().size() >= 32 &&
                   w.back().find_first_not_of("0123456789abcdef") == std::string::npos) {
            if (w.size() == 1) {  // second line of a 256-bit key
                ex.back().second[label].back() += w[0];
                continue;
            }
            label = w[0];
            for (size_t i = 1; i + 1 < w.size(); ++i) label += " " + w[i];
            ex.back().second[label].push_back(w.back());
        }
    }
    return ex;
}

bytes join(const std::vector<std::string>& hex) {
    std::string all;
    for (const auto& h : hex) all += h;
    return aes::from_hex(all);
}

// OpenSSL encryption; update_len and final_len are what EVP_EncryptUpdate and
// EVP_EncryptFinal_ex wrote.
bytes evp_ctr(const EVP_CIPHER* cipher, const uint8_t* key, const uint8_t* iv, const uint8_t* in,
              int len, int* update_len, int* final_len) {
    bytes out(len + 16);
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    EVP_EncryptInit_ex(ctx, cipher, nullptr, key, iv);
    EVP_EncryptUpdate(ctx, out.data(), update_len, in, len);
    EVP_EncryptFinal_ex(ctx, out.data() + *update_len, final_len);
    EVP_CIPHER_CTX_free(ctx);
    out.resize(*update_len + *final_len);
    return out;
}

int main() {
    auto ex = parse("nistspecialpublication800-38a.txt");
    for (auto& [name, f] : ex) {
        const bool enc = name.find("Encrypt") != std::string::npos;
        const bytes key = join(f["Key"]), in = join(f[enc ? "Plaintext" : "Ciphertext"]);
        const auto& want = f[enc ? "Ciphertext" : "Plaintext"];
        const aes k(key.data(), key.size());
        ctr::block t = aes::load(join(f["Init. Counter"]).data());
        bytes out(in.size());
        ctr::xor_stream(k, t, in.data(), out.data(), out.size());
        int n = static_cast<int>(want.size()), cnt = 0, ks = 0, ok = 0;
        for (int j = 0; j < n; ++j, ctr::inc128(t)) {
            cnt += aes::to_hex(t) == f["Input Block"][j];
            ks += aes::to_hex(k.encrypt(t)) == f["Output Block"][j];
            ok += aes::to_hex(&out[16 * j], 16) == want[j];
        }
        std::printf("%s: counter %d/%d, keystream %d/%d, output %d/%d\n", name.c_str(), cnt, n,
                    ks, n, ok, n);
    }

    fields& f = ex[0].second;  // F.5.1
    const bytes key = join(f["Key"]), p = join(f["Plaintext"]), c = join(f["Ciphertext"]);
    const ctr::block t1 = aes::load(join(f["Init. Counter"]).data());
    aes k(key.data(), key.size());
    bytes out(64);
    ctr::xor_stream(k, t1, p.data(), out.data(), 64);
    ctr::block t = t1;
    for (int j = 0; j < 2; ++j, ctr::inc128(t))
        std::printf("T_%d %s\nO_%d %s\nP_%d %s\nC_%d %s\n", j + 1, aes::to_hex(t).c_str(), j + 1,
                    aes::to_hex(k.encrypt(t)).c_str(), j + 1, aes::to_hex(&p[16 * j], 16).c_str(),
                    j + 1, aes::to_hex(&out[16 * j], 16).c_str());
    const ctr::block t3 = t;  // after two inc128 steps

    const std::pair<const char*, ctr::next_fn> rules[] = {
        {"inc_last(t, 1)", [](ctr::block& b) { ctr::inc_last(b, 1); }},
        {"inc32", ctr::inc32},
        {"inc128", ctr::inc128}};
    int ul, fl;
    const ctr::block wrap = aes::load(aes::from_hex("f0f1f2f3f4f5f6f7f8f9fafbffffffff").data());
    const bytes ossl = evp_ctr(EVP_aes_128_ctr(), key.data(), wrap.data(), p.data(), 64, &ul, &fl);
    for (const auto& [t_first, want, want_name] :
         {std::tuple{t1, c.data(), "F.5.1 C"}, {wrap, ossl.data(), "OpenSSL aes-128-ctr"}}) {
        std::printf("T_1 %s, P encrypted, blocks 1-4 equal to %s:\n", aes::to_hex(t_first).c_str(),
                    want_name);
        for (const auto& [rule, next] : rules) {
            ctr::xor_stream(k, t_first, p.data(), out.data(), 64, next);
            t = t_first;
            next(t);
            std::printf("%-14s T_2 %s:", rule, aes::to_hex(t).c_str());
            for (int j = 0; j < 4; ++j)
                std::printf(" %s", std::memcmp(&out[16 * j], want + 16 * j, 16) ? "no" : "yes");
            std::printf("\n");
        }
    }

    int enc_calls = 0, dec_calls = 0;
    k.on_step = [&](int, const char* step, const aes::block&) {
        enc_calls += !std::strcmp(step, "output");
        dec_calls += !std::strcmp(step, "ioutput");
    };
    std::printf("T_3 = inc128(inc128(T_1)) = %s\n", aes::to_hex(t3).c_str());
    std::printf("input      from  bytes  encrypt  decrypt  unused  output equal to\n");
    auto run = [&](const char* what, const char* from, const ctr::block& t_first, const uint8_t* in,
                   size_t len, const uint8_t* want, const char* want_name) {
        enc_calls = dec_calls = 0;
        ctr::xor_stream(k, t_first, in, out.data(), len);
        std::printf("%-10s %-4s  %5zu  %7d  %7d  %6zu  %s: %s\n", what, from, len, enc_calls,
                    dec_calls, 16 * enc_calls - len, want_name,
                    std::memcmp(out.data(), want, len) ? "no" : "yes");
    };
    run("P", "T_1", t1, p.data(), 64, c.data(), "C");
    run("C", "T_1", t1, c.data(), 64, p.data(), "P");
    run("P[0..36]", "T_1", t1, p.data(), 37, c.data(), "C[0..36]");
    run("C[32..47]", "T_3", t3, &c[32], 16, &p[32], "P[32..47]");

    const bytes ossl37 = evp_ctr(EVP_aes_128_ctr(), key.data(), t1.data(), p.data(), 37, &ul, &fl);
    std::printf("EVP aes-128-ctr on P[0..36]: Update %d bytes, Final_ex %d bytes, equal to "
                "C[0..36]: %s\n",
                ul, fl, ossl37 == bytes(c.begin(), c.begin() + 37) ? "yes" : "no");

    std::mt19937 rng(1);
    for (int bits : {128, 192, 256}) {
        const std::string name = "aes-" + std::to_string(bits) + "-ctr";
        const EVP_CIPHER* cipher = EVP_get_cipherbyname(name.c_str());
        int equal = 0;
        bytes rkey(bits / 8), iv(16), in(1000), mine(1000);
        for (int i = 0; i < 10000; ++i) {
            for (auto* v : {&rkey, &iv, &in})
                for (auto& b : *v) b = static_cast<uint8_t>(rng());
            const int len = static_cast<int>(rng() % 1001);
            ctr::xor_stream(aes(rkey.data(), rkey.size()), aes::load(iv.data()), in.data(),
                            mine.data(), len);
            equal += evp_ctr(cipher, rkey.data(), iv.data(), in.data(), len, &ul, &fl) ==
                     bytes(mine.begin(), mine.begin() + len);
        }
        std::printf("%s, 10000 random (key, IV, 0-1000 bytes): %d equal to OpenSSL\n", name.c_str(),
                    equal);
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf
pdftotext -layout nistspecialpublication800-38a.pdf
g++ -std=c++17 -O2 -Wall -Wextra vectors.cpp -o vectors -lcrypto && ./vectors
# -> F.5.1 CTR-AES128.Encrypt: counter 4/4, keystream 4/4, output 4/4
# -> F.5.2 CTR-AES128.Decrypt: counter 4/4, keystream 4/4, output 4/4
# -> F.5.3 CTR-AES192.Encrypt: counter 4/4, keystream 4/4, output 4/4
# -> F.5.4 CTR-AES192.Decrypt: counter 4/4, keystream 4/4, output 4/4
# -> F.5.5 CTR-AES256.Encrypt: counter 4/4, keystream 4/4, output 4/4
# -> F.5.6 CTR-AES256.Decrypt: counter 4/4, keystream 4/4, output 4/4
# -> T_1 f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff
# -> O_1 ec8cdf7398607cb0f2d21675ea9ea1e4
# -> P_1 6bc1bee22e409f96e93d7e117393172a
# -> C_1 874d6191b620e3261bef6864990db6ce
# -> T_2 f0f1f2f3f4f5f6f7f8f9fafbfcfdff00
# -> O_2 362b7c3c6773516318a077d7fc5073ae
# -> P_2 ae2d8a571e03ac9c9eb76fac45af8e51
# -> C_2 9806f66b7970fdff8617187bb9fffdff
# -> T_1 f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff, P encrypted, blocks 1-4 equal to F.5.1 C:
# -> inc_last(t, 1) T_2 f0f1f2f3f4f5f6f7f8f9fafbfcfdfe00: yes no no no
# -> inc32          T_2 f0f1f2f3f4f5f6f7f8f9fafbfcfdff00: yes yes yes yes
# -> inc128         T_2 f0f1f2f3f4f5f6f7f8f9fafbfcfdff00: yes yes yes yes
# -> T_1 f0f1f2f3f4f5f6f7f8f9fafbffffffff, P encrypted, blocks 1-4 equal to OpenSSL aes-128-ctr:
# -> inc_last(t, 1) T_2 f0f1f2f3f4f5f6f7f8f9fafbffffff00: yes no no no
# -> inc32          T_2 f0f1f2f3f4f5f6f7f8f9fafb00000000: yes no no no
# -> inc128         T_2 f0f1f2f3f4f5f6f7f8f9fafc00000000: yes yes yes yes
# -> T_3 = inc128(inc128(T_1)) = f0f1f2f3f4f5f6f7f8f9fafbfcfdff01
# -> input      from  bytes  encrypt  decrypt  unused  output equal to
# -> P          T_1      64        4        0       0  C: yes
# -> C          T_1      64        4        0       0  P: yes
# -> P[0..36]   T_1      37        3        0      11  C[0..36]: yes
# -> C[32..47]  T_3      16        1        0       0  P[32..47]: yes
# -> EVP aes-128-ctr on P[0..36]: Update 37 bytes, Final_ex 0 bytes, equal to C[0..36]: yes
# -> aes-128-ctr, 10000 random (key, IV, 0-1000 bytes): 10000 equal to OpenSSL
# -> aes-192-ctr, 10000 random (key, IV, 0-1000 bytes): 10000 equal to OpenSSL
# -> aes-256-ctr, 10000 random (key, IV, 0-1000 bytes): 10000 equal to OpenSSL
```

</details>

- **Sáu dòng F.5**: với mỗi ví dụ, 4 counter block do `ctr::inc128` sinh ra trùng các dòng `Input Block`, 4 block keystream trùng các dòng `Output Block`. Kết quả của `xor_stream` trùng `Ciphertext` ở ví dụ Encrypt và trùng `Plaintext` ở ví dụ Decrypt. Ví dụ Decrypt dùng đúng lời gọi `xor_stream` của ví dụ Encrypt.
- **Hai block đầu của F.5.1**: $T_2$ = `...fdff00`. Byte 15 tràn từ `ff` về `00` và nhớ 1 sang byte 14, nên `fe` thành `ff`.
- **Bảng thứ nhất** mã hóa bản rõ F.5.1 với ba hàm tăng counter. `inc_last(t, 1)` chỉ tăng byte cuối và bỏ phần nhớ, nên sai từ block 2. `inc32` đúng cả 4 block như `inc128`: trong 4 block, counter của F.5.1 không tràn khỏi 4 byte cuối. Vì vậy vector F.5 không phân biệt được `inc32` với `inc128`.
- **Bảng thứ hai** đổi $T_1$ để 4 byte cuối là `ffffffff`, rồi so với OpenSSL. `inc32` quấn 4 byte cuối về 0 và giữ nguyên 12 byte đầu. `inc128` nhớ sang byte 11. Chỉ `inc128` trùng OpenSSL, và mục 4.2 giải thích vì sao.
- **Dòng $T_3$**: `...fdff01`, đúng dòng `Input Block` thứ ba của F.5.1.
- **Bảng số lần gọi**: cột `encrypt` đếm số lần gọi $E_K$, cột `decrypt` đếm số lần gọi $D_K$. Mã hóa 64 byte và giải mã 64 byte đều gọi $E_K$ 4 lần và $D_K$ 0 lần. Bản rõ 37 byte cần 3 lần gọi, vì 37 = 16 + 16 + 5, và 11 byte cuối của $O_3$ bị bỏ. 37 byte ra trùng 37 byte đầu của bản mã F.5.1. Giải mã riêng byte 32 tới 47 từ $T_3$ chỉ cần 1 lần gọi, và ra đúng block bản rõ thứ ba.
- **Dòng EVP**: với bản rõ 37 byte, `EVP_EncryptUpdate` ghi đủ 37 byte, còn `EVP_EncryptFinal_ex` ghi 0 byte, vì CTR không có padding.
- **Ba dòng cuối**: với khóa, IV, dữ liệu và độ dài từ 0 tới 1000 byte ngẫu nhiên (seed cố định), thư viện trùng OpenSSL 10000 trên 10000 lần, cho cả ba độ dài khóa. Mỗi lần thử mã hóa tối đa 1000 byte, chưa tới 64 block. Vì vậy 4 byte cuối của một $T_1$ ngẫu nhiên chỉ tràn khi chúng lớn hơn $2^{32} - 64$, với xác suất dưới $64 / 2^{32} = 2^{-26}$ mỗi lần thử. Phép so này gần như chắc chắn không gặp lần tràn nào, nên không phân biệt được `inc32` với `inc128`. Bảng thứ hai làm việc đó.

## 4. Counter block

SP 800-38A không quy định counter block có dạng nào. Nó chỉ đòi các counter block khác nhau, và không chỉ trong một message: "across all of the messages that are encrypted under the given key, all of the counters must be distinct" ([SP 800-38A mục 6.5](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=22)). Mỗi giao thức chọn một bố cục và một hàm tăng. Bên gửi và bên nhận phải chọn giống hệt nhau tới từng bit, vì bên nhận không kiểm counter block mà chỉ dựng lại nó.

### 4.1. Bố cục counter block

Hình dưới đây so bốn bố cục hay gặp. Phần xanh là phần được tăng giữa các block của một message, phần xám giữ nguyên trong message đó:

<p align="center">
  <img src="images/counter_blocks.svg" alt="Bốn thanh 16 byte. OpenSSL aes-128-ctr tăng cả 16 byte. SP 800-38A phụ lục B.2 dùng 8 byte nonce và 8 byte counter. RFC 3686 dùng 4 byte nonce, 8 byte IV và 4 byte counter bắt đầu từ 1. GCM với IV 96 bit dùng 12 byte IV và 4 byte counter, giá trị 1 là J0, dữ liệu bắt đầu từ 2">
</p>

Bảng dưới ghi từng trường của bốn bố cục đó theo thứ tự byte, thêm bố cục của CCM với nonce 12 byte như trong TLS 1.3 (mục 9):

<div align="center">

| Bố cục | Byte | Trường | Giá trị | Nguồn |
|:---|:---|:---|:---|:---|
| OpenSSL `aes-*-ctr` | 0-15 | `-iv`, chính là $T_1$ | người gọi chọn; mỗi block cộng 1 vào cả 16 byte | mục 4.2 |
| SP 800-38A, cách thứ hai | 0-7 | nonce $N$ | khác nhau giữa các message | [phụ lục B.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=26) |
| | 8-15 | $[j]_{64}$ | $j = 1, 2, \ldots, n$, với $n < 2^{64}$ | phụ lục B.2 |
| RFC 3686 (IPsec ESP) | 0-3 | Nonce | gán cho mỗi security association, không đoán trước được | [mục 4](https://www.rfc-editor.org/rfc/rfc3686#section-4) |
| | 4-11 | IV | không lặp lại với cùng khóa; mỗi packet một IV | [mục 3.1](https://www.rfc-editor.org/rfc/rfc3686#section-3.1) |
| | 12-15 | Block Counter | bắt đầu từ 1, big-endian | mục 4 |
| GCM, IV 96 bit | 0-11 | IV | không lặp lại với cùng khóa; TLS 1.3 lấy iv XOR số thứ tự record (sequence number) | [SP 800-38D mục 7.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=23), [RFC 8446 mục 5.3](https://www.rfc-editor.org/rfc/rfc8446#section-5.3) |
| | 12-15 | số đếm 32 bit | 1 cho $J_0$, block dữ liệu đầu tiên dùng 2 | SP 800-38D mục 7.1 |
| CCM, nonce 12 byte | 0 | Flags | `02`: 3 bit thấp ghi số byte của chỉ số trừ 1, các bit khác 0 | [SP 800-38C phụ lục A.3](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=20) |
| | 1-12 | nonce | TLS 1.3 lấy iv XOR số thứ tự record, như GCM | [RFC 5116 mục 5.3](https://www.rfc-editor.org/rfc/rfc5116#section-5.3) |
| | 13-15 | chỉ số $i$, 24 bit | 0 cho MAC, block dữ liệu đầu tiên dùng 1 | [SP 800-38C mục 6.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=16) |

</div>

Chữ IV mang ba nghĩa trong bảng. Với `openssl enc -iv` và EVP của OpenSSL, IV là cả $T_1$, 16 byte. Với RFC 3686, IV là trường 8 byte ở giữa counter block. Với GCM, IV là 12 byte đầu, mà TLS 1.3 gọi là nonce. Note dùng tên của chuẩn đang nói tới.

GCM và CCM dành giá trị đầu của phần đếm cho tag. GCM mã hóa kết quả GHASH thành tag bằng block keystream $E_K(J_0)$, với $J_0$ là counter block có số đếm 1, nên dữ liệu bắt đầu từ 2. CCM mã hóa MAC bằng block keystream của chỉ số 0, nên dữ liệu bắt đầu từ 1 (mục 9).

Ở cách thứ hai của phụ lục B.2, nonce chiếm $b/2$ bit đầu, với $b = 128$ là độ dài block, và phần đếm chiếm $m = 64$ bit còn lại: $T_j = N \,|\, [j]_m$. Cách thứ nhất của phụ lục này không dùng nonce: các message dưới một khóa được coi như nối thành một message dài, và counter block chạy tiếp từ message trước. RFC 3686 viết cùng bố cục dưới dạng giả mã (pseudocode): `CTRBLK := NONCE || IV || ONE` ([RFC 3686 mục 2.1](https://www.rfc-editor.org/rfc/rfc3686#section-2.1)).

Chương trình dưới đây chạy cả chín vector ở [RFC 3686 mục 6](https://www.rfc-editor.org/rfc/rfc3686#section-6). Với mỗi vector, nó ghép nonce, IV và số đếm bắt đầu từ 1, tăng bằng `ctr::inc32`, rồi so từng counter block, từng block keystream và bản mã với RFC. Cuối cùng nó thử bắt đầu số đếm từ 0:

<details>
<summary>Code</summary>

```cpp
// RFC 3686 counter blocks: nonce (4 bytes) || IV (8 bytes) || 32-bit block
// counter starting at 1, incremented with ctr::inc32. Checks every counter
// block, key stream block and ciphertext of the nine test vectors of RFC 3686
// section 6, then repeats the ciphertext check with the counter starting at 0.
//   g++ -std=c++17 -O2 -Wall -Wextra rfc3686.cpp -o rfc3686 && ./rfc3686
#include "code/ctr.hpp"

#include <cctype>
#include <cstdio>
#include <fstream>
#include <map>
#include <vector>

using bytes = std::vector<std::uint8_t>;
using fields = std::map<std::string, bytes>;

// One map per test vector, from field name (lower case, spaces removed, e.g.
// "counterblock(2)") to its bytes. A line starting with ':' continues the
// previous field. Lines that are not hex ("Plaintext String") are skipped.
std::vector<fields> parse(const char* path) {
    std::ifstream f(path);
    std::vector<fields> v;
    std::string line, name;
    while (std::getline(f, line) && line.rfind("7.  ", 0) != 0) {
        if (line.find("Test Vector #") != std::string::npos) {
            v.emplace_back();
            continue;
        }
        const auto colon = line.find(':');
        if (v.empty() || colon == std::string::npos || line.find('\'') != std::string::npos)
            continue;
        std::string head;
        for (char c : line.substr(0, colon))
            if (c != ' ')
                head += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (!head.empty())
            name = head;
        const bytes b = aes::from_hex(line.substr(colon + 1));
        v.back()[name].insert(v.back()[name].end(), b.begin(), b.end());
    }
    return v;
}

ctr::block first_block(fields& t, std::uint8_t start) {
    bytes b = t["nonce"];
    b.insert(b.end(), t["aes-ctriv"].begin(), t["aes-ctriv"].end());
    b.insert(b.end(), {0, 0, 0, start});
    return aes::load(b.data());
}

bool ciphertext_ok(fields& t, std::uint8_t start) {
    const aes k(t["aeskey"].data(), t["aeskey"].size());
    bytes out(t["plaintext"].size());
    ctr::xor_stream(k, first_block(t, start), t["plaintext"].data(), out.data(), out.size(), ctr::inc32);
    return out == t["ciphertext"];
}

int main() {
    std::vector<fields> v = parse("rfc3686.txt");
    std::printf("%zu test vectors\n", v.size());
    int still = 0;
    for (std::size_t i = 0; i < v.size(); ++i) {
        fields& t = v[i];
        const aes k(t["aeskey"].data(), t["aeskey"].size());
        ctr::block cb = first_block(t, 1);
        int n = 0, cb_ok = 0, ks_ok = 0;
        for (; t.count("counterblock(" + std::to_string(n + 1) + ")"); ++n, ctr::inc32(cb)) {
            const std::string j = "(" + std::to_string(n + 1) + ")";
            const ctr::block ks = k.encrypt(cb);
            cb_ok += bytes(cb.begin(), cb.end()) == t["counterblock" + j];
            ks_ok += bytes(ks.begin(), ks.end()) == t["keystream" + j];
        }
        std::printf("#%zu AES-%zu %2zu bytes: counter blocks %d/%d, key streams %d/%d, ciphertext %s\n",
                    i + 1, 8 * t["aeskey"].size(), t["plaintext"].size(), cb_ok, n, ks_ok, n,
                    ciphertext_ok(t, 1) ? "ok" : "WRONG");
        still += ciphertext_ok(t, 0);
    }
    const ctr::block b = first_block(v[1], 1);
    std::printf("#2 counter block 1: nonce %s | IV %s | block counter %s\n", aes::to_hex(&b[0], 4).c_str(),
                aes::to_hex(&b[4], 8).c_str(), aes::to_hex(&b[12], 4).c_str());
    std::printf("block counter starting at 0: %d of %zu ciphertexts still match\n", still, v.size());
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://www.rfc-editor.org/rfc/rfc3686.txt
g++ -std=c++17 -O2 -Wall -Wextra rfc3686.cpp -o rfc3686 && ./rfc3686
# -> 9 test vectors
# -> #1 AES-128 16 bytes: counter blocks 1/1, key streams 1/1, ciphertext ok
# -> #2 AES-128 32 bytes: counter blocks 2/2, key streams 2/2, ciphertext ok
# -> #3 AES-128 36 bytes: counter blocks 3/3, key streams 3/3, ciphertext ok
# -> #4 AES-192 16 bytes: counter blocks 1/1, key streams 1/1, ciphertext ok
# -> #5 AES-192 32 bytes: counter blocks 2/2, key streams 2/2, ciphertext ok
# -> #6 AES-192 36 bytes: counter blocks 3/3, key streams 3/3, ciphertext ok
# -> #7 AES-256 16 bytes: counter blocks 1/1, key streams 1/1, ciphertext ok
# -> #8 AES-256 32 bytes: counter blocks 2/2, key streams 2/2, ciphertext ok
# -> #9 AES-256 36 bytes: counter blocks 3/3, key streams 3/3, ciphertext ok
# -> #2 counter block 1: nonce 006cb6db | IV c0543b59da48d90b | block counter 00000001
# -> block counter starting at 0: 0 of 9 ciphertexts still match
```

</details>

- **Chín vector** gồm ba vector cho mỗi độ dài khóa 128, 192 và 256 bit. Bản rõ dài 16, 32 và 36 byte, tức 1, 2 và 3 block, nên vector 36 byte kiểm cả block cuối bị cắt. Mọi counter block, mọi block keystream và cả chín bản mã đều trùng.
- **Counter block đầu của vector #2** tách đúng ba trường: nonce `006cb6db`, IV `c0543b59da48d90b`, số đếm `00000001`.
- **Bắt đầu từ 0** thì 0 trên 9 bản mã còn trùng. Block đầu dùng $E_K$ của counter block `...00000000`, giá trị mà RFC không bao giờ dùng, và mọi block sau lệch một bước. Chương trình không báo lỗi gì, vì bên nhận không có gì để kiểm: bản rõ chỉ ra sai. Một MAC tính trên bản mã cũng không bắt được lỗi này (lab ở mục 6 và mục 9).

Các vector của RFC 3686 dài tối đa 3 block bắt đầu từ 1, nên số đếm 32 bit không bao giờ tràn. Chúng kiểm bố cục và giá trị đầu, không kiểm độ rộng của phép tăng.

### 4.2. Hàm tăng counter

Hàm tăng chuẩn (standard incrementing function) của [SP 800-38A phụ lục B.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=25) coi $m$ bit được chọn của block là một số nguyên $x$, và trả về $[x + 1 \bmod 2^m]_m$. Phần $m$ bit đó có thể là cả block hay một phần của block. Trong một message, các counter block khác nhau nếu số block $n \le 2^m$. GCM dùng hàm $\mathrm{inc}_s$ của [SP 800-38D mục 6.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=19), với $s = 32$:

$$
\mathrm{inc}_s(X) = \mathrm{MSB}_{\mathrm{len}(X) - s}(X) \,\|\, [\,\mathrm{int}(\mathrm{LSB}_s(X)) + 1 \bmod 2^s\,]_s
$$

$\mathrm{inc}_{32}$ tăng 32 bit cuối modulo $2^{32}$ và giữ nguyên 96 bit đầu. `ctr::inc32` cài đúng hàm này. `ctr::inc128` là hàm tăng chuẩn với $m = 128$. Hai hàm cho cùng kết quả cho tới khi 32 bit cuối tràn. Ví dụ, sau `...0a0b fffffffe` hai bước, `inc128` cho `...0a0c 00000000`, còn `inc32` cho `...0a0b 00000000`.

OpenSSL tăng cả 128 bit, dù hàm assembly của nó chỉ đếm 32 bit. Hàm `aesni_ctr32_encrypt_blocks` "operates on 32-bit counter and does not update *ivec!" ([aesni-x86_64.pl dòng 1195-1196](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aesni-x86_64.pl#L1195-L1196)). Phần nhớ do hàm C `CRYPTO_ctr128_encrypt_ctr32` lo. Nó cắt mỗi lần gọi đúng tại chỗ 32 bit cuối tràn, rồi cộng 1 vào 96 bit đầu bằng `ctr96_inc` ([ctr128.c dòng 182-192](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ctr128.c#L182-L192)):

```c
        ctr32 += (u32)blocks;
        if (ctr32 < blocks) {
            blocks -= ctr32;
            ctr32 = 0;
        }
        (*func) (in, out, blocks, key, ivec);
        /* (*ctr) does not update ivec, caller does: */
        PUTU32(ivec + 12, ctr32);
        /* ... overflow was detected, propagate carry. */
        if (ctr32 == 0)
            ctr96_inc(ivec);
```

`ctr32` là 32 bit cuối của counter block, `blocks` là số block cần mã hóa. Nếu `ctr32 + blocks` tràn, `blocks` bị cắt còn số block tới chỗ tràn, và vòng lặp ngoài xử lý phần còn lại.

Khi có AES-NI, provider của OpenSSL gắn `aesni_ctr32_encrypt_blocks` vào `stream.ctr` ([cipher_aes_hw_aesni.inc dòng 36-45](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_hw_aesni.inc#L36-L45)). `ossl_cipher_hw_generic_ctr` gọi `CRYPTO_ctr128_encrypt_ctr32` khi `stream.ctr` có giá trị, và gọi `CRYPTO_ctr128_encrypt` khi không có ([ciphercommon_hw.c dòng 111-125](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_hw.c#L111-L125)). Hàm `CRYPTO_ctr128_encrypt` mã hóa từng block bằng hàm mã hóa một block, và tăng counter block bằng `ctr128_inc`, phép cộng 1 vào cả 16 byte ([ctr128.c dòng 26-37](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ctr128.c#L26-L37)).

Chương trình dưới đây lấy keystream của OpenSSL bằng cách mã hóa các byte 0, rồi so với $E_K(T_j)$ của thư viện theo `inc128` và theo `inc32`. Nó thử ba trường hợp: counter sắp tràn 32 bit, 1 MiB vượt qua chỗ tràn, và counter tràn cả 128 bit. Nó chạy với AES-NI, rồi với `OPENSSL_ia32cap` xóa bit AES-NI. Khi đó OpenSSL dùng bản bit-sliced bsaes, viết bằng lệnh SSSE3, nên vẫn gắn được một hàm vào `stream.ctr` ([aes_platform.h dòng 145-151](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/crypto/aes_platform.h#L145-L151)). Lần chạy thứ ba xóa thêm bit SSSE3, để OpenSSL rơi về `CRYPTO_ctr128_encrypt` và `AES_encrypt` từng block. Cú pháp của biến này ở [aes.md](../aes/aes.md) mục 10.3. Cuối cùng, gdb đếm số lần ba hàm của libcrypto được gọi, để biết mỗi lần chạy đi qua nhánh nào:

<details>
<summary>Code</summary>

```cpp
// Which counter increment OpenSSL EVP aes-128-ctr uses: its keystream is
// compared with E_K(T_j) from code/ctr.hpp under inc128 and inc32, near the
// 32-bit wrap, over 1 MiB in one call and in many calls, and at the 2^128 wrap.
//   g++ -std=c++17 -O2 -Wall -Wextra openssl_ctr.cpp -o openssl_ctr -lcrypto && ./openssl_ctr
#include "code/ctr.hpp"

#include <openssl/evp.h>

#include <cstdio>
#include <random>
#include <vector>

using bytes = std::vector<std::uint8_t>;

const bytes key = aes::from_hex("2b7e151628aed2a6abf7158809cf4f3c");

// OpenSSL output for zero input of len bytes, fed in pieces of the given sizes
// (one piece of len bytes when sizes is empty). ok = all EVP calls returned 1.
bytes openssl_stream(const bytes& t1, std::size_t len, const std::vector<int>& sizes, bool& ok) {
    bytes in(len), out(len);
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    ok = EVP_EncryptInit_ex(c, EVP_aes_128_ctr(), nullptr, key.data(), t1.data()) == 1;
    std::size_t done = 0;
    for (std::size_t i = 0; done < len; ++i) {
        const int n = sizes.empty() ? static_cast<int>(len) : sizes[i];
        int outl = 0;
        ok = ok && EVP_EncryptUpdate(c, out.data() + done, &outl, in.data() + done, n) == 1 && outl == n;
        done += n;
    }
    EVP_CIPHER_CTX_free(c);
    return out;
}

bytes lib_stream(const bytes& t1, std::size_t len, ctr::next_fn next) {
    bytes in(len), out(len);
    ctr::xor_stream(aes(key.data(), 16), aes::load(t1.data()), in.data(), out.data(), len, next);
    return out;
}

const char* yn(bool b) { return b ? "yes" : "no"; }

int main() {
    bool ok;
    std::puts("1. T_1 = 000102030405060708090a0b fffffffe, 4 blocks");
    const bytes t1 = aes::from_hex("000102030405060708090a0b fffffffe");
    const bytes ossl = openssl_stream(t1, 64, {}, ok);
    const bytes s128 = lib_stream(t1, 64, ctr::inc128), s32 = lib_stream(t1, 64, ctr::inc32);
    ctr::block a = aes::load(t1.data()), b = a;
    for (int j = 0; j < 4; ++j) {
        const auto same = [&](const bytes& s) { return std::equal(&s[16 * j], &s[16 * j + 16], &ossl[16 * j]); };
        std::printf("   j=%d inc128 %s  inc32 %s  OpenSSL==inc128 %-3s OpenSSL==inc32 %s\n", j + 1,
                    aes::to_hex(a).c_str(), aes::to_hex(b).c_str(), yn(same(s128)), yn(same(s32)));
        ctr::inc128(a);
        ctr::inc32(b);
    }

    std::puts("2. T_1 = 000102030405060708090a0b ffffff00, 1 MiB");
    const bytes t2 = aes::from_hex("000102030405060708090a0b ffffff00");
    const std::size_t len = 1 << 20;
    std::mt19937 rng(1);
    std::uniform_int_distribution<int> size(1, 4096);
    std::vector<int> sizes;
    for (std::size_t sum = 0; sum < len; sum += sizes.back())
        sizes.push_back(static_cast<int>(std::min<std::size_t>(size(rng), len - sum)));
    const bytes one = openssl_stream(t2, len, {}, ok);
    const bytes many = openssl_stream(t2, len, sizes, ok);
    const bytes l128 = lib_stream(t2, len, ctr::inc128), l32 = lib_stream(t2, len, ctr::inc32);
    std::size_t first = 0;
    while (std::equal(&l128[first], &l128[first + 16], &l32[first]))
        first += 16;
    std::printf("   inc128 and inc32 first differ at block %zu of %zu\n", first / 16 + 1, len / 16);
    std::printf("   one call:  == inc128 %s, == inc32 %s\n", yn(one == l128), yn(one == l32));
    std::printf("   %zu calls of 1..4096 bytes (%zu not a multiple of 16): == inc128 %s, == inc32 %s\n",
                sizes.size(), std::count_if(sizes.begin(), sizes.end(), [](int n) { return n % 16; }),
                yn(many == l128), yn(many == l32));

    std::puts("3. T_1 = ff * 16, 2 blocks");
    const bytes t3(16, 0xff);
    const bytes w = openssl_stream(t3, 32, {}, ok);
    const aes::block e0 = aes(key.data(), 16).encrypt(aes::block{});
    std::printf("   EVP calls returned 1: %s\n", yn(ok));
    std::printf("   block 2 = %s\n", aes::to_hex(&w[16], 16).c_str());
    std::printf("   E_K(0)  = %s  equal: %s\n", aes::to_hex(e0).c_str(),
                yn(std::equal(e0.begin(), e0.end(), &w[16])));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra openssl_ctr.cpp -o openssl_ctr -lcrypto && ./openssl_ctr | tee aesni.txt
# -> 1. T_1 = 000102030405060708090a0b fffffffe, 4 blocks
# ->    j=1 inc128 000102030405060708090a0bfffffffe  inc32 000102030405060708090a0bfffffffe  OpenSSL==inc128 yes OpenSSL==inc32 yes
# ->    j=2 inc128 000102030405060708090a0bffffffff  inc32 000102030405060708090a0bffffffff  OpenSSL==inc128 yes OpenSSL==inc32 yes
# ->    j=3 inc128 000102030405060708090a0c00000000  inc32 000102030405060708090a0b00000000  OpenSSL==inc128 yes OpenSSL==inc32 no
# ->    j=4 inc128 000102030405060708090a0c00000001  inc32 000102030405060708090a0b00000001  OpenSSL==inc128 yes OpenSSL==inc32 no
# -> 2. T_1 = 000102030405060708090a0b ffffff00, 1 MiB
# ->    inc128 and inc32 first differ at block 257 of 65536
# ->    one call:  == inc128 yes, == inc32 no
# ->    526 calls of 1..4096 bytes (491 not a multiple of 16): == inc128 yes, == inc32 no
# -> 3. T_1 = ff * 16, 2 blocks
# ->    EVP calls returned 1: yes
# ->    block 2 = 7df76b0c1ab899b33e42f047b91b546f
# ->    E_K(0)  = 7df76b0c1ab899b33e42f047b91b546f  equal: yes
OPENSSL_ia32cap="~0x200000000000000:~0" ./openssl_ctr | diff aesni.txt - && echo same output
# -> same output
OPENSSL_ia32cap="~0x200020000000000:~0" ./openssl_ctr | diff aesni.txt - && echo same output
# -> same output
hits() { gdb -q -batch -ex start -ex "break CRYPTO_ctr128_encrypt" -ex "break CRYPTO_ctr128_encrypt_ctr32" -ex "break AES_encrypt" -ex "ignore 2 1000000000" -ex "ignore 3 1000000000" -ex "ignore 4 1000000000" -ex "run > /dev/null" -ex "info breakpoints" ./openssl_ctr | awk '/^[0-9]+ +breakpoint/ { if (f) print f, h; f = $NF; h = 0 } /already hit/ { h = $4 } END { print f, h }'; }
hits
# -> <CRYPTO_ctr128_encrypt> 0
# -> <CRYPTO_ctr128_encrypt_ctr32> 529
# -> <AES_encrypt> 0
OPENSSL_ia32cap="~0x200000000000000:~0" hits
# -> <CRYPTO_ctr128_encrypt> 0
# -> <CRYPTO_ctr128_encrypt_ctr32> 529
# -> <AES_encrypt> 585
OPENSSL_ia32cap="~0x200020000000000:~0" hits
# -> <CRYPTO_ctr128_encrypt> 529
# -> <CRYPTO_ctr128_encrypt_ctr32> 0
# -> <AES_encrypt> 131078
python3 -c 'print(1 + 1 + 526 + 1, 4 + 2 * 65536 + 2)'
# -> 529 131078
```

</details>

- **Trường hợp 1**: block 1 và 2 giống nhau ở cả hai hàm. Ở block 3, `inc128` nhớ sang byte 11 (`0b` thành `0c`), còn `inc32` quấn 4 byte cuối về `00000000`. OpenSSL chỉ trùng `inc128`.
- **Trường hợp 2**: từ `ffffff00`, 32 bit cuối tràn sau 256 lần tăng, nên hai hàm khác nhau từ block 257. Một lần gọi 1 MiB và 526 lần gọi với độ dài ngẫu nhiên đều trùng `inc128`. 491 lần gọi trong số đó không chia hết cho 16, nên phép thử cũng kiểm việc OpenSSL giữ phần block dở giữa hai lần gọi (mục 4.3).
- **Trường hợp 3**: $T_1$ là 16 byte `ff`. OpenSSL trả về thành công, và block keystream thứ hai là $E_K$ của 16 byte 0. Counter quấn modulo $2^{128}$ mà không báo lỗi. Comment ở [ctr128.c dòng 68-71](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ctr128.c#L68-L71) nói rõ: "This implementation takes NO responsibility for checking that the counter doesn't overflow into the rest of the IV when incremented."
- **Hai lần chạy với `OPENSSL_ia32cap`** cho output y hệt lần chạy đầu (`diff` không in gì).
- **Số lần gọi đo bằng gdb**: 529 là số lần gọi `EVP_EncryptUpdate`: 1 ở trường hợp 1, 1 + 526 ở trường hợp 2, và 1 ở trường hợp 3. Mỗi lần gọi vào đúng một trong hai hàm `CRYPTO_ctr128_*`.
- **gdb, có AES-NI**: cả 529 lần đi qua `CRYPTO_ctr128_encrypt_ctr32`, và `AES_encrypt` không được gọi lần nào.
- **gdb, xóa bit AES-NI**: cả 529 lần vẫn đi qua `CRYPTO_ctr128_encrypt_ctr32`, vì OpenSSL gắn bản bsaes vào `stream.ctr` ([cipher_aes_hw.c dòng 90-95](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_hw.c#L90-L95)). `AES_encrypt` được gọi 585 lần. Hàm bsaes chỉ mã hóa song song khi được gọi với từ 8 block trở lên. Được gọi với ít hơn 8 block, nó gọi `AES_encrypt` cho từng block ([bsaes-x86_64.pl dòng 1968-1969](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/bsaes-x86_64.pl#L1968-L1969), [2106-2122](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/bsaes-x86_64.pl#L2106-L2122)). `CRYPTO_ctr128_encrypt_ctr32` gọi nó với ít block như vậy khi mã hóa block dở ở cuối một lần gọi `EVP_EncryptUpdate` (mục 4.3), khi cắt ở chỗ tràn 32 bit, và khi dữ liệu ngắn. Lab không đếm riêng từng loại.
- **gdb, xóa cả SSSE3**: cả 529 lần đi qua `CRYPTO_ctr128_encrypt`, và `AES_encrypt` được gọi 131078 lần, mỗi block một lần: 4 block, hai lần 65536 block, và 2 block.

Vậy cả hai nhánh đều tăng counter block theo 128 bit: nhánh 32 bit cộng phần nhớ bằng `ctr96_inc`, nhánh còn lại cộng thẳng 16 byte. Một giao thức dùng `inc32`, như RFC 3686 hay GCM, chỉ dùng được `aes-128-ctr` của OpenSSL khi 32 bit cuối không tràn trong một message, vì chỉ khi đó `inc32` và `inc128` cho cùng các counter block. Mục 8.1 cho thấy giới hạn độ dài của RFC 3686 và của GCM với IV 96 bit bảo đảm điều đó (suy luận từ các giới hạn đó, không đo). Với IV khác 96 bit, GCM tính $J_0$ bằng GHASH trên IV ([SP 800-38D mục 7.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=23), bước 2), nên 32 bit cuối của $J_0$ không cố định ở 1. Khi đó số đếm có thể tràn ngay trong một message ngắn, và chỉ `inc32` cho đúng bản mã GCM.

### 4.3. Trạng thái giữa hai lần gọi

`xor_stream` luôn bắt đầu ở đầu một block keystream. API mã hóa theo luồng như `EVP_EncryptUpdate` nhận dữ liệu theo từng đoạn có độ dài bất kỳ, nên phải nhớ vị trí trong keystream giữa hai lần gọi. `CRYPTO_ctr128_encrypt_ctr32` nhớ ba giá trị ([ctr128.c dòng 62-72](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ctr128.c#L62-L72)), và provider giữ chúng trong context giữa hai lần gọi ([ciphercommon_hw.c dòng 111-125](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_hw.c#L111-L125)):

- `ivec`: counter block kế tiếp chưa dùng.
- `ecount_buf`: block keystream đang dùng dở.
- `*num`: số byte của `ecount_buf` đã dùng, từ 0 tới 15.

Đầu mỗi lần gọi, hàm dùng nốt phần còn lại của `ecount_buf` ([ctr128.c dòng 158-164](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ctr128.c#L158-L164)):

```c
   n = *num;

    while (n && len) {
        *(out++) = *(in++) ^ ecount_buf[n];
        --len;
        n = (n + 1) % 16;
    }
```

Sau đó nó mã hóa các block đủ 16 byte như ở mục 4.2. Nếu còn dư vài byte, nó mã hóa thêm một counter block vào `ecount_buf`, tăng `ivec`, XOR các byte còn lại, rồi ghi số byte đã dùng vào `*num` ([dòng 198-211](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ctr128.c#L198-L211)). Cũng theo cách đó, muốn mã hóa hay giải mã từ byte $k$ của message thì dùng counter block $T_1 + \lfloor k/16 \rfloor$, và bỏ $k \bmod 16$ byte đầu của block keystream đó.

Chương trình dưới đây gọi `EVP_EncryptUpdate` trên byte 0 tới 19, rồi trên byte 20 tới 31 của bản rõ F.5.1. Sau mỗi lần gọi, nó in `num` bằng `EVP_CIPHER_CTX_get_num` ([EVP_EncryptInit.pod dòng 583-587](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/EVP_EncryptInit.pod#L583-L587)) và `ivec` bằng `EVP_CIPHER_CTX_get_updated_iv` ([EVP_CIPHER_CTX_get_original_iv.pod dòng 26-35](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/EVP_CIPHER_CTX_get_original_iv.pod#L26-L35)). Sau đó nó giải mã byte 20 tới 36 của bản mã F.5.1 bằng `xor_stream` theo quy tắc trên, rồi thử lại mà không bỏ byte nào:

<details>
<summary>Code</summary>

```cpp
// The state an OpenSSL aes-128-ctr context keeps between EVP_EncryptUpdate
// calls, and how to start CTR decryption at byte 20 with ctr::xor_stream.
//   g++ -std=c++17 -O2 -Wall -Wextra state.cpp -o state -lcrypto && ./state
#include "code/ctr.hpp"

#include <openssl/evp.h>

#include <algorithm>
#include <cstdio>
#include <vector>

int main() {
    // SP 800-38A Appendix F.5.1 CTR-AES128.Encrypt, blocks 1-3.
    const auto key = aes::from_hex("2b7e151628aed2a6abf7158809cf4f3c");
    const auto t1_bytes = aes::from_hex("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
    const auto p = aes::from_hex("6bc1bee22e409f96e93d7e117393172a ae2d8a571e03ac9c9eb76fac45af8e51"
                                 "30c81c46a35ce411e5fbc1191a0a52ef");
    const auto c = aes::from_hex("874d6191b620e3261bef6864990db6ce 9806f66b7970fdff8617187bb9fffdff"
                                 "5ae4df3edbd5d35e5b4f09020db03eab");
    const aes::block t1 = aes::load(t1_bytes.data());
    aes::block t2 = t1, t3;
    ctr::inc128(t2);
    t3 = t2;
    ctr::inc128(t3);
    std::printf("T_2 = %s\nT_3 = %s\n", aes::to_hex(t2).c_str(), aes::to_hex(t3).c_str());

    // 1. EVP_EncryptUpdate on plaintext bytes 0-19, then on bytes 20-31.
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    EVP_EncryptInit_ex(ctx, EVP_aes_128_ctr(), nullptr, key.data(), t1_bytes.data());
    std::uint8_t out[32], iv[16];
    const int cut[3] = {0, 20, 32};
    for (int i = 0; i < 2; ++i) {
        int written = 0;
        EVP_EncryptUpdate(ctx, out + cut[i], &written, p.data() + cut[i], cut[i + 1] - cut[i]);
        EVP_CIPHER_CTX_get_updated_iv(ctx, iv, sizeof iv);
        std::printf("update bytes %d-%d: wrote %d, num = %d, iv = %s\n", cut[i], cut[i + 1] - 1,
                    written, EVP_CIPHER_CTX_get_num(ctx), aes::to_hex(iv, 16).c_str());
    }
    EVP_CIPHER_CTX_free(ctx);
    std::printf("32 bytes equal F.5.1 ciphertext 0-31: %s\n",
                std::equal(out, out + 32, c.begin()) ? "yes" : "no");

    // 2. Decrypt ciphertext bytes 20-36: counter block T_1 + 20/16, drop the
    // first 20 % 16 keystream bytes (xor_stream starts at a block boundary,
    // so feed it 20 % 16 filler bytes first and throw their output away).
    const aes k(key.data(), 16);
    const std::size_t start = 20, len = 17, skip = start % 16;
    aes::block t = t1;
    for (std::size_t j = 0; j < start / 16; ++j)
        ctr::inc128(t);
    std::vector<std::uint8_t> in(skip, 0), q(skip + len);
    in.insert(in.end(), c.begin() + start, c.begin() + start + len);
    ctr::xor_stream(k, t, in.data(), q.data(), in.size());
    std::printf("start block T_1 + %zu = %s, drop %zu bytes\n", start / 16, aes::to_hex(t).c_str(), skip);
    std::printf("bytes 20-36 = %s, equal plaintext: %s\n", aes::to_hex(q.data() + skip, len).c_str(),
                std::equal(q.begin() + skip, q.end(), p.begin() + start) ? "yes" : "no");

    // 3. Same counter block, keystream bytes not dropped.
    std::vector<std::uint8_t> bad(len);
    ctr::xor_stream(k, t, c.data() + start, bad.data(), len);
    int right = 0;
    for (std::size_t i = 0; i < len; ++i)
        right += bad[i] == p[start + i];
    std::printf("no drop: bytes 20-36 = %s, %d of %zu right\n", aes::to_hex(bad.data(), len).c_str(), right, len);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra state.cpp -o state -lcrypto && ./state
# -> T_2 = f0f1f2f3f4f5f6f7f8f9fafbfcfdff00
# -> T_3 = f0f1f2f3f4f5f6f7f8f9fafbfcfdff01
# -> update bytes 0-19: wrote 20, num = 4, iv = f0f1f2f3f4f5f6f7f8f9fafbfcfdff01
# -> update bytes 20-31: wrote 12, num = 0, iv = f0f1f2f3f4f5f6f7f8f9fafbfcfdff01
# -> 32 bytes equal F.5.1 ciphertext 0-31: yes
# -> start block T_1 + 1 = f0f1f2f3f4f5f6f7f8f9fafbfcfdff00, drop 4 bytes
# -> bytes 20-36 = 1e03ac9c9eb76fac45af8e5130c81c46a3, equal plaintext: yes
# -> no drop: bytes 20-36 = 4f5b81c3e1644918a15f8a28a6b4ac90b1, 0 of 17 right
```

</details>

- **Sau byte 0 tới 19**: `num = 4`, và `ivec` đã là $T_3$. Lần gọi này mã hóa block 1 bằng $T_1$, rồi tính $E_K(T_2)$ vào `ecount_buf` cho 4 byte còn lại.
- **Sau byte 20 tới 31**: 12 byte lấy nốt từ byte 4 tới 15 của `ecount_buf`, nên `num` quay về 0, còn `ivec` vẫn là $T_3$. 32 byte ra trùng 32 byte đầu của bản mã F.5.1.
- **Bắt đầu ở byte 20**: $\lfloor 20/16 \rfloor = 1$ cho counter block $T_2$, và bỏ $20 \bmod 16 = 4$ byte. 17 byte giải mã ra trùng bản rõ, kể cả qua ranh giới block ở byte 32. Chương trình bỏ 4 byte bằng cách đưa vào `xor_stream` 4 byte đệm trước dữ liệu, rồi vứt 4 byte ra tương ứng.
- **Không bỏ 4 byte**: 0 trên 17 byte đúng, vì mỗi byte bị XOR với byte keystream lệch 4 vị trí.

## 5. Dùng lại counter block

Dùng lại một counter block dưới cùng khóa là dùng lại một block keystream. [SP 800-38A phụ lục B](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=25) ghi hậu quả: "If, contrary to this requirement, a counter block is used repeatedly, then the confidentiality of all of the plaintext blocks corresponding to that counter block may be compromised." Lý do là keystream triệt tiêu khi XOR hai bản mã:

$$
C_1 \oplus C_2 = (P_1 \oplus O) \oplus (P_2 \oplus O) = P_1 \oplus P_2
$$

Kẻ tấn công biết hay đoán được $P_1$ thì tính được $P_2 = C_1 \oplus C_2 \oplus P_1$, mà không cần khóa. Không đoán được trọn bản rõ nào, kẻ tấn công vẫn đọc dần được cả hai từ $P_1 \oplus P_2$ (mục 5.3). [RFC 3686 mục 7](https://www.rfc-editor.org/rfc/rfc3686#section-7) viết: "Once the attacker obtains the two plaintexts XORed together, it is relatively straightforward to separate them. Thus, using any stream cipher, including AES-CTR, to encrypt two plaintexts under the same key stream leaks the plaintext."

### 5.1. Cùng IV cho hai message

Lab dưới đây giả lập lỗi dùng IV cố định: một client mã hóa mọi HTTP request bằng AES-128-CTR, với khóa cố định và IV, tức $T_1$, cố định là 16 byte 0. $P_1$ là một request `GET` mà ai cũng đoán được từng byte. $P_2$ là request đăng nhập có mật khẩu. $P_3$ là request chuyển tiền, dài hơn $P_1$. Việc mã hóa dùng `openssl enc` thật. Chương trình của kẻ tấn công không đọc khóa. Nó chỉ đọc ba bản mã và $P_1$, cộng thêm `p2.txt` ở một dòng kiểm:

<details>
<summary>Code</summary>

```cpp
// The attacker's side of key and IV reuse in AES-CTR: XOR two ciphertexts and
// the keystream cancels out, so a known request P1 reveals the secret ones.
// The attack reads c1.bin c2.bin c3.bin and p1.txt; p2.txt is read only by
// the check on the second line.
//   g++ -std=c++17 -O2 -Wall -Wextra reuse.cpp -o reuse && ./reuse
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

std::string read(const char* name) {
    std::ifstream f(name, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

// Stops at the shorter input.
std::string xor_bytes(const std::string& a, const std::string& b) {
    std::string out(std::min(a.size(), b.size()), '\0');
    for (size_t i = 0; i < out.size(); ++i)
        out[i] = static_cast<char>(a[i] ^ b[i]);
    return out;
}

std::string hex(const std::string& s, const char* sep) {
    std::string out;
    char buf[3];
    for (size_t i = 0; i < s.size(); ++i) {
        std::snprintf(buf, sizeof buf, "%02x", static_cast<unsigned char>(s[i]));
        out += (i ? sep : "") + std::string(buf);
    }
    return out;
}

std::string escape(const std::string& s) {
    std::string out;
    for (char c : s)
        out += c == '\r' ? "\\r" : c == '\n' ? "\\n" : std::string(1, c);
    return out;
}

// Prints one line per "\r\n"-terminated piece, with CR and LF escaped.
void show(const char* label, const std::string& data) {
    std::printf("%s\n", label);
    for (size_t start = 0; start < data.size();) {
        size_t end = data.find("\r\n", start);
        end = end == std::string::npos ? data.size() : end + 2;
        std::printf("    %s\n", escape(data.substr(start, end - start)).c_str());
        start = end;
    }
}

int main() {
    const std::string c1 = read("c1.bin"), c2 = read("c2.bin"), c3 = read("c3.bin"), p1 = read("p1.txt");
    const std::string d12 = xor_bytes(c1, c2);
    std::printf("len C1 C2 C3: %zu %zu %zu\n", c1.size(), c2.size(), c3.size());
    std::printf("C1^C2 == P1^P2: %s\n", d12 == xor_bytes(p1, read("p2.txt")) ? "True" : "False");
    std::printf("C1    [ 16]: %s\n", hex(c1.substr(16, 16), " ").c_str());
    std::printf("C2    [ 16]: %s\n", hex(c2.substr(16, 16), " ").c_str());
    for (size_t off = 0; off < 64; off += 16)
        std::printf("C1^C2 [%3zu]: %s\n", off, hex(d12.substr(off, 16), " ").c_str());
    size_t best = 0, best_len = 0;
    for (size_t i = 0, len = 0; i < d12.size(); ++i) {
        len = d12[i] == 0 ? len + 1 : 0;
        if (len > best_len)
            best = i + 1 - len, best_len = len;
    }
    std::printf("00 bytes in C1^C2: %zu of %zu\n", static_cast<size_t>(std::count(d12.begin(), d12.end(), '\0')),
                d12.size());
    std::printf("longest 00 run: offset %zu length %zu\n", best, best_len);
    show("P1 over that run:", p1.substr(best, best_len));
    show("recovered P2 = C1^C2^P1:", xor_bytes(d12, p1));
    const std::string p3_known = xor_bytes(xor_bytes(c1, c3), p1);
    std::printf("P3 bytes recovered: %zu unknown: %zu\n", p3_known.size(), c3.size() - p3_known.size());
    show("recovered P3 = C1^C3^P1:", p3_known);
    std::printf("C3[%zu:%zu], no C1 bytes to pair with: %s\n", p1.size(), c3.size(),
                hex(c3.substr(p1.size()), "").c_str());
}
```

</details>

<details>
<summary>Output</summary>

```bash
K=2b7e151628aed2a6abf7158809cf4f3c
IV=00000000000000000000000000000000
printf 'GET /index.html HTTP/1.1\r\nHost: shop.example.com\r\nUser-Agent: Mozilla/5.0 (X11; Linux x86_64; rv:120.0) Gecko/20100101 Firefox/120.0\r\nAccept: text/html,application/xhtml+xml\r\nAccept-Language: en-US,en;q=0.5\r\nConnection: keep-alive\r\n\r\n' > p1.txt
body='user=alice&password=Tr0ub4dor%263'
printf 'POST /login.php HTTP/1.1\r\nHost: shop.example.com\r\nContent-Type: application/x-www-form-urlencoded\r\nContent-Length: %d\r\n\r\n%s' ${#body} "$body" > p2.txt
body='{"from":"alice","to":"DE89370400440532013000","amount":2500}'
printf 'POST /api/transfer HTTP/1.1\r\nHost: shop.example.com\r\nCookie: session=7f3a9c2e51d84b06a1e2c3d4\r\nUser-Agent: Mozilla/5.0 (X11; Linux x86_64; rv:120.0) Gecko/20100101 Firefox/120.0\r\nContent-Type: application/json\r\nContent-Length: %d\r\n\r\n%s' ${#body} "$body" > p3.txt
for i in 1 2 3; do openssl enc -aes-128-ctr -K $K -iv $IV -in p$i.txt -out c$i.bin; done
wc -c p1.txt p2.txt p3.txt
# -> 234 p1.txt
# -> 154 p2.txt
# -> 293 p3.txt
# -> 681 total
g++ -std=c++17 -O2 -Wall -Wextra reuse.cpp -o reuse && ./reuse
# -> len C1 C2 C3: 234 154 293
# -> C1^C2 == P1^P2: True
# -> C1    [ 16]: 1f 46 29 10 1b 80 90 8e a3 fe 2e d6 b4 06 55 e6
# -> C2    [ 16]: 1f 46 29 10 1b 80 90 8e a3 fe 2e d6 b4 06 55 e6
# -> C1^C2 [  0]: 17 0a 07 74 0f 46 02 0b 02 11 40 46 04 05 1c 00
# -> C1^C2 [ 16]: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> C1^C2 [ 32]: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> C1^C2 [ 48]: 00 00 16 1c 0b 06 48 2f 13 48 3a 0d 4a 45 77 4f
# -> 00 bytes in C1^C2: 36 of 154
# -> longest 00 run: offset 15 length 35
# -> P1 over that run:
# ->      HTTP/1.1\r\n
# ->     Host: shop.example.com\r\n
# -> recovered P2 = C1^C2^P1:
# ->     POST /login.php HTTP/1.1\r\n
# ->     Host: shop.example.com\r\n
# ->     Content-Type: application/x-www-form-urlencoded\r\n
# ->     Content-Length: 33\r\n
# ->     \r\n
# ->     user=alice&password=Tr0ub4dor%263
# -> P3 bytes recovered: 234 unknown: 59
# -> recovered P3 = C1^C3^P1:
# ->     POST /api/transfer HTTP/1.1\r\n
# ->     Host: shop.example.com\r\n
# ->     Cookie: session=7f3a9c2e51d84b06a1e2c3d4\r\n
# ->     User-Agent: Mozilla/5.0 (X11; Linux x86_64; rv:120.0) Gecko/20100101 Firefox/120.0\r\n
# ->     Content-Type: application/json\r\n
# ->     Content-Length: 60\r\n
# ->     \r\n
# ->     {
# -> C3[234:293], no C1 bytes to pair with: 1d74c8be60be6905264cd9e6a624f92a9d925b12400b3b417320f07947848f61853f6faa36d8777731b28860cf8d01444bed846cc87812f1544ca4
```

</details>

- **Độ dài bản mã** bằng độ dài bản rõ: 234, 154 và 293 byte.
- **`C1^C2 == P1^P2: True`**: keystream triệt tiêu. Dòng này là dòng kiểm duy nhất đọc `p2.txt`, không phải một bước của tấn công.
- **Byte 0 trong `C1^C2`**: ở vị trí mà $P_1$ và $P_2$ trùng nhau, $C_1$ và $C_2$ cũng trùng, nên kẻ tấn công thấy ngay mà không cần đoán gì. 35 trong 36 byte 0 nằm liền một đoạn từ offset 15: ` HTTP/1.1\r\nHost: shop.example.com\r\n`. Đoạn này thẳng hàng vì hai dòng request `GET /index.html` và `POST /login.php` cùng dài 15 byte. Byte 0 còn lại là chỗ hai bản rõ tình cờ trùng nhau.
- **$P_2$ lấy lại được toàn bộ**, kể cả `password=Tr0ub4dor%263`, vì $P_1$ dài 234 byte, dài hơn 154 byte của $P_2$.
- **$P_3$ chỉ lấy lại được 234 byte đầu**. 59 byte còn lại không có byte keystream nào đã biết để ghép. Phần lấy được gồm cookie phiên và header, còn phần thân JSON với số tài khoản và số tiền vẫn bị giấu. Kẻ tấn công cần bản rõ đã biết dài ít nhất bằng phần muốn đọc.

### 5.2. Dãy counter chồng lấn

IV khác nhau chưa chắc counter block khác nhau. Với OpenSSL, IV là $T_1$, và hàm tăng cộng vào cả 128 bit. Message A với IV $T$ dùng các counter block $T, T+1, T+2, T+3$. Message B với IV $T + 2$ dùng $T+2, \ldots, T+5$. Hai block cuối của A và hai block đầu của B dùng chung keystream. Lỗi này xảy ra khi phần mềm lấy IV của message sau bằng IV của message trước cộng một số nhỏ, mà không cộng đủ số block đã dùng. Cách thứ nhất ở [SP 800-38A phụ lục B.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=26) đòi counter block của message sau chạy tiếp sau block cuối của message trước. Cách thứ hai tách nonce khỏi phần đếm, và đòi mỗi message có ít hơn $2^m$ block (mục 8.1).

Lab dưới đây mã hóa hai request 64 byte, tức 4 block, với $T_B = T_A + 2$. Chương trình `shared` đếm các block keystream trùng nhau giữa hai message. Lab chạy nó trên keystream của hai request, rồi trên bố cục của phụ lục B.2 và của RFC 3686, với nonce hay IV của hai message cũng chỉ lệch nhau 2:

<details>
<summary>Code</summary>

```cpp
// Counts the 16-byte keystream blocks that two messages share.
//   g++ -std=c++17 -O2 -Wall -Wextra shared.cpp -o shared && ./shared ka.bin kb.bin
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

std::string read(const char* name) {
    std::ifstream f(name, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

int main(int argc, char** argv) {
    if (argc != 3)
        return 1;
    const std::string ka = read(argv[1]), kb = read(argv[2]);
    std::string pairs;
    int count = 0;
    for (size_t i = 0; i < ka.size(); i += 16)
        for (size_t j = 0; j < kb.size(); j += 16)
            if (ka.compare(i, 16, kb, j, 16) == 0) {
                pairs += (count++ ? ", (" : "(") + std::to_string(i / 16 + 1) + ", " + std::to_string(j / 16 + 1) + ")";
            }
    std::printf("shared keystream blocks (A block, B block): %d [%s]\n", count, pairs.c_str());
}
```

</details>

<details>
<summary>Output</summary>

```bash
openssl version
# -> OpenSSL 3.0.2 15 Mar 2022 (Library: OpenSSL 3.0.2 15 Mar 2022)
K=2b7e151628aed2a6abf7158809cf4f3c
TA=f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff
TB=$(python3 -c "print(f'{0x$TA + 2:032x}')")
echo $TB
# -> f0f1f2f3f4f5f6f7f8f9fafbfcfdff01
printf 'GET /favicon.ico HTTP/1.1\r\nHost: shop.example.com\r\nAccept: */*\r\n' > pa.txt
printf 'GET /reset?token=8c1f2a9b7e6d HTTP/1.1\r\nHost: shop.example.com\r\n' > pb.txt
wc -c pa.txt pb.txt
# ->  64 pa.txt
# ->  64 pb.txt
# -> 128 total
openssl enc -aes-128-ctr -K $K -iv $TA -in pa.txt -out ca.bin
openssl enc -aes-128-ctr -K $K -iv $TB -in pb.txt -out cb.bin
head -c 64 /dev/zero | openssl enc -aes-128-ctr -K $K -iv $TA > ka.bin  # keystream = E_K(T_j)
head -c 64 /dev/zero | openssl enc -aes-128-ctr -K $K -iv $TB > kb.bin
xxd -c 16 -p ka.bin
# -> ec8cdf7398607cb0f2d21675ea9ea1e4
# -> 362b7c3c6773516318a077d7fc5073ae
# -> 6a2cc3787889374fbeb4c81b17ba6c44
# -> e89c399ff0f198c6d40a31db156cabfe
xxd -c 16 -p kb.bin
# -> 6a2cc3787889374fbeb4c81b17ba6c44
# -> e89c399ff0f198c6d40a31db156cabfe
# -> b00d47f8148a910ef0683097904ba502
# -> 5899445a4de101f513cad1987d89e91b
g++ -std=c++17 -O2 -Wall -Wextra shared.cpp -o shared && ./shared ka.bin kb.bin
# -> shared keystream blocks (A block, B block): 2 [(3, 1), (4, 2)]
head -c 64 /dev/zero | openssl enc -aes-128-ctr -K $K -iv f0f1f2f3f4f5f6f70000000000000001 > ka.bin  # B.2: nonce A | [1]64
head -c 64 /dev/zero | openssl enc -aes-128-ctr -K $K -iv f0f1f2f3f4f5f6f90000000000000001 > kb.bin  # B.2: nonce A+2 | [1]64
./shared ka.bin kb.bin
# -> shared keystream blocks (A block, B block): 0 []
head -c 64 /dev/zero | openssl enc -aes-128-ctr -K $K -iv f0f1f2f3f4f5f6f7f8f9fafb00000001 > ka.bin  # RFC 3686: nonce | IV A | [1]32
head -c 64 /dev/zero | openssl enc -aes-128-ctr -K $K -iv f0f1f2f3f4f5f6f7f8f9fafd00000001 > kb.bin  # RFC 3686: nonce | IV A+2 | [1]32
./shared ka.bin kb.bin
# -> shared keystream blocks (A block, B block): 0 []
```

</details>

Chương trình `overlap` là phía kẻ tấn công. Nó tính độ lệch từ hai IV gửi kèm hai message, rồi lấy lại phần đầu của B từ bản rõ đã biết của A. Nó đọc các file mà khối Output trên tạo ra:

<details>
<summary>Code</summary>

```cpp
// Two requests with different IVs TA and TB = TA + d: block j of B uses the
// counter block of block j + d of A, so the keystream repeats at a shift of
// 16*d bytes. The attack reads the two IVs, ca.bin, cb.bin and pa.txt;
// pb.txt is read only by the check on the second line.
//   g++ -std=c++17 -O2 -Wall -Wextra overlap.cpp -o overlap && ./overlap TA TB
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

std::string read(const char* name) {
    std::ifstream f(name, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

std::string xor_bytes(const std::string& a, const std::string& b) {
    std::string out(std::min(a.size(), b.size()), '\0');
    for (size_t i = 0; i < out.size(); ++i)
        out[i] = static_cast<char>(a[i] ^ b[i]);
    return out;
}

// A 32-digit hex IV as a 128-bit integer.
unsigned __int128 parse(const std::string& hex) {
    unsigned __int128 v = 0;
    for (char c : hex)
        v = v << 4 | std::stoul(std::string(1, c), nullptr, 16);
    return v;
}

int main(int argc, char** argv) {
    if (argc != 3)
        return 1;
    const size_t d = static_cast<size_t>(parse(argv[2]) - parse(argv[1]));
    const std::string ca = read("ca.bin"), cb = read("cb.bin"), pa = read("pa.txt");
    const size_t off = 16 * d, n = ca.size() - off;
    std::printf("IV difference: %zu blocks; A bytes %zu to %zu share keystream with B bytes 0 to %zu\n", d, off,
                ca.size() - 1, n - 1);
    const bool same = xor_bytes(ca.substr(off), cb) == xor_bytes(pa.substr(off), read("pb.txt").substr(0, n));
    std::printf("C_A[%zu:%zu]^C_B[0:%zu] == P_A[%zu:%zu]^P_B[0:%zu]: %s\n", off, ca.size(), n, off, ca.size(), n,
                same ? "True" : "False");
    std::string recovered;
    for (char c : xor_bytes(xor_bytes(ca.substr(off), cb), pa.substr(off)))
        recovered += c == '\r' ? "\\r" : c == '\n' ? "\\n" : std::string(1, c);
    std::printf("recovered P_B[0:%zu]: %s\n", n, recovered.c_str());
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra overlap.cpp -o overlap && ./overlap $TA $TB
# -> IV difference: 2 blocks; A bytes 32 to 63 share keystream with B bytes 0 to 31
# -> C_A[32:64]^C_B[0:32] == P_A[32:64]^P_B[0:32]: True
# -> recovered P_B[0:32]: GET /reset?token=8c1f2a9b7e6d HT
```

</details>

- **`TB`** = `...ff01`, tính bằng `python3` theo số nguyên 128 bit. Phép cộng nhớ qua ranh giới byte.
- **Keystream của A** là 64 byte 0 mã hóa với IV $T_A$. Bốn dòng của nó trùng bốn dòng `Output Block` của F.5.1, vì $T_A$ là counter block đầu của F.5.1. Hai dòng đầu của keystream B trùng hai dòng cuối của A.
- **`shared`** tìm thấy 2 cặp block trùng nhau: block 3 của A với block 1 của B, và block 4 của A với block 2 của B.
- **Bố cục B.2 và RFC 3686** cho 0 block trùng. Ở cả hai, phần đếm chỉ chạy từ 1 tới 4, không bao giờ nhớ sang phần nonce hay IV. Vì vậy hai message có nonce hay IV khác nhau thì mọi counter block khác nhau.
- **`overlap`** suy ra độ lệch 2 block chỉ từ hai IV, rồi lấy lại 32 byte đầu của B, gồm cả token đặt lại mật khẩu `8c1f2a9b7e6d`.

### 5.3. Crib dragging

Kẻ tấn công không biết bản rõ nào vẫn đọc được từng phần của hai message từ $P_2 \oplus P_3$, bằng crib dragging. Crib là một chuỗi đoán là có trong một trong hai message, như ` HTTP/1.1\r\nHost: `. Với mỗi offset $i$, XOR crib vào $P_2 \oplus P_3$ bắt đầu từ $i$. Nếu một message chứa crib ở offset $i$, kết quả là đoạn tương ứng của message kia, tức văn bản đọc được. Ở offset sai, kết quả là byte rác: trong lab dưới, chỉ 7 trên 138 offset cho kết quả in được, kể cả 2 offset đúng. Chương trình dưới đây chạy trên $C_2 \oplus C_3$ của mục 5.1, cả hai đều là message bí mật. Nó chỉ giữ các kết quả gồm toàn ký tự hay gặp trong header HTTP và form: chữ, số, khoảng trắng, `.,:;/=()&%-`, CR và LF:

<details>
<summary>Code</summary>

```cpp
// Crib dragging on C2^C3 = P2^P3 with no known plaintext: slide a guessed
// string over it and keep the offsets where the other message comes out as
// text. A hit at offset i: one request has the crib at i, the other the output.
//   g++ -std=c++17 -O2 -Wall -Wextra crib.cpp -o crib && ./crib
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

std::string read(const char* name) {
    std::ifstream f(name, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

std::string escape(const std::string& s) {
    std::string out;
    for (char c : s)
        out += c == '\r' ? "\\r" : c == '\n' ? "\\n" : std::string(1, c);
    return out;
}

bool printable(const std::string& s) {
    return std::all_of(s.begin(), s.end(), [](char c) { return (c >= 0x20 && c <= 0x7e) || c == '\r' || c == '\n'; });
}

// Characters of HTTP headers and form bodies.
bool header_chars(const std::string& s) {
    return std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
               (c != '\0' && std::strchr(" .,:;/=()&%-\r\n", c));
    });
}

int main() {
    const std::string c2 = read("c2.bin"), c3 = read("c3.bin");
    const size_t len = std::min(c2.size(), c3.size());
    for (const std::string crib : {" HTTP/1.1\r\nHost: ", "\r\nUser-Agent: Mozilla/5.0 (X11; Linux x86_64"}) {
        std::vector<std::string> outs(len - crib.size() + 1, crib);
        for (size_t i = 0; i < outs.size(); ++i)
            for (size_t k = 0; k < crib.size(); ++k)
                outs[i][k] ^= c2[i + k] ^ c3[i + k];
        std::vector<size_t> hits;
        for (size_t i = 0; i < outs.size(); ++i)
            if (header_chars(outs[i]))
                hits.push_back(i);
        std::printf("crib '%s' offsets: %zu printable: %zu header chars: %zu\n", escape(crib).c_str(), outs.size(),
                    static_cast<size_t>(std::count_if(outs.begin(), outs.end(), printable)), hits.size());
        for (size_t i : hits)
            std::printf("  [%3zu] %s\n", i, escape(outs[i]).c_str());
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra crib.cpp -o crib && ./crib
# -> crib ' HTTP/1.1\r\nHost: ' offsets: 138 printable: 7 header chars: 2
# ->   [ 15] fer HTTP/1.1\r\nHos
# ->   [ 18] TP/1.1\r\nHost: sho
# -> crib '\r\nUser-Agent: Mozilla/5.0 (X11; Linux x86_64' offsets: 111 printable: 1 header chars: 1
# ->   [ 93] oded\r\nContent-Length: 33\r\n\r\nuser=alice&passw
```

</details>

- **Crib 17 byte**: 138 offset được thử, tức 154 - 17 + 1. 7 offset cho kết quả in được, nhưng chỉ 2 offset qua bộ lọc ký tự header: 15 và 18. Đó là hai vị trí đúng. Ở offset 15, $P_2$ chứa crib và kết quả là đoạn `fer HTTP/1.1\r\nHos` của $P_3$. Ở offset 18 thì ngược lại. Hai offset lệch nhau 3 cũng cho biết hai dòng request dài lệch nhau 3 byte.
- **Crib 44 byte**, một header User-Agent phổ biến của Firefox, chỉ cho 1 kết quả, ở offset 93. Kết quả là `oded\r\nContent-Length: 33\r\n\r\nuser=alice&passw` của $P_2$: tên người dùng và đầu trường mật khẩu, mà không có bản rõ nào đã biết.
- Crib càng dài thì càng ít offset sai lọt qua bộ lọc. Mỗi đoạn tìm được lại cho thêm crib mới, nên kẻ tấn công mở rộng dần cả hai bản rõ.

Trong GCM, dùng lại IV còn tệ hơn. [SP 800-38D mục 8](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=26) ghi: "if even one IV is ever repeated, then the implementation may be vulnerable to the forgery attacks that are described in Ref [5]". Ref [5] là [bài của Joux năm 2006](https://csrc.nist.gov/csrc/media/projects/block-cipher-techniques/documents/bcm/comments/800-38-series-drafts/gcm/joux_comments.pdf): hai message dùng chung IV cho kẻ tấn công một đa thức nhận khóa băm (hash subkey) $H = E_K(0^{128})$ của GHASH làm nghiệm. Tag của GCM tính từ $H$, nên biết $H$ là giả được tag ([SP 800-38D phụ lục A](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=33)). Cơ chế này thuộc GHASH ([aes-gcm.md](../aes-gcm/aes-gcm.md) mục 9).

## 6. Malleability

Bản mã của CTR sửa được có chủ đích: XOR một giá trị $\Delta$ vào bản mã thì bản rõ giải mã ra bị XOR đúng $\Delta$, ở đúng vị trí đó. Tính chất này gọi là malleability:

$$
(C \oplus \Delta) \oplus O = (P \oplus O \oplus \Delta) \oplus O = P \oplus \Delta
$$

[SP 800-38D phụ lục A](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=33) ghi: "Counter-mode ciphertext is “malleable” in the sense that flipping any of its bits will induce the corresponding bits of the plaintext to flip upon decryption." Kẻ tấn công không cần khóa, chỉ cần biết định dạng message. Vì vậy [RFC 3686 mục 2.1](https://www.rfc-editor.org/rfc/rfc3686#section-2.1) bắt buộc: "Implementations MUST use AES-CTR in conjunction with an authentication function".

Chương trình dưới đây có bốn phần, đều dùng OpenSSL EVP. Phần 1 sửa số tiền trong một lệnh chuyển tiền mã hóa bằng AES-128-CTR. Phần 2 thêm HMAC-SHA256 theo kiểu encrypt-then-MAC ([hmac.md](../../hash/hmac/hmac.md)): bên gửi tính tag trên IV và bản mã, bên nhận kiểm tag trước rồi mới giải mã. Phần 3 mã hóa cùng message bằng AES-128-GCM. Phần 4 lật một bit bản mã, rồi so CTR với CBC (mục 2):

<details>
<summary>Code</summary>

```cpp
// CTR alone is malleable: XORing D into ciphertext bytes XORs D into the same
// plaintext bytes. Encrypt-then-MAC (HMAC-SHA256) and AES-GCM reject the
// change. Last part: one flipped ciphertext bit under CTR versus CBC.
//   g++ -std=c++17 -O2 -Wall -Wextra flip.cpp -o flip -lcrypto && ./flip
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

using bytes = std::vector<unsigned char>;

bytes from_hex(const char* s) {
    long n = 0;
    unsigned char* p = OPENSSL_hexstr2buf(s, &n);
    bytes b(p, p + n);
    OPENSSL_free(p);
    return b;
}

std::string to_hex(const bytes& b) {
    std::string s;
    char h[3];
    for (unsigned char v : b) {
        std::snprintf(h, sizeof h, "%02x", v);
        s += h;
    }
    return s;
}

// a[from, from + n) XOR b[from, from + n)
bytes diff(const bytes& a, const bytes& b, size_t from, size_t n) {
    bytes x(n);
    for (size_t i = 0; i < n; ++i)
        x[i] = a[from + i] ^ b[from + i];
    return x;
}

int bits(const bytes& x) {
    int n = 0;
    for (unsigned char v : x)
        n += __builtin_popcount(v);
    return n;
}

// One EVP pass (enc = 1 encrypts, 0 decrypts), padding off.
bytes evp(const EVP_CIPHER* c, const bytes& key, const bytes& iv, const bytes& in, int enc) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    EVP_CipherInit_ex(ctx, c, nullptr, key.data(), iv.data(), enc);
    EVP_CIPHER_CTX_set_padding(ctx, 0);
    bytes out(in.size());
    int n = 0, m = 0;
    EVP_CipherUpdate(ctx, out.data(), &n, in.data(), static_cast<int>(in.size()));
    EVP_CipherFinal_ex(ctx, out.data() + n, &m);
    EVP_CIPHER_CTX_free(ctx);
    return out;
}

bytes hmac(const bytes& k, const bytes& iv, const bytes& c) {
    bytes data = iv, tag(32);
    data.insert(data.end(), c.begin(), c.end());
    HMAC(EVP_sha256(), k.data(), static_cast<int>(k.size()), data.data(), data.size(), tag.data(), nullptr);
    return tag;
}

// AES-128-GCM, 16-byte tag, no AAD. Returns what EVP_EncryptFinal_ex or
// EVP_DecryptFinal_ex (the tag check) returns; out gets what Update wrote.
int gcm(const bytes& key, const bytes& nonce, const bytes& in, bytes& tag, bytes& out, int enc) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    EVP_CipherInit_ex(ctx, EVP_aes_128_gcm(), nullptr, key.data(), nonce.data(), enc);
    out.assign(in.size(), 0);
    int n = 0, m = 0;
    EVP_CipherUpdate(ctx, out.data(), &n, in.data(), static_cast<int>(in.size()));
    if (!enc)
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16, tag.data());
    const int ok = enc ? EVP_EncryptFinal_ex(ctx, out.data() + n, &m)
                       : EVP_DecryptFinal_ex(ctx, out.data() + n, &m);
    if (enc)
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16, tag.data());
    EVP_CIPHER_CTX_free(ctx);
    return ok;
}

int main() {
    const bytes key = from_hex("2b7e151628aed2a6abf7158809cf4f3c");
    const bytes iv = from_hex("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
    const bytes k_mac = from_hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const bytes nonce = from_hex("cafebabefacedbaddecaf888");
    const std::string msg = "from=alice&to=bob&amount=100&currency=USD";
    const bytes p(msg.begin(), msg.end());

    std::puts("[1] aes-128-ctr, attacker without the key");
    const size_t off = msg.find("amount=") + 7;
    const std::string want = "999";
    bytes d(3);
    for (size_t i = 0; i < 3; ++i)
        d[i] = msg[off + i] ^ want[i];
    std::printf("offset of \"100\": %zu, D = \"100\" XOR \"999\" = %s\n", off, to_hex(d).c_str());
    const bytes c = evp(EVP_aes_128_ctr(), key, iv, p, 1);
    bytes c2 = c;
    for (size_t i = 0; i < 3; ++i)
        c2[off + i] ^= d[i];
    const bytes p2 = evp(EVP_aes_128_ctr(), key, iv, c2, 0);
    const bytes x = diff(p, p2, 0, p.size());
    std::printf("receiver decrypts: %s\n", std::string(p2.begin(), p2.end()).c_str());
    const auto changed = std::count_if(x.begin(), x.end(), [](unsigned char v) { return v != 0; });
    std::printf("plaintext changed: %td of %zu bytes, %d bits\n", changed, p.size(), bits(x));

    std::puts("[2] encrypt-then-MAC: tag = HMAC-SHA256(K_mac, IV || C)");
    const bytes tag = hmac(k_mac, iv, c);
    std::printf("tag: %s\n", to_hex(tag).c_str());
    for (const auto& [name, rx] : {std::pair{"original", c}, std::pair{"modified", c2}}) {
        const bool ok = CRYPTO_memcmp(hmac(k_mac, iv, rx).data(), tag.data(), 32) == 0;
        std::printf("%s ciphertext: %s\n", name, ok ? "tag ok, decrypt" : "tag mismatch, nothing decrypted");
    }
    // The tag covers IV || C only, so it also passes for a receiver whose
    // counter starts one block late, at T_1 + 1 (IV + 1, 128-bit big-endian).
    bytes iv_late = iv;
    for (int i = 15; i >= 0; --i)
        if (++iv_late[i] != 0)
            break;
    const bool late_ok = CRYPTO_memcmp(hmac(k_mac, iv, c).data(), tag.data(), 32) == 0;
    const bytes xl = diff(p, evp(EVP_aes_128_ctr(), key, iv_late, c, 0), 0, p.size());
    std::printf("receiver one block late: %s, plaintext %td of %zu bytes equal\n",
                late_ok ? "tag ok" : "tag mismatch", std::count(xl.begin(), xl.end(), 0), p.size());

    std::puts("[3] aes-128-gcm, 12-byte nonce, 16-byte tag, no AAD");
    bytes g, g_tag(16), out;
    gcm(key, nonce, p, g_tag, g, 1);
    std::printf("plaintext %zu bytes, ciphertext %zu bytes, tag %s\n", p.size(), g.size(), to_hex(g_tag).c_str());
    bytes g2 = g;
    for (size_t i = 0; i < 3; ++i)
        g2[off + i] ^= d[i];
    for (const auto& [name, rx] : {std::pair{"original", g}, std::pair{"modified", g2}}) {
        const int ok = gcm(key, nonce, rx, g_tag, out, 0);
        std::printf("%s ciphertext: EVP_DecryptFinal_ex = %d, buffer: %s\n", name, ok,
                    std::string(out.begin(), out.end()).c_str());
    }

    std::puts("[4] flip bit 0 (mask 0x01) of byte 5 in ciphertext block 1 of 3; P XOR P' per block");
    // The first 3 plaintext blocks of SP 800-38A Appendix F.
    const bytes p3 = from_hex("6bc1bee22e409f96e93d7e117393172a"
                              "ae2d8a571e03ac9c9eb76fac45af8e51"
                              "30c81c46a35ce411e5fbc1191a0a52ef");
    for (const EVP_CIPHER* mode : {EVP_aes_128_ctr(), EVP_aes_128_cbc()}) {
        bytes ct = evp(mode, key, iv, p3, 1);
        ct[5] ^= 0x01;
        const bytes back = evp(mode, key, iv, ct, 0);
        std::printf("%s\n", EVP_CIPHER_get0_name(mode));
        for (size_t b = 0; b < 3; ++b) {
            const bytes xb = diff(p3, back, 16 * b, 16);
            std::printf("  block %zu: %s %3d bits\n", b + 1, to_hex(xb).c_str(), bits(xb));
        }
    }
    const int trials = 100000;
    int sum = 0, lo = 128, hi = 0;
    bytes k(16), blk(16);
    for (int t = 0; t < trials; ++t) {
        RAND_bytes(k.data(), 16);
        RAND_bytes(blk.data(), 16);
        bytes ct = evp(EVP_aes_128_cbc(), k, iv, blk, 1);
        ct[5] ^= 0x01;
        const int n = bits(diff(blk, evp(EVP_aes_128_cbc(), k, iv, ct, 0), 0, 16));
        sum += n;
        lo = std::min(lo, n);
        hi = std::max(hi, n);
    }
    std::printf("cbc block 1, %d random keys and blocks: mean %.2f bits, min %d, max %d of 128\n", trials,
                static_cast<double>(sum) / trials, lo, hi);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra flip.cpp -o flip -lcrypto && ./flip
# -> [1] aes-128-ctr, attacker without the key
# -> offset of "100": 25, D = "100" XOR "999" = 080909
# -> receiver decrypts: from=alice&to=bob&amount=999&currency=USD
# -> plaintext changed: 3 of 41 bytes, 5 bits
# -> [2] encrypt-then-MAC: tag = HMAC-SHA256(K_mac, IV || C)
# -> tag: c9398f53b80fdf426c85c82c2d8675e5c51070d17f016485c2107374721df170
# -> original ciphertext: tag ok, decrypt
# -> modified ciphertext: tag mismatch, nothing decrypted
# -> receiver one block late: tag ok, plaintext 0 of 41 bytes equal
# -> [3] aes-128-gcm, 12-byte nonce, 16-byte tag, no AAD
# -> plaintext 41 bytes, ciphertext 41 bytes, tag c4ce4d21011da0b1d023c13fb67a88f5
# -> original ciphertext: EVP_DecryptFinal_ex = 1, buffer: from=alice&to=bob&amount=100&currency=USD
# -> modified ciphertext: EVP_DecryptFinal_ex = 0, buffer: from=alice&to=bob&amount=999&currency=USD
# -> [4] flip bit 0 (mask 0x01) of byte 5 in ciphertext block 1 of 3; P XOR P' per block
# -> AES-128-CTR
# ->   block 1: 00000000000100000000000000000000   1 bits
# ->   block 2: 00000000000000000000000000000000   0 bits
# ->   block 3: 00000000000000000000000000000000   0 bits
# -> AES-128-CBC
# ->   block 1: c184cb86634a477626f82b1f9baeaf77  68 bits
# ->   block 2: 00000000000100000000000000000000   1 bits
# ->   block 3: 00000000000000000000000000000000   0 bits
# -> cbc block 1, 100000 random keys and blocks: mean 64.00 bits, min 41, max 90 of 128
python3 -c 'print(f"{41/256:.2f}", f"{1-(255/256)**41:.2f}")'
# -> 0.16 0.15
```

</details>

- **Phần 1**: `100` nằm ở offset 25. $\Delta$ = `"100"` XOR `"999"` = `080909`, vì `'1'` XOR `'9'` = `0x31` XOR `0x39` = `0x08`, và `'0'` XOR `'9'` = `0x09`. Bên nhận có khóa giải mã ra `amount=999`. Chỉ 3 trên 41 byte đổi, gồm 5 bit: 1 bit của `08` và 2 bit của mỗi `09`.
- **Phần 2**: tag là HMAC-SHA256 trên IV nối bản mã. Bên nhận tính lại tag và so bằng `CRYPTO_memcmp`, phép so trong thời gian hằng ([hmac.md](../../hash/hmac/hmac.md) mục 7). Bản mã gốc qua, bản mã bị sửa bị từ chối trước khi giải mã. Dòng cuối của phần 2 là một bên nhận bắt đầu counter muộn một block, từ $T_1 + 1$. Tag vẫn khớp, vì tag chỉ tính trên IV và bản mã, nhưng 0 trên 41 byte giải mã ra đúng (mục 9). Dòng `python3` cuối Output tính số byte đúng do tình cờ: kỳ vọng 0.16 byte, và xác suất có ít nhất một byte đúng là 0.15.
- **Phần 3**: bản mã GCM dài 41 byte, bằng bản rõ, còn tag 16 byte đi riêng. Với bản mã bị sửa, `EVP_DecryptFinal_ex` trả về 0. Nhưng buffer đầu ra đã chứa `amount=999`, vì `EVP_DecryptUpdate` giải mã bằng CTR trước, và tag chỉ được kiểm trong `EVP_DecryptFinal_ex`. Man page `EVP_EncryptInit` của OpenSSL 3.0 ghi: "If it does not indicate success, the authentication operation has failed and any output data MUST NOT be used as it is corrupted" ([EVP_EncryptInit.pod dòng 1272-1275](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/EVP_EncryptInit.pod#L1272-L1275)).
- **Phần 4, CTR**: lật bit 0 của byte 5 trong block bản mã 1 thì đúng bit đó của block bản rõ 1 bị lật, và không bit nào khác đổi.
- **Phần 4, CBC**: block bản rõ 1 thành rác, 68 trên 128 bit khác. Block bản rõ 2 bị lật đúng bit ở vị trí đã lật, và block 3 không đổi. Lý do là CBC giải mã bằng $P_j = D_K(C_j) \oplus C_{j-1}$ (mục 2): $C_1$ bị sửa làm hỏng $D_K(C_1)$, và được XOR nguyên bit vào $P_2$. Trên 100000 khóa và block ngẫu nhiên, block bị hỏng khác trung bình 64.00 bit, ít nhất 41 và nhiều nhất 90. Dòng này dùng `RAND_bytes`, nên chữ số đổi theo mỗi lần chạy.

Cả hai hành vi đúng như [SP 800-38A phụ lục D](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=28) mô tả. Với CTR: "the bit error(s) in the decrypted ciphertext block (or segment) occur in the same bit position(s) as in the ciphertext block (or segment); the other bit positions are not affected." Với CBC, lỗi bit trong một block bản mã "will also contain bit errors in the decryption of the succeeding ciphertext block". CBC cũng sửa được có chủ đích, chỉ là phải hy sinh một block.

Phần 3 cũng là lý do lab dùng EVP chứ không dùng `openssl enc`. Lệnh `enc` không hỗ trợ GCM và CCM, "due to having to begin streaming output (e.g., to standard output when -out is not used) before the authentication tag could be validated" ([openssl-enc.pod.in dòng 268-271](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man1/openssl-enc.pod.in#L268-L271)). Cùng một vấn đề: bản rõ có trước khi tag được kiểm.

## 7. Song song và tốc độ

CTR mã hóa các counter block độc lập với nhau, nên AES chạy song song được ở cả hai chiều: "In both CTR encryption and CTR decryption, the forward cipher functions can be performed in parallel" ([SP 800-38A mục 6.5](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=22)). CBC mã hóa bằng $C_j = E_K(P_j \oplus C_{j-1})$ (mục 2), nên block sau phải chờ block trước: "the forward cipher operations cannot be performed in parallel". Còn khi giải mã CBC thì các block bản mã đã có sẵn, nên giải mã song song được ([SP 800-38A mục 6.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=18)).

Với AES-NI, khác biệt này thành khác biệt về tốc độ. Lệnh AESENC có độ trễ 3 chu kỳ, và CPU bắt đầu được 2 lệnh mỗi chu kỳ ([aes.md](../aes/aes.md) mục 10.2). AES-128 cần 10 lệnh AES mỗi block. Khi mã hóa CBC, chuỗi phụ thuộc của một block gồm 10 lệnh AES và một phép XOR với block bản mã trước, nên tốn ít nhất $10 \times 3 + 1 = 31$ chu kỳ. Phép XOR block bản rõ với khóa vòng 0 không nằm trên chuỗi đó, vì OpenSSL làm phép đó trước, khi chưa có $C_{j-1}$ ([aesni-x86_64.pl dòng 244-268](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aesni-x86_64.pl#L244-L268)). 8 block độc lập xen nhau tốn ít nhất $10 / 2 = 5$ chu kỳ mỗi block. OpenSSL viết code theo đúng hai trường hợp này:

- `aesni_ctr32_encrypt_blocks` mã hóa 8 counter block trong mỗi vòng `.Lctr32_loop8` ([aesni-x86_64.pl dòng 1419-1579](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aesni-x86_64.pl#L1419-L1579)).
- Khi mã hóa, `aesni_cbc_encrypt` xử lý một block mỗi vòng `.Lcbc_enc_loop` ([dòng 3767-3780](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aesni-x86_64.pl#L3767-L3780)).
- Khi giải mã, nó xử lý 8 block mỗi vòng `.Lcbc_dec_loop8` ([dòng 3882-4000](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aesni-x86_64.pl#L3882-L4000)).

### 7.1. Tốc độ các chế độ

Chương trình dưới đây đo số chu kỳ mỗi byte của `EVP_CipherUpdate` trên buffer 16 KiB, theo cách ở [sha256.md](../../hash/sha/sha256/sha256.md) mục 9.1 và 9.2, giống lab ECB ở [aes.md](../aes/aes.md) mục 10.3. Số chu kỳ suy ra từ một chuỗi lệnh `xor` phụ thuộc nhau, chạy ngay trước và ngay sau mỗi đoạn đo 50 ms. Mỗi dòng là trung vị của 5 lần chạy, mỗi lần 10 đoạn, kèm min và max. Chương trình chạy trên CPU 2, một luồng của P-core. Nó in mức bận lớn nhất của CPU 1, luồng còn lại của cùng core. Nó bỏ lần chạy nào có CPU 1 bận quá 5%, hay nhận dưới 95% thời gian của CPU 2. Trước khi đo, nó so bản mã CTR của OpenSSL với `ctr::xor_stream`. Trong khối Output, vòng lặp shell thứ hai đặt `OPENSSL_ia32cap` để xóa bit AES-NI, còn vòng thứ ba chạy trên CPU 12, một E-core:

<details>
<summary>Code</summary>

```cpp
// Speed of OpenSSL EVP AES modes in CPU cycles per byte and per block. perf
// counters are closed to users without root, so the clock is read from a
// chain of dependent xor instructions (about one cycle each), timed right
// before and after every 50 ms slice. Each slice runs one EVP_CipherUpdate()
// call per pass over a 16384 byte buffer, again and again (key and IV set
// once, padding off). 5 runs of 10 slices; prints the median and min-max of
// the runs. A run is discarded and repeated when the other hardware thread of
// the same core was more than 5% busy, or when this program got less than 95%
// of its own CPU. For CTR it first checks the output against ctr.hpp.
//   g++ -std=c++17 -O2 -Wall -Wextra modes.cpp -o modes -lcrypto
//   taskset -c 2 ./modes aes-128-ctr enc
#include "code/ctr.hpp"
#include <openssl/evp.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cmath>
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

// CPU time this thread has used so far, in seconds.
static double thread_secs() {
    timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

// Decimals that print x with 3 significant digits.
static int digits(double x) { return std::max(0, 2 - static_cast<int>(std::floor(std::log10(x)))); }

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const std::string name = argv[1];
    const int enc = std::strcmp(argv[2], "enc") == 0;
    const std::vector<int> sib = siblings();

    std::uint8_t key[16], iv[16];
    for (int i = 0; i < 16; ++i) {
        key[i] = static_cast<std::uint8_t>(i);
        iv[i] = static_cast<std::uint8_t>(0xf0 + i);
    }
    std::vector<std::uint8_t> in(16384, 0x61), out(16384);
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!EVP_CipherInit_ex(ctx, EVP_get_cipherbyname(name.c_str()), nullptr, key, iv, enc)) return 1;
    EVP_CIPHER_CTX_set_padding(ctx, 0);
    const auto pass = [&] {
        int len = 0;
        if (!EVP_CipherUpdate(ctx, out.data(), &len, in.data(), static_cast<int>(in.size())) ||
            len != static_cast<int>(in.size()))
            std::exit(1);
    };

    if (name.find("-ctr") != std::string::npos) {
        pass();
        std::vector<std::uint8_t> ref(in.size());
        ctr::xor_stream(aes(key, 16), aes::load(iv), in.data(), ref.data(), in.size());
        std::printf("check: %s %s output equals ctr::xor_stream for 1024 blocks: %s\n", name.c_str(), argv[2],
                    out == ref ? "yes" : "no");
    }

    std::vector<double> per_byte;
    double clock_sum = 0, busy_max = 0;
    int discarded = 0;
    while (per_byte.size() < 5) {
        std::vector<std::pair<long, long>> before;
        for (int c : sib) before.push_back(ticks(c));
        const double cpu0 = thread_secs();
        const auto w0 = clk::now();
        double cycles = 0, passes = 0, secs = 0;
        for (int slice = 0; slice < 10; ++slice) {
            const double f0 = hz();
            const auto t0 = clk::now();
            double s = 0;
            do {
                pass();
                passes += 1;
                s = since(t0);
            } while (s < 0.05);
            cycles += s * (f0 + hz()) / 2;
            secs += s;
        }
        const double own = (thread_secs() - cpu0) / since(w0);
        double busy = 0;
        for (std::size_t i = 0; i < sib.size(); ++i) {
            const auto after = ticks(sib[i]);
            busy = std::max(busy, 100.0 * (after.first - before[i].first) /
                                      std::max(1L, after.second - before[i].second));
        }
        if (busy > 5 || own < 0.95) {
            ++discarded;
            sleep(2);
            continue;
        }
        busy_max = std::max(busy_max, busy);
        per_byte.push_back(cycles / (passes * in.size()));
        clock_sum += cycles / secs;
    }
    EVP_CIPHER_CTX_free(ctx);
    std::sort(per_byte.begin(), per_byte.end());

    const char* cap = std::getenv("OPENSSL_ia32cap");
    const int d = digits(per_byte[2]);
    std::printf("%s %s, ia32cap=%s: %.*f cycles/byte (min %.*f, max %.*f), %.*f cycles/block, %.1f GHz",
                name.c_str(), argv[2], cap ? cap : "(unset)", d, per_byte[2], d, per_byte[0], d, per_byte[4],
                digits(16 * per_byte[2]), 16 * per_byte[2], clock_sum / 5e9);
    for (int c : sib) std::printf(", cpu%d busy max %.1f%%", c, busy_max);
    std::printf(", %d runs discarded\n", discarded);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra modes.cpp -o modes -lcrypto
for r in "ecb enc" "cbc enc" "cbc dec" "ctr enc" "ctr dec" "gcm enc"; do env -u OPENSSL_ia32cap taskset -c 2 ./modes aes-128-$r; done
# -> aes-128-ecb enc, ia32cap=(unset): 0.340 cycles/byte (min 0.332, max 0.343), 5.44 cycles/block, 4.6 GHz, cpu1 busy max 1.9%, 0 runs discarded
# -> aes-128-cbc enc, ia32cap=(unset): 2.12 cycles/byte (min 2.11, max 2.12), 33.8 cycles/block, 4.7 GHz, cpu1 busy max 1.9%, 0 runs discarded
# -> aes-128-cbc dec, ia32cap=(unset): 0.340 cycles/byte (min 0.339, max 0.342), 5.44 cycles/block, 4.7 GHz, cpu1 busy max 1.9%, 0 runs discarded
# -> check: aes-128-ctr enc output equals ctr::xor_stream for 1024 blocks: yes
# -> aes-128-ctr enc, ia32cap=(unset): 0.393 cycles/byte (min 0.390, max 0.395), 6.29 cycles/block, 4.6 GHz, cpu1 busy max 1.9%, 0 runs discarded
# -> check: aes-128-ctr dec output equals ctr::xor_stream for 1024 blocks: yes
# -> aes-128-ctr dec, ia32cap=(unset): 0.395 cycles/byte (min 0.393, max 0.397), 6.32 cycles/block, 4.6 GHz, cpu1 busy max 1.9%, 0 runs discarded
# -> aes-128-gcm enc, ia32cap=(unset): 0.587 cycles/byte (min 0.584, max 0.590), 9.39 cycles/block, 4.4 GHz, cpu1 busy max 1.8%, 0 runs discarded
for r in "ecb enc" "cbc enc" "cbc dec" "ctr enc"; do OPENSSL_ia32cap="~0x200000000000000:~0" taskset -c 2 ./modes aes-128-$r; done
# -> aes-128-ecb enc, ia32cap=~0x200000000000000:~0: 9.57 cycles/byte (min 9.53, max 9.59), 153 cycles/block, 4.6 GHz, cpu1 busy max 1.9%, 0 runs discarded
# -> aes-128-cbc enc, ia32cap=~0x200000000000000:~0: 10.8 cycles/byte (min 10.8, max 10.9), 173 cycles/block, 4.6 GHz, cpu1 busy max 1.9%, 0 runs discarded
# -> aes-128-cbc dec, ia32cap=~0x200000000000000:~0: 7.09 cycles/byte (min 7.06, max 7.13), 113 cycles/block, 4.5 GHz, cpu1 busy max 1.9%, 0 runs discarded
# -> check: aes-128-ctr enc output equals ctr::xor_stream for 1024 blocks: yes
# -> aes-128-ctr enc, ia32cap=~0x200000000000000:~0: 6.25 cycles/byte (min 6.23, max 6.33), 100 cycles/block, 4.5 GHz, cpu1 busy max 1.8%, 0 runs discarded
for r in "ecb enc" "cbc enc" "cbc dec" "ctr enc" "ctr dec" "gcm enc"; do env -u OPENSSL_ia32cap taskset -c 12 ./modes aes-128-$r; done
# -> aes-128-ecb enc, ia32cap=(unset): 0.352 cycles/byte (min 0.346, max 0.358), 5.63 cycles/block, 3.7 GHz, 0 runs discarded
# -> aes-128-cbc enc, ia32cap=(unset): 2.32 cycles/byte (min 2.30, max 2.32), 37.0 cycles/block, 3.7 GHz, 0 runs discarded
# -> aes-128-cbc dec, ia32cap=(unset): 0.367 cycles/byte (min 0.359, max 0.374), 5.87 cycles/block, 3.7 GHz, 0 runs discarded
# -> check: aes-128-ctr enc output equals ctr::xor_stream for 1024 blocks: yes
# -> aes-128-ctr enc, ia32cap=(unset): 0.352 cycles/byte (min 0.349, max 0.354), 5.62 cycles/block, 3.7 GHz, 0 runs discarded
# -> check: aes-128-ctr dec output equals ctr::xor_stream for 1024 blocks: yes
# -> aes-128-ctr dec, ia32cap=(unset): 0.354 cycles/byte (min 0.350, max 0.364), 5.66 cycles/block, 3.7 GHz, 0 runs discarded
# -> aes-128-gcm enc, ia32cap=(unset): 0.599 cycles/byte (min 0.597, max 0.606), 9.59 cycles/block, 3.7 GHz, 0 runs discarded
```

</details>

Các tỉ lệ dưới đây tính từ trung vị ở trên:

<details>
<summary>Output</summary>

```bash
python3 -c '
print("bounds: latency 10 x 3 + 1 = %d cycles/block, throughput 10 / 2 = %d cycles/block" % (10 * 3 + 1, 10 / 2))
for core, ecb, cbc_e, cbc_d, ctr_e, gcm in [("P-core", 5.44, 33.8, 5.44, 6.29, 9.39),
                                           ("E-core", 5.63, 37.0, 5.87, 5.62, 9.59)]:
    print("%s AES-NI: CBC enc/CTR enc %.2f, CBC enc/CBC dec %.2f, CTR/ECB %.2f, CBC enc - 31 = %.1f, GCM - CTR = %.1f cycles/block"
          % (core, cbc_e / ctr_e, cbc_e / cbc_d, ctr_e / ecb, cbc_e - 31, gcm - ctr_e))
ecb, cbc_e, cbc_d, ctr_e = 153, 173, 113, 100
print("P-core no AES-NI: CBC enc/CTR enc %.2f, CBC enc/ECB %.2f, CBC dec/CTR enc %.2f, CTR off/on %.1f, CBC enc off/on %.1f"
      % (cbc_e / ctr_e, cbc_e / ecb, cbc_d / ctr_e, ctr_e / 6.29, cbc_e / 33.8))
'
# -> bounds: latency 10 x 3 + 1 = 31 cycles/block, throughput 10 / 2 = 5 cycles/block
# -> P-core AES-NI: CBC enc/CTR enc 5.37, CBC enc/CBC dec 6.21, CTR/ECB 1.16, CBC enc - 31 = 2.8, GCM - CTR = 3.1 cycles/block
# -> E-core AES-NI: CBC enc/CTR enc 6.58, CBC enc/CBC dec 6.30, CTR/ECB 1.00, CBC enc - 31 = 6.0, GCM - CTR = 4.0 cycles/block
# -> P-core no AES-NI: CBC enc/CTR enc 1.73, CBC enc/ECB 1.13, CBC dec/CTR enc 1.13, CTR off/on 15.9, CBC enc off/on 5.1
```

</details>

Gom lại theo chu kỳ mỗi block, với AES-128:

<div align="center">

| Chế độ | P-core, AES-NI | E-core, AES-NI | P-core, không AES-NI |
|:---|---:|---:|---:|
| ECB, mã hóa | 5.44 | 5.63 | 153 |
| CBC, mã hóa | 33.8 | 37.0 | 173 |
| CBC, giải mã | 5.44 | 5.87 | 113 |
| CTR, mã hóa | 6.29 | 5.62 | 100 |
| CTR, giải mã | 6.32 | 5.66 | không đo |
| GCM, mã hóa | 9.39 | 9.59 | không đo |

</div>

- **CBC khi mã hóa bị giới hạn bởi độ trễ.** 33.8 chu kỳ mỗi block trên P-core, gần 34.2 chu kỳ của vòng serial tự viết trên P-core ở aes.md mục 10.2. Trên E-core, 37.0 chu kỳ cao hơn 32.9 chu kỳ của vòng serial đó trên E-core. Mục 7.2 tách phần cao hơn cận 31 chu kỳ.
- **CTR và giải mã CBC bị giới hạn bởi thông lượng.** CTR tốn 6.29 chu kỳ mỗi block trên P-core, gần cận 5 chu kỳ. Mã hóa CBC tốn gấp 5.37 lần mã hóa CTR trên P-core, và 6.58 lần trên E-core. Giải mã CBC nhanh bằng ECB.
- **Mã hóa và giải mã CTR tốn như nhau**, vì là cùng một hàm.
- **CTR chậm hơn ECB 16% trên P-core**, nhưng bằng ECB trên E-core. Lab chưa giải thích được chênh lệch này. Chỉ đo thời gian thì không tách được chi phí của từng lệnh trong vòng lặp CTR, và trên máy đo không đọc được bộ đếm phần cứng ([sha256.md](../../hash/sha/sha256/sha256.md) mục 9.1).
- **GCM tốn hơn CTR 3.1 chu kỳ mỗi block** trên P-core. Phần thêm này là GHASH ([aes-gcm.md](../aes-gcm/aes-gcm.md) mục 11).
- **Không có AES-NI**, lợi thế của CTR tùy bản cài AES có tận dụng được các block độc lập hay không: mã hóa CBC chỉ tốn gấp 1.73 lần CTR, chứ không còn gấp 5.37 lần. OpenSSL khi đó chọn bản cài theo chế độ ([cipher_aes_hw.c dòng 45-50](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_hw.c#L45-L50), [90-103](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_hw.c#L90-L103)). Mã hóa CBC dùng vpaes, mỗi vòng `.Lcbc_enc_loop` một block ([vpaes-x86_64.pl dòng 936-944](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/vpaes-x86_64.pl#L936-L944)). CTR dùng bản bit-sliced bsaes, mỗi vòng `.Lctr_enc_loop` 8 block ([bsaes-x86_64.pl dòng 1992-2067](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/bsaes-x86_64.pl#L1992-L2067)), và giải mã CBC cũng vậy ([dòng 1688-1730](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/bsaes-x86_64.pl#L1688-L1730)). Mã hóa ECB bằng vpaes, trên các block độc lập, cũng chỉ nhanh hơn mã hóa CBC 1.13 lần.

### 7.2. Chuỗi phụ thuộc của mã hóa CBC

Cận 31 chu kỳ ở trên coi mỗi lệnh trên chuỗi chỉ tốn đúng độ trễ của nó. [aes.md](../aes/aes.md) mục 10.2 đo được rằng mỗi lần kết quả đi từ lệnh AES sang lệnh XOR rồi quay về lệnh AES, chuỗi tốn thêm 2 chu kỳ trên P-core và 1 chu kỳ trên E-core. Vòng `.Lcbc_enc_loop` có đúng một lần như vậy mỗi block: `aesenclast` của block trước, `xorps` với block bản rõ, rồi `aesenc` đầu tiên của block sau. Vậy chuỗi của một block gồm 9 lệnh `aesenc` và một cặp `aesenclast`, `xorps`.

Chương trình dưới đây đo chuỗi đó, rồi đo một bản sao của vòng `.Lcbc_enc_loop`. Bản sao có cùng lệnh, cùng thanh ghi, cùng thứ tự, và cùng vị trí trong dòng 64 byte như vòng trong `libcrypto.so.3`. Bốn biến thể của bản sao, mỗi biến thể đổi một điều: `xorps` thành `pxor`, thêm một lệnh nop 2 byte trước hay sau vòng lặp các vòng AES, và trải phẳng (unroll) vòng lặp đó. Cuối cùng nó đo chính EVP aes-128-cbc. Mỗi dòng là trung vị của 5 lần chạy, đo và bỏ lần chạy như ở mục 7.1. Lệnh `objdump` đầu tiên in vị trí và mã băm SHA-256 của từng vòng lặp, để so bản sao với `libcrypto.so.3`:

<details>
<summary>Code</summary>

```cpp
// Where OpenSSL's AES-NI CBC encryption spends its cycles per block. Rows:
// dependent chains of aesenc and an xor; a replica of OpenSSL 3.0.2
// .Lcbc_enc_loop (aesni-x86_64.pl 3767-3780 with aesni_generate1, 244-268;
// the same instructions, registers, order and offset in a 64-byte line as in
// libcrypto.so.3); variants that change one thing (xorps -> pxor, a 2-byte nop
// before or after the round loop, the round loop unrolled); EVP aes-128-cbc.
// The clock is a chain of dependent xor instructions (about one cycle each)
// timed right before and after every 50 ms slice. 5 runs of 10 slices; median
// and min-max of the runs. A run is discarded and repeated when the other hardware thread of the
// same core was more than 5% busy or this program got less than 95% of its CPU.
//   g++ -std=c++17 -O2 -Wall -Wextra cbcloop.cpp -o cbcloop -lcrypto
//   taskset -c 2 ./cbcloop
#include "../aes/code/aes.hpp"
#include <openssl/evp.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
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

// CPU time this thread has used so far, in seconds.
static double thread_secs() {
    timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

// Median cycles per unit of 5 accepted runs; prints the row.
static double measure(const char* name, const char* unit, double units, const std::function<void()>& run) {
    static const std::vector<int> sib = siblings();
    std::vector<double> per_unit;
    double busy_max = 0;
    int discarded = 0;
    while (per_unit.size() < 5) {
        std::vector<std::pair<long, long>> before;
        for (int c : sib) before.push_back(ticks(c));
        const double cpu0 = thread_secs();
        const auto w0 = clk::now();
        double cycles = 0, calls = 0;
        for (int slice = 0; slice < 10; ++slice) {
            const double f0 = hz();
            const auto t0 = clk::now();
            double s = 0;
            do {
                run();
                calls += 1;
                s = since(t0);
            } while (s < 0.05);
            cycles += s * (f0 + hz()) / 2;
        }
        const double own = (thread_secs() - cpu0) / since(w0);
        double busy = 0;
        for (std::size_t i = 0; i < sib.size(); ++i) {
            const auto after = ticks(sib[i]);
            busy = std::max(busy, 100.0 * (after.first - before[i].first) /
                                      std::max(1L, after.second - before[i].second));
        }
        if (busy > 5 || own < 0.95) {
            ++discarded;
            sleep(2);
            continue;
        }
        busy_max = std::max(busy_max, busy);
        per_unit.push_back(cycles / (calls * units));
    }
    std::sort(per_unit.begin(), per_unit.end());
    std::printf("%-34s %6.2f cycles/%s (median of 5, min %.2f, max %.2f)", name, per_unit[2], unit, per_unit[0],
                per_unit[4]);
    for (int c : sib) std::printf(", cpu%d busy max %.1f%%", c, busy_max);
    std::printf(", %d discarded\n", discarded);
    return per_unit[2];
}

alignas(16) static std::uint8_t ks[244];  // AES_KEY: 11 round keys, then rounds = 9 at offset 240

// 1000 iterations of 8 steps, each step BODY applied to xmm1 with xmm0 as the
// other operand: one dependency chain through xmm1. xmm0 is loaded inside the
// asm (round key 0), so it never holds a value from compiled C++ code.
#define CHAIN(BODY)                                                                                     \
    [] {                                                                                                \
        long c = 1000;                                                                                  \
        asm volatile("movups (%1), %%xmm0\n1:\n\t.rept 8\n\t" BODY "\n\t.endr\n\tdec %0\n\tjnz 1b"     \
                     : "+r"(c) : "r"(ks) : "xmm0", "xmm1");                                             \
    }

// The CBC encrypt loop of aesni_cbc_encrypt with the registers it uses:
// rdi input, rsi output, rdx length, rcx key (rounds at offset 240).
// The loop starts 48 bytes past a 64-byte boundary, as in libcrypto.so.3.
// BEFORE and AFTER go right before and right after the 9 rounds.
#define CBC_ENC(XOR, BEFORE, ROUNDS, AFTER)                                                             \
    [](const std::uint8_t* in, std::uint8_t* out, long len, const std::uint8_t* key, std::uint8_t* iv) { \
        asm volatile("mov 240(%%rcx), %%r10d\n\tmov %%rcx, %%r11\n\tmovups (%4), %%xmm2\n\t"            \
                     "mov %%r10d, %%eax\n\tsub $16, %%rdx\n\tjmp 1f\n\t.p2align 6\n\t.skip 48, 0x90\n"    \
                     "1:\n\tmovups (%%rdi), %%xmm3\n\tlea 16(%%rdi), %%rdi\n\t"                           \
                     "movups (%%rcx), %%xmm0\n\tmovups 16(%%rcx), %%xmm1\n\t" XOR " %%xmm0, %%xmm3\n\t"   \
                     "lea 32(%%rcx), %%rcx\n\t" XOR " %%xmm3, %%xmm2\n\t" BEFORE ROUNDS AFTER             \
                     "aesenclast %%xmm1, %%xmm2\n\tmov %%r10d, %%eax\n\tmov %%r11, %%rcx\n\t"             \
                     "movups %%xmm2, (%%rsi)\n\tlea 16(%%rsi), %%rsi\n\tsub $16, %%rdx\n\tjnc 1b\n\t"     \
                     "movups %%xmm2, (%4)"                                                                \
                     : "+D"(in), "+S"(out), "+d"(len), "+c"(key)                                          \
                     : "r"(iv)                                                                            \
                     : "rax", "r10", "r11", "xmm0", "xmm1", "xmm2", "xmm3", "cc", "memory");              \
    }
// OpenSSL's .Loop_enc1: 9 iterations for AES-128 (rounds = 9 at offset 240).
#define ROUND_LOOP                                                                                      \
    "2:\n\taesenc %%xmm1, %%xmm2\n\tdec %%eax\n\tmovups (%%rcx), %%xmm1\n\tlea 16(%%rcx), %%rcx\n\tjnz 2b\n\t"
// The same 9 rounds straight-line; round keys still loaded from memory.
#define ROUND_UNROLLED                                                                                  \
    ".irp off,0,16,32,48,64,80,96,112\n\taesenc %%xmm1, %%xmm2\n\tmovups \\off(%%rcx), %%xmm1\n\t.endr\n\t" \
    "aesenc %%xmm1, %%xmm2\n\tmovups 128(%%rcx), %%xmm1\n\t"

#define NOP2 "xchg %%ax, %%ax\n\t"  // the 2-byte nop 66 90

using cbc_fn = void (*)(const std::uint8_t*, std::uint8_t*, long, const std::uint8_t*, std::uint8_t*);

int main() {
    std::uint8_t key[16], iv0[16];
    for (int i = 0; i < 16; ++i) {
        key[i] = static_cast<std::uint8_t>(i);
        iv0[i] = static_cast<std::uint8_t>(0xf0 + i);
    }
    const aes a(key, 16);
    for (int r = 0; r <= 10; ++r) std::copy_n(a.round_key(r).data(), 16, ks + 16 * r);
    ks[240] = 9;
    std::printf("dependent chains, one per row:\n");
    const double lat = measure("aesenc", "insn", 8000, CHAIN("aesenc %%xmm0, %%xmm1"));
    const double pair_pxor =
        measure("aesenc, pxor", "pair", 8000, CHAIN("aesenc %%xmm0, %%xmm1\n\tpxor %%xmm0, %%xmm1"));
    const double pair_xorps =
        measure("aesenc, xorps", "pair", 8000, CHAIN("aesenc %%xmm0, %%xmm1\n\txorps %%xmm0, %%xmm1"));
    const double pair_last =
        measure("aesenclast, xorps", "pair", 8000, CHAIN("aesenclast %%xmm0, %%xmm1\n\txorps %%xmm0, %%xmm1"));

    const long len = 16384;
    std::vector<std::uint8_t> in(len), out(len), ref(len);
    for (long i = 0; i < len; ++i) in[i] = static_cast<std::uint8_t>(i * 7);

    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!EVP_EncryptInit_ex(ctx, EVP_aes_128_cbc(), nullptr, key, iv0)) return 1;
    EVP_CIPHER_CTX_set_padding(ctx, 0);
    const auto evp = [&] {
        int n = 0;
        if (!EVP_EncryptUpdate(ctx, out.data(), &n, in.data(), static_cast<int>(len)) || n != len) std::exit(1);
    };
    evp();
    ref = out;

    const struct { const char* name; cbc_fn run; } variants[] = {
        {"replica (as OpenSSL)", CBC_ENC("xorps", "", ROUND_LOOP, "")},
        {"replica, pxor", CBC_ENC("pxor", "", ROUND_LOOP, "")},
        {"replica, nop before round loop", CBC_ENC("xorps", NOP2, ROUND_LOOP, "")},
        {"replica, nop after round loop", CBC_ENC("xorps", "", ROUND_LOOP, NOP2)},
        {"replica, rounds unrolled", CBC_ENC("xorps", "", ROUND_UNROLLED, "")},
    };
    std::printf("CBC encryption of 16384 bytes, AES-128:\n");
    std::vector<double> block;
    for (const auto& v : variants) {
        std::uint8_t iv[16];
        std::copy_n(iv0, 16, iv);
        v.run(in.data(), out.data(), len, ks, iv);
        if (out != ref) {
            std::printf("%s: output differs from EVP aes-128-cbc\n", v.name);
            return 1;
        }
        block.push_back(measure(v.name, "block", len / 16, [&] { v.run(in.data(), out.data(), len, ks, iv); }));
    }
    std::printf("check: the 5 replicas' output equals EVP aes-128-cbc for 1024 blocks: yes\n");
    block.push_back(measure("EVP aes-128-cbc", "block", len / 16, evp));

    std::printf("pair cost minus aesenc minus 1: pxor %.2f, xorps %.2f, aesenclast+xorps %.2f cycles\n",
                pair_pxor - lat - 1, pair_xorps - lat - 1, pair_last - lat - 1);
    const double model = 9 * lat + pair_last;
    std::printf("model 9 x aesenc + (aesenclast, xorps) = %.2f cycles/block; minus 31 = %.2f\n", model, model - 31);
    std::printf("above the model: replica %.2f, pxor %.2f, nop before %.2f, nop after %.2f, unrolled %.2f, "
                "EVP %.2f cycles/block\n", block[0] - model, block[1] - model, block[2] - model, block[3] - model,
                block[4] - model, block[5] - model);
    EVP_CIPHER_CTX_free(ctx);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra cbcloop.cpp -o cbcloop -lcrypto
for f in cbcloop /usr/lib/x86_64-linux-gnu/libcrypto.so.3; do objdump -d $f | python3 -c '
import hashlib, sys
ins = [(int(t[0][:-1], 16), t[1].replace(" ", ""), " ".join(t[2].split()))
       for t in (l.split("\t") for l in sys.stdin) if len(t) == 3 and t[0].startswith("  ")]
for k in range(len(ins) - 9):
    if ins[k][2] == "movups (%rdi),%xmm3" and ins[k + 1][2] == "lea 0x10(%rdi),%rdi":
        j = next(j for j in range(k, k + 9) if ins[j][2] == "aesenc %xmm1,%xmm2")
        end = next(e for e in range(k, k + 60) if ins[e][2].startswith("jae "))
        code = "".join(i[1] for i in ins[k:end + 1])
        print("%s: loop at %d mod 64, %d bytes, sha256 %s, round loop at %d mod 64 after \"%s\", then \"%s\"" % (
              sys.argv[1], ins[k][0] % 64, len(code) // 2, hashlib.sha256(bytes.fromhex(code)).hexdigest()[:12],
              ins[j][0] % 64, ins[j - 1][2], ins[j + 1][2]))
' $(basename $f); done
# -> cbcloop: loop at 48 mod 64, 135 bytes, sha256 658cfb85c1f8, round loop at 8 mod 64 after "xorps %xmm3,%xmm2", then "movups (%rcx),%xmm1"
# -> cbcloop: loop at 48 mod 64, 66 bytes, sha256 8e03c5afa962, round loop at 8 mod 64 after "xorps %xmm3,%xmm2", then "dec %eax"
# -> cbcloop: loop at 48 mod 64, 66 bytes, sha256 806be8c753dc, round loop at 10 mod 64 after "xchg %ax,%ax", then "dec %eax"
# -> cbcloop: loop at 48 mod 64, 66 bytes, sha256 72ee57eacf80, round loop at 10 mod 64 after "pxor %xmm3,%xmm2", then "dec %eax"
# -> cbcloop: loop at 48 mod 64, 64 bytes, sha256 b2214f76bf6b, round loop at 8 mod 64 after "xorps %xmm3,%xmm2", then "dec %eax"
# -> libcrypto.so.3: loop at 48 mod 64, 64 bytes, sha256 b2214f76bf6b, round loop at 8 mod 64 after "xorps %xmm3,%xmm2", then "dec %eax"
taskset -c 2 ./cbcloop
# -> dependent chains, one per row:
# -> aesenc                               2.97 cycles/insn (median of 5, min 2.90, max 2.98), cpu1 busy max 1.9%, 0 discarded
# -> aesenc, pxor                         5.95 cycles/pair (median of 5, min 5.95, max 5.97), cpu1 busy max 1.9%, 0 discarded
# -> aesenc, xorps                        5.98 cycles/pair (median of 5, min 5.93, max 5.99), cpu1 busy max 1.9%, 0 discarded
# -> aesenclast, xorps                    5.98 cycles/pair (median of 5, min 5.93, max 5.99), cpu1 busy max 0.0%, 0 discarded
# -> CBC encryption of 16384 bytes, AES-128:
# -> replica (as OpenSSL)                33.90 cycles/block (median of 5, min 33.90, max 33.96), cpu1 busy max 1.9%, 0 discarded
# -> replica, pxor                       33.93 cycles/block (median of 5, min 33.06, max 34.05), cpu1 busy max 0.0%, 0 discarded
# -> replica, nop before round loop      33.88 cycles/block (median of 5, min 33.83, max 33.99), cpu1 busy max 0.0%, 0 discarded
# -> replica, nop after round loop       33.80 cycles/block (median of 5, min 33.76, max 33.89), cpu1 busy max 1.9%, 0 discarded
# -> replica, rounds unrolled            33.30 cycles/block (median of 5, min 33.27, max 33.46), cpu1 busy max 0.0%, 0 discarded
# -> check: the 5 replicas' output equals EVP aes-128-cbc for 1024 blocks: yes
# -> EVP aes-128-cbc                     34.03 cycles/block (median of 5, min 33.92, max 34.25), cpu1 busy max 1.9%, 0 discarded
# -> pair cost minus aesenc minus 1: pxor 1.98, xorps 2.01, aesenclast+xorps 2.01 cycles
# -> model 9 x aesenc + (aesenclast, xorps) = 32.71 cycles/block; minus 31 = 1.71
# -> above the model: replica 1.19, pxor 1.22, nop before 1.17, nop after 1.09, unrolled 0.59, EVP 1.31 cycles/block
taskset -c 12 ./cbcloop
# -> dependent chains, one per row:
# -> aesenc                               2.99 cycles/insn (median of 5, min 2.97, max 3.01), 0 discarded
# -> aesenc, pxor                         4.98 cycles/pair (median of 5, min 4.84, max 5.01), 0 discarded
# -> aesenc, xorps                        4.94 cycles/pair (median of 5, min 4.91, max 5.09), 0 discarded
# -> aesenclast, xorps                    5.00 cycles/pair (median of 5, min 4.95, max 5.06), 0 discarded
# -> CBC encryption of 16384 bytes, AES-128:
# -> replica (as OpenSSL)                35.98 cycles/block (median of 5, min 35.63, max 36.26), 0 discarded
# -> replica, pxor                       32.12 cycles/block (median of 5, min 31.91, max 32.48), 0 discarded
# -> replica, nop before round loop      32.30 cycles/block (median of 5, min 31.72, max 32.42), 0 discarded
# -> replica, nop after round loop       32.22 cycles/block (median of 5, min 31.52, max 32.28), 0 discarded
# -> replica, rounds unrolled            32.21 cycles/block (median of 5, min 31.67, max 32.43), 0 discarded
# -> check: the 5 replicas' output equals EVP aes-128-cbc for 1024 blocks: yes
# -> EVP aes-128-cbc                     36.94 cycles/block (median of 5, min 36.65, max 37.23), 0 discarded
# -> pair cost minus aesenc minus 1: pxor 0.98, xorps 0.95, aesenclast+xorps 1.01 cycles
# -> model 9 x aesenc + (aesenclast, xorps) = 31.94 cycles/block; minus 31 = 0.94
# -> above the model: replica 4.04, pxor 0.18, nop before 0.36, nop after 0.28, unrolled 0.27, EVP 5.00 cycles/block
for c in 2 12; do for i in 1 2 3 4 5; do taskset -c $c ./cbcloop | grep -E '^(model|above)'; done; done
# -> model 9 x aesenc + (aesenclast, xorps) = 32.54 cycles/block; minus 31 = 1.54
# -> above the model: replica 1.24, pxor 1.36, nop before 1.13, nop after 1.33, unrolled 0.74, EVP 1.56 cycles/block
# -> model 9 x aesenc + (aesenclast, xorps) = 32.96 cycles/block; minus 31 = 1.96
# -> above the model: replica 1.20, pxor 1.12, nop before 1.22, nop after 1.14, unrolled 0.47, EVP 1.12 cycles/block
# -> model 9 x aesenc + (aesenclast, xorps) = 32.69 cycles/block; minus 31 = 1.69
# -> above the model: replica 1.21, pxor 1.27, nop before 1.31, nop after 1.30, unrolled 0.58, EVP 1.24 cycles/block
# -> model 9 x aesenc + (aesenclast, xorps) = 32.39 cycles/block; minus 31 = 1.39
# -> above the model: replica 1.42, pxor 1.51, nop before 1.53, nop after 1.35, unrolled 0.95, EVP 1.03 cycles/block
# -> model 9 x aesenc + (aesenclast, xorps) = 32.44 cycles/block; minus 31 = 1.44
# -> above the model: replica 1.46, pxor 1.44, nop before 1.46, nop after 1.46, unrolled 0.85, EVP 1.47 cycles/block
# -> model 9 x aesenc + (aesenclast, xorps) = 31.79 cycles/block; minus 31 = 0.79
# -> above the model: replica 4.62, pxor 0.12, nop before 0.56, nop after 0.26, unrolled 0.50, EVP 5.12 cycles/block
# -> model 9 x aesenc + (aesenclast, xorps) = 31.90 cycles/block; minus 31 = 0.90
# -> above the model: replica 3.97, pxor 0.38, nop before 0.19, nop after 0.76, unrolled 0.20, EVP 5.08 cycles/block
# -> model 9 x aesenc + (aesenclast, xorps) = 31.96 cycles/block; minus 31 = 0.96
# -> above the model: replica 4.37, pxor 0.26, nop before 0.25, nop after 0.64, unrolled 0.28, EVP 4.98 cycles/block
# -> model 9 x aesenc + (aesenclast, xorps) = 31.99 cycles/block; minus 31 = 0.99
# -> above the model: replica 4.23, pxor 0.36, nop before 0.22, nop after 0.15, unrolled 0.41, EVP 4.99 cycles/block
# -> model 9 x aesenc + (aesenclast, xorps) = 32.02 cycles/block; minus 31 = 1.02
# -> above the model: replica 4.17, pxor -0.00, nop before 0.00, nop after 0.21, unrolled 0.00, EVP 4.87 cycles/block
python3 -c '
for core, model, rep, pxor, nb, na, unr, evp in [("P-core", 32.71, 33.90, 33.93, 33.88, 33.80, 33.30, 34.03),
                                                  ("E-core", 31.94, 35.98, 32.12, 32.30, 32.22, 32.21, 36.94)]:
    print("%s: EVP - 31 = %.2f = (model - 31) %.2f + (unrolled - model) %.2f + (replica - unrolled) %.2f + (EVP - replica) %.2f"
          % (core, evp - 31, model - 31, unr - model, rep - unr, evp - rep))
    print("%s: replica minus pxor %.2f, minus nop before %.2f, minus nop after %.2f, minus unrolled %.2f cycles/block"
          % (core, rep - pxor, rep - nb, rep - na, rep - unr))
for core, runs in [("P-core", [(1.24, 0.74), (1.20, 0.47), (1.21, 0.58), (1.42, 0.95), (1.46, 0.85)]),
                   ("E-core", [(4.62, 0.50), (3.97, 0.20), (4.37, 0.28), (4.23, 0.41), (4.17, 0.00)])]:
    print("%s repeats: replica - unrolled = %s cycles/block" % (core, ", ".join("%.2f" % (r - u) for r, u in runs)))
'
# -> P-core: EVP - 31 = 3.03 = (model - 31) 1.71 + (unrolled - model) 0.59 + (replica - unrolled) 0.60 + (EVP - replica) 0.13
# -> P-core: replica minus pxor -0.03, minus nop before 0.02, minus nop after 0.10, minus unrolled 0.60 cycles/block
# -> E-core: EVP - 31 = 5.94 = (model - 31) 0.94 + (unrolled - model) 0.27 + (replica - unrolled) 3.77 + (EVP - replica) 0.96
# -> E-core: replica minus pxor 3.86, minus nop before 3.68, minus nop after 3.76, minus unrolled 3.77 cycles/block
# -> P-core repeats: replica - unrolled = 0.50, 0.73, 0.63, 0.47, 0.61 cycles/block
# -> E-core repeats: replica - unrolled = 4.12, 3.77, 4.09, 3.82, 4.17 cycles/block
```

</details>

- **Vị trí code**: dòng thứ năm là bản sao, dòng cuối là vòng trong `libcrypto.so.3`. Hai vòng có cùng 64 byte (cùng 12 chữ số hex đầu của SHA-256), cùng bắt đầu ở offset 48 của dòng 64 byte, và có vòng lặp các vòng AES ở offset 8. Bốn dòng đầu là bốn biến thể: unroll (135 byte), rồi nop sau, nop trước và `pxor` (cùng 66 byte).
- **Chuỗi phụ thuộc**: `aesenc` tốn 2.97 chu kỳ trên P-core và 2.99 trên E-core. Một cặp lệnh AES, XOR tốn hơn độ trễ `aesenc` đo được cộng 1 chu kỳ của XOR từ 1.98 tới 2.01 chu kỳ trên P-core, và từ 0.95 tới 1.01 chu kỳ trên E-core, đúng như aes.md mục 10.2. `xorps` tốn bằng `pxor`.
- **Mô hình** 9 lần `aesenc` cộng một cặp `aesenclast`, `xorps` cho 32.71 chu kỳ trên P-core và 31.94 trên E-core, tức 1.71 và 0.94 chu kỳ trên cận 31.
- **P-core**: bản sao tốn 33.90 chu kỳ, EVP 34.03. Đổi `xorps` thành `pxor` hay thêm nop đổi kết quả không quá 0.1 chu kỳ, còn unroll bớt 0.60 chu kỳ. Dòng `python3` chia 3.03 chu kỳ EVP vượt cận 31 thành bốn phần: 1.71 của mô hình, 0.59 của bản unroll trên mô hình, 0.60 của vòng lặp các vòng AES, và 0.13 giữa bản sao và EVP. 0.59 chu kỳ của bản unroll chưa giải thích được.
- **E-core**: bản sao tốn 35.98 chu kỳ, EVP 36.94. Cả bốn biến thể chỉ tốn 32.12 tới 32.30 chu kỳ, hơn mô hình 0.18 tới 0.36. Biến thể `pxor` và biến thể nop trước có mọi lệnh nhảy và đích nhảy ở cùng địa chỉ, và chạy nhanh như nhau, nên `xorps` không phải nguyên nhân. Bản sao chậm hơn các biến thể 3.68 tới 3.86 chu kỳ vì đúng cách xếp code của OpenSSL: dời một phần vòng lặp đi 2 byte là đủ làm phần dư biến mất. EVP còn chậm hơn bản sao 0.96 chu kỳ dù có cùng 64 byte ở cùng vị trí, nên vị trí trong dòng 64 byte chưa mô tả đủ hiện tượng. Lab không chỉ ra được bộ phận nào của E-core gây ra phần dư này, vì không đọc được bộ đếm phần cứng.
- **Năm lần chạy lặp** cho chênh lệch giữa bản sao và bản unroll từ 0.47 tới 0.73 chu kỳ trên P-core, và từ 3.77 tới 4.17 chu kỳ trên E-core.

## 8. Giới hạn dữ liệu của một khóa

Một khóa CTR có hai giới hạn khác nhau. Trong một message, phần đếm có $m$ bit nên chỉ đếm được $2^m$ giá trị. Trên mọi dữ liệu mã hóa với khóa đó, keystream dần phân biệt được với dãy ngẫu nhiên, theo nghịch lý ngày sinh (birthday paradox).

### 8.1. Trong một message

Mỗi bố cục ở mục 4.1 có giới hạn riêng:

- **SP 800-38A**: với cách thứ hai của phụ lục B.2, mỗi message có ít hơn $2^m$ block. Điều kiện này chặt hơn điều kiện của hàm tăng chuẩn ở mục 4.2 một block, vì chỉ số $j$ chạy từ 1 và $[j]_m$ chỉ viết được khi $j < 2^m$. Với cách thứ nhất, tổng số block của mọi message dưới một khóa không quá $2^m$ ([phụ lục B.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=26)).
- **RFC 3686**: mỗi packet tối đa "(2^32)-1 blocks = 4,294,967,295 blocks = 68,719,476,720 octets" ([RFC 3686 mục 4](https://www.rfc-editor.org/rfc/rfc3686#section-4)). Số đếm chạy từ 1 tới $2^{32} - 1$ và không bao giờ quấn về 0.
- **GCM**: $\mathrm{len}(P) \le 2^{39} - 256$ bit ([SP 800-38D mục 5.2.1.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=16)). Con số đó là $2^{32} - 2$ block (phép tính ở mục 8.3), đúng bằng số giá trị counter từ 2 tới $2^{32} - 1$. Giá trị 1 là số đếm của $J_0$, dùng cho tag (mục 4.1). Nếu message dài thêm, block kế tiếp sẽ dùng số đếm 0, vì $\mathrm{inc}_{32}$ quấn về 0. Block sau nữa dùng số đếm 1, tức $J_0$, nên block keystream $E_K(J_0)$ dùng để mã hóa tag bị dùng lại cho dữ liệu. Đây là suy luận của note: SP 800-38D không ghi lý do của giới hạn.

[RFC 5116 mục 5.1](https://www.rfc-editor.org/rfc/rfc5116#section-5.1) ghi P_MAX của AEAD_AES_128_GCM là $2^{36} - 31$ octet. [Erratum 5219](https://www.rfc-editor.org/errata/eid5219), đang ở trạng thái Reported, sửa thành $2^{36} - 32$ octet, với lý do: "(2^39-256) / 8 = 2^36 - 32".

Ở cả RFC 3686 lẫn GCM với IV 96 bit, giới hạn độ dài giữ cho 32 bit cuối của counter block không tràn trong một message. Vì vậy trong mọi message hợp lệ của hai giao thức đó, `inc32` và `inc128` cho cùng các counter block (mục 4.2).

### 8.2. Giới hạn birthday

Keystream của CTR dưới một khóa không bao giờ có hai block trùng nhau: các counter block khác nhau, và $E_K$ là một hoán vị. Một dãy $q$ block ngẫu nhiên thật, mỗi block $n$ bit, thì có hai block trùng nhau với xác suất:

$$
\Pr[\text{repeat}] = 1 - \prod_{i=0}^{q-1} \left(1 - \frac{i}{2^n}\right) \le \frac{q(q-1)}{2^{n+1}}
$$

Keystream không lặp làm lộ thông tin về bản rõ. Với hai block $i \ne j$ dưới cùng một khóa, $C_i \oplus C_j = P_i \oplus P_j \oplus O_i \oplus O_j$, mà $O_i \ne O_j$, nên $P_i \oplus P_j \ne C_i \oplus C_j$. Kẻ tấn công biết $P_i$ thì loại được một giá trị của $P_j$, là $P_i \oplus C_i \oplus C_j$. Với keystream ngẫu nhiên thật thì không loại được giá trị nào. Mỗi cặp block chỉ loại một giá trị trong $2^n$, nhưng số cặp tăng theo $q^2$, nên lượng thông tin lộ ra đáng kể khi $q$ tiến gần $2^{n/2}$.

Kẻ tấn công thấy keystream, ví dụ qua các block bản rõ đã biết, thì đoán "ngẫu nhiên" khi có block lặp và đoán "CTR" khi không có. Lợi thế (advantage) của phép đoán là hiệu giữa xác suất đoán "ngẫu nhiên" khi dãy là ngẫu nhiên thật và khi dãy là keystream CTR. Lợi thế đó tăng theo $q^2$. Với $n = 128$, hiệu ứng chỉ thấy được quanh $2^{64}$ block. Lab dưới đây thu nhỏ block xuống $n = 16$ bit. Block cipher đồ chơi là một hoán vị ngẫu nhiên của $2^{16}$ giá trị, đổi mới ở mỗi lần thử như một khóa mới. Với mỗi $q$, chương trình đếm tỉ lệ lần thử có block lặp, trên 10000 lần thử:

<details>
<summary>Code</summary>

```cpp
// A 16-bit block cipher (a random permutation) in CTR mode never repeats a keystream
// block; a truly random stream of 16-bit blocks does, after about 2^(16/2) blocks.
//   g++ -std=c++17 -O2 -Wall -Wextra birthday.cpp -o birthday && ./birthday
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <random>
#include <vector>

constexpr int n_bits = 16;
constexpr uint32_t n_values = 1u << n_bits;
constexpr int trials = 10000;
constexpr int q_max = 1024;

// Number of blocks up to and including the first repeated value, q_max + 1 if none.
template <class Next>
int first_repeat(Next next, std::vector<int>& seen, int stamp) {
    for (int i = 1; i <= q_max; ++i) {
        uint32_t v = next();
        if (seen[v] == stamp) return i;
        seen[v] = stamp;
    }
    return q_max + 1;
}

int main() {
    std::mt19937_64 rng(1);
    std::vector<uint32_t> pi(n_values);
    std::vector<int> seen(n_values, 0), ctr_first(trials), rnd_first(trials);
    for (int t = 0; t < trials; ++t) {
        std::iota(pi.begin(), pi.end(), 0u);  // fresh key = fresh random permutation
        for (uint32_t i = n_values - 1; i > 0; --i)
            std::swap(pi[i], pi[std::uniform_int_distribution<uint32_t>(0, i)(rng)]);
        uint32_t c = rng() % n_values;  // initial counter block c0
        ctr_first[t] = first_repeat([&] { return pi[c++ % n_values]; }, seen, 2 * t + 1);
        rnd_first[t] = first_repeat([&] { return uint32_t(rng() % n_values); }, seen, 2 * t + 2);
    }
    std::printf("n = %d bits, %d trials per q\n", n_bits, trials);
    std::printf("%5s %7s %7s %7s %12s %9s\n", "q", "CTR", "random", "exact", "q(q-1)/2^17", "advantage");
    for (int q : {16, 64, 128, 256, 301, 362, 512, 1024}) {
        int ctr_rep = 0, rnd_rep = 0;
        for (int t = 0; t < trials; ++t) {
            ctr_rep += ctr_first[t] <= q;
            rnd_rep += rnd_first[t] <= q;
        }
        double exact = 1.0;
        for (int i = 0; i < q; ++i) exact *= 1.0 - double(i) / n_values;
        double ctr_frac = double(ctr_rep) / trials, rnd_frac = double(rnd_rep) / trials;
        std::printf("%5d %7.4f %7.4f %7.4f %12.4f %9.4f%s\n", q, ctr_frac, rnd_frac, 1.0 - exact,
                    q * (q - 1.0) / (2.0 * n_values), rnd_frac - ctr_frac,
                    q == 1 << n_bits / 2 ? "  <- q = 2^(n/2)" : "");
    }
    long double q128 = std::ldexp(1.0L, 128 / 2);
    std::printf("n = 128: q = 2^(n/2) = %.0Lf blocks = %.0Lf bytes = %.0Lf EiB\n", q128,
                16 * q128, 16 * q128 / std::ldexp(1.0L, 60));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra birthday.cpp -o birthday && ./birthday
# -> n = 16 bits, 10000 trials per q
# ->     q     CTR  random   exact  q(q-1)/2^17 advantage
# ->    16  0.0000  0.0019  0.0018       0.0018    0.0019
# ->    64  0.0000  0.0303  0.0303       0.0308    0.0303
# ->   128  0.0000  0.1191  0.1167       0.1240    0.1191
# ->   256  0.0000  0.4002  0.3927       0.4980    0.4002  <- q = 2^(n/2)
# ->   301  0.0000  0.5047  0.4984       0.6889    0.5047
# ->   362  0.0000  0.6407  0.6317       0.9970    0.6407
# ->   512  0.0000  0.8687  0.8648       1.9961    0.8687
# ->  1024  0.0000  0.9998  0.9997       7.9922    0.9998
# -> n = 128: q = 2^(n/2) = 18446744073709551616 blocks = 295147905179352825856 bytes = 256 EiB
```

</details>

- **Cột `CTR`** luôn bằng 0: counter block khác nhau qua một hoán vị cho đầu ra khác nhau.
- **Cột `random`** khớp cột `exact`, xác suất tính theo công thức trên, tới khoảng chữ số thập phân thứ hai.
- **Cột `q(q-1)/2^17`** là cận trên. Nó gần đúng khi $q$ nhỏ, nhưng ở $q = 256$ đã cho 0.4980 so với 0.3927, và vượt 1 từ $q = 512$.
- **Cột `advantage`** bằng cột `random`, vì cột `CTR` bằng 0. Ở $q = 2^{n/2} = 256$, lợi thế là 0.4002, gần giá trị chính xác 0.3927. Tới $q = 1024$ phép đoán gần như luôn đúng.
- **Dòng cuối**: với $n = 128$, cùng mức đó ứng với $2^{64}$ block, tức 256 EiB.

Lý thuyết cho ra cùng số hạng đó. [Bellare, Desai, Jokipii và Rogaway (1997)](https://cseweb.ucsd.edu/~mihir/papers/sym-enc.pdf#page=20) chứng minh ở Theorem 13 rằng lợi thế của mọi kẻ tấn công vào CTR không quá 2 lần lợi thế PRF (pseudorandom function) của block cipher. Lợi thế PRF là lợi thế phân biệt block cipher với một hàm ngẫu nhiên. Proposition 8 ([trang 18](https://cseweb.ucsd.edu/~mihir/papers/sym-enc.pdf#page=18)) cho biết lợi thế PRF của một hoán vị không quá lợi thế phân biệt nó với một hoán vị ngẫu nhiên, cộng thêm $q^2 / 2^{n+1}$. Ở đây $n$ là độ dài block, bài báo gọi là $l$. Ghép hai kết quả, cận của CTR dùng AES có thêm số hạng $q^2 / 2^{128}$. Phép ghép này là suy luận của note, bài báo không viết sẵn.

Với AES-GCM, [Luykx và Paterson](https://eprint.iacr.org/2024/051), nguồn mà RFC 8446 trích, dùng cận cho tính bí mật theo định nghĩa IND-CPA (indistinguishability under chosen-plaintext attack), lấy từ Corollary 3 của Iwata và cộng sự: $(\sigma + r + 1)^2 / 2^{n+1}$. Ở đó $\sigma$ là tổng số block bản rõ, $r$ là số message (bài báo gọi là $q$), và $n = 128$. Bản nháp [draft-irtf-cfrg-aead-limits-13 mục 6.2.1](https://datatracker.ietf.org/doc/html/draft-irtf-cfrg-aead-limits-13#section-6.2.1) ghi cùng cận dưới dạng "CA <= ((s + q + 1)^2) / 2^129", với $s$ gồm cả AAD (additional authenticated data). AAD là dữ liệu được xác thực mà không mã hóa, như header của record TLS (mục 9).

Cùng công thức birthday áp cho IV chọn ngẫu nhiên. $r$ IV ngẫu nhiên 96 bit của GCM trùng nhau với xác suất không quá $r(r-1)/2^{97}$. [SP 800-38D mục 8](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=26) đòi xác suất một IV bị dùng lại cho hai bộ dữ liệu khác nhau không quá $2^{-32}$. [Mục 8.3](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=29) giới hạn một khóa ở $2^{32}$ lần mã hóa khi IV sinh bằng bộ sinh số ngẫu nhiên (RBG-based construction). Với $r = 2^{32}$, cận trên nhỏ hơn $2^{64} / 2^{97} = 2^{-33}$, dưới mức $2^{-32}$ đó. IV đếm tăng dần, như nonce TLS 1.3 dựng từ số thứ tự record (mục 9), thì không trùng cho tới khi bộ đếm quấn vòng.

### 8.3. Con số của các chuẩn

Chương trình dưới đây tính mọi giới hạn mà mục 8 trích, bằng số nguyên chính xác khi có thể:

<details>
<summary>Output</summary>

```bash
python3 -c '
from math import isqrt, log2
GiB, TB = 2**30, 10**12
blocks = (2**39 - 256) // 128
print("1. GCM len(P) <= 2^39-256 bits: %d blocks = 2^32 - %d, %d bytes = %.8f GiB"
      % (blocks, 2**32 - blocks, blocks * 16, blocks * 16 / GiB))
print("   inc_32 counter values 2 .. 2^32-1: %d, equal: %s" % (2**32 - 1 - 2 + 1, blocks == 2**32 - 2))
blocks = 2**32 - 1
print("2. RFC 3686 (2^32)-1 blocks: %d blocks, %d octets = %.8f GiB" % (blocks, blocks * 16, blocks * 16 / GiB))
n, l = 128, 2**10
r = (isqrt(2**(n + 1 - 60)) - 1) // (l + 1)
conf = (r * (l + 1) + 1)**2 / 2**(n + 1)
integ = 2 * 2**60 * (l + 1) / 2**128
print("3. r <= (sqrt(2^(n+1) eps) - 1)/(l+1), eps = 2^-60: r = %d records = 2^%.4f" % (r, log2(r)))
print("   data r * 2^14 bytes = %d bytes = %.1f GiB = %.4f TB" % (r * 2**14, r * 2**14 / GiB, r * 2**14 / TB))
print("   2^24.5 records = %d, data 2^38.5 bytes = %.4f TB" % (2**24.5, 2**38.5 / TB))
print("   (sigma+r+1)^2/2^(n+1) with sigma = r*l: 2^%.4f, <= 2^-60: %s" % (log2(conf), conf <= 2**-60))
print("   2*2^60*(2^10+1)/2^128 = 2^%.6f, 2^-57 + 2^-67 = 2^%.6f" % (log2(integ), log2(2**-57 + 2**-67)))
print("   AE margin = conf + integ = 2^%.4f" % log2(conf + integ))
s = isqrt(2**69)
print("4. sigma^2/2^129 <= 2^-60: sigma = %d blocks = 2^%.4f, %d bytes = %.1f GiB" % (s, log2(s), s * 16, s * 16 / GiB))
'
# -> 1. GCM len(P) <= 2^39-256 bits: 4294967294 blocks = 2^32 - 2, 68719476704 bytes = 63.99999997 GiB
# ->    inc_32 counter values 2 .. 2^32-1: 4294967294, equal: True
# -> 2. RFC 3686 (2^32)-1 blocks: 4294967295 blocks, 68719476720 octets = 63.99999999 GiB
# -> 3. r <= (sqrt(2^(n+1) eps) - 1)/(l+1), eps = 2^-60: r = 23703418 records = 2^24.4986
# ->    data r * 2^14 bytes = 388356800512 bytes = 361.7 GiB = 0.3884 TB
# ->    2^24.5 records = 23726566, data 2^38.5 bytes = 0.3887 TB
# ->    (sigma+r+1)^2/2^(n+1) with sigma = r*l: 2^-60.0000, <= 2^-60: True
# ->    2*2^60*(2^10+1)/2^128 = 2^-56.998592, 2^-57 + 2^-67 = 2^-56.998592
# ->    AE margin = conf + integ = 2^-56.8288
# -> 4. sigma^2/2^129 <= 2^-60: sigma = 24296003999 blocks = 2^34.5000, 388736063984 bytes = 362.0 GiB
```

</details>

1. **GCM, một message**: $(2^{39} - 256) / 128$ = 4294967294 = $2^{32} - 2$ block, tức 68719476704 byte, thiếu 32 byte nữa là 64 GiB. Số giá trị counter từ 2 tới $2^{32} - 1$ cũng là 4294967294.
2. **RFC 3686, một packet**: $2^{32} - 1$ block, tức 68719476720 octet, đúng con số RFC ghi. Nhiều hơn GCM một block vì RFC 3686 không giữ giá trị 1 cho tag.
3. **TLS 1.3**: [RFC 8446 mục 5.5](https://www.rfc-editor.org/rfc/rfc8446#section-5.5) ghi "For AES-GCM, up to 2^24.5 full-size records (about 24 million) may be encrypted on a given connection while keeping a safety margin of approximately 2^-57 for Authenticated Encryption (AE) security." Mức "approximately 2^-57" là tổng của hai phần, và chỉ phần bí mật quyết định số record:
   - **Phần bí mật**: Luykx và Paterson lấy record $2^{14}$ byte, tức $\ell = 2^{10}$ block. Khi đó $\sigma \le r\ell$, nên cận ở mục 8.2 không quá $(r(\ell + 1) + 1)^2 / 2^{129}$. Giải cận đó $\le 2^{-60}$ ra 23703418 record, khoảng $2^{24.4986}$, tức 361.7 GiB. Bảng của bài báo ghi 0.3887 TB, tức $2^{24.5}$ record nhân $2^{14}$ byte.
   - **Phần toàn vẹn (integrity)** tính theo số lần thử giải mã bản mã giả (verification attempts) $v$, không dùng để chọn số record. Với $v = 2^{60}$, nó bằng $2 \cdot 2^{60} (2^{10} + 1) / 2^{128} = 2^{-57} + 2^{-67}$. Cộng hai phần ra $2^{-56.83}$, chính là "approximately 2^-57" của RFC.
4. **Quy tắc chung**: số hạng $\sigma^2 / 2^{129}$ chạm $2^{-60}$ khi $\sigma = 2^{34.5}$ block, tức 362.0 GiB. Giới hạn của TLS 1.3 nằm ở mức này, thấp hơn $2^{64}$ block rất nhiều, vì nó giữ lợi thế của kẻ tấn công dưới $2^{-60}$.

RFC 8446 mục 5.5 đòi: "Implementations SHOULD do a key update as described in Section 4.6.3 prior to reaching these limits". Cách KeyUpdate đổi khóa ở [record.md](../../../network/application/tls/record/record.md) mục 5. [RFC 3686 mục 7](https://www.rfc-editor.org/rfc/rfc3686#section-7) đặt mức lỏng hơn nhiều: "implementations SHOULD generate a fresh key before 2^64 blocks are encrypted with the same key". Mức $2^{64}$ block ứng với $q = 2^{n/2}$, điểm mà lab đồ chơi đo được lợi thế 0.40 với $n = 16$.

## 9. CTR trong GCM và TLS 1.3

AES-GCM mã hóa dữ liệu bằng CTR, rồi tính tag bằng GHASH. Thuật toán 4 của [SP 800-38D mục 7.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=23), với IV 96 bit:

$$
\begin{aligned}
H &= E_K(0^{128}) \\
J_0 &= \mathit{IV} \,\|\, 0^{31} \,\|\, 1 \\
C &= \mathrm{GCTR}_K(\mathrm{inc}_{32}(J_0), P) \\
T &= \mathrm{MSB}_t(\mathrm{GCTR}_K(J_0, S))
\end{aligned}
$$

$H$ là khóa băm của GHASH. $S$ là kết quả GHASH trên AAD, bản mã và độ dài của chúng (bước 5 của thuật toán). $t$ là độ dài tag. $\mathrm{GCTR}_K(\mathit{ICB}, X)$ ở [SP 800-38D mục 6.5](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=21) chính là CTR với counter block đầu $\mathit{ICB}$ và hàm tăng $\mathrm{inc}_{32}$, kể cả cách cắt block cuối. Vậy bản mã là CTR bắt đầu từ $\mathit{IV} \,\|\,$ `00000002`. Block keystream của $J_0 = \mathit{IV} \,\|\,$ `00000001` không bao giờ chạm dữ liệu: nó mã hóa kết quả GHASH thành tag. OpenSSL làm đúng như vậy trong `CRYPTO_gcm128_setiv`. Với IV 96 bit, nó dựng $J_0$ ([gcm128.c dòng 829-835](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/gcm128.c#L829-L835)), mã hóa $J_0$ thành `EK0` để dùng cho tag, rồi tăng số đếm lên 2 ([dòng 893-902](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/gcm128.c#L893-L902)).

TLS 1.3 không gửi IV. IV 12 byte của GCM cho mỗi record, mà RFC 8446 gọi là nonce, bằng `server_write_iv` hay `client_write_iv` XOR số thứ tự record 64 bit đã đệm 0 bên trái ([RFC 8446 mục 5.3](https://www.rfc-editor.org/rfc/rfc8446#section-5.3), [record.md](../../../network/application/tls/record/record.md) mục 3). Cách dựng này giữ mọi counter block dưới một khóa khác nhau:

- XOR với một `iv` cố định là song ánh, nên hai số thứ tự khác nhau cho hai nonce khác nhau. Counter block của hai record vì vậy khác nhau ở 12 byte đầu.
- Một record dài tối đa $2^{14} + 256$ byte ([RFC 8446 mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2)), nên số đếm chạy từ 2 mà không tới chỗ tràn 32 bit.
- Mỗi chiều có khóa và `iv` riêng, `client_write_key` hay `server_write_key` ([RFC 8446 mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2), [mục 7.3](https://www.rfc-editor.org/rfc/rfc8446#section-7.3)). Record số 0 của client và record số 0 của server dùng hai khóa khác nhau.
- Số thứ tự chỉ đặt lại về 0 khi đổi khóa. RFC đòi đổi khóa hay đóng kết nối thay vì để nó quấn vòng: "If a TLS implementation would need to wrap a sequence number, it MUST either rekey (Section 4.6.3) or terminate the connection" ([mục 5.3](https://www.rfc-editor.org/rfc/rfc8446#section-5.3)).

TLS 1.2 thì để bên gửi tự chọn 8 byte cuối của nonce, gọi là `nonce_explicit`, và gửi kèm mỗi record. Chuẩn chỉ đòi: "Each value of the nonce_explicit MUST be distinct for each distinct invocation of the GCM encrypt function for any fixed key" ([RFC 5288 mục 3](https://www.rfc-editor.org/rfc/rfc5288#section-3)). Năm 2016, [Böck và cộng sự](https://www.usenix.org/conference/woot16/workshop-program/presentation/bock) quét Internet và tìm thấy 184 server HTTPS lặp nonce. Lặp nonce phá tính xác thực của kết nối, đủ để chèn nội dung trông hợp lệ vào phiên mã hóa. Họ cũng tìm thấy hơn 70000 server chọn nonce ngẫu nhiên, nên có nguy cơ trùng (mục 8.2).

Hình dưới đây vẽ các counter block của một record:

<p align="center">
  <img src="images/gcm_ctr.svg" alt="Nonce 12 byte bằng iv XOR số thứ tự record. J0 bằng nonce nối 00000001, qua AES thành khối che tag, XOR với GHASH để thành tag 16 byte. Các counter block nonce nối 00000002, 00000003, 00000004 qua AES thành keystream O1, O2, O3, XOR với P1, P2, P3 thành C1, C2, C3">
</p>

Chương trình dưới đây giải mã ba record của server trong [RFC 8448 mục 3](https://www.rfc-editor.org/rfc/rfc8448#section-3), trace handshake TLS 1.3 với suite `TLS_AES_128_GCM_SHA256`. Phần giải mã chỉ dùng `ctr::xor_stream` với `ctr::inc32`, không tính GHASH. Mọi giá trị đầu vào được đọc từ văn bản RFC theo nhãn, kèm số dòng. Ba record là record handshake mã hóa bằng khóa handshake, record NewSessionTicket, và một record dữ liệu ứng dụng mã hóa bằng khóa ứng dụng. Sau đó nó kiểm tag của record handshake bằng AES-128-GCM của OpenSSL EVP, rồi đổi một byte của header. Cuối cùng nó thử bắt đầu counter từ $J_0$:

<details>
<summary>Code</summary>

```cpp
// The encryption part of AES-128-GCM in TLS 1.3 is CTR with inc32: the server
// records of RFC 8448 section 3 decrypt from T_1 = nonce || 00000002, not from J0.
// The GCM tag (OpenSSL EVP) covers the record header as additional data and does
// not depend on the counter used for the data.
//   g++ -std=c++17 -O2 -Wall -Wextra tls_ctr.cpp -o tls_ctr -lcrypto && ./tls_ctr

#include "code/ctr.hpp"

#include <openssl/evp.h>

#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>

using bytes = std::vector<std::uint8_t>;
std::vector<std::string> lines;

// Index of the first line at or after `from` that contains `text`.
std::size_t find(const std::string& text, std::size_t from) {
    while (lines.at(from).find(text) == std::string::npos)
        ++from;
    return from;
}

// The bytes of a line made only of two-digit hex tokens; empty for any other line.
bytes hex_line(const std::string& s) {
    std::istringstream in(s);
    bytes out;
    for (std::string t; in >> t;) {
        if (t.size() != 2 || !std::isxdigit(t[0]) || !std::isxdigit(t[1]))
            return {};
        out.push_back(static_cast<std::uint8_t>(std::stoul(t, nullptr, 16)));
    }
    return out;
}

// The value "label (N octets):  hex ..." at or after line `from`, continued on
// the next lines (page breaks skipped). Prints its size and line.
bytes value(const std::string& label, std::size_t from) {
    const std::size_t at = find(label + " (", from);
    const std::string& l = lines[at];
    const std::size_t n = std::stoul(l.substr(l.find('(') + 1));
    bytes v = hex_line(l.substr(l.find("):") + 2));
    for (std::size_t i = at + 1; v.size() < n; ++i) {
        const bytes more = hex_line(lines.at(i));
        v.insert(v.end(), more.begin(), more.end());
    }
    std::printf("  %-19s %3zu octets, rfc8448.txt line %zu\n", label.c_str(), v.size(), at + 1);
    return v;
}

// ct XOR E_K(T_1) E_K(T_2) ... with T_1 = nonce || 000000 start, T_(j+1) = inc32(T_j).
bytes gctr(const bytes& key, const bytes& nonce, std::uint8_t start, const bytes& rec) {
    ctr::block t{};
    std::copy(nonce.begin(), nonce.end(), t.begin());
    t[15] = start;
    bytes out(rec.size() - 5 - 16);
    ctr::xor_stream(aes(key.data(), key.size()), t, &rec[5], out.data(), out.size(), ctr::inc32);
    std::printf("  T_1    %s\n", aes::to_hex(t).c_str());
    return out;
}

// Prints how many bytes of out equal payload || type, and the first 16 bytes of out.
void compare(const bytes& out, bytes payload, std::uint8_t type) {
    payload.push_back(type);
    std::size_t eq = 0;
    for (std::size_t i = 0; i < out.size() && i < payload.size(); ++i)
        eq += out[i] == payload[i];
    std::printf("  decrypted %zu bytes: %zu/%zu equal to payload || %02x, last byte %02x"
                "\n  first 16 bytes %s\n", out.size(), eq, payload.size(), type, out.back(),
                aes::to_hex(out.data(), 16).c_str());
}

// EVP aes-128-gcm decryption of rec under additional data aad: the plaintext goes
// to out, the return value is EVP_DecryptFinal_ex (1 = tag valid, 0 = FAIL).
int gcm_open(const bytes& key, const bytes& nonce, const bytes& aad, const bytes& rec,
             bytes& out) {
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    int n = 0;
    out.resize(rec.size() - 5 - 16);
    EVP_DecryptInit_ex(c, EVP_aes_128_gcm(), nullptr, key.data(), nonce.data());
    EVP_DecryptUpdate(c, nullptr, &n, aad.data(), static_cast<int>(aad.size()));
    EVP_DecryptUpdate(c, out.data(), &n, &rec[5], static_cast<int>(out.size()));
    bytes tag(rec.end() - 16, rec.end());
    EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_SET_TAG, 16, tag.data());
    const int ok = EVP_DecryptFinal_ex(c, out.data() + n, &n);
    EVP_CIPHER_CTX_free(c);
    return ok;
}

// Decrypts one record of sequence number seq and walks its handshake messages.
bytes record(const char* name, const bytes& key, const bytes& iv, std::uint64_t seq,
             const bytes& rec, const bytes& payload, std::uint8_t type) {
    const std::size_t len = rec[3] << 8 | rec[4];
    std::printf("%s, sequence number %llu\n  header %s: type %02x, version %02x%02x, length %zu\n"
                "  record %zu = 5 + %zu; ciphertext %zu = %zu - 16; tag %s\n", name,
                static_cast<unsigned long long>(seq), aes::to_hex(rec.data(), 5).c_str(), rec[0],
                rec[1], rec[2], len, rec.size(), len, len - 16, len,
                aes::to_hex(&rec[rec.size() - 16], 16).c_str());
    bytes seq_pad(12, 0), nonce(12);
    std::string changed;
    for (int i = 0; i < 12; ++i) {
        seq_pad[i] = i < 4 ? 0 : static_cast<std::uint8_t>(seq >> (8 * (11 - i)));
        nonce[i] = iv[i] ^ seq_pad[i];
        if (nonce[i] != iv[i])
            changed += " " + std::to_string(i);
    }
    std::printf("  iv     %s\n  seq    %s\n  nonce  %s (bytes changed from iv:%s)\n",
                aes::to_hex(iv.data(), 12).c_str(), aes::to_hex(seq_pad.data(), 12).c_str(),
                aes::to_hex(nonce.data(), 12).c_str(), changed.empty() ? " none" : changed.c_str());
    const bytes out = gctr(key, nonce, 2, rec);
    compare(out, payload, type);
    for (std::size_t p = 0, n; type == 0x16 && p < payload.size(); p += 4 + n) {
        n = out[p + 1] << 16 | out[p + 2] << 8 | out[p + 3];
        std::printf("  offset %3zu: msg_type %02x, length %zu\n", p, out[p], n);
    }
    return out;
}

int main() {
    std::ifstream f("rfc8448.txt");
    for (std::string l; std::getline(f, l);)
        lines.push_back(l);
    std::printf("inputs (first occurrence of each label in rfc8448.txt)\n");
    const std::size_t hs = find("{server}  derive write traffic keys for handshake data", 0);
    const bytes hs_key = value("key expanded", hs), hs_iv = value("iv expanded", hs);
    bytes msgs;
    for (const char* m : {"EncryptedExtensions", "Certificate", "CertificateVerify", "Finished"}) {
        const bytes v = value(m, find(std::string(m) + " handshake message", hs));
        msgs.insert(msgs.end(), v.begin(), v.end());
    }
    const std::size_t r0 = find("{server}  send handshake record", hs);
    const bytes hs_payload = value("payload", r0), hs_rec = value("complete record", r0);
    std::printf("  payload == the four messages above concatenated: %s\n",
                hs_payload == msgs ? "yes" : "no");
    const std::size_t ap = find("{server}  derive write traffic keys for application data", 0);
    const bytes ap_key = value("key expanded", ap), ap_iv = value("iv expanded", ap);
    const std::size_t r1 = find("{server}  send handshake record", find("NewSessionTicket", ap));
    const bytes nst_payload = value("payload", r1), nst_rec = value("complete record", r1);
    const std::size_t r2 = find("{server}  send application_data record", r1);
    const bytes ad_payload = value("payload", r2), ad_rec = value("complete record", r2);
    const bytes hs_out =
        record("server handshake record", hs_key, hs_iv, 0, hs_rec, hs_payload, 0x16);
    record("server NewSessionTicket record", ap_key, ap_iv, 0, nst_rec, nst_payload, 0x16);
    record("server application_data record", ap_key, ap_iv, 1, ad_rec, ad_payload, 0x17);
    bytes aad(hs_rec.begin(), hs_rec.begin() + 5), evp_out;
    const int ok = gcm_open(hs_key, hs_iv, aad, hs_rec, evp_out);
    std::printf("tag check: EVP aes-128-gcm, server handshake record, nonce = iv"
                " (sequence number 0)\n  aad %s, EVP_DecryptFinal_ex = %d\n  EVP plaintext"
                " %zu bytes == CTR result from T_1 = nonce || 00000002: %s\n",
                aes::to_hex(aad.data(), 5).c_str(), ok, evp_out.size(),
                evp_out == hs_out ? "yes" : "no");
    aad[0] ^= 0x01;
    const int bad = gcm_open(hs_key, hs_iv, aad, hs_rec, evp_out);
    std::printf("  aad %s (byte 0 changed), EVP_DecryptFinal_ex = %d\n",
                aes::to_hex(aad.data(), 5).c_str(), bad);
    std::printf("failure: handshake record from J0, matches expected by chance %zu/256 = %.2f\n",
                hs_payload.size() + 1, (hs_payload.size() + 1) / 256.0);
    compare(gctr(hs_key, hs_iv, 1, hs_rec), hs_payload, 0x16);
    std::printf("  tag check over the same aad, ciphertext and tag (no data counter input):"
                " EVP_DecryptFinal_ex = %d\n", ok);
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://www.rfc-editor.org/rfc/rfc8448.txt
grep -n '^[34]\.  ' rfc8448.txt
# -> 152:3.  Simple 1-RTT Handshake
# -> 857:4.  Resumed 0-RTT Handshake
g++ -std=c++17 -O2 -Wall -Wextra tls_ctr.cpp -o tls_ctr -lcrypto && ./tls_ctr
# -> inputs (first occurrence of each label in rfc8448.txt)
# ->   key expanded         16 octets, rfc8448.txt line 367
# ->   iv expanded          12 octets, rfc8448.txt line 372
# ->   EncryptedExtensions  40 octets, rfc8448.txt line 376
# ->   Certificate         445 octets, rfc8448.txt line 382
# ->   CertificateVerify   136 octets, rfc8448.txt line 415
# ->   Finished             36 octets, rfc8448.txt line 441
# ->   payload             657 octets, rfc8448.txt line 457
# ->   complete record     679 octets, rfc8448.txt line 490
# ->   payload == the four messages above concatenated: yes
# ->   key expanded         16 octets, rfc8448.txt line 592
# ->   iv expanded          12 octets, rfc8448.txt line 597
# ->   payload             205 octets, rfc8448.txt line 778
# ->   complete record     227 octets, rfc8448.txt line 798
# ->   payload              50 octets, rfc8448.txt line 827
# ->   complete record      72 octets, rfc8448.txt line 831
# -> server handshake record, sequence number 0
# ->   header 17030302a2: type 17, version 0303, length 674
# ->   record 679 = 5 + 674; ciphertext 658 = 674 - 16; tag bf0253fe5175be898e750edc53370d2b
# ->   iv     5d313eb2671276ee13000b30
# ->   seq    000000000000000000000000
# ->   nonce  5d313eb2671276ee13000b30 (bytes changed from iv: none)
# ->   T_1    5d313eb2671276ee13000b3000000002
# ->   decrypted 658 bytes: 658/658 equal to payload || 16, last byte 16
# ->   first 16 bytes 080000240022000a00140012001d0017
# ->   offset   0: msg_type 08, length 36
# ->   offset  40: msg_type 0b, length 441
# ->   offset 485: msg_type 0f, length 132
# ->   offset 621: msg_type 14, length 32
# -> server NewSessionTicket record, sequence number 0
# ->   header 17030300de: type 17, version 0303, length 222
# ->   record 227 = 5 + 222; ciphertext 206 = 222 - 16; tag 9c8153556b3b6c6779b37bf15985684f
# ->   iv     cf782b88dd83549aadf1e984
# ->   seq    000000000000000000000000
# ->   nonce  cf782b88dd83549aadf1e984 (bytes changed from iv: none)
# ->   T_1    cf782b88dd83549aadf1e98400000002
# ->   decrypted 206 bytes: 206/206 equal to payload || 16, last byte 16
# ->   first 16 bytes 040000c90000001efad6aac502000000
# ->   offset   0: msg_type 04, length 201
# -> server application_data record, sequence number 1
# ->   header 1703030043: type 17, version 0303, length 67
# ->   record 72 = 5 + 67; ciphertext 51 = 67 - 16; tag 1c0047c2abf332540dd032e167c2955d
# ->   iv     cf782b88dd83549aadf1e984
# ->   seq    000000000000000000000001
# ->   nonce  cf782b88dd83549aadf1e985 (bytes changed from iv: 11)
# ->   T_1    cf782b88dd83549aadf1e98500000002
# ->   decrypted 51 bytes: 51/51 equal to payload || 17, last byte 17
# ->   first 16 bytes 000102030405060708090a0b0c0d0e0f
# -> tag check: EVP aes-128-gcm, server handshake record, nonce = iv (sequence number 0)
# ->   aad 17030302a2, EVP_DecryptFinal_ex = 1
# ->   EVP plaintext 658 bytes == CTR result from T_1 = nonce || 00000002: yes
# ->   aad 16030302a2 (byte 0 changed), EVP_DecryptFinal_ex = 0
# -> failure: handshake record from J0, matches expected by chance 658/256 = 2.57
# ->   T_1    5d313eb2671276ee13000b3000000001
# ->   decrypted 658 bytes: 1/658 equal to payload || 16, last byte da
# ->   first 16 bytes 7ebd956d48f1664e96d111bfa255c37c
# ->   tag check over the same aad, ciphertext and tag (no data counter input): EVP_DecryptFinal_ex = 1
```

</details>

- **Đầu vào**: `grep` cho thấy mục 3 chạy từ dòng 152 tới dòng 856, nên lần xuất hiện đầu tiên của mỗi nhãn thuộc mục 3. `payload` của RFC đúng bằng bốn message handshake nối nhau, 40 + 445 + 136 + 36 = 657 byte, chưa có byte loại nội dung.
- **Header** `17 03 03 02 a2`: loại `17` (application_data) dù record chở handshake, phiên bản `0303`, độ dài 674. Record dài 679 = 5 + 674 byte. Bản mã dài 674 - 16 = 658 byte, vì 16 byte cuối là tag. Header này là AAD của GHASH, không dùng cho phần CTR ([RFC 8446 mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2)).
- **Nonce**: số thứ tự 0 cho nonce bằng iv. $T_1$ là iv nối `00000002`.
- **Giải mã**: 658 trên 658 byte trùng 657 byte `payload` cộng byte `16`. Byte cuối là loại nội dung thật của TLSInnerPlaintext: `16` là handshake. Bốn header handshake nằm đúng chỗ: `08` EncryptedExtensions dài 36, `0b` Certificate dài 441, `0f` CertificateVerify dài 132, `14` Finished dài 32.
- **Record NewSessionTicket** là record đầu tiên dưới khóa ứng dụng của server, nên số thứ tự là 0. 206 trên 206 byte trùng, và message bắt đầu bằng `04`, new_session_ticket, dài 201.
- **Record application_data** có số thứ tự 1, nên nonce chỉ khác iv ở byte 11: `e984` thành `e985`. 51 trên 51 byte trùng 50 byte dữ liệu cộng byte `17`.
- **Kiểm tag**: với header làm AAD, `EVP_DecryptFinal_ex` trả về 1, và bản rõ của EVP trùng 658 byte giải mã bằng CTR từ nonce nối `00000002`. Đổi byte đầu của header từ `17` thành `16` thì `EVP_DecryptFinal_ex` trả về 0, vì header là AAD của GHASH ([RFC 8446 mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2)).
- **Bắt đầu từ $J_0$**: chỉ 1 trên 658 byte trùng, cỡ số trùng ngẫu nhiên 658/256 = 2.57. Bắt đầu sớm một bước thì block $j$ bị XOR với keystream của block $j - 1$, nên mọi block đều sai, kể cả byte loại nội dung ở cuối. Dòng cuối không phải lần giải mã thứ hai: nó nhắc lại kết quả kiểm tag ở trên, vì phép kiểm tag chỉ nhận AAD, bản mã, tag và $J_0$, không nhận counter của dữ liệu. Bên nhận chỉ lệch counter của dữ liệu vì vậy chấp nhận record này, rồi nhận 1 trên 658 byte đúng.

Lệch counter của phần dữ liệu làm sai toàn bộ bản rõ, nhưng phần CTR không báo lỗi gì, và kiểm tag cũng không bắt được. $S$ chỉ phụ thuộc AAD và bản mã, còn tag dùng $J_0$ chứ không dùng counter của dữ liệu ([SP 800-38D mục 7.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=25), bước 4-8). Lab trên cho thấy điều đó với GCM. Lab ở mục 6 cho thấy cùng điều với encrypt-then-MAC: bên nhận bắt đầu counter muộn một block vẫn thấy tag khớp, rồi nhận 0 trên 41 byte đúng. Cách bắt lỗi này là chạy vector chuẩn nhiều block của đúng giao thức, như RFC 3686 ở mục 4.1 hay RFC 8448 ở lab trên. Lỗi làm lệch cả $J_0$ thì khác: theo công thức, tag tính ra sai, và bên nhận TLS "MUST terminate the connection with a "bad_record_mac" alert" ([RFC 8446 mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2)).

CCM, chế độ của hai suite `13 04` và `13 05` ([aes.md](../aes/aes.md) mục 13), cũng mã hóa bằng counter. Block keystream của $\mathit{Ctr}_0$ dùng để mã hóa MAC, còn $\mathit{Ctr}_1, \mathit{Ctr}_2, \ldots$ tạo keystream cho dữ liệu ([SP 800-38C mục 6.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=16)). Mỗi counter block gồm một byte cờ, nonce và chỉ số $i$ ([phụ lục A.3](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=20)). Bảng ở mục 4.1 ghi bố cục đó với nonce 12 byte của TLS 1.3. GHASH, cách tính tag và cách kiểm tag của GCM nằm ở [aes-gcm.md](../aes-gcm/aes-gcm.md) mục 5, 6 và 7.

## 10. Sai lầm thường gặp

1. **Dùng IV cố định cho mọi message.** Với OpenSSL, IV là $T_1$, nên mọi message dùng chung keystream. XOR hai bản mã ra XOR hai bản rõ, và một request đoán được làm lộ request chứa mật khẩu (mục 5.1). Mỗi message cần một nonce chưa từng dùng với khóa đó, đếm tăng dần hay chọn ngẫu nhiên đủ dài cho số message dự kiến (mục 8.2).
2. **Lấy IV của message sau bằng IV message trước cộng một số nhỏ.** Với hàm tăng cả 128 bit của OpenSSL, hai dãy counter block chồng lấn (mục 5.2). Tách nonce khỏi phần đếm như phụ lục B.2 hay RFC 3686, hoặc cộng đủ số block đã dùng.
3. **Dùng CTR mà không có MAC.** Kẻ tấn công đổi `amount=100` thành `amount=999` mà không cần khóa (mục 6). Dùng AEAD như AES-GCM, hoặc encrypt-then-MAC.
4. **Dùng bản rõ trước khi kiểm xong tag.** Sau khi `EVP_DecryptFinal_ex` trả về 0, buffer vẫn chứa bản rõ đã bị sửa (mục 6). Kiểm giá trị trả về, rồi mới dùng dữ liệu.
5. **Tăng counter khác bên kia.** `inc32` và `inc128` chỉ khác nhau khi 32 bit cuối tràn, nên vector F.5 và vector của RFC 3686 không bắt được lỗi này (mục 3, mục 4.1). Thử thêm một counter block có 4 byte cuối là `ffffffff` (mục 4.2).
6. **Bắt đầu counter lệch một bước.** RFC 3686 đếm từ 1, GCM mã hóa dữ liệu từ 2. Lệch một bước làm sai toàn bộ dữ liệu, mà MAC hay tag tính trên bản mã vẫn đúng (mục 4.1, mục 6, mục 9). Chạy vector chuẩn nhiều block của đúng giao thức đó.
7. **Mã hóa quá nhiều dữ liệu với một khóa.** TLS 1.3 với AES-GCM cho phép khoảng $2^{24.5}$ record đầy cho một khóa (mục 8.3). Đổi khóa trước đó, như KeyUpdate của TLS 1.3.
8. **Bắt đầu giải mã ở giữa block mà không bỏ byte keystream.** Byte $k$ của message dùng byte $k \bmod 16$ của $E_K(T_1 + \lfloor k/16 \rfloor)$. Bỏ quên phần lệch đó thì mọi byte đều sai (mục 4.3).

## 11. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Thành phần | Giá trị |
|:---|:---|
| Công thức | $O_j = E_K(T_j)$, $C_j = P_j \oplus O_j$; block cuối dùng $\mathrm{MSB}_u(O_n)$ |
| Giải mã | Cùng phép tính; chỉ dùng $E_K$, không dùng $D_K$ |
| Padding | Không có; bản mã dài bằng bản rõ |
| Yêu cầu | Mọi counter block dưới một khóa khác nhau, qua mọi message |
| Bắt đầu ở byte $k$ | Counter block $T_1 + \lfloor k/16 \rfloor$, bỏ $k \bmod 16$ byte đầu của block keystream |
| Hàm tăng | OpenSSL `aes-*-ctr`: cả 128 bit; RFC 3686 và GCM: 32 bit cuối |
| RFC 3686 | Nonce 4 byte, IV 8 byte, số đếm 4 byte từ 1; tối đa $2^{32} - 1$ block mỗi packet |
| GCM, IV 96 bit | $J_0$ = IV `00000001` dùng cho tag; dữ liệu từ IV `00000002`; tối đa $2^{32} - 2$ block |
| TLS 1.3 | Nonce = iv XOR số thứ tự record; khoảng $2^{24.5}$ record đầy cho một khóa AES-GCM |
| Dùng lại counter block | $C_1 \oplus C_2 = P_1 \oplus P_2$ |
| Sửa bản mã | $C \oplus \Delta$ giải mã ra $P \oplus \Delta$; cần MAC hay AEAD |
| Tốc độ, P-core | AES-128 của OpenSSL với AES-NI: CTR 6.29, CBC mã hóa 33.8, CBC giải mã 5.44 chu kỳ mỗi block |
| Birthday | Keystream không lặp block; lợi thế phân biệt cỡ $\sigma^2 / 2^{129}$ sau $\sigma$ block; TLS 1.3 dừng quanh $2^{34.5}$ block |

</div>

- CTR là AES mã hóa các counter block, rồi XOR với dữ liệu. Mọi tính chất của nó, tốt lẫn xấu, đều suy ra từ đó: không padding, song song, truy cập ngẫu nhiên, lộ dữ liệu khi lặp counter block, và sửa được bản mã.
- Bố cục counter block và hàm tăng là một phần của giao thức. Hai bên phải khớp tới từng bit, và vector chuẩn ngắn không kiểm được phép tăng qua chỗ tràn.
- Trong thực tế, dùng CTR qua một chế độ AEAD như AES-GCM, với nonce không bao giờ lặp, và đổi khóa trước giới hạn dữ liệu.

## 12. Nguồn tham khảo

- M. Dworkin, NIST SP 800-38A, *Recommendation for Block Cipher Modes of Operation: Methods and Techniques*, 2001, mục 3, 6.1, 6.2, 6.5, phụ lục B, D, F.5. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf)
- M. Dworkin, NIST SP 800-38D, *Recommendation for Block Cipher Modes of Operation: Galois/Counter Mode (GCM) and GMAC*, 2007, mục 5.1, 5.2.1.1, 6.2, 6.5, 7.1, 7.2, 8, 8.3, phụ lục A. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf)
- M. Dworkin, NIST SP 800-38C, *Recommendation for Block Cipher Modes of Operation: The CCM Mode for Authentication and Confidentiality*, 2004, sửa 2007, mục 5.1, 6.1, phụ lục A.3. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf)
- R. Housley, RFC 3686, *Using Advanced Encryption Standard (AES) Counter Mode With IPsec Encapsulating Security Payload (ESP)*, 2004, mục 2.1, 3.1, 4, 6, 7. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3686)
- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018, mục 5.2, 5.3, 5.5, 7.3, 9.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- M. Thomson, RFC 8448, *Example Handshake Traces for TLS 1.3*, 2019, mục 3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8448)
- D. McGrew, RFC 5116, *An Interface and Algorithms for Authenticated Encryption*, 2008, mục 5.1, 5.3, và erratum 5219. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5116)
- J. Salowey, A. Choudhury, D. McGrew, RFC 5288, *AES Galois Counter Mode (GCM) Cipher Suites for TLS*, 2008, mục 3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5288)
- H. Böck, A. Zauner, S. Devlin, J. Somorovsky, P. Jovanovic, *Nonce-Disrespecting Adversaries: Practical Forgery Attacks on GCM in TLS*, USENIX WOOT 2016, phần tóm tắt. [usenix.org](https://www.usenix.org/conference/woot16/workshop-program/presentation/bock)
- A. Luykx, K. Paterson, *Limits on Authenticated Encryption Use in TLS*, viết năm 2016, đăng IACR ePrint 2024/051, mục 1.2 (bảng giới hạn của AES-GCM) và mục 3 (cách tính). [eprint.iacr.org](https://eprint.iacr.org/2024/051)
- F. Günther, M. Thomson, C. A. Wood, *Usage Limits on AEAD Algorithms*, draft-irtf-cfrg-aead-limits-13, 2026, mục 6.2.1. [datatracker.ietf.org](https://datatracker.ietf.org/doc/html/draft-irtf-cfrg-aead-limits-13)
- M. Bellare, A. Desai, E. Jokipii, P. Rogaway, *A Concrete Security Treatment of Symmetric Encryption*, FOCS 1997, bản đầy đủ, Proposition 8 và Theorem 13. [cseweb.ucsd.edu](https://cseweb.ucsd.edu/~mihir/papers/sym-enc.pdf)
- A. Joux, *Authentication Failures in NIST version of GCM*, góp ý gửi NIST, 2006, mục 3. [csrc.nist.gov](https://csrc.nist.gov/csrc/media/projects/block-cipher-techniques/documents/bcm/comments/800-38-series-drafts/gcm/joux_comments.pdf)
- OpenSSL Project, *OpenSSL 3.0.2*, 2022, tag `openssl-3.0.2`: [crypto/modes/ctr128.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ctr128.c) (`ctr128_inc`, `CRYPTO_ctr128_encrypt_ctr32`, trạng thái `ivec`, `ecount_buf`, `num`), [providers/implementations/ciphers/ciphercommon_hw.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_hw.c), [cipher_aes_hw.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_hw.c) và [cipher_aes_hw_aesni.inc](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_hw_aesni.inc) (chọn bản cài), [crypto/aes/asm/aesni-x86_64.pl](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aesni-x86_64.pl), [vpaes-x86_64.pl](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/vpaes-x86_64.pl), [bsaes-x86_64.pl](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/bsaes-x86_64.pl), [include/crypto/aes_platform.h](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/crypto/aes_platform.h), [crypto/modes/gcm128.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/gcm128.c), [openssl-enc(1)](https://www.openssl.org/docs/man3.0/man1/openssl-enc.html), [EVP_EncryptInit(3)](https://www.openssl.org/docs/man3.0/man3/EVP_EncryptInit.html), [EVP_CIPHER_CTX_get_original_iv(3)](https://www.openssl.org/docs/man3.0/man3/EVP_CIPHER_CTX_get_original_iv.html).
