# SHA-1 (Secure Hash Algorithm 1)

> Note đầu tiên của nhóm SHA. Chỉ cần biết số hex, phép XOR và phép dịch bit. Mục 2 và mục 3 là nền chung cho [sha256.md](../sha256/sha256.md), [sha384.md](../sha384/sha384.md) và [hmac.md](../../hmac/hmac.md): tính chất an toàn của hàm băm và cấu trúc Merkle-Damgård. Mục 2 và mục 9 nói tới chữ ký số và CA, xem [public-key.md](../../../rsa/public-key/public-key.md) mục 10 và [certificate.md](../../../../network/application/tls/certificate/certificate.md) mục 3. Mục 10 cần biết handshake TLS ở [handshake.md](../../../../network/application/tls/handshake/handshake.md).
>
> Điều đáng ngạc nhiên nhất: hai file PDF cùng dài 422435 byte, khác nhau ở 62 byte, có cùng SHA-1, và một chương trình nhỏ cho thấy vì sao. Khi băm hai file, giá trị trung gian 160 bit sau mỗi block (chaining value, mục 3) của hai file lệch nhau đúng 14 bit sau block thứ tư. Chúng trùng lại sau block thứ năm, rồi trùng tới hết file (mục 8). Cũng đáng ngạc nhiên: SHA-1 chỉ khác SHA-0 đúng một phép xoay 1 bit (mục 5).
>
> Số đo lấy trên Ubuntu 22.04, OpenSSL 3.0.2 (gói Ubuntu 3.0.2-0ubuntu1.30), g++ 11.4, git 2.34.1 và pdftotext 22.02 (poppler-utils). Các chương trình dùng thư viện tự cài [code/sha1.hpp](code/sha1.hpp). Mục 6 và mục 7 đối chiếu thư viện này với số liệu mẫu của NIST, với `sha1sum` và với các vector của RFC 3174.

## 1. Ý chính cần nắm

> SHA-1 đệm (padding) message cho đủ bội 64 byte, cắt thành các block 64 byte, rồi nén lần lượt từng block vào một chaining value 160 bit. Chaining value bắt đầu từ năm hằng số cố định, và digest chính là chaining value sau block cuối. Mỗi lần nén chạy 80 vòng trên năm biến 32 bit, chỉ dùng phép cộng modulo $2^{32}$, phép logic từng bit và phép xoay. Từ 2017 đã có hai file khác nhau cùng SHA-1. Từ 2020 kẻ tấn công còn chọn được phần đầu của cả hai file.

- **Là gì**: hàm băm mật mã (cryptographic hash function) của NIST, công bố trong FIPS 180-1 năm 1995, nay nằm trong FIPS 180-4. Đầu vào dài dưới $2^{64}$ bit, đầu ra 160 bit, tức 20 byte hay 40 chữ số hex.
- **Để làm gì**: thay dữ liệu dài bằng một dấu vân tay ngắn để ký số, cấp chứng chỉ, tính HMAC hay đặt tên object trong Git. Ngày nay SHA-1 chỉ còn dùng được ở chỗ không cần kháng va chạm, như HMAC-SHA1, hay Subject Key Identifier dùng để ghép chứng chỉ khi dựng chuỗi (mục 10).
- **Vì sao vẫn cần học**: SHA-256 dùng đúng khung của SHA-1: cùng cách đệm, cùng cách nén tuần tự từng block, digest cũng là chaining value cuối. SHA-384 cũng nén tuần tự, nhưng block dài 128 byte, trường độ dài 128 bit, và digest chỉ giữ 384 bit đầu của chaining value cuối ([sha384.md](../sha384/sha384.md) mục 7). Cách SHA-1 bị phá giải thích vì sao TLS 1.3 không ký bằng SHA-1, và vì sao OpenSSL từ chối chứng chỉ ký bằng SHA-1 (mục 10).

Đổi một bit ở đầu vào làm khoảng một nửa số bit đầu ra đổi theo, gọi là hiệu ứng thác lũ (avalanche effect). Nhờ vậy digest của hai đầu vào gần giống nhau trông như hai giá trị ngẫu nhiên độc lập, và mục 2 dựa vào điều này khi coi SHA-1 như một hàm ngẫu nhiên. Chương trình dưới đây lật lần lượt từng bit trong 24 bit của `abc` và đếm số bit digest đổi theo. Đây là lab đầu tiên của note: mọi chương trình trong note được lưu vào thư mục của note, cạnh thư mục `code/`, vì chúng include `code/sha1.hpp` theo đường dẫn tương đối.

<details>
<summary>Code</summary>

```cpp
// Avalanche: flips each of the 24 bits of "abc" in turn and counts how many
// of the 160 digest bits change. Prints the count for "abb" (bit 0 of the
// last byte) and the median, min and max over all 24 flips.
//   g++ -std=c++17 -O2 -Wall -Wextra avalanche.cpp -o avalanche && ./avalanche
#include "code/sha1.hpp"
#include <algorithm>
#include <bitset>
#include <cstdio>
#include <vector>

int main() {
    const std::uint8_t abc[3] = {'a', 'b', 'c'};
    const sha1::digest base = sha1::hash(abc, 3);
    std::vector<int> changed;
    for (int bit = 0; bit < 24; ++bit) {
        std::uint8_t m[3] = {'a', 'b', 'c'};
        m[bit / 8] ^= static_cast<std::uint8_t>(1 << (bit % 8));
        const sha1::digest d = sha1::hash(m, 3);
        int n = 0;
        for (int i = 0; i < 20; ++i)
            n += static_cast<int>(std::bitset<8>(d[i] ^ base[i]).count());
        changed.push_back(n);
        if (m[2] == 'b')
            std::printf("\"abb\": %d of 160 digest bits change\n", n);
    }
    std::sort(changed.begin(), changed.end());
    std::printf("24 one-bit flips of \"abc\": median %.1f, min %d, max %d of 160 bits\n",
                (changed[11] + changed[12]) / 2.0, changed.front(), changed.back());
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra avalanche.cpp -o avalanche && ./avalanche
# -> "abb": 84 of 160 digest bits change
# -> 24 one-bit flips of "abc": median 82.5, min 69, max 95 of 160 bits
```

</details>

Trung vị là 82.5 trên 160 bit, ít nhất 69, nhiều nhất 95. Với một hàm ngẫu nhiên, số bit đổi theo phân phối nhị thức $B(160, 1/2)$: trung bình 80, độ lệch chuẩn $\sqrt{40} \approx 6.3$. 69 và 95 cách 80 khoảng 1.7 và 2.4 độ lệch chuẩn, bình thường với 24 lần thử. `abc` và `abb` chỉ khác bit 0 của byte cuối (`63` thành `62`), nhưng hai digest khác nhau 84 bit.

## 2. Tính chất an toàn của hàm băm

Một hàm băm mật mã phải khiến ba việc trở nên khó với kẻ tấn công. Khi hàm băm tốt, cách duy nhất còn lại là thử ngẫu nhiên. Bảng dưới gọi tên ba việc, nêu hậu quả khi từng việc trở nên dễ, và chi phí thử ngẫu nhiên. Trong bảng, $H$ là hàm băm và $n$ là số bit của digest.

<div align="center">

| Tính chất | Kẻ tấn công có | Phải tìm | Hậu quả khi bị phá | Chi phí thử ngẫu nhiên |
|:---|:---|:---|:---|:---|
| Kháng tiền ảnh (preimage resistance) | digest $h$ | $m$ với $H(m) = h$ | Tạo được dữ liệu khớp một digest đã công bố | $2^{n}$ |
| Kháng tiền ảnh thứ hai (second-preimage resistance) | message $m_1$ | $m_2 \ne m_1$ với $H(m_2) = H(m_1)$ | Thay một file đã ký bằng file khác cùng digest | $2^{n}$ |
| Kháng va chạm (collision resistance) | không có gì | cặp $m_1 \ne m_2$ bất kỳ với $H(m_1) = H(m_2)$ | Đưa CA (certificate authority) ký một file vô hại, rồi dùng chữ ký đó cho file kia | $2^{n/2}$ |

</div>

Hai hậu quả cuối dựa trên một điều: chữ ký số ký lên digest, không ký lên cả file ([public-key.md](../../../rsa/public-key/public-key.md) mục 10). Hai file cùng digest vì vậy dùng chung một chữ ký.

### 2.1. Birthday bound

Va chạm rẻ hơn hẳn vì kẻ tấn công không cần trúng một giá trị cho trước. Sau $q$ lần thử đã có $q(q-1)/2$ cặp, và cặp nào cũng có thể trùng. Đó là nghịch lý ngày sinh (birthday paradox). Với một hàm ngẫu nhiên $n$ bit, mỗi cặp trùng với xác suất $2^{-n}$, nên số cặp trùng kỳ vọng là khoảng $q^{2}/2^{n+1}$. Coi các cặp gần như độc lập, xác suất không cặp nào trùng là $(1 - 2^{-n})^{q^{2}/2} \approx e^{-q^{2}/2^{n+1}}$, vì $1 - x \approx e^{-x}$ khi $x$ nhỏ. Số lần thử trung vị $q_{\text{median}}$ là số lần thử làm xác suất có va chạm đạt 1/2:

$$
P_{\text{collision}}(q) \approx 1 - e^{-q^{2}/2^{n+1}}, \qquad q_{\text{median}} = \sqrt{2 \ln 2 \cdot 2^{n}} \approx 1.18 \cdot 2^{n/2}
$$

Chi phí cỡ $2^{n/2}$ này gọi là birthday bound. Tiền ảnh thứ hai không có các cặp như vậy: mỗi lần thử trúng với xác suất $2^{-n}$, độc lập với các lần khác. Chi phí $2^{n}$ này chỉ đúng với message ngắn; với message rất dài, tiền ảnh thứ hai rẻ hơn nhiều (mục 3.2).

$$
P_{\text{second}}(q) = 1 - \left(1 - 2^{-n}\right)^{q}, \qquad q_{\text{median}} \approx \ln 2 \cdot 2^{n} \approx 0.69 \cdot 2^{n}
$$

Chương trình dưới đây kiểm hai công thức trên SHA-1 cắt còn $n$ bit đầu, để chương trình chạy nhanh. Mỗi giá trị $n$ được tìm 105 lần, chia thành 5 nhóm 21 lần với các nhóm message khác nhau. Chương trình in trung vị, min và max của cả 105 lần, cùng trung vị thấp nhất và cao nhất trong 5 nhóm.

<details>
<summary>Code</summary>

```cpp
// Collision and second-preimage search on SHA-1 cut to its first n bits.
// Each try hashes a 16-byte message: an 8-byte run number and an 8-byte
// counter. For every n the program runs 105 independent searches in 5 groups
// of 21, and prints the median, min and max number of tries over all 105
// runs, the lowest and highest median of the 5 groups, and the median
// predicted for a random n-bit function.
//   g++ -std=c++17 -O2 -Wall -Wextra birthday.cpp -o birthday && ./birthday
#include "code/sha1.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_map>
#include <vector>

static std::uint64_t top_bits(std::uint64_t run, std::uint64_t i, int n) {
    std::uint8_t msg[16];
    for (int j = 0; j < 8; ++j) {
        msg[j] = static_cast<std::uint8_t>(run >> (8 * j));
        msg[8 + j] = static_cast<std::uint8_t>(i >> (8 * j));
    }
    const sha1::digest d = sha1::hash(msg, sizeof msg);
    std::uint64_t v = 0;
    for (int j = 0; j < 8; ++j)
        v = (v << 8) | d[j];
    return v >> (64 - n);
}

// Tries until two different messages share the first n bits.
static std::uint64_t collision_tries(std::uint64_t run, int n) {
    std::unordered_map<std::uint64_t, std::uint64_t> seen;
    for (std::uint64_t i = 0;; ++i)
        if (!seen.emplace(top_bits(run, i, n), i).second)
            return i + 1;
}

// Tries until another message matches the first n bits of message 0.
static std::uint64_t second_preimage_tries(std::uint64_t run, int n) {
    const std::uint64_t target = top_bits(run, 0, n);
    for (std::uint64_t i = 1;; ++i)
        if (top_bits(run, i, n) == target)
            return i;
}

static std::uint64_t median(std::vector<std::uint64_t> v) {
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

template <class F>
static void report(const char* kind, int n, double predicted, F search) {
    std::vector<std::uint64_t> all, group_medians;
    for (std::uint64_t g = 0; g < 5; ++g) {
        std::vector<std::uint64_t> group;
        for (std::uint64_t run = 21 * g + 1; run <= 21 * g + 21; ++run)
            group.push_back(search(run, n));
        group_medians.push_back(median(group));
        all.insert(all.end(), group.begin(), group.end());
    }
    std::printf("%-15s n=%2d  median %6llu  min %6llu  max %7llu  group medians %6llu-%-6llu  predicted %6.0f\n",
                kind, n, (unsigned long long)median(all),
                (unsigned long long)*std::min_element(all.begin(), all.end()),
                (unsigned long long)*std::max_element(all.begin(), all.end()),
                (unsigned long long)*std::min_element(group_medians.begin(), group_medians.end()),
                (unsigned long long)*std::max_element(group_medians.begin(), group_medians.end()),
                predicted);
}

int main() {
    for (int n : {12, 16, 24, 32})
        report("collision", n, std::sqrt(2 * std::log(2.0) * std::ldexp(1.0, n)), collision_tries);
    for (int n : {12, 16})
        report("second preimage", n, std::log(2.0) * std::ldexp(1.0, n), second_preimage_tries);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra birthday.cpp -o birthday && ./birthday
# -> collision       n=12  median     77  min     10  max     203  group medians     72-88      predicted     75
# -> collision       n=16  median    280  min     46  max     759  group medians    247-337     predicted    301
# -> collision       n=24  median   5269  min   1061  max   14363  group medians   4810-5979    predicted   4823
# -> collision       n=32  median  71960  min   5220  max  192263  group medians  64124-84359   predicted  77163
# -> second preimage n=12  median   2047  min     34  max   18626  group medians   1858-3114    predicted   2839
# -> second preimage n=16  median  51763  min   1442  max  252980  group medians  39923-71694   predicted  45426
```

</details>

<div align="center">

| Phép thử | $n$ (bit) | Trung vị đo | Dự đoán | Đo / dự đoán |
|:---|---:|---:|---:|---:|
| Va chạm | 12 | 77 | 75 | 77 / 75 = 1.03 |
| Va chạm | 16 | 280 | 301 | 280 / 301 = 0.93 |
| Va chạm | 24 | 5269 | 4823 | 5269 / 4823 = 1.09 |
| Va chạm | 32 | 71960 | 77163 | 71960 / 77163 = 0.93 |
| Tiền ảnh thứ hai | 12 | 2047 | 2839 | 2047 / 2839 = 0.72 |
| Tiền ảnh thứ hai | 16 | 51763 | 45426 | 51763 / 45426 = 1.14 |

</div>

- **Với 105 lần chạy, trung vị đo bằng 0.72 tới 1.14 lần dự đoán**. Trung vị của từng nhóm 21 lần dao động rộng hơn: từ 0.65 lần (tiền ảnh thứ hai 12 bit, 1858 / 2839) tới 1.58 lần (tiền ảnh thứ hai 16 bit, 71694 / 45426). Một nhóm 21 lần chỉ xác định được bậc của chi phí.
- **Theo công thức, thêm 8 bit nhân chi phí va chạm lên $2^{4} = 16$ lần, nhưng nhân chi phí tiền ảnh thứ hai lên $2^{8} = 256$ lần**. Số đo khớp ý đó: va chạm trên 32 bit cần 71960 lần thử, cùng bậc với tiền ảnh thứ hai trên 16 bit (51763 lần thử).
- **Max gấp min từ 13.5 lần (va chạm 24 bit, 14363 / 1061) tới 548 lần (tiền ảnh thứ hai 12 bit, 18626 / 34)**. Số lần thử là biến ngẫu nhiên, nên một lần chạy đơn lẻ không đủ để so với dự đoán.

### 2.2. Chi phí với SHA-1

Áp vào SHA-1 đủ 160 bit, thử ngẫu nhiên cần khoảng $2^{80}$ lần cho va chạm và $2^{160}$ lần cho tiền ảnh. SHA-1 bị coi là đã phá vì có cách tìm va chạm rẻ hơn hẳn birthday bound $2^{80}$. Wang, Yin và Yu (2005) đưa chi phí xuống dưới $2^{69}$. SHAttered (2017, mục 8) làm thật một va chạm với $2^{63.1}$ lần gọi hàm nén (compression function), tức hàm xử lý một block (mục 3). Tấn công tiền ảnh thì còn xa: Espitau, Fouque và Karpman (2015) chỉ tìm được tiền ảnh cho SHA-1 rút gọn còn 62 trong 80 vòng.

## 3. Cấu trúc Merkle-Damgård

SHA-1 không băm cả message trong một lần. Nó đệm message cho đủ bội của 64 byte (mục 4), cắt thành $N$ block $M^{(1)}, \ldots, M^{(N)}$, rồi đưa từng block qua hàm nén (compression function) $C$, tên `compress` trong thư viện. Mỗi lần gọi, $C$ nhận chaining value $H^{(i-1)}$ 160 bit và một block 512 bit, rồi trả chaining value $H^{(i)}$. Chaining value đầu tiên là giá trị khởi tạo (initial hash value, IV). Cách ghép này mang tên Merkle-Damgård, theo hai bài báo của Ralph Merkle và Ivan Damgård năm 1989. Ký hiệu theo FIPS 180-4 mục 6.1, với block đếm từ 1:

$$
H^{(0)} = IV, \qquad H^{(i)} = C\left(H^{(i-1)},\, M^{(i)}\right) \quad (1 \le i \le N), \qquad \text{digest} = H^{(N)}
$$

Hình dưới vẽ chuỗi đó cho message A của lab trong mục này: 150 byte, đệm thành 3 block. Giá trị trong mỗi ô là chaining value thật mà lab in ra.

<p align="center">
  <img src="images/md_chain.svg" alt="Chuỗi Merkle-Damgård của SHA-1: IV và ba block của message 150 byte qua ba lần gọi hàm nén C, digest là chaining value sau block cuối">
</p>

<div align="center">

| Tham số | Giá trị | Nguồn |
|:---|:---|:---|
| Digest | 160 bit = 20 byte | FIPS 180-4 mục 1, Figure 1 |
| Block | 512 bit = 64 byte | FIPS 180-4 mục 1, Figure 1 |
| Word | 32 bit, đọc big-endian: byte đầu là byte cao nhất | FIPS 180-4 mục 3.1, 5.2.1 |
| Chaining value | 5 word = 160 bit | FIPS 180-4 mục 6.1 |
| Số vòng mỗi block | 80 | FIPS 180-4 mục 6.1.2 |
| Độ dài message | dưới $2^{64}$ bit | FIPS 180-4 mục 1, Figure 1 |
| $IV = H^{(0)}$ | `67452301 efcdab89 98badcfe 10325476 c3d2e1f0` | FIPS 180-4 mục 5.3.1 |

</div>

Chương trình dưới đây băm hai message 150 byte giống nhau ở block đầu và khác nhau ở block thứ hai. Callback `on_block` của thư viện in chaining value sau mỗi block.

<details>
<summary>Code</summary>

```cpp
// Merkle-Damgard chaining: prints the chaining value H(i) after every block
// i (counted from 1, as in FIPS 180-4) of two 150-byte messages that share
// their first 64-byte block.
//   g++ -std=c++17 -O2 -Wall -Wextra chain.cpp -o chain && ./chain
#include "code/sha1.hpp"
#include <cstdio>
#include <string>

static void show(const char* name, const std::string& m) {
    std::printf("%s: %zu bytes, padded to %zu bytes = %zu blocks\n", name, m.size(),
                m.size() + sha1::padding(m.size()).size(),
                (m.size() + sha1::padding(m.size()).size()) / sha1::block_size);
    sha1 ctx;
    ctx.on_block = [](std::uint64_t i, const sha1::state& h) {
        std::printf("  H(%llu)   = %08x %08x %08x %08x %08x\n", (unsigned long long)i + 1,
                    h[0], h[1], h[2], h[3], h[4]);
    };
    ctx.update(reinterpret_cast<const std::uint8_t*>(m.data()), m.size());
    const sha1::digest d = ctx.finish();
    std::printf("  digest =");
    for (std::size_t i = 0; i < d.size(); ++i)
        std::printf("%s%02x", i % 4 == 0 ? " " : "", d[i]);
    std::printf("\n");
}

int main() {
    show("A = 64 x 'a' + 64 x 'b' + 22 x 'c'", std::string(64, 'a') + std::string(64, 'b') + std::string(22, 'c'));
    show("B = 64 x 'a' + 64 x 'x' + 22 x 'c'", std::string(64, 'a') + std::string(64, 'x') + std::string(22, 'c'));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra chain.cpp -o chain && ./chain
# -> A = 64 x 'a' + 64 x 'b' + 22 x 'c': 150 bytes, padded to 192 bytes = 3 blocks
# ->   H(1)   = da4968eb 2e377c1f 884e8f52 83524beb e74ebdbd
# ->   H(2)   = 1963ab08 814ce4be 24206ccf ab52bc63 9cc2d515
# ->   H(3)   = 30616565 3055faf7 01bf0c5c e63adf5b 0edce140
# ->   digest = 30616565 3055faf7 01bf0c5c e63adf5b 0edce140
# -> B = 64 x 'a' + 64 x 'x' + 22 x 'c': 150 bytes, padded to 192 bytes = 3 blocks
# ->   H(1)   = da4968eb 2e377c1f 884e8f52 83524beb e74ebdbd
# ->   H(2)   = 77e5fb40 c16e0bad d2f944b1 64f4220a 966fc916
# ->   H(3)   = 820ee333 1924b4f4 2a8847ac f1b9e868 765b4f2e
# ->   digest = 820ee333 1924b4f4 2a8847ac f1b9e868 765b4f2e
bash -c "{ printf 'a%.0s' {1..64}; printf 'b%.0s' {1..64}; printf 'c%.0s' {1..22}; } | sha1sum"
# -> 306165653055faf701bf0c5ce63adf5b0edce140  -
```

</details>

- **$H^{(1)}$ chỉ phụ thuộc block đầu**. Hai message có cùng block đầu nên có cùng `da4968eb...`.
- **Khác biệt ở block 2 lan sang mọi chaining value sau đó**. Từ $H^{(2)}$ trở đi, A và B không còn word nào giống nhau.
- **Digest đúng bằng $H^{(3)}$**, và `sha1sum` cho cùng giá trị `306165653055...` với message A.

### 3.1. Vai trò của trường độ dài

Merkle và Damgård chứng minh: nếu hàm nén $C$ kháng va chạm thì cả hàm băm cũng kháng va chạm, miễn là padding ghi độ dài message (Handbook of Applied Cryptography, Fact 9.24 và Algorithm 9.25, 9.26). Lập luận ngắn. Giả sử $H(M) = H(M')$ với $M \ne M'$.

- **Hai message khác độ dài**. Block cuối của chúng khác nhau ở trường độ dài (mục 4). Lần gọi $C$ cuối nhận hai đầu vào khác nhau và trả cùng digest, nên đó đã là một va chạm của $C$.
- **Hai message cùng độ dài**. Chúng có cùng số block. Xét từ block cuối ngược về đầu. Ở block $i$, hai đầu ra trùng nhau. Nếu hai đầu vào $(H^{(i-1)}, M^{(i)})$ khác nhau thì đó là một va chạm của $C$. Nếu trùng thì hai $H^{(i-1)}$ cũng trùng, và ta xét block $i-1$. Vì $M \ne M'$ nên có một block khác nhau, và quá trình dừng ở một va chạm của $C$.

Vì vậy mọi va chạm của SHA-1 chứa một va chạm của hàm nén. Các tấn công ở mục 8 và mục 9 đều nhắm vào $C$ với chaining value cho trước. Nhưng $C$ tốt không bảo vệ SHA-1 về mọi mặt: length extension (dưới đây) và tiền ảnh thứ hai cho message dài (mục 3.2) đến từ cách ghép các block, dù $C$ không có điểm yếu nào.

Cấu trúc này kéo theo ba hệ quả dùng lại trong cả note:

- **Băm một message là việc tuần tự**. $H^{(i)}$ cần $H^{(i-1)}$, nên không chia được một message cho nhiều core. Chỉ băm song song được nhiều message độc lập.
- **Digest là chaining value cuối**. Ai có digest là có $H^{(N)}$, đủ để băm tiếp thêm block. Hàm `resume()` của thư viện làm đúng việc này ([code/sha1.hpp](code/sha1.hpp#L93-L100)). Gọi ‖ là phép nối byte. Biết `SHA1(secret ‖ m)` và độ dài của `secret ‖ m`, kẻ tấn công tính được `SHA1(secret ‖ m ‖ p ‖ x)` với mọi `x`, không cần nội dung `secret`. Ở đây `p` là padding mà SHA-1 đã thêm sau `secret ‖ m` (mục 4), tính lại được từ độ dài. MAC (message authentication code) là giá trị chỉ người biết `secret` tính được, gửi kèm message để bên nhận biết message không bị sửa. Vì vậy MAC dựng kiểu `SHA1(secret ‖ m)` giả được. Đó là length extension, có lab đầy đủ ở [sha256.md](../sha256/sha256.md) mục 8 vì SHA-256 cùng cấu trúc.
- **Va chạm bên trong lan ra ngoài**. Hai message có cùng chaining value sau block nào đó thì nối thêm cùng một phần đuôi vẫn cùng digest. SHAttered dựa đúng vào điều này (mục 8).

### 3.2. Tiền ảnh thứ hai với message dài

Chi phí $2^{n}$ cho tiền ảnh thứ hai ở mục 2 chỉ đúng với message ngắn. Ở mục này, message gốc dài $2^{k}$ block. Kẻ tấn công không cần trúng digest: chỉ cần một block $B$ đưa một chaining value do họ dựng tới một trong $2^{k}$ chaining value trung gian $H^{(i)}$ của message gốc. Mỗi lần thử trúng với xác suất $2^{k-n}$, nên tốn khoảng $2^{n-k}$ lần. Nối $B$ với phần message gốc sau block $i$ thì chaining value cuối, và digest, giữ nguyên.

Trở ngại là trường độ dài ở block cuối (mục 4): message mới phải dài đúng bằng message gốc. Kelsey và Schneier (2005), mở rộng một kết quả của Dean (1999), vượt qua nó bằng expandable message: một tập message dài ngắn khác nhau nhưng cho cùng một chaining value. Block $B$ được tìm từ chaining value cuối của expandable message, rồi expandable message được kéo tới đúng $i - 1$ block, để nó cùng $B$ thay chỗ $i$ block đầu của message gốc (mục 4.2 của bài).

Cách dựng chung gồm $k$ lần tìm va chạm. Lần thứ $j$, với $j = 0, \ldots, k-1$, tìm một mảnh 1 block và một mảnh $2^{j} + 1$ block cùng xuất phát từ chaining value hiện tại và cho cùng chaining value, tốn khoảng $2^{n/2+1}$ lần nén. Mảnh dài của cặp $j$ dài hơn mảnh ngắn $2^{j}$ block. Muốn expandable message dài $L$ block, viết $L - k$ ở hệ nhị phân rồi lấy mảnh dài của cặp $j$ ở mỗi bit $j$ bằng 1. Cách này cho mọi $L$ từ $k$ tới $k + 2^{k} - 1$ (Kelsey và Schneier, mục 3.2).

Tổng chi phí là khoảng $k \cdot 2^{n/2+1} + 2^{n-k+1}$ (phần tóm tắt của bài báo). Với SHA-1 và message $2^{60}$ byte, tức $2^{54}$ block và $k = 54$, công thức cho cỡ $2^{107}$; phần tóm tắt ghi $2^{106}$, đúng con số $160 - 54$ của quy tắc dưới đây. SP 800-107 Rev. 1 của NIST tóm lại thành quy tắc: độ an toàn tiền ảnh thứ hai thực tế là $n - k$ bit (SP 800-107 Rev. 1, Appendix A). Message SHA-1 dài nhất có dưới $2^{64}$ bit, tức dưới $2^{55}$ block, nên còn $160 - 55 = 105$ bit.

## 4. Padding

Quy tắc ở FIPS 180-4 mục 5.1.1. Với message dài $\ell$ bit: thêm một bit `1`, rồi $k$ bit `0`, rồi 64 bit ghi $\ell$ dạng big-endian. $k$ là số không âm nhỏ nhất thỏa:

$$
\ell + 1 + k \equiv 448 \pmod{512}
$$

448 = 512 - 64: block cuối chừa đúng 64 bit cho trường độ dài. Trường này làm hai message khác độ dài có block cuối khác nhau, điều mà lập luận ở mục 3.1 cần. Với message gồm $L$ byte, bit `1` cùng 7 bit `0` đầu tiên thành byte `80`. Sau đó là $z$ byte `00` rồi 8 byte độ dài:

$$
z = (55 - L) \bmod 64, \qquad \text{padding} = 1 + z + 8 \text{ bytes}
$$

55 = 64 - 1 - 8: một block còn đúng chỗ cho 55 byte message, byte `80` và 8 byte độ dài.

Hàm `padding()` của thư viện làm đúng việc này, rồi `finish()` đưa các byte đó qua `update()` như dữ liệu thường ([code/sha1.hpp](code/sha1.hpp#L51-L59)):

```cpp
static std::vector<std::uint8_t> padding(std::uint64_t total_len) {
    std::vector<std::uint8_t> pad(1, 0x80);
    while ((total_len + pad.size()) % block_size != block_size - 8)
        pad.push_back(0x00);
    const std::uint64_t bits = total_len * 8;
    for (int i = 7; i >= 0; --i)
        pad.push_back(static_cast<std::uint8_t>(bits >> (8 * i)));
    return pad;
}
```

Chương trình dưới đây in block đã đệm của `abc` và số block theo độ dài message. Nó còn nén bốn block viết sai theo những lỗi hay gặp khi tự cài, để so với block đúng.

<details>
<summary>Code</summary>

```cpp
// SHA-1 padding: the padded block of "abc", the block count around the
// 55/56-byte boundary, and four common mistakes compared with the right
// block: three in the padding, one in reading the words.
//   g++ -std=c++17 -O2 -Wall -Wextra pad.cpp -o pad && ./pad
#include "code/sha1.hpp"
#include <algorithm>
#include <cstdio>
#include <vector>

using bytes = std::vector<std::uint8_t>;

// Compress already padded blocks as they are and return H0..H4 as hex.
static void print_raw_digest(const char* name, const bytes& padded) {
    sha1 ctx;
    sha1::state last{};
    ctx.on_block = [&](std::uint64_t, const sha1::state& h) { last = h; };
    ctx.update(padded.data(), padded.size());
    std::printf("%-26s %08x%08x%08x%08x%08x\n", name, last[0], last[1], last[2], last[3], last[4]);
}

int main() {
    const bytes abc = {'a', 'b', 'c'};
    bytes block = abc;
    const bytes pad = sha1::padding(abc.size());
    block.insert(block.end(), pad.begin(), pad.end());
    std::printf("padded \"abc\" (%zu bytes):\n", block.size());
    for (std::size_t row = 0; row < block.size(); row += 16) {
        std::printf("  %02zx:", row);
        for (std::size_t i = row; i < row + 16; ++i)
            std::printf(" %02x", block[i]);
        std::printf("\n");
    }

    std::printf("\nmessage bytes -> padding bytes, blocks\n");
    for (std::uint64_t len : {0, 1, 3, 55, 56, 63, 64, 119, 120}) {
        const std::size_t p = sha1::padding(len).size();
        std::printf("  %3llu -> %2zu, %llu\n", (unsigned long long)len, p,
                    (unsigned long long)((len + p) / sha1::block_size));
    }

    std::printf("\n");
    print_raw_digest("right padding", block);
    bytes bytes_len = block;
    bytes_len[63] = 0x03;
    print_raw_digest("length in bytes (03)", bytes_len);
    bytes little = block;
    little[63] = 0x00;
    little[56] = 0x18;
    print_raw_digest("length little-endian", little);
    bytes no_one = block;
    no_one[3] = 0x00;
    print_raw_digest("no 0x80 byte", no_one);
    bytes swapped = block;
    for (std::size_t i = 0; i < swapped.size(); i += 4)
        std::reverse(swapped.begin() + i, swapped.begin() + i + 4);
    print_raw_digest("words read little-endian", swapped);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra pad.cpp -o pad && ./pad
# -> padded "abc" (64 bytes):
# ->   00: 61 62 63 80 00 00 00 00 00 00 00 00 00 00 00 00
# ->   10: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# ->   20: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# ->   30: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 18
# ->
# -> message bytes -> padding bytes, blocks
# ->     0 -> 64, 1
# ->     1 -> 63, 1
# ->     3 -> 61, 1
# ->    55 ->  9, 1
# ->    56 -> 72, 2
# ->    63 -> 65, 2
# ->    64 -> 64, 2
# ->   119 ->  9, 2
# ->   120 -> 72, 3
# ->
# -> right padding              a9993e364706816aba3e25717850c26c9cd0d89d
# -> length in bytes (03)       ffc36030cd405c2dfd8be8ab34e4ded35c034af8
# -> length little-endian       e6cd2bcee460c45d41565ac877d866a159a16e19
# -> no 0x80 byte               acb54f8b887429470fa311ffbb24b271801278a6
# -> words read little-endian   14c20690f653fb16396e4f804c9dafb46e513d4f
printf 'abc' | sha1sum
# -> a9993e364706816aba3e25717850c26c9cd0d89d  -
```

</details>

Block đã đệm của `abc` gồm bốn trường:

<div align="center">

| Offset | Độ dài (byte) | Giá trị | Ý nghĩa |
|---:|---:|:---|:---|
| 0 | 3 | `61 62 63` | message `abc` |
| 3 | 1 | `80` | bit `1` đánh dấu hết message, kèm 7 bit `0` |
| 4 | 52 | `00 ... 00` | phần còn lại của $k = 423$ bit `0`: 7 + 52 × 8 = 423 |
| 56 | 8 | `00 00 00 00 00 00 00 18` | $\ell = 24$ bit, big-endian; cần cho lập luận ở mục 3.1 |

</div>

- **55 byte là message dài nhất vừa một block**. 55 + 1 + 8 = 64. Message 56 byte còn 8 byte trống, không đủ cho byte `80` và 8 byte độ dài, nên cần thêm cả một block: padding dài 72 byte.
- **Message dài đúng 64 byte vẫn cần một block padding riêng**. $z = (55 - 64) \bmod 64 = 55$, nên padding là 1 + 55 + 8 = 64 byte.
- **Trường độ dài 64 bit giới hạn message dưới $2^{64}$ bit**. Thư viện tính `total_len * 8` trong một số nguyên 64 bit, nên chỉ đúng khi message dưới $2^{61}$ byte, đúng giới hạn của chuẩn.
- **Mỗi lỗi cho một digest khác hẳn**. Ghi độ dài bằng byte (`03` thay cho `18`), ghi độ dài little-endian, hay quên byte `80` đều làm đổi block được nén. Đọc word little-endian, lỗi xảy ra khi ép con trỏ byte thành `uint32_t*` trên x86 vốn little-endian, làm $W_0$ thành `80636261` thay cho `61626380` (mục 5). Cả bốn trường hợp đều không khớp `sha1sum`, và không có thông báo lỗi nào chỉ ra chỗ sai.

## 5. Message schedule

Mỗi block 64 byte được đọc thành 16 word 32 bit $W_0, \ldots, W_{15}$, mỗi word big-endian (FIPS 180-4 mục 3.1 và 5.2.1). Sau đó 16 word được kéo dài thành 80 word, mỗi vòng nén dùng một word (FIPS 180-4 mục 6.1.2 bước 1):

$$
W_t = \begin{cases} M^{(i)}_t & 0 \le t \le 15 \\ \mathrm{ROTL}^{1}\left(W_{t-3} \oplus W_{t-8} \oplus W_{t-14} \oplus W_{t-16}\right) & 16 \le t \le 79 \end{cases}
$$

$M^{(i)}_t$ là word thứ $t$ của block $i$, và $\mathrm{ROTL}^{1}$ là xoay trái 1 bit: bit cao nhất quay về bit 0. Trong thư viện, phép kéo dài là vòng lặp thứ hai ([code/sha1.hpp](code/sha1.hpp#L106-L113)):

```cpp
std::uint32_t w[80];
for (int t = 0; t < 16; ++t)
    w[t] = std::uint32_t(block[4 * t]) << 24 | std::uint32_t(block[4 * t + 1]) << 16 |
           std::uint32_t(block[4 * t + 2]) << 8 | std::uint32_t(block[4 * t + 3]);
for (int t = 16; t < 80; ++t) {
    const std::uint32_t x = w[t - 3] ^ w[t - 8] ^ w[t - 14] ^ w[t - 16];
    w[t] = sha0 ? x : rotl(x, 1);
}
```

Biến `sha0` là chỗ khác biệt duy nhất giữa SHA-0 và SHA-1 (Handbook of Applied Cryptography, mục 9.8, ghi chú cho mục 9.4). SHA-0 là bản đầu, công bố trong FIPS 180 năm 1993. Công thức của nó ở mục 7 bước b của chuẩn đó, giống hệt công thức trên nhưng không có $\mathrm{ROTL}^{1}$. NIST thay nó bằng SHA-1 trong FIPS 180-1 năm 1995. Chương trình dưới đây in 20 word đầu của block `abc`. Rồi nó đổi bit 4 của $W_0$, tức byte padding `80` thành `90`, và đếm các bit của $W_t$ đổi theo với cả hai phép kéo dài. Cuối cùng nó in digest SHA-0 và SHA-1 của `abc`.

<details>
<summary>Code</summary>

```cpp
// SHA-1 message schedule: the 16 words loaded from the padded "abc" block,
// the first expanded words, how one flipped message bit spreads through the
// 80 words with and without the rotation (SHA-1 vs SHA-0), and both digests
// of "abc".
//   g++ -std=c++17 -O2 -Wall -Wextra schedule.cpp -o schedule && ./schedule
#include "code/sha1.hpp"
#include <bitset>
#include <cstdio>
#include <set>
#include <vector>

using bytes = std::vector<std::uint8_t>;

// W[0..79] of one 64-byte block, read through the on_round callback.
static std::vector<std::uint32_t> schedule(const bytes& block, bool sha0) {
    std::vector<std::uint32_t> w;
    sha1 ctx(sha0);
    ctx.on_round = [&](int, const sha1::state&, std::uint32_t wt) { w.push_back(wt); };
    ctx.update(block.data(), block.size());
    return w;
}

static void spread(const char* name, const bytes& m1, const bytes& m2, bool sha0) {
    const auto w1 = schedule(m1, sha0), w2 = schedule(m2, sha0);
    int words = 0, bits = 0;
    std::set<int> positions;
    for (int t = 0; t < 80; ++t) {
        const std::uint32_t d = w1[t] ^ w2[t];
        words += d != 0;
        bits += static_cast<int>(std::bitset<32>(d).count());
        for (int j = 0; j < 32; ++j)
            if (d >> j & 1)
                positions.insert(j);
    }
    std::printf("%s: %d of 80 words differ, %d bits in total, at bit positions", name, words, bits);
    for (int j : positions)
        std::printf(" %d", j);
    std::printf("\n");
}

static void print_digest(const char* name, bool sha0) {
    sha1 ctx(sha0);
    const std::uint8_t abc[] = {'a', 'b', 'c'};
    ctx.update(abc, 3);
    const sha1::digest d = ctx.finish();
    std::printf("%s(\"abc\") = ", name);
    for (auto b : d)
        std::printf("%02x", b);
    std::printf("\n");
}

int main() {
    bytes block = {'a', 'b', 'c'};
    const bytes pad = sha1::padding(3);
    block.insert(block.end(), pad.begin(), pad.end());
    const auto w = schedule(block, false);
    for (int t = 0; t < 20; ++t)
        std::printf("W%-2d = %08x%s", t, w[t], t % 4 == 3 ? "\n" : "   ");

    bytes flipped = block;
    flipped[3] ^= 0x10;
    std::printf("\nflip bit 4 of W0 (byte 3: 0x80 -> 0x90)\n");
    spread("SHA-0", block, flipped, true);
    spread("SHA-1", block, flipped, false);

    std::printf("\n");
    print_digest("SHA-0", true);
    print_digest("SHA-1", false);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra schedule.cpp -o schedule && ./schedule
# -> W0  = 61626380   W1  = 00000000   W2  = 00000000   W3  = 00000000
# -> W4  = 00000000   W5  = 00000000   W6  = 00000000   W7  = 00000000
# -> W8  = 00000000   W9  = 00000000   W10 = 00000000   W11 = 00000000
# -> W12 = 00000000   W13 = 00000000   W14 = 00000000   W15 = 00000018
# -> W16 = c2c4c700   W17 = 00000000   W18 = 00000030   W19 = 85898e01
# ->
# -> flip bit 4 of W0 (byte 3: 0x80 -> 0x90)
# -> SHA-0: 31 of 80 words differ, 31 bits in total, at bit positions 4
# -> SHA-1: 49 of 80 words differ, 109 bits in total, at bit positions 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26
# ->
# -> SHA-0("abc") = 0164b8a914cd2a5e74c4f7ff082c4d97f1edf880
# -> SHA-1("abc") = a9993e364706816aba3e25717850c26c9cd0d89d
```

</details>

Từng con số trong output:

- **$W_0$ = `61626380`** là bốn byte `a b c 80` đọc big-endian. $W_{15}$ = `00000018` là nửa thấp của trường độ dài. $W_1$ tới $W_{14}$ bằng 0, đúng bảng Block Contents trong số liệu mẫu SHA1.pdf của NIST.
- **$W_{16}$ = `c2c4c700`** là $\mathrm{ROTL}^{1}(W_{13} \oplus W_8 \oplus W_2 \oplus W_0) = \mathrm{ROTL}^{1}$(`61626380`). Bit cao nhất của `61626380` là 0, nên xoay trùng với dịch trái.
- **$W_{18}$ = `00000030`** là $\mathrm{ROTL}^{1}(W_{15})$, vì ba word kia bằng 0. **$W_{17} = 0$** vì cả bốn word nguồn $W_{14}, W_9, W_3, W_1$ đều bằng 0.
- **$W_{19}$ = `85898e01`** là $\mathrm{ROTL}^{1}$(`c2c4c700`). Bit cao nhất của `c2c4c700` là 1, và phép xoay đưa nó về bit 0.
- **Digest SHA-0 của `abc` là `0164b8a9...`**, trùng giá trị ở Appendix A của FIPS 180 năm 1993. Digest SHA-1 là `a9993e36...` như mục 1.

Thí nghiệm đổi bit 4 của $W_0$ cho thấy phép xoay để làm gì. Gọi $W'_t$ là word khi băm block đã đổi bit. Hiệu XOR $\Delta W_t = W_t \oplus W'_t$ chỉ ra bit nào lệch, và ở đây chỉ có một bit lệch ban đầu, bit 4 của $W_0$. Phép kéo dài chỉ gồm XOR và xoay, nên hiệu XOR cũng theo đúng công thức kéo dài: $\Delta W_t = \mathrm{ROTL}^{1}(\Delta W_{t-3} \oplus \Delta W_{t-8} \oplus \Delta W_{t-14} \oplus \Delta W_{t-16})$. Mọi bit lệch ở 80 word đều sinh ra từ bit đó:

- **Không có phép xoay, khác biệt kẹt ở một vị trí bit**. XOR tính riêng từng bit, nên bit 4 của mọi $W_t$ chỉ phụ thuộc bit 4 của $W_0 \ldots W_{15}$. Chạy công thức kéo dài không xoay trên hiệu này cho 31 word có bit 4 bằng 1. Đúng như output: với SHA-0, 31 trong 80 word đổi, mỗi word đúng một bit, bit 4.
- **Có phép xoay, khác biệt lan sang các bit khác**. Mỗi lần đi qua công thức, khác biệt lên cao thêm một bit. Với SHA-1, 49 word đổi tổng cộng 109 bit, ở các vị trí từ bit 4 tới bit 26. Bit 26 là chỗ xa nhất mà 80 word với tới. $W_0$ chỉ đi vào $W_{16}$, nên lần xoay đầu cho bit 5 ở $W_{16}$. Mỗi bước trong công thức là một lần xoay, và 3 là khoảng cách ngắn nhất, nên đường qua nhiều lần xoay nhất là các bước $t \to t+3$, qua $W_{19}, W_{22}, \ldots, W_{79}$: thêm 21 lần xoay. Tổng 22 lần xoay đưa bit 4 lên bit 26.

Chabaud và Joux (1998) dùng chính tính chất đó, khác biệt không rời vị trí bit, để dựng tấn công va chạm lên SHA-0 với chi phí $2^{61}$. Khi khác biệt nằm ở một vị trí bit, mẫu khác biệt trong 80 word thưa: 31 bit, so với 109 bit của SHA-1 trong lab trên. Mỗi bit lệch phải được 5 bit lệch ở 5 word ngay sau bù lại (va chạm cục bộ, mục 8.4), nên mẫu càng thưa thì tấn công càng rẻ. Tóm tắt bài báo ghi rằng cách đó không tìm va chạm SHA-1 nhanh hơn birthday bound. Phải tới Wang, Yin và Yu (2005) mới có tấn công dưới $2^{69}$ cho SHA-1 đủ 80 vòng.

## 6. Hàm nén

Hàm nén nhận chaining value $H^{(i-1)}$ và 80 word $W_t$ của block. Nó chép chaining value vào năm biến làm việc (working variables) $a, b, c, d, e$, chạy 80 vòng, rồi cộng kết quả vào chaining value (FIPS 180-4 mục 6.1.2 bước 2 tới 4). Một vòng $t$ làm như sau:

$$
\begin{aligned}
T &= \mathrm{ROTL}^{5}(a) + f_t(b, c, d) + e + K_t + W_t \\
e &\leftarrow d, \quad d \leftarrow c, \quad c \leftarrow \mathrm{ROTL}^{30}(b), \quad b \leftarrow a, \quad a \leftarrow T
\end{aligned}
$$

$f_t$ là hàm logic và $K_t$ là hằng số của vòng $t$ (mục 6.1). Mọi phép $+$ là cộng modulo $2^{32}$ (FIPS 180-4 mục 3.2): phần tràn quá 32 bit bị bỏ. Chỉ $a$ nhận giá trị mới. Bốn biến còn lại dịch sang một chỗ, riêng $b$ xoay 30 bit khi thành $c$. Hình dưới vẽ một vòng, với các phép cộng theo đúng thứ tự trong công thức.

<p align="center">
  <img src="images/sha1_round.svg" alt="Một vòng nén SHA-1: T là tổng của ROTL5(a), f_t(b, c, d), e, K_t và W_t; T thành a mới, a thành b, b xoay 30 bit thành c, c thành d, d thành e">
</p>

Trong thư viện, một vòng là năm dòng gán sau phép tính `temp` ([code/sha1.hpp](code/sha1.hpp#L132-L137)):

```cpp
const std::uint32_t temp = rotl(a, 5) + f + e + k + w[t];
e = d;
d = c;
c = rotl(b, 30);
b = a;
a = temp;
```

### 6.1. Hàm logic và hằng số

80 vòng chia thành bốn đoạn 20 vòng. Mỗi đoạn có hàm logic và hằng số riêng (FIPS 180-4 mục 4.1.1 và 4.2.1):

<div align="center">

| Vòng $t$ | $f_t(x, y, z)$ | Tên | $K_t$ |
|:---|:---|:---|:---|
| 0-19 | $(x \wedge y) \oplus (\lnot x \wedge z)$ | Ch | `5a827999` |
| 20-39 | $x \oplus y \oplus z$ | Parity | `6ed9eba1` |
| 40-59 | $(x \wedge y) \oplus (x \wedge z) \oplus (y \wedge z)$ | Maj | `8f1bbcdc` |
| 60-79 | $x \oplus y \oplus z$ | Parity | `ca62c1d6` |

</div>

$\wedge$ là AND, $\lnot$ là NOT và $\oplus$ là XOR, tính trên từng bit. Ch (choose) lấy bit của $y$ khi bit của $x$ là 1, lấy bit của $z$ khi bit của $x$ là 0. Maj (majority) lấy giá trị chiếm đa số trong ba bit. Parity là XOR của ba bit.

FIPS 180-4 không ghi các hằng số này từ đâu ra. Chương trình dưới đây cho thấy $K_t$ là $\lfloor 2^{30} \sqrt{m} \rfloor$ với $m$ = 2, 3, 5, 10, tính chính xác bằng căn bậc hai số nguyên. Nó cũng in IV dưới dạng byte little-endian.

<details>
<summary>Code</summary>

```cpp
// Where the SHA-1 constants come from: K_t = floor(2^30 * sqrt(n)) for
// n = 2, 3, 5, 10, computed exactly with integer square roots, and the
// initial value H0..H4 written as bytes in little-endian order.
//   g++ -std=c++17 -O2 -Wall -Wextra constants.cpp -o constants && ./constants
#include "code/sha1.hpp"
#include <cstdio>

// floor(sqrt(x)) for x < 2^64, by binary search on 128-bit squares.
static std::uint64_t isqrt(std::uint64_t x) {
    std::uint64_t lo = 0, hi = 1ull << 32;
    while (hi - lo > 1) {
        const std::uint64_t mid = (lo + hi) / 2;
        if (static_cast<unsigned __int128>(mid) * mid <= x)
            lo = mid;
        else
            hi = mid;
    }
    return lo;
}

int main() {
    const std::uint32_t fips[4] = {0x5a827999, 0x6ed9eba1, 0x8f1bbcdc, 0xca62c1d6};
    const int n[4] = {2, 3, 5, 10};
    for (int i = 0; i < 4; ++i) {
        // floor(2^30 * sqrt(n)) = floor(sqrt(n * 2^60))
        const std::uint64_t k = isqrt(static_cast<std::uint64_t>(n[i]) << 60);
        std::printf("rounds %2d-%2d  floor(2^30 * sqrt(%2d)) = %08llx  FIPS 180-4: %08x\n",
                    20 * i, 20 * i + 19, n[i], (unsigned long long)k, fips[i]);
    }
    std::printf("\nH0..H4 as little-endian bytes:");
    for (std::uint32_t h : sha1::iv)
        for (int j = 0; j < 4; ++j)
            std::printf(" %02x", h >> (8 * j) & 0xff);
    std::printf("\n");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra constants.cpp -o constants && ./constants
# -> rounds  0-19  floor(2^30 * sqrt( 2)) = 5a827999  FIPS 180-4: 5a827999
# -> rounds 20-39  floor(2^30 * sqrt( 3)) = 6ed9eba1  FIPS 180-4: 6ed9eba1
# -> rounds 40-59  floor(2^30 * sqrt( 5)) = 8f1bbcdc  FIPS 180-4: 8f1bbcdc
# -> rounds 60-79  floor(2^30 * sqrt(10)) = ca62c1d6  FIPS 180-4: ca62c1d6
# ->
# -> H0..H4 as little-endian bytes: 01 23 45 67 89 ab cd ef fe dc ba 98 76 54 32 10 f0 e1 d2 c3
```

</details>

- **Bốn hằng số $K_t$ đều khớp FIPS 180-4**. Hằng số kiểu này gọi là nothing-up-my-sleeve number: ai cũng tính lại được, nên người thiết kế khó giấu một lựa chọn có chủ đích trong đó.
- **IV viết theo byte little-endian là dãy `01 23 45 ... 10` rồi `f0 e1 d2 c3`**. Bốn word đầu trùng IV của MD5, mà RFC 1321 mục 3.3 ghi theo đúng thứ tự byte đó. SHA-1 dựng trên MD4, cùng họ với MD5 (Handbook of Applied Cryptography, mục 9.4.2). Word thứ năm `c3d2e1f0` viết theo byte là `f0 e1 d2 c3`: chữ số hex đầu giảm f, e, d, c, chữ số sau tăng 0, 1, 2, 3.

### 6.2. Vòng đầu tính tay

Vòng 0 của block `abc` dùng IV làm $a, b, c, d, e$ và $W_0$ = `61626380`. Mọi giá trị trong bảng tính lại được bằng tay:

<div align="center">

| Bước | Phép tính | Kết quả |
|:---|:---|:---|
| 1 | $\mathrm{ROTL}^{5}(a) = \mathrm{ROTL}^{5}$(`67452301`) | `e8a4602c` |
| 2 | $f_0 = \mathrm{Ch}(b, c, d)$ = Ch(`efcdab89`, `98badcfe`, `10325476`) | `98badcfe` |
| 3 | `e8a4602c` + `98badcfe` | `815f3d2a`, bỏ bit tràn |
| 4 | + $e$ = `c3d2e1f0` | `45321f1a`, bỏ bit tràn |
| 5 | + $K_0$ = `5a827999` | `9fb498b3` |
| 6 | + $W_0$ = `61626380` | `0116fc33`, bỏ bit tràn, đây là $a$ mới |
| 7 | $c$ mới $= \mathrm{ROTL}^{30}$(`efcdab89`) | `7bf36ae2` |

</div>

Ba trong bốn phép cộng tràn quá 32 bit. Cộng modulo $2^{32}$ nghĩa là bỏ bit tràn đó, đúng như phép cộng `uint32_t` trong C++. Ở bước 2, Ch lấy bit của $c$ ở chỗ bit của $b$ là 1, lấy bit của $d$ ở chỗ bit của $b$ là 0. Trong IV, $d$ = NOT $b$ (`10325476` = NOT `efcdab89`), nên ở chỗ $b = 0$ thì $d = 1$, và $c$ cũng bằng 1 ở mọi chỗ đó. Kết quả vì vậy bằng đúng $c$.

### 6.3. Đối chiếu 80 vòng với NIST

NIST công bố số liệu mẫu cho SHA-1, gồm giá trị $a, b, c, d, e$ sau từng vòng của hai message: `abc` (1 block) và một message 56 byte (2 block). Chương trình dưới đây đọc file text chuyển từ PDF đó. Nó chạy thư viện trên hai message và so từng vòng với số của NIST.

<details>
<summary>Code</summary>

```cpp
// All 80 rounds of SHA-1 for the two NIST example messages, compared with
// the round values NIST prints in its SHA1.pdf example (pdftotext output).
//   g++ -std=c++17 -O2 -Wall -Wextra trace.cpp -o trace && ./trace SHA1.txt
#include "code/sha1.hpp"
#include <cstdio>
#include <fstream>
#include <regex>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s SHA1.txt\n", argv[0]);
        return 2;
    }
    // NIST rows look like "t= 0:   0116FC33   67452301   7BF36AE2   98BADCFE   10325476".
    std::vector<sha1::state> nist;
    const std::regex row(R"(^\s*t\s*=\s*\d+:\s+([0-9A-F]{8})\s+([0-9A-F]{8})\s+([0-9A-F]{8})\s+([0-9A-F]{8})\s+([0-9A-F]{8}))");
    std::ifstream in(argv[1]);
    for (std::string line; std::getline(in, line);) {
        std::smatch m;
        if (std::regex_search(line, m, row)) {
            sha1::state v;
            for (int i = 0; i < 5; ++i)
                v[i] = static_cast<std::uint32_t>(std::stoul(m[i + 1], nullptr, 16));
            nist.push_back(v);
        }
    }
    std::printf("NIST rows read: %zu\n", nist.size());

    const std::string messages[2] = {"abc", "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"};
    std::size_t next = 0;
    for (const std::string& msg : messages) {
        std::size_t same = 0, rounds = 0;
        sha1 ctx;
        ctx.on_round = [&](int t, const sha1::state& v, std::uint32_t w) {
            if (msg == "abc" && (t < 3 || t == 79))
                std::printf("  t=%2d  W=%08x  a=%08x b=%08x c=%08x d=%08x e=%08x\n", t, w, v[0], v[1],
                            v[2], v[3], v[4]);
            same += next < nist.size() && nist[next] == v;
            ++next;
            ++rounds;
        };
        ctx.on_block = [&](std::uint64_t i, const sha1::state& h) {
            std::printf("  H(%llu) = %08x %08x %08x %08x %08x\n", (unsigned long long)i + 1,
                        h[0], h[1], h[2], h[3], h[4]);
        };
        std::printf("\"%s\" (%zu bytes)\n", msg.c_str(), msg.size());
        ctx.update(reinterpret_cast<const std::uint8_t*>(msg.data()), msg.size());
        ctx.finish();
        std::printf("  rounds equal to NIST: %zu of %zu\n", same, rounds);
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Standards-and-Guidelines/documents/examples/SHA1.pdf
pdftotext -layout SHA1.pdf
g++ -std=c++17 -O2 -Wall -Wextra trace.cpp -o trace && ./trace SHA1.txt
# -> NIST rows read: 240
# -> "abc" (3 bytes)
# ->   t= 0  W=61626380  a=0116fc33 b=67452301 c=7bf36ae2 d=98badcfe e=10325476
# ->   t= 1  W=00000000  a=8990536d b=0116fc33 c=59d148c0 d=7bf36ae2 e=98badcfe
# ->   t= 2  W=00000000  a=a1390f08 b=8990536d c=c045bf0c d=59d148c0 e=7bf36ae2
# ->   t=79  W=822e0879  a=42541b35 b=5738d5e1 c=21834873 d=681e6df6 e=d8fdf6ad
# ->   H(1) = a9993e36 4706816a ba3e2571 7850c26c 9cd0d89d
# ->   rounds equal to NIST: 80 of 80
# -> "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq" (56 bytes)
# ->   H(1) = f4286818 c37b27ae 0408f581 84677148 4a566572
# ->   H(2) = 84983e44 1c3bd26e baae4aa1 f95129e5 e54670f1
# ->   rounds equal to NIST: 160 of 160
```

</details>

Cả 240 vòng (80 của `abc`, 160 của message 2 block) khớp NIST. Ba điều đáng để ý trong output:

- **Dòng `t= 0` khớp bảng tính tay ở mục 6.2:** $a$ = `0116fc33`, $c$ = `7bf36ae2`. $b, d, e$ là $a, c, d$ cũ của IV.
- **Sau mỗi vòng, $b$ là $a$ của vòng trước**. Dòng `t= 1` có $b$ = `0116fc33`, đúng $a$ của dòng `t= 0`. Tương tự $d$ là $c$ cũ, $e$ là $d$ cũ.
- **Message 56 byte cần 2 block** vì 56 byte vượt giới hạn 55 byte ở mục 4. $H^{(1)}$ = `f4286818...` là chaining value giữa hai block, đúng giá trị NIST in.

### 6.4. Cộng feed-forward và xuất digest

Sau vòng 79, năm biến làm việc được cộng vào chaining value cũ, từng word modulo $2^{32}$ ([code/sha1.hpp](code/sha1.hpp#L142-L143)). Với `abc`, word đầu của $H^{(1)}$ là `67452301` + `42541b35` = `a9993e36`, và đó là 4 byte đầu của digest. Digest là năm word của $H^{(N)}$ viết nối nhau, mỗi word big-endian ([code/sha1.hpp](code/sha1.hpp#L84-L86)).

Phép cộng cuối (feed-forward) làm hàm nén không chạy ngược được, dù từng vòng chạy ngược được. Gọi $a^{+}, b^{+}, c^{+}, d^{+}, e^{+}$ là giá trị sau vòng $t$. Biết $W_t$ thì giá trị trước vòng là:

$$
a = b^{+}, \quad b = \mathrm{ROTL}^{2}(c^{+}), \quad c = d^{+}, \quad d = e^{+}, \quad e = a^{+} - \mathrm{ROTL}^{5}(a) - f_t(b, c, d) - K_t - W_t
$$

Có phép cộng cuối, digest chỉ cho tổng của chaining value cũ và kết quả 80 vòng, nên chạy ngược cần biết cả hai số hạng. [sha256.md](../sha256/sha256.md) mục 5.4 có lab chạy ngược cả 64 vòng của SHA-256 theo công thức kiểu này, ra đúng chaining value đầu vào.

Nếu không có phép cộng cuối, ai biết một digest mục tiêu sẽ chọn một block tùy ý, chạy ngược 80 vòng, và có ngay một chaining value đầu vào cho ra digest đó. Đó là một tiền ảnh giả (pseudo-preimage): giả vì chaining value đầu vào là kết quả chạy ngược, không phải IV. Giá của nó chỉ cỡ một lần nén. Handbook of Applied Cryptography (HAC), Fact 9.99, chỉ ra rằng tiền ảnh giả tốn $2^{s}$ lần tính thì tiền ảnh thật tốn khoảng $2 \cdot 2^{(n+s)/2}$, bằng cách gặp nhau ở giữa (meet-in-the-middle, HAC mục 9.7.3). Với $s = 0$ và $n = 160$, đó là $2^{81}$ thay vì $2^{160}$. Kẻ tấn công tính xuôi $2^{80}$ chaining value từ IV với block đầu ngẫu nhiên, tính ngược $2^{80}$ chaining value từ digest với block cuối ngẫu nhiên, rồi tìm một giá trị chung. Hai danh sách cho $2^{80} \cdot 2^{80} = 2^{160}$ cặp, mỗi cặp trùng với xác suất $2^{-160}$, nên kỳ vọng có một cặp trùng. HAC đòi message từ 3 block trở lên, trong đó ít nhất 2 block tự do, để kết quả vẫn đúng khi block cuối mang trường độ dài. Với SHA-1 không có feed-forward, hai block là đủ. Chạy ngược được với mọi block chọn trước, nên block cuối cứ chứa padding như thường, và 55 byte (440 bit) tự do trước padding thừa cho $2^{80}$ lần thử ngược.

Hàm nén của SHA-1 dựng theo kiểu Davies-Meyer. 80 vòng là một block cipher 160 bit: nó mã hóa chaining value $H^{(i-1)}$ với khóa là block $M^{(i)}$, đưa vào qua 80 word $W_t$. Feed-forward rồi cộng đầu vào $H^{(i-1)}$ vào đầu ra. Handbook of Applied Cryptography (Algorithm 9.42) viết Davies-Meyer bằng XOR; SHA-1 dùng phép cộng modulo $2^{32}$ ở chỗ đó.

## 7. Cài đặt streaming và kiểm thử

Cấu trúc ở mục 3 cho phép băm dữ liệu dài tùy ý với bộ nhớ cố định. Thư viện chỉ giữ chaining value (20 byte), một block chưa đầy (tối đa 64 byte) và bộ đếm tổng số byte để ghi vào padding. `update()` nhận mẩu dữ liệu dài bao nhiêu cũng được. Đủ 64 byte là nén ngay, phần lẻ chờ lần gọi sau ([code/sha1.hpp](code/sha1.hpp#L63-L76)):

```cpp
void update(const std::uint8_t* data, std::size_t len) {
    total_len += len;
    while (len > 0) {
        const std::size_t take = std::min(len, block_size - buf_len);
        std::memcpy(buf.data() + buf_len, data, take);
        buf_len += take;
        data += take;
        len -= take;
        if (buf_len == block_size) {
            compress(buf.data());
            buf_len = 0;
        }
    }
}
```

`finish()` lấy `padding(total_len)` ở mục 4 rồi đưa qua chính `update()`. Padding luôn làm tổng độ dài thành bội 64, nên sau đó không còn byte nào chờ trong buffer. Chương trình dưới đây gọi `update()` với các mẩu 10, 100, 18 và 3 byte, rồi `finish()`. Sau mỗi lần gọi, nó in số block đã nén, đếm bằng `on_block`, và số byte đang chờ: tổng số byte đã đưa vào trừ 64 byte cho mỗi block đã nén.

<details>
<summary>Code</summary>

```cpp
// What update() keeps between calls: feeds pieces of 10, 100, 18 and 3 bytes,
// then finishes. After each call it prints the number of blocks compressed so
// far (counted with on_block) and the bytes still waiting for a full block,
// which is the total fed minus 64 bytes per compressed block.
//   g++ -std=c++17 -O2 -Wall -Wextra buffer.cpp -o buffer && ./buffer
#include "code/sha1.hpp"
#include <cstdio>
#include <vector>

int main() {
    sha1 ctx;
    std::uint64_t blocks = 0, total = 0;
    ctx.on_block = [&](std::uint64_t, const sha1::state&) { ++blocks; };
    for (std::size_t len : {10, 100, 18, 3}) {
        const std::vector<std::uint8_t> piece(len, 'x');
        ctx.update(piece.data(), piece.size());
        total += len;
        std::printf("update(%3zu bytes): %3llu bytes fed, %llu blocks compressed, %2llu bytes waiting\n",
                    len, (unsigned long long)total, (unsigned long long)blocks,
                    (unsigned long long)(total - 64 * blocks));
    }
    const std::size_t pad = sha1::padding(total).size();
    ctx.finish();
    std::printf("finish(): %zu padding bytes, %llu blocks compressed in total\n", pad,
                (unsigned long long)blocks);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra buffer.cpp -o buffer && ./buffer
# -> update( 10 bytes):  10 bytes fed, 0 blocks compressed, 10 bytes waiting
# -> update(100 bytes): 110 bytes fed, 1 blocks compressed, 46 bytes waiting
# -> update( 18 bytes): 128 bytes fed, 2 blocks compressed,  0 bytes waiting
# -> update(  3 bytes): 131 bytes fed, 2 blocks compressed,  3 bytes waiting
# -> finish(): 61 padding bytes, 3 blocks compressed in total
```

</details>

- **10 byte chưa đủ một block**, nên chưa nén gì và 10 byte chờ.
- **Thêm 100 byte là 110 byte:** một block được nén, 110 - 64 = 46 byte chờ.
- **Thêm 18 byte là 128 = 2 × 64 byte:** block thứ hai được nén và buffer rỗng. Thêm 3 byte thì 3 byte chờ.
- **`finish()` thêm 61 byte padding**. $z = (55 - 131) \bmod 64 = 52$, nên padding là 1 + 52 + 8 = 61 byte, và 131 + 61 = 192 byte là đúng 3 block.

Chương trình tiếp theo đọc stdin vào một buffer cố định 4096 byte. Nó gọi `update()` với các mẩu dài ngẫu nhiên từ 1 tới 4096 byte, theo seed ở tham số dòng lệnh, và đếm số mẩu kết thúc đúng ranh giới block. Đầu vào là chuỗi rỗng và bốn message thử của RFC 3174 mục 7.3, đối chiếu với `sha1sum`.

<details>
<summary>Code</summary>

```cpp
// Streaming SHA-1 of stdin: reads into one fixed 4096-byte buffer and feeds
// update() pieces of random length (1 to 4096 bytes, seeded by argv[1]). It
// also counts the pieces that end exactly on a 64-byte block boundary.
//   g++ -std=c++17 -O2 -Wall -Wextra stream.cpp -o stream && printf abc | ./stream 1
#include "code/sha1.hpp"
#include <cstdio>
#include <cstdlib>
#include <random>

int main(int argc, char** argv) {
    std::mt19937 rng(argc > 1 ? std::atoi(argv[1]) : 1);
    std::uint8_t buf[4096];
    sha1 ctx;
    unsigned long calls = 0, aligned = 0;
    std::uint64_t fed = 0;
    for (;;) {
        const std::size_t want = 1 + rng() % sizeof buf;
        const std::size_t n = std::fread(buf, 1, want, stdin);
        if (n == 0)
            break;
        ctx.update(buf, n);
        ++calls;
        fed += n;
        aligned += fed % sha1::block_size == 0;
    }
    const sha1::digest d = ctx.finish();
    for (auto b : d)
        std::printf("%02x", b);
    std::printf("  (update calls: %lu, ending on a block boundary: %lu)\n", calls, aligned);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra stream.cpp -o stream
bash -c 'for m in "" abc abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq; do printf "%s" "$m" | ./stream 1; printf "%s" "$m" | sha1sum; done'
# -> da39a3ee5e6b4b0d3255bfef95601890afd80709  (update calls: 0, ending on a block boundary: 0)
# -> da39a3ee5e6b4b0d3255bfef95601890afd80709  -
# -> a9993e364706816aba3e25717850c26c9cd0d89d  (update calls: 1, ending on a block boundary: 0)
# -> a9993e364706816aba3e25717850c26c9cd0d89d  -
# -> 84983e441c3bd26ebaae4aa1f95129e5e54670f1  (update calls: 1, ending on a block boundary: 0)
# -> 84983e441c3bd26ebaae4aa1f95129e5e54670f1  -
bash -c 'printf "01234567%.0s" {1..80} | ./stream 1; printf "01234567%.0s" {1..80} | sha1sum'
# -> dea356a2cddd90c7a7ecedc5ebb563934f460452  (update calls: 1, ending on a block boundary: 1)
# -> dea356a2cddd90c7a7ecedc5ebb563934f460452  -
head -c 1000000 /dev/zero | tr '\0' a | ./stream 1
# -> 34aa973cd4c4daa4f61eeb2bdbad27316534016f  (update calls: 487, ending on a block boundary: 7)
head -c 1000000 /dev/zero | tr '\0' a | ./stream 2
# -> 34aa973cd4c4daa4f61eeb2bdbad27316534016f  (update calls: 468, ending on a block boundary: 9)
head -c 1000000 /dev/zero | tr '\0' a | sha1sum
# -> 34aa973cd4c4daa4f61eeb2bdbad27316534016f  -
```

</details>

- **Năm digest khớp `sha1sum`**, và bốn digest sau khớp bảng `resultarray` của RFC 3174 mục 7.3.
- **Message một triệu chữ `a` đi qua 487 và 468 lần `update()`** với hai seed khác nhau, nhưng cho cùng digest `34aa973c...`. Trong đó 7 và 9 mẩu kết thúc đúng ranh giới block, cỡ 1/64 số mẩu. Lab vì vậy kiểm cả hai trường hợp: phần lớn mẩu để lại một block chưa đầy, một số ít khớp ranh giới.
- **Message ngắn chỉ cần một lần `update()`**, vì lần đọc đầu xin nhiều byte hơn độ dài message, nên `fread` trả cả message một lần. Chuỗi rỗng không gọi `update()` lần nào, và digest `da39a3ee...` đến hoàn toàn từ block padding.

Một message chỉ chạy được trên một core, vì mỗi block chờ chaining value của block trước (mục 3). Muốn nhanh hơn thì phải tính từng block nhanh hơn. CPU x86 có nhóm lệnh SHA-NI (Intel SHA Extensions) để tính các vòng nén bằng phần cứng. [sha256.md](../sha256/sha256.md) mục 9 đo và giải thích các lệnh đó với SHA-256.

## 8. Va chạm SHAttered

Tháng 2 năm 2017, Stevens, Bursztein, Karpman, Albertini và Markov (CWI Amsterdam và Google) công bố va chạm SHA-1 đầu tiên. Đó là hai file PDF hiển thị nội dung khác nhau nhưng có cùng SHA-1. Đây là va chạm cùng prefix (identical-prefix collision): hai file có chung phần đầu, kẻ tấn công không chọn riêng phần đầu cho từng file. Bản sao hai file nằm trong thư mục test của sha1collisiondetection, thư viện SHA-1DC ở mục 10.4, tại commit được ghi trong lệnh dưới đây.

### 8.1. Hai file và digest của chúng

Các lệnh dưới đây tải hai file, so từng byte, rồi băm bằng SHA-1 (qua `sha1sum` và `openssl dgst`) và SHA-256. Hai lệnh cuối nối cùng một phần đuôi vào sau mỗi file rồi băm lại.

<details>
<summary>Output</summary>

```bash
curl -s -O https://raw.githubusercontent.com/cr-marcstevens/sha1collisiondetection/a06f1adbe5522f3c939cd6a3f13d5ec7f4c1a988/test/shattered-1.pdf
curl -s -O https://raw.githubusercontent.com/cr-marcstevens/sha1collisiondetection/a06f1adbe5522f3c939cd6a3f13d5ec7f4c1a988/test/shattered-2.pdf
cmp shattered-1.pdf shattered-2.pdf
# -> shattered-1.pdf shattered-2.pdf differ: byte 193, line 8
cmp -l shattered-1.pdf shattered-2.pdf | wc -l
# -> 62
cmp -l shattered-1.pdf shattered-2.pdf | sed -n '1p;$p'
# ->    193 163 177
# ->    320 261 241
sha1sum shattered-1.pdf shattered-2.pdf
# -> 38762cf7f55934b34d179ae6a4c80cadccbb7f0a  shattered-1.pdf
# -> 38762cf7f55934b34d179ae6a4c80cadccbb7f0a  shattered-2.pdf
openssl dgst -sha1 shattered-1.pdf shattered-2.pdf
# -> SHA1(shattered-1.pdf)= 38762cf7f55934b34d179ae6a4c80cadccbb7f0a
# -> SHA1(shattered-2.pdf)= 38762cf7f55934b34d179ae6a4c80cadccbb7f0a
sha256sum shattered-1.pdf shattered-2.pdf
# -> 2bb787a73e37352f92383abe7e2902936d1059ad9f1ba6daaa9c1e58ee6970d0  shattered-1.pdf
# -> d4488775d29bdef7993367d541064dbdda50d383f89f0aa13a6ff2e0894ba5ff  shattered-2.pdf
bash -c "{ cat shattered-1.pdf; printf 'any suffix'; } | sha1sum"
# -> fd1cbb5fcabce24e9da47f49188a4e8ed7811de3  -
bash -c "{ cat shattered-2.pdf; printf 'any suffix'; } | sha1sum"
# -> fd1cbb5fcabce24e9da47f49188a4e8ed7811de3  -
```

</details>

- **62 byte khác nhau, từ byte 193 tới byte 320 theo cách đếm từ 1 của `cmp`**. Từ đây note dùng offset tính từ 0: offset 192 tới 319, nằm trọn trong block thứ tư (offset 192-255) và block thứ năm (offset 256-319). Hai số sau trên mỗi dòng `cmp -l` là giá trị byte ở hai file, viết hệ 8: `163` = `0x73`, `177` = `0x7f` (mục 8.2).
- **SHA-1 trùng, SHA-256 khác**. Va chạm là của SHA-1, không phải tính chất của dữ liệu. Cả `sha1sum` lẫn `openssl dgst` đều in cùng digest mà không cảnh báo gì.
- **Nối cùng phần đuôi vẫn giữ va chạm**. `fd1cbb5f...` giống nhau ở hai dòng cuối. Đúng hệ quả thứ ba ở mục 3.

### 8.2. Trường độ dài của đoạn JPEG

Cả hai ảnh nằm trong phần đuôi chung của hai file. Byte khác đầu tiên, offset 192, là byte thấp của trường độ dài một đoạn comment JPEG, nên bộ giải mã nhảy tới hai chỗ khác nhau và gặp hai ảnh khác nhau. 61 byte khác còn lại (offset 195 tới 319) nằm trong thân của chính đoạn comment đó, phần bộ giải mã bỏ qua.

Ảnh JPEG bắt đầu ngay sau dòng `stream` của object PDF đầu tiên, ở offset 149, như lệnh `xxd` dưới đây cho thấy. Chương trình tiếp theo đi qua các đoạn (segment) của ảnh từ offset đó, như bộ giải mã JPEG. Mỗi đoạn mở đầu bằng marker `FF xx`, rồi 2 byte độ dài big-endian không tính marker, nên đoạn kế tiếp bắt đầu ở offset + 2 + độ dài. Chương trình in bốn đoạn đầu, đi theo chuỗi comment tới đoạn đầu tiên không phải comment, rồi liệt kê mọi cặp byte `FF D9` (EOI, end of image) trong file.

<details>
<summary>Code</summary>

```cpp
// Walks the JPEG segments that start at offset 149 of a SHAttered PDF, the
// way a JPEG decoder does: marker FF xx, then a 2-byte big-endian length
// that covers the segment except its marker. FE is a comment (COM). Prints
// the first four segments, then follows the chain of comments to the first
// segment that is not a comment, and lists every FF D9 (end of image) in
// the file.
//   g++ -std=c++17 -O2 -Wall -Wextra markers.cpp -o markers
//   ./markers shattered-1.pdf && ./markers shattered-2.pdf
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 2)
        return 2;
    std::ifstream f(argv[1], std::ios::binary);
    const std::vector<unsigned char> d(std::istreambuf_iterator<char>(f), {});
    std::size_t i = 149, comments = 0;
    std::printf("%s:", argv[1]);
    for (int n = 0; i + 4 <= d.size() && d[i] == 0xff; ++n) {
        if (d[i + 1] == 0xd8) {
            std::printf("  %zu FFD8", i);
            i += 2;
            continue;
        }
        const std::size_t len = d[i + 2] << 8 | d[i + 3];
        if (d[i + 1] != 0xfe) {
            std::printf("\n  %zu comments in a row, then %zu FF%02X len %zu", comments, i, d[i + 1], len);
            break;
        }
        ++comments;
        if (n < 4)
            std::printf("  %zu FFFE len %zu", i, len);
        i += 2 + len;
    }
    std::printf("\n  FF D9 at:");
    for (std::size_t k = 0; k + 1 < d.size(); ++k)
        if (d[k] == 0xff && d[k + 1] == 0xd9)
            std::printf(" %zu", k);
    std::printf("\n");
}
```

</details>

<details>
<summary>Output</summary>

```bash
xxd -s 128 -l 32 shattered-1.pdf
# -> 00000080: 436f 6d70 6f6e 656e 7420 383e 3e0a 7374  Component 8>>.st
# -> 00000090: 7265 616d 0aff d8ff fe00 2453 4841 2d31  ream......$SHA-1
g++ -std=c++17 -O2 -Wall -Wextra markers.cpp -o markers
./markers shattered-1.pdf && ./markers shattered-2.pdf
# -> shattered-1.pdf:  149 FFD8  151 FFFE len 36  189 FFFE len 371  562 FFFE len 252
# ->   13 comments in a row, then 187049 FFE0 len 16
# ->   FF D9 at: 187043 421532
# -> shattered-2.pdf:  149 FFD8  151 FFFE len 36  189 FFFE len 383
# ->   2 comments in a row, then 574 FFE0 len 16
# ->   FF D9 at: 187043 421532
```

</details>

- **Offset 149 là đầu ảnh JPEG (`FFD8`, start of image)**: dòng `stream` kết thúc bằng byte `0a` ở offset 148. Đoạn comment `FFFE` đầu tiên dài 36 byte, nên đoạn kế tiếp ở 151 + 2 + 36 = 189.
- **Đoạn comment thứ hai bắt đầu ở offset 189, trường độ dài ở offset 191-192**. File 1 đọc ra 371 (`0173`), file 2 đọc ra 383 (`017f`). Byte thấp `73` và `7f` chính là hai giá trị `163` và `177` hệ 8 ở dòng đầu của `cmp -l` (mục 8.1).
- **Bộ giải mã nhảy tới hai chỗ khác nhau trong phần đuôi chung:** 189 + 2 + 371 = 562 ở file 1, 189 + 2 + 383 = 574 ở file 2.
- **File 2 gặp `FFE0` ngay ở offset 574**, đoạn mở đầu một ảnh thật: ảnh thứ nhất bắt đầu ở đó. Cặp `FF D9` đầu tiên, ở offset 187043, là chỗ ảnh này kết thúc, nên file 2 hiển thị ảnh thứ nhất.
- **File 1 đi qua 13 đoạn comment liên tiếp**. Đoạn ở offset 562 dài 252 byte, phủ cả offset 574, và chuỗi comment phủ hết ảnh thứ nhất tới offset 187048. Đoạn đầu tiên không phải comment là `FFE0` ở offset 187049, đầu ảnh thứ hai, kết thúc ở cặp `FF D9` thứ hai, offset 421532. File 1 vì vậy hiển thị ảnh thứ hai.

### 8.3. Chaining value qua từng block

Từ đây, ký hiệu có dấu phẩy trên ($H'$, $W'$, $a'$) là giá trị khi băm `shattered-2.pdf`, ký hiệu không có dấu là khi băm `shattered-1.pdf`. Note so hai lần tính theo hai cách, tính riêng từng word:

- $\Delta X = X \oplus X'$ là hiệu XOR, cho biết bit nào lệch.
- $\delta X = X' - X \bmod 2^{32}$ là hiệu modulo, cho biết lệch bao nhiêu và theo dấu nào. Một bit lệch $j$ trong $\Delta X$ có thể là $+2^{j}$ hay $-2^{j}$ trong $\delta X$. Ví dụ $X$ = `00000000` và $X'$ = `00000010` cho $\Delta X$ = `00000010` và $\delta X = +2^{4}$. Đổi vai hai giá trị thì $\Delta X$ giữ nguyên, còn $\delta X = -2^{4}$ = `fffffff0`.

Feed-forward là phép cộng modulo $2^{32}$, nên hiệu modulo đi thẳng qua nó: $\delta H^{(i)} = \delta H^{(i-1)} + \delta v$, với $v$ là biến làm việc sau vòng 79 của block $i$.

Chương trình dưới đây băm hai file bằng thư viện và so hai lần tính ở từng block. Nó in số byte khác nhau trong mỗi block, số bit khác nhau của $H^{(i)}$ sau mỗi block, và các hiệu ở block 4 và block 5. Phần cuối output là số liệu theo từng vòng, dùng ở mục 8.5.

<details>
<summary>Code</summary>

```cpp
// Inside the SHAttered collision: hashes both PDFs and compares the two
// computations block by block (chaining value H(i) after block i, counted
// from 1) and, in blocks 4 and 5 where the files differ, round by round
// (state a..e and message word W[t]).
//   g++ -std=c++17 -O2 -Wall -Wextra shattered.cpp -o shattered
//   ./shattered shattered-1.pdf shattered-2.pdf
#include "code/sha1.hpp"
#include <bitset>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

using bytes = std::vector<std::uint8_t>;

struct trace {
    bytes data;
    std::vector<sha1::state> h;       // h[i - 1] = H(i)
    std::vector<sha1::state> v[2];    // a..e after every round of blocks 4 and 5
    std::vector<std::uint32_t> w[2];  // W[t] of blocks 4 and 5
};

static trace run(const char* path) {
    trace r;
    std::ifstream f(path, std::ios::binary);
    r.data.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    sha1 ctx;
    ctx.on_round = [&](int, const sha1::state& v, std::uint32_t w) {
        const std::size_t block = r.h.size() + 1;
        if (block == 4 || block == 5) {
            r.v[block - 4].push_back(v);
            r.w[block - 4].push_back(w);
        }
    };
    ctx.on_block = [&](std::uint64_t, const sha1::state& h) { r.h.push_back(h); };
    ctx.update(r.data.data(), r.data.size());
    ctx.finish();
    return r;
}

static int bits(std::uint32_t x) { return static_cast<int>(std::bitset<32>(x).count()); }

static int distance(const sha1::state& x, const sha1::state& y) {
    int n = 0;
    for (int i = 0; i < 5; ++i)
        n += bits(x[i] ^ y[i]);
    return n;
}

static void print_words(const char* name, const sha1::state& s) {
    std::printf("  %-22s:", name);
    for (std::uint32_t x : s)
        std::printf(" %08x", x);
    std::printf("\n");
}

static void print_rows(const char* name, const std::vector<int>& v) {
    for (std::size_t t = 0; t < v.size(); t += 20) {
        std::printf("  %s t=%2zu-%2zu:", name, t, t + 19);
        for (std::size_t i = t; i < t + 20; ++i)
            std::printf(" %2d", v[i]);
        std::printf("\n");
    }
}

int main(int argc, char** argv) {
    if (argc != 3)
        return 2;
    const trace x = run(argv[1]), y = run(argv[2]);
    std::printf("%zu bytes each, %zu blocks after padding\n", x.data.size(), x.h.size());

    std::printf("bytes that differ:");
    for (std::size_t b = 0; b * 64 < x.data.size(); ++b) {
        int n = 0;
        for (std::size_t i = b * 64; i < (b + 1) * 64 && i < x.data.size(); ++i)
            n += x.data[i] != y.data[i];
        if (n)
            std::printf("  block %zu: %d", b + 1, n);
    }

    std::printf("\nbits that differ in H(i):");
    int later = 0;
    for (std::size_t b = 0; b < x.h.size(); ++b) {
        if (b < 6)
            std::printf("  H(%zu): %d", b + 1, distance(x.h[b], y.h[b]));
        else
            later += distance(x.h[b], y.h[b]);
    }
    std::printf("  H(7)..H(%zu): %d\n", x.h.size(), later);

    sha1::state dx, din, dout, dsum;
    for (int i = 0; i < 5; ++i) {
        dx[i] = x.h[3][i] ^ y.h[3][i];
        din[i] = y.h[3][i] - x.h[3][i];
        dout[i] = y.v[1][79][i] - x.v[1][79][i];
        dsum[i] = y.h[4][i] - x.h[4][i];
    }
    std::printf("\n");
    print_words("H(4) xor H'(4)", dx);
    std::printf("block 5, per word mod 2^32:\n");
    print_words("H'(4) - H(4)", din);
    print_words("a..e' - a..e at t=79", dout);
    print_words("H'(5) - H(5)", dsum);

    bool same_dw = true, linear = true;
    const auto dw = [&](int t) { return x.w[0][t] ^ y.w[0][t]; };
    for (int t = 0; t < 80; ++t) {
        same_dw = same_dw && dw(t) == (x.w[1][t] ^ y.w[1][t]);
        if (t >= 16)
            linear = linear && dw(t) == sha1::rotl(dw(t - 3) ^ dw(t - 8) ^ dw(t - 14) ^ dw(t - 16), 1);
    }
    std::printf("\ndW = W xor W': same in blocks 4 and 5: %s\n", same_dw ? "yes" : "no");
    std::printf("dW[t] = ROTL1(dW[t-3] ^ dW[t-8] ^ dW[t-14] ^ dW[t-16]) for t >= 16: %s\n",
                linear ? "yes" : "no");
    std::printf("dW[0..15]:");
    for (int t = 0; t < 16; ++t)
        std::printf("%s %08x", t == 8 ? "\n          " : "", dw(t));
    std::printf("\n");

    std::printf("rounds where a..e xor a..e' is the same in blocks 4 and 5:");
    for (int t = 0, start = -1; t <= 80; ++t) {
        bool same = t < 80;
        for (int i = 0; same && i < 5; ++i)
            same = (x.v[0][t][i] ^ y.v[0][t][i]) == (x.v[1][t][i] ^ y.v[1][t][i]);
        if (same && start < 0)
            start = t;
        if (!same && start >= 0) {
            std::printf(start == t - 1 ? " %d" : " %d-%d", start, t - 1);
            start = -1;
        }
    }
    std::printf("\n");
    std::printf("a..e xor a..e' in both blocks, around the rounds where they differ:\n");
    for (int t : {11, 12, 13, 14, 15, 16, 18, 19, 20, 21, 22, 23, 24, 66, 67, 68, 69, 70, 71, 72,
                  73, 74, 75, 76, 77, 78, 79}) {
        for (int b = 0; b < 2; ++b) {
            std::printf(b == 0 ? "  t=%2d  block 4:" : "  block 5:", t);
            for (int i = 0; i < 5; ++i)
                std::printf(" %08x", x.v[b][t][i] ^ y.v[b][t][i]);
        }
        std::printf("\n");
    }

    std::printf("delta a = a' - a mod 2^32 after round t:\n");
    for (int t : {11, 12, 19, 67, 73, 78, 79})
        std::printf("  t=%2d  block 4: %08x  block 5: %08x\n", t, y.v[0][t][0] - x.v[0][t][0],
                    y.v[1][t][0] - x.v[1][t][0]);

    std::vector<int> nw, s4, s5;
    for (int t = 0; t < 80; ++t) {
        nw.push_back(bits(dw(t)));
        s4.push_back(distance(x.v[0][t], y.v[0][t]));
        s5.push_back(distance(x.v[1][t], y.v[1][t]));
    }
    std::printf("\nbits that differ in W[t]:\n");
    print_rows("dW     ", nw);
    std::printf("bits that differ in a..e after round t:\n");
    print_rows("block 4", s4);
    print_rows("block 5", s5);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra shattered.cpp -o shattered
./shattered shattered-1.pdf shattered-2.pdf
# -> 422435 bytes each, 6601 blocks after padding
# -> bytes that differ:  block 4: 31  block 5: 31
# -> bits that differ in H(i):  H(1): 0  H(2): 0  H(3): 0  H(4): 14  H(5): 0  H(6): 0  H(7)..H(6601): 0
# ->
# ->   H(4) xor H'(4)        : 00001e36 000001b0 00000000 00000002 80000000
# -> block 5, per word mod 2^32:
# ->   H'(4) - H(4)          : 00000df6 00000070 00000000 fffffffe 80000000
# ->   a..e' - a..e at t=79  : fffff20a ffffff90 00000000 00000002 80000000
# ->   H'(5) - H(5)          : 00000000 00000000 00000000 00000000 00000000
# ->
# -> dW = W xor W': same in blocks 4 and 5: yes
# -> dW[t] = ROTL1(dW[t-3] ^ dW[t-8] ^ dW[t-14] ^ dW[t-16]) for t >= 16: yes
# -> dW[0..15]: 0c000002 c0000010 b400001c 3c000004 bc00001a 20000010 2400001c ec000014
# ->            0c000002 c0000010 b400001c 2c000004 bc000018 b0000010 0000000c b8000010
# -> rounds where a..e xor a..e' is the same in blocks 4 and 5: 16-18 24-66 72
# -> a..e xor a..e' in both blocks, around the rounds where they differ:
# ->   t=11  block 4: 40000000 20000000 00000000 08000000 04000000  block 5: 00000000 20000000 00000000 50000000 44000008
# ->   t=12  block 4: 80000000 40000000 08000000 00000000 08000000  block 5: 80000000 00000000 08000000 00000000 50000000
# ->   t=13  block 4: 20000000 80000000 10000000 08000000 00000000  block 5: 20000000 80000000 00000000 08000000 00000000
# ->   t=14  block 4: 80000000 20000000 20000000 10000000 08000000  block 5: 80000000 20000000 20000000 00000000 08000000
# ->   t=15  block 4: c0000000 80000000 08000000 20000000 10000000  block 5: c0000000 80000000 08000000 20000000 00000000
# ->   t=16  block 4: 80000000 c0000000 20000000 08000000 20000000  block 5: 80000000 c0000000 20000000 08000000 20000000
# ->   t=18  block 4: 80000000 a0000000 20000000 30000000 20000000  block 5: 80000000 a0000000 20000000 30000000 20000000
# ->   t=19  block 4: 20000000 80000000 28000000 20000000 30000000  block 5: a0000000 80000000 28000000 20000000 30000000
# ->   t=20  block 4: 00000000 20000000 20000000 28000000 20000000  block 5: 00000000 a0000000 20000000 28000000 20000000
# ->   t=21  block 4: 20000000 00000000 08000000 20000000 28000000  block 5: 20000000 00000000 28000000 20000000 28000000
# ->   t=22  block 4: 80000000 20000000 00000000 08000000 20000000  block 5: 80000000 20000000 00000000 28000000 20000000
# ->   t=23  block 4: 60000000 80000000 08000000 00000000 08000000  block 5: 60000000 80000000 08000000 00000000 28000000
# ->   t=24  block 4: 00000000 60000000 20000000 08000000 00000000  block 5: 00000000 60000000 20000000 08000000 00000000
# ->   t=66  block 4: 00000000 00000000 00000000 00000000 00000000  block 5: 00000000 00000000 00000000 00000000 00000000
# ->   t=67  block 4: 00000003 00000000 00000000 00000000 00000000  block 5: 00000001 00000000 00000000 00000000 00000000
# ->   t=68  block 4: 00000000 00000003 00000000 00000000 00000000  block 5: 00000000 00000001 00000000 00000000 00000000
# ->   t=69  block 4: 00000000 00000000 c0000000 00000000 00000000  block 5: 00000000 00000000 40000000 00000000 00000000
# ->   t=70  block 4: 00000002 00000000 00000000 c0000000 00000000  block 5: 00000002 00000000 00000000 40000000 00000000
# ->   t=71  block 4: 00000001 00000002 00000000 00000000 c0000000  block 5: 00000001 00000002 00000000 00000000 40000000
# ->   t=72  block 4: 00000000 00000001 80000000 00000000 00000000  block 5: 00000000 00000001 80000000 00000000 00000000
# ->   t=73  block 4: 00000004 00000000 40000000 80000000 00000000  block 5: 0000000c 00000000 40000000 80000000 00000000
# ->   t=74  block 4: 00000002 00000004 00000000 40000000 80000000  block 5: 00000002 0000000c 00000000 40000000 80000000
# ->   t=75  block 4: 00000002 00000002 00000001 00000000 40000000  block 5: 00000002 00000002 00000003 00000000 40000000
# ->   t=76  block 4: 00000008 00000002 80000000 00000001 00000000  block 5: 00000008 00000002 80000000 00000003 00000000
# ->   t=77  block 4: 00000000 00000008 80000000 80000000 00000001  block 5: 00000000 00000008 80000000 80000000 00000003
# ->   t=78  block 4: 00000190 00000000 00000002 80000000 80000000  block 5: 00000390 00000000 00000002 80000000 80000000
# ->   t=79  block 4: 00001616 00000190 00000000 00000002 80000000  block 5: 0000367a 00000390 00000000 00000002 80000000
# -> delta a = a' - a mod 2^32 after round t:
# ->   t=11  block 4: c0000000  block 5: 00000000
# ->   t=12  block 4: 80000000  block 5: 80000000
# ->   t=19  block 4: 20000000  block 5: a0000000
# ->   t=67  block 4: 00000001  block 5: 00000001
# ->   t=73  block 4: fffffffc  block 5: 00000004
# ->   t=78  block 4: 00000070  block 5: ffffff90
# ->   t=79  block 4: 00000df6  block 5: fffff20a
# ->
# -> bits that differ in W[t]:
# ->   dW      t= 0-19:  3  3  7  5  8  2  5  7  3  3  7  4  7  4  2  5  3  5  3  4
# ->   dW      t=20-39:  7  4  4  4  5  2  3  5  4  2  0  0  1  1  1  0  2  1  1  2
# ->   dW      t=40-59:  2  3  2  3  3  1  1  2  1  1  1  1  1  1  1  0  2  2  0  1
# ->   dW      t=60-79:  1  0  0  0  0  0  0  1  1  1  2  3  3  3  4  5  5  5  3  2
# -> bits that differ in a..e after round t:
# ->   block 4 t= 0-19:  3 27 35 43 47 48 25 18 11  7  4  4  4  4  5  6  6  7  7  7
# ->   block 4 t=20-39:  5  5  4  5  4  4  4  4  2  2  2  1  0  1  1  2  2  3  2  3
# ->   block 4 t=40-59:  2  2  2  2  1  1  1  1  1  1  1  1  0  1  1  2  2  2  1  1
# ->   block 4 t=60-79:  0  0  0  0  0  0  0  2  2  2  3  4  2  3  4  4  4  4  6 11
# ->   block 5 t= 0-19: 26 36 42 58 54 45 38 35 17 13 10  6  4  3  4  5  6  7  7  8
# ->   block 5 t=20-39:  6  6  5  6  4  4  4  4  2  2  2  1  0  1  1  2  2  3  2  3
# ->   block 5 t=40-59:  2  2  2  2  1  1  1  1  1  1  1  1  0  1  1  2  2  2  1  1
# ->   block 5 t=60-79:  0  0  0  0  0  0  0  1  1  1  2  3  2  4  5  5  5  5  7 15
```

</details>

Hình dưới tóm phần đầu của output: hai file đi qua cùng một chuỗi block, và chaining value chỉ lệch nhau ở đúng một chỗ.

<p align="center">
  <img src="images/shattered_blocks.svg" alt="Hai file SHAttered theo từng block: block 1 tới 3 giống nhau, block 4 và 5 khác 31 byte mỗi block, phần còn lại giống nhau; H(4) lệch 14 bit, mọi chaining value khác trùng nhau">
</p>

- **Block 1 tới 3 giống nhau, nên $H^{(1)}, H^{(2)}, H^{(3)}$ trùng nhau**. Đây là prefix chung, gồm phần đầu file PDF.
- **Block 4 và block 5 là hai near-collision block (block gần va chạm)**. Mỗi block đưa hiệu chaining value từ một giá trị định trước sang một giá trị định trước khác: block 4 từ 0 sang $\delta = \delta H^{(4)}$, block 5 từ $\delta$ về 0. Block 4 khác 31 byte, và $\Delta H^{(4)}$ = `00001e36 000001b0 00000000 00000002 80000000` có đúng 14 bit 1.
- **Block 5 khác 31 byte, và $H^{(5)} = {H'}^{(5)}$**. Theo công thức trên, $\delta H^{(5)} = \delta H^{(4)} + \delta v$. $\delta H^{(4)}$ = `00000df6 00000070 00000000 fffffffe 80000000`. Hiệu modulo của biến làm việc sau vòng 79 ở block 5 là `fffff20a ffffff90 00000000 00000002 80000000`, đúng số đối của nó: `df6` + `fffff20a` = $2^{32}$, `70` + `ffffff90` = $2^{32}$. Tổng hai hiệu bằng 0 modulo $2^{32}$, nên $\delta H^{(5)} = 0$. Block 4 thì bắt đầu từ $\delta H^{(3)} = 0$, nên $\delta H^{(4)}$ chính là $\delta v$ của nó.
- **Từ block 6 tới block 6601 mọi chaining value trùng nhau**, vì hai file giống nhau từ offset 320 trở đi. 6601 block là 422435 byte cộng padding: $422435 = 64 \cdot 6600 + 35$, và 35 byte cuối cùng padding vừa một block.

Mỗi near-collision block khác đúng 31 byte vì $\Delta W_t$ ở $t = 0 \ldots 15$ chỉ chạm byte cao và byte thấp của mỗi word. Ví dụ $\Delta W_0$ = `0c000002` khác 0 ở byte cao (`0c`) và byte thấp (`02`), hai byte giữa bằng 0, nên $W_0$ của hai file khác nhau đúng 2 byte. 15 word đổi 2 byte, riêng $\Delta W_{14}$ = `0000000c` chỉ đổi 1 byte: 15 × 2 + 1 = 31. Hai block cộng lại là 62 byte, khớp `cmp`. Byte khác cuối cùng là byte cuối của block 5, offset 319.

### 8.4. Va chạm cục bộ

Một va chạm cục bộ (local collision) bắt đầu bằng một bit lệch ở một word $W_t$. Các bit lệch đặt sẵn ở năm word sau bù hết ảnh hưởng của nó, nên sau sáu vòng biến làm việc của hai lần tính lại trùng nhau (Stevens và Shumow 2017, mục 4.3). Chabaud và Joux (1998) dùng nó để tấn công SHA-0. Các bit bù suy ra thẳng từ công thức một vòng ở mục 6, với $j$ là vị trí bit và mọi vị trí tính modulo 32:

<div align="center">

| Vòng | Bit đổi trong $W$ | Lý do |
|:---|:---|:---|
| $t$ | $j$ | gây nhiễu: $a$ mới lệch ở bit $j$ |
| $t+1$ | $j+5$ | bù $\mathrm{ROTL}^{5}(a)$, nơi bit lệch đã dịch lên 5 bit |
| $t+2$ | $j$ | bù $f_{t+2}$, vì $a$ cũ vừa thành $b$ |
| $t+3$ | $j+30$ | bù $f_{t+3}$, vì $b$ xoay 30 bit thành $c$ |
| $t+4$ | $j+30$ | bù $f_{t+4}$, vì $c$ thành $d$ |
| $t+5$ | $j+30$ | bù $e$, vì $d$ thành $e$ và $e$ được cộng thẳng vào $T$ |

</div>

Một va chạm cục bộ chỉ thành công với một xác suất, vì phép cộng modulo $2^{32}$ có thể sinh carry, và Ch, Maj có thể không truyền bit lệch. Chương trình dưới đây đo xác suất đó. Với các biến làm việc và word ngẫu nhiên, nó chạy sáu vòng hai lần, có và không có sáu bit đổi trong bảng, rồi đếm số lần biến làm việc trùng lại sau vòng $t+5$.

<details>
<summary>Code</summary>

```cpp
// Probability that one SHA-1 local collision works: a bit j flipped in W[t],
// corrected by flips of bit j+5 in W[t+1], bit j in W[t+2] and bit j+30 in
// W[t+3], W[t+4], W[t+5]. For random working variables and random message
// words, runs rounds t..t+5 twice, with and without the six flips, and counts
// how often a..e agree again after round t+5. The number in brackets counts
// only the trials where a..e also differed in exactly one bit after each of
// rounds t..t+4, the path described in the note.
//   g++ -std=c++17 -O2 -Wall -Wextra localcoll.cpp -o localcoll && ./localcoll
#include "code/sha1.hpp"
#include <bitset>
#include <cstdio>
#include <random>

static void sha1_round(sha1::state& v, int t, std::uint32_t w) {
    auto& [a, b, c, d, e] = v;
    std::uint32_t f, k;
    if (t < 20) {
        f = (b & c) ^ (~b & d);
        k = 0x5A827999;
    } else if (t < 40) {
        f = b ^ c ^ d;
        k = 0x6ED9EBA1;
    } else if (t < 60) {
        f = (b & c) ^ (b & d) ^ (c & d);
        k = 0x8F1BBCDC;
    } else {
        f = b ^ c ^ d;
        k = 0xCA62C1D6;
    }
    const std::uint32_t temp = sha1::rotl(a, 5) + f + e + k + w;
    e = d;
    d = c;
    c = sha1::rotl(b, 30);
    b = a;
    a = temp;
}

static void measure(int t, int j, int trials, std::mt19937_64& rng) {
    const std::uint32_t bit = 1u << j;
    const std::uint32_t flips[6] = {bit, sha1::rotl(bit, 5), bit, sha1::rotl(bit, 30),
                                    sha1::rotl(bit, 30), sha1::rotl(bit, 30)};
    int ok = 0, single = 0;
    for (int n = 0; n < trials; ++n) {
        sha1::state v, v2;
        for (auto& x : v)
            x = static_cast<std::uint32_t>(rng());
        v2 = v;
        bool one_bit = true;
        for (int i = 0; i < 6; ++i) {
            const std::uint32_t w = static_cast<std::uint32_t>(rng());
            sha1_round(v, t + i, w);
            sha1_round(v2, t + i, w ^ flips[i]);
            std::size_t diff = 0;
            for (int q = 0; q < 5; ++q)
                diff += std::bitset<32>(v[q] ^ v2[q]).count();
            if (i < 5 && diff != 1)
                one_bit = false;
        }
        ok += v == v2;
        single += v == v2 && one_bit;
    }
    std::printf("  j=%d %6.2f%% (%.2f%%)", j, 100.0 * ok / trials, 100.0 * single / trials);
}

int main() {
    std::mt19937_64 rng(1);
    const int trials = 1000000;
    std::printf("local collision over rounds t..t+5, %d random trials each\n", trials);
    const struct { const char* name; int t; } segments[] = {{"Ch", 5}, {"Parity", 25}, {"Maj", 45}};
    for (const auto& s : segments) {
        std::printf("  %-6s rounds %2d-%2d:", s.name, s.t, s.t + 5);
        for (int j : {1, 4})
            measure(s.t, j, trials, rng);
        std::printf("\n");
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra localcoll.cpp -o localcoll && ./localcoll
# -> local collision over rounds t..t+5, 1000000 random trials each
# ->   Ch     rounds  5-10:  j=1   1.56% (1.56%)  j=4   0.27% (0.19%)
# ->   Parity rounds 25-30:  j=1  12.53% (12.53%)  j=4   1.67% (1.56%)
# ->   Maj    rounds 45-50:  j=1   1.57% (1.57%)  j=4   0.31% (0.20%)
```

</details>

Với $j = 1$, số đo khớp một phân tích đơn giản theo từng vòng:

- **Parity: 12.53%, gần $2^{-3}$ = 12.5%**. Ba vòng đầu mỗi vòng có một điều kiện xác suất 1/2. Ở vòng $t$, bit lệch của $W_t$ không được sinh carry, để $a$ chỉ lệch đúng bit $j$. Ở vòng $t+1$ và $t+2$, bit lệch đi vào phép cộng và bit bù của $W$ phải có dấu ngược nhau để triệt tiêu. Ba vòng sau, bit lệch ở bit $j + 30 = 31$, nơi carry rơi ra ngoài 32 bit, nên luôn triệt tiêu.
- **Ch và Maj: 1.56% và 1.57%, gần $2^{-6}$ = 1.5625%**. Hai hàm này còn phải truyền bit lệch ra đầu ra ở vòng $t+2$, $t+3$, $t+4$. Ví dụ Ch chỉ truyền bit lệch của $b$ khi bit tương ứng của $c$ và $d$ khác nhau. Mỗi lần như vậy có xác suất 1/2, thêm $2^{-3}$. Bit bù ở $W_{t+2}, W_{t+3}, W_{t+4}$ luôn được lật, nên nếu hàm không truyền bit lệch thì chính bit bù thành một bit lệch mới.
- **Với $j = 4$, bit $j+30$ là bit 2**, nên ba vòng cuối cũng phải tránh carry. Số trong ngoặc chỉ đếm những lần biến làm việc lệch đúng một bit sau mỗi vòng, đúng đường trong bảng. Theo số đó, xác suất giảm khoảng 8 lần: 12.53 / 1.56 = 8.0 với Parity, 1.56 / 0.19 = 8.2 với Ch, 1.57 / 0.20 = 7.9 với Maj, tức từ $2^{-3}$ xuống $2^{-6}$ và từ $2^{-6}$ xuống $2^{-9}$. Xác suất tổng giảm ít hơn, từ 5.1 tới 7.5 lần (1.57 / 0.31 và 12.53 / 1.67). Phần chênh là những lần carry lan sang nhiều bit rồi vẫn tự triệt tiêu, như 1.67% so với 1.56% ở Parity.

Đường khác biệt của SHAttered ghép nhiều va chạm cục bộ chồng lên nhau. Disturbance vector là dãy ghi mỗi va chạm cục bộ bắt đầu ở vòng nào và bit nào. Xác suất đi đúng cả đường là tích các xác suất trên, nên $\Delta W_t$ càng thưa thì tấn công càng rẻ.

### 8.5. Bên trong hai near-collision block

$\Delta W_t$ ở block 4 giống hệt ở block 5, theo dòng `same in blocks 4 and 5: yes`. Phép kéo dài ở mục 5 chỉ dùng XOR và xoay, nên hiệu XOR cũng tuân theo chính công thức kéo dài: $\Delta W_{16} \ldots \Delta W_{79}$ tính được từ $\Delta W_0 \ldots \Delta W_{15}$. Output xác nhận điều đó cho cả 64 word. Kẻ tấn công chỉ chọn 16 word hiệu đầu. Họ phải chọn sao cho 64 word hiệu sau đó thưa, vì mỗi bit khác ở $W_t$ là một chỗ biến làm việc có thể lệch thêm.

Hình dưới vẽ ba dãy số cuối của output: số bit khác nhau của $W_t$, và của biến làm việc $a \ldots e$ sau mỗi vòng ở block 4 và block 5. Hình cho thấy ba đoạn: lệch nhiều ở vòng 0-10, chỉ vài bit từ vòng 11, bằng 0 ở vòng 60-66. Ở đoạn giữa hai đường trùng nhau, nên chỉ thấy đường của block 5.

<p align="center">
  <img src="images/shattered_rounds.svg" alt="Số bit khác nhau theo từng vòng trong hai near-collision block của SHAttered: biến làm việc lệch tới 48 và 58 bit ở các vòng đầu, chỉ còn 0 tới 8 bit từ vòng 11, bằng 0 ở vòng 60 tới 66, rồi tăng lại ở 13 vòng cuối">
</p>

- **Vòng 0 tới 10 lệch nhiều**. Block 4 lệch tới 48 bit ở vòng 5, block 5 lệch tới 58 bit ở vòng 3 vì nó bắt đầu từ $H^{(4)}$ đã lệch. Ở đoạn này $\Delta W_t$ dày, 2 tới 8 bit mỗi word.
- **Từ vòng 11 tới vòng 59, biến làm việc chỉ lệch 0 tới 8 bit**. Cùng lúc đó $\Delta W_t$ thưa dần: tới vòng 29 còn 2 tới 7 bit mỗi word, từ vòng 30 chỉ còn 0 tới 3 bit.
- **Vòng 60 tới 66, biến làm việc của hai lần tính trùng nhau hoàn toàn**, và $\Delta W_{61} \ldots \Delta W_{66}$ bằng 0. Lab SHA-1DC ở mục 10.4 dựa vào đúng điểm này: nó lấy biến làm việc sau vòng 65, nơi hiệu bằng 0.
- **13 vòng cuối, $\Delta W_t$ khác 0 trở lại**. Biến làm việc lệch dần, lên 11 bit ở block 4 và 15 bit ở block 5 sau vòng 79. Ở block 4, phép cộng feed-forward biến 11 bit lệch đó thành 14 bit lệch của $H^{(4)}$: cộng $H^{(3)}$, giống nhau ở hai file, giữ nguyên hiệu modulo nhưng đổi carry, nên số bit XOR khác nhau đổi theo. Ở block 5, hiệu modulo cuối 80 vòng là số đối của $\delta H^{(4)}$, nên phép cộng triệt tiêu nó.

Hai block đi theo cùng một đường khác biệt (differential trail) ở đoạn giữa. Theo dòng `rounds where ... is the same`, $\Delta a \ldots \Delta e$ ở block 4 giống hệt ở block 5 trong vòng 16-18, 24-66 và 72. Hai block chỉ khác nhau ở 21 vòng 0-15 và 19-23, và 12 vòng 67-79 trừ vòng 72. Bảng tiếp theo trong output in $\Delta a \ldots \Delta e$ của cả hai block quanh những chỗ đó, và bảng cuối in hiệu modulo $\delta a$ ở vòng 11, 12, 19, 67, 73, 78 và 79. Hiệu XOR phụ thuộc cả hiệu modulo lẫn giá trị bit của biến làm việc. Cộng 1 vào một số có bit 0 bằng 1 và bit 1 bằng 0 thì sinh carry sang bit 1 (XOR là `3`), còn vào số có bit 0 bằng 0 thì không (XOR là `1`). Từ vòng 13 tới vòng 78, mỗi lần hai block lệch nhau đúng một bit, và bit đó đi qua các biến làm việc rồi ra ngoài:

- **Vòng 11-16:** sau vòng 11, block 4 còn $\delta a = -2^{30}$ (`c0000000`) từ trail phi tuyến, nên $\Delta a$ = `40000000`; block 5 có $\delta a = 0$. Ở vòng 12, lệch đó nằm ở $\Delta b$ (bit 30), và $\Delta e$ của hai block còn khác 3 bit (`08000000` so với `50000000`), phần đuôi của trail phi tuyến. Từ vòng 13 chỉ còn bit 30 của $b$: nó thành bit 28 ở $c$ sau phép xoay 30 bit (vòng 13), sang $d$ (vòng 14), sang $e$ (vòng 15), và ra ngoài ở vòng 16. Vì vậy vòng 16-18 trùng.
- **Vòng 19-24:** ở vòng 19, $\delta a$ của block 5 có thêm $2^{31}$ (`a0000000` so với `20000000`), nên $\Delta a$ có thêm bit 31. Ở bit 31, $+2^{31}$ và $-2^{31}$ trùng nhau modulo $2^{32}$, nên dấu không quan trọng. Bit đó sang $b$, thành bit 29 ở $c$, qua $d$, $e$, và ra ngoài ở vòng 24.
- **Vòng 67-72:** ở vòng 67, $\delta a = +1$ ở cả hai block, cùng dấu. Ở block 4, bit 0 của $a$ là 1 nên phép cộng sinh carry, và $\Delta a$ = `00000003`; ở block 5, $\Delta a$ = `00000001`. Bit lệch thêm (bit 1) sang $b$, thành bit 31 ở $c$ (`c0000000` so với `40000000`), qua $d$, $e$, và ra ngoài ở vòng 72.
- **Vòng 73-78:** ở vòng 73, hai block ngược dấu, $\delta a = -4$ (`fffffffc`) ở block 4 và $+4$ ở block 5. Ở block 5, $+4$ sinh carry sang bit 3, nên $\Delta a$ = `0000000c` so với `00000004` ở block 4. Bit 3 đó sang $b$, thành bit 1 ở $c$, qua $d$, $e$, và ra ngoài ở vòng 78. Cũng ở vòng 78, $\delta a$ của hai block là hai số đối nhau, `00000070` và `ffffff90`, và $\Delta a$ lệch nhau đúng bit 9 (`00000190` so với `00000390`).
- **Vòng 79:** $\delta a$ là `00000df6` ở block 4 và `fffff20a` ở block 5, lại là hai số đối nhau. Carry của hai phép cộng này khác nhau ở nhiều chỗ, nên $\Delta a$ lệch nhau 5 bit: `00001616` so với `0000367a`.

Bài báo "SHA-1 is a Shambles" của Leurent và Peyrin (2020; tấn công của bài này ở mục 9) tóm tắt cấu trúc này (Shambles mục 2.2.1). Sau khoảng 10 tới 15 vòng đầu, đường khác biệt là một chuỗi va chạm cục bộ (mục 8.4). Đoạn này được dựng trên mô hình coi phép cộng modulo và $f_t$ như XOR, nên gọi là trail tuyến tính. Cho 10 tới 15 vòng đầu, tấn công dùng trail phi tuyến, kỹ thuật do Wang và cộng sự đưa ra năm 2005. Trail phi tuyến nối hiệu đầu vào của block (0 ở block 4, $\delta$ ở block 5) với hiệu cố định nơi trail tuyến tính bắt đầu.

Hai block dùng chung trail tuyến tính vì feed-forward. Block 4 ra hiệu $\delta$ sau 80 vòng, và feed-forward giữ nguyên hiệu đó trong $H^{(4)}$ vì hai file có cùng $H^{(3)}$. Muốn $\delta H^{(5)} = 0$, 80 vòng của block 5 phải ra đúng $-\delta$. Shambles mục 2.2.1 gọi việc này là dùng lại trail với dấu đảo ngược. Output ở mục 8.3 xác nhận điểm cuối: hiệu modulo sau vòng 79 của block 5 đúng bằng $-\delta H^{(4)}$. Dấu đảo ngược là yêu cầu ở điểm cuối, không phải ở mọi vòng: ở vòng 67, $\delta a = +1$ ở cả hai block.

### 8.6. Chi phí

Theo phần tóm tắt của bài báo SHAttered, va chạm này tốn tương đương $2^{63.1}$ lần gọi hàm nén SHA-1, và đã chạy khoảng 6500 năm CPU cộng 100 năm GPU. Tấn công đó vẫn nhanh hơn thử ngẫu nhiên hơn 100000 lần: $2^{80 - 63.1} = 2^{16.9} \approx 122000$. Bài báo Shambles đếm theo đơn vị khác: số lần tính SHA-1 tương đương trên GPU GTX 970 (Table 1 của bài báo). Theo đơn vị đó, cùng tấn công SHAttered tốn $2^{64.7}$ (mục 9).

## 9. Chosen-prefix collision

Va chạm chosen-prefix mạnh hơn: kẻ tấn công cho trước hai prefix bất kỳ $P$ và $P'$, rồi tìm hai phần nối $S$ và $S'$ sao cho $H(P \,\|\, S) = H(P' \,\|\, S')$. Hai prefix có thể là hai chứng chỉ với hai tên khác nhau, hay hai khóa với hai danh tính khác nhau.

Tháng 1 năm 2020, Leurent và Peyrin công bố "SHA-1 is a Shambles", va chạm chosen-prefix đầu tiên của SHA-1. Bài báo tính chi phí bằng số lần tính SHA-1 tương đương trên GPU GTX 970 (phần tóm tắt và Table 1). Theo đơn vị đó, va chạm cùng prefix của SHAttered tốn $2^{64.7}$, và họ hạ nó xuống $2^{61.2}$. Va chạm chosen-prefix giảm từ $2^{67.1}$, ước tính trong bài trước của chính họ (EUROCRYPT 2019), xuống $2^{63.4}$, khoảng bốn lần va chạm cùng prefix (Shambles mục 5.1). Với GPU thuê giá rẻ, $2^{61.2}$ và $2^{63.4}$ tương ứng 11000 USD và 45000 USD (phần tóm tắt). Lần chạy thật dùng 900 GPU Nvidia GTX 1060 trong hai tháng và tốn 75600 USD. Bài báo giải thích con số đó bằng giá thuê thương lượng cao hơn giá lúc công bố và thời gian cụm máy chạy không tải (Shambles mục 5.2).

Thư mục test của sha1collisiondetection có 640 byte đầu của hai khóa PGP trong bài báo. Chương trình dưới đây so hai file theo từng block, như ở mục 8.3. Lệnh `xxd` in block đầu của mỗi file.

<details>
<summary>Code</summary>

```cpp
// Inside the SHA-1 chosen-prefix collision of "SHA-1 is a Shambles": for
// each 64-byte block i of the two files (counted from 1), the bytes that
// differ and the bits that differ in the chaining value H(i) after it.
//   g++ -std=c++17 -O2 -Wall -Wextra shambles.cpp -o shambles
//   ./shambles sha-mbles-1.bin sha-mbles-2.bin
#include "code/sha1.hpp"
#include <bitset>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

using bytes = std::vector<std::uint8_t>;

static std::vector<sha1::state> chain(const bytes& data) {
    std::vector<sha1::state> h;
    sha1 ctx;
    ctx.on_block = [&](std::uint64_t, const sha1::state& s) { h.push_back(s); };
    ctx.update(data.data(), data.size());
    ctx.finish();
    return h;
}

static bytes load(const char* path) {
    std::ifstream f(path, std::ios::binary);
    return bytes(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

int main(int argc, char** argv) {
    if (argc != 3)
        return 2;
    const bytes x = load(argv[1]), y = load(argv[2]);
    const auto hx = chain(x), hy = chain(y);
    std::printf("%zu bytes each, %zu blocks after padding\n", x.size(), hx.size());
    for (const bytes* d : {&x, &y}) {
        std::printf("first 11 bytes:");
        for (int i = 0; i < 11; ++i)
            std::printf(" %02x", (*d)[i]);
        std::printf("\n");
    }
    for (std::size_t b = 0; b < hx.size(); ++b) {
        int db = 0, dh = 0;
        for (std::size_t i = b * 64; i < (b + 1) * 64 && i < x.size(); ++i)
            db += x[i] != y[i];
        for (int i = 0; i < 5; ++i)
            dh += static_cast<int>(std::bitset<32>(hx[b][i] ^ hy[b][i]).count());
        std::printf("block %2zu: %2d bytes differ, H(%zu) differs in %3d bits\n", b + 1, db, b + 1, dh);
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://raw.githubusercontent.com/cr-marcstevens/sha1collisiondetection/a06f1adbe5522f3c939cd6a3f13d5ec7f4c1a988/test/sha-mbles-1.bin
curl -s -O https://raw.githubusercontent.com/cr-marcstevens/sha1collisiondetection/a06f1adbe5522f3c939cd6a3f13d5ec7f4c1a988/test/sha-mbles-2.bin
g++ -std=c++17 -O2 -Wall -Wextra shambles.cpp -o shambles
./shambles sha-mbles-1.bin sha-mbles-2.bin
# -> 640 bytes each, 11 blocks after padding
# -> first 11 bytes: 99 04 0d 04 7f e8 17 80 01 20 00
# -> first 11 bytes: 99 03 0d 04 7f e8 17 80 01 18 00
# -> block  1: 52 bytes differ, H(1) differs in  19 bits
# -> block  2: 31 bytes differ, H(2) differs in  27 bits
# -> block  3: 31 bytes differ, H(3) differs in  14 bits
# -> block  4: 31 bytes differ, H(4) differs in  30 bits
# -> block  5: 31 bytes differ, H(5) differs in  34 bits
# -> block  6: 31 bytes differ, H(6) differs in  28 bits
# -> block  7: 31 bytes differ, H(7) differs in  15 bits
# -> block  8: 31 bytes differ, H(8) differs in  15 bits
# -> block  9: 31 bytes differ, H(9) differs in  14 bits
# -> block 10: 31 bytes differ, H(10) differs in   0 bits
# -> block 11:  0 bytes differ, H(11) differs in   0 bits
xxd -l 64 sha-mbles-1.bin
# -> 00000000: 9904 0d04 7fe8 1780 0120 00ff 4b65 7920  ......... ..Key
# -> 00000010: 6973 2070 6172 7420 6f66 2061 2063 6f6c  is part of a col
# -> 00000020: 6c69 7369 6f6e 2120 4974 2773 2061 2074  lision! It's a t
# -> 00000030: 7261 7021 79c6 1af0 afcc 0545 15d9 274e  rap!y......E..'N
xxd -l 64 sha-mbles-2.bin
# -> 00000000: 9903 0d04 7fe8 1780 0118 00ff 5072 6163  ............Prac
# -> 00000010: 7469 6361 6c20 5348 412d 3120 6368 6f73  tical SHA-1 chos
# -> 00000020: 656e 2d70 7265 6669 7820 636f 6c6c 6973  en-prefix collis
# -> 00000030: 696f 6e21 1d27 6c6b a661 e104 0e1f 7d76  ion!.'lk.a....}v
sha1sum sha-mbles-1.bin sha-mbles-2.bin
# -> 8ac60ba76f1999a1ab70223f225aefdc78d4ddc0  sha-mbles-1.bin
# -> 8ac60ba76f1999a1ab70223f225aefdc78d4ddc0  sha-mbles-2.bin
sha256sum sha-mbles-1.bin sha-mbles-2.bin
# -> 3ead211681cec93d265c8ac123dd062e105408cebf82fa6e2b126f4f40bcb88c  sha-mbles-1.bin
# -> 208feafe1c6a95c73f662514ac48761f25e1f3b74922521a98d9ce287f4a2197  sha-mbles-2.bin
```

</details>

Tấn công có hai giai đoạn. Giai đoạn birthday chọn phần cuối block 1 tới khi hiệu chaining value rơi vào một tập hiệu xử lý được. Sau đó mỗi near-collision block xóa bớt hiệu, tới block 10 thì bằng 0. Chữ ASCII và mọi block va chạm đều nằm trong modulus $n$ của khóa RSA. Phần còn lại của $n$ được chọn để biết trước thừa số, nên mỗi file vẫn là một khóa đúng cú pháp (Shambles mục 6.1).

Block 1 của hai file là đầu một gói public key OpenPGP. Các trường đọc theo RFC 4880 mục 3.2, 4.2, 4.2.1, 4.3, 5.5.2 và 9.1:

<div align="center">

| Offset | File 1 / file 2 | Ý nghĩa |
|---:|:---|:---|
| 0 | `99` | header gói kiểu cũ: tag 6 (public key), trường độ dài 2 byte |
| 1-2 | `040d` / `030d` | độ dài gói: 1037 / 781 byte |
| 3 | `04` | phiên bản 4 |
| 4-7 | `7fe81780` | thời điểm tạo khóa: 2038-01-01 00:00:00 UTC |
| 8 | `01` | thuật toán RSA |
| 9-10 | `2000` / `1800` | số bit của modulus $n$: 8192 / 6144 |
| 11 | `ff` | byte đầu của $n$ |
| 12-51 | 40 byte chữ ASCII, vẫn thuộc $n$ | `Key is part of a collision! It's a trap!` / `Practical SHA-1 chosen-prefix collision!` |
| 52-63 | 12 byte | phần còn trống của block 1 |

</div>

- **Hai prefix khác nhau ngay từ offset 1**. Bài báo dựng khóa A với modulus 8192 bit và khóa B với modulus 6144 bit, đúng hai prefix này (Shambles mục 6.1). 52 byte khác nhau trong block 1 gồm 2 byte ở offset 1 và 9, 38 trong 40 byte chữ (offset 30 và 51 trùng tình cờ: cùng `o`, cùng `!`), và cả 12 byte cuối.
- **12 byte cuối là chỗ của giai đoạn birthday**. Bài báo ghi tấn công dùng một block không đầy cho giai đoạn này (Shambles mục 1.1). Tấn công thử nhiều giá trị cho phần còn trống ở cả hai file, tới khi hiệu modulo $\delta H^{(1)}$ rơi vào một tập $S$ định trước: các hiệu mà một chuỗi near-collision block xóa dần được. Theo nghịch lý ngày sinh (mục 2.1), việc này tốn cỡ $\sqrt{\pi \cdot 2^{n} / \lvert S \rvert}$ lần tính, với $n = 160$ (Shambles mục 2.2.3). Công thức này đếm số lần thử kỳ vọng, còn mục 2.1 dùng trung vị. Nó chỉ tính các cặp gồm một giá trị của mỗi file, và một cặp trúng khi hiệu rơi vào $S$, tức với xác suất $\lvert S \rvert / 2^{n}$. Các hiệu trong $S$ chỉ khác 0 trên 64 vị trí bit, nên thực chất đây là tìm va chạm trên 96 bit còn lại (Shambles mục 4.1). Sau block 1, $H^{(1)}$ chỉ còn lệch 19 bit.
- **Block 2 tới 10 là 9 near-collision block, mỗi block khác 31 byte** như hai block của SHAttered. Số bit lệch của $H^{(i)}$ không giảm đều, mà dao động từ 14 tới 34 bit. Mỗi block đưa hiệu sang một hiệu khác trong tập đã tính trước, và block 10 đưa nó về 0.
- **Block 11 là block padding**, giống nhau ở hai file vì hai file cùng dài 640 byte.

Chosen-prefix collision phá được chữ ký trên chứng chỉ. Kẻ tấn công nhờ CA ký một chứng chỉ có prefix mà CA chấp nhận. Chữ ký đó cũng hợp lệ cho chứng chỉ thứ hai có prefix do kẻ tấn công chọn, chẳng hạn một chứng chỉ CA. Điều kiện là mọi byte CA tự điền trước các block va chạm, như serial và thời hạn, phải đoán được trước khi tính va chạm. Stevens và cộng sự đoán được chúng (phần tóm tắt bài CRYPTO 2009), và serial không đoán được thì chặn được tấn công chosen-prefix (Shambles mục 7.2). Với MD5, Stevens và cộng sự đã làm đúng điều này: từ một chứng chỉ website do một CA thương mại ký, họ tạo được một chứng chỉ CA giả (phần tóm tắt bài CRYPTO 2009). Với SHA-1, Leurent và Peyrin chuyển được chữ ký chứng nhận khóa PGP từ khóa này sang khóa kia (CVE-2019-14855). OpenSSL 3.0 lấy luôn con số $2^{63.4}$ của bài báo làm độ an toàn của chữ ký SHA-1 (mục 10.2).

## 10. SHA-1 trong TLS và Git

Mục này dùng khái niệm độ an toàn $s$ bit: phá cơ chế cần cỡ $2^{s}$ phép tính. Một hàm băm $n$ bit chưa bị phá cho chữ ký có độ an toàn $n/2$ bit, đúng birthday bound ở mục 2. Chữ ký SHA-1 chỉ còn độ an toàn cỡ 63 bit, vì chosen-prefix collision tốn $2^{63.4}$ (mục 9). OpenSSL đặt ngưỡng theo security level, mức 0 tới 5: level 1 tới 5 đòi tối thiểu 80, 112, 128, 192 và 256 bit, còn level 0 không đòi gì (trang man `SSL_CTX_set_security_level(3)`).

### 10.1. Chữ ký SHA-1 trong TLS

**TLS 1.3**. Danh sách SignatureScheme của TLS 1.3 vẫn có `rsa_pkcs1_sha1` (`0x0201`) và `ecdsa_sha1` (`0x0203`), ở nhóm "Legacy algorithms" (RFC 8446 mục 4.2.3). Hai mã này chỉ dùng cho chữ ký nằm trong chứng chỉ, không bao giờ cho chữ ký trên thông điệp handshake như CertificateVerify. Client liệt kê các thuật toán ký nó nhận cho chứng chỉ trong extension `signature_algorithms_cert`, hay trong `signature_algorithms` khi không có extension kia ([client-hello.md](../../../../network/application/tls/message/client-hello/client-hello.md) mục 4.4). Server phải gửi chuỗi chứng chỉ ký bằng các thuật toán đó nếu có thể (RFC 8446 mục 4.4.2.2). Client đưa hai mã SHA-1 thì phải xếp chúng cuối danh sách, và server TLS 1.3 không được gửi chứng chỉ ký bằng SHA-1 nếu còn dựng được chuỗi khác (RFC 8446 mục 4.2.3). OpenSSL 3.0.2 chỉ xét chữ ký trong chứng chỉ khi client gửi `signature_algorithms_cert`. Khi đó chứng chỉ có chữ ký không khớp danh sách bị bỏ ([t1_lib.c dòng 3076-3098](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L3076-L3098)), và không còn chứng chỉ nào thì server gửi `handshake_failure` ([authentication.md](../../../../network/application/tls/message/authentication/authentication.md) mục 3.4). Thiếu extension đó, OpenSSL nhận mọi chứng chỉ có khóa dùng được, kể cả chứng chỉ ký bằng SHA-1 ([dòng 3099-3103](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L3099-L3103)). Client OpenSSL 3.0.2 cũng không gửi extension này (client-hello.md mục 4.4). Chữ ký trên chứng chỉ tự ký hay trên trust anchor không bị xét, vì chuỗi chứng chỉ bắt đầu từ đó (RFC 8446 mục 4.2.3 và 4.4.2.2). Về cách CertificateVerify ký lên bản băm transcript, xem authentication.md mục 3.

**TLS 1.2**. Khi client không gửi `signature_algorithms`, RFC 5246 mục 7.4.1.4.1 cho server dùng mặc định cặp `{sha1, rsa}` với các trao đổi khóa RSA. RFC 9155 (2021) bắt client luôn gửi extension này, và cấm đưa MD5 hay SHA-1 vào đó (RFC 9155 mục 2). Server không được ký ServerKeyExchange bằng SHA-1, và client nhận ServerKeyExchange ký bằng SHA-1 thì phải ngắt kết nối với alert `illegal_parameter` (RFC 9155 mục 4). Server nhận CertificateVerify ký bằng SHA-1 cũng phải ngắt kết nối như vậy (RFC 9155 mục 5). ServerKeyExchange ở [message.md](../../../../network/application/tls/message/message.md) mục 8.1, alert ở message.md mục 7. Chữ ký RSA của TLS 1.0 và 1.1 ký lên một cấu trúc 36 byte ghép digest MD5 và digest SHA-1 (RFC 4346 mục 4.7).

Chữ ký trên handshake cũng cần kháng va chạm. Người ta từng cho rằng chúng chỉ cần kháng tiền ảnh thứ hai, vì transcript chứa random của cả hai bên. Bhargavan và Leurent (NDSS 2016) bác lập luận đó bằng transcript collision. Kẻ đứng giữa dựng hai transcript khác nhau có cùng bản băm transcript (transcript hash), mỗi cái thuộc một kết nối, để chuyển chữ ký từ kết nối này sang kết nối kia. Họ làm thật tấn công này với xác thực client của TLS 1.2, dưới tên SLOTH (phần tóm tắt bài báo), và RFC 9155 mục 1 dẫn công trình này làm lý do cấm. Với SHA-1, tấn công này còn xa thực tế, vì va chạm phải tìm xong trong thời gian chờ của handshake (Shambles mục 7.3).

OpenSSL áp các quy tắc này qua security level, không qua một danh sách cấm riêng. Hàm `sigalg_security_bits()` tính một SignatureScheme dùng SHA-1 là 64 bit, dưới mức 80 bit của level 1 ([t1_lib.c dòng 1414-1438](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1414-L1438)). Lab dưới đây dựng một server có chứng chỉ ký bằng SHA-256, ở level mặc định 2 (cổng 18444) và ở level 0 (cổng 18445). Client chỉ đề nghị `RSA+SHA1` cho chữ ký handshake, qua bốn trường hợp. Trường hợp thứ năm chen một relay nhỏ giữa client mặc định và server ở level 0. Relay đổi mọi entry của `signature_algorithms` trong ClientHello thành `0x0201` (`rsa_pkcs1_sha1`), nên server tin rằng client chỉ nhận SHA-1 và ký ServerKeyExchange bằng SHA-1. Trường hợp thứ sáu dùng relay thứ hai với một client ở level 0 chỉ đề nghị `RSA+SHA256`. Mã nguồn relay ở khối Code dưới đây.

<details>
<summary>Code</summary>

```cpp
// A one-connection TCP relay that rewrites the ClientHello: every entry of
// the signature_algorithms extension (type 0x000d) becomes 0x0201,
// rsa_pkcs1_sha1. Lengths do not change. Everything else is copied as is,
// in both directions.
//   g++ -std=c++17 -O2 -Wall -Wextra relay.cpp -o relay
//   ./relay 18446 18445    (listen on 18446, forward to 127.0.0.1:18445)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <vector>

using bytes = std::vector<unsigned char>;

static unsigned get16(const bytes& b, std::size_t i) { return b[i] << 8 | b[i + 1]; }

// b holds one TLS record with a ClientHello. Returns the entries rewritten.
static int rewrite_sigalgs(bytes& b) {
    std::size_t i = 5 + 4 + 2 + 32;     // record header, handshake header, version, random
    i += 1 + b[i];                      // session_id
    i += 2 + get16(b, i);               // cipher_suites
    i += 1 + b[i];                      // compression_methods
    const std::size_t end = i + 2 + get16(b, i);
    int n = 0;
    for (i += 2; i + 4 <= end; i += 4 + get16(b, i + 2)) {
        if (get16(b, i) != 0x000d)
            continue;
        const std::size_t list = i + 4, len = get16(b, list);
        for (std::size_t j = list + 2; j < list + 2 + len; j += 2, ++n) {
            b[j] = 0x02;
            b[j + 1] = 0x01;
        }
    }
    return n;
}

int main(int argc, char** argv) {
    if (argc != 3)
        return 2;
    const int lsock = socket(AF_INET, SOCK_STREAM, 0), on = 1;
    setsockopt(lsock, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(std::atoi(argv[1]));
    if (bind(lsock, (sockaddr*)&a, sizeof a) != 0 || listen(lsock, 1) != 0)
        return 1;
    const int client = accept(lsock, nullptr, nullptr);
    const int server = socket(AF_INET, SOCK_STREAM, 0);
    a.sin_port = htons(std::atoi(argv[2]));
    if (connect(server, (sockaddr*)&a, sizeof a) != 0)
        return 1;

    bytes hello;                        // read the first record completely
    unsigned char buf[16384];
    while (hello.size() < 5 || hello.size() < 5 + get16(hello, 3)) {
        const ssize_t n = read(client, buf, sizeof buf);
        if (n <= 0)
            return 1;
        hello.insert(hello.end(), buf, buf + n);
    }
    std::fprintf(stderr, "relay: %d signature_algorithms entries set to 0x0201\n", rewrite_sigalgs(hello));
    if (write(server, hello.data(), hello.size()) < 0)
        return 1;

    pollfd p[2] = {{client, POLLIN, 0}, {server, POLLIN, 0}};
    while (poll(p, 2, -1) > 0) {
        for (int k = 0; k < 2; ++k) {
            if (!(p[k].revents & (POLLIN | POLLHUP)))
                continue;
            const ssize_t n = read(p[k].fd, buf, sizeof buf);
            if (n <= 0 || write(p[1 - k].fd, buf, n) < 0)
                return 0;
        }
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
openssl req -x509 -newkey rsa:2048 -nodes -keyout ca.key -out ca.pem -subj "/CN=Lab Root CA" -days 30 -sha256 2>/dev/null
openssl req -newkey rsa:2048 -nodes -keyout srv.key -out srv.csr -subj "/CN=server.lab" 2>/dev/null
printf 'subjectAltName=DNS:server.lab\n' > san.ext
openssl x509 -req -in srv.csr -CA ca.pem -CAkey ca.key -CAcreateserial -sha256 -days 30 -extfile san.ext -out srv.pem 2>/dev/null
openssl s_server -accept 127.0.0.1:18444 -cert srv.pem -key srv.key -www > level2.log 2>&1 &
openssl s_server -accept 127.0.0.1:18445 -cert srv.pem -key srv.key -cipher DEFAULT@SECLEVEL=0 -www > level0.log 2>&1 &
sleep 1
openssl ciphers -v -tls1_2 DEFAULT | awk '{print $4}' | sort | uniq -c
# ->       3 Au=any
# ->       7 Au=ECDSA
# ->      19 Au=PSK
# ->      29 Au=RSA
# ->       2 Au=SRP
openssl ciphers -s -v -tls1_2 DEFAULT | awk '{print $4}' | sort | uniq -c
# ->       7 Au=ECDSA
# ->      20 Au=RSA
echo | openssl s_client -connect 127.0.0.1:18444 -tls1_2 -sigalgs RSA+SHA1 2>&1 | grep -o 'error:.*' | head -1
# -> error:0A0000B5:SSL routines:ssl_cipher_list_to_bytes:no ciphers available:../ssl/statem/statem_clnt.c:3737:No ciphers enabled for max supported SSL/TLS version
echo | openssl s_client -connect 127.0.0.1:18444 -tls1_2 -sigalgs RSA+SHA1 -cipher DEFAULT@SECLEVEL=0 2>&1 | grep -o 'error:.*alert.*'
# -> error:0A000410:SSL routines:ssl3_read_bytes:sslv3 alert handshake failure:../ssl/record/rec_layer_s3.c:1593:SSL alert number 40
grep -o 'error:.*no shared.*' level2.log
# -> error:0A000178:SSL routines:tls1_set_server_sigalgs:no shared signature algorithms:../ssl/t1_lib.c:1714:
echo | openssl s_client -connect 127.0.0.1:18445 -CAfile ca.pem -tls1_2 -sigalgs RSA+SHA1 -cipher DEFAULT@SECLEVEL=0 -trace > case3.txt 2>&1; echo "s_client exit $?"
# -> s_client exit 0
grep -o -E 'Signature Algorithm: rsa_pkcs1.*|^Peer signing.*' case3.txt
# -> Signature Algorithm: rsa_pkcs1_sha1 (0x0201)
# -> Peer signing digest: SHA1
echo | openssl s_client -connect 127.0.0.1:18445 -tls1_3 -sigalgs RSA+SHA1 -cipher DEFAULT@SECLEVEL=0 2>&1 | grep -o 'error:.*' | head -1
# -> error:0A000076:SSL routines:tls12_copy_sigalgs:no suitable signature algorithm:../ssl/t1_lib.c:2168:
g++ -std=c++17 -O2 -Wall -Wextra relay.cpp -o relay
./relay 18446 18445 2> relay1.log &
./relay 18447 18445 2> relay2.log &
sleep 1
echo | openssl s_client -connect 127.0.0.1:18446 -tls1_2 -trace 2>&1 | grep -o -E 'Signature Algorithm: rsa_pkcs1.*|description=.*|tls12_check_peer_sigalg:.*'
# -> tls12_check_peer_sigalg:wrong signature type:../ssl/t1_lib.c:1567:
# -> Signature Algorithm: rsa_pkcs1_sha1 (0x0201)
# -> description=handshake failure(40)
grep -o 'alert handshake failure.*' level0.log
# -> alert handshake failure:../ssl/record/rec_layer_s3.c:1593:SSL alert number 40
echo | openssl s_client -connect 127.0.0.1:18447 -tls1_2 -sigalgs RSA+SHA256 -cipher DEFAULT@SECLEVEL=0 > case6.txt 2>&1; echo "s_client exit $?"
# -> s_client exit 1
grep -o -E '^Peer signing.*|sslv3 alert.*' case6.txt
# -> sslv3 alert bad record mac:../ssl/record/rec_layer_s3.c:1593:SSL alert number 20
# -> Peer signing digest: SHA1
grep -o 'decryption failed.*' level0.log
# -> decryption failed or bad record mac:../ssl/record/ssl3_record.c:613:
cat relay1.log relay2.log
# -> relay: 20 signature_algorithms entries set to 0x0201
# -> relay: 1 signature_algorithms entries set to 0x0201
kill $(jobs -pr)
```

</details>

- **Client ở level 2 không gửi ClientHello**. `ssl_set_sig_mask()` bắt đầu bằng việc tắt xác thực RSA, DSA và ECDSA, rồi chỉ bật lại loại nào có một thuật toán ký vượt security level ([t1_lib.c dòng 2114-2141](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L2114-L2141)). `RSA+SHA1` chỉ được 64 bit, dưới 112 bit của level 2, nên không loại xác thực nào được bật lại. Danh sách `DEFAULT` còn 19 suite PSK và 2 suite SRP, nhưng client tắt chúng vì không có PSK callback hay SRP, không phải vì thuật toán ký ([t1_lib.c dòng 1609-1621](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1609-L1621)). Hai lệnh `openssl ciphers` đầu tiên đếm điều đó: không có `-s` thì có Au=PSK và Au=SRP, có `-s` (chỉ suite client dùng được) thì chỉ còn RSA và ECDSA. Mọi suite còn lại đều cần xác thực RSA hay ECDSA, nên client báo `no ciphers available`.
- **Client hạ xuống level 0, server vẫn ở level 2: server gửi alert 40 (`handshake_failure`)**. Server không tìm được thuật toán ký chung, đúng lỗi `no shared signature algorithms` trong log của nó ([t1_lib.c dòng 1713-1715](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1713-L1715)).
- **Hai bên cùng level 0: handshake thành công**, và `s_client` thoát với mã 0. `-trace` cho thấy ServerKeyExchange mang mã `rsa_pkcs1_sha1 (0x0201)`, và `Peer signing digest: SHA1` xác nhận client đã nhận chữ ký RSA với SHA-1 đó. RFC 9155 cấm điều này. OpenSSL chỉ áp lệnh cấm qua security level, nên ở level 0 nó vẫn chấp nhận.
- **Với TLS 1.3, client không đề nghị SHA-1 dù ở level 0**. Client chỉ cho TLS 1.3 thì bỏ mọi thuật toán ký dùng SHA-1, MD5 hay SHA-224 ([t1_lib.c dòng 2051-2055](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L2051-L2055)). Danh sách thành rỗng, nên nó báo `no suitable signature algorithm` ([dòng 2160-2168](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L2160-L2168)) và không gửi gì.

Hai trường hợp cuối kiểm bước của bên nhận. RFC 9155 mục 4 bắt client gửi alert `illegal_parameter` (47) khi nhận ServerKeyExchange ký bằng SHA-1. Phần output sau lệnh `g++` cho thấy OpenSSL làm khác:

- **Relay thứ nhất đổi 20 entry, relay thứ hai đổi 1 entry**, theo hai dòng `relay:` cuối. Với client mặc định, `-trace` cho thấy ServerKeyExchange ký bằng `rsa_pkcs1_sha1 (0x0201)`.
- **Client mặc định gửi alert 40 (`handshake_failure`), không phải 47**. Hàm `tls12_check_peer_sigalg()` kiểm chữ ký của ServerKeyExchange ([statem_clnt.c dòng 2243](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L2243)). Thuật toán không có trong danh sách client gửi thường bị từ chối, nhưng SHA-1 được cho qua khi không bật strict mode ([t1_lib.c dòng 1546-1551](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1546-L1551)). Sau đó security level loại nó với `SSL_AD_HANDSHAKE_FAILURE` và lỗi `wrong signature type` ([dòng 1562-1569](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1562-L1569)). Log của server thấy đúng alert 40.
- **Ở level 0, client nhận chữ ký SHA-1 mà nó không đề nghị**. Client thứ hai chỉ gửi `RSA+SHA256`, nhưng vẫn in `Peer signing digest: SHA1`. `s_client` in dòng này từ thuật toán ký mà `tls12_check_peer_sigalg()` chỉ lưu lại khi mọi bước kiểm đã qua ([t1_lib.c dòng 1570-1571](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1570-L1571), [s_cb.c dòng 307-308](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/lib/s_cb.c#L307-L308)). SHA-1 qua bước kiểm danh sách nhờ ngoại lệ ở dòng 1546-1551, rồi qua security level vì level 0 không đòi gì.
- **Kết nối thứ sáu vẫn hỏng, nhưng ở bước sau và vì lý do khác**: `s_client` thoát với mã 1. Relay đã đổi ClientHello, nên client và server băm hai transcript khác nhau. Với extended master secret, khóa của kết nối dẫn ra từ bản băm đó ([message.md](../../../../network/application/tls/message/message.md) mục 8.2). Server vì vậy không giải mã được record mã hóa đầu tiên của client (`decryption failed or bad record mac` trong log) và gửi alert 20 (`bad_record_mac`). Lỗi này do relay sửa ClientHello gây ra; bước kiểm chữ ký thì đã cho SHA-1 qua.
- **OpenSSL chỉ dùng alert `illegal_parameter` cho TLS 1.3**. Ở TLS 1.3, chữ ký SHA-1 hay SHA-224 bị loại ngay ở đầu hàm với alert đó ([t1_lib.c dòng 1487-1492](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1487-L1492)).

### 10.2. OpenSSL với chứng chỉ ký bằng SHA-1

Mọi kết quả trong lab này đến từ một quy tắc. Hàm `x509_sig_info_init()` gán cho chữ ký SHA-1 trên chứng chỉ độ an toàn 63 bit, kèm chú thích dẫn bài báo Shambles với con số $2^{63.4}$ ([x509_set.c dòng 231-237](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/x509/x509_set.c#L231-L237)). Hàm băm khác được tính bằng nửa số bit digest, như SHA-256 là 128 bit ([dòng 252-259](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/x509/x509_set.c#L252-L259)). Khi kiểm chuỗi chứng chỉ trong TLS, OpenSSL đặt mức xác thực (auth level) bằng security level của kết nối ([ssl_cert.c dòng 400-405](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_cert.c#L400-L405)). `openssl verify -auth_level N` vì vậy cho đúng quyết định của TLS ở level $N$.

Lab dưới đây dựng một CA ký bằng SHA-256 và một chứng chỉ server mà CA đó ký bằng SHA-1. Sau đó nó kiểm chứng chỉ bằng `openssl verify`, `s_server` và `s_client`. Ba lệnh tiếp theo đổi vai: CA tự ký bằng SHA-1, còn chứng chỉ server ký bằng SHA-256. Bảy lệnh cuối tính lại hai giá trị SHA-1 khác trong chứng chỉ.

<details>
<summary>Output</summary>

```bash
openssl req -x509 -newkey rsa:2048 -nodes -keyout ca.key -out ca.pem -subj "/CN=Lab Root CA" -days 30 -sha256 2>/dev/null
openssl req -newkey rsa:2048 -nodes -keyout srv.key -out srv.csr -subj "/CN=server.lab" 2>/dev/null
printf 'subjectAltName=DNS:server.lab\n' > san.ext
openssl x509 -req -in srv.csr -CA ca.pem -CAkey ca.key -CAcreateserial -sha1 -days 30 -extfile san.ext -out srv_sha1.pem 2>/dev/null
openssl x509 -in srv_sha1.pem -noout -text | grep -m1 'Signature Algorithm'
# ->         Signature Algorithm: sha1WithRSAEncryption
grep CipherString /usr/lib/ssl/openssl.cnf
# -> CipherString = DEFAULT:@SECLEVEL=2
openssl verify -CAfile ca.pem srv_sha1.pem
# -> srv_sha1.pem: OK
openssl verify -auth_level 1 -CAfile ca.pem srv_sha1.pem
# -> CN = server.lab
# -> error 68 at 0 depth lookup: CA signature digest algorithm too weak
# -> error srv_sha1.pem: verification failed
openssl verify -auth_level 2 -CAfile ca.pem srv_sha1.pem
# -> CN = server.lab
# -> error 68 at 0 depth lookup: CA signature digest algorithm too weak
# -> error srv_sha1.pem: verification failed
openssl s_server -accept 127.0.0.1:18443 -cert srv_sha1.pem -key srv.key -www 2>&1 | tail -1 | cut -d: -f2-
# -> error:0A00018E:SSL routines:SSL_CTX_use_certificate:ca md too weak:../ssl/ssl_rsa.c:221:
openssl s_server -accept 127.0.0.1:18443 -cert srv_sha1.pem -key srv.key -cipher DEFAULT@SECLEVEL=0 -www > server.log 2>&1 &
sleep 1
echo | openssl s_client -connect 127.0.0.1:18443 -CAfile ca.pem -verify_hostname server.lab -verify_return_error 2>&1 | grep 'Verify return'
# -> Verify return code: 68 (CA signature digest algorithm too weak)
grep -o 'alert bad certificate.*' server.log
# -> alert bad certificate:../ssl/record/rec_layer_s3.c:1593:SSL alert number 42
echo | openssl s_client -connect 127.0.0.1:18443 -CAfile ca.pem -verify_hostname server.lab -verify_return_error -cipher DEFAULT@SECLEVEL=0 > ok.txt 2>&1; echo "s_client exit $?"
# -> s_client exit 0
grep -E '^New|^Verify return' ok.txt
# -> New, TLSv1.3, Cipher is TLS_AES_256_GCM_SHA384
# -> Verify return code: 0 (ok)
kill $(jobs -p)
openssl req -x509 -newkey rsa:2048 -nodes -keyout root1.key -out root_sha1.pem -subj "/CN=Lab Root SHA1" -days 30 -sha1 2>/dev/null
openssl x509 -req -in srv.csr -CA root_sha1.pem -CAkey root1.key -CAcreateserial -sha256 -days 30 -extfile san.ext -out srv_sha256.pem 2>/dev/null
openssl verify -auth_level 2 -CAfile root_sha1.pem srv_sha256.pem
# -> srv_sha256.pem: OK
openssl x509 -in srv_sha1.pem -noout -fingerprint
# -> SHA1 Fingerprint=30:E1:C3:D3:E1:D9:C1:CB:3F:C9:FC:68:1B:F1:43:2E:C5:A5:14:D5
openssl x509 -in srv_sha1.pem -outform DER | sha1sum
# -> 30e1c3d3e1d9c1cb3fc9fc681bf1432ec5a514d5  -
openssl x509 -in ca.pem -noout -ext subjectKeyIdentifier
# -> X509v3 Subject Key Identifier:
# ->     2B:57:91:63:6B:EF:91:E1:E5:6A:37:1F:78:AD:93:10:A3:D6:AB:AE
openssl x509 -in ca.pem -noout -pubkey | openssl pkey -pubin -outform DER -out spki.der
openssl asn1parse -in spki.der -inform DER | grep 'BIT STRING'
# ->    19:d=1  hl=4 l= 271 prim: BIT STRING
openssl asn1parse -in spki.der -inform DER -strparse 19 -noout -out key.der
sha1sum key.der
# -> 2b5791636bef91e1e56a371f78ad9310a3d6abae  key.der
```

</details>

Bốn kết quả của lab:

- **`openssl verify` mặc định trả `OK`**, vì không đặt auth level thì không kiểm độ an toàn của chữ ký. `check_sig_level()` trả 1 ngay khi `auth_level` không dương ([x509_vfy.c dòng 3440-3454](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/x509/x509_vfy.c#L3440-L3454)).
- **Với `-auth_level 1` và `-auth_level 2`, lỗi 68 xuất hiện**. Level 1 đòi 80 bit và level 2 đòi 112 bit, theo bảng `minbits_table` = {80, 112, 128, 192, 256} ([dòng 3376](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/x509/x509_vfy.c#L3376)). 63 nhỏ hơn cả hai, nên chứng chỉ bị báo `X509_V_ERR_CA_MD_TOO_WEAK` ([dòng 204-205](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/x509/x509_vfy.c#L204-L205)). Trang man `SSL_CTX_set_security_level(3)` cũng ghi level 1 cấm chữ ký SHA-1.
- **`s_server` không nạp được chứng chỉ, và client từ chối nó**. OpenSSL của Ubuntu 22.04 mặc định chạy TLS ở security level 2, theo dòng `CipherString` mà lệnh `grep` in ra ([handshake.md](../../../../network/application/tls/handshake/handshake.md) mục 3). `SSL_CTX_use_certificate()` gọi `ssl_security_cert()`, và hàm này báo `ca md too weak` khi chữ ký trên chứng chỉ không đủ mức ([ssl_rsa.c dòng 219-223](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_rsa.c#L219-L223), [t1_lib.c dòng 2968-2998](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L2968-L2998)). Tên lỗi nói về CA vì chữ ký yếu là chữ ký của CA trên chứng chỉ. Phía client, lỗi 68 được đổi thành alert `bad_certificate` (42, RFC 8446 mục 6) ([statem_lib.c dòng 1354](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1354)), và log của server thấy đúng alert đó. Hạ cả hai bên xuống `SECLEVEL=0` thì handshake thành công: `s_client` thoát với mã 0 và kiểm chứng chỉ trả `0 (ok)`.
- **Root tự ký bằng SHA-1 vẫn qua**. OpenSSL không kiểm độ an toàn thuật toán chữ ký của trust anchor, tức root nằm sẵn trong trust store ([certificate.md](../../../../network/application/tls/certificate/certificate.md) mục 9). `x509_vfy.c` bỏ qua chứng chỉ cuối chuỗi ([dòng 200-205](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/x509/x509_vfy.c#L200-L205)), và `ssl_security_cert_sig()` bỏ qua chứng chỉ tự ký ([t1_lib.c dòng 2972-2974](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L2972-L2974)). Chữ ký đó không bảo vệ gì: root được tin vì nó nằm trong trust store, không vì chữ ký của chính nó.

Chữ ký SHA-1 trên chứng chỉ được tính 63 bit, chữ ký SHA-1 trong handshake 64 bit (mục 10.1). Cả hai dưới 80 bit, nên bị loại từ level 1.

Chứng chỉ còn hai giá trị 20 byte tính bằng SHA-1 nhưng không phải chữ ký. Fingerprint mà `openssl x509 -fingerprint` in ra là SHA-1 của cả chứng chỉ dạng DER, vì lệnh này dùng `SHA1` khi không có tùy chọn digest ([apps/x509.c dòng 990-995](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/x509.c#L990-L995)). `sha1sum` trên bản DER cho đúng giá trị đó. Subject Key Identifier (SKI) của CA, theo cách 1 của RFC 5280 mục 4.2.1.2, là SHA-1 của nội dung BIT STRING `subjectPublicKey`, không tính tag, độ dài và byte số bit thừa. Trong SubjectPublicKeyInfo của khóa RSA 2048 bit, BIT STRING đó bắt đầu ở offset 19. Vì vậy `asn1parse -strparse 19` ghi phần nội dung của nó ra `key.der`, và `sha1sum key.der` cho lại đúng SKI.

Hai giá trị này là định danh. Fingerprint dùng để so đúng một chứng chỉ, còn SKI dùng để ghép chứng chỉ với CA đã cấp nó khi dựng chuỗi. RFC 5280 mục 4.2.1.2 không bắt ứng dụng kiểm SKI khớp khi xác thực chuỗi. `ssl_security_cert()` chỉ xét độ dài khóa và thuật toán băm của chữ ký ([t1_lib.c dòng 2986-3000](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L2986-L3000)). Vì vậy SHA-1 trong SKI hay fingerprint không làm OpenSSL loại chứng chỉ ở level nào.

### 10.3. HMAC-SHA1 trong TLS 1.2

HMAC-SHA1 vẫn dùng được trong TLS 1.2, vì HMAC không cần kháng va chạm. Độ an toàn của nó dựa vào việc hàm nén hành xử như hàm giả ngẫu nhiên (pseudo-random function), như [hmac.md](../../hmac/hmac.md) mục 6.2 giải thích. RFC 9155 cũng ghi rõ nó không bỏ SHA-1 trong HMAC dùng để bảo vệ record (RFC 9155 mục 1).

Đuôi `_SHA` của một cipher suite TLS 1.2, như `TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA` (tên OpenSSL `ECDHE-RSA-AES256-SHA`), chỉ nói MAC của record là HMAC-SHA1 (RFC 5246 Appendix C). Hàm PRF sinh khóa của TLS 1.2 vẫn dùng SHA-256 cho mọi cipher suite định nghĩa tới RFC 5246 (RFC 5246 mục 5). Chỉ TLS 1.0 và 1.1 mới ghép MD5 với SHA-1 trong PRF (RFC 4346 mục 5). Phần record dạng CBC của TLS 1.2 chưa có trong [record.md](../../../../network/application/tls/record/record.md), vốn chỉ viết record AEAD của TLS 1.3, và sẽ được viết ở đó.

OpenSSL tính HMAC-SHA1 là 160 bit an toàn, và chỉ loại cipher suite dùng HMAC-SHA1 khi mức yêu cầu trên 160 bit ([ssl_cert.c dòng 1032-1034](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_cert.c#L1032-L1034)). Lệnh dưới đây so `ECDHE-RSA-AES256-SHA` với một suite dùng AES-GCM, ở level 3 và level 4:

<details>
<summary>Output</summary>

```bash
openssl ciphers -s -tls1_2 'ECDHE-RSA-AES256-SHA:ECDHE-RSA-AES256-GCM-SHA384@SECLEVEL=3'
# -> ECDHE-RSA-AES256-SHA:ECDHE-RSA-AES256-GCM-SHA384
openssl ciphers -s -tls1_2 'ECDHE-RSA-AES256-SHA:ECDHE-RSA-AES256-GCM-SHA384@SECLEVEL=4'
# -> ECDHE-RSA-AES256-GCM-SHA384
```

</details>

Level 4 đòi 192 bit, nên `ECDHE-RSA-AES256-SHA` bị loại, còn `ECDHE-RSA-AES256-GCM-SHA384` ở lại. Cùng là SHA-1, OpenSSL tính 63 hay 64 bit khi nó băm nội dung để ký, nhưng 160 bit khi nó nằm trong HMAC. Chữ ký cần kháng va chạm, tính chất đã bị phá. HMAC chỉ cần hàm nén giả ngẫu nhiên, tính chất chưa bị phá.

### 10.4. Git và SHA-1DC

Git đặt tên mỗi object bằng SHA-1 của header `<loại> <độ dài>` cộng byte 0, nối với nội dung. Với file 422435 byte, header là `blob 422435` cộng byte 0, dài 12 byte. Các lệnh dưới đây tính lại tên blob của hai file SHAttered bằng `sha1sum`, rồi tìm thông báo lỗi va chạm trong file chạy của git:

<details>
<summary>Output</summary>

```bash
git hash-object shattered-1.pdf shattered-2.pdf
# -> ba9aaa145ccd24ef760cf31c74d8f7ca1a2e47b0
# -> b621eeccd5c7edac9b7dcba35a8d5afd075e24f2
bash -c "{ printf 'blob 422435\0'; cat shattered-1.pdf; } | sha1sum"
# -> ba9aaa145ccd24ef760cf31c74d8f7ca1a2e47b0  -
bash -c "{ printf 'blob 422435\0'; cat shattered-2.pdf; } | sha1sum"
# -> b621eeccd5c7edac9b7dcba35a8d5afd075e24f2  -
strings -a /usr/bin/git | grep 'collision attack'
# -> SHA-1 appears to be part of a collision attack: %s
```

</details>

- **Hai file cho hai tên blob khác nhau**. Header 12 byte thay đổi nội dung block đầu, nên $H^{(1)}$ của Git khác $H^{(1)}$ khi băm riêng file PDF. Hai near-collision block chỉ có tác dụng với đúng chaining value sau prefix PDF, nên với Git chúng không còn tác dụng. Header còn đẩy hai block đó lệch 12 byte so với ranh giới block.
- **Git build với SHA-1DC**. Makefile của Git 2.34.1 chọn `DC_SHA1` khi không có tùy chọn SHA-1 nào khác ([Makefile dòng 1735-1753](https://github.com/git/git/blob/v2.34.1/Makefile#L1735-L1753)). Thông báo `SHA-1 appears to be part of a collision attack` đến từ [sha1dc_git.c dòng 17-23](https://github.com/git/git/blob/v2.34.1/sha1dc_git.c#L17-L23), và `strings` tìm thấy nó trong file chạy của gói git trên Ubuntu 22.04.

SHA-1DC (collision detection) là thư viện sha1collisiondetection của Stevens và Shumow, ý tưởng từ bài Counter-Cryptanalysis (Stevens 2013). Nó nhận ra, với xác suất 1, mọi tấn công va chạm dùng một trong 32 disturbance vector tốt nhất của SHA-1, tức 32 mẫu vị trí của các va chạm cục bộ ở mục 8.4. Xác suất báo nhầm dưới $2^{-90}$ ([README dòng 19-26](https://github.com/cr-marcstevens/sha1collisiondetection/blob/a06f1adbe5522f3c939cd6a3f13d5ec7f4c1a988/README.md#L19-L26)). Khẳng định rằng 32 disturbance vector này phủ mọi tấn công khả thi dựa trên một giả thuyết (Conjecture 3, Stevens và Shumow 2017 mục 4.5). Giả thuyết nói: trong vòng 35 tới 64, mọi tấn công khả thi phải dùng đúng các va chạm cục bộ mà disturbance vector quy định. Lệch khỏi đó thì khác biệt lan ra nhiều bit, và mỗi bit lệch thêm làm xác suất đi đúng đường giảm (mục 8.4).

Mỗi lớp tấn công (attack class) gồm một hiệu message $\Delta W$, suy từ một disturbance vector, và một vòng mà hiệu của biến làm việc đã biết. Với mỗi block và mỗi lớp tấn công, SHA-1DC trước hết kiểm vài điều kiện bit nhanh, gọi là unavoidable condition, mà mọi tấn công thuộc lớp đó buộc phải thỏa; không thỏa thì bỏ qua lớp đó. Nhờ bước kiểm này, SHA-1DC nhanh hơn trên 20 lần so với khi không kiểm, và chỉ chậm hơn SHA-1 thường 1.60 lần (phần tóm tắt bài Stevens và Shumow 2017). README ghi con số đó là chưa tới hai lần ([README dòng 17](https://github.com/cr-marcstevens/sha1collisiondetection/blob/a06f1adbe5522f3c939cd6a3f13d5ec7f4c1a988/README.md#L17)). Nếu điều kiện thỏa, nó làm năm bước (Stevens và Shumow 2017 mục 3.2, Algorithm 1):

1. Lấy biến làm việc của block đang băm ở một vòng mà lớp tấn công cho biết hiệu của biến làm việc. Trong lab dưới đây hiệu đó là 0, như ở vòng 60-66 của mục 8.5.
2. Dựng block đối tác bằng cách áp hiệu message của lớp tấn công: $W \oplus \Delta W$.
3. Từ biến làm việc ở vòng đó, chạy ngược các vòng của block đối tác về vòng 0, ra chaining value đầu vào của nó.
4. Chạy xuôi các vòng còn lại của block đối tác tới vòng 79, rồi cộng chaining value đầu vào vừa tìm (feed-forward).
5. Kết quả trùng chaining value đầu ra thật của block đang băm thì block này là near-collision block cuối của một cặp va chạm, block đưa hiệu chaining value về 0, như block 5 của SHAttered.

Chương trình dưới đây làm năm bước đó cho đúng một lớp tấn công: hiệu message $\Delta W$ của hai near-collision block SHAttered, với hiệu 0 sau vòng 65. Nó chỉ đọc một file. SHA-1DC thật suy $\Delta W$ từ 32 disturbance vector của nó, còn chương trình này lấy thẳng 16 word $\Delta W_0 \ldots \Delta W_{15}$ ở mục 8.3.

<details>
<summary>Code</summary>

```cpp
// The detection idea of SHA-1DC (Stevens-Shumow 2017, Algorithm 1) for one
// attack class: the message difference dW of the SHAttered blocks, with zero
// difference in a..e after round 65. For every block of ONE file it builds
// the partner block W xor dW, starts from this block's a..e after round 65,
// runs the partner rounds 65..0 backwards to its input chaining value and
// rounds 66..79 forwards, adds that input (feed-forward) and compares the
// result with this block's real output H(i). Equal means the block is the
// second half of a colliding pair.
//   g++ -std=c++17 -O2 -Wall -Wextra detect.cpp -o detect && ./detect file
#include "code/sha1.hpp"
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

using state = sha1::state;

// dW[0..15] of the SHAttered near-collision blocks (printed by the lab in section 8.3).
static const std::uint32_t dw16[16] = {
    0x0c000002, 0xc0000010, 0xb400001c, 0x3c000004, 0xbc00001a, 0x20000010, 0x2400001c, 0xec000014,
    0x0c000002, 0xc0000010, 0xb400001c, 0x2c000004, 0xbc000018, 0xb0000010, 0x0000000c, 0xb8000010};

static void f_k(int t, const state& v, std::uint32_t& f, std::uint32_t& k) {
    const auto& [a, b, c, d, e] = v;
    (void)a, (void)e;
    if (t < 20) {
        f = (b & c) ^ (~b & d);
        k = 0x5A827999;
    } else if (t < 40) {
        f = b ^ c ^ d;
        k = 0x6ED9EBA1;
    } else if (t < 60) {
        f = (b & c) ^ (b & d) ^ (c & d);
        k = 0x8F1BBCDC;
    } else {
        f = b ^ c ^ d;
        k = 0xCA62C1D6;
    }
}

static void forward(state& v, int t, std::uint32_t w) {
    std::uint32_t f, k;
    f_k(t, v, f, k);
    const std::uint32_t temp = sha1::rotl(v[0], 5) + f + v[4] + k + w;
    v = {temp, v[0], sha1::rotl(v[1], 30), v[2], v[3]};
}

// Undo round t: a..e after the round -> a..e before it (section 6.4).
static void backward(state& v, int t, std::uint32_t w) {
    state p = {v[1], sha1::rotl(v[2], 2), v[3], v[4], 0};
    std::uint32_t f, k;
    f_k(t, p, f, k);
    p[4] = v[0] - sha1::rotl(p[0], 5) - f - k - w;
    v = p;
}

int main(int argc, char** argv) {
    if (argc != 2)
        return 2;
    std::ifstream in(argv[1], std::ios::binary);
    const std::vector<std::uint8_t> data(std::istreambuf_iterator<char>(in), {});

    std::uint32_t dw[80];
    for (int t = 0; t < 80; ++t)
        dw[t] = t < 16 ? dw16[t] : sha1::rotl(dw[t - 3] ^ dw[t - 8] ^ dw[t - 14] ^ dw[t - 16], 1);

    sha1 ctx;
    std::vector<state> h_in(1, sha1::iv), after65;
    std::vector<std::vector<std::uint32_t>> words(1);
    ctx.on_round = [&](int t, const state& v, std::uint32_t w) {
        words.back().push_back(w);
        if (t == 65)
            after65.push_back(v);
    };
    ctx.on_block = [&](std::uint64_t, const state& h) {
        h_in.push_back(h);
        words.emplace_back();
    };
    ctx.update(data.data(), data.size());
    ctx.finish();

    const std::size_t blocks = after65.size();
    int flagged = 0;
    for (std::size_t i = 0; i < blocks; ++i) {
        state v = after65[i];
        for (int t = 65; t >= 0; --t)
            backward(v, t, words[i][t] ^ dw[t]);
        const state partner_in = v;
        v = after65[i];
        for (int t = 66; t < 80; ++t)
            forward(v, t, words[i][t] ^ dw[t]);
        state partner_out;
        for (int j = 0; j < 5; ++j)
            partner_out[j] = partner_in[j] + v[j];
        if (partner_out == h_in[i + 1]) {
            ++flagged;
            std::printf("block %zu: collision detected\n", i + 1);
            std::printf("  this file:    H(%zu) = %08x %08x %08x %08x %08x\n", i, h_in[i][0], h_in[i][1],
                        h_in[i][2], h_in[i][3], h_in[i][4]);
            std::printf("  partner file: H(%zu) = %08x %08x %08x %08x %08x\n", i, partner_in[0],
                        partner_in[1], partner_in[2], partner_in[3], partner_in[4]);
        }
    }
    std::printf("%s: %zu blocks checked, %d flagged\n", argv[1], blocks, flagged);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra detect.cpp -o detect
./detect shattered-1.pdf
# -> block 5: collision detected
# ->   this file:    H(4) = 8d64c821 ffed52e2 ebc85915 5ec7eb36 738a5a7b
# ->   partner file: H(4) = 8d64d617 ffed5352 ebc85915 5ec7eb34 f38a5a7b
# -> shattered-1.pdf: 6601 blocks checked, 1 flagged
./detect shattered-2.pdf
# -> block 5: collision detected
# ->   this file:    H(4) = 8d64d617 ffed5352 ebc85915 5ec7eb34 f38a5a7b
# ->   partner file: H(4) = 8d64c821 ffed52e2 ebc85915 5ec7eb36 738a5a7b
# -> shattered-2.pdf: 6601 blocks checked, 1 flagged
./detect sha-mbles-1.bin
# -> block 10: collision detected
# ->   this file:    H(9) = 72d42d69 a661589d 73fc2017 3d1dce01 4c7813bc
# ->   partner file: H(9) = 72d43f9b a661592f 73fc2017 3d1dce03 cc7813bc
# -> sha-mbles-1.bin: 11 blocks checked, 1 flagged
./detect code/sha1.hpp
# -> code/sha1.hpp: 84 blocks checked, 0 flagged
```

</details>

- **Mỗi file SHAttered bị báo đúng một block, block 5, và chương trình tìm lại được $H^{(4)}$ của file kia**. Giá trị `partner file` khi kiểm `shattered-1.pdf` là `8d64d617 ...`, đúng $H^{(4)}$ của `shattered-2.pdf` ở dòng `this file` của lần chạy thứ hai, và ngược lại. Block 4 không bị báo, vì block đối tác của nó cho chaining value lệch $\delta$, không trùng.
- **Block 10 của Shambles cũng bị báo**. Bài báo Shambles dùng lại đúng đường khác biệt lõi của SHAttered cho mỗi near-collision block: các vị trí khác biệt trong message giống nhau (Shambles mục 3.4). Vì vậy lớp tấn công này bắt được near-collision block cuối của Shambles, block đưa hiệu về 0.
- **Một file thường như `code/sha1.hpp` không bị báo block nào trong 84 block**. Với block không thuộc cặp va chạm, chaining value của block đối tác chỉ là một giá trị 160 bit bất kỳ.

Thư viện có chế độ safe-hash: trả SHA-1 thật khi không phát hiện gì, và trả một giá trị khác khi phát hiện, nên hai file va chạm có hai digest khác nhau ([README dòng 28-30](https://github.com/cr-marcstevens/sha1collisiondetection/blob/a06f1adbe5522f3c939cd6a3f13d5ec7f4c1a988/README.md#L28-L30)). Git tắt chế độ này ([Makefile dòng 1773](https://github.com/git/git/blob/v2.34.1/Makefile#L1773), [sha1dc_git.c dòng 10](https://github.com/git/git/blob/v2.34.1/sha1dc_git.c#L10)). Khi phát hiện va chạm, Git dừng với lỗi ở trên thay vì nhận object. Với dữ liệu bình thường, SHA-1DC trả đúng SHA-1, nên Git vẫn tương thích với mọi repository cũ. Git 2.34.1 cũng tạo được repository dùng SHA-256 (`git init --object-format=sha256`), nhưng tài liệu của phiên bản này ghi tùy chọn đó còn thử nghiệm ([git-init.txt dòng 53-58](https://github.com/git/git/blob/v2.34.1/Documentation/git-init.txt#L53-L58), [object-format-disclaimer.txt dòng 1-6](https://github.com/git/git/blob/v2.34.1/Documentation/object-format-disclaimer.txt#L1-L6)).

### 10.5. Lộ trình ngừng SHA-1

<div align="center">

| Thời điểm | Mốc | Nguồn |
|:---|:---|:---|
| 1995 | SHA-1 thay SHA-0 trong FIPS 180-1 | NIST CSRC, trang chuyển đổi khỏi SHA-1 |
| 1/2011 | Chữ ký số mới bằng SHA-1: deprecated 2011-2013, cấm sau 2013 | SP 800-131A, Table 9 |
| 10/2014 | CA không được cấp chứng chỉ SHA-1 mới từ 1/1/2016 | CA/Browser Forum, Ballot 118 |
| 1/2017 | Chrome 56 ngừng tin chứng chỉ SHA-1 | Google Security Blog, 16/11/2016 |
| 2/2017 | SHAttered, va chạm SHA-1 đầu tiên | mục 8 |
| 12/2022 | Ngừng SHA-1 cho mọi ứng dụng trước 31/12/2030 | NIST news, 15/12/2022 |
| 10/2024 | Bản nháp: cấm SHA-1 khi tạo bảo vệ mật mã mới sau 2030 | SP 800-131A Rev. 3 (bản nháp), mục 11, Table 12 |

</div>

SP 800-131A Rev. 2 (2019) giữ nguyên lệnh cấm năm 2011 với chữ ký số mới bằng SHA-1, trừ chỗ hướng dẫn riêng của NIST cho một giao thức cho phép (Table 8). Rev. 2 vẫn cho kiểm chữ ký SHA-1 cũ (legacy use) và chấp nhận SHA-1 cho việc không phải chữ ký số. Bản nháp Rev. 3 coi SHA-1 là deprecated tới hết 31/12/2030 khi tạo bảo vệ mật mã mới (applying cryptographic protection), như tạo MAC, rồi cấm sau đó. Thông báo năm 2022 cũng nêu kế hoạch ra FIPS 180-5 để bỏ đặc tả SHA-1 khỏi chuẩn. Tới tháng 11/2026, trang CSRC của Rev. 3 vẫn ghi bản nháp công bố ngày 21/10/2024 ([csrc.nist.gov](https://csrc.nist.gov/pubs/sp/800/131/a/r3/ipd)).

## 11. Sai lầm thường gặp

1. **Dùng SHA-1 cho chữ ký hay chứng chỉ mới**. Chosen-prefix collision cho phép chuyển chữ ký từ tài liệu này sang tài liệu khác do kẻ tấn công chọn (mục 9). Dùng SHA-256 trở lên.
2. **Nghĩ "SHA-1 chỉ bị va chạm, chưa bị tiền ảnh" nên chữ ký vẫn an toàn**. Chữ ký cần kháng va chạm mỗi khi kẻ tấn công góp được một phần nội dung được ký. Đó là trường hợp của chứng chỉ, tài liệu, commit, và cả transcript handshake TLS khi có kẻ đứng giữa (mục 2, mục 9, mục 10.1).
3. **Tin `openssl verify` mặc định**. Nó trả `OK` cho chứng chỉ ký bằng SHA-1, trong khi client TLS dùng security level 2 từ chối chính chứng chỉ đó với lỗi 68. Kiểm với `-auth_level 2` để thấy đúng quyết định của TLS (mục 10.2).
4. **Dùng `SHA1(secret ‖ message)` làm MAC**. Digest là chaining value cuối, nên ai có tag (giá trị MAC) và biết độ dài `secret ‖ message` là nối thêm được dữ liệu (mục 3, [sha256.md](../sha256/sha256.md) mục 8). Dùng HMAC.
5. **Hiểu đuôi `_SHA` của cipher suite TLS 1.2 là "mọi thứ dùng SHA-1"**. Đuôi đó chỉ nói MAC của record là HMAC-SHA1; PRF của TLS 1.2 dùng SHA-256 (mục 10.3).
6. **Tự cài sai thứ tự byte hay sai trường độ dài**. Đọc word little-endian, ghi độ dài bằng byte hay little-endian, hoặc quên byte `80` đều cho digest sai mà không báo lỗi (mục 4). Luôn kiểm bằng vector của RFC 3174 và số liệu mẫu của NIST (mục 6.3, mục 7).
7. **Coi SHA-1DC là bằng chứng SHA-1 còn an toàn**. SHA-1DC chỉ nhận ra các tấn công dùng một trong 32 disturbance vector của nó, và phần mềm nào muốn có nó phải tự tích hợp. `sha1sum` và `openssl dgst` băm hai file SHAttered ra cùng digest mà không cảnh báo (mục 8.1, mục 10.4).

## 12. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Tham số | Giá trị |
|:---|:---|
| Digest | 160 bit, 20 byte, 40 hex |
| Block | 64 byte, đọc thành 16 word 32 bit big-endian |
| Padding | `80`, rồi $(55 - L) \bmod 64$ byte `00`, rồi độ dài bằng bit, 8 byte big-endian |
| Message schedule | $W_t = \mathrm{ROTL}^{1}(W_{t-3} \oplus W_{t-8} \oplus W_{t-14} \oplus W_{t-16})$, SHA-0 không có phép xoay |
| Một vòng | $T = \mathrm{ROTL}^{5}(a) + f_t(b,c,d) + e + K_t + W_t$, rồi $e, d, c, b, a \leftarrow d, c, \mathrm{ROTL}^{30}(b), a, T$ |
| $f_t$, $K_t$ | Ch, Parity, Maj, Parity; $K_t = \lfloor 2^{30}\sqrt{m} \rfloor$ với $m$ = 2, 3, 5, 10 |
| Kết thúc block | cộng $a \ldots e$ vào chaining value, modulo $2^{32}$ từng word |
| Vector thử | `""` cho `da39a3ee...`, `abc` cho `a9993e36...`, một triệu chữ `a` cho `34aa973c...` |

</div>

- Birthday bound: va chạm cần cỡ $2^{n/2}$ lần thử, tiền ảnh $2^{n}$. Với SHA-1 là $2^{80}$ và $2^{160}$.
- SHAttered (2017): $2^{63.1}$ lần gọi hàm nén. Shambles (2020), đếm bằng SHA-1 tương đương trên GPU GTX 970: va chạm cùng prefix $2^{61.2}$, chosen-prefix $2^{63.4}$; cùng đơn vị đó, SHAttered là $2^{64.7}$.
- Va chạm bên trong lan ra ngoài: chaining value trùng sau block nào thì mọi phần đuôi chung đều giữ va chạm.
- TLS: TLS 1.3 không ký thông điệp handshake bằng SHA-1, RFC 9155 cấm SHA-1 trong chữ ký TLS 1.2. OpenSSL 3.0 tính chữ ký SHA-1 là 63 bit trên chứng chỉ, 64 bit trong handshake, và từ chối cả hai từ level 1.
- HMAC-SHA1 vẫn được OpenSSL tính là 160 bit. SHA-1 vẫn dùng được ở chỗ không cần kháng va chạm, nhưng hệ thống mới nên dùng SHA-256.
- NIST: ngừng SHA-1 cho mọi ứng dụng trước 31/12/2030.

## 13. Nguồn tham khảo

- NIST, *FIPS PUB 180-4, Secure Hash Standard (SHS)*, 2015, mục 1 (Figure 1), 3.1, 3.2, 4.1.1, 4.2.1, 5.1.1, 5.2.1, 5.3.1, 6.1. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.180-4.pdf)
- NIST, *FIPS PUB 180, Secure Hash Standard*, 1993, mục 7 bước b (message schedule không xoay) và Appendix A (digest SHA-0 của `abc`). [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/Legacy/FIPS/NIST.FIPS.180.pdf)
- NIST, *Cryptographic Standards and Guidelines, Examples with Intermediate Values: SHA-1*, file PDF tạo năm 2007, sửa năm 2012, giá trị từng vòng của hai message mẫu. [csrc.nist.gov](https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Standards-and-Guidelines/documents/examples/SHA1.pdf)
- D. Eastlake, P. Jones, RFC 3174, *US Secure Hash Algorithm 1 (SHA1)*, 2001, mục 7.3 (bốn message thử và kết quả). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3174)
- R. Rivest, RFC 1321, *The MD5 Message-Digest Algorithm*, 1992, mục 3.3 (giá trị khởi tạo). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1321)
- R. Merkle, *One Way Hash Functions and DES*, CRYPTO 1989, dẫn qua HAC: Algorithm 9.25 và ghi chú cho mục 9.3 ở mục 9.8. [link.springer.com](https://link.springer.com/chapter/10.1007/0-387-34805-0_40)
- I. Damgård, *A Design Principle for Hash Functions*, CRYPTO 1989, dẫn qua HAC: ghi chú cho mục 9.3 ở mục 9.8 (cách dựng tương đương của Damgård). [link.springer.com](https://link.springer.com/chapter/10.1007/0-387-34805-0_39)
- A. Menezes, P. van Oorschot, S. Vanstone, *Handbook of Applied Cryptography* (HAC), 1996, chương 9. Phần được dùng: Fact 9.24, Algorithm 9.25 và 9.26 (Merkle-Damgård, trường độ dài); Algorithm 9.42 (Davies-Meyer); mục 9.4.2 và Algorithm 9.53 (SHA-1 so với MD4). Thêm Fact 9.99 và mục 9.7.3, trang 373-374 (tiền ảnh giả, gặp nhau ở giữa); mục 9.8 (ghi chú cho mục 9.3 và 9.4). [cacr.uwaterloo.ca](https://cacr.uwaterloo.ca/hac/about/chap9.pdf)
- J. Kelsey, B. Schneier, *Second Preimages on n-bit Hash Functions for Much Less than 2^n Work*, EUROCRYPT 2005 (LNCS 3494). Phần được dùng: phần tóm tắt của bản trên Cryptology ePrint Archive 2004/304 (công thức chi phí, $2^{106}$ với SHA-1) [eprint.iacr.org](https://eprint.iacr.org/2004/304); mục 3.2 và 4.2 của bản trên trang của Schneier (dựng expandable message, tấn công message dài). [schneier.com](https://www.schneier.com/wp-content/uploads/2016/02/paper-preimages.pdf)
- Q. Dang, *NIST SP 800-107 Rev. 1, Recommendation for Applications Using Approved Hash Algorithms*, 2012, Appendix A (độ an toàn tiền ảnh thứ hai thực tế). [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-107r1.pdf)
- F. Chabaud, A. Joux, *Differential Collisions in SHA-0*, CRYPTO 1998, phần tóm tắt ($2^{61}$ cho SHA-0, không nhanh hơn birthday bound với SHA-1). [link.springer.com](https://link.springer.com/chapter/10.1007/BFb0055720)
- X. Wang, Y. L. Yin, H. Yu, *Finding Collisions in the Full SHA-1*, CRYPTO 2005, phần tóm tắt (dưới $2^{69}$). [link.springer.com](https://link.springer.com/chapter/10.1007/11535218_2)
- T. Espitau, P.-A. Fouque, P. Karpman, *Higher-Order Differential Meet-in-the-Middle Preimage Attacks on SHA-1 and BLAKE*, CRYPTO 2015, tiền ảnh 62 vòng. [link.springer.com](https://link.springer.com/chapter/10.1007/978-3-662-47989-6_33)
- M. Stevens, E. Bursztein, P. Karpman, A. Albertini, Y. Markov, *The First Collision for Full SHA-1*, CRYPTO 2017, phần tóm tắt về chi phí. [eprint.iacr.org](https://eprint.iacr.org/2017/190)
- G. Leurent, T. Peyrin, *SHA-1 is a Shambles: First Chosen-Prefix Collision on SHA-1 and Application to the PGP Web of Trust*, USENIX Security 2020. Phần được dùng: tóm tắt và Table 1 (chi phí, đơn vị GTX 970); mục 1.1 (9 near-collision block); mục 2.2.1 và 2.2.3 (trail, giai đoạn birthday). Thêm mục 3.4 (dùng lại đường khác biệt của SHAttered), mục 4.1 (mặt nạ 64 bit), mục 5.1 và 5.2 (chi phí thật). Cuối cùng là mục 6.1 (hai prefix PGP, modulus biết trước thừa số), mục 7.2 (serial không đoán được) và mục 7.3 (thời gian chờ của handshake TLS). [usenix.org](https://www.usenix.org/system/files/sec20-leurent.pdf)
- M. Stevens, A. Sotirov, J. Appelbaum, A. Lenstra, D. Molnar, D. A. Osvik, B. de Weger, *Short Chosen-Prefix Collisions for MD5 and the Creation of a Rogue CA Certificate*, CRYPTO 2009, phần tóm tắt (chứng chỉ CA giả, đoán trước serial và thời hạn). [link.springer.com](https://link.springer.com/chapter/10.1007/978-3-642-03356-8_4)
- M. Stevens, *Counter-Cryptanalysis*, CRYPTO 2013, phần tóm tắt (phát hiện message dựng bằng tấn công va chạm). [link.springer.com](https://link.springer.com/chapter/10.1007/978-3-642-40041-4_8)
- M. Stevens, D. Shumow, *Speeding up Detection of SHA-1 Collision Attacks Using Unavoidable Attack Conditions*, USENIX Security 2017. Phần được dùng: phần tóm tắt (nhanh hơn trên 20 lần, chậm hơn SHA-1 1.60 lần); mục 3.2 (Algorithm 1); mục 4.3 (va chạm cục bộ sáu vòng); mục 4.5 (unavoidable condition, Conjecture 3). [usenix.org](https://www.usenix.org/system/files/conference/usenixsecurity17/sec17-stevens.pdf)
- M. Stevens, D. Shumow, *sha1collisiondetection*, commit a06f1ad: README dòng 17-30 (tốc độ, 32 disturbance vector, báo nhầm, safe-hash) và thư mục `test/` (hai file SHAttered, hai file Shambles). [github.com](https://github.com/cr-marcstevens/sha1collisiondetection/tree/a06f1adbe5522f3c939cd6a3f13d5ec7f4c1a988)
- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018, mục 4.2.3 (legacy SHA-1 signature schemes, chữ ký trên trust anchor), mục 4.4.2.2 (chọn chứng chỉ server) và mục 6 (alert `bad_certificate`, mã 42). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- T. Dierks, E. Rescorla, RFC 5246, *The Transport Layer Security (TLS) Protocol Version 1.2*, 2008, mục 5 (PRF với SHA-256), mục 7.4.1.4.1 (mặc định `{sha1, rsa}`) và Appendix C (MAC `SHA` là HMAC-SHA1). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5246)
- T. Dierks, E. Rescorla, RFC 4346, *The Transport Layer Security (TLS) Protocol Version 1.1*, 2006, mục 4.7 (chữ ký RSA 36 byte MD5 và SHA-1) và mục 5 (PRF ghép MD5 và SHA-1). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4346)
- L. Velvindron, K. Moriarty, A. Ghedini, RFC 9155, *Deprecating MD5 and SHA-1 Signature Hashes in TLS 1.2 and DTLS 1.2*, 2021, mục 1 (lý do, transcript collision) và mục 2 tới 5 (các lệnh cấm, alert `illegal_parameter`). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9155)
- K. Bhargavan, G. Leurent, *Transcript Collision Attacks: Breaking Authentication in TLS, IKE, and SSH*, NDSS 2016, DOI 10.14722/ndss.2016.23418, phần tóm tắt (transcript collision, SLOTH). [ndss-symposium.org](https://www.ndss-symposium.org/wp-content/uploads/2017/09/transcript-collision-attacks-breaking-authentication-tls-ike-ssh.pdf)
- D. Cooper, S. Santesson, S. Farrell, S. Boeyen, R. Housley, W. Polk, RFC 5280, *Internet X.509 Public Key Infrastructure Certificate and Certificate Revocation List (CRL) Profile*, 2008, mục 4.2.1.2 (Subject Key Identifier). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5280)
- J. Callas, L. Donnerhacke, H. Finney, D. Shaw, R. Thayer, RFC 4880, *OpenPGP Message Format*, 2007, mục 3.2, 4.2, 4.2.1, 4.3, 5.5.2 và 9.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4880)
- OpenSSL, source tại tag openssl-3.0.2 (2022): `apps/x509.c`, `apps/lib/s_cb.c`, `crypto/x509/x509_set.c`, `crypto/x509/x509_vfy.c`, `ssl/t1_lib.c`, `ssl/ssl_rsa.c`, `ssl/ssl_cert.c`, `ssl/statem/statem_lib.c`, `ssl/statem/statem_clnt.c`. [github.com](https://github.com/openssl/openssl/tree/openssl-3.0.2)
- OpenSSL, *SSL_CTX_set_security_level(3)*, trang man của phiên bản 3.0 (2021), mô tả các level 0 tới 5. [docs.openssl.org](https://docs.openssl.org/3.0/man3/SSL_CTX_set_security_level/)
- Git, source tại tag v2.34.1 (2021): `Makefile`, `sha1dc_git.c`, `Documentation/git-init.txt` và `Documentation/object-format-disclaimer.txt`. [github.com](https://github.com/git/git/tree/v2.34.1)
- CA/Browser Forum, *Ballot 118, SHA-1 Sunset*, 16/10/2014, mục 9.4.2 mới của Baseline Requirements. [cabforum.org](https://cabforum.org/2014/10/16/ballot-118-sha-1-sunset-passed/)
- A. Whalley, *SHA-1 Certificates in Chrome*, Google Security Blog, 16/11/2016. [security.googleblog.com](https://security.googleblog.com/2016/11/sha-1-certificates-in-chrome.html)
- NIST, *NIST Retires SHA-1 Cryptographic Algorithm*, 15/12/2022. [nist.gov](https://www.nist.gov/news-events/news/2022/12/nist-retires-sha-1-cryptographic-algorithm)
- NIST CSRC, *NIST Transitioning Away from SHA-1 for All Applications*, 15/12/2022, phần Background (FIPS 180-1 năm 1995) và Plan (FIPS 180-5). [csrc.nist.gov](https://csrc.nist.gov/news/2022/nist-transitioning-away-from-sha-1-for-all-apps)
- E. Barker, A. Roginsky, *NIST SP 800-131A, Transitioning the Use of Cryptographic Algorithms and Key Lengths*, 1/2011, mục 9, Table 9. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-131a.pdf)
- E. Barker, A. Roginsky, *NIST SP 800-131A Rev. 2*, 2019, mục 9, Table 8. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-131Ar2.pdf)
- E. Barker, A. Roginsky, *NIST SP 800-131A Rev. 3 (Initial Public Draft)*, 21/10/2024, mục 11, Table 12. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-131Ar3.ipd.pdf)
