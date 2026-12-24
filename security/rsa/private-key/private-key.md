# RSA private key

> Note này là nửa bí mật của cặp khóa RSA. Nửa công khai nằm ở [public-key.md](../public-key/public-key.md), và nên đọc note đó trước: modulus $n$, số mũ $e$, khối $EM$ và phép xác minh chữ ký đều lấy từ đó. Note đi từ cách OpenSSL sinh $p$, $q$ và $d$, qua tám con số trong file khóa và phép ký bằng CRT, tới các lớp bảo vệ quanh phép ký và cách khóa được lưu trên đĩa.
>
> Điều đáng ngạc nhiên nhất: khi file khóa có đủ các số của CRT, OpenSSL ký mà không dùng $d$. Sửa hỏng $d$ trong file, chữ ký vẫn đúng từng byte. Sửa hỏng $d_P$, chữ ký cũng vẫn đúng, vì OpenSSL kiểm kết quả của CRT rồi tính lại bằng $d$ (mục 5.4).
>
> Số đo lấy trên Ubuntu 22.04.5, kernel 6.8, OpenSSL 3.0.2 (gói `3.0.2-0ubuntu1.31`), glibc 2.35, g++ 11.4, GNU gdb 12.1 và CPU Intel Core Ultra 7 165H. Phép đo thời gian ghim vào CPU 2, một luồng của P-core (`taskset -c 2`). Link tới mã nguồn OpenSSL trỏ vào tag `openssl-3.0.2`. Gói Ubuntu có thêm các bản vá bảo mật, nên số dòng in trong thông báo lỗi lệch so với tag ở sáu file: `rsa_ossl.c` lệch +98, `rsa_pk1.c` lệch +4, `rsa_sig.c` lệch -1, `rsa_backend.c` và `p_lib.c` lệch -2. `tasn_dec.c` khớp tag tới dòng 752, và lệch +10 ở dòng 1188 và 1198. Các file khác in trong note không lệch.

## 1. Ý chính cần nắm

> **Private key RSA là số mũ bí mật $d$, cùng hai thừa số nguyên tố $p$ và $q$ của modulus $n$.** Riêng $(n, d)$ đã đủ để ký. File khóa giữ thêm $p$, $q$ và ba số dẫn xuất để ký theo định lý số dư Trung Hoa (Chinese Remainder Theorem, CRT), ít phép nhân hơn khoảng bốn lần. Lộ $p$, $d$, $d_P$, $\lambda(n)$ hay $\varphi(n)$ cũng là lộ cả khóa: dựng lại đủ tám số chỉ tốn từ 0.16 tới 2 ms (mục 7).

- **Là gì**: tám số nguyên $n$, $e$, $d$, $p$, $q$, $d_P$, $d_Q$, $q_{Inv}$ trong cấu trúc RSAPrivateKey của PKCS#1, thường bọc thêm một lớp PKCS#8 (mục 9). Năm số còn lại ($n$, $d$, $d_P$, $d_Q$, $q_{Inv}$) tính được từ $p$, $q$ và $e$ (mục 3).
- **Để làm gì**: để ký, tức tính $s = m^{d} \bmod n$, với $m$ là khối $EM$ dựng từ digest của dữ liệu ([public-key.md](../public-key/public-key.md) mục 10.2). Ai chỉ có public key thì xác minh được, nhưng không ký được.
- **Vì sao phép ký phức tạp hơn một phép mũ**: OpenSSL ký bằng CRT cho nhanh (mục 5). Nó kiểm lại kết quả bằng $e$ để chặn tấn công gây lỗi (fault attack, mục 5.3). Nó còn nhân đầu vào với một số ngẫu nhiên (blinding), để thời gian ký không làm lộ khóa (mục 8).

$$
n = p \cdot q,
\qquad
\lambda(n) = \mathrm{lcm}(p - 1,\; q - 1),
\qquad
d = e^{-1} \bmod \lambda(n),
\qquad
s = m^{d} \bmod n
$$

## 2. Sinh khóa

Sinh một khóa RSA gồm ba việc: tìm hai số nguyên tố $p$ và $q$ đủ lớn, nhân chúng thành $n$, rồi tính $d$ và các số của CRT. Gần như toàn bộ thời gian nằm ở việc tìm số nguyên tố (mục 2.5). OpenSSL 3.0.2 có hai đường sinh khóa với quy tắc khác nhau. Hình dưới là bản đồ của mục 2: mỗi khối là một bước, từ số ngẫu nhiên tới khóa hoàn chỉnh. Các ký hiệu $r_1$, $r_2$, $X$, $Y$, $R$ được giải thích ở mục 2.3, còn $d$ và $\lambda(n)$ ở mục 2.4:

<p align="center">
  <img src="images/keygen_flow.svg" alt="Hai đường sinh khóa RSA của OpenSSL 3.0.2: đường legacy và đường SP 800-56B, từ số ngẫu nhiên qua sàng, Miller-Rabin, điều kiện trên p và q, tới d, các số CRT và phép kiểm cặp khóa">
</p>

Trong note này, $b$ là số bit của $n$, còn $\ell$ là số bit của một thừa số nguyên tố. Khóa hai thừa số có $\ell = b/2$.

### 2.1. Hai đường sinh khóa

OpenSSL chọn đường theo đúng một điều kiện trong `rsa_keygen` ([rsa_gen.c L433-L437](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L433-L437)). Khóa có hai thừa số và dài từ 2048 bit đi đường SP 800-56B, tức hàm `ossl_rsa_sp800_56b_generate_key`. Mọi khóa khác đi đường cũ (legacy), tức hàm `rsa_multiprime_keygen`. Đường SP 800-56B làm theo NIST SP 800-56B và FIPS 186-4. Đường legacy chỉ giữ một trong ba điều kiện của FIPS 186-4 (mục 2.2).

RFC 8017 mục 3.1 cho phép $n$ là tích của $u \ge 2$ số nguyên tố lẻ khác nhau. Khóa có từ ba thừa số trở lên gọi là khóa multi-prime, và luôn đi đường legacy. Bảng dưới tóm tắt khác biệt của hai đường, mỗi dòng được chứng minh bằng lab ở các mục sau:

<div align="center">

| Khóa | Đường | Cách tìm $p$, $q$ | Điều kiện của FIPS 186-4 (mục 2.2) | $d$ | Kiểm cặp khóa |
|:---|:---|:---|:---|:---|:---:|
| 2 thừa số, từ 2048 bit | SP 800-56B | số nguyên tố phụ, FIPS 186-4 B.3.6 (mục 2.3) | cả ba | $e^{-1} \bmod \lambda(n)$ (mục 2.4) | có |
| Dưới 2048 bit, hay từ 3 thừa số | legacy | số ngẫu nhiên, sàng rồi Miller-Rabin (mục 2.3) | chỉ $\gcd(p - 1, e) = 1$ | $e^{-1} \bmod \varphi(n)$ (mục 2.4) | không |

</div>

Hai giới hạn được kiểm trước khi tìm số nguyên tố. Modulus ngắn nhất là 512 bit (`RSA_MIN_MODULUS_BITS`, [rsa.h L18](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/crypto/rsa.h#L18)). Số thừa số tối đa tùy độ dài: 2 dưới 1024 bit, 3 dưới 4096 bit, 4 dưới 8192 bit, và 5 từ 8192 bit ([rsa_mp.c L100-L115](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_mp.c#L100-L115)). Script dưới đây gọi `openssl genpkey` ở hai bên mỗi ranh giới, rồi in độ dài và số thừa số của khóa sinh được, hoặc dòng lỗi:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Smallest modulus and largest prime count that openssl genpkey accepts for RSA.
# Run: bash keygen_limits.sh   (writes no files)
try() {
    echo "bits $1, primes $2:"
    # stdout (the PEM key) and stderr (progress dots, errors) in one variable
    out=$(openssl genpkey -algorithm RSA -pkeyopt "rsa_keygen_bits:$1" \
        -pkeyopt "rsa_keygen_primes:$2" 2>&1)
    if grep -q 'BEGIN PRIVATE KEY' <<<"$out"; then
        openssl pkey -noout -text <<<"$out" | head -1
    else
        # drop the per-thread id in front of "error:"
        grep -E '^genpkey|error' <<<"$out" | sed 's/^[0-9A-F]*:error:/error:/'
    fi
}
try 511 2
try 512 2
try 1023 3
try 1024 3
try 2048 4
```

</details>

<details>
<summary>Output</summary>

```bash
bash keygen_limits.sh
# -> bits 511, primes 2:
# -> genpkey: Error setting rsa_keygen_bits:511 parameter:
# -> error:1C8000AB:Provider routines:rsa_gen_set_params:key size too small:../providers/implementations/keymgmt/rsa_kmgmt.c:514:
# -> bits 512, primes 2:
# -> Private-Key: (512 bit, 2 primes)
# -> bits 1023, primes 3:
# -> genpkey: Error generating RSA key
# -> error:020000A5:rsa routines:rsa_multiprime_keygen:key prime num invalid:../crypto/rsa/rsa_gen.c:102:
# -> bits 1024, primes 3:
# -> Private-Key: (1024 bit, 3 primes)
# -> bits 2048, primes 4:
# -> genpkey: Error generating RSA key
# -> error:020000A5:rsa routines:rsa_multiprime_keygen:key prime num invalid:../crypto/rsa/rsa_gen.c:102:
```

</details>

- `bits 511` bị từ chối ngay lúc đặt tham số, trước khi sinh khóa. Dòng lỗi đến từ phép kiểm `nbits < RSA_MIN_MODULUS_BITS` ở [rsa_kmgmt.c L513-L516](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/keymgmt/rsa_kmgmt.c#L513-L516).
- `bits 512` được nhận. Khóa 512 bit đi đường legacy vì ngắn hơn 2048 bit.
- `bits 1023, primes 3` và `bits 2048, primes 4` chỉ bị từ chối khi đã bắt đầu sinh khóa, ở phép kiểm số thừa số trong [rsa_gen.c L100-L104](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L100-L104). Provider lưu `primes` mà không kiểm ([rsa_kmgmt.c L518-L520](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/keymgmt/rsa_kmgmt.c#L518-L520)), nên thông báo là `Error generating RSA key` chứ không phải `Error setting`.
- `bits 1024, primes 3` được nhận: ranh giới là `bits < 1024`, nên khóa 1024 bit đã được có ba thừa số.

> Sinh được không có nghĩa là dùng được. Khóa 512 bit vẫn sinh ra bình thường, dù độ dài tối thiểu NIST cho phép để ký là 2048 bit ([public-key.md](../public-key/public-key.md) mục 11.3).

### 2.2. Điều kiện của $p$ và $q$

FIPS 186-4 phụ lục B.3.1 đặt các điều kiện sau lên $p$ và $q$. FIPS 186-5 (2023) thay thế FIPS 186-4 và giữ nguyên các điều kiện này ở phụ lục A.1.1:

$$
\gcd(p - 1,\; e) = \gcd(q - 1,\; e) = 1,
\qquad
\sqrt{2} \cdot 2^{b/2 - 1} \le p,\, q \le 2^{b/2} - 1,
\qquad
\lvert p - q \rvert > 2^{b/2 - 100}
$$

Mỗi điều kiện có một lý do riêng:

- **$\gcd(p - 1, e) = 1$** để $e$ có nghịch đảo modulo $p - 1$ và $q - 1$, tức để $d$ tồn tại (mục 4).
- **Cận dưới $\sqrt{2} \cdot 2^{b/2 - 1}$** bảo đảm $p \cdot q \ge 2 \cdot 2^{b - 2} = 2^{b - 1}$, nên $n$ dài đúng $b$ bit. Viết ở dạng byte, cận này là byte đầu `0xb5`, vì $\lfloor \sqrt{2} \cdot 128 \rfloor = 181$.
- **$|p - q|$ đủ lớn** để chặn phương pháp Fermat. Phương pháp này thử $a = \lceil \sqrt{n}\, \rceil$, $a + 1$, ... cho tới khi $a^{2} - n$ là số chính phương $c^{2}$, rồi lấy $p, q = a \pm c$. Khi $p$ và $q$ sát nhau, lần thử đầu đã thành công (mục 10.3).

Đường legacy chỉ kiểm điều kiện thứ nhất. Với mỗi thừa số vừa tìm được, nó gọi `BN_mod_inverse` để tìm nghịch đảo của thừa số đó trừ 1 modulo $e$. Nghịch đảo tồn tại khi và chỉ khi $\gcd(p - 1, e) = 1$, và không có thì nó tìm thừa số khác ([rsa_gen.c L217-L232](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L217-L232)). Nó không áp cận $\sqrt{2}$ và không kiểm $\lvert p - q \rvert$. Nó lấy số ngẫu nhiên có hai bit cao nhất bằng 1 (`BN_RAND_TOP_TWO`, [bn_prime.c L485-L487](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L485-L487)), nên mỗi thừa số $\ge \tfrac{3}{4} \cdot 2^{\ell}$ và có byte đầu từ `0xc0`. Tích hai thừa số khi đó $\ge \tfrac{9}{16} \cdot 2^{2\ell}$, nên $n$ có 4 bit đầu từ `0x9` trở lên. Đường legacy còn đổi chỗ để $p > q$ ([rsa_gen.c L314-L318](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L314-L318)), còn đường SP 800-56B giữ $p$, $q$ theo thứ tự sinh ra ([rsa_sp800_56b_gen.c L124-L148](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_gen.c#L124-L148)).

Chương trình dưới đây sinh khóa mới trên cả hai đường, rồi đo các quy tắc trên mỗi thừa số: độ dài, byte đầu, thứ tự, khoảng cách $|p - q|$ so với cận, và 4 bit đầu của $n$. Khoảng cách được đo đúng như `ossl_rsa_check_pminusq_diff` đo: số bit của $|p - q| - 1$ phải lớn hơn $b/2 - 100$ ([rsa_sp800_56b_check.c L242-L257](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_check.c#L242-L257)). Nhóm 3072 bit ba thừa số có mặt vì 3072 chia hết cho 3, nên ba thừa số dài bằng nhau:

<details>
<summary>Code</summary>

```cpp
// Size rules on the primes of fresh RSA keys from both OpenSSL key-generation
// paths: bit lengths, smallest top byte, |p - q|, order of the primes and the
// top 4 bits of n. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra keygen_sizes.cpp -o keygen_sizes -lcrypto && ./keygen_sizes
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

struct group_t {
    int bits;
    int primes;
    int keys;
};

static void die(const char* what) {
    std::fprintf(stderr, "error: %s\n", what);
    std::exit(1);
}

static EVP_PKEY* gen_key(int bits, int primes) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
    EVP_PKEY* pkey = nullptr;
    if (ctx == nullptr || EVP_PKEY_keygen_init(ctx) <= 0 ||
        EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, bits) <= 0 ||
        EVP_PKEY_CTX_set_rsa_keygen_primes(ctx, primes) <= 0 ||
        EVP_PKEY_generate(ctx, &pkey) <= 0)
        die("keygen");
    EVP_PKEY_CTX_free(ctx);
    return pkey;
}

static BIGNUM* get_bn(const EVP_PKEY* pkey, const char* name) {
    BIGNUM* bn = nullptr;
    if (EVP_PKEY_get_bn_param(pkey, name, &bn) != 1)
        die(name);
    return bn;
}

static const char* path_name(int bits, int primes) {
    if (primes == 2 && bits >= 2048)
        return "sp800-56b";
    return "legacy";
}

// The top 'width' bits of x as a word.
static unsigned long top_bits(const BIGNUM* x, int width, BIGNUM* tmp) {
    BN_rshift(tmp, x, BN_num_bits(x) - width);
    return BN_get_word(tmp);
}

static unsigned long isqrt(unsigned long v) {
    unsigned long r = 0;
    while ((r + 1) * (r + 1) <= v)
        r++;
    return r;
}

static void run_group(const group_t& g, unsigned long sqrt2_byte) {
    static const char* factor_names[] = {OSSL_PKEY_PARAM_RSA_FACTOR1,
                                         OSSL_PKEY_PARAM_RSA_FACTOR2,
                                         OSSL_PKEY_PARAM_RSA_FACTOR3};
    std::vector<int> min_len(g.primes, 1 << 20), max_len(g.primes, 0);
    std::vector<unsigned long> min_top(g.primes, 0xff);
    int below_c0 = 0, below_sqrt2 = 0;
    int min_diff_bits = g.bits;
    unsigned long min_nib = 0xf, max_nib = 0;
    int nib_8 = 0;
    std::map<std::string, int> orders;
    BIGNUM* tmp = BN_new();
    BIGNUM* diff = BN_new();

    for (int k = 0; k < g.keys; k++) {
        EVP_PKEY* pkey = gen_key(g.bits, g.primes);
        std::vector<BIGNUM*> pr(g.primes);
        for (int i = 0; i < g.primes; i++) {
            pr[i] = get_bn(pkey, factor_names[i]);
            int len = BN_num_bits(pr[i]);
            min_len[i] = std::min(min_len[i], len);
            max_len[i] = std::max(max_len[i], len);
            unsigned long top = top_bits(pr[i], 8, tmp);
            min_top[i] = std::min(min_top[i], top);
            if (top < 0xc0)
                below_c0++;
            if (top < sqrt2_byte)
                below_sqrt2++;
        }

        // Order label such as "1>2>3": prime indexes sorted by value, largest first.
        std::vector<int> idx(g.primes);
        for (int i = 0; i < g.primes; i++)
            idx[i] = i;
        std::sort(idx.begin(), idx.end(),
                  [&](int a, int b) { return BN_cmp(pr[a], pr[b]) > 0; });
        std::string label;
        for (int i = 0; i < g.primes; i++) {
            if (i > 0)
                label += ">";
            label += std::to_string(idx[i] + 1);
        }
        orders[label]++;

        if (g.primes == 2) {
            // Same quantity as ossl_rsa_check_pminusq_diff: bits(|p - q| - 1).
            BN_sub(diff, pr[0], pr[1]);
            BN_set_negative(diff, 0);
            BN_sub_word(diff, 1);
            min_diff_bits = std::min(min_diff_bits, BN_num_bits(diff));
        }

        BIGNUM* n = get_bn(pkey, OSSL_PKEY_PARAM_RSA_N);
        unsigned long nib = top_bits(n, 4, tmp);
        min_nib = std::min(min_nib, nib);
        max_nib = std::max(max_nib, nib);
        if (nib == 0x8)
            nib_8++;

        BN_free(n);
        for (BIGNUM* p : pr)
            BN_free(p);
        EVP_PKEY_free(pkey);
    }

    std::printf("%d-bit %d-prime (%s), %d keys:\n", g.bits, g.primes,
                path_name(g.bits, g.primes), g.keys);
    std::printf("  prime bits:");
    for (int i = 0; i < g.primes; i++)
        std::printf(" %d-%d", min_len[i], max_len[i]);
    std::printf("\n  min top byte:");
    for (int i = 0; i < g.primes; i++)
        std::printf(" 0x%02lx", min_top[i]);
    std::printf("; primes below 0xc0: %d, below 0x%02lx: %d\n", below_c0, sqrt2_byte,
                below_sqrt2);
    std::printf("  order (prime index, largest first):");
    for (const auto& kv : orders)
        std::printf(" %s: %d", kv.first.c_str(), kv.second);
    std::printf("\n");
    if (g.primes == 2)
        std::printf("  min bits(|p - q| - 1) = %d, bound nbits/2 - 100 = %d\n", min_diff_bits,
                    g.bits / 2 - 100);
    std::printf("  top 4 bits of n: min 0x%lx, max 0x%lx, 0x8 in %d keys\n", min_nib, max_nib,
                nib_8);
    BN_free(tmp);
    BN_free(diff);
}

int main() {
    // FIPS 186-4 B.3.1: p, q >= sqrt(2) * 2^(nlen/2 - 1), so the top byte of a
    // nlen/2-bit prime is at least floor(sqrt(2) * 128) = isqrt(2 * 128 * 128).
    unsigned long sqrt2_byte = isqrt(2UL * 128 * 128);
    std::printf("floor(sqrt(2) * 128) = %lu = 0x%02lx\n", sqrt2_byte, sqrt2_byte);
    const std::vector<group_t> groups = {
        {1024, 2, 200}, {2048, 3, 200}, {3072, 3, 100}, {2048, 2, 200}, {4096, 2, 20}};
    for (const group_t& g : groups)
        run_group(g, sqrt2_byte);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra keygen_sizes.cpp -o keygen_sizes -lcrypto && ./keygen_sizes
# -> floor(sqrt(2) * 128) = 181 = 0xb5
# -> 1024-bit 2-prime (legacy), 200 keys:
# ->   prime bits: 512-512 512-512
# ->   min top byte: 0xc0 0xc0; primes below 0xc0: 0, below 0xb5: 0
# ->   order (prime index, largest first): 1>2: 200
# ->   min bits(|p - q| - 1) = 498, bound nbits/2 - 100 = 412
# ->   top 4 bits of n: min 0x9, max 0xf, 0x8 in 0 keys
# -> 2048-bit 3-prime (legacy), 200 keys:
# ->   prime bits: 683-683 683-683 682-682
# ->   min top byte: 0xc8 0xc0 0xc1; primes below 0xc0: 0, below 0xb5: 0
# ->   order (prime index, largest first): 1>2>3: 200
# ->   top 4 bits of n: min 0x9, max 0xf, 0x8 in 0 keys
# -> 3072-bit 3-prime (legacy), 100 keys:
# ->   prime bits: 1024-1024 1024-1024 1024-1024
# ->   min top byte: 0xc8 0xc0 0xc0; primes below 0xc0: 0, below 0xb5: 0
# ->   order (prime index, largest first): 1>2>3: 32 1>3>2: 28 3>1>2: 40
# ->   top 4 bits of n: min 0x9, max 0xf, 0x8 in 0 keys
# -> 2048-bit 2-prime (sp800-56b), 200 keys:
# ->   prime bits: 1024-1024 1024-1024
# ->   min top byte: 0xb6 0xb5; primes below 0xc0: 50, below 0xb5: 0
# ->   order (prime index, largest first): 1>2: 106 2>1: 94
# ->   min bits(|p - q| - 1) = 1016, bound nbits/2 - 100 = 924
# ->   top 4 bits of n: min 0x8, max 0xf, 0x8 in 5 keys
# -> 4096-bit 2-prime (sp800-56b), 20 keys:
# ->   prime bits: 2048-2048 2048-2048
# ->   min top byte: 0xb9 0xb8; primes below 0xc0: 8, below 0xb5: 0
# ->   order (prime index, largest first): 1>2: 11 2>1: 9
# ->   min bits(|p - q| - 1) = 2042, bound nbits/2 - 100 = 1948
# ->   top 4 bits of n: min 0x8, max 0xe, 0x8 in 1 keys
```

</details>

- `floor(sqrt(2) * 128) = 181 = 0xb5` là byte đầu nhỏ nhất mà cận $\sqrt{2} \cdot 2^{\ell - 1}$ cho phép. OpenSSL không tính $\sqrt{2}$. Nó lưu sẵn 256 bit đầu của $1/\sqrt{2}$, word cao nhất là `0xB504F333F9DE6484` ([bn_rsa_fips186_4.c L37-L40](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_rsa_fips186_4.c#L37-L40)). Số này được dịch trái thành số $\ell$ bit gọi là `base`. Điểm xuất phát $X$ của phép tìm thừa số (mục 2.3 bước 2) bằng `base` cộng một số ngẫu nhiên nhỏ hơn $2^{\ell}$ - `base` ([bn_rsa_fips186_4.c L270-L287](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_rsa_fips186_4.c#L270-L287), [L307-L314](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_rsa_fips186_4.c#L307-L314)).
- `prime bits` của đường legacy theo cách chia độ dài ở [rsa_gen.c L116-L121](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L116-L121): 512 + 512, rồi 683 + 683 + 682 vì phần dư của 2048 chia 3 dồn cho hai thừa số đầu, rồi 1024 × 3. Đường SP 800-56B luôn cho đúng $b/2$ bit.
- `min top byte` của đường legacy nhỏ nhất là `0xc0`, và không thừa số nào trong 400 + 600 + 300 thừa số có byte đầu nhỏ hơn. Sàng chỉ cộng thêm một số chẵn nhỏ vào số ngẫu nhiên, và rút số mới nếu độ dài đổi ([bn_prime.c L497-L522](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L497-L522)), nên byte đầu không xuống dưới `0xc0`.
- `min top byte` của đường SP 800-56B nhỏ nhất là `0xb5`. Trong 400 thừa số của khóa 2048 bit có 50 thừa số, và trong 40 thừa số của khóa 4096 bit có 8 thừa số, mang byte đầu từ `0xb5` tới `0xbf`. Đường legacy không bao giờ cho ra khoảng này: khoảng lấy mẫu của SP 800-56B rộng hơn ở phía dưới.
- `order` của khóa legacy hai thừa số là `1>2: 200`, do phép đổi chỗ ở trên. Khóa ba thừa số 2048 bit luôn có `1>2>3`, nhưng khóa 3072 bit thì không. Phép đổi chỗ chỉ so $p$ với $q$. Ở 2048 bit, thừa số thứ ba luôn nhỏ nhất chỉ vì nó ngắn hơn một bit. Ở 3072 bit, nó rơi vào cả ba vị trí với số lần gần bằng nhau (32, 28 và 40).
- `order` của đường SP 800-56B là 106/94 và 11/9: không có phép đổi chỗ, nên khoảng một nửa số khóa có $p < q$. Code nào giả định $p > q$ thì sai với các khóa này.
- `min bits(|p - q| - 1)` là 1016 so với cận 924, và 2042 so với cận 1948. Hai số ngẫu nhiên rút từ một khoảng rộng cỡ $2^{\ell - 2}$ gần như không bao giờ sát nhau tới $2^{\ell - 100}$. Phép kiểm này chỉ là lưới an toàn, và lab ở mục 2.3 chạy 1000 khóa không gặp lần nào phải sinh lại $q$. Dòng của nhóm legacy 1024 bit chỉ để so sánh, vì đường legacy không có phép kiểm này.
- `top 4 bits of n` của đường legacy luôn từ `0x9` tới `0xf`. Với hai thừa số, cận $\tfrac{9}{16}$ ở trên đã đủ. Với ba thừa số, [rsa_gen.c L268-L304](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L268-L304) sinh lại thừa số cuối khi tích có 4 bit đầu nhỏ hơn `0x9`.
- `top 4 bits of n` của đường SP 800-56B có `0x8` ở 5 trong 200 khóa 2048 bit và 1 trong 20 khóa 4096 bit. Cận $\sqrt{2}$ chỉ bảo đảm $n \ge 2^{b - 1}$, tức 4 bit đầu từ `0x8`. Vậy không đoán được đường sinh khóa từ 4 bit đầu của $n$.

### 2.3. Tìm số nguyên tố

Cả hai đường đều tìm số nguyên tố theo cùng một ý: lấy số lẻ ngẫu nhiên, loại nhanh các số có ước nhỏ, rồi kiểm số còn lại bằng Miller-Rabin. Số lần thử dự đoán được từ định lý số nguyên tố (prime number theorem). Gần $2^{\ell}$, cứ khoảng $\ell \ln 2$ số có một số nguyên tố, nên trong các số lẻ thì cứ khoảng $\ell \ln 2 / 2$ số có một số nguyên tố:

$$
\text{odd numbers per prime} \approx \frac{\ell \ln 2}{2},
\qquad
\text{tested by Miller-Rabin} \approx \frac{\ell \ln 2}{2} \cdot \prod_{i} \Big(1 - \frac{1}{p_i}\Big)
$$

Tích $\prod (1 - 1/p_i)$ chạy trên các số nguyên tố lẻ nhỏ $p_i$ dùng để chia thử (trial division). Nó là tỉ lệ số lẻ không chia hết cho số nào trong đó, tức tỉ lệ còn lại sau bước chia thử. Số $p_i$ được dùng tùy độ dài: `calc_trial_divisions` trả 64 cho số tới 512 bit, 128 tới 1024 bit, 384 tới 2048 bit và 1024 tới 4096 bit ([bn_prime.c L74-L85](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L74-L85)). Bảng `primes[]` bắt đầu bằng 2, mà số lẻ thì không cần chia cho 2. Các vòng chia thử vì vậy bắt đầu từ `i = 1` ([bn_prime.c L296](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L296), [L492](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L492)), nên số ước thực sự được thử ít hơn một: 63, 127, 383 hay 1023.

**Miller-Rabin.** Viết $w - 1 = 2^{a} \cdot m$ với $m$ lẻ, theo tên biến của FIPS 186-4 phụ lục C.3.1. Một vòng (round) chọn một cơ số ngẫu nhiên $x$ với $1 < x < w - 1$, tính $z = x^{m} \bmod w$, rồi bình phương $z$ tối đa $a - 1$ lần. Số $w$ qua vòng đó khi $z = 1$ ngay từ đầu, hoặc khi $z = w - 1$ ở một bước nào đó (FIPS 186-4 phụ lục C.3.1). Số nguyên tố luôn qua mọi vòng. Một hợp số qua một vòng với xác suất tối đa 1/4 (HAC Fact 4.25), nên chạy nhiều vòng với cơ số khác nhau. Bản thân thuật toán và lý do của cận 1/4 sẽ viết ở `security/prime/`.

OpenSSL chạy 64 vòng cho số tới 2048 bit, và 128 vòng cho số dài hơn ([bn_prime.c L87-L99](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L87-L99)). Comment ở đó ghi 64 vòng cho tỉ lệ dương tính giả $2^{-128}$, tức $(1/4)^{64}$. FIPS đòi ít hơn nhiều. Bảng C.2 của FIPS 186-4 đòi 5 vòng cho $p$, $q$ dài 1024 bit, với xác suất lỗi $2^{-112}$. Bảng B.1 của FIPS 186-5 đòi 2 vòng cho $p$, $q$ dài 2048 bit, với xác suất lỗi $2^{-100}$. Các con số FIPS này tính cho số được chọn ngẫu nhiên đều trong các số lẻ (FIPS 186-4 phụ lục F.1), không phải cận xấu nhất 1/4 mỗi vòng.

**Đường legacy.** `BN_generate_prime_ex2` lặp ba bước ([bn_prime.c L157-L177](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L157-L177)):

1. `probable_prime` rút một số $\ell$ bit ngẫu nhiên, lẻ, có hai bit cao bằng 1. Nó tính số dư của số đó cho từng $p_i$, rồi tăng số đó từng bước 2 cho tới khi không còn số dư nào bằng 0. Đây là sàng (sieve), một dạng chia thử chạy trên số dư ([bn_prime.c L477-L525](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L477-L525)).
2. Số qua sàng được kiểm 64 vòng Miller-Rabin, không chia thử thêm (`do_trial_division = 0`).
3. Trượt Miller-Rabin thì quay lại bước 1 với một số ngẫu nhiên mới.

Có số nguyên tố rồi, `rsa_multiprime_keygen` còn kiểm $\gcd(p - 1, e) = 1$ bằng cách tính nghịch đảo của $p - 1$ modulo $e$, và tìm số khác nếu không có nghịch đảo ([rsa_gen.c L216-L231](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L216-L231)).

Mỗi bước trên báo ra ngoài qua callback `BN_GENCB`. Callback nhận một cặp số: $(0, c)$ khi một số qua sàng sắp được kiểm Miller-Rabin ([bn_prime.c L167](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L167)), $(1, i)$ khi vòng thứ $i$ qua ([bn_prime.c L449](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L449)). Vòng trượt không báo gì. Chương trình dưới đây sinh 5000 số nguyên tố mỗi cỡ bằng `BN_generate_prime_ex`, đếm các sự kiện đó cho từng số, rồi so với công thức ở trên:

<details>
<summary>Code</summary>

```cpp
// Legacy prime search (BN_generate_prime_ex, used by RSA keygen below 2048 bits):
// counts the candidates that reach Miller-Rabin and the rounds each one passes,
// then compares the mean with the prime number theorem and the sieve.
// BN_generate_prime_ex is not deprecated. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra search_legacy.cpp -o search_legacy -lcrypto
//   ./search_legacy 512 5000 && ./search_legacy 1024 5000
#include <openssl/bn.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

struct search_log {
    int candidates = 0;          // events (0, c): one per sieve survivor
    std::vector<int> passed;     // rounds passed by each candidate, events (1, i)
    int found_events = 0;        // events (2, i)
};

static int on_event(int a, int b, BN_GENCB* cb) {
    search_log* log = static_cast<search_log*>(BN_GENCB_get_arg(cb));
    if (a == 0) {
        log->candidates++;
        log->passed.push_back(0);
    } else if (a == 1 && b >= 0) {
        log->passed.back()++;
    } else if (a == 2) {
        log->found_events++;
    }
    return 1;
}

// calc_trial_divisions() in crypto/bn/bn_prime.c
static int trial_divisions(int bits) {
    if (bits <= 512)
        return 64;
    if (bits <= 1024)
        return 128;
    if (bits <= 2048)
        return 384;
    if (bits <= 4096)
        return 1024;
    return 2048;
}

// first n primes, the same list as primes[] in crypto/bn/bn_prime.h
static std::vector<int> small_primes(int n) {
    std::vector<int> out;
    for (int x = 2; (int)out.size() < n; x++) {
        bool prime = true;
        for (int p : out) {
            if (p * p > x)
                break;
            if (x % p == 0) {
                prime = false;
                break;
            }
        }
        if (prime)
            out.push_back(x);
    }
    return out;
}

int main(int argc, char** argv) {
    int bits = argc > 1 ? std::atoi(argv[1]) : 1024;
    int runs = argc > 2 ? std::atoi(argv[2]) : 200;

    int t = trial_divisions(bits);
    std::vector<int> primes = small_primes(t);
    double survive = 1.0;
    for (int i = 1; i < t; i++)  // the sieve skips primes[0] = 2
        survive *= 1.0 - 1.0 / primes[i];
    double odd_per_prime = bits * std::log(2.0) / 2.0;
    double predicted = odd_per_prime * survive;

    std::vector<int> tested;
    long composites = 0, composite_rounds = 0, composite_max = 0;
    int prime_min = 1 << 30, prime_max = 0, found_events = 0;
    BIGNUM* p = BN_new();
    BN_GENCB* cb = BN_GENCB_new();
    for (int r = 0; r < runs; r++) {
        search_log log;
        BN_GENCB_set(cb, on_event, &log);
        if (!BN_generate_prime_ex(p, bits, 0, nullptr, nullptr, cb))
            return 1;
        tested.push_back(log.candidates);
        found_events += log.found_events;
        int last = log.passed.back();
        prime_min = std::min(prime_min, last);
        prime_max = std::max(prime_max, last);
        for (size_t i = 0; i + 1 < log.passed.size(); i++) {
            composites++;
            composite_rounds += log.passed[i];
            composite_max = std::max<long>(composite_max, log.passed[i]);
        }
    }

    double sum = 0;
    for (int c : tested)
        sum += c;
    double mean = sum / runs;
    double var = 0;
    for (int c : tested)
        var += (c - mean) * (c - mean);
    double sd = std::sqrt(var / (runs - 1));
    double se = sd / std::sqrt((double)runs);
    std::sort(tested.begin(), tested.end());

    std::printf("prime bits %d, primes generated %d\n", bits, runs);
    std::printf("trial division: %d odd primes, 3..%d (calc_trial_divisions = %d)\n", t - 1,
                primes[t - 1], t);
    std::printf("odd numbers per prime, bits * ln2 / 2      = %.1f\n", odd_per_prime);
    std::printf("fraction surviving the sieve, prod(1-1/p) = %.4f\n", survive);
    std::printf("predicted MR-tested candidates per prime   = %.1f\n", predicted);
    std::printf("measured: mean %.1f (std error %.1f), median %d, std deviation %.1f, "
                "min %d, max %d\n",
                mean, se, tested[runs / 2], sd, tested.front(), tested.back());
    std::printf("measured / predicted = %.3f, (measured - predicted) / std error = %.1f\n",
                mean / predicted, (mean - predicted) / se);
    // each candidate is prime with probability 1/predicted: a geometric count
    std::printf("geometric model: median %.0f, std deviation %.1f\n",
                std::ceil(std::log(0.5) / std::log(1.0 - 1.0 / predicted)),
                std::sqrt(predicted * (predicted - 1.0)));
    std::printf("rounds passed by the prime found: min %d, max %d\n", prime_min, prime_max);
    std::printf("composite candidates: %ld, rounds they passed: total %ld, max %ld\n",
                composites, composite_rounds, composite_max);
    std::printf("events (2, i) seen: %d\n", found_events);
    BN_GENCB_free(cb);
    BN_free(p);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra search_legacy.cpp -o search_legacy -lcrypto && ./search_legacy 512 5000 && ./search_legacy 1024 5000
# -> prime bits 512, primes generated 5000
# -> trial division: 63 odd primes, 3..311 (calc_trial_divisions = 64)
# -> odd numbers per prime, bits * ln2 / 2      = 177.4
# -> fraction surviving the sieve, prod(1-1/p) = 0.1937
# -> predicted MR-tested candidates per prime   = 34.4
# -> measured: mean 34.5 (std error 0.5), median 24, std deviation 34.2, min 1, max 282
# -> measured / predicted = 1.004, (measured - predicted) / std error = 0.3
# -> geometric model: median 24, std deviation 33.9
# -> rounds passed by the prime found: min 64, max 64
# -> composite candidates: 167516, rounds they passed: total 0, max 0
# -> events (2, i) seen: 0
# -> prime bits 1024, primes generated 5000
# -> trial division: 127 odd primes, 3..719 (calc_trial_divisions = 128)
# -> odd numbers per prime, bits * ln2 / 2      = 354.9
# -> fraction surviving the sieve, prod(1-1/p) = 0.1697
# -> predicted MR-tested candidates per prime   = 60.2
# -> measured: mean 60.8 (std error 0.9), median 42, std deviation 61.4, min 1, max 549
# -> measured / predicted = 1.010, (measured - predicted) / std error = 0.7
# -> geometric model: median 42, std deviation 59.7
# -> rounds passed by the prime found: min 64, max 64
# -> composite candidates: 299114, rounds they passed: total 0, max 0
# -> events (2, i) seen: 0
```

</details>

- `63 odd primes, 3..311` và `127 odd primes, 3..719` là các ước dùng trong sàng: `calc_trial_divisions` trả 64 và 128, trừ số 2.
- `177.4` và `354.9` là $\ell \ln 2 / 2$. `0.1937` và `0.1697` là tích $\prod (1 - 1/p_i)$. Tích hai số cho dự đoán `34.4` và `60.2` số được kiểm Miller-Rabin cho mỗi số nguyên tố.
- `measured: mean 34.5` và `60.8` lệch dự đoán 0.3 và 0.7 lần sai số chuẩn (standard error).
- Mỗi số thử là số nguyên tố với xác suất gần như cố định, nên số lần thử theo phân phối hình học (geometric distribution). Vì vậy độ lệch chuẩn gần bằng trung bình (61.4 so với 60.8), trung vị nhỏ hơn trung bình (42 so với 60.8), và đuôi dài tới 549 lần thử. Mô hình hình học cho đúng hai trung vị 24 và 42.
- `rounds passed by the prime found: min 64, max 64`: mọi số nguyên tố trả về đã qua đúng 64 vòng.
- `composite candidates: 167516` và `299114`, `rounds they passed: total 0`: không hợp số nào qua sàng mà qua nổi một vòng. Mỗi hợp số chỉ tốn một phép mũ, còn số nguyên tố tìm được tốn 64 phép mũ.
- `events (2, i) seen: 0`: man page BN_generate_prime(3) ghi callback $(2, i)$ được gọi "when a prime has been found", nhưng trong `BN_generate_prime_ex2` nó chỉ được gọi ở nhánh safe prime ([bn_prime.c L198](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L198)). Callback dùng để báo tiến độ nên đếm $(1, i)$, không chờ $(2, i)$.

Cũng man page đó ghi tỉ lệ lỗi tối đa $2^{-128}$, và ước tính cho số ngẫu nhiên 1024 bit là $2^{-435}$ ([BN_generate_prime.pod L67-L71](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/BN_generate_prime.pod#L67-L71)). Kết quả 0 hợp số qua một vòng phù hợp với các con số đó.

**Đường SP 800-56B.** Mỗi thừa số đi qua ba bước của FIPS 186-4 phụ lục B.3.6 và C.9:

1. Tìm hai số nguyên tố phụ (auxiliary prime) $r_1$ và $r_2$. Với khóa 2048 bit, mỗi số dài ít nhất 141 bit. Khóa 3072 bit dùng 171 bit, khóa 4096 bit dùng 201 bit ([bn_rsa_fips186_4.c L60-L68](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_rsa_fips186_4.c#L60-L68)). Mỗi số phụ được tìm bằng cách thử các số lẻ liên tiếp từ một số ngẫu nhiên. Mỗi số thử qua `BN_check_prime`, tức chia thử rồi 64 vòng Miller-Rabin ([bn_rsa_fips186_4.c L105-L131](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_rsa_fips186_4.c#L105-L131)).
2. Dựng $R$ sao cho $R \equiv 1 \pmod{2 r_1}$ và $R \equiv -1 \pmod{r_2}$. Code kiểm trước $\gcd(2 r_1, r_2) = 1$. Khi đó, theo định lý số dư Trung Hoa (CRT, mục 4.2), hai đồng dư này có đúng một nghiệm modulo $2 r_1 r_2$. Code tính nghiệm đó bằng $R = (r_2^{-1} \bmod 2 r_1) \cdot r_2 - ((2 r_1)^{-1} \bmod r_2) \cdot 2 r_1$, rồi cộng $2 r_1 r_2$ nếu $R$ âm ([L289-L304](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_rsa_fips186_4.c#L289-L304)). Lấy $X$ ngẫu nhiên trong khoảng $[2^{\ell}/\sqrt{2},\; 2^{\ell})$, rồi đặt $Y = X + ((R - X) \bmod 2 r_1 r_2)$. $Y$ là số đầu tiên từ $X$ trở lên đồng dư với $R$ modulo $2 r_1 r_2$ ([bn_rsa_fips186_4.c L288-L318](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_rsa_fips186_4.c#L288-L318)).
3. Thử lần lượt $Y$, $Y + 2 r_1 r_2$, $Y + 4 r_1 r_2$, ... Mỗi số thử trước hết phải có $\gcd(Y - 1, e) = 1$, rồi mới qua `BN_check_prime` ([bn_rsa_fips186_4.c L331-L346](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_rsa_fips186_4.c#L331-L346)). Khi $Y$ dài quá $\ell$ bit thì rút $X$ mới ([L322-L328](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_rsa_fips186_4.c#L322-L328)). Mỗi $X$ được thử tối đa $5\ell$ số ([L306](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_rsa_fips186_4.c#L306), [L320](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_rsa_fips186_4.c#L320)). Thử hết $5\ell$ số mà chưa ra thì hàm trả lỗi ([L344-L346](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_rsa_fips186_4.c#L344-L346)). Lỗi này đi thẳng tới `err` của `ossl_rsa_sp800_56b_generate_key` ([rsa_sp800_56b_gen.c L393-L394](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_gen.c#L393-L394)). Vòng lặp ngoài ở đó chỉ lặp lại khi $d$ quá nhỏ (mục 2.4), nên lần sinh khóa thất bại và chương trình gọi phải tự gọi lại.

Số tìm được có $r_1$ là ước của $p - 1$ và $r_2$ là ước của $p + 1$. Điều kiện này chặn thuật toán phân tích $p - 1$ của Pollard và thuật toán $p + 1$, hai thuật toán chỉ nhanh khi $p - 1$ hay $p + 1$ gồm toàn ước nhỏ. HAC Note 8.8 nhận xét rằng số nguyên tố ngẫu nhiên đủ lớn vốn đã có các ước lớn như vậy, nên điều kiện này thêm rất ít an toàn. Tìm xong $p$, đường này tìm $q$ cùng cách, rồi kiểm $|X_p - X_q|$ và $|p - q|$. Nếu một trong hai không lớn hơn $2^{\ell - 100}$, nó chỉ tìm lại $q$ ([rsa_sp800_56b_gen.c L124-L148](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_gen.c#L124-L148)).

Bước 3 đi theo cấp số cộng có công sai $2 r_1 r_2$. Công sai này không chia hết cho số nguyên tố lẻ nhỏ nào, nên số dư của $Y$ cho mỗi $p_i$ vẫn phân bố đều, và công thức đếm ở trên vẫn đúng. Chương trình dưới đây sinh 1000 khóa RSA-2048 với callback. Nó tách dòng sự kiện thành phần tìm số phụ và phần tìm $p$, $q$, rồi đếm số lần thử của từng phần:

<details>
<summary>Code</summary>

```cpp
// SP 800-56B prime search (RSA keygen, 2 primes, 2048 bits and more): parses the
// BN_GENCB event stream of EVP_PKEY_keygen into auxiliary primes and the primes
// p, q, and compares the counts with the prime number theorem and trial division.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra search_sp.cpp -o search_sp -lcrypto
//   ./search_sp 2048 1000
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

struct search_part {
    long candidates = 0;       // odd numbers looked at: events (0, i) or (0, 2)
    long survivors = 0;        // passed trial division: events (1, -1)
    std::vector<int> passed;   // MR rounds passed per survivor: events (1, i)
};

struct key_log {
    std::vector<search_part> aux;    // 4 per key: p1, p2, q1, q2
    std::vector<search_part> big;    // 2 per key: p, q (more if q is redone)
    int aux_left = 2;                // aux primes still to find for this prime
    search_part* cur = nullptr;
};

static int on_event(EVP_PKEY_CTX* ctx) {
    key_log* log = static_cast<key_log*>(EVP_PKEY_CTX_get_app_data(ctx));
    int a = EVP_PKEY_CTX_get_keygen_info(ctx, 0);
    int b = EVP_PKEY_CTX_get_keygen_info(ctx, 1);
    if (a == 0) {
        if (log->cur == nullptr) {
            if (log->aux_left > 0) {
                log->aux.emplace_back();
                log->cur = &log->aux.back();
            } else {
                log->big.emplace_back();
                log->cur = &log->big.back();
            }
        }
        log->cur->candidates++;
    } else if (a == 1 && b == -1) {
        log->cur->survivors++;
        log->cur->passed.push_back(0);
    } else if (a == 1) {
        log->cur->passed.back()++;
    } else if (a == 2) {  // aux prime found
        log->aux_left--;
        log->cur = nullptr;
    } else if (a == 3) {  // p or q found
        log->aux_left = 2;
        log->cur = nullptr;
    }
    return 1;
}

// calc_trial_divisions() in crypto/bn/bn_prime.c
static int trial_divisions(int bits) {
    if (bits <= 512)
        return 64;
    if (bits <= 1024)
        return 128;
    if (bits <= 2048)
        return 384;
    if (bits <= 4096)
        return 1024;
    return 2048;
}

// product of (1 - 1/p) over primes[1 .. t-1], the odd primes trial division uses
static double survive(int t) {
    std::vector<int> primes;
    for (int x = 2; (int)primes.size() < t; x++) {
        bool prime = true;
        for (int p : primes) {
            if (p * p > x)
                break;
            if (x % p == 0) {
                prime = false;
                break;
            }
        }
        if (prime)
            primes.push_back(x);
    }
    double s = 1.0;
    for (int i = 1; i < t; i++)
        s *= 1.0 - 1.0 / primes[i];
    return s;
}

// bn_rsa_fips186_5_aux_prime_min_size() in crypto/bn/bn_rsa_fips186_4.c
static int aux_bits(int nbits) {
    if (nbits >= 4096)
        return 201;
    if (nbits >= 3072)
        return 171;
    return 141;
}

static void report(const char* name, const std::vector<search_part>& parts, int bits) {
    int t = trial_divisions(bits);
    double odd = bits * std::log(2.0) / 2.0;
    double s = survive(t);
    double cand = 0, surv = 0, cand_sq = 0;
    long composite = 0, composite_rounds = 0, prime_min = 1 << 30, prime_max = 0;
    for (const search_part& p : parts) {
        cand += p.candidates;
        cand_sq += (double)p.candidates * p.candidates;
        surv += p.survivors;
        prime_min = std::min<long>(prime_min, p.passed.back());
        prime_max = std::max<long>(prime_max, p.passed.back());
        for (size_t i = 0; i + 1 < p.passed.size(); i++) {
            composite++;
            composite_rounds += p.passed[i];
        }
    }
    double n = (double)parts.size();
    double mean = cand / n;
    double se = std::sqrt((cand_sq / n - mean * mean) / (n - 1));
    std::printf("%s: %zu primes of %d bits, trial division by %d odd primes\n", name,
                parts.size(), bits, t - 1);
    std::printf("  odd candidates per prime: mean %.1f (std error %.1f), predicted %.1f, "
                "ratio %.3f, z %.1f\n",
                mean, se, odd, mean / odd, (mean - odd) / se);
    std::printf("  survivors of trial division: mean %.1f, predicted %.1f * %.4f = %.1f, "
                "ratio %.3f\n",
                surv / n, odd, s, odd * s, surv / n / (odd * s));
    std::printf("  MR rounds passed by the prime: min %ld, max %ld\n", prime_min, prime_max);
    std::printf("  composites tested by MR: %ld, rounds they passed: %ld\n", composite,
                composite_rounds);
}

int main(int argc, char** argv) {
    int nbits = argc > 1 ? std::atoi(argv[1]) : 2048;
    int keys = argc > 2 ? std::atoi(argv[2]) : 100;
    std::vector<search_part> aux, big;
    int redone = 0;
    for (int k = 0; k < keys; k++) {
        key_log log;
        EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
        EVP_PKEY* pkey = nullptr;
        if (ctx == nullptr || EVP_PKEY_keygen_init(ctx) <= 0 ||
            EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, nbits) <= 0)
            return 1;
        EVP_PKEY_CTX_set_app_data(ctx, &log);
        EVP_PKEY_CTX_set_cb(ctx, on_event);
        if (EVP_PKEY_keygen(ctx, &pkey) <= 0)
            return 1;
        if (log.big.size() != 2)
            redone++;
        aux.insert(aux.end(), log.aux.begin(), log.aux.end());
        big.insert(big.end(), log.big.begin(), log.big.end());
        EVP_PKEY_free(pkey);
        EVP_PKEY_CTX_free(ctx);
    }
    std::printf("RSA-%d keys: %d, keys with a regenerated prime: %d\n", nbits, keys, redone);
    report("auxiliary primes", aux, aux_bits(nbits));
    report("primes p, q", big, nbits / 2);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra search_sp.cpp -o search_sp -lcrypto && ./search_sp 2048 1000
# -> RSA-2048 keys: 1000, keys with a regenerated prime: 0
# -> auxiliary primes: 4000 primes of 141 bits, trial division by 63 odd primes
# ->   odd candidates per prime: mean 48.5 (std error 0.8), predicted 48.9, ratio 0.992, z -0.5
# ->   survivors of trial division: mean 9.6, predicted 48.9 * 0.1937 = 9.5, ratio 1.014
# ->   MR rounds passed by the prime: min 64, max 64
# ->   composites tested by MR: 34371, rounds they passed: 0
# -> primes p, q: 2000 primes of 1024 bits, trial division by 127 odd primes
# ->   odd candidates per prime: mean 354.7 (std error 7.9), predicted 354.9, ratio 0.999, z -0.0
# ->   survivors of trial division: mean 60.4, predicted 354.9 * 0.1697 = 60.2, ratio 1.002
# ->   MR rounds passed by the prime: min 64, max 64
# ->   composites tested by MR: 118745, rounds they passed: 0
```

</details>

- `keys with a regenerated prime: 0`: không khóa nào phải tìm lại $q$ vì $|p - q|$, hay tìm lại cả cặp vì $d$ quá nhỏ (mục 2.4). Mỗi khóa có đúng 4 số phụ và 2 thừa số, nên có 4000 và 2000 số.
- Số phụ 141 bit: trung bình `48.5` số lẻ mỗi số, so với dự đoán $141 \ln 2 / 2$ = `48.9`, lệch 0.5 lần sai số chuẩn. Trung bình `9.6` số qua chia thử, so với dự đoán `9.5`.
- $p$ và $q$: trung bình `354.7` số $Y$ mỗi thừa số, so với `354.9`. Trung bình `60.4` số qua chia thử, so với `60.2`. Đường SP 800-56B và đường legacy tốn số lần thử như nhau. Chúng khác nhau ở giá của mỗi lần thử (mục 2.5).
- `MR rounds passed by the prime: min 64, max 64` và `rounds they passed: 0`: giống đường legacy, 34371 hợp số ở phần số phụ và 118745 hợp số ở phần $p$, $q$ đều trượt ngay vòng đầu.

Giới hạn $5\ell$ ở bước 3 hiếm khi bị chạm. Mỗi số $Y$ là số nguyên tố với xác suất gần như cố định, khoảng $1/354.7$ theo lab trên. Vậy xác suất $5\ell$ số liên tiếp đều không phải số nguyên tố là $(1 - 1/354.7)^{5\ell}$. Lệnh dưới đây tính số đó với $\ell = 1024$:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Chance that one prime search of the SP 800-56B path tries all 5 * l numbers
# Y without finding a prime (l = 1024 for RSA-2048), from the measured mean
# of 354.7 numbers Y per prime in the search_sp Output above. Run:
#   bash search_limit.sh
python3 -c '
c, l = 354.7, 1024
f = (1 - 1 / c) ** (5 * l)
print(f"limit 5 * l = {5 * l} numbers Y, mean per prime {c}")
print(f"P(no prime in {5 * l}) = {f:.2e} per prime, {2 * f:.2e} per key")
'
```

</details>

<details>
<summary>Output</summary>

```bash
bash search_limit.sh
# -> limit 5 * l = 5120 numbers Y, mean per prime 354.7
# -> P(no prime in 5120) = 5.27e-07 per prime, 1.05e-06 per key
```

</details>

Cỡ một trong một triệu lần sinh khóa RSA-2048 sẽ thất bại vì giới hạn này. Lần sinh khóa đó trả lỗi chứ không tự thử lại, nên code sinh khóa nên coi lỗi này là lỗi tạm thời và gọi lại.

### 2.4. Số mũ $d$ và các số CRT

Có $p$ và $q$ rồi, hai đường tính $d$ theo hai modulo khác nhau:

- **Đường legacy** lấy $d = e^{-1} \bmod \varphi(n)$, với $\varphi(n) = \prod (p_i - 1)$. Biến `r0` là tích các $p_i - 1$ ([rsa_gen.c L322-L339](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L322-L339)), rồi `BN_mod_inverse(rsa->d, rsa->e, pr0, ctx)` tính $d$ ([rsa_gen.c L341-L354](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L341-L354)). Không có điều kiện nào trên độ dài của $d$.
- **Đường SP 800-56B** lấy $d = e^{-1} \bmod \lambda(n)$, với $\lambda(n) = \mathrm{lcm}(p - 1, q - 1)$. Nó từ chối $d$ dài không quá $b/2$ bit ([rsa_sp800_56b_gen.c L253-L276](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_gen.c#L253-L276)), và khi đó vòng lặp ngoài tìm lại cả $p$ lẫn $q$ ([rsa_sp800_56b_gen.c L391-L402](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_gen.c#L391-L402)). Đây là điều kiện $2^{b/2} < d < \mathrm{LCM}(p - 1, q - 1)$ của FIPS 186-4 phụ lục B.3.1.

Cả hai cách đều cho $d$ dùng được, vì $\lambda(n)$ là ước của $\varphi(n)$ (mục 4). Ba số còn lại của CRT tính từ $d$, theo cùng công thức ở cả hai đường: $d_P = d \bmod (p - 1)$, $d_Q = d \bmod (q - 1)$ và $q_{Inv} = q^{-1} \bmod p$ ([rsa_sp800_56b_gen.c L284-L309](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_gen.c#L284-L309)).

Chương trình dưới đây sinh khóa mới ở bốn nhóm, tính cả hai nghịch đảo của $e$ bằng `BN_mod_inverse`, rồi đếm khóa có $d$ bằng từng nghịch đảo. Hai nghịch đảo có thể trùng nhau. Gọi $\gamma = \varphi(n)/\lambda(n)$. Khóa hai thừa số có $\gamma = \gcd(p - 1, q - 1)$ (mục 4.3). Nghịch đảo theo $\varphi(n)$ cũng là nghịch đảo theo $\lambda(n)$, vì $\lambda(n)$ là ước của $\varphi(n)$ (mục 4.3). Nghịch đảo theo $\lambda(n)$ chỉ có một giá trị modulo $\lambda(n)$, nên $e^{-1} \bmod \varphi(n) = (e^{-1} \bmod \lambda(n)) + j \lambda(n)$ với một số nguyên $j \ge 0$. Vế trái nhỏ hơn $\varphi(n) = \gamma \lambda(n)$, nên $j$ đi từ 0 tới $\gamma - 1$, và hai nghịch đảo chỉ trùng khi $j = 0$. Coi $j$ phân bố đều thì mỗi khóa trùng với xác suất $1/\gamma$. Chương trình cộng $1/\gamma$ trên các khóa để ra số khóa trùng dự kiến, kèm độ lệch chuẩn của phân phối nhị thức:

<details>
<summary>Code</summary>

```cpp
// Generate fresh RSA keys on both OpenSSL key-generation paths and test which
// modulus d was reduced by: lambda = lcm(p_i - 1) or phi = prod(p_i - 1).
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra keygen_d.cpp -o keygen_d -lcrypto && ./keygen_d
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

struct group_t {
    int bits;
    int primes;
    int keys;
};

static void die(const char* what) {
    std::fprintf(stderr, "error: %s\n", what);
    std::exit(1);
}

static EVP_PKEY* gen_key(int bits, int primes) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
    EVP_PKEY* pkey = nullptr;
    if (ctx == nullptr || EVP_PKEY_keygen_init(ctx) <= 0 ||
        EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, bits) <= 0 ||
        EVP_PKEY_CTX_set_rsa_keygen_primes(ctx, primes) <= 0 ||
        EVP_PKEY_generate(ctx, &pkey) <= 0)
        die("keygen");
    EVP_PKEY_CTX_free(ctx);
    return pkey;
}

static BIGNUM* get_bn(const EVP_PKEY* pkey, const char* name) {
    BIGNUM* bn = nullptr;
    if (EVP_PKEY_get_bn_param(pkey, name, &bn) != 1)
        die(name);
    return bn;
}

// The path rsa_keygen() in crypto/rsa/rsa_gen.c picks for this group.
static const char* path_name(int bits, int primes) {
    if (primes == 2 && bits >= 2048)
        return "sp800-56b";
    return "legacy";
}

static void run_group(const group_t& g, BN_CTX* bn_ctx) {
    static const char* factor_names[] = {OSSL_PKEY_PARAM_RSA_FACTOR1,
                                         OSSL_PKEY_PARAM_RSA_FACTOR2,
                                         OSSL_PKEY_PARAM_RSA_FACTOR3};
    int eq_lambda = 0, eq_phi = 0, same_inv = 0, big_d = 0;
    int min_d_bits = g.bits, max_d_bits = 0;
    unsigned long min_ratio = ~0UL, max_ratio = 0;
    double expected = 0.0, variance = 0.0;

    for (int k = 0; k < g.keys; k++) {
        EVP_PKEY* pkey = gen_key(g.bits, g.primes);
        BIGNUM* e = get_bn(pkey, OSSL_PKEY_PARAM_RSA_E);
        BIGNUM* d = get_bn(pkey, OSSL_PKEY_PARAM_RSA_D);
        BIGNUM* phi = BN_new();
        BIGNUM* lambda = BN_new();
        BIGNUM* pm1 = BN_new();
        BIGNUM* gcd = BN_new();
        BIGNUM* ratio = BN_new();
        BIGNUM* inv_lambda = BN_new();
        BIGNUM* inv_phi = BN_new();
        BN_one(phi);
        BN_one(lambda);
        for (int i = 0; i < g.primes; i++) {
            BIGNUM* prime = get_bn(pkey, factor_names[i]);
            BN_copy(pm1, prime);
            BN_sub_word(pm1, 1);
            // phi *= p_i - 1, lambda = lambda * (p_i - 1) / gcd(lambda, p_i - 1)
            BN_mul(phi, phi, pm1, bn_ctx);
            BN_gcd(gcd, lambda, pm1, bn_ctx);
            BN_mul(lambda, lambda, pm1, bn_ctx);
            BN_div(lambda, nullptr, lambda, gcd, bn_ctx);
            BN_free(prime);
        }
        BN_div(ratio, nullptr, phi, lambda, bn_ctx);
        if (BN_mod_inverse(inv_lambda, e, lambda, bn_ctx) == nullptr ||
            BN_mod_inverse(inv_phi, e, phi, bn_ctx) == nullptr)
            die("inverse");

        unsigned long r = BN_get_word(ratio);
        if (r < min_ratio)
            min_ratio = r;
        if (r > max_ratio)
            max_ratio = r;
        // inv_phi = inv_lambda + j * lambda with j in [0, r): the two inverses
        // coincide only when j = 0, chance about 1 / r per key.
        double chance = 1.0 / (double)r;
        expected += chance;
        variance += chance * (1.0 - chance);
        if (BN_cmp(inv_lambda, inv_phi) == 0)
            same_inv++;

        if (BN_cmp(d, inv_lambda) == 0)
            eq_lambda++;
        if (BN_cmp(d, inv_phi) == 0)
            eq_phi++;
        int d_bits = BN_num_bits(d);
        if (d_bits > g.bits / 2)
            big_d++;
        if (d_bits < min_d_bits)
            min_d_bits = d_bits;
        if (d_bits > max_d_bits)
            max_d_bits = d_bits;

        BN_free(e);
        BN_free(d);
        BN_free(phi);
        BN_free(lambda);
        BN_free(pm1);
        BN_free(gcd);
        BN_free(ratio);
        BN_free(inv_lambda);
        BN_free(inv_phi);
        EVP_PKEY_free(pkey);
    }

    std::printf("%d-bit %d-prime (%s), %d keys:\n", g.bits, g.primes,
                path_name(g.bits, g.primes), g.keys);
    std::printf("  d == e^-1 mod lambda: %d, d == e^-1 mod phi: %d\n", eq_lambda, eq_phi);
    std::printf("  phi/lambda: min %lu, max %lu\n", min_ratio, max_ratio);
    std::printf("  e^-1 mod lambda == e^-1 mod phi: %d, expected %.1f +- %.1f\n", same_inv,
                expected, std::sqrt(variance));
    std::printf("  bits(d) > %d: %d, bits(d) min %d, max %d\n", g.bits / 2, big_d, min_d_bits,
                max_d_bits);
}

int main() {
    const std::vector<group_t> groups = {
        {1024, 2, 50}, {2048, 2, 50}, {2048, 3, 50}, {4096, 2, 10}};
    BN_CTX* bn_ctx = BN_CTX_new();
    for (const group_t& g : groups)
        run_group(g, bn_ctx);
    BN_CTX_free(bn_ctx);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra keygen_d.cpp -o keygen_d -lcrypto && ./keygen_d
# -> 1024-bit 2-prime (legacy), 50 keys:
# ->   d == e^-1 mod lambda: 21, d == e^-1 mod phi: 50
# ->   phi/lambda: min 2, max 54
# ->   e^-1 mod lambda == e^-1 mod phi: 21, expected 18.3 +- 3.1
# ->   bits(d) > 512: 50, bits(d) min 1015, max 1024
# -> 2048-bit 2-prime (sp800-56b), 50 keys:
# ->   d == e^-1 mod lambda: 50, d == e^-1 mod phi: 18
# ->   phi/lambda: min 2, max 434
# ->   e^-1 mod lambda == e^-1 mod phi: 18, expected 17.8 +- 3.1
# ->   bits(d) > 1024: 50, bits(d) min 2038, max 2047
# -> 2048-bit 3-prime (legacy), 50 keys:
# ->   d == e^-1 mod lambda: 4, d == e^-1 mod phi: 50
# ->   phi/lambda: min 4, max 9528
# ->   e^-1 mod lambda == e^-1 mod phi: 4, expected 3.9 +- 1.8
# ->   bits(d) > 1024: 50, bits(d) min 2040, max 2048
# -> 4096-bit 2-prime (sp800-56b), 10 keys:
# ->   d == e^-1 mod lambda: 10, d == e^-1 mod phi: 3
# ->   phi/lambda: min 2, max 30
# ->   e^-1 mod lambda == e^-1 mod phi: 3, expected 3.3 +- 1.4
# ->   bits(d) > 2048: 10, bits(d) min 4089, max 4095
```

</details>

- Hai nhóm legacy có `d == e^-1 mod phi` ở cả 50/50 khóa. Hai nhóm SP 800-56B có `d == e^-1 mod lambda` ở 50/50 và 10/10 khóa. Số còn lại trên dòng đó (`mod lambda` ở nhóm legacy, `mod phi` ở nhóm SP 800-56B) đếm các khóa có hai nghịch đảo trùng nhau. Vì vậy nó luôn bằng số trên dòng `e^-1 mod lambda == e^-1 mod phi` của cùng nhóm (21, 18, 4, 3).
- `phi/lambda` của khóa hai thừa số là $\gcd(p - 1, q - 1)$ (mục 4.3), ít nhất là 2 vì $p - 1$ và $q - 1$ đều chẵn. Giá trị lớn nhất đổi nhiều giữa các nhóm (54, 434, 30). Với ba thừa số, mỗi cặp $p_i - 1$ góp thêm ước chung, nên tỉ số ít nhất là 4 và lên tới 9528.
- `expected` là số khóa trùng dự kiến. Đo được 21, 18, 4 và 3, so với 18.3 ± 3.1, 17.8 ± 3.1, 3.9 ± 1.8 và 3.3 ± 1.4: cả bốn nằm trong khoảng một độ lệch chuẩn. Vậy trên đường legacy, $d$ chỉ bằng giá trị theo $\lambda(n)$ khi tình cờ trùng, ở 21 trong 50 khóa hai thừa số và 4 trong 50 khóa ba thừa số.
- `bits(d)` lớn hơn $b/2$ ở mọi khóa, kể cả trên đường legacy, nơi không có phép kiểm. Nhỏ nhất là 1015 trên 1024, 2038 trên 2048, 2040 trên 2048 và 4089 trên 4096 bit: một nghịch đảo ngẫu nhiên gần như không bao giờ ngắn tới một nửa. $d$ của đường legacy dài tới đủ $b$ bit (1024, 2048), vì $\varphi(n)$ chỉ nhỏ hơn $n$ một chút. $d$ của đường SP 800-56B nhỏ hơn $\lambda(n) \le \varphi(n)/2$, nên dài nhất là $b - 1$ bit (2047, 4095).

> Hai khóa cùng $(n, e)$ có thể mang hai giá trị $d$ khác nhau mà cả hai đều đúng. So hai private key thì so $p$ và $q$, không so $d$ (mục 4.4).

**Phép kiểm cặp khóa (pairwise consistency test).** Đường SP 800-56B kết thúc bằng một phép thử trên chính khóa vừa sinh: tính $(2^{e} \bmod n)^{d} \bmod n$ rồi so với 2 ([rsa_sp800_56b_gen.c L404-L405](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_gen.c#L404-L405), [L431-L436](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_gen.c#L431-L436)). Đường legacy không có phép này. `RSA_generate_multi_prime_key` gọi `rsa_keygen` với `pairwise_test = 0` ([rsa_gen.c L71](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L71)). Phép kiểm chung `rsa_keygen_pairwise_test` chỉ chạy khi cờ đó bật ([rsa_gen.c L440-L448](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L440-L448)), mà ngoài FIPS provider thì cờ này không bao giờ bật.

Lab dưới đây đếm số lần gọi `BN_mod_exp` trong lúc sinh khóa. Hàm này được export từ libcrypto, nên gdb dừng được ở lệnh đầu của nó mà không cần debug symbol. Lệnh `dprintf` in cơ số `a` và số mũ `p` lúc vào hàm. Trên x86-64, bốn tham số `r, a, p, m` nằm ở `rdi, rsi, rdx, rcx`. Một BIGNUM bắt đầu bằng `BN_ULONG *d; int top;` ([bn_local.h L225-L233](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_local.h#L225-L233)), nên `a.top` là số `int` ở offset 8 của BIGNUM mà `rsi` trỏ tới, còn `a.d[0]` là word đầu của mảng `d`. Miller-Rabin gọi thẳng `BN_mod_exp_mont` ([bn_prime.c L405](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L405)), nên số lần gọi `BN_mod_exp` chỉ đến từ phép kiểm cặp khóa:

<details>
<summary>Code</summary>

```cpp
// Generate 'count' RSA keys of the given size and prime count, so that a
// debugger can count the BN_mod_exp calls made during key generation.
// Build:
//   g++ -std=c++17 -O2 -Wall -Wextra keygen_pct.cpp -o keygen_pct -lcrypto
// Run: ./keygen_pct <bits> <primes> <count>
#include <openssl/evp.h>
#include <openssl/rsa.h>

#include <cstdio>
#include <cstdlib>

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s bits primes count\n", argv[0]);
        return 2;
    }
    int bits = std::atoi(argv[1]);
    int primes = std::atoi(argv[2]);
    int count = std::atoi(argv[3]);
    for (int k = 0; k < count; k++) {
        EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
        EVP_PKEY* pkey = nullptr;
        if (ctx == nullptr || EVP_PKEY_keygen_init(ctx) <= 0 ||
            EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, bits) <= 0 ||
            EVP_PKEY_CTX_set_rsa_keygen_primes(ctx, primes) <= 0 ||
            EVP_PKEY_generate(ctx, &pkey) <= 0) {
            std::fprintf(stderr, "keygen failed\n");
            return 1;
        }
        EVP_PKEY_free(pkey);
        EVP_PKEY_CTX_free(ctx);
    }
    std::printf("generated: %d key(s), %d bits, %d primes\n", count, bits, primes);
    return 0;
}
```

```bash
#!/bin/bash
# Count the BN_mod_exp calls made while OpenSSL generates RSA keys. The
# SP 800-56B pair-wise test computes (2^e mod n)^d mod n with BN_mod_exp; the
# legacy path has no such test. Prints r, a, p of each call as seen at the
# function entry (x86-64: a in rsi, p in rdx; BIGNUM = {d, top, ...}).
# Run: bash keygen_pct.sh   (after building keygen_pct)
trace() {
    gdb -q -batch -ex 'break main' -ex run \
        -ex 'dprintf *BN_mod_exp,"BN_mod_exp: a.top=%d a.d[0]=%lu p.top=%d\n", *(int*)($rsi+8), **(unsigned long**)$rsi, *(int*)($rdx+8)' \
        -ex continue --args ./keygen_pct "$@" 2>&1 | grep -E '^(BN_mod_exp|generated)'
}
for group in "1024 2" "2048 3" "2048 2" "4096 2"; do
    read -r bits primes <<<"$group"
    out=$(trace "$bits" "$primes" 3)
    calls=$(grep -c '^BN_mod_exp' <<<"$out")
    base2=$(grep -c 'a.top=1 a.d\[0\]=2 ' <<<"$out")
    echo "$bits-bit $primes-prime, 3 keys: BN_mod_exp calls $calls, with a = 2: $base2"
done
echo "one 2048-bit 2-prime key, every call:"
trace 2048 2 1
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra keygen_pct.cpp -o keygen_pct -lcrypto && bash keygen_pct.sh
# -> 1024-bit 2-prime, 3 keys: BN_mod_exp calls 0, with a = 2: 0
# -> 2048-bit 3-prime, 3 keys: BN_mod_exp calls 0, with a = 2: 0
# -> 2048-bit 2-prime, 3 keys: BN_mod_exp calls 6, with a = 2: 3
# -> 4096-bit 2-prime, 3 keys: BN_mod_exp calls 6, with a = 2: 3
# -> one 2048-bit 2-prime key, every call:
# -> BN_mod_exp: a.top=1 a.d[0]=2 p.top=1
# -> BN_mod_exp: a.top=32 a.d[0]=7496391247091548877 p.top=32
# -> generated: 1 key(s), 2048 bits, 2 primes
```

</details>

- Hai nhóm legacy: 0 lần gọi trong 3 khóa mỗi nhóm. Đường này không có phép kiểm cặp khóa.
- Hai nhóm SP 800-56B: 6 lần gọi trong 3 khóa, 3 lần với `a = 2`, tức hai lần mỗi khóa.
- Khóa 2048 bit cuối cho thấy thứ tự hai lần gọi. Lần đầu `a.top=1 a.d[0]=2 p.top=1`: cơ số 2 và số mũ $e = 65537$, đều vừa một word 64 bit, tức $2^{e} \bmod n$. Lần sau `a.top=32 ... p.top=32`: cơ số là kết quả lần đầu, số mũ là $d$, đều dài 32 word, tức $(2^{e})^{d} \bmod n$. `a.d[0]` của lần sau là word thấp của $2^{e} \bmod n$, đổi theo từng khóa.
- Nhóm SP 800-56B có lần gọi chứng tỏ breakpoint bắt được lời gọi từ bên trong libcrypto. Vậy số 0 của nhóm legacy là thật sự không gọi.

Bước tính $d$ và các số CRT rẻ hơn nhiều so với tìm số nguyên tố. Các lab từ đây dùng khóa mẫu `example/private.pem` đi kèm note: một khóa RSA-2048 chỉ dùng để thử, lưu dạng PKCS#8 (mục 9), với public key tương ứng trong `example/public.pem`. Chạy lab từ thư mục của note thì các đường dẫn khớp. Chương trình dưới đây đọc $p$, $q$, $e$ của khóa mẫu, tính lại $\lambda(n)$, $d$, $d_P$, $d_Q$ và $q_{Inv}$ theo đúng các bước của `ossl_rsa_sp800_56b_derive_params_from_pq`, so với các số trong file, rồi đo từng bước. Mỗi bước đo 5 lần, mỗi lần một vòng lặp khoảng 200 ms:

<details>
<summary>Code</summary>

```cpp
// Cost of the last keygen step for a 2048-bit key: lambda = lcm(p - 1, q - 1),
// d = e^-1 mod lambda, dP, dQ, qInv, done as ossl_rsa_sp800_56b_derive_params_from_pq
// does (BN_FLG_CONSTTIME on the secret numbers). Checks the results against the
// key file, then times each step: 5 runs, each a loop of many operations.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra search_crt.cpp -o search_crt -lcrypto
//   taskset -c 2 ./search_crt example/private.pem
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <vector>

using clk = std::chrono::steady_clock;

static void time_us(const char* name, const std::function<void()>& op) {
    long iters = 1;
    for (;;) {
        auto t0 = clk::now();
        for (long i = 0; i < iters; i++)
            op();
        double s = std::chrono::duration<double>(clk::now() - t0).count();
        if (s > 0.02) {
            iters = (long)(iters * 0.2 / s) + 1;
            break;
        }
        iters *= 4;
    }
    std::vector<double> runs;
    for (int r = 0; r < 5; r++) {
        auto t0 = clk::now();
        for (long i = 0; i < iters; i++)
            op();
        double s = std::chrono::duration<double>(clk::now() - t0).count();
        runs.push_back(s * 1e6 / iters);
    }
    std::sort(runs.begin(), runs.end());
    std::printf("%-34s %6ld %8.2f %8.2f %8.2f\n", name, iters, runs[2], runs[0], runs[4]);
}

static BIGNUM* get_bn(EVP_PKEY* pkey, const char* name) {
    BIGNUM* x = nullptr;
    EVP_PKEY_get_bn_param(pkey, name, &x);
    return x;
}

int main(int argc, char** argv) {
    FILE* f = std::fopen(argc > 1 ? argv[1] : "example/private.pem", "r");
    if (f == nullptr)
        return 1;
    EVP_PKEY* pkey = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    if (pkey == nullptr)
        return 1;
    BIGNUM* p = get_bn(pkey, OSSL_PKEY_PARAM_RSA_FACTOR1);
    BIGNUM* q = get_bn(pkey, OSSL_PKEY_PARAM_RSA_FACTOR2);
    BIGNUM* e = get_bn(pkey, OSSL_PKEY_PARAM_RSA_E);
    BIGNUM* d_file = get_bn(pkey, OSSL_PKEY_PARAM_RSA_D);
    BIGNUM* dp_file = get_bn(pkey, OSSL_PKEY_PARAM_RSA_EXPONENT1);
    BIGNUM* dq_file = get_bn(pkey, OSSL_PKEY_PARAM_RSA_EXPONENT2);
    BIGNUM* qinv_file = get_bn(pkey, OSSL_PKEY_PARAM_RSA_COEFFICIENT1);
    BN_set_flags(p, BN_FLG_CONSTTIME);
    BN_set_flags(q, BN_FLG_CONSTTIME);

    BN_CTX* ctx = BN_CTX_new();
    BIGNUM* p1 = BN_new();
    BIGNUM* q1 = BN_new();
    BIGNUM* p1q1 = BN_new();
    BIGNUM* g = BN_new();
    BIGNUM* lcm = BN_new();
    BIGNUM* d = BN_new();
    BIGNUM* dp = BN_new();
    BIGNUM* dq = BN_new();
    BIGNUM* qinv = BN_new();
    for (BIGNUM* x : {p1, q1, p1q1, g, lcm, d, dp, dq, qinv})
        BN_set_flags(x, BN_FLG_CONSTTIME);

    auto lambda_step = [&] {
        BN_sub(p1, p, BN_value_one());
        BN_sub(q1, q, BN_value_one());
        BN_mul(p1q1, p1, q1, ctx);
        BN_gcd(g, p1, q1, ctx);
        BN_div(lcm, nullptr, p1q1, g, ctx);
    };
    auto d_step = [&] { BN_mod_inverse(d, e, lcm, ctx); };
    auto dp_step = [&] { BN_mod(dp, d, p1, ctx); };
    auto dq_step = [&] { BN_mod(dq, d, q1, ctx); };
    auto qinv_step = [&] { BN_mod_inverse(qinv, q, p, ctx); };

    lambda_step();
    d_step();
    dp_step();
    dq_step();
    qinv_step();
    char* g_dec = BN_bn2dec(g);
    std::printf("p, q: %d, %d bits; gcd(p-1, q-1) = %s; lambda: %d bits\n", BN_num_bits(p),
                BN_num_bits(q), g_dec, BN_num_bits(lcm));
    OPENSSL_free(g_dec);
    std::printf("d: %d bits, same as file: %s\n", BN_num_bits(d),
                BN_cmp(d, d_file) == 0 ? "yes" : "no");
    std::printf("dP, dQ, qInv same as file: %s, %s, %s\n", BN_cmp(dp, dp_file) == 0 ? "yes" : "no",
                BN_cmp(dq, dq_file) == 0 ? "yes" : "no",
                BN_cmp(qinv, qinv_file) == 0 ? "yes" : "no");

    std::printf("%-34s %6s %8s %8s %8s\n", "step (microseconds per operation)", "iters",
                "median", "min", "max");
    time_us("lambda = lcm(p-1, q-1)", lambda_step);
    time_us("d = e^-1 mod lambda", d_step);
    time_us("dP = d mod (p-1)", dp_step);
    time_us("dQ = d mod (q-1)", dq_step);
    time_us("qInv = q^-1 mod p", qinv_step);
    time_us("all five steps", [&] {
        lambda_step();
        d_step();
        dp_step();
        dq_step();
        qinv_step();
    });
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra search_crt.cpp -o search_crt -lcrypto && taskset -c 2 ./search_crt example/private.pem
# -> p, q: 1024, 1024 bits; gcd(p-1, q-1) = 2; lambda: 2047 bits
# -> d: 2046 bits, same as file: yes
# -> dP, dQ, qInv same as file: yes, yes, yes
# -> step (microseconds per operation)   iters   median      min      max
# -> lambda = lcm(p-1, q-1)               1665   121.12   120.45   121.76
# -> d = e^-1 mod lambda                132795     1.48     1.47     1.49
# -> dP = d mod (p-1)                   373439     0.53     0.53     0.53
# -> dQ = d mod (q-1)                   354863     0.56     0.56     0.57
# -> qInv = q^-1 mod p                    4072    49.63    49.37    50.18
# -> all five steps                       1146   174.24   173.70   176.83
```

</details>

- `gcd(p-1, q-1) = 2` nên $\lambda(n) = (p - 1)(q - 1)/2$, dài 2047 bit.
- `d: 2046 bits, same as file: yes`: $d$ trong file đúng bằng $e^{-1} \bmod \lambda(n)$. Ba số CRT trong file cũng khớp với phép tính lại.
- `d = e^-1 mod lambda` tốn 1.48 µs. Thuật toán Euclid mở rộng trên cặp $(\lambda(n), e)$ chỉ có một phép chia trên số lớn. Sau phép chia đó, cả hai số đã nhỏ hơn $e$, tức chỉ còn 17 bit.
- `lambda = lcm(p-1, q-1)` tốn 121.12 µs, gần hết là phép `BN_gcd` constant-time trên hai số 1024 bit. Mục 2.5 đo `BN_gcd` với một đối số 1024 bit và một đối số 17 bit (`gcd e`). Số bước của phép này chỉ phụ thuộc vào đối số dài hơn, nên hai phép tốn ngang nhau. Mục 7.3 đo đúng phép $\gcd(p - 1, q - 1)$: 115 µs.
- `qInv = q^-1 mod p` tốn 49.63 µs, một phép nghịch đảo đủ 1024 bit. `dP` và `dQ` mỗi số chỉ là một phép chia, 0.53 và 0.56 µs.
- `all five steps` tốn 174.24 µs, ít hơn một vòng Miller-Rabin trên số 1024 bit (mục 2.5).

### 2.5. Thời gian sinh khóa

Kết luận của mục này: từ RSA-2048 trở lên, hơn nửa thời gian sinh khóa nằm ở phép `gcd(Y - 1, e)` constant-time ở bước 3 của mục 2.3, không ở Miller-Rabin. Thời gian sinh khóa là tổng số lần làm mỗi việc nhân với giá của việc đó. Số lần đã đếm ở mục 2.3, còn giá thì đo riêng dưới đây. Chương trình đo dùng đúng cài đặt của lúc sinh khóa. Số thử mang cờ `BN_FLG_CONSTTIME` ([rsa_sp800_56b_gen.c L121](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_gen.c#L121), [rsa_gen.c L187](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L187)), nên phép mũ của mỗi vòng Miller-Rabin đi nhánh constant-time ([bn_exp.c L305-L308](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L305-L308)). Các cột:

- `modexp`: một lời gọi `BN_mod_exp_mont` như trong một vòng ([bn_prime.c L405](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L405)).
- `MR round`: thời gian `BN_check_prime` trên một số nguyên tố, trừ phần chia thử và phần dựng Montgomery context, rồi chia cho 64. Montgomery context là các số tính sẵn cho phép nhân Montgomery modulo số đang kiểm. Phép nhân Montgomery là cách OpenSSL nhân modulo một số lẻ ([public-key.md](../public-key/public-key.md) mục 4.3).
- `mont`: `BN_MONT_CTX_set`, chạy một lần cho mỗi lần kiểm Miller-Rabin ([bn_prime.c L380](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L380)).
- `TD full` là chia thử đủ mọi $p_i$, giá của một số qua sàng. `TD avg` là chia thử trên số lẻ ngẫu nhiên, dừng ở ước đầu tiên.
- `gcd e`: `BN_gcd(Y - 1, 65537)` của đường SP 800-56B.
- Hai cột theo khóa: `d + CRT` là năm bước ở mục 2.4, `pairwise` là phép kiểm cặp khóa.

Mỗi ô đo 5 lần, mỗi lần một vòng lặp khoảng 100 ms, rồi lấy trung vị. Chương trình ghi kết quả vào `search_cost.txt` để chương trình sau đọc:

<details>
<summary>Code</summary>

```cpp
// Cost of the pieces of RSA key generation, per operation, at each prime size:
// one Miller-Rabin round, the Montgomery setup per tested candidate, trial
// division, gcd(Y - 1, e), and per key size the d/CRT step and the pairwise test.
// Each cell: 5 runs, each run a loop of many operations; the median is printed.
// The numbers are also written to search_cost.txt for search_time.cpp.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra search_cost.cpp -o search_cost -lcrypto
//   taskset -c 2 ./search_cost
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <vector>

using clk = std::chrono::steady_clock;

static double worst_spread = 0;  // largest (max - min) / median over all cells

// 5 runs of a loop sized to take about 100 ms; returns the median in microseconds
static double time_us(const std::function<void()>& op) {
    long iters = 1;
    for (;;) {
        auto t0 = clk::now();
        for (long i = 0; i < iters; i++)
            op();
        double s = std::chrono::duration<double>(clk::now() - t0).count();
        if (s > 0.02) {
            iters = (long)(iters * 0.1 / s) + 1;
            break;
        }
        iters *= 4;
    }
    std::vector<double> runs;
    for (int r = 0; r < 5; r++) {
        auto t0 = clk::now();
        for (long i = 0; i < iters; i++)
            op();
        double s = std::chrono::duration<double>(clk::now() - t0).count();
        runs.push_back(s * 1e6 / iters);
    }
    std::sort(runs.begin(), runs.end());
    worst_spread = std::max(worst_spread, (runs[4] - runs[0]) / runs[2]);
    return runs[2];
}

// calc_trial_divisions() in crypto/bn/bn_prime.c
static int trial_divisions(int bits) {
    if (bits <= 512)
        return 64;
    if (bits <= 1024)
        return 128;
    if (bits <= 2048)
        return 384;
    if (bits <= 4096)
        return 1024;
    return 2048;
}

static std::vector<BN_ULONG> small_primes(int n) {
    std::vector<BN_ULONG> out;
    for (BN_ULONG x = 2; (int)out.size() < n; x++) {
        bool prime = true;
        for (BN_ULONG p : out) {
            if (p * p > x)
                break;
            if (x % p == 0) {
                prime = false;
                break;
            }
        }
        if (prime)
            out.push_back(x);
    }
    return out;
}

struct prime_cost {
    int bits;
    double modexp, round, mont, td_full, td_avg, gcd;
};

static prime_cost measure_prime(int bits, BN_CTX* ctx, const std::vector<BN_ULONG>& primes) {
    prime_cost c{};
    c.bits = bits;
    int t = trial_divisions(bits);
    BIGNUM* w = BN_new();
    BN_generate_prime_ex(w, bits, 0, nullptr, nullptr, nullptr);
    BN_set_flags(w, BN_FLG_CONSTTIME);  // keygen flags p, q, p1, p2 this way

    // one MR round: z = b^m mod w with m = (w - 1) / 2^a, b random in [2, w - 2]
    BIGNUM* m = BN_dup(w);
    BN_sub_word(m, 1);
    int a = 1;
    while (!BN_is_bit_set(m, a))
        a++;
    BN_rshift(m, m, a);
    BIGNUM* b = BN_new();
    BIGNUM* z = BN_new();
    BN_rand_range(b, m);
    BN_add_word(b, 2);
    BN_MONT_CTX* mont = BN_MONT_CTX_new();
    BN_MONT_CTX_set(mont, w, ctx);
    c.modexp = time_us([&] { BN_mod_exp_mont(z, b, m, w, ctx, mont); });
    c.mont = time_us([&] { BN_MONT_CTX_set(mont, w, ctx); });

    c.td_full = time_us([&] {
        for (int i = 1; i < t; i++)
            if (BN_mod_word(w, primes[i]) == 0)
                break;
    });
    // BN_check_prime on a prime: trial division, setup, then 64 rounds that pass
    double check = time_us([&] { BN_check_prime(w, ctx, nullptr); });
    c.round = (check - c.td_full - c.mont) / 64.0;

    // trial division on random odd numbers stops at the first divisor
    std::vector<BIGNUM*> odd;
    for (int i = 0; i < 1000; i++) {
        BIGNUM* x = BN_new();
        BN_rand(x, bits, BN_RAND_TOP_ONE, BN_RAND_BOTTOM_ODD);
        odd.push_back(x);
    }
    size_t k = 0;
    c.td_avg = time_us([&] {
        const BIGNUM* x = odd[k++ % odd.size()];
        for (int i = 1; i < t; i++)
            if (BN_mod_word(x, primes[i]) == 0)
                break;
    });

    // gcd(Y - 1, e), done for every Y in derive_prime
    BIGNUM* e = BN_new();
    BN_set_word(e, 65537);
    BIGNUM* y1 = BN_new();
    BIGNUM* g = BN_new();
    k = 0;
    c.gcd = time_us([&] {
        BN_copy(y1, odd[k++ % odd.size()]);
        BN_sub_word(y1, 1);
        BN_gcd(g, y1, e, ctx);
    });

    for (BIGNUM* x : odd)
        BN_free(x);
    BN_free(e);
    BN_free(y1);
    BN_free(g);
    BN_free(b);
    BN_free(z);
    BN_free(m);
    BN_free(w);
    BN_MONT_CTX_free(mont);
    return c;
}

struct key_cost {
    int nbits;
    double derive, pairwise;
};

// keygen flags the secret numbers p, q, d with BN_FLG_CONSTTIME, but not n and e
static BIGNUM* get_bn(EVP_PKEY* pkey, const char* name, bool secret) {
    BIGNUM* x = nullptr;
    EVP_PKEY_get_bn_param(pkey, name, &x);
    if (secret)
        BN_set_flags(x, BN_FLG_CONSTTIME);
    return x;
}

// ossl_rsa_sp800_56b_derive_params_from_pq() and the pairwise test after it
static key_cost measure_key(int nbits, BN_CTX* ctx) {
    key_cost c{};
    c.nbits = nbits;
    EVP_PKEY* pkey = EVP_RSA_gen(nbits);
    BIGNUM* p = get_bn(pkey, OSSL_PKEY_PARAM_RSA_FACTOR1, true);
    BIGNUM* q = get_bn(pkey, OSSL_PKEY_PARAM_RSA_FACTOR2, true);
    BIGNUM* d = get_bn(pkey, OSSL_PKEY_PARAM_RSA_D, true);
    BIGNUM* n = get_bn(pkey, OSSL_PKEY_PARAM_RSA_N, false);
    BIGNUM* e = get_bn(pkey, OSSL_PKEY_PARAM_RSA_E, false);
    BIGNUM* p1 = BN_new();
    BIGNUM* q1 = BN_new();
    BIGNUM* p1q1 = BN_new();
    BIGNUM* g = BN_new();
    BIGNUM* lcm = BN_new();
    BIGNUM* dd = BN_new();
    BIGNUM* nn = BN_new();
    BIGNUM* dp = BN_new();
    BIGNUM* dq = BN_new();
    BIGNUM* qinv = BN_new();
    for (BIGNUM* x : {p1, q1, p1q1, g, lcm, dd, dp, dq, qinv})
        BN_set_flags(x, BN_FLG_CONSTTIME);
    c.derive = time_us([&] {
        BN_sub(p1, p, BN_value_one());
        BN_sub(q1, q, BN_value_one());
        BN_mul(p1q1, p1, q1, ctx);
        BN_gcd(g, p1, q1, ctx);
        BN_div(lcm, nullptr, p1q1, g, ctx);
        BN_mod_inverse(dd, e, lcm, ctx);
        BN_mul(nn, p, q, ctx);
        BN_mod(dp, dd, p1, ctx);
        BN_mod(dq, dd, q1, ctx);
        BN_mod_inverse(qinv, q, p, ctx);
    });
    BIGNUM* two = BN_new();
    BIGNUM* tmp = BN_new();
    BN_set_flags(two, BN_FLG_CONSTTIME);
    BN_set_word(two, 2);
    c.pairwise = time_us([&] {
        BN_mod_exp(tmp, two, e, n, ctx);
        BN_mod_exp(tmp, tmp, d, n, ctx);
    });
    if (BN_cmp(tmp, two) != 0)
        std::printf("pairwise test failed\n");
    for (BIGNUM* x : {p, q, d, n, e, p1, q1, p1q1, g, lcm, dd, nn, dp, dq, qinv, two, tmp})
        BN_free(x);
    EVP_PKEY_free(pkey);
    return c;
}

int main() {
    BN_CTX* ctx = BN_CTX_new();
    std::vector<BN_ULONG> primes = small_primes(2048);
    FILE* out = std::fopen("search_cost.txt", "w");

    std::printf("per operation, microseconds (median of 5 runs)\n");
    std::printf("%5s %9s %9s %7s %9s %9s %8s\n", "bits", "modexp", "MR round", "mont",
                "TD full", "TD avg", "gcd e");
    for (int bits : {141, 171, 201, 512, 1024, 1536, 2048}) {
        prime_cost c = measure_prime(bits, ctx, primes);
        std::printf("%5d %9.2f %9.2f %7.2f %9.2f %9.3f %8.2f\n", c.bits, c.modexp, c.round,
                    c.mont, c.td_full, c.td_avg, c.gcd);
        std::fprintf(out, "prime %d %.4f %.4f %.4f %.4f %.4f\n", c.bits, c.round, c.mont,
                     c.td_full, c.td_avg, c.gcd);
    }
    std::printf("%6s %14s %14s\n", "key", "d + CRT (us)", "pairwise (us)");
    for (int nbits : {1024, 2048, 3072, 4096}) {
        key_cost c = measure_key(nbits, ctx);
        std::printf("%6d %14.1f %14.1f\n", c.nbits, c.derive, c.pairwise);
        std::fprintf(out, "key %d %.4f %.4f\n", c.nbits, c.derive, c.pairwise);
    }
    std::printf("largest (max - min) / median over all cells: %.1f%%\n", worst_spread * 100);
    std::fclose(out);
    BN_CTX_free(ctx);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra search_cost.cpp -o search_cost -lcrypto && taskset -c 2 ./search_cost
# -> per operation, microseconds (median of 5 runs)
# ->  bits    modexp  MR round    mont   TD full    TD avg    gcd e
# ->   141      5.57      6.40    2.25      0.81     0.243     9.24
# ->   171      5.61      6.58    2.78      0.81     0.233    11.36
# ->   201     10.09     11.33    2.42      1.08     0.292    13.87
# ->   512     30.55     31.28    2.35      2.16     0.662    43.35
# ->  1024    216.07    218.64    3.19      9.41     2.006   120.45
# ->  1536    678.70    683.00    3.82     52.45     9.011   233.37
# ->  2048   1566.63   1592.03    4.04     78.02    12.658   433.32
# ->    key   d + CRT (us)  pairwise (us)
# ->   1024           66.9          241.9
# ->   2048          175.1         1657.1
# ->   3072          332.6         5355.3
# ->   4096          583.7        12413.6
# -> largest (max - min) / median over all cells: 7.9%
```

</details>

- Từ 1024 bit trở lên, `MR round` chỉ lớn hơn `modexp` 0.6-1.6 %: một vòng Miller-Rabin gần như chỉ là một phép mũ. Cơ số ngẫu nhiên, các phép bình phương và callback đều nhỏ so với nó. Với số nhỏ hơn, phần ngoài phép mũ chiếm tỉ lệ lớn hơn: 2.4 % ở 512 bit, và 12-17 % ở các số phụ 141-201 bit. Lệnh dưới đây tính các tỉ lệ đó từ bảng trên:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Share of one Miller-Rabin round that is not the modular exponentiation:
# (MR round - modexp) / modexp, from the medians of the search_cost Output
# above (microseconds). Run:
#   bash search_mr_extra.sh
python3 -c '
rows = [(141, 5.57, 6.40), (171, 5.61, 6.58), (201, 10.09, 11.33), (512, 30.55, 31.28),
        (1024, 216.07, 218.64), (1536, 678.70, 683.00), (2048, 1566.63, 1592.03)]
for bits, modexp, mr in rows:
    print(f"{bits:5d} bits: (MR round - modexp) / modexp = {100 * (mr - modexp) / modexp:4.1f} %")
'
```

</details>

<details>
<summary>Output</summary>

```bash
bash search_mr_extra.sh
# ->   141 bits: (MR round - modexp) / modexp = 14.9 %
# ->   171 bits: (MR round - modexp) / modexp = 17.3 %
# ->   201 bits: (MR round - modexp) / modexp = 12.3 %
# ->   512 bits: (MR round - modexp) / modexp =  2.4 %
# ->  1024 bits: (MR round - modexp) / modexp =  1.2 %
# ->  1536 bits: (MR round - modexp) / modexp =  0.6 %
# ->  2048 bits: (MR round - modexp) / modexp =  1.6 %
```

</details>

- Một vòng trên thừa số 512 bit (khóa RSA-1024) tốn 31.28 µs, trên 1024 bit (RSA-2048) tốn 218.64 µs, và trên 2048 bit (RSA-4096) tốn 1592.03 µs.
- `mont` chỉ 2-4 µs, khoảng 1 % của một vòng trên số 1024 bit.
- `TD avg` 2.006 µs so với `TD full` 9.41 µs ở 1024 bit: phần lớn số lẻ dừng ngay ở ước 3, 5 hay 7.
- `gcd e` tốn 120.45 µs ở 1024 bit, hơn nửa một vòng Miller-Rabin. `BN_gcd` của OpenSSL 3.0 là vòng lặp constant-time với $4 + 3 \cdot \max(\text{bits})$ bước. Mỗi bước gồm một `BN_add`, hai `BN_consttime_swap` và một `BN_rshift1` trên số đủ độ dài ([bn_gcd.c L608-L630](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_gcd.c#L608-L630)). Nó không tận dụng việc $e$ chỉ dài 17 bit.
- `pairwise` tốn 1657.1 µs với RSA-2048: phép mũ theo $d$ modulo $n$, không qua CRT.
- `largest (max - min) / median over all cells: 7.9%` là độ dao động lớn nhất giữa 5 lần đo của một ô.

Chương trình tiếp theo sinh 30 khóa mỗi cỡ trong cùng process, ghi số sự kiện của từng khóa qua callback, rồi dự đoán thời gian của khóa đó từ bảng giá ở trên:

- Đường SP 800-56B: mỗi số $Y$ tốn một `gcd e` và một `TD avg`. Mỗi số qua chia thử tốn một `mont`. Mỗi vòng Miller-Rabin đã chạy tốn một `MR round`, với hợp số tính đúng một vòng trượt. Cộng thêm `d + CRT` và `pairwise` một lần mỗi khóa.
- Đường legacy (RSA-1024): mỗi số thử tốn một `TD full`, vì sàng tính số dư cho đủ mọi $p_i$ ở mỗi số ngẫu nhiên mới ([bn_prime.c L492-L497](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L492-L497)), cộng `mont` và các vòng. Cộng thêm `d + CRT`, không có `pairwise`.

Xen kẽ với 30 khóa đó là 30 khóa sinh không có callback. Cuối cùng là 10 lần chạy `openssl genpkey -quiet` mỗi cỡ, và 10 lần `openssl version` để đo riêng thời gian khởi động process. Tùy chọn `-quiet` tắt các dấu chấm tiến độ mà `genpkey` in ra cho mỗi sự kiện của callback ([apps/genpkey.c L319-L341](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/genpkey.c#L319-L341)). Chương trình đọc `search_cost.txt` do chương trình trên ghi:

<details>
<summary>Code</summary>

```cpp
// RSA key generation time: EVP_PKEY_keygen in-process (with and without the
// event callback) and the openssl genpkey CLI. Each key's time is compared with a
// prediction built from its own event counts and the per-operation costs that
// search_cost.cpp wrote to search_cost.txt (run it first). Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra search_time.cpp -o search_time -lcrypto
//   taskset -c 2 ./search_time 30 10
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

extern char** environ;
using clk = std::chrono::steady_clock;

struct prime_cost {
    double round, mont, td_full, td_avg, gcd;  // microseconds
};
struct key_cost {
    double derive, pairwise;  // microseconds
};
static std::map<int, prime_cost> prime_costs;
static std::map<int, key_cost> key_costs;

static bool load_costs(const char* path) {
    FILE* f = std::fopen(path, "r");
    if (f == nullptr)
        return false;
    char kind[16];
    int bits;
    while (std::fscanf(f, "%15s %d", kind, &bits) == 2) {
        if (std::string(kind) == "prime") {
            prime_cost c{};
            if (std::fscanf(f, "%lf %lf %lf %lf %lf", &c.round, &c.mont, &c.td_full, &c.td_avg,
                            &c.gcd) != 5)
                return false;
            prime_costs[bits] = c;
        } else {
            key_cost c{};
            if (std::fscanf(f, "%lf %lf", &c.derive, &c.pairwise) != 2)
                return false;
            key_costs[bits] = c;
        }
    }
    std::fclose(f);
    return true;
}

// one search: aux prime, p or q (SP 800-56B), or one legacy prime
struct search_part {
    bool aux = false;
    long candidates = 0;       // events (0, i)
    long survivors = 0;        // events (1, -1)
    std::vector<int> passed;   // MR rounds passed per MR-tested candidate
};

struct key_log {
    bool legacy = false;
    std::vector<search_part> parts;
    int aux_left = 2;
    search_part* cur = nullptr;
};

static int on_event(EVP_PKEY_CTX* ctx) {
    key_log* log = static_cast<key_log*>(EVP_PKEY_CTX_get_app_data(ctx));
    int a = EVP_PKEY_CTX_get_keygen_info(ctx, 0);
    int b = EVP_PKEY_CTX_get_keygen_info(ctx, 1);
    if (a == 0) {
        if (log->cur == nullptr) {
            log->parts.emplace_back();
            log->cur = &log->parts.back();
            log->cur->aux = !log->legacy && log->aux_left > 0;
        }
        log->cur->candidates++;
        if (log->legacy)  // no trial-division event: every candidate goes to MR
            log->cur->passed.push_back(0);
    } else if (a == 1 && b == -1) {
        log->cur->survivors++;
        log->cur->passed.push_back(0);
    } else if (a == 1) {
        log->cur->passed.back()++;
    } else if (a == 2 && !log->legacy) {  // aux prime found
        log->aux_left--;
        log->cur = nullptr;
    } else if (a == 3) {  // p or q found
        log->aux_left = 2;
        log->cur = nullptr;
    }
    return 1;
}

// bn_rsa_fips186_5_aux_prime_min_size() in crypto/bn/bn_rsa_fips186_4.c
static int aux_bits(int nbits) {
    if (nbits >= 4096)
        return 201;
    if (nbits >= 3072)
        return 171;
    return 141;
}

enum { final_mr, composite_mr, gcd_e, trial_div, aux_search, finish, n_parts };

// predicted microseconds per part of the work, from the events of one key
static std::vector<double> predict(const key_log& log, int nbits) {
    std::vector<double> us(n_parts, 0.0);
    for (const search_part& s : log.parts) {
        const prime_cost& c = prime_costs[s.aux ? aux_bits(nbits) : nbits / 2];
        long rounds = 0, final_rounds = 0;
        for (int p : s.passed) {
            rounds += p + (p < 64 ? 1 : 0);  // a composite fails in one more round
            if (p == 64)
                final_rounds += 64;
        }
        double mr = rounds * c.round + (double)s.passed.size() * c.mont;
        if (s.aux) {
            us[aux_search] += mr + s.candidates * c.td_avg;
        } else if (log.legacy) {
            us[final_mr] += final_rounds * c.round;
            us[composite_mr] += mr - final_rounds * c.round;
            us[trial_div] += s.candidates * c.td_full;  // sieve set-up per candidate
        } else {
            us[final_mr] += final_rounds * c.round;
            us[composite_mr] += mr - final_rounds * c.round;
            us[gcd_e] += s.candidates * c.gcd;
            us[trial_div] += s.candidates * c.td_avg;
        }
    }
    us[finish] = key_costs[nbits].derive + (log.legacy ? 0.0 : key_costs[nbits].pairwise);
    return us;
}

static double keygen_ms(int nbits, key_log* log) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
    EVP_PKEY* pkey = nullptr;
    EVP_PKEY_keygen_init(ctx);
    EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, nbits);
    if (log != nullptr) {
        EVP_PKEY_CTX_set_app_data(ctx, log);
        EVP_PKEY_CTX_set_cb(ctx, on_event);
    }
    auto t0 = clk::now();
    int ok = EVP_PKEY_keygen(ctx, &pkey);
    double ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
    EVP_PKEY_free(pkey);
    EVP_PKEY_CTX_free(ctx);
    if (ok <= 0)
        std::exit(1);
    return ms;
}

static double run_ms(std::vector<std::string> args) {
    std::vector<char*> argv;
    for (std::string& a : args)
        argv.push_back(a.data());
    argv.push_back(nullptr);
    posix_spawn_file_actions_t fa;  // child stdout to /dev/null
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    pid_t pid;
    auto t0 = clk::now();
    if (posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ) != 0)
        std::exit(1);
    posix_spawn_file_actions_destroy(&fa);
    int status = 0;
    waitpid(pid, &status, 0);
    double ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        std::exit(1);
    return ms;
}

static std::string stats(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    char buf[96];
    std::snprintf(buf, sizeof buf, "median %.1f, min %.1f, max %.1f", v[v.size() / 2],
                  v.front(), v.back());
    return buf;
}

static double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

int main(int argc, char** argv) {
    int keys = argc > 1 ? std::atoi(argv[1]) : 30;
    int cli_runs = argc > 2 ? std::atoi(argv[2]) : 10;
    if (!load_costs("search_cost.txt"))
        return 1;
    std::vector<double> base;
    for (int r = 0; r < cli_runs; r++)
        base.push_back(run_ms({"openssl", "version"}));
    std::printf("openssl version (process start only), %d runs, ms: %s\n", cli_runs,
                stats(base).c_str());
    const char* names[n_parts] = {"MR on p, q", "MR on composites", "gcd(Y-1, e)",
                                  "trial division", "aux primes", "d, CRT, pairwise"};
    for (int nbits : {1024, 2048, 3072, 4096}) {
        std::vector<double> with_cb, without_cb, predicted, ratio;
        std::vector<double> total(n_parts, 0.0);
        double measured_sum = 0;
        for (int k = 0; k < keys; k++) {
            key_log log;
            log.legacy = nbits < 2048;
            double ms = keygen_ms(nbits, &log);
            std::vector<double> us = predict(log, nbits);
            double pred = 0;
            for (int i = 0; i < n_parts; i++) {
                pred += us[i] / 1000.0;
                total[i] += us[i] / 1000.0;
            }
            with_cb.push_back(ms);
            predicted.push_back(pred);
            ratio.push_back(ms / pred);
            measured_sum += ms;
            without_cb.push_back(keygen_ms(nbits, nullptr));
        }
        double mx = 0, my = 0, sxy = 0, sxx = 0, syy = 0;
        for (int k = 0; k < keys; k++) {
            mx += predicted[k] / keys;
            my += with_cb[k] / keys;
        }
        for (int k = 0; k < keys; k++) {
            sxy += (predicted[k] - mx) * (with_cb[k] - my);
            sxx += (predicted[k] - mx) * (predicted[k] - mx);
            syy += (with_cb[k] - my) * (with_cb[k] - my);
        }
        std::vector<double> cli;
        std::string bits_opt = "rsa_keygen_bits:" + std::to_string(nbits);
        for (int r = 0; r < cli_runs; r++)
            cli.push_back(run_ms({"openssl", "genpkey", "-quiet", "-algorithm", "RSA", "-pkeyopt",
                                  bits_opt, "-out", "search_cli.pem"}));

        std::printf("RSA-%d, %d keys in-process, ms\n", nbits, keys);
        std::printf("  with callback:    %s\n", stats(with_cb).c_str());
        std::printf("  without callback: %s\n", stats(without_cb).c_str());
        std::printf("  CLI genpkey, %d runs: %s\n", cli_runs, stats(cli).c_str());
        std::printf("  predicted: %s; measured / predicted: median %.3f, min %.3f, max %.3f;"
                    " correlation %.3f\n",
                    stats(predicted).c_str(), median(ratio),
                    *std::min_element(ratio.begin(), ratio.end()),
                    *std::max_element(ratio.begin(), ratio.end()), sxy / std::sqrt(sxx * syy));
        std::printf("  share of measured time:");
        double modeled = 0;
        for (int i = 0; i < n_parts; i++) {
            if (total[i] == 0)
                continue;
            std::printf(" %s %.1f%%,", names[i], 100 * total[i] / measured_sum);
            modeled += total[i];
        }
        std::printf(" not modeled %.1f%%\n", 100 * (measured_sum - modeled) / measured_sum);
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra search_time.cpp -o search_time -lcrypto && taskset -c 2 ./search_time 30 10
# -> openssl version (process start only), 10 runs, ms: median 1.1, min 1.1, max 1.5
# -> RSA-1024, 30 keys in-process, ms
# ->   with callback:    median 6.7, min 4.5, max 12.8
# ->   without callback: median 6.4, min 4.7, max 11.6
# ->   CLI genpkey, 10 runs: median 8.9, min 7.1, max 13.4
# ->   predicted: median 6.5, min 4.5, max 12.2; measured / predicted: median 1.033, min 1.004, max 1.139; correlation 0.998
# ->   share of measured time: MR on p, q 56.4%, MR on composites 36.4%, trial division 2.4%, d, CRT, pairwise 0.9%, not modeled 3.9%
# -> RSA-2048, 30 keys in-process, ms
# ->   with callback:    median 106.4, min 48.5, max 295.0
# ->   without callback: median 132.3, min 51.3, max 435.4
# ->   CLI genpkey, 10 runs: median 141.2, min 44.2, max 328.8
# ->   predicted: median 105.3, min 47.8, max 292.1; measured / predicted: median 1.013, min 1.004, max 1.030; correlation 1.000
# ->   share of measured time: MR on p, q 22.2%, MR on composites 17.0%, gcd(Y-1, e) 55.4%, trial division 0.9%, aux primes 1.6%, d, CRT, pairwise 1.5%, not modeled 1.4%
# -> RSA-3072, 30 keys in-process, ms
# ->   with callback:    median 415.9, min 164.9, max 1536.2
# ->   without callback: median 404.0, min 156.9, max 1120.6
# ->   CLI genpkey, 10 runs: median 437.5, min 204.2, max 981.0
# ->   predicted: median 408.9, min 163.0, max 1510.5; measured / predicted: median 1.017, min 1.007, max 1.025; correlation 1.000
# ->   share of measured time: MR on p, q 18.6%, MR on composites 22.0%, gcd(Y-1, e) 54.0%, trial division 2.1%, aux primes 0.5%, d, CRT, pairwise 1.2%, not modeled 1.7%
# -> RSA-4096, 30 keys in-process, ms
# ->   with callback:    median 986.1, min 292.1, max 3240.2
# ->   without callback: median 1416.4, min 371.5, max 4026.8
# ->   CLI genpkey, 10 runs: median 1152.1, min 334.2, max 1712.2
# ->   predicted: median 976.0, min 291.5, max 3221.4; measured / predicted: median 1.007, min 1.002, max 1.027; correlation 1.000
# ->   share of measured time: MR on p, q 16.6%, MR on composites 27.3%, gcd(Y-1, e) 52.5%, trial division 1.5%, aux primes 0.3%, d, CRT, pairwise 1.1%, not modeled 0.8%
```

</details>

- Trung vị trong process, có callback: RSA-1024 6.7 ms, RSA-2048 106.4 ms, RSA-3072 415.9 ms, RSA-4096 986.1 ms. Khoảng min-max rất rộng, như 48.5-295.0 ms với RSA-2048, vì số lần thử mỗi thừa số theo phân phối hình học (mục 2.3).
- Không có callback, các trung vị là 6.4, 132.3, 404.0 và 1416.4 ms. Đây là các khóa ngẫu nhiên khác, nên chênh lệch là do khóa này khác khóa kia, không phải do callback. Mô hình dự đoán không tính giá của callback mà vẫn khớp thời gian có callback: tỉ số đo/dự đoán có trung vị 1.033, 1.013, 1.017 và 1.007. Vậy callback, bộ sinh số ngẫu nhiên và các việc còn lại chỉ chiếm 0.8-3.9 % thời gian đo, phần không nằm trong mô hình (`not modeled`).
- `correlation 1.000` (0.998 với RSA-1024): theo từng khóa, thời gian là hàm tuyến tính của số sự kiện. Khóa nào sinh chậm hoàn toàn do hai lần tìm số nguyên tố của nó cần bao nhiêu số thử.
- Dòng `share of measured time` cho RSA-2048: 128 vòng trên $p$ và $q$ (nhãn `MR on p, q`) chiếm 22.2 %, các vòng và Montgomery context tốn cho hợp số chiếm 17.0 %, còn `gcd(Y-1, e)` chiếm 55.4 %. Ở RSA-3072 và RSA-4096, phần `gcd` là 54.0 % và 52.5 %. RSA-1024 đi đường legacy, không có `gcd`: 128 vòng trên $p$ và $q$ chiếm 56.4 %, hợp số chiếm 36.4 %.
- `CLI genpkey` có trung vị 8.9, 141.2, 437.5 và 1152.1 ms. Với RSA-1024, dòng lệnh chậm hơn trong process (8.9 so với 6.7 ms). 1.1 ms trong đó là khởi động process, đo bằng `openssl version`. Phần còn lại có lẽ là nạp provider và ghi file PEM, chưa đo riêng. Với khóa lớn hơn, phần này chìm trong độ dao động giữa các khóa.

> Ở OpenSSL 3.0.2, hơn một nửa thời gian sinh khóa RSA-2048 không nằm ở Miller-Rabin mà ở phép `gcd(Y - 1, e)`. Phép này chạy trên mọi số $Y$, khoảng 355 số mỗi thừa số, trước cả bước chia thử. Miller-Rabin chỉ chạy trên khoảng 60 số qua chia thử. Một phép `gcd` constant-time ở 1024 bit (120.45 µs) lại tốn hơn nửa một vòng Miller-Rabin (218.64 µs).

## 3. Các số trong private key

RFC 8017 mục 3.2 định nghĩa hai dạng private key. Dạng thứ nhất là cặp $(n, d)$. Dạng thứ hai là bộ năm số $(p, q, d_P, d_Q, q_{Inv})$, cộng một bộ ba $(r_i, d_i, t_i)$ cho mỗi thừa số từ thứ ba trở đi. Ở đây $r_i$ là thừa số nguyên tố thứ $i$ của $n$, với $i \ge 3$, vì hai thừa số đầu là $p$ và $q$. Số mũ CRT $d_i = d \bmod (r_i - 1)$ thỏa $e \cdot d_i \equiv 1 \pmod{r_i - 1}$. Hệ số CRT $t_i$ là nghịch đảo modulo $r_i$ của tích mọi thừa số đứng trước, ví dụ $t_3 = (pq)^{-1} \bmod r_3$ (RFC 8017 mục 3.2 và phụ lục A.1.2). Cấu trúc byte của bộ ba này ở mục 9.2. Cấu trúc RSAPrivateKey ở RFC 8017 phụ lục A.1.2 lưu cả hai dạng, kèm thêm $e$. OpenSSL đặt cho mỗi số một tên tham số riêng:

<div align="center">

| Số | Trường RSAPrivateKey | Tham số OpenSSL | Định nghĩa | Dùng khi |
|:---|:---|:---|:---|:---|
| $n$ | `modulus` | `n` | $p \cdot q$ | mọi phép tính |
| $e$ | `publicExponent` | `e` | số mũ công khai | blinding, kiểm sau CRT |
| $d$ | `privateExponent` | `d` | $e^{-1} \bmod \lambda(n)$ | ký không qua CRT |
| $p$ | `prime1` | `rsa-factor1` | thừa số thứ nhất | ký bằng CRT |
| $q$ | `prime2` | `rsa-factor2` | thừa số thứ hai | ký bằng CRT |
| $d_P$ | `exponent1` | `rsa-exponent1` | $d \bmod (p - 1)$ | ký bằng CRT |
| $d_Q$ | `exponent2` | `rsa-exponent2` | $d \bmod (q - 1)$ | ký bằng CRT |
| $q_{Inv}$ | `coefficient` | `rsa-coefficient1` | $q^{-1} \bmod p$ | ghép hai nửa CRT |

</div>

Thông tin thật chỉ nằm ở $p$, $q$ và $e$. Năm số còn lại ($n$, $d$, $d_P$, $d_Q$, $q_{Inv}$) tính được từ $p$, $q$ và $e$, và file lưu sẵn chúng để không phải tính lại mỗi lần ký. Chương trình dưới đây đọc tám số của khóa mẫu bằng `EVP_PKEY_get_bn_param`, kiểm từng quan hệ giữa chúng, rồi tính lại $d$, $d_P$, $d_Q$, $q_{Inv}$ chỉ từ $(p, q, e)$:

<details>
<summary>Code</summary>

```cpp
// Read the eight numbers of an RSA private key, check every relation between
// them, and test whether d was reduced mod lambda(n) or mod phi(n).
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra numbers_key.cpp -o numbers_key -lcrypto && ./numbers_key example/private.pem
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <cstdio>
#include <cstdlib>
#include <string>

struct field_t {
    const char* name;
    const char* param;
    const char* asn1;
};

static const field_t fields[] = {
    {"n", OSSL_PKEY_PARAM_RSA_N, "modulus"},
    {"e", OSSL_PKEY_PARAM_RSA_E, "publicExponent"},
    {"d", OSSL_PKEY_PARAM_RSA_D, "privateExponent"},
    {"p", OSSL_PKEY_PARAM_RSA_FACTOR1, "prime1"},
    {"q", OSSL_PKEY_PARAM_RSA_FACTOR2, "prime2"},
    {"dP", OSSL_PKEY_PARAM_RSA_EXPONENT1, "exponent1"},
    {"dQ", OSSL_PKEY_PARAM_RSA_EXPONENT2, "exponent2"},
    {"qInv", OSSL_PKEY_PARAM_RSA_COEFFICIENT1, "coefficient"},
};

static void die(const char* what) {
    std::fprintf(stderr, "error: %s\n", what);
    std::exit(1);
}

static const char* yes_no(bool v) {
    return v ? "yes" : "no";
}

static std::string dec(const BIGNUM* bn) {
    char* s = BN_bn2dec(bn);
    if (s == nullptr)
        die("BN_bn2dec");
    std::string out = s;
    OPENSSL_free(s);
    return out;
}

static BIGNUM* new_bn() {
    BIGNUM* bn = BN_new();
    if (bn == nullptr)
        die("BN_new");
    return bn;
}

static void ok(int rc, const char* what) {
    if (rc != 1)
        die(what);
}

int main(int argc, char** argv) {
    if (argc != 2)
        die("usage: numbers_key <private.pem>");
    FILE* f = std::fopen(argv[1], "r");
    if (f == nullptr)
        die("open");
    EVP_PKEY* pkey = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    if (pkey == nullptr)
        die("PEM_read_PrivateKey");

    BIGNUM* v[8] = {};
    for (int i = 0; i < 8; i++) {
        if (EVP_PKEY_get_bn_param(pkey, fields[i].param, &v[i]) != 1)
            die(fields[i].param);
        std::printf("%-4s param %-16s field %-15s %4d bits\n", fields[i].name, fields[i].param,
                    fields[i].asn1, BN_num_bits(v[i]));
    }
    BIGNUM *n = v[0], *e = v[1], *d = v[2], *p = v[3], *q = v[4];
    BIGNUM *dp = v[5], *dq = v[6], *qinv = v[7];

    std::printf("e = %s\n", dec(e).c_str());

    BN_CTX* ctx = BN_CTX_new();
    BIGNUM *t = new_bn(), *p1 = new_bn(), *q1 = new_bn(), *g = new_bn();
    BIGNUM *phi = new_bn(), *lam = new_bn(), *rem = new_bn(), *quo = new_bn();
    BIGNUM *inv_lam = new_bn(), *inv_phi = new_bn(), *ed = new_bn();

    ok(BN_mul(t, p, q, ctx), "mul");
    std::printf("n == p * q: %s\n", yes_no(BN_cmp(t, n) == 0));
    ok(BN_sub(p1, p, BN_value_one()), "sub");
    ok(BN_sub(q1, q, BN_value_one()), "sub");
    ok(BN_mod(t, d, p1, ctx), "mod");
    std::printf("dP == d mod (p - 1): %s\n", yes_no(BN_cmp(t, dp) == 0));
    ok(BN_mod(t, d, q1, ctx), "mod");
    std::printf("dQ == d mod (q - 1): %s\n", yes_no(BN_cmp(t, dq) == 0));
    ok(BN_mod_mul(t, qinv, q, p, ctx), "mod_mul");
    std::printf("qInv * q mod p == 1: %s\n", yes_no(BN_is_one(t)));

    // phi = (p - 1)(q - 1), lambda = phi / gcd(p - 1, q - 1)
    ok(BN_gcd(g, p1, q1, ctx), "gcd");
    ok(BN_mul(phi, p1, q1, ctx), "mul");
    ok(BN_div(lam, nullptr, phi, g, ctx), "div");
    std::printf("gcd(p - 1, q - 1) = %s\n", dec(g).c_str());
    std::printf("bits: phi = %d, lambda = %d\n", BN_num_bits(phi), BN_num_bits(lam));
    ok(BN_div(quo, rem, phi, lam, ctx), "div");
    std::printf("phi / lambda = %s, remainder %s, equals gcd: %s\n", dec(quo).c_str(),
                dec(rem).c_str(), yes_no(BN_cmp(quo, g) == 0));

    ok(BN_mul(ed, e, d, ctx), "mul");
    ok(BN_mod(t, ed, lam, ctx), "mod");
    std::printf("e * d mod lambda == 1: %s\n", yes_no(BN_is_one(t)));
    // e * d mod phi is 1 plus a multiple of lambda that is smaller than phi
    ok(BN_mod(t, ed, phi, ctx), "mod");
    std::printf("e * d mod phi == 1: %s\n", yes_no(BN_is_one(t)));
    ok(BN_sub(t, t, BN_value_one()), "sub");
    ok(BN_div(quo, rem, t, lam, ctx), "div");
    std::printf("(e * d mod phi - 1) / lambda = %s, remainder %s\n", dec(quo).c_str(),
                dec(rem).c_str());

    if (BN_mod_inverse(inv_lam, e, lam, ctx) == nullptr)
        die("inverse lambda");
    if (BN_mod_inverse(inv_phi, e, phi, ctx) == nullptr)
        die("inverse phi");
    bool by_lam = BN_cmp(d, inv_lam) == 0;
    bool by_phi = BN_cmp(d, inv_phi) == 0;
    std::printf("d == e^-1 mod lambda: %s\n", yes_no(by_lam));
    std::printf("d == e^-1 mod phi: %s\n", yes_no(by_phi));
    // e^-1 mod phi - e^-1 mod lambda is a multiple of lambda below phi
    ok(BN_sub(t, inv_phi, inv_lam), "sub");
    ok(BN_div(quo, rem, t, lam, ctx), "div");
    std::printf("(e^-1 mod phi - e^-1 mod lambda) / lambda = %s, remainder %s\n",
                dec(quo).c_str(), dec(rem).c_str());
    std::printf("d < lambda: %s\n", yes_no(BN_cmp(d, lam) < 0));
    int half = BN_num_bits(n) / 2;
    std::printf("bits(d) = %d > nbits / 2 = %d: %s\n", BN_num_bits(d), half,
                yes_no(BN_num_bits(d) > half));
    std::printf("p > q: %s\n", yes_no(BN_cmp(p, q) > 0));

    // Recompute d, dP, dQ, qInv from (p, q, e) only.
    BIGNUM *r_dp = new_bn(), *r_dq = new_bn(), *r_qinv = new_bn();
    if (BN_mod_inverse(r_dp, e, p1, ctx) == nullptr)
        die("inverse p - 1");
    if (BN_mod_inverse(r_dq, e, q1, ctx) == nullptr)
        die("inverse q - 1");
    if (BN_mod_inverse(r_qinv, q, p, ctx) == nullptr)
        die("inverse q mod p");
    std::printf("recomputed d = e^-1 mod lambda equals file: %s\n", yes_no(by_lam));
    std::printf("recomputed dP = e^-1 mod (p - 1) equals file: %s\n",
                yes_no(BN_cmp(r_dp, dp) == 0));
    std::printf("recomputed dQ = e^-1 mod (q - 1) equals file: %s\n",
                yes_no(BN_cmp(r_dq, dq) == 0));
    std::printf("recomputed qInv = q^-1 mod p equals file: %s\n",
                yes_no(BN_cmp(r_qinv, qinv) == 0));
    ok(BN_mod(t, inv_phi, p1, ctx), "mod");
    bool dp_same = BN_cmp(t, dp) == 0;
    ok(BN_mod(t, inv_phi, q1, ctx), "mod");
    bool dq_same = BN_cmp(t, dq) == 0;
    std::printf("dP, dQ from e^-1 mod phi instead: %s, %s\n", yes_no(dp_same), yes_no(dq_same));

    const char* path = "neither";
    if (by_lam && by_phi)
        path = "both (cannot tell)";
    else if (by_lam)
        path = "lambda (SP 800-56B path)";
    else if (by_phi)
        path = "phi (legacy path)";
    std::printf("d was reduced mod: %s\n", path);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra numbers_key.cpp -o numbers_key -lcrypto && ./numbers_key example/private.pem
# -> n    param n                field modulus         2048 bits
# -> e    param e                field publicExponent    17 bits
# -> d    param d                field privateExponent 2046 bits
# -> p    param rsa-factor1      field prime1          1024 bits
# -> q    param rsa-factor2      field prime2          1024 bits
# -> dP   param rsa-exponent1    field exponent1       1022 bits
# -> dQ   param rsa-exponent2    field exponent2       1022 bits
# -> qInv param rsa-coefficient1 field coefficient     1023 bits
# -> e = 65537
# -> n == p * q: yes
# -> dP == d mod (p - 1): yes
# -> dQ == d mod (q - 1): yes
# -> qInv * q mod p == 1: yes
# -> gcd(p - 1, q - 1) = 2
# -> bits: phi = 2048, lambda = 2047
# -> phi / lambda = 2, remainder 0, equals gcd: yes
# -> e * d mod lambda == 1: yes
# -> e * d mod phi == 1: yes
# -> (e * d mod phi - 1) / lambda = 0, remainder 0
# -> d == e^-1 mod lambda: yes
# -> d == e^-1 mod phi: yes
# -> (e^-1 mod phi - e^-1 mod lambda) / lambda = 0, remainder 0
# -> d < lambda: yes
# -> bits(d) = 2046 > nbits / 2 = 1024: yes
# -> p > q: no
# -> recomputed d = e^-1 mod lambda equals file: yes
# -> recomputed dP = e^-1 mod (p - 1) equals file: yes
# -> recomputed dQ = e^-1 mod (q - 1) equals file: yes
# -> recomputed qInv = q^-1 mod p equals file: yes
# -> dP, dQ from e^-1 mod phi instead: yes, yes
# -> d was reduced mod: both (cannot tell)
```

</details>

- Tám dòng đầu ghi tên ngắn, tên tham số OpenSSL, tên trường trong RFC 8017 phụ lục A.1.2 và số bit. $e$ dài 17 bit vì nó là $65537 = 2^{16} + 1$. $p$ và $q$ mỗi số dài 1024 bit, một nửa của $n$. Theo định nghĩa $d_P < p - 1$, $d_Q < q - 1$ và $q_{Inv} < p$, nên ba số này dài tối đa 1024 bit. Ở khóa mẫu chúng dài 1022, 1022 và 1023 bit.
- Bốn dòng `n == p * q`, `dP == d mod (p - 1)`, `dQ == d mod (q - 1)` và `qInv * q mod p == 1` là các quan hệ của RFC 8017 mục 3.2. Cả bốn đúng.
- `gcd(p - 1, q - 1) = 2`, giá trị nhỏ nhất có thể, vì $p - 1$ và $q - 1$ đều chẵn. Dòng `phi / lambda = 2, remainder 0, equals gcd: yes` cho thấy $\varphi(n) = \gamma \cdot \lambda(n)$ với $\gamma = 2$ (mục 2.4, 4.3).
- `e * d mod lambda == 1: yes` là điều kiện của RFC 8017 mục 3.2. Khóa này còn thỏa cả điều kiện theo $\varphi(n)$: dòng `(e * d mod phi - 1) / lambda = 0` cho thấy $ed \bmod \varphi(n) = 1$. Nói chung $ed \bmod \varphi(n)$ là 1 cộng một bội của $\lambda(n)$ nhỏ hơn $\varphi(n)$.
- `d == e^-1 mod lambda: yes` và `d == e^-1 mod phi: yes`: hai nghịch đảo lệch nhau một bội của $\lambda(n)$ nhỏ hơn $\varphi(n)$, và ở khóa này chúng bằng nhau. Vậy $d$ không cho biết khóa đi đường nào. Dòng `p > q: no` thì cho biết: đường legacy của OpenSSL 3.0.2 luôn đổi chỗ để $p > q$ (mục 2.2), nên khóa mẫu không do đường đó sinh ra.
- `d < lambda: yes` và `bits(d) = 2046 > nbits / 2 = 1024: yes` là hai vế của điều kiện $2^{b/2} < d < \mathrm{LCM}(p - 1, q - 1)$ trong NIST SP 800-56B mục 6.2.1.
- Bốn dòng `recomputed ... equals file: yes`: $d$, $d_P$, $d_Q$, $q_{Inv}$ tính chỉ từ $(p, q, e)$ khớp với file. $d_P$ và $d_Q$ ở đây tính thẳng bằng $e^{-1} \bmod (p - 1)$ và $e^{-1} \bmod (q - 1)$, đúng định nghĩa $e \cdot d_P \equiv 1 \pmod{p - 1}$ của RFC 8017 mục 3.2, không qua $d$.
- `dP, dQ from e^-1 mod phi instead: yes, yes`: dùng nghịch đảo theo $\varphi(n)$ làm $d$ cũng cho đúng $d_P$, $d_Q$ đó, vì $p - 1$ và $q - 1$ đều là ước của $\lambda(n)$. Ba số CRT giống nhau ở mọi cách chọn $d$.

> File private key chỉ chứa ba số độc lập là $p$, $q$ và $e$. Mọi số khác là phần tính sẵn. Vì vậy lộ một số bí mật như $d$ hay $d_P$ cũng là lộ $p$ và $q$ (mục 7).

## 4. $\lambda(n)$ và $\varphi(n)$

Số mũ $d$ chỉ cần thỏa $ed \equiv 1$ theo modulo $\lambda(n) = \mathrm{lcm}(p - 1, q - 1)$, không cần theo modulo $\varphi(n) = (p - 1)(q - 1)$. Bài báo RSA năm 1978 chọn $d$ theo $\varphi(n)$ (công thức (5) của bài báo). RFC 8017 mục 3.2 và FIPS 186-4 phụ lục B.3.1 dùng $\lambda(n)$. Cả hai đều cho $d$ dùng được. Điều kiện $ed \equiv 1 \pmod{\lambda(n)}$ là cần và đủ. $\varphi(n)$ là một bội của $\lambda(n)$, nên điều kiện theo $\varphi(n)$ chặt hơn mức cần. $\lambda$ ở đây là hàm Carmichael, RFC 8017 mục 3.1 định nghĩa nó là $\mathrm{LCM}(r_1 - 1, \ldots, r_u - 1)$, với $r_1 = p$, $r_2 = q$, ... là các thừa số nguyên tố của $n$.

### 4.1. Điều kiện của $e$ và $d$

Ký rồi xác minh phải trả lại đúng khối ban đầu, với mọi $x$ từ 0 tới $n - 1$. Điều này tương đương với một điều kiện duy nhất trên $ed$:

$$
x^{ed} \equiv x \pmod{n} \;\text{ for all } x
\quad\Longleftrightarrow\quad
ed \equiv 1 \pmod{\lambda(n)}
$$

Hai chiều được chứng minh ở mục 4.3. Bậc (order) của $x$ modulo $n$ là số mũ dương nhỏ nhất $L$ có $x^{L} \equiv 1 \pmod{n}$. Ý chính là: bậc của mọi $x$ nguyên tố cùng nhau với $n$ đều là ước của $\lambda(n)$, nên chỉ cần $ed - 1$ là bội của $\lambda(n)$. $\lambda(n)$ là số nhỏ nhất làm $x^{\lambda(n)} \equiv 1$ đúng cho mọi $x$ nguyên tố cùng nhau với $n$.

### 4.2. Mô hình hai đồng hồ

Theo CRT, mỗi số modulo $n$ ứng với đúng một cặp (số dư modulo $p$, số dư modulo $q$). Lũy thừa $x^{L} \bmod n$ vì vậy là hai đồng hồ chạy song song. Theo định lý Fermat nhỏ, $x^{p - 1} \equiv 1 \pmod{p}$ khi $p$ không chia hết $x$. Kim modulo $p$ vì thế quay về 1 sau một số bước bằng bậc của $x$ modulo $p$, một ước của $p - 1$. Kim modulo $q$ quay về 1 sau một số bước bằng bậc của $x$ modulo $q$, một ước của $q - 1$. $x^{L} \equiv 1 \pmod{n}$ khi cả hai kim cùng về 1, tức khi $L$ là bội chung của hai bậc. Số nhỏ nhất dùng được cho mọi $x$ là $\mathrm{lcm}(p - 1, q - 1)$, không phải tích $(p - 1)(q - 1)$.

Chương trình dưới đây dùng khóa nhỏ $p = 61$, $q = 53$, $e = 17$ của [public-key.md](../public-key/public-key.md) mục 2, có $n = 3233$, $\lambda(n) = 780$ và $d = 413$. Nó tính lũy thừa của $x = 5$ theo từng modulo, tìm bậc của mọi phần tử bằng phép nhân lặp, rồi thử từng ứng viên $d$ trên cả 3233 giá trị của $m$:

<details>
<summary>Code</summary>

```cpp
// Toy key p = 61, q = 53, e = 17: why lambda(n) = 780 is enough as the
// exponent modulus and phi(n) = 3120 is a multiple of it. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra toy_lambda.cpp -o toy_lambda && ./toy_lambda
#include <cstdint>
#include <cstdio>

using u64 = uint64_t;
using i64 = int64_t;

static u64 gcd(u64 a, u64 b) {
    while (b != 0) {
        u64 t = a % b;
        a = b;
        b = t;
    }
    return a;
}

static u64 lcm(u64 a, u64 b) {
    return a / gcd(a, b) * b;
}

static u64 mod_pow(u64 base, u64 exp, u64 mod) {
    u64 result = 1 % mod;
    base %= mod;
    while (exp > 0) {
        if (exp & 1)
            result = result * base % mod;
        base = base * base % mod;
        exp >>= 1;
    }
    return result;
}

static u64 mod_inverse(u64 a, u64 mod) {
    i64 r0 = (i64)mod, r1 = (i64)a;
    i64 t0 = 0, t1 = 1;
    while (r1 != 0) {
        i64 q = r0 / r1;
        i64 r2 = r0 - q * r1;
        i64 t2 = t0 - q * t1;
        r0 = r1;
        r1 = r2;
        t0 = t1;
        t1 = t2;
    }
    i64 x = t0 % (i64)mod;
    if (x < 0)
        x += (i64)mod;
    return (u64)x;
}

// Smallest L >= 1 with x^L == 1 mod n, for gcd(x, n) = 1.
static u64 order(u64 x, u64 n) {
    u64 y = x % n;
    u64 len = 1;
    while (y != 1) {
        y = y * x % n;
        len++;
    }
    return len;
}

// Number of m in [0, n) where (m^e)^d mod n != m.
static u64 failures(u64 e, u64 d, u64 n) {
    u64 bad = 0;
    for (u64 m = 0; m < n; m++) {
        if (mod_pow(mod_pow(m, e, n), d, n) != m)
            bad++;
    }
    return bad;
}

int main() {
    const u64 p = 61, q = 53, e = 17;
    const u64 n = p * q;
    const u64 phi = (p - 1) * (q - 1);
    const u64 lam = lcm(p - 1, q - 1);
    std::printf("n = %llu, phi = %llu, lambda = %llu, phi / lambda = %llu\n",
                (unsigned long long)n, (unsigned long long)phi, (unsigned long long)lam,
                (unsigned long long)(phi / lam));

    const u64 x = 5;
    const u64 exps[] = {gcd(p - 1, q - 1), q - 1, p - 1, lam, phi};
    for (u64 len : exps) {
        std::printf("x = %llu, L = %4llu: x^L mod 61 = %2llu, mod 53 = %2llu, mod 3233 = %4llu\n",
                    (unsigned long long)x, (unsigned long long)len,
                    (unsigned long long)mod_pow(x, len, p), (unsigned long long)mod_pow(x, len, q),
                    (unsigned long long)mod_pow(x, len, n));
    }

    std::printf("order of 5: mod 61 = %llu, mod 53 = %llu, mod 3233 = %llu\n",
                (unsigned long long)order(x, p), (unsigned long long)order(x, q),
                (unsigned long long)order(x, n));

    u64 units = 0, max_ord = 0, at_max = 0, ord_lcm = 1, lam_ok = 0;
    for (u64 y = 1; y < n; y++) {
        if (gcd(y, n) != 1)
            continue;
        units++;
        u64 o = order(y, n);
        ord_lcm = lcm(ord_lcm, o);
        if (o > max_ord) {
            max_ord = o;
            at_max = 0;
        }
        if (o == max_ord)
            at_max++;
        if (mod_pow(y, lam, n) == 1)
            lam_ok++;
    }
    std::printf("units x in [1, n) with gcd(x, n) = 1: %llu\n", (unsigned long long)units);
    std::printf("largest order = %llu, x with that order = %llu\n", (unsigned long long)max_ord,
                (unsigned long long)at_max);
    std::printf("x^lambda == 1 for %llu of %llu units\n", (unsigned long long)lam_ok,
                (unsigned long long)units);
    std::printf("lcm of all orders = %llu, equals largest order: %s, equals lambda: %s\n",
                (unsigned long long)ord_lcm, ord_lcm == max_ord ? "yes" : "no",
                ord_lcm == lam ? "yes" : "no");

    const u64 d_phi = mod_inverse(e, phi);
    std::printf("e^-1 mod lambda = %llu, e^-1 mod phi = %llu\n",
                (unsigned long long)mod_inverse(e, lam), (unsigned long long)d_phi);
    for (u64 k = 0; k < 4; k++) {
        u64 d = 413 + k * lam;
        const char* tag = d == d_phi ? "  <- e^-1 mod phi" : "";
        std::printf("d = 413 + %llu * 780 = %4llu: e * d mod lambda = %llu, failures = %llu%s\n",
                    (unsigned long long)k, (unsigned long long)d,
                    (unsigned long long)(e * d % lam), (unsigned long long)failures(e, d, n), tag);
    }
    const u64 bad_d = 414;
    std::printf("d = %llu: e * d mod lambda = %llu, failures = %llu\n", (unsigned long long)bad_d,
                (unsigned long long)(e * bad_d % lam), (unsigned long long)failures(e, bad_d, n));
    std::printf("d = %llu: m with (m^e)^d == m, as (m mod p, m mod q):", (unsigned long long)bad_d);
    for (u64 m = 0; m < n; m++) {
        if (mod_pow(mod_pow(m, e, n), bad_d, n) == m)
            std::printf(" %llu (%llu, %llu)", (unsigned long long)m, (unsigned long long)(m % p),
                        (unsigned long long)(m % q));
    }
    std::printf("\n");
    std::printf("d = %llu: gcd(e * d - 1, p - 1) = %llu, gcd(e * d - 1, q - 1) = %llu\n",
                (unsigned long long)bad_d, (unsigned long long)gcd(e * bad_d - 1, p - 1),
                (unsigned long long)gcd(e * bad_d - 1, q - 1));
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra toy_lambda.cpp -o toy_lambda && ./toy_lambda
# -> n = 3233, phi = 3120, lambda = 780, phi / lambda = 4
# -> x = 5, L =    4: x^L mod 61 = 15, mod 53 = 42, mod 3233 =  625
# -> x = 5, L =   52: x^L mod 61 = 16, mod 53 =  1, mod 3233 = 1114
# -> x = 5, L =   60: x^L mod 61 =  1, mod 53 = 15, mod 3233 =  916
# -> x = 5, L =  780: x^L mod 61 =  1, mod 53 =  1, mod 3233 =    1
# -> x = 5, L = 3120: x^L mod 61 =  1, mod 53 =  1, mod 3233 =    1
# -> order of 5: mod 61 = 30, mod 53 = 52, mod 3233 = 780
# -> units x in [1, n) with gcd(x, n) = 1: 3120
# -> largest order = 780, x with that order = 1152
# -> x^lambda == 1 for 3120 of 3120 units
# -> lcm of all orders = 780, equals largest order: yes, equals lambda: yes
# -> e^-1 mod lambda = 413, e^-1 mod phi = 2753
# -> d = 413 + 0 * 780 =  413: e * d mod lambda = 1, failures = 0
# -> d = 413 + 1 * 780 = 1193: e * d mod lambda = 1, failures = 0
# -> d = 413 + 2 * 780 = 1973: e * d mod lambda = 1, failures = 0
# -> d = 413 + 3 * 780 = 2753: e * d mod lambda = 1, failures = 0  <- e^-1 mod phi
# -> d = 414: e * d mod lambda = 18, failures = 3229
# -> d = 414: m with (m^e)^d == m, as (m mod p, m mod q): 0 (0, 0) 1 (1, 1) 1220 (0, 1) 2014 (1, 0)
# -> d = 414: gcd(e * d - 1, p - 1) = 1, gcd(e * d - 1, q - 1) = 1
```

</details>

- Dòng đầu: $\varphi(n)/\lambda(n) = 4 = \gcd(60, 52)$.
- Năm dòng `x = 5` là hai kim đồng hồ. $L = 52 = q - 1$ cho 1 modulo 53 nhưng 16 modulo 61, nên chưa bằng 1 modulo $n$. $L = 60 = p - 1$ cho 1 modulo 61 nhưng 15 modulo 53. $L = 780 = \mathrm{lcm}(60, 52)$ là bội của cả hai, nên bằng 1 modulo cả hai số nguyên tố, tức bằng 1 modulo 3233. $L = 3120$ cũng được, vì là bội của 780. $L = 4 = \gcd(60, 52)$ không được ở modulo nào.
- `order of 5: mod 61 = 30, mod 53 = 52, mod 3233 = 780`: bậc modulo $n$ là lcm của hai bậc, $\mathrm{lcm}(30, 52) = 780$. Bậc modulo 61 chỉ là 30, một ước thật sự của $p - 1 = 60$. Định lý Fermat nhỏ chỉ bảo đảm bậc là ước của $p - 1$.
- `units ... 3120`: có $\varphi(n) = 3120$ phần tử nguyên tố cùng nhau với $n$. Bậc lớn nhất là 780, có 1152 phần tử đạt bậc này, và không phần tử nào có bậc 3120. `lcm of all orders = 780`: 780 là số mũ nhỏ nhất dùng được cho mọi phần tử, đúng bằng $\lambda(n)$.
- `e^-1 mod lambda = 413, e^-1 mod phi = 2753` là hai cách chọn $d$ hay gặp. Bốn dòng `d = 413 + k * 780` và hai dòng `d = 414` thuộc mục 4.4.

### 4.3. Chứng minh

Gọi $\lambda = \lambda(n)$ và giả sử $ed - 1$ là một bội dương của $\lambda$. Lấy một $x$ bất kỳ từ 0 tới $n - 1$, xét riêng modulo $p$:

- Nếu $p$ không chia hết $x$: $\lambda$ là bội của $p - 1$, nên $ed - 1$ cũng là bội của $p - 1$, và $(ed - 1)/(p - 1)$ là số nguyên. Theo Fermat nhỏ, $x^{ed - 1} = \big(x^{p - 1}\big)^{(ed - 1)/(p - 1)} \equiv 1 \pmod{p}$. Nhân hai vế với $x$ được $x^{ed} \equiv x \pmod{p}$.
- Nếu $p$ chia hết $x$: cả $x^{ed}$ lẫn $x$ đều chia hết cho $p$, nên $x^{ed} \equiv x \pmod{p}$.

Lập luận y hệt cho $q$. Vậy $p$ và $q$ cùng chia hết $x^{ed} - x$. Hai số nguyên tố khác nhau cùng chia hết một số thì tích của chúng cũng chia hết số đó, nên $x^{ed} \equiv x \pmod{n}$. Chỗ cần $\mathrm{lcm}$ là bước Fermat: $\lambda$ phải là bội của $p - 1$ cho trường hợp modulo $p$, và là bội của $q - 1$ cho trường hợp modulo $q$.

Chiều ngược lại cần một phần tử có bậc đúng bằng $\lambda$. Gọi $g_p$ là căn nguyên thủy (primitive root) modulo $p$, tức phần tử có bậc $p - 1$, và $g_q$ là căn nguyên thủy modulo $q$. Theo CRT có $x$ với $x \equiv g_p \pmod{p}$ và $x \equiv g_q \pmod{q}$. Bậc của $x$ là bội của cả $p - 1$ lẫn $q - 1$, nên bằng $\lambda$. Nếu $x^{ed} \equiv x$ thì $x^{ed - 1} \equiv 1$, nên $\lambda$ chia hết $ed - 1$. Lab ở mục 4.2 đếm được 1152 phần tử có bậc $\lambda = 780$ với khóa nhỏ.

Từ $\mathrm{lcm}(a, b) \cdot \gcd(a, b) = a \cdot b$ suy ra quan hệ giữa hai hàm:

$$
\varphi(n) = (p - 1)(q - 1) = \lambda(n) \cdot \gcd(p - 1,\; q - 1)
$$

Vậy $\lambda(n)$ là ước của $\varphi(n)$. Mọi $d$ thỏa $ed \equiv 1 \pmod{\varphi(n)}$ đều thỏa $ed \equiv 1 \pmod{\lambda(n)}$, nên cách chọn của bài báo 1978 vẫn đúng, chỉ là không nhỏ nhất. HAC Note 8.5 nhận xét: với $p$, $q$ ngẫu nhiên, $\gcd(p - 1, q - 1)$ thường nhỏ, nên $\varphi(n)$ và $\lambda(n)$ dài gần bằng nhau. Mục 2.4 đo được tỉ số từ 2 tới 434 trên 50 khóa RSA-2048, và khóa mẫu có tỉ số 2.

### 4.4. Các giá trị $d$ hợp lệ

Điều kiện chỉ ràng buộc $d$ theo modulo $\lambda(n)$, nên mọi $d + j\lambda(n)$ đều ký đúng. Ở khóa nhỏ, bốn giá trị 413, 1193, 1973 và 2753 đều có `failures = 0` trên cả 3233 giá trị của $m$, kể cả các $m$ là bội của 61 hay 53. Giá trị 2753 ($j = 3$) chính là $e^{-1} \bmod \varphi(n)$.

Lệch một đơn vị là hỏng. $d = 414$ có $17 \cdot 414 \bmod 780 = 18$, khác 1, và sai ở 3229 trong 3233 giá trị. Chỉ 4 giá trị của $m$ còn đúng: những $m$ có số dư modulo mỗi thừa số là 0 hay 1. Dòng cuối của Output giải thích con số này: $(m^{e})^{d} = m \cdot m^{ed - 1}$, mà $\gcd(ed - 1, p - 1) = \gcd(ed - 1, q - 1) = 1$. Nếu $m^{ed - 1} \equiv 1 \pmod{p}$ thì bậc của $m$ modulo $p$ chia hết $ed - 1$. Theo Fermat nhỏ, bậc đó cũng chia hết $p - 1$, nên chia hết $\gcd(ed - 1, p - 1) = 1$. Vậy bậc bằng 1, tức $m \equiv 1 \pmod{p}$, và modulo $q$ cũng vậy. Cộng thêm trường hợp $m \equiv 0$, mỗi thừa số có hai giá trị, tổng cộng $2 \cdot 2 = 4$.

Các chuẩn thu hẹp tập giá trị theo những cách khác nhau:

<div align="center">

| Quy tắc | Điều kiện | Ở khóa nhỏ |
|:---|:---|:---|
| RFC 8017 mục 3.2 | $ed \equiv 1 \pmod{\lambda(n)}$ và $d < n$ | 413, 1193, 1973, 2753 |
| NIST SP 800-56B mục 6.2.1, FIPS 186-4 B.3.1 | $2^{b/2} < d < \mathrm{LCM}(p - 1, q - 1)$ | chỉ 413 |
| Đường legacy của OpenSSL | $d = e^{-1} \bmod \varphi(n)$ | 2753 |

</div>

Vì $d < \lambda(n)$ và $d$ chỉ xác định theo modulo $\lambda(n)$, hai chuẩn của NIST cho nhiều nhất một giá trị $d$ ứng với mỗi cặp $(p, q)$. Không có giá trị nào khi $e^{-1} \bmod \lambda(n)$ không lớn hơn $2^{b/2}$, và đường SP 800-56B khi đó tìm lại $p$, $q$ (mục 2.4). Ở khóa nhỏ, $n = 3233$ dài 12 bit, nên cận dưới là $2^{6} = 64$, và 413 thỏa cả hai vế.

> Cùng một khóa có thể có nhiều giá trị $d$ đều đúng, và `openssl pkey -check` nhận cả $d + \lambda(n)$ (mục 10.3). Muốn biết hai private key có phải một không thì so $p$ và $q$, không so $d$.

## 5. CRT

Ký bằng CRT thay một phép mũ modulo $n$ bằng hai phép mũ modulo $p$ và modulo $q$. Mỗi phép chạy trên số dài một nửa, với số mũ cũng dài một nửa. Theo mô hình đếm phép nhân ở [public-key.md](../public-key/public-key.md) mục 4.1, với một khóa 4096 bit, hai nửa cộng lại chỉ tốn khoảng một phần tư phép mũ đủ cỡ. Đổi lại, phép ký cần $p$, $q$ và ba số CRT, và một lỗi tính toán ở một nửa đủ làm lộ $p$ hay $q$ (mục 5.3). Hình ở mục 6.1 cho thấy chỗ của phép mũ CRT trong cả đường ký, giữa blinding và I2OSP.

### 5.1. RSASP1 theo CRT

RSASP1 là phép ký nguyên thủy của RFC 8017 mục 5.2.1, biến khối $m$ thành số $s$. Với private key dạng $(n, d)$, bước 2.a tính $s = m^{d} \bmod n$. Với dạng năm số, bước 2.b tính:

$$
s_1 = m^{d_P} \bmod p,
\qquad
s_2 = m^{d_Q} \bmod q,
\qquad
h = (s_1 - s_2) \cdot q_{Inv} \bmod p,
\qquad
s = s_2 + q \cdot h
$$

Hai số mũ được rút gọn được nhờ Fermat nhỏ: $d \equiv d_P \pmod{p - 1}$, nên $m^{d} \equiv m^{d_P} \pmod{p}$. Khi $p$ chia hết $m$ thì cả hai vế đều bằng 0. Vậy $s_1$ và $s_2$ là số dư của $m^{d}$ modulo $p$ và modulo $q$.

Bước ghép là công thức Garner (RFC 8017 mục 3.2, ghi chú 1). Modulo $q$, số hạng $q \cdot h$ bằng 0, nên $s \equiv s_2$. Modulo $p$, $q \cdot q_{Inv} \equiv 1$, nên $s \equiv s_2 + (s_1 - s_2) = s_1$. Ngoài ra $s_2 \le q - 1$ và $h \le p - 1$, nên $s \le pq - 1 < n$. Theo CRT, chỉ có một số trong $[0, n)$ thỏa cả hai đồng dư, nên $s$ đúng bằng $m^{d} \bmod n$.

Chương trình dưới đây ký một thông điệp 29 byte bằng tay theo RSASSA-PKCS1-v1_5 với SHA-256. Nó dựng khối $EM$ từng byte theo [public-key.md](../public-key/public-key.md) mục 10.2, tính $s$ theo cả bước 2.a lẫn bước 2.b, rồi so với chữ ký của `openssl dgst -sign`. Script đi kèm tạo file thông điệp `sign_msg.txt`, chạy chương trình, so hai file chữ ký bằng `cmp` và xác minh cả hai:

<details>
<summary>Code</summary>

```cpp
// RSASSA-PKCS1-v1_5 with SHA-256 by hand: EM, then s = m^d mod n and RSASP1
// with CRT, compared byte for byte with the signature from openssl dgst.
// Build and run (sign_own.sh creates the message and the OpenSSL signature):
//   g++ -std=c++17 -O2 -Wall -Wextra sign_own.cpp -o sign_own -lcrypto && bash sign_own.sh
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;

static bytes read_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    return bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

static void write_file(const char* path, const bytes& data) {
    std::ofstream out(path, std::ios::binary);
    out.write((const char*)data.data(), (std::streamsize)data.size());
}

static BIGNUM* get_bn(EVP_PKEY* key, const char* name) {
    BIGNUM* v = nullptr;
    EVP_PKEY_get_bn_param(key, name, &v);
    return v;
}

// I2OSP(x, k): big-endian, left-padded with zero bytes to exactly k bytes
static bytes i2osp(const BIGNUM* x, int k) {
    bytes out(k);
    BN_bn2binpad(x, out.data(), k);
    return out;
}

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s private.pem message openssl_sig\n", argv[0]);
        return 1;
    }
    FILE* f = std::fopen(argv[1], "r");
    EVP_PKEY* key = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);

    BIGNUM* n = get_bn(key, OSSL_PKEY_PARAM_RSA_N);
    BIGNUM* d = get_bn(key, OSSL_PKEY_PARAM_RSA_D);
    BIGNUM* p = get_bn(key, OSSL_PKEY_PARAM_RSA_FACTOR1);
    BIGNUM* q = get_bn(key, OSSL_PKEY_PARAM_RSA_FACTOR2);
    BIGNUM* dp = get_bn(key, OSSL_PKEY_PARAM_RSA_EXPONENT1);
    BIGNUM* dq = get_bn(key, OSSL_PKEY_PARAM_RSA_EXPONENT2);
    BIGNUM* qinv = get_bn(key, OSSL_PKEY_PARAM_RSA_COEFFICIENT1);
    int k = BN_num_bytes(n);
    std::printf("k = %d bytes (n has %d bits), p: %d bits, q: %d bits\n", k, BN_num_bits(n),
                BN_num_bits(p), BN_num_bits(q));
    std::printf("d: %d bits, dP: %d bits, dQ: %d bits, qInv: %d bits\n", BN_num_bits(d),
                BN_num_bits(dp), BN_num_bits(dq), BN_num_bits(qinv));

    // H = SHA-256(M)
    bytes msg = read_file(argv[2]);
    unsigned char h_buf[32];
    unsigned int h_len = 0;
    EVP_Digest(msg.data(), msg.size(), h_buf, &h_len, EVP_sha256(), nullptr);
    std::printf("H = ");
    for (unsigned int i = 0; i < h_len; i++)
        std::printf("%02x", h_buf[i]);
    std::printf("\n");

    // T = DigestInfo prefix for SHA-256 (RFC 8017 section 9.2, note 1) || H
    const unsigned char prefix[19] = {0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60,
                                      0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02,
                                      0x01, 0x05, 0x00, 0x04, 0x20};
    bytes t(prefix, prefix + sizeof(prefix));
    t.insert(t.end(), h_buf, h_buf + h_len);

    // EM = 0x00 || 0x01 || PS || 0x00 || T, PS = 0xff repeated k - tLen - 3 times
    size_t ps_len = (size_t)k - t.size() - 3;
    bytes em = {0x00, 0x01};
    em.insert(em.end(), ps_len, 0xff);
    em.push_back(0x00);
    em.insert(em.end(), t.begin(), t.end());
    size_t sep = 2 + ps_len;
    std::printf("EM: %zu bytes = 2 (00 01) + PS %zu (ff) + 1 (00) + T %zu (19 DigestInfo + %u H)\n",
                em.size(), ps_len, t.size(), h_len);
    std::printf("EM[0..1] = %02x %02x, EM[2] = %02x, EM[%zu] = %02x, EM[%zu] = %02x\n", em[0],
                em[1], em[2], sep - 1, em[sep - 1], sep, em[sep]);
    std::printf("EM[%zu..%zu] = %02x %02x %02x (T starts), EM[%d] = %02x = last byte of H\n", sep + 1,
                sep + 3, em[sep + 1], em[sep + 2], em[sep + 3], k - 1, em[k - 1]);

    BN_CTX* ctx = BN_CTX_new();
    BIGNUM* m = BN_bin2bn(em.data(), (int)em.size(), nullptr);

    // (a) s = m^d mod n
    BIGNUM* s_plain = BN_new();
    BN_mod_exp(s_plain, m, d, n, ctx);

    // (b) RSASP1 step 2.b: s_1 = m^dP mod p, s_2 = m^dQ mod q,
    //     h = (s_1 - s_2) * qInv mod p, s = s_2 + q * h
    BIGNUM* s1 = BN_new();
    BIGNUM* s2 = BN_new();
    BIGNUM* h = BN_new();
    BIGNUM* s_crt = BN_new();
    BN_mod_exp(s1, m, dp, p, ctx);
    BN_mod_exp(s2, m, dq, q, ctx);
    BN_mod_sub(h, s1, s2, p, ctx);
    BN_mod_mul(h, h, qinv, p, ctx);
    BN_mul(s_crt, q, h, ctx);
    BN_add(s_crt, s_crt, s2);
    std::printf("bits: s_1 = %d, s_2 = %d, h = %d, s = %d\n", BN_num_bits(s1), BN_num_bits(s2),
                BN_num_bits(h), BN_num_bits(s_crt));

    bytes sig_plain = i2osp(s_plain, k);
    bytes sig_crt = i2osp(s_crt, k);
    bytes sig_ossl = read_file(argv[3]);
    write_file("sign_own.bin", sig_crt);
    std::printf("openssl signature: %zu bytes\n", sig_ossl.size());
    std::printf("(a) m^d mod n == (b) CRT: %s\n", sig_plain == sig_crt ? "yes" : "no");
    std::printf("(b) CRT == openssl dgst -sign: %s\n", sig_crt == sig_ossl ? "yes" : "no");
    std::printf("first bytes: %02x %02x %02x %02x, last byte: %02x\n", sig_crt[0], sig_crt[1],
                sig_crt[2], sig_crt[3], sig_crt[k - 1]);
    return 0;
}
```

```bash
#!/bin/bash
# Fixed message, signature from openssl dgst, own signature, then both verified.
set -e
printf 'Pay 100 USD to account 12345\n' > sign_msg.txt
echo "message: $(wc -c < sign_msg.txt) bytes"
openssl dgst -sha256 -r sign_msg.txt
openssl dgst -sha256 -sign example/private.pem -out sign_ossl.bin sign_msg.txt
./sign_own example/private.pem sign_msg.txt sign_ossl.bin
cmp sign_own.bin sign_ossl.bin && echo "cmp: sign_own.bin and sign_ossl.bin identical"
openssl dgst -sha256 -verify example/public.pem -signature sign_ossl.bin sign_msg.txt
openssl dgst -sha256 -verify example/public.pem -signature sign_own.bin sign_msg.txt
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra sign_own.cpp -o sign_own -lcrypto && bash sign_own.sh
# -> message: 29 bytes
# -> 501dde38120341bc3daec284e69386670c9f41eb097ec6f6d1ebd83c2b4669f1 *sign_msg.txt
# -> k = 256 bytes (n has 2048 bits), p: 1024 bits, q: 1024 bits
# -> d: 2046 bits, dP: 1022 bits, dQ: 1022 bits, qInv: 1023 bits
# -> H = 501dde38120341bc3daec284e69386670c9f41eb097ec6f6d1ebd83c2b4669f1
# -> EM: 256 bytes = 2 (00 01) + PS 202 (ff) + 1 (00) + T 51 (19 DigestInfo + 32 H)
# -> EM[0..1] = 00 01, EM[2] = ff, EM[203] = ff, EM[204] = 00
# -> EM[205..207] = 30 31 30 (T starts), EM[255] = f1 = last byte of H
# -> bits: s_1 = 1023, s_2 = 1024, h = 1023, s = 2047
# -> openssl signature: 256 bytes
# -> (a) m^d mod n == (b) CRT: yes
# -> (b) CRT == openssl dgst -sign: yes
# -> first bytes: 46 dc 82 11, last byte: 05
# -> cmp: sign_own.bin and sign_ossl.bin identical
# -> Verified OK
# -> Verified OK
```

</details>

- `message: 29 bytes`: chuỗi `Pay 100 USD to account 12345` dài 28 ký tự, cộng ký tự xuống dòng của `printf`. Dòng hash của `openssl dgst -sha256 -r` và dòng `H = ...` của chương trình là cùng 32 byte, nên chương trình băm đúng đầu vào mà OpenSSL băm.
- `k = 256 bytes`: $k$ là số byte của $n$, như ở [public-key.md](../public-key/public-key.md).
- Bố cục $EM$: 256 = 2 + 202 + 1 + 51. $T$ dài 51 byte, gồm 19 byte DigestInfo của SHA-256 và 32 byte $H$. $PS$ là $k - 51 - 3 = 202$ byte `ff`. `EM[204] = 00` là byte ngăn cách, `EM[205..207] = 30 31 30` là đầu DigestInfo, và `EM[255] = f1` là byte cuối của $H$.
- `bits: s_1 = 1023, s_2 = 1024, h = 1023, s = 2047`: $s_1 < p$, $s_2 < q$ và $h < p$ đều là số nửa cỡ. $s$ dài 2047 bit, khớp với byte đầu `46` của chữ ký, nhỏ hơn `0x80`.
- `(a) m^d mod n == (b) CRT: yes`: hai dạng của RSASP1 cho cùng một số.
- `(b) CRT == openssl dgst -sign: yes` và dòng `cmp`: chữ ký tự tính trùng từng byte với chữ ký của OpenSSL. OpenSSL cũng ký bằng CRT (mục 5.2), và blinding của nó không đổi kết quả (mục 8).
- Hai dòng `Verified OK`: cả hai file chữ ký, vốn giống hệt nhau, đều qua phép xác minh bằng `example/public.pem`.

### 5.2. Đường CRT của OpenSSL

`rsa_ossl_private_encrypt` là hàm ký RSA mặc định của OpenSSL ([rsa_ossl.c L241-L371](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L241-L371)). Nó dùng CRT khi khóa có đủ năm số $p$, $q$, $d_P$, $d_Q$, $q_{Inv}$, hoặc khi khóa là multi-prime ([rsa_ossl.c L317-L323](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L317-L323)). Thiếu một trong năm số thì nó tính $m^{d} \bmod n$ bằng $d$ ([rsa_ossl.c L324-L343](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L324-L343)). Khi có đủ năm số, $d$ không được đọc ở bước này.

Phép CRT nằm trong `rsa_ossl_mod_exp` ([rsa_ossl.c L608-L977](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L608-L977)). Hàm có hai nhánh:

- **Nhánh smooth** chạy khi phép mũ là `BN_mod_exp_mont` mặc định, khóa không có thừa số thứ ba, và $p$, $q$ dài bằng nhau tính theo bit ([rsa_ossl.c L670-L674](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L670-L674)). Nó rút gọn đầu vào theo $q$ và $p$ bằng phép Montgomery constant-time, rồi gọi `BN_mod_exp_mont_consttime_x2` cho cả hai nửa ([rsa_ossl.c L682-L725](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L682-L725)). CPU có AVX-512 IFMA thì hai nửa chạy song song, không có thì chạy lần lượt ([bn_exp.c L1459-L1462](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L1459-L1462)).
- **Nhánh thường** làm cùng phép toán bằng `BN_mod` và `BN_mod_exp`, cho khóa multi-prime hay khóa có $p$, $q$ lệch độ dài.

Tên biến trong code ngược với RFC: `m1` là $s_2 = m^{d_Q} \bmod q$, còn `r1` là $s_1 = m^{d_P} \bmod p$. Ba dòng cuối của nhánh smooth là bước ghép: `r1 = (r1 - m1) mod p`, `r1 = r1 * iqmp mod p`, rồi `r0 = r1 * q + m1`. Đó đúng là $h$ và $s = s_2 + q \cdot h$ của RFC 8017.

Ở nhánh thường, sau phép trừ $s_1 - s_2$ có hai bước sửa dấu. Bước thứ nhất cộng $p$ khi hiệu âm ([rsa_ossl.c L831-L833](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L831-L833)). Bước thứ hai cộng $p$ thêm một lần nếu kết quả rút gọn vẫn âm. Comment đứng trước nó ghi rằng trường hợp này "will *never* happen with OpenSSL generated keys because they ensure p > q" ([rsa_ossl.c L853-L861](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L853-L861)). Lý do trong comment chỉ đúng với đường legacy: đường SP 800-56B cho $p < q$ ở khoảng một nửa số khóa (mục 2.2), và khóa mẫu là một khóa như vậy. Kết luận thì vẫn đúng với mọi khóa OpenSSL sinh ra. Khóa của đường SP 800-56B có $p$, $q$ dài bằng nhau nên đi nhánh smooth, nơi `bn_mod_sub_fixed_top` chịu được số trừ lớn hơn $p$ ([rsa_ossl.c L708-L714](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L708-L714)). Khóa đi nhánh thường đều do đường legacy sinh ra, và đường này đổi chỗ để $p > q$ (mục 2.2). Bước sửa thứ hai chỉ cần cho khóa có $p < q$ nhập từ nơi khác.

Lab dưới đây cho thấy nhánh nào của `rsa_ossl_mod_exp` chạy với ba khóa, và bước sửa dấu thứ hai có chạy thật hay không. Khóa (a) là `example/private.pem`, với hai thừa số 1024 bit và $p < q$. Khóa (b) là một khóa ba thừa số 2048 bit, sinh mới bằng `openssl genpkey`. Khóa (c) cũng có $p < q$, nhưng $p$ dài 960 bit còn $q$ dài 1088 bit. Chương trình tìm hai số nguyên tố của khóa (c) bằng một phép tìm cố định trên SHA-256, nên lần chạy nào cũng ra cùng khóa. Nó tính $d = e^{-1} \bmod \lambda(n)$, $d_P$, $d_Q$, $q_{Inv}$, rồi ghi khóa bằng `EVP_PKEY_fromdata` và `PEM_write_PrivateKey`. Với mỗi khóa, script ký `sign_msg.txt` một lần bằng `openssl dgst -sign` dưới gdb, như mục 5.4. Với khóa (a) và (c), gdb còn in các lời gọi `BN_sub`, `BN_add`, `BN_mul`, `BN_div` và `BN_is_negative`, từ phép mũ nửa cỡ đầu tiên tới phép kiểm sau CRT. Mỗi toán hạng được in dấu, đọc từ trường `neg` của `BIGNUM`. Mỗi chữ ký được so với $m^{d} \bmod n$ tự tính, rồi được xác minh bằng nửa public của khóa. Cuối cùng, chương trình chạy lại đúng chuỗi phép ghép của nhánh thường trên 20000 đầu vào, với khóa (a) và khóa (c). Script chỉ tạo `sign_msg.txt` khi file chưa có:

<details>
<summary>Code</summary>

```cpp
// The two CRT branches of rsa_ossl_mod_exp (OpenSSL 3.0.2) and the second
// sign correction of the normal branch. Three modes:
//   make            key (c): two primes from a fixed SHA-256 search, p < q,
//                   960 and 1088 bits, every CRT number computed here
//   check KEY SIG   KEY's primes, then SIG == m^d mod n with m = EM(sign_msg.txt)
//   sim KEY COUNT   the normal branch's recombination over COUNT inputs
// Build and run (crt_branch.sh traces openssl dgst -sign with gdb):
//   g++ -std=c++17 -O2 -Wall -Wextra crt_branch.cpp -o crt_branch -lcrypto && bash crt_branch.sh
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/pem.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;

static bytes read_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    return bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

static BIGNUM* get_bn(EVP_PKEY* key, const char* name) {
    BIGNUM* v = nullptr;
    EVP_PKEY_get_bn_param(key, name, &v);
    return v;
}

static EVP_PKEY* read_key(const char* path) {
    FILE* f = std::fopen(path, "r");
    EVP_PKEY* key = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    return key;
}

// Number of `bits` bits from SHA-256(label || counter), counter = 0, 1, ...
static BIGNUM* hash_bn(const std::string& label, int bits) {
    bytes out;
    for (unsigned int c = 0; (int)out.size() * 8 < bits; c++) {
        std::string in = label + "/" + std::to_string(c);
        unsigned char h[32];
        EVP_Digest(in.data(), in.size(), h, nullptr, EVP_sha256(), nullptr);
        out.insert(out.end(), h, h + 32);
    }
    BIGNUM* x = BN_bin2bn(out.data(), (int)out.size(), nullptr);
    BN_rshift(x, x, (int)out.size() * 8 - bits);
    return x;
}

// First prime >= hash_bn(label) with the top two bits and the low bit set
// and gcd(prime - 1, e) == 1
static BIGNUM* find_prime(const char* label, int bits, const BIGNUM* e, BN_CTX* ctx) {
    BIGNUM* c = hash_bn(label, bits);
    BN_set_bit(c, bits - 1);
    BN_set_bit(c, bits - 2);
    BN_set_bit(c, 0);
    BIGNUM* c1 = BN_new();
    BIGNUM* g = BN_new();
    for (;;) {
        BN_sub(c1, c, BN_value_one());
        BN_gcd(g, c1, e, ctx);
        if (BN_is_one(g) && BN_check_prime(c, ctx, nullptr) == 1)
            break;
        BN_add_word(c, 2);
    }
    BN_free(c1);
    BN_free(g);
    return c;
}

static int make_key() {
    BN_CTX* ctx = BN_CTX_new();
    BIGNUM* e = BN_new();
    BN_set_word(e, 65537);
    BIGNUM* p = find_prime("crt_branch p", 960, e, ctx);
    BIGNUM* q = find_prime("crt_branch q", 1088, e, ctx);
    BIGNUM* n = BN_new();
    BN_mul(n, p, q, ctx);

    // lambda(n) = lcm(p - 1, q - 1) = (p - 1)(q - 1) / gcd(p - 1, q - 1)
    BIGNUM* p1 = BN_dup(p);
    BIGNUM* q1 = BN_dup(q);
    BN_sub_word(p1, 1);
    BN_sub_word(q1, 1);
    BIGNUM* g = BN_new();
    BIGNUM* lambda = BN_new();
    BN_gcd(g, p1, q1, ctx);
    BN_mul(lambda, p1, q1, ctx);
    BN_div(lambda, nullptr, lambda, g, ctx);

    BIGNUM* d = BN_mod_inverse(nullptr, e, lambda, ctx);
    BIGNUM* dp = BN_new();
    BIGNUM* dq = BN_new();
    BN_mod(dp, d, p1, ctx);
    BN_mod(dq, d, q1, ctx);
    BIGNUM* qinv = BN_mod_inverse(nullptr, q, p, ctx);

    BIGNUM* gp = BN_new();
    BIGNUM* gq = BN_new();
    BN_gcd(gp, p1, e, ctx);
    BN_gcd(gq, q1, e, ctx);
    BIGNUM* ed = BN_new();
    BN_mod_mul(ed, e, d, lambda, ctx);
    std::printf("p: %d bits, q: %d bits, n: %d bits, p < q: %s\n", BN_num_bits(p),
                BN_num_bits(q), BN_num_bits(n), BN_cmp(p, q) < 0 ? "yes" : "no");
    std::printf("gcd(p - 1, e) = %s, gcd(q - 1, e) = %s, e * d mod lambda(n) = %s\n",
                BN_bn2dec(gp), BN_bn2dec(gq), BN_bn2dec(ed));
    std::printf("d: %d bits, dP: %d bits, dQ: %d bits, qInv: %d bits\n", BN_num_bits(d),
                BN_num_bits(dp), BN_num_bits(dq), BN_num_bits(qinv));

    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_N, n);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_E, e);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_D, d);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_FACTOR1, p);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_FACTOR2, q);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_EXPONENT1, dp);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_EXPONENT2, dq);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_COEFFICIENT1, qinv);
    OSSL_PARAM* params = OSSL_PARAM_BLD_to_param(bld);
    EVP_PKEY_CTX* pctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
    EVP_PKEY* key = nullptr;
    EVP_PKEY_fromdata_init(pctx);
    int ok = EVP_PKEY_fromdata(pctx, &key, EVP_PKEY_KEYPAIR, params);
    FILE* f = std::fopen("crt_branch_c.pem", "w");
    ok = ok && PEM_write_PrivateKey(f, key, nullptr, nullptr, 0, nullptr, nullptr);
    std::fclose(f);
    std::printf("crt_branch_c.pem: %s\n", ok ? "written" : "FAILED");
    return ok ? 0 : 1;
}

// EM = 00 01 ff..ff 00 || DigestInfo(SHA-256) || SHA-256(msg), k bytes
static BIGNUM* encode_em(const bytes& msg, int k) {
    const unsigned char prefix[19] = {0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60,
                                      0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02,
                                      0x01, 0x05, 0x00, 0x04, 0x20};
    bytes em(k, 0xff);
    em[0] = 0x00;
    em[1] = 0x01;
    em[k - 52] = 0x00;
    std::memcpy(&em[k - 51], prefix, sizeof(prefix));
    EVP_Digest(msg.data(), msg.size(), &em[k - 32], nullptr, EVP_sha256(), nullptr);
    return BN_bin2bn(em.data(), k, nullptr);
}

static int check_sig(const char* key_path, const char* sig_path) {
    EVP_PKEY* key = read_key(key_path);
    const char* factors[3] = {OSSL_PKEY_PARAM_RSA_FACTOR1, OSSL_PKEY_PARAM_RSA_FACTOR2,
                              OSSL_PKEY_PARAM_RSA_FACTOR3};
    std::string line;
    for (int i = 0; i < 3; i++) {
        BIGNUM* r = get_bn(key, factors[i]);
        if (r == nullptr)
            break;
        line += (i == 0 ? "" : ", ") + std::to_string(BN_num_bits(r));
        BN_free(r);
    }
    BIGNUM* n = get_bn(key, OSSL_PKEY_PARAM_RSA_N);
    BIGNUM* d = get_bn(key, OSSL_PKEY_PARAM_RSA_D);
    int k = BN_num_bytes(n);
    std::printf("primes (bits): %s\n", line.c_str());

    BN_CTX* ctx = BN_CTX_new();
    BIGNUM* m = encode_em(read_file("sign_msg.txt"), k);
    BIGNUM* s = BN_new();
    BN_mod_exp(s, m, d, n, ctx);
    bytes own(k);
    BN_bn2binpad(s, own.data(), k);
    bytes sig = read_file(sig_path);
    std::printf("m^d mod n == %s: %s\n", sig_path, own == sig ? "yes" : "no");
    return own == sig ? 0 : 1;
}

// q / p as a double, also when q / p is far above 2^53
static double ratio(const BIGNUM* q, const BIGNUM* p) {
    BIGNUM* t = BN_new();
    BN_rshift(t, q, BN_num_bits(q) - 53);
    double tq = (double)BN_get_word(t);
    BN_rshift(t, p, BN_num_bits(p) - 53);
    double tp = (double)BN_get_word(t);
    BN_free(t);
    return std::ldexp(tq / tp, BN_num_bits(q) - BN_num_bits(p));
}

// rsa_ossl.c L826-L866 on s_1 = x^dP mod p (r0) and s_2 = x^dQ mod q (m1)
static int simulate(const char* key_path, int count) {
    EVP_PKEY* key = read_key(key_path);
    BIGNUM* n = get_bn(key, OSSL_PKEY_PARAM_RSA_N);
    BIGNUM* e = get_bn(key, OSSL_PKEY_PARAM_RSA_E);
    BIGNUM* p = get_bn(key, OSSL_PKEY_PARAM_RSA_FACTOR1);
    BIGNUM* q = get_bn(key, OSSL_PKEY_PARAM_RSA_FACTOR2);
    BIGNUM* dp = get_bn(key, OSSL_PKEY_PARAM_RSA_EXPONENT1);
    BIGNUM* dq = get_bn(key, OSSL_PKEY_PARAM_RSA_EXPONENT2);
    BIGNUM* qinv = get_bn(key, OSSL_PKEY_PARAM_RSA_COEFFICIENT1);
    BN_CTX* ctx = BN_CTX_new();
    BIGNUM* x = BN_new();
    BIGNUM* r0 = BN_new();
    BIGNUM* r1 = BN_new();
    BIGNUM* m1 = BN_new();
    int first = 0;
    int second = 0;
    int right = 0;
    int right_without = 0;
    for (int i = 0; i < count; i++) {
        // s uniform in [0, n), x = s^e mod n, so x is uniform and x^d mod n = s
        BIGNUM* s = hash_bn(std::string("crt_branch sim/") + std::to_string(i),
                            BN_num_bits(n) + 64);
        BN_mod(s, s, n, ctx);
        BN_mod_exp(x, s, e, n, ctx);
        BN_mod_exp(r0, x, dp, p, ctx);
        BN_mod_exp(m1, x, dq, q, ctx);

        BN_sub(r0, r0, m1);
        if (BN_is_negative(r0)) {
            first++;
            BN_add(r0, r0, p);
        }
        BN_mul(r1, r0, qinv, ctx);
        BN_mod(r0, r1, p, ctx);

        // without the second correction
        BN_mul(r1, r0, q, ctx);
        BN_add(r1, r1, m1);
        right_without += BN_cmp(r1, s) == 0;

        if (BN_is_negative(r0)) {
            second++;
            BN_add(r0, r0, p);
        }
        BN_mul(r1, r0, q, ctx);
        BN_add(r0, r1, m1);
        right += BN_cmp(r0, s) == 0;
        BN_free(s);
    }

    // s_1 uniform in [0, p), s_2 uniform in [0, q), p < q, r = q / p:
    // P(first) = P(s_2 > s_1) = 1 - 1 / (2r)
    // P(second) = P(s_2 - s_1 > p) = (r - 1)^2 / (2r) for r <= 2, else 1 - 3 / (2r)
    double r = ratio(q, p);
    double p_first = 1 - 1 / (2 * r);
    double p_second = 0;
    if (r <= 2)
        p_second = (r - 1) * (r - 1) / (2 * r);
    else
        p_second = 1 - 3 / (2 * r);
    std::printf("%s: p %d bits, q %d bits, q / p = %.4g\n", key_path, BN_num_bits(p),
                BN_num_bits(q), r);
    std::printf("  first correction:  %5d / %d, P = %.4f, expected %.1f, sd %.1f\n", first,
                count, p_first, count * p_first, std::sqrt(count * p_first * (1 - p_first)));
    std::printf("  second correction: %5d / %d, P = %.4f, expected %.1f, sd %.1f\n", second,
                count, p_second, count * p_second, std::sqrt(count * p_second * (1 - p_second)));
    std::printf("  result == x^d mod n: %d / %d, without the second correction: %d / %d\n",
                right, count, right_without, count);
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "make") == 0)
        return make_key();
    if (argc == 4 && std::strcmp(argv[1], "check") == 0)
        return check_sig(argv[2], argv[3]);
    if (argc == 4 && std::strcmp(argv[1], "sim") == 0)
        return simulate(argv[2], std::atoi(argv[3]));
    std::fprintf(stderr, "usage: %s make | check KEY SIG | sim KEY COUNT\n", argv[0]);
    return 1;
}
```

```bash
#!/bin/bash
# Keys (a) example/private.pem, (b) a fresh three-prime key, (c) p < q with
# 960 and 1088 bits. For each key: a gdb trace of one openssl dgst -sign,
# own m^d mod n against that signature, then openssl dgst -verify. Last, the
# normal branch's recombination replayed on 20000 inputs. Run:
#   bash crt_branch.sh
set -e
if [ ! -f sign_msg.txt ]; then
    printf 'Pay 100 USD to account 12345\n' > sign_msg.txt
    echo "sign_msg.txt was missing, created"
fi
openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 \
    -pkeyopt rsa_keygen_primes:3 -out crt_branch_b.pem 2> /dev/null
./crt_branch make
openssl pkey -in crt_branch_c.pem -check -noout

# Every exponentiation (exponent 3rd argument rdx, modulus 4th argument rcx).
# With $ops = 1, also BN_sub, BN_add, BN_mul, BN_div and BN_is_negative from
# the first half-size exponentiation to the 2048-bit check after CRT.
# A BIGNUM is {d, top, dmax, neg, flags}: neg is the int at offset 16.
cat > crt_branch.gdb << 'EOF'
set breakpoint pending on
set $nbits = 0
set $armed = 0
define bits
  printf "%d bits", ((int(*)(void*))BN_num_bits)($arg0)
end
define sign
  if *(int*)($arg0 + 16)
    printf "< 0"
  else
    printf ">= 0"
  end
end
break BN_mod_exp_mont_consttime_x2
commands
  silent
  printf "x2: exponent "
  bits $rdx
  printf ", modulus "
  bits $rcx
  printf "\n"
  set $armed = $ops
  continue
end
break BN_mod_exp_mont_consttime
commands
  silent
  printf "consttime: exponent "
  bits $rdx
  printf ", modulus "
  bits $rcx
  printf "\n"
  continue
end
break BN_mod_exp_mont
commands
  silent
  set $mod_bits = ((int(*)(void*))BN_num_bits)($rcx)
  printf "mont: exponent "
  bits $rdx
  printf ", modulus %d bits\n", $mod_bits
  if $nbits == 0
    set $nbits = $mod_bits
  end
  if $mod_bits < $nbits
    set $armed = $ops
  else
    set $armed = 0
  end
  continue
end
break BN_sub if $armed
commands
  silent
  printf "  BN_sub: a "
  sign $rsi
  printf ", b "
  sign $rdx
  printf "\n"
  continue
end
break BN_add if $armed
commands
  silent
  printf "  BN_add: a "
  sign $rsi
  printf ", b "
  sign $rdx
  printf "\n"
  continue
end
break BN_mul if $armed
commands
  silent
  printf "  BN_mul: a "
  sign $rsi
  printf ", b "
  sign $rdx
  printf "\n"
  continue
end
break BN_div if $armed
commands
  silent
  printf "  BN_div: num "
  sign $rdx
  printf ", divisor "
  bits $rcx
  printf "\n"
  continue
end
break BN_is_negative if $armed
commands
  silent
  printf "  BN_is_negative: %d\n", *(int*)($rdi + 16) != 0
  continue
end
EOF

# trace KEY SIG OPS: sign sign_msg.txt with KEY into SIG under gdb
trace() {
    gdb -q -batch -ex "set \$ops = $3" -x crt_branch.gdb -ex run \
        --args openssl dgst -sha256 -sign "$1" -out "$2" sign_msg.txt 2>&1 |
        grep -E '^(x2|consttime|mont|  BN_[a-z_]+): '
}

for key in a b c; do
    pem=crt_branch_$key.pem
    ops=0
    if [ $key = a ]; then
        pem=example/private.pem
        ops=1
    fi
    if [ $key = c ]; then
        ops=1
    fi
    echo "== ($key) $pem"
    trace $pem crt_branch_$key.bin $ops
    ./crt_branch check $pem crt_branch_$key.bin
    openssl pkey -in $pem -pubout -out crt_branch_${key}_pub.pem
    openssl dgst -sha256 -verify crt_branch_${key}_pub.pem -signature crt_branch_$key.bin sign_msg.txt
done

echo "== normal branch replayed"
./crt_branch sim example/private.pem 20000
./crt_branch sim crt_branch_c.pem 20000
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra crt_branch.cpp -o crt_branch -lcrypto && bash crt_branch.sh
# -> p: 960 bits, q: 1088 bits, n: 2048 bits, p < q: yes
# -> gcd(p - 1, e) = 1, gcd(q - 1, e) = 1, e * d mod lambda(n) = 1
# -> d: 2046 bits, dP: 958 bits, dQ: 1088 bits, qInv: 958 bits
# -> crt_branch_c.pem: written
# -> Key is valid
# -> == (a) example/private.pem
# -> mont: exponent 17 bits, modulus 2048 bits
# -> consttime: exponent 17 bits, modulus 2048 bits
# -> x2: exponent 1022 bits, modulus 1024 bits
# -> consttime: exponent 1022 bits, modulus 1024 bits
# -> consttime: exponent 1022 bits, modulus 1024 bits
# -> mont: exponent 17 bits, modulus 2048 bits
# -> primes (bits): 1024, 1024
# -> m^d mod n == crt_branch_a.bin: yes
# -> Verified OK
# -> == (b) crt_branch_b.pem
# -> mont: exponent 17 bits, modulus 2048 bits
# -> consttime: exponent 17 bits, modulus 2048 bits
# -> mont: exponent 681 bits, modulus 683 bits
# -> consttime: exponent 681 bits, modulus 683 bits
# -> mont: exponent 683 bits, modulus 683 bits
# -> consttime: exponent 683 bits, modulus 683 bits
# -> mont: exponent 682 bits, modulus 682 bits
# -> consttime: exponent 682 bits, modulus 682 bits
# -> mont: exponent 17 bits, modulus 2048 bits
# -> primes (bits): 683, 683, 682
# -> m^d mod n == crt_branch_b.bin: yes
# -> Verified OK
# -> == (c) crt_branch_c.pem
# -> mont: exponent 17 bits, modulus 2048 bits
# -> consttime: exponent 17 bits, modulus 2048 bits
# -> mont: exponent 1088 bits, modulus 1088 bits
# -> consttime: exponent 1088 bits, modulus 1088 bits
# ->   BN_div: num >= 0, divisor 960 bits
# -> mont: exponent 958 bits, modulus 960 bits
# -> consttime: exponent 958 bits, modulus 960 bits
# ->   BN_sub: a >= 0, b >= 0
# ->   BN_is_negative: 1
# ->   BN_add: a < 0, b >= 0
# ->   BN_mul: a < 0, b >= 0
# ->   BN_div: num < 0, divisor 960 bits
# ->   BN_is_negative: 1
# ->   BN_add: a < 0, b >= 0
# ->   BN_mul: a >= 0, b >= 0
# ->   BN_add: a >= 0, b >= 0
# -> mont: exponent 17 bits, modulus 2048 bits
# -> primes (bits): 960, 1088
# -> m^d mod n == crt_branch_c.bin: yes
# -> Verified OK
# -> == normal branch replayed
# -> example/private.pem: p 1024 bits, q 1024 bits, q / p = 1.235
# ->   first correction:  11922 / 20000, P = 0.5952, expected 11903.3, sd 69.4
# ->   second correction:   469 / 20000, P = 0.0224, expected 447.4, sd 20.9
# ->   result == x^d mod n: 20000 / 20000, without the second correction: 19531 / 20000
# -> crt_branch_c.pem: p 960 bits, q 1088 bits, q / p = 2.688e+38
# ->   first correction:  20000 / 20000, P = 1.0000, expected 20000.0, sd 0.0
# ->   second correction: 20000 / 20000, P = 1.0000, expected 20000.0, sd 0.0
# ->   result == x^d mod n: 20000 / 20000, without the second correction: 0 / 20000
```

</details>

Khóa (c):

- `p: 960 bits, q: 1088 bits, n: 2048 bits, p < q: yes`: chương trình bật hai bit cao nhất của mỗi số nguyên tố, nên $pq \ge 2.25 \cdot 2^{2046}$ và $n$ có đủ 2048 bit. Hai giá trị $\gcd$ bằng 1 để $e$ có nghịch đảo, và `e * d mod lambda(n) = 1` xác nhận $d$.
- `dP: 958 bits, dQ: 1088 bits, qInv: 958 bits`: $d_P < p - 1$, $d_Q < q - 1$ và $q_{Inv} < p$. Ở khóa này $d_Q$ tình cờ dài đủ 1088 bit.
- `crt_branch_c.pem: written` và `Key is valid`: `EVP_PKEY_fromdata` nhận khóa, và `openssl pkey -check` không đòi $p$, $q$ dài bằng nhau.

Ba vết gdb:

- Ở cả ba khóa, cặp `mont` rồi `consttime` đầu tiên với số mũ 17 bit là phép dựng blinding $A = r^{e} \bmod n$. Dòng `mont` 17 bit cuối là phép kiểm $s^{e} \bmod n$ sau CRT ([rsa_ossl.c L913-L917](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L913-L917)), như ở mục 5.4.
- Khóa (a) có `x2` rồi hai `consttime`: nhánh smooth, vì cả ba điều kiện ở [rsa_ossl.c L670-L674](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L670-L674) đều đúng. Không có dòng `BN_` nào giữa `x2` và dòng `mont` cuối. Bước ghép của nhánh smooth chỉ dùng các hàm nội bộ `bn_*_fixed_top` ([rsa_ossl.c L707-L722](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L707-L722)), nên không có bước sửa dấu riêng.
- Khóa (b) có thừa số thứ ba, nên nhánh smooth bị loại ([rsa_ossl.c L672](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L672)). Ba cặp `mont` rồi `consttime`, với modulus 683, 683 và 682 bit, là phép mũ theo $q$, theo $p$, rồi theo $r_3$ ([L749-L750](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L749-L750), [L775-L776](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L775-L776), [L814](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L814)). Nhánh thường gọi `rsa->meth->bn_mod_exp`, tức `BN_mod_exp_mont` ([L40](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L40)). Số mũ mang cờ `BN_FLG_CONSTTIME` ([L746](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L746)), nên hàm chuyển ngay sang `BN_mod_exp_mont_consttime` ([bn_exp.c L305-L309](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L305-L309)). Khóa (b) sinh mới mỗi lần chạy, nên số bit của số mũ đổi, còn modulus luôn là 683, 683 và 682 bit.
- Khóa (c) đi nhánh thường vì $p$ và $q$ lệch độ dài ([L674](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L674)). Cặp 1088 bit là $s_2 = m^{d_Q} \bmod q$, cặp 958 và 960 bit là $s_1 = m^{d_P} \bmod p$. `BN_div` giữa hai cặp lấy đầu vào modulo $p$ ([L760](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L760)), vì `BN_mod` là macro gọi `BN_div`.
- Các dòng `BN_` tiếp theo là bước ghép ở [L826-L865](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L826-L865). Mỗi toán hạng được in dấu, đọc từ trường `neg` của `BIGNUM`. `BN_sub` tính $s_1 - s_2$. `BN_is_negative: 1` và `BN_add: a < 0` đầu tiên là bước sửa thứ nhất.
- `BN_mul: a < 0`: cộng một lần $p$ chưa đủ, vì $s_2 - s_1 > p$. Tích với $q_{Inv}$ được lấy modulo $p$ bằng `BN_div` ([L836-L845](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L836-L845)). Số dư của `BN_div` mang dấu của số bị chia ([bn_div.c L201-L207](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_div.c#L201-L207)), nên vẫn âm.
- `BN_is_negative: 1` và `BN_add: a < 0` lần thứ hai là bước sửa thứ hai, ngay sau comment ([L860-L861](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L860-L861)). Sau bước này `r0` là $h$, nằm trong $[0, p)$. Hai dòng cuối tính $q \cdot h$ rồi $s = s_2 + q \cdot h$ ([L863-L865](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L863-L865)).
- Sau dòng `mont` cuối của khóa (c) không có phép tính lại bằng $d$, nên kết quả CRT đã đúng. Đầu vào của CRT là $m \cdot r^{e} \bmod n$ với $r$ ngẫu nhiên, nhưng với khóa này hai bước sửa gần như luôn chạy, nên vết gdb giống nhau qua các lần ký.
- `m^d mod n == ...: yes` và `Verified OK` ở cả ba khóa: chữ ký của OpenSSL trùng $m^{d} \bmod n$ tính bằng $d$ đầy đủ, với $m$ là khối $EM$ của mục 5.1. Chữ ký cũng qua phép xác minh bằng nửa public của khóa.

Phần chạy lại nhánh thường (`normal branch replayed`):

- Mỗi lượt chọn trước $s$ trong $[0, n)$, đặt $x = s^{e} \bmod n$, rồi tính $s_1 = x^{d_P} \bmod p$ và $s_2 = x^{d_Q} \bmod q$ bằng phép mũ thật. Sau đó chương trình chạy đúng chuỗi lệnh ở [L826-L866](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L826-L866). Đầu vào đã blinding của OpenSSL là số dư ngẫu nhiên đều modulo $n$, nên $s_1$ đều trên $[0, p)$ và $s_2$ đều trên $[0, q)$, cùng phân phối với các lượt này.
- Bước sửa thứ nhất chạy khi $s_1 < s_2$, với xác suất khoảng $1 - p/(2q)$. Bước sửa thứ hai chạy khi $s_2 - s_1 > p$. Với $q/p \le 2$, xác suất của nó là khoảng $(q - p)^{2}/(2pq)$. Với $q/p > 2$, nó là khoảng $1 - 3p/(2q)$. Khi $p > q$, hiệu $s_2 - s_1$ luôn nhỏ hơn $p$, nên bước sửa thứ hai không bao giờ chạy.
- Khóa mẫu có $q/p = 1.235$, nên `P = 0.5952` và `P = 0.0224`. Số đếm `11922` và `469` cách kỳ vọng chưa tới hai lần độ lệch chuẩn `sd`, tức $\sqrt{N P (1 - P)}$ với $N = 20000$.
- `result == x^d mod n: 20000 / 20000`: chuỗi lệnh có đủ hai bước sửa luôn ra đúng $x^{d} \bmod n$. Bỏ bước sửa thứ hai thì sai đúng 469 lượt, bằng số lần nó chạy (`19531 / 20000`).
- Khóa (c) có $q/p$ cỡ $2.7 \cdot 10^{38}$, nên cả hai bước sửa chạy ở mọi lượt. Bỏ bước sửa thứ hai thì không lượt nào đúng (`0 / 20000`).

> Nhánh smooth chỉ chạy khi khóa có hai thừa số dài bằng nhau. Khóa ba thừa số và khóa có $p$, $q$ lệch độ dài đi nhánh thường, mỗi thừa số một phép mũ. Comment gọi trường hợp cần bước sửa thứ hai là hiếm, nhưng với khóa (c) nó xảy ra ở mọi chữ ký. Bỏ bước đó thì mọi chữ ký của khóa (c) đều sai.

### 5.3. Tấn công gây lỗi

Tấn công gây lỗi (fault attack) khai thác một phép tính sai, do lỗi phần cứng, sụt áp hay bug. Giả sử nửa modulo $p$ bị tính sai còn nửa modulo $q$ đúng, và chữ ký sai $s'$ được trả ra mà không kiểm. Khi đó $s' \equiv s \pmod{q}$ nhưng $s' \bmod p \ne s \bmod p$. Có hai cách tìm $q$:

$$
\gcd(s - s',\; n) = q
\qquad\qquad
\gcd({s'}^{e} - m,\; n) = q
$$

Cách bên trái của Boneh, DeMillo và Lipton (1997) cần cả chữ ký đúng lẫn chữ ký sai của cùng thông điệp. Cách bên phải do Lenstra nêu trong một bản memo ngày 28/9/1996, tham khảo [15] của bản tạp chí của bài báo. Nó chỉ cần một chữ ký sai và thông điệp. ${s'}^{e} \equiv m$ modulo $q$ nhưng không modulo $p$, nên $\gcd$ chỉ giữ lại $q$. PKCS#1 v1.5 không có phần ngẫu nhiên, nên ai biết thông điệp cũng dựng lại được $m = EM$ (mục 6.3).

Chương trình dưới đây ký như mục 5.1, nhưng lật bit 100 của $s_1$ trước bước ghép, còn $s_2$ giữ nguyên. Sau đó nó tính cả hai $\gcd$, kiểm $\gcd$ có phải số nguyên tố, và so với $p$, $q$ của khóa. Script đi kèm xác minh chữ ký sai bằng `openssl dgst -verify`:

<details>
<summary>Code</summary>

```cpp
// Fault attack on RSA-CRT without a final check: flip one bit of s_1 before
// recombination, then factor n from the faulty signature s' alone (Lenstra,
// gcd(s'^e - m, n)) and from the pair s, s' (Boneh-DeMillo-Lipton, gcd(s - s', n)).
// Build and run (fault_crt.sh verifies s' with openssl dgst):
//   g++ -std=c++17 -O2 -Wall -Wextra fault_crt.cpp -o fault_crt -lcrypto && bash fault_crt.sh
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

using bytes = std::vector<unsigned char>;

static BIGNUM* get_bn(EVP_PKEY* key, const char* name) {
    BIGNUM* v = nullptr;
    EVP_PKEY_get_bn_param(key, name, &v);
    return v;
}

// EM = 00 01 ff..ff 00 || DigestInfo(SHA-256) || SHA-256(msg), k bytes
static BIGNUM* encode_em(const bytes& msg, int k) {
    const unsigned char prefix[19] = {0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60,
                                      0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02,
                                      0x01, 0x05, 0x00, 0x04, 0x20};
    bytes em(k, 0xff);
    em[0] = 0x00;
    em[1] = 0x01;
    em[k - 52] = 0x00;
    std::copy(prefix, prefix + 19, em.begin() + (k - 51));
    unsigned int h_len = 0;
    EVP_Digest(msg.data(), msg.size(), em.data() + (k - 32), &h_len, EVP_sha256(), nullptr);
    return BN_bin2bn(em.data(), k, nullptr);
}

// RSASP1 step 2.b: s = s_2 + q * ((s_1 - s_2) * qInv mod p)
static BIGNUM* recombine(const BIGNUM* s1, const BIGNUM* s2, const BIGNUM* p, const BIGNUM* q,
                         const BIGNUM* qinv, BN_CTX* ctx) {
    BIGNUM* h = BN_new();
    BIGNUM* s = BN_new();
    BN_mod_sub(h, s1, s2, p, ctx);
    BN_mod_mul(h, h, qinv, p, ctx);
    BN_mul(s, q, h, ctx);
    BN_add(s, s, s2);
    BN_free(h);
    return s;
}

static const char* which(const BIGNUM* g, const BIGNUM* p, const BIGNUM* q) {
    if (BN_cmp(g, p) == 0)
        return "p";
    if (BN_cmp(g, q) == 0)
        return "q";
    if (BN_is_one(g))
        return "1";
    return "other";
}

int main() {
    FILE* f = std::fopen("example/private.pem", "r");
    EVP_PKEY* key = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    BIGNUM* n = get_bn(key, OSSL_PKEY_PARAM_RSA_N);
    BIGNUM* e = get_bn(key, OSSL_PKEY_PARAM_RSA_E);
    BIGNUM* p = get_bn(key, OSSL_PKEY_PARAM_RSA_FACTOR1);
    BIGNUM* q = get_bn(key, OSSL_PKEY_PARAM_RSA_FACTOR2);
    BIGNUM* dp = get_bn(key, OSSL_PKEY_PARAM_RSA_EXPONENT1);
    BIGNUM* dq = get_bn(key, OSSL_PKEY_PARAM_RSA_EXPONENT2);
    BIGNUM* qinv = get_bn(key, OSSL_PKEY_PARAM_RSA_COEFFICIENT1);
    int k = BN_num_bytes(n);
    BN_CTX* ctx = BN_CTX_new();

    std::ifstream in("sign_msg.txt", std::ios::binary);
    bytes msg((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    BIGNUM* m = encode_em(msg, k);

    BIGNUM* s1 = BN_new();
    BIGNUM* s2 = BN_new();
    BN_mod_exp(s1, m, dp, p, ctx);
    BN_mod_exp(s2, m, dq, q, ctx);
    BIGNUM* s = recombine(s1, s2, p, q, qinv, ctx);

    // the fault: bit 100 of s_1 flips; s_2 is untouched
    BIGNUM* s1_bad = BN_dup(s1);
    if (BN_is_bit_set(s1_bad, 100))
        BN_clear_bit(s1_bad, 100);
    else
        BN_set_bit(s1_bad, 100);
    BIGNUM* s_bad = recombine(s1_bad, s2, p, q, qinv, ctx);

    BIGNUM* a = BN_new();
    BIGNUM* b = BN_new();
    BN_mod(a, s_bad, p, ctx);
    BN_mod(b, s, p, ctx);
    std::printf("s' mod p == s mod p: %s\n", BN_cmp(a, b) == 0 ? "yes" : "no");
    BN_mod(a, s_bad, q, ctx);
    BN_mod(b, s, q, ctx);
    std::printf("s' mod q == s mod q: %s\n", BN_cmp(a, b) == 0 ? "yes" : "no");

    // verification of s': s'^e mod n against m
    BIGNUM* v = BN_new();
    BN_mod_exp(v, s_bad, e, n, ctx);
    std::printf("s'^e mod n == m: %s\n", BN_cmp(v, m) == 0 ? "yes" : "no");

    // Lenstra: g = gcd((s'^e - m) mod n, n), needs only s', m and (n, e)
    BIGNUM* g = BN_new();
    BN_mod_sub(a, v, m, n, ctx);
    BN_gcd(g, a, n, ctx);
    BIGNUM* other = BN_new();
    BN_div(other, b, n, g, ctx);
    std::printf("gcd(s'^e - m, n): %d bits, prime: %s, equals %s\n", BN_num_bits(g),
                BN_check_prime(g, ctx, nullptr) == 1 ? "yes" : "no", which(g, p, q));
    std::printf("n / gcd: %d bits, remainder 0: %s, equals %s\n", BN_num_bits(other),
                BN_is_zero(b) ? "yes" : "no", which(other, p, q));

    // Boneh-DeMillo-Lipton: g = gcd(s - s', n), needs s and s'
    BN_sub(a, s, s_bad);
    BN_set_negative(a, 0);
    BN_gcd(g, a, n, ctx);
    std::printf("gcd(s - s', n): %d bits, equals %s\n", BN_num_bits(g), which(g, p, q));

    bytes sig(k);
    BN_bn2binpad(s_bad, sig.data(), k);
    std::ofstream("fault_crt.bin", std::ios::binary).write((const char*)sig.data(), k);
    return 0;
}
```

```bash
#!/bin/bash
# Faulty signature s' of sign_msg.txt (from sign_own.sh), then openssl verify.
./fault_crt
openssl dgst -sha256 -verify example/public.pem -signature fault_crt.bin sign_msg.txt
echo "exit status $?"
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra fault_crt.cpp -o fault_crt -lcrypto && bash fault_crt.sh
# -> s' mod p == s mod p: no
# -> s' mod q == s mod q: yes
# -> s'^e mod n == m: no
# -> gcd(s'^e - m, n): 1024 bits, prime: yes, equals q
# -> n / gcd: 1024 bits, remainder 0: yes, equals p
# -> gcd(s - s', n): 1024 bits, equals q
# -> 40B7EBF6EA7C0000:error:0200008A:rsa routines:RSA_padding_check_PKCS1_type_1:invalid padding:../crypto/rsa/rsa_pk1.c:79:
# -> 40B7EBF6EA7C0000:error:02000072:rsa routines:rsa_ossl_public_decrypt:padding check failed:../crypto/rsa/rsa_ossl.c:697:
# -> 40B7EBF6EA7C0000:error:1C880004:Provider routines:rsa_verify:RSA lib:../providers/implementations/signature/rsa_sig.c:774:
# -> Verification failure
# -> exit status 1
```

</details>

- `s' mod p == s mod p: no` và `s' mod q == s mod q: yes`: bước ghép cho $s' \equiv s_1' \pmod{p}$ và $s' \equiv s_2 \pmod{q}$. Chỉ nửa modulo $p$ hỏng, nên $s'$ đúng modulo $q$ và sai modulo $p$.
- `s'^e mod n == m: no`: chữ ký sai không qua phép xác minh.
- `gcd(s'^e - m, n): 1024 bits, prime: yes, equals q`: $q$ chia hết ${s'}^{e} - m$. Modulo $p$ thì ${s'}^{e} \bmod p \ne m \bmod p$, vì phép nâng lũy thừa $e$ là song ánh modulo $p$ khi $\gcd(e, p - 1) = 1$. Vậy $\gcd$ đúng bằng $q$. Kẻ tấn công chỉ cần $s'$, thông điệp và public key.
- `n / gcd: 1024 bits, remainder 0: yes, equals p`: chia $n$ cho thừa số vừa tìm được ra thừa số kia. Có $p$ và $q$ thì tính lại được cả khóa (mục 7).
- `gcd(s - s', n): 1024 bits, equals q`: dạng của Boneh, DeMillo và Lipton cho cùng kết quả.
- Ba dòng lỗi của OpenSSL rồi `Verification failure`: ${s'}^{e} \bmod n$ là một số trông như ngẫu nhiên, không bắt đầu bằng `00 01 ff`. Dòng `rsa_pk1.c:79` ứng với dòng 75 ở tag ([rsa_pk1.c L75](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pk1.c#L75)), `rsa_ossl.c:697` ứng với dòng 599 ([rsa_ossl.c L599](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L599)), và `rsa_sig.c:774` ứng với dòng 775 ([rsa_sig.c L775](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/signature/rsa_sig.c#L775)). Ý nghĩa của từng thông báo nằm ở [public-key.md](../public-key/public-key.md) mục 10.4.

> Một chữ ký sai của một thông điệp đã biết là đủ để phân tích $n$. Bản cài CRT nào cũng phải kiểm kết quả trước khi trả chữ ký ra ngoài.

### 5.4. Phép kiểm sau CRT

OpenSSL kiểm mọi kết quả của CRT trước khi trả ra ([rsa_ossl.c L913-L962](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L913-L962)). Nó tính $s^{e} \bmod n$, với $s$ là kết quả CRT, rồi so với số $m$ đưa vào phép mũ. Khi bật blinding, $m$ ở đây là số đã nhân với $r^{e}$ (mục 8.2). Khớp thì trả $s$. Lệch thì nó bỏ kết quả CRT, tính lại $m^{d} \bmod n$ bằng $d$, không qua CRT, và trả kết quả đó. Phép kiểm chỉ chạy khi khóa có $e$ (`if (rsa->e && rsa->n)`), và không báo lỗi nào ra ngoài.

Hệ quả là $d$ và năm số CRT đóng hai vai khác nhau. Khi CRT đúng, $d$ không bao giờ được dùng. Khi CRT sai, $d$ là đường lui. Lab dưới đây dựng bốn bản sao của khóa mẫu, mỗi bản cộng 2 vào một hay hai số: (i) $d_P$, (ii) $d$, (iii) cả $d_P$ lẫn $d$, (iv) $q_{Inv}$. Các số khác giữ nguyên. Khóa được dựng bằng `OSSL_PARAM_BLD` và `EVP_PKEY_fromdata`, rồi ghi ra file bằng `PEM_write_PrivateKey`. Với mỗi khóa, script chạy `openssl pkey -check`, ký `sign_msg.txt` bằng `openssl dgst -sign`, so với chữ ký của khóa đúng, xác minh bằng `example/public.pem`, rồi chạy phép thử $\gcd$ của mục 5.3. Trường hợp (iii) được ký hai lần. Theo source, kết quả dự kiến như sau:

<div align="center">

| Trường hợp | Kết quả CRT | Phép kiểm bằng $e$ | Chữ ký trả ra | $\gcd({s}^{e} - m, n)$ |
|:---|:---|:---|:---|:---|
| (i) $d_P + 2$ | sai modulo $p$, đúng modulo $q$ | trượt | tính lại bằng $d$ đúng: chữ ký đúng | $n$, vì ${s}^{e} - m = 0$ |
| (ii) $d + 2$ | đúng, vì $d$ không được dùng | qua | chữ ký đúng | $n$ |
| (iii) $d_P + 2$ và $d + 2$ | sai modulo $p$ | trượt | tính lại bằng $d$ sai: chữ ký sai modulo cả $p$ lẫn $q$ | 1 |
| (iv) $q_{Inv} + 2$ | $h$ sai, nên sai modulo $p$ | trượt | tính lại bằng $d$ đúng: chữ ký đúng | $n$ |

</div>

<details>
<summary>Code</summary>

```cpp
// Corrupted copies of example/private.pem, and the gcd test on a signature.
//   ./fault_key make      writes fault_key_{dp,d,both,qinv}.pem: dP + 2, d + 2,
//                         both, qInv + 2; every other number is unchanged
//   ./fault_key gcd SIG   verifies SIG over sign_msg.txt with (n, e) and prints
//                         gcd((s^e - m) mod n, n) as 1, p, q or n
// Build and run (fault_key.sh signs with each key through openssl dgst):
//   g++ -std=c++17 -O2 -Wall -Wextra fault_key.cpp -o fault_key -lcrypto && bash fault_key.sh
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/pem.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;

static const char* names[8] = {
    OSSL_PKEY_PARAM_RSA_N,         OSSL_PKEY_PARAM_RSA_E,         OSSL_PKEY_PARAM_RSA_D,
    OSSL_PKEY_PARAM_RSA_FACTOR1,   OSSL_PKEY_PARAM_RSA_FACTOR2,   OSSL_PKEY_PARAM_RSA_EXPONENT1,
    OSSL_PKEY_PARAM_RSA_EXPONENT2, OSSL_PKEY_PARAM_RSA_COEFFICIENT1};
enum { f_n, f_e, f_d, f_p, f_q, f_dp, f_dq, f_qinv };

static bytes read_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    return bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

static void load(BIGNUM* v[8]) {
    FILE* f = std::fopen("example/private.pem", "r");
    EVP_PKEY* key = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    for (int i = 0; i < 8; i++) {
        v[i] = nullptr;
        EVP_PKEY_get_bn_param(key, names[i], &v[i]);
    }
    EVP_PKEY_free(key);
}

// Writes a PKCS#8 PEM key whose numbers are v[], with 2 added to v[a] and v[b]
static void write_key(BIGNUM* v[8], int a, int b, const char* path) {
    BIGNUM* w[8];
    for (int i = 0; i < 8; i++) {
        w[i] = BN_dup(v[i]);
        if (i == a || i == b)
            BN_add_word(w[i], 2);
    }
    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    for (int i = 0; i < 8; i++)
        OSSL_PARAM_BLD_push_BN(bld, names[i], w[i]);
    OSSL_PARAM* params = OSSL_PARAM_BLD_to_param(bld);
    EVP_PKEY_CTX* pctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
    EVP_PKEY* key = nullptr;
    EVP_PKEY_fromdata_init(pctx);
    int ok = EVP_PKEY_fromdata(pctx, &key, EVP_PKEY_KEYPAIR, params);
    FILE* f = std::fopen(path, "w");
    ok = ok && PEM_write_PrivateKey(f, key, nullptr, nullptr, 0, nullptr, nullptr);
    std::fclose(f);
    std::printf("%s: %s\n", path, ok ? "written" : "FAILED");
    EVP_PKEY_free(key);
    EVP_PKEY_CTX_free(pctx);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(bld);
    for (int i = 0; i < 8; i++)
        BN_free(w[i]);
}

static BIGNUM* encode_em(const bytes& msg, int k) {
    const unsigned char prefix[19] = {0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60,
                                      0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02,
                                      0x01, 0x05, 0x00, 0x04, 0x20};
    bytes em(k, 0xff);
    em[0] = 0x00;
    em[1] = 0x01;
    em[k - 52] = 0x00;
    std::copy(prefix, prefix + 19, em.begin() + (k - 51));
    unsigned int h_len = 0;
    EVP_Digest(msg.data(), msg.size(), em.data() + (k - 32), &h_len, EVP_sha256(), nullptr);
    return BN_bin2bn(em.data(), k, nullptr);
}

static void gcd_test(BIGNUM* v[8], const char* sig_path) {
    BN_CTX* ctx = BN_CTX_new();
    int k = BN_num_bytes(v[f_n]);
    BIGNUM* m = encode_em(read_file("sign_msg.txt"), k);
    bytes sig = read_file(sig_path);
    BIGNUM* s = BN_bin2bn(sig.data(), (int)sig.size(), nullptr);
    BIGNUM* t = BN_new();
    BIGNUM* g = BN_new();
    BN_mod_exp(t, s, v[f_e], v[f_n], ctx);
    bool valid = BN_cmp(t, m) == 0;
    BN_mod_sub(t, t, m, v[f_n], ctx);
    BN_gcd(g, t, v[f_n], ctx);
    std::string label = "other";
    if (BN_is_one(g))
        label = "1";
    else if (BN_cmp(g, v[f_p]) == 0)
        label = "p";
    else if (BN_cmp(g, v[f_q]) == 0)
        label = "q";
    else if (BN_cmp(g, v[f_n]) == 0)
        label = "n";
    std::printf("s^e == m: %s, gcd(s^e - m, n) = %s\n", valid ? "yes" : "no", label.c_str());
    BN_CTX_free(ctx);
}

int main(int argc, char** argv) {
    BIGNUM* v[8];
    load(v);
    if (argc == 2 && std::strcmp(argv[1], "make") == 0) {
        write_key(v, f_dp, f_dp, "fault_key_dp.pem");
        write_key(v, f_d, f_d, "fault_key_d.pem");
        write_key(v, f_dp, f_d, "fault_key_both.pem");
        write_key(v, f_qinv, f_qinv, "fault_key_qinv.pem");
        return 0;
    }
    if (argc == 3 && std::strcmp(argv[1], "gcd") == 0) {
        gcd_test(v, argv[2]);
        return 0;
    }
    std::fprintf(stderr, "usage: %s make | gcd SIG\n", argv[0]);
    return 1;
}
```

```bash
#!/bin/bash
# Check each corrupted key with openssl pkey -check, then sign sign_msg.txt with
# it, compare with the correct signature, verify with example/public.pem and run
# the gcd test.
set -e
./fault_key make
for c in dp d both qinv; do
    openssl pkey -in fault_key_$c.pem -noout -check 2>&1 |
        awk -F: -v c=$c '/:error:/ { print c ": pkey -check: " $6 " (" $7 ":" $8 ")" }'
done
openssl dgst -sha256 -sign example/private.pem -out fault_good.bin sign_msg.txt
for c in dp d both qinv; do
    openssl dgst -sha256 -sign fault_key_$c.pem -out fault_$c.bin sign_msg.txt
    same=no
    if cmp -s fault_$c.bin fault_good.bin; then same=yes; fi
    verify=$(openssl dgst -sha256 -verify example/public.pem -signature fault_$c.bin \
        sign_msg.txt 2>/dev/null || true)
    echo "$c: same bytes as correct key: $same, openssl verify: $verify"
    echo "$c: $(./fault_key gcd fault_$c.bin)"
done
openssl dgst -sha256 -sign fault_key_both.pem -out fault_both2.bin sign_msg.txt
same=no
if cmp -s fault_both.bin fault_both2.bin; then same=yes; fi
echo "both, second run: same bytes as first run: $same, $(./fault_key gcd fault_both2.bin)"
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra fault_key.cpp -o fault_key -lcrypto && bash fault_key.sh
# -> fault_key_dp.pem: written
# -> fault_key_d.pem: written
# -> fault_key_both.pem: written
# -> fault_key_qinv.pem: written
# -> dp: pkey -check: dmp1 not congruent to d (../crypto/rsa/rsa_chk.c:168)
# -> d: pkey -check: d e not congruent to 1 (../crypto/rsa/rsa_chk.c:153)
# -> d: pkey -check: dmp1 not congruent to d (../crypto/rsa/rsa_chk.c:168)
# -> d: pkey -check: dmq1 not congruent to d (../crypto/rsa/rsa_chk.c:182)
# -> both: pkey -check: d e not congruent to 1 (../crypto/rsa/rsa_chk.c:153)
# -> both: pkey -check: dmq1 not congruent to d (../crypto/rsa/rsa_chk.c:182)
# -> qinv: pkey -check: iqmp not inverse of q (../crypto/rsa/rsa_chk.c:192)
# -> dp: same bytes as correct key: yes, openssl verify: Verified OK
# -> dp: s^e == m: yes, gcd(s^e - m, n) = n
# -> d: same bytes as correct key: yes, openssl verify: Verified OK
# -> d: s^e == m: yes, gcd(s^e - m, n) = n
# -> both: same bytes as correct key: no, openssl verify: Verification failure
# -> both: s^e == m: no, gcd(s^e - m, n) = 1
# -> qinv: same bytes as correct key: yes, openssl verify: Verified OK
# -> qinv: s^e == m: yes, gcd(s^e - m, n) = n
# -> both, second run: same bytes as first run: no, s^e == m: no, gcd(s^e - m, n) = 1
```

</details>

- Bốn dòng `written`: `EVP_PKEY_fromdata` nhận cả bốn bộ số không khớp nhau, và `PEM_write_PrivateKey` ghi chúng ra file. Không bước nào kiểm sự nhất quán lúc nạp khóa.
- Các dòng `pkey -check`: phép kiểm nhất quán có sẵn trong OpenSSL, nhưng chỉ chạy khi được gọi (mục 10). `openssl dgst -sign` không gọi nó. Trường hợp (ii) chỉ đổi $d$, nên $d \bmod (p - 1)$ và $d \bmod (q - 1)$ không còn khớp $d_P$, $d_Q$: ba lý do. Trường hợp (iii) cộng 2 vào cả $d$ lẫn $d_P$, nên $d_P \equiv d \pmod{p - 1}$ vẫn đúng: chỉ còn hai lý do.
- (i) `same bytes as correct key: yes` và `Verified OK`, đúng như dự kiến. Kết quả CRT sai modulo $p$ như ở mục 5.3, phép kiểm bằng $e$ bắt được, và phép tính lại bằng $d$ đúng cho chữ ký đúng. Dòng $\gcd$ in `n` vì ${s}^{e} - m = 0$, mà $\gcd(0, n) = n$. Không thừa số nào bị lộ.
- (ii) chữ ký giống hệt và hợp lệ: khóa có đủ năm số CRT nên OpenSSL đi đường CRT, phép kiểm qua, và $d$ sai không bao giờ được đọc.
- (iii) `same bytes: no`, `Verification failure`, $\gcd = 1$: CRT trượt phép kiểm, phép tính lại dùng $d$ sai. Kết quả sai modulo cả hai thừa số, nên phép thử $\gcd$ không tìm được gì. Dòng `second run` cho thấy chữ ký sai đổi sau mỗi lần ký. Phép tính lại chạy trên đầu vào đã blinding $m \cdot r^{e}$, rồi kết quả được nhân với $r^{-1}$ (mục 8.2). Với $d' = d + 2$, kết quả là $(m r^{e})^{d'} r^{-1} \equiv m^{d + 2} r^{2e} \pmod{n}$, vẫn còn chứa $r$ ngẫu nhiên. Phép biến đổi này suy từ source, còn số đo là hai lần ký cho hai kết quả khác nhau.
- (iv) chữ ký giống hệt và hợp lệ: $q_{Inv}$ sai làm $h$ sai, nên kết quả CRT đúng modulo $q$ và sai modulo $p$. Phép kiểm bắt được và phép tính lại sửa nó, như trường hợp (i).

Phép tính lại không miễn phí. Script dưới đây dùng gdb in mọi lời gọi tới ba hàm mũ được export: `BN_mod_exp_mont_consttime_x2`, `BN_mod_exp_mont_consttime` và `BN_mod_exp_mont`. Các lời gọi in theo đúng thứ tự, kèm số bit của số mũ (tham số thứ ba, `rdx`) và của modulus (tham số thứ tư, `rcx`). libcrypto không có debug symbol, nên `BN_num_bits` được gọi qua một phép ép kiểu. Script chạy `openssl dgst -sign` hai lần, với khóa đúng và với khóa (i):

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Every modular exponentiation in one openssl dgst -sign run, in call order,
# with the bit lengths of the exponent (3rd argument, rdx) and of the modulus
# (4th argument, rcx). Runs with the correct key and with fault_key_dp.pem
# (dP + 2) from fault_key.sh. Run:
#   bash fault_gdb.sh
trace() {
    local fmt='"%s: exponent %d bits, modulus %d bits\n"'
    local bits='((int(*)(void*))BN_num_bits)'
    gdb -q -batch -ex 'set breakpoint pending on' \
        -ex "dprintf BN_mod_exp_mont_consttime_x2,$fmt,\"x2\",$bits(\$rdx),$bits(\$rcx)" \
        -ex "dprintf BN_mod_exp_mont_consttime,$fmt,\"consttime\",$bits(\$rdx),$bits(\$rcx)" \
        -ex "dprintf BN_mod_exp_mont,$fmt,\"mont\",$bits(\$rdx),$bits(\$rcx)" \
        -ex run --args openssl dgst -sha256 -sign "$1" -out fault_gdb.bin sign_msg.txt 2>&1 |
        grep -E '^(x2|consttime|mont): '
}
echo "== example/private.pem"
trace example/private.pem
echo "== fault_key_dp.pem"
trace fault_key_dp.pem
```

</details>

<details>
<summary>Output</summary>

```bash
bash fault_gdb.sh
# -> == example/private.pem
# -> mont: exponent 17 bits, modulus 2048 bits
# -> consttime: exponent 17 bits, modulus 2048 bits
# -> x2: exponent 1022 bits, modulus 1024 bits
# -> consttime: exponent 1022 bits, modulus 1024 bits
# -> consttime: exponent 1022 bits, modulus 1024 bits
# -> mont: exponent 17 bits, modulus 2048 bits
# -> == fault_key_dp.pem
# -> mont: exponent 17 bits, modulus 2048 bits
# -> consttime: exponent 17 bits, modulus 2048 bits
# -> x2: exponent 1022 bits, modulus 1024 bits
# -> consttime: exponent 1022 bits, modulus 1024 bits
# -> consttime: exponent 1022 bits, modulus 1024 bits
# -> mont: exponent 17 bits, modulus 2048 bits
# -> mont: exponent 2046 bits, modulus 2048 bits
# -> consttime: exponent 2046 bits, modulus 2048 bits
```

</details>

Đọc từng lời gọi cùng source ở tag `openssl-3.0.2`:

<div align="center">

| Lời gọi | Số mũ, modulus (bit) | Việc |
|:---|:---|:---|
| `mont` rồi `consttime` | 17, 2048 | Dựng blinding $A = r^{e} \bmod n$ (mục 8). `BN_BLINDING_create_param` gọi phép mũ ([bn_blind.c L290-L291](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L290-L291)) với $n$ mang cờ `BN_FLG_CONSTTIME` ([rsa_crpt.c L153-L156](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_crpt.c#L153-L156)), nên `BN_mod_exp_mont` chuyển sang `BN_mod_exp_mont_consttime` |
| `x2` | 1022, 1024 | Bước CRT ở nhánh smooth, với số mũ $d_Q$ và modulus $q$ ([rsa_ossl.c L702-L706](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L702-L706)) |
| `consttime` hai lần | 1022, 1024 | CPU đo không có AVX-512 IFMA, nên `x2` chạy lần lượt hai nửa: $m^{d_Q} \bmod q$, rồi $m^{d_P} \bmod p$ |
| `mont` | 17, 2048 | Phép kiểm $s^{e} \bmod n$ sau CRT ([rsa_ossl.c L913-L917](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L913-L917)). Không có cờ `CONSTTIME`, nên không có lời gọi `consttime` theo sau |
| `mont` rồi `consttime`, chỉ ở khóa (i) | 2046, 2048 | Phép tính lại $m^{d} \bmod n$ với $d$ đủ 2046 bit ([rsa_ossl.c L943-L962](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L943-L962)) |

</div>

Với khóa đúng, phép ký gồm hai phép mũ nửa cỡ và hai phép mũ có số mũ $e$ dài 17 bit. Khóa (i) tốn thêm một phép mũ đủ cỡ với số mũ 2046 bit. Theo mô hình đếm phép nhân ở [public-key.md](../public-key/public-key.md) mục 4.1, một phép mũ đủ cỡ đắt khoảng bốn lần hai nửa CRT cộng lại.

Mô hình đó tách được thành ba hệ số. Modulus dài gấp đôi nên mỗi phép nhân đắt gấp 4 lần. Số mũ dài gấp đôi nên số phép nhân gấp 2 lần. Hai nửa CRT là hai phép mũ, nên chia cho 2. Chương trình dưới đây đo cả tỉ số đầu cuối lẫn ba hệ số đó. Nó đọc `fault_key_dp.pem` do lab ở trên ghi ra, và `sign_msg.txt` của mục 5.1. Nó ký `sign_msg.txt` bằng `EVP_DigestSign` với SHA-256 và PKCS#1 v1.5, như `openssl dgst -sign`, lần lượt bằng khóa đúng và khóa (i). Mọi chữ ký của khóa (i) được so với chữ ký của khóa đúng. Chương trình đo 7 lần, ghim CPU 2. Mỗi lần ký 400 lần với mỗi khóa, và khóa ký trước đổi luân phiên giữa các lần. Cùng mỗi lần đó, nó đo thêm năm phép tính bằng BIGNUM trên khóa mẫu. Đó là hai nửa CRT qua `BN_mod_exp_mont_consttime_x2`, phép mũ đủ cỡ $m^{d} \bmod n$, một nửa $m^{d_P} \bmod p$, phép mũ $m^{d_P} \bmod n$ và phép kiểm $s^{e} \bmod n$. Các tỉ số vì vậy được lấy ở cùng một tốc độ xung nhịp:

<details>
<summary>Code</summary>

```cpp
// Signing time with example/private.pem and with fault_key_dp.pem (dP + 2,
// written by fault_key.sh in section 5.4), through EVP_DigestSign with SHA-256
// and PKCS#1 v1.5 as openssl dgst -sign does, over sign_msg.txt (section 5.1).
// Each run also times, with BIGNUM on the same key, the two CRT halves, one
// full-size m^d mod n, and the parts that split the model's factor 4, so the
// ratios share one clock speed. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra fault_time.cpp -o fault_time -lcrypto && taskset -c 2 ./fault_time
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <functional>
#include <iterator>
#include <vector>

using bytes = std::vector<unsigned char>;

static const int runs = 7;
static const int sign_loops = 400;
static const int exp_loops = 400;
static const int check_loops = 4000;

static bytes read_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    return bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

static EVP_PKEY* load_key(const char* path) {
    FILE* f = std::fopen(path, "r");
    EVP_PKEY* key = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    return key;
}

static BIGNUM* get_bn(EVP_PKEY* key, const char* name) {
    BIGNUM* v = nullptr;
    EVP_PKEY_get_bn_param(key, name, &v);
    return v;
}

// One signature the way openssl dgst -sign makes it: SHA-256, PKCS#1 v1.5.
static bytes sign(EVP_PKEY* key, const bytes& msg) {
    EVP_MD_CTX* md = EVP_MD_CTX_new();
    EVP_DigestSignInit(md, nullptr, EVP_sha256(), nullptr, key);
    size_t len = (size_t)EVP_PKEY_get_size(key);
    bytes sig(len);
    EVP_DigestSign(md, sig.data(), &len, msg.data(), msg.size());
    sig.resize(len);
    EVP_MD_CTX_free(md);
    return sig;
}

// Montgomery multiplications and squarings of BN_mod_exp_mont_consttime with
// a 5-bit window (crypto/bn/bn_exp.c): the exponent is read as whole 64-bit
// words, 30 operations fill the table of a^0..a^31, then each window after the
// first costs 5 squarings and 1 multiplication.
static int mont_ops(const BIGNUM* x) {
    int bits = (BN_num_bits(x) + 63) / 64 * 64;
    int rest = bits - ((bits - 1) % 5 + 1);
    return 30 + rest + rest / 5;
}

// Microseconds per call of f, over loops calls.
static double per_call_us(int loops, const std::function<void()>& f) {
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < loops; i++)
        f();
    auto t1 = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::micro>(t1 - t0).count() / loops;
}

static double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

static void print_stats(const char* label, std::vector<double> v) {
    std::sort(v.begin(), v.end());
    std::printf("%-30s median %7.1f us, min-max %.1f-%.1f\n", label, median(v), v.front(),
                v.back());
}

int main() {
    EVP_PKEY* good = load_key("example/private.pem");
    EVP_PKEY* bad = load_key("fault_key_dp.pem");
    bytes msg = read_file("sign_msg.txt");
    bytes ref = sign(good, msg);

    BIGNUM* n = get_bn(good, OSSL_PKEY_PARAM_RSA_N);
    BIGNUM* d = get_bn(good, OSSL_PKEY_PARAM_RSA_D);
    BIGNUM* p = get_bn(good, OSSL_PKEY_PARAM_RSA_FACTOR1);
    BIGNUM* q = get_bn(good, OSSL_PKEY_PARAM_RSA_FACTOR2);
    BIGNUM* dp = get_bn(good, OSSL_PKEY_PARAM_RSA_EXPONENT1);
    BIGNUM* dq = get_bn(good, OSSL_PKEY_PARAM_RSA_EXPONENT2);
    BIGNUM* dp_bad = get_bn(bad, OSSL_PKEY_PARAM_RSA_EXPONENT1);
    BIGNUM* d_bad = get_bn(bad, OSSL_PKEY_PARAM_RSA_D);
    BIGNUM* diff = BN_new();
    BN_sub(diff, dp_bad, dp);
    std::printf("n: %d bits, d: %d bits, p: %d bits, dP: %d bits, dQ: %d bits\n", BN_num_bits(n),
                BN_num_bits(d), BN_num_bits(p), BN_num_bits(dp), BN_num_bits(dq));
    std::printf("fault_key_dp.pem: dP + %s, same d: %s\n", BN_bn2dec(diff),
                BN_cmp(d_bad, d) == 0 ? "yes" : "no");

    // m = s^e mod n is EM of sign_msg.txt as a number; m mod q, m mod p feed the halves
    BN_CTX* bn = BN_CTX_new();
    BIGNUM* e = get_bn(good, OSSL_PKEY_PARAM_RSA_E);
    BIGNUM* s = BN_bin2bn(ref.data(), (int)ref.size(), nullptr);
    BIGNUM* m = BN_new();
    BN_mod_exp(m, s, e, n, bn);
    BIGNUM* mq = BN_new();
    BIGNUM* mp = BN_new();
    BN_mod(mq, m, q, bn);
    BN_mod(mp, m, p, bn);
    BN_MONT_CTX* mont_n = BN_MONT_CTX_new();
    BN_MONT_CTX* mont_p = BN_MONT_CTX_new();
    BN_MONT_CTX* mont_q = BN_MONT_CTX_new();
    BN_MONT_CTX_set(mont_n, n, bn);
    BN_MONT_CTX_set(mont_p, p, bn);
    BN_MONT_CTX_set(mont_q, q, bn);
    BIGNUM* r1 = BN_new();
    BIGNUM* r2 = BN_new();
    BIGNUM* r0 = BN_new();

    int good_same = 0;
    int bad_same = 0;
    auto sign_good = [&] { good_same += sign(good, msg) == ref; };
    auto sign_bad = [&] { bad_same += sign(bad, msg) == ref; };
    auto halves = [&] {
        BN_mod_exp_mont_consttime_x2(r1, mq, dq, q, mont_q, r2, mp, dp, p, mont_p, bn);
    };
    auto full = [&] { BN_mod_exp_mont_consttime(r0, m, d, n, bn, mont_n); };
    auto one_half = [&] { BN_mod_exp_mont_consttime(r2, mp, dp, p, bn, mont_p); };
    auto dp_mod_n = [&] { BN_mod_exp_mont_consttime(r0, m, dp, n, bn, mont_n); };
    auto check = [&] { BN_mod_exp_mont(r0, s, e, n, bn, mont_n); };

    // Warm-up, and a check that the BIGNUM results are the signature's numbers.
    per_call_us(20, sign_good);
    per_call_us(20, sign_bad);
    halves();
    full();
    BIGNUM* s_mod = BN_new();
    BN_mod(s_mod, s, q, bn);
    bool halves_ok = BN_cmp(r1, s_mod) == 0;
    BN_mod(s_mod, s, p, bn);
    halves_ok = halves_ok && BN_cmp(r2, s_mod) == 0;
    std::printf("BIGNUM check: halves == s mod q, s mod p: %s, full == s: %s\n",
                halves_ok ? "yes" : "no", BN_cmp(r0, s) == 0 ? "yes" : "no");
    good_same = 0;
    bad_same = 0;

    std::printf("each run: %d signatures per key, %d of each exponentiation, %d checks; "
                "us per call\n",
                sign_loops, exp_loops, check_loops);
    std::vector<double> t_good, t_bad, t_halves, t_full, t_one, t_dpn, t_check;
    for (int r = 0; r < runs; r++) {
        const char* first = "good";
        if (r % 2 == 0) {
            t_good.push_back(per_call_us(sign_loops, sign_good));
            t_bad.push_back(per_call_us(sign_loops, sign_bad));
        } else {
            first = "dp";
            t_bad.push_back(per_call_us(sign_loops, sign_bad));
            t_good.push_back(per_call_us(sign_loops, sign_good));
        }
        t_halves.push_back(per_call_us(exp_loops, halves));
        t_full.push_back(per_call_us(exp_loops, full));
        t_one.push_back(per_call_us(exp_loops, one_half));
        t_dpn.push_back(per_call_us(exp_loops, dp_mod_n));
        t_check.push_back(per_call_us(check_loops, check));
        std::printf("run %d (%-4s first): good %6.1f, dp %7.1f, halves %6.1f, full %7.1f, "
                    "dp / good %.2f, full / halves %.2f\n",
                    r + 1, first, t_good[r], t_bad[r], t_halves[r], t_full[r],
                    t_bad[r] / t_good[r], t_full[r] / t_halves[r]);
    }
    int total = runs * sign_loops;
    std::printf("signatures equal to the correct one: good %d/%d, dp %d/%d\n", good_same, total,
                bad_same, total);
    print_stats("example/private.pem", t_good);
    print_stats("fault_key_dp.pem", t_bad);
    print_stats("two CRT halves (x2)", t_halves);
    print_stats("full m^d mod n", t_full);
    print_stats("one half m^dP mod p", t_one);
    print_stats("m^dP mod n", t_dpn);
    print_stats("check s^e mod n", t_check);

    double g = median(t_good);
    double b = median(t_bad);
    double h = median(t_halves);
    double f = median(t_full);
    double o = median(t_one);
    double x = median(t_dpn);
    double c = median(t_check);
    int ops_half = mont_ops(dp);
    int ops_full = mont_ops(d);
    std::printf("measured: dp / good = %.1f / %.1f = %.2f\n", b, g, b / g);
    std::printf("model: full = 4 * halves = %.1f us, (good + 4 * halves) / good = %.2f\n",
                4 * h, (g + 4 * h) / g);
    std::printf("parts: full / halves = %.2f, (good + full) / good = %.2f, "
                "dp - good - full = %.1f us\n",
                f / h, (g + f) / g, b - g - f);
    std::printf("full / halves = size %.2f * length %.2f / pair %.2f (model 4 * 2 / 2)\n",
                x / o, f / x, h / o);
    std::printf("size: m^dP mod n / one half = %.1f / %.1f = %.2f, model (2048 / 1024)^2 = 4\n",
                x, o, x / o);
    std::printf("length: full / m^dP mod n = %.2f; Montgomery operations %d / %d = %.2f, "
                "exponent bits %d / %d = %.2f\n",
                f / x, ops_full, ops_half, (double)ops_full / ops_half, BN_num_bits(d),
                BN_num_bits(dp), (double)BN_num_bits(d) / BN_num_bits(dp));
    std::printf("pair: halves / one half = %.2f\n", h / o);
    std::printf("good - halves = %.1f us (%.0f%% of good), minus the check: %.1f us\n", g - h,
                100 * (g - h) / g, g - h - c);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra fault_time.cpp -o fault_time -lcrypto && taskset -c 2 ./fault_time
# -> n: 2048 bits, d: 2046 bits, p: 1024 bits, dP: 1022 bits, dQ: 1022 bits
# -> fault_key_dp.pem: dP + 2, same d: yes
# -> BIGNUM check: halves == s mod q, s mod p: yes, full == s: yes
# -> each run: 400 signatures per key, 400 of each exponentiation, 4000 checks; us per call
# -> run 1 (good first): good  440.7, dp  1932.2, halves  417.2, full  1493.2, dp / good 4.38, full / halves 3.58
# -> run 2 (dp   first): good  445.0, dp  1933.9, halves  413.8, full  1490.1, dp / good 4.35, full / halves 3.60
# -> run 3 (good first): good  445.6, dp  1960.0, halves  414.8, full  1505.8, dp / good 4.40, full / halves 3.63
# -> run 4 (dp   first): good  443.8, dp  1964.8, halves  422.0, full  1518.5, dp / good 4.43, full / halves 3.60
# -> run 5 (good first): good  445.5, dp  1957.8, halves  416.6, full  1509.7, dp / good 4.39, full / halves 3.62
# -> run 6 (dp   first): good  451.2, dp  1955.4, halves  424.5, full  1508.9, dp / good 4.33, full / halves 3.55
# -> run 7 (good first): good  446.8, dp  1954.5, halves  427.6, full  1523.4, dp / good 4.37, full / halves 3.56
# -> signatures equal to the correct one: good 2800/2800, dp 2800/2800
# -> example/private.pem            median   445.5 us, min-max 440.7-451.2
# -> fault_key_dp.pem               median  1955.4 us, min-max 1932.2-1964.8
# -> two CRT halves (x2)            median   417.2 us, min-max 413.8-427.6
# -> full m^d mod n                 median  1508.9 us, min-max 1490.1-1523.4
# -> one half m^dP mod p            median   208.6 us, min-max 206.1-211.5
# -> m^dP mod n                     median   766.7 us, min-max 756.4-776.7
# -> check s^e mod n                median    12.3 us, min-max 12.2-12.3
# -> measured: dp / good = 1955.4 / 445.5 = 4.39
# -> model: full = 4 * halves = 1668.7 us, (good + 4 * halves) / good = 4.75
# -> parts: full / halves = 3.62, (good + full) / good = 4.39, dp - good - full = 1.0 us
# -> full / halves = size 3.68 * length 1.97 / pair 2.00 (model 4 * 2 / 2)
# -> size: m^dP mod n / one half = 766.7 / 208.6 = 3.68, model (2048 / 1024)^2 = 4
# -> length: full / m^dP mod n = 1.97; Montgomery operations 2484 / 1254 = 1.98, exponent bits 2046 / 1022 = 2.00
# -> pair: halves / one half = 2.00
# -> good - halves = 28.3 us (6% of good), minus the check: 16.0 us
```

</details>

- `n: 2048 bits, d: 2046 bits, ...`: các số của khóa mẫu, như ở mục 5.1.
- `fault_key_dp.pem: dP + 2, same d: yes`: khóa (i) chỉ khác khóa mẫu ở $d_P$. Phép tính lại của nó dùng đúng $d$ của khóa mẫu.
- `BIGNUM check: ... yes`: ba phép mũ đo bằng BIGNUM cho đúng $s \bmod q$, $s \bmod p$ và $s$ của chữ ký. Đầu vào $m = s^{e} \bmod n$ là $EM$ của `sign_msg.txt` dạng số. Phép ký thật chạy trên $m$ đã blinding (mục 8.2). Phép mũ constant-time có số phép nhân chỉ phụ thuộc độ dài số mũ, nên hai đầu vào tốn như nhau.
- Các dòng `run 1` tới `run 7`: tỉ số `dp / good` của từng lần nằm trong 4.33-4.43, dù khóa nào ký trước.
- `signatures equal to the correct one: good 2800/2800, dp 2800/2800`: mỗi khóa ký 7 × 400 = 2800 lần. Mọi chữ ký của khóa (i) trùng từng byte với chữ ký đúng. Kết quả CRT sai không lần nào lọt ra ngoài.
- `example/private.pem median 445.5 us`: một chữ ký bằng khóa đúng. Min-max 440.7-451.2 µs.
- `fault_key_dp.pem median 1955.4 us`: một chữ ký bằng khóa (i). Min-max 1932.2-1964.8 µs.
- `two CRT halves (x2) median 417.2 us`: CPU đo không có AVX-512 IFMA, nên `x2` gọi lần lượt hai `BN_mod_exp_mont_consttime` ([bn_exp.c L1459-L1462](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L1459-L1462)).
- `full m^d mod n median 1508.9 us`: phép mũ mà phép tính lại chạy ([rsa_ossl.c L943-L962](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L943-L962)). Số mũ 2046 bit, modulus 2048 bit.
- `one half`, `m^dP mod n` và `check`: ba phép đo phụ, dùng ở các dòng dưới.
- `measured: dp / good = 1955.4 / 445.5 = 4.39`: tỉ số đo được. Ký bằng khóa (i) chậm hơn 4.39 lần.
- `model: ... = 4.75`: nếu chữ ký chỉ gồm hai nửa CRT thì mô hình cho $1 + 4 = 5$. Hai nửa chiếm 417.2 trên 445.5 µs của một chữ ký, nên mô hình cho 4.75.
- `parts: full / halves = 3.62`: phép mũ đủ cỡ chỉ đắt gấp 3.62 lần hai nửa, không phải 4. Thay 4 bằng 3.62 thì dự đoán là 4.39, bằng tỉ số đo được.
- `dp - good - full = 1.0 us`: phần chênh của khóa (i) đúng bằng một phép mũ đủ cỡ. Các bước khác của nhánh tính lại, như `BN_mod` và `BN_new`, nhỏ hơn dao động của phép đo. Riêng thời gian của khóa (i) đã dao động trong 1932.2-1964.8 µs giữa các lần.
- `full / halves = size 3.68 * length 1.97 / pair 2.00`: ba hệ số của mô hình, đo riêng từng cái. Hai hệ số sau khớp mô hình. Gần như cả khoảng lệch giữa 4.75 và 4.39 nằm ở hệ số đầu.
- `size: ... = 3.68, model (2048 / 1024)^2 = 4`: cùng số mũ $d_P$, nên cùng số phép nhân, chỉ modulus gấp đôi. Mô hình đếm số phép nhân word, tăng theo bình phương độ dài modulus. Trên CPU đo, phép Montgomery 2048 bit chỉ đắt gấp 3.68 lần phép 1024 bit.
- `length: full / m^dP mod n = 1.97`: cùng modulus $n$, số mũ 2046 bit so với 1022 bit. Số phép Montgomery tính theo source cho 1.98. Phép mũ constant-time đọc số mũ theo cả word 64 bit, nên 1022 bit được xử lý như 1024 bit ([bn_exp.c L617-L621](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L617-L621)). Nó dùng cửa sổ 5 bit trên x86-64 ([bn_exp.c L695-L697](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L695-L697)). Nó tốn 30 phép để điền bảng $m^{0}$ tới $m^{31}$ ([bn_exp.c L939-L975](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L939-L975)). Sau cửa sổ đầu, mỗi cửa sổ 5 bit tốn 5 phép bình phương và 1 phép nhân ([bn_exp.c L982-L1007](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L982-L1007)). Hàm `mont_ops` của chương trình đếm theo đúng cách đó.
- `pair: halves / one half = 2.00`: `x2` tốn gần đúng hai lần một nửa, vì $d_P$ và $d_Q$ cùng dài 1022 bit.
- `good - halves = 28.3 us (6% of good)`: phần của chữ ký nằm ngoài hai nửa CRT. Phép kiểm $s^{e} \bmod n$ chiếm 12.3 µs trong đó. 16.0 µs còn lại gồm blinding, SHA-256, padding và lớp EVP, không đo riêng.

Tốc độ xung nhịp của CPU đo có thể đổi giữa các lần chạy chương trình. Vì vậy các con số µs chỉ đúng cho lần chạy này. Các tỉ số được lấy trong cùng một lần chạy, nên không phụ thuộc tốc độ đó. Kết luận chỉ áp dụng cho RSA-2048, OpenSSL 3.0.2 và CPU 2 của máy đo.

> Phép kiểm sau CRT biến một file khóa hỏng thành một phép ký chậm hơn khoảng 4.4 lần, không thành một khóa bị lộ. Số đo đó lấy với khóa (i), RSA-2048, OpenSSL 3.0.2, ghim CPU 2 của máy đo. Nhưng phép kiểm cũng che lỗi: khóa có $d_P$ hay $q_{Inv}$ sai vẫn ký đúng, không báo gì, cho tới ngày $d$ cũng hỏng. Muốn biết file khóa có nhất quán không thì chạy `openssl pkey -check` (mục 10).

## 6. Quy trình ký

Ký RSASSA-PKCS1-v1_5 gồm bốn bước của RFC 8017 mục 8.2.1. Bước 1 dựng khối $EM$ dài $k$ byte từ digest của thông điệp (EMSA-PKCS1-v1_5, [public-key.md](../public-key/public-key.md) mục 10.2). Bước 2.a đổi $EM$ thành số nguyên $m$ (OS2IP). Bước 2.b tính $s$ bằng RSASP1 (mục 5.1). Bước 2.c đổi $s$ trở lại thành chuỗi đúng $k$ byte (I2OSP):

$$
s = {EM}^{d} \bmod n,
\qquad
S = \mathrm{I2OSP}(s,\; k)
$$

Phép mũ ${EM}^{d} \bmod n$ chính là phép ký. Bên xác minh làm ngược lại: tính $s^{e} \bmod n$, dựng $EM'$ từ dữ liệu, rồi so hai khối ([public-key.md](../public-key/public-key.md) mục 10.1).

### 6.1. Đường code của OpenSSL

Trong OpenSSL 3.0.2, phép ký đi từ API EVP xuống hàm RSA mặc định qua bốn tầng:

1. `EVP_DigestSign` băm dữ liệu, rồi gọi `rsa_digest_sign_final` của provider ([rsa_sig.c L901-L926](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/signature/rsa_sig.c#L901-L926)). Hàm này chuyển digest cho `rsa_sign`, và với padding PKCS#1 v1.5 thì `rsa_sign` gọi `RSA_sign` ([rsa_sig.c L582-L594](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/signature/rsa_sig.c#L582-L594)).
2. `RSA_sign` ghép DigestInfo với digest thành $T$ (`encode_pkcs1`), rồi gọi `RSA_private_encrypt` với `RSA_PKCS1_PADDING` ([rsa_sign.c L273-L320](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sign.c#L273-L320)).
3. `rsa_ossl_private_encrypt` thêm `00 01`, các byte `ff` và byte `00` trước $T$ (`RSA_padding_add_PKCS1_type_1`, [rsa_pk1.c L28-L51](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pk1.c#L28-L51)). Nó đổi $EM$ thành số $m$ (biến `f` trong code) và từ chối $m \ge n$ ([rsa_ossl.c L286-L293](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L286-L293)).
4. Cũng trong hàm đó, $m$ được nhân với $A = r^{e}$ thành $m_b$ (blinding, mục 8.2). Phép mũ CRT, kèm phép kiểm sau CRT (mục 5.2, 5.4), biến $m_b$ thành $s_b$. Cuối cùng $s = s_b \cdot A_i \bmod n$ với $A_i = r^{-1}$, và `BN_bn2binpad` ghi $s$ ra đúng $k$ byte ([rsa_ossl.c L300-L365](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L300-L365)).

Hình dưới gom cả đường đi đó, từ thông điệp tới chữ ký, với tên hàm làm mỗi bước ở bên trái. Khối màu cam là các bước chỉ có ở phía private key: blinding, hai nửa CRT, bước ghép, phép kiểm sau CRT cùng đường tính lại bằng $d$, và bước bỏ blinding:

<p align="center">
  <img src="images/sign_path.svg" alt="Đường ký RSA trong OpenSSL 3.0.2: băm, dựng EM, blinding, hai nửa CRT, ghép bằng qInv, kiểm lại bằng e với đường lui dùng d, bỏ blinding và I2OSP ra k byte">
</p>

### 6.2. Độ dài chữ ký

Chữ ký RSA luôn dài đúng $k$ byte, bằng độ dài của $n$. I2OSP ghi $s$ ra đúng $k$ byte, thêm byte `00` ở đầu khi $s$ ngắn hơn. RFC 8017 mục 4.1 ghi rằng "one or more leading digits will be zero if x is less than $256^{xLen - 1}$". OpenSSL làm việc này bằng `BN_bn2binpad` ([rsa_ossl.c L361-L365](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L361-L365)). Bên xác minh của OpenSSL từ chối chữ ký có độ dài khác $k$ ([rsa_sign.c L339-L340](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sign.c#L339-L340)).

Một chữ ký bắt đầu bằng `00` khi $s < 256^{k - 1} = 2^{2040}$. Coi $s$ phân bố đều trong $[0, n)$, xác suất đó là $2^{2040}/n$, tức khoảng $1/n_0$, với $n_0$ là giá trị byte đầu của $n$ (178, tức `b2`, ở khóa mẫu). Chương trình dưới đây ký lần lượt các thông điệp `message 1`, `message 2`, ... bằng khóa mẫu cho tới khi gặp một chữ ký như vậy. Script đi kèm ký lại thông điệp đó bằng `openssl dgst`, xác minh nó, rồi xác minh bản đã bỏ byte `00` đầu:

<details>
<summary>Code</summary>

```cpp
// Searches messages "message <i>" until the signature integer s < 256^(k-1),
// so its I2OSP form starts with a 00 byte. Prints the expected rate
// 256^(k-1) / n, the tries needed, and writes the message it found and its
// signature (sign_pad_msg.txt, sign_pad_evp.bin).
// Build and run (sign_pad.sh then signs that message with openssl dgst):
//   g++ -std=c++17 -O2 -Wall -Wextra sign_pad.cpp -o sign_pad -lcrypto && bash sign_pad.sh
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

int main() {
    FILE* f = std::fopen("example/private.pem", "r");
    EVP_PKEY* key = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    BIGNUM* n = nullptr;
    EVP_PKEY_get_bn_param(key, OSSL_PKEY_PARAM_RSA_N, &n);
    int k = BN_num_bytes(n);

    // bound = 256^(k-1); s < bound means the first of the k bytes is 00
    BIGNUM* bound = BN_new();
    BN_lshift(bound, BN_value_one(), 8 * (k - 1));
    // n / 256^(k-1) as a double: the top 53 bits of n over 2^52
    BIGNUM* top = BN_new();
    BN_rshift(top, n, 8 * (k - 1) - 52);
    double n_scaled = (double)BN_get_word(top) / (double)(1ULL << 52);
    std::printf("k = %d, first byte of n = %02x, n / 256^(k-1) = %.2f\n", k,
                (unsigned)(BN_get_word(top) >> 52), n_scaled);
    std::printf("P(first byte 00) = 256^(k-1) / n = %.5f, expected tries = %.1f\n",
                1.0 / n_scaled, n_scaled);

    std::vector<unsigned char> sig(k);
    for (int i = 1;; i++) {
        std::string msg = "message " + std::to_string(i) + "\n";
        EVP_MD_CTX* md = EVP_MD_CTX_new();
        size_t sig_len = sig.size();
        EVP_DigestSignInit(md, nullptr, EVP_sha256(), nullptr, key);
        EVP_DigestSign(md, sig.data(), &sig_len, (const unsigned char*)msg.data(), msg.size());
        EVP_MD_CTX_free(md);
        BIGNUM* s = BN_bin2bn(sig.data(), (int)sig_len, nullptr);
        bool found = BN_cmp(s, bound) < 0;
        if (found) {
            std::printf("tries = %d, message = \"message %d\\n\"\n", i, i);
            std::printf("P(tries >= %d) = (1 - P)^%d = %.2f\n", i, i - 1,
                        std::pow(1.0 - 1.0 / n_scaled, i - 1));
            std::printf("EVP_DigestSign wrote %zu bytes, first byte %02x, BN_num_bytes(s) = %d\n",
                        sig_len, sig[0], BN_num_bytes(s));
            FILE* out = std::fopen("sign_pad_msg.txt", "w");
            std::fputs(msg.c_str(), out);
            std::fclose(out);
            out = std::fopen("sign_pad_evp.bin", "wb");
            std::fwrite(sig.data(), 1, sig_len, out);
            std::fclose(out);
        }
        BN_free(s);
        if (found)
            break;
    }
    return 0;
}
```

```bash
#!/bin/bash
# Search, then sign the found message with openssl dgst, inspect the file, and
# verify it with and without its leading 00 byte.
set -e
./sign_pad
openssl dgst -sha256 -sign example/private.pem -out sign_pad.bin sign_pad_msg.txt
echo "sign_pad.bin: $(wc -c < sign_pad.bin) bytes, first 4 bytes: $(head -c 4 sign_pad.bin | od -An -tx1 | sed 's/^ //')"
cmp sign_pad.bin sign_pad_evp.bin && echo "cmp: sign_pad.bin and sign_pad_evp.bin identical"
openssl dgst -sha256 -verify example/public.pem -signature sign_pad.bin sign_pad_msg.txt
# the same signature without its leading 00 byte: 255 bytes
tail -c 255 sign_pad.bin > sign_pad_short.bin
openssl dgst -sha256 -verify example/public.pem -signature sign_pad_short.bin sign_pad_msg.txt ||
    echo "exit status $?"
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra sign_pad.cpp -o sign_pad -lcrypto && bash sign_pad.sh
# -> k = 256, first byte of n = b2, n / 256^(k-1) = 178.06
# -> P(first byte 00) = 256^(k-1) / n = 0.00562, expected tries = 178.1
# -> tries = 241, message = "message 241\n"
# -> P(tries >= 241) = (1 - P)^240 = 0.26
# -> EVP_DigestSign wrote 256 bytes, first byte 00, BN_num_bytes(s) = 255
# -> sign_pad.bin: 256 bytes, first 4 bytes: 00 c3 f4 23
# -> cmp: sign_pad.bin and sign_pad_evp.bin identical
# -> Verified OK
# -> 4057F91FBA7B0000:error:02000077:rsa routines:ossl_rsa_verify:wrong signature length:../crypto/rsa/rsa_sign.c:340:
# -> 4057F91FBA7B0000:error:1C880004:Provider routines:rsa_verify:RSA lib:../providers/implementations/signature/rsa_sig.c:774:
# -> Verification failure
# -> exit status 1
```

</details>

- `first byte of n = b2`, `n / 256^(k-1) = 178.06`: $256^{255} = 2^{2040}$, và byte đầu của $n$ là `0xb2` = 178.
- `P(first byte 00) = 0.00562` và `expected tries = 178.1`: số lần thử tới lần trúng đầu tiên theo phân phối hình học, trung bình $n / 2^{2040}$. Giả định $s$ phân bố đều là mô hình, không phải số đo.
- `tries = 241`: `message 241` là thông điệp đầu tiên có chữ ký bắt đầu bằng `00`. PKCS#1 v1.5 là tất định (mục 6.3), nên chạy lại lần nào cũng ra 241. `P(tries >= 241) = 0.26`: cứ khoảng bốn lần tìm thì có một lần muộn như vậy, nên 241 không mâu thuẫn với mô hình.
- `EVP_DigestSign wrote 256 bytes, first byte 00, BN_num_bytes(s) = 255`: số nguyên chỉ cần 255 byte, nhưng API vẫn ghi đủ $k = 256$ byte.
- `sign_pad.bin: 256 bytes` và dòng `cmp`: `openssl dgst -sign` cũng ghi đủ 256 byte, kể cả byte `00` đầu, và chữ ký đó qua phép xác minh.
- Bản 255 byte bị từ chối với `wrong signature length`, từ phép kiểm `siglen != RSA_size(rsa)` ở dòng 340 của `rsa_sign.c`. Dòng `rsa_sig.c:774` là lỗi chung của provider ở dòng 775 của tag ([rsa_sig.c L775](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/signature/rsa_sig.c#L775)).

> Code tự ghi chữ ký bằng `BN_bn2bin` thay vì `BN_bn2binpad` sẽ cho chữ ký 255 byte với khoảng 1 trong 178 thông điệp của khóa này, và OpenSSL từ chối các chữ ký đó. Lỗi kiểu này chỉ hiện ra thỉnh thoảng, nên khó bắt bằng vài lần thử.

### 6.3. Tính tất định

PKCS#1 v1.5 không có phần ngẫu nhiên: $EM$ chỉ gồm các byte cố định và digest, còn RSASP1 là một hàm của $m$. Vì vậy cùng khóa và cùng thông điệp luôn cho cùng chữ ký. Blinding đổi các giá trị trung gian nhưng không đổi kết quả (mục 8). PSS thì thêm một salt ngẫu nhiên vào $EM$ ([public-key.md](../public-key/public-key.md) mục 10.7). Script dưới đây ký `sign_msg.txt` hai lần theo mỗi cách, so từng cặp bằng `cmp`, đếm số byte khác nhau, rồi xác minh cả bốn chữ ký:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Signs sign_msg.txt twice with PKCS#1 v1.5 and twice with PSS, compares each
# pair byte for byte and verifies all four signatures. Run:
#   bash sign_det.sh
key=example/private.pem
pub=example/public.pem
pss="-sigopt rsa_padding_mode:pss"
openssl dgst -sha256 -sign $key -out sign_det_v15a.bin sign_msg.txt
openssl dgst -sha256 -sign $key -out sign_det_v15b.bin sign_msg.txt
openssl dgst -sha256 -sign $key $pss -out sign_det_pssa.bin sign_msg.txt
openssl dgst -sha256 -sign $key $pss -out sign_det_pssb.bin sign_msg.txt
for pair in v15 pss; do
    if cmp -s sign_det_${pair}a.bin sign_det_${pair}b.bin; then
        echo "$pair: two signatures identical"
    else
        echo "$pair: two signatures differ, $(cmp -l sign_det_${pair}a.bin sign_det_${pair}b.bin | wc -l) of 256 bytes"
    fi
done
for f in v15a v15b; do
    echo "$f: $(openssl dgst -sha256 -verify $pub -signature sign_det_$f.bin sign_msg.txt)"
done
for f in pssa pssb; do
    echo "$f: $(openssl dgst -sha256 -verify $pub $pss -signature sign_det_$f.bin sign_msg.txt)"
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash sign_det.sh
# -> v15: two signatures identical
# -> pss: two signatures differ, 254 of 256 bytes
# -> v15a: Verified OK
# -> v15b: Verified OK
# -> pssa: Verified OK
# -> pssb: Verified OK
```

</details>

- `v15: two signatures identical`: đúng như trên. Nhờ vậy các lab ở mục 5 và 6.2 so được chữ ký bằng `cmp`.
- `pss: two signatures differ, 254 of 256 bytes`: salt khác cho $EM$ khác, nên $s$ khác hẳn. Số byte khác nhau là ngẫu nhiên: mỗi vị trí trùng nhau do tình cờ với xác suất khoảng 1/256.
- Bốn dòng `Verified OK`: cả hai cách ký đều xác minh được.

Tính tất định có hai mặt. Nó cho phép kiểm một bản cài bằng cách so byte với OpenSSL, như mục 5.1. Nó cũng cho kẻ tấn công ở mục 5.3 biết chính xác $m$ từ thông điệp, mà không cần đoán salt.

## 7. Lộ một phần khóa

Mọi số bí mật trong file đều dẫn tới $p$ và $q$, và có $p$, $q$ thì tính lại được cả tám số (mục 3). Mục này dựng lại đủ tám số của khóa mẫu từ public key $(n, e)$ cộng đúng một số bị lộ, rồi đo thời gian. Với RSA-2048 trên CPU đo, việc này tốn từ 0.16 ms (lộ $p$) tới 2.0 ms (lộ $d$, dùng phương pháp xác suất). Cách tính $p$, $q$ từ $\varphi(n)$ đã có ở [public-key.md](../public-key/public-key.md) mục 11.1. Mục này thêm các trường hợp còn lại.

Mục này chỉ xét trường hợp lộ trọn một số. Lộ một phần số bit của một số là một lớp tấn công khác, dựa trên phương pháp tìm nghiệm nhỏ của Coppersmith. Biết $b/4$ bit cao, hoặc $b/4$ bit thấp, của $p$, tức khoảng một nửa số bit của $p$, là đủ để phân tích $n$ trong thời gian đa thức (Coppersmith 1996). Khi $e$ nhỏ, $\lceil b/4 \rceil$ bit thấp của $d$ cũng đủ để dựng lại cả $d$, trong thời gian tuyến tính theo $e \log_2 e$ (Boneh, Durfee, Frankel 1998). Các tấn công này sẽ được viết trong note về phân tích thừa số, ở `security/rsa/factoring/`.

Mọi chương trình ở mục này dùng chung một bước cuối, gọi là `finish`. Có một thừa số rồi, bước này chia $n$ để ra thừa số kia, tính $\lambda(n) = (p - 1)(q - 1)/\gcd(p - 1, q - 1)$, rồi $d$, $d_P$, $d_Q$ và $q_{Inv}$ theo RFC 8017 mục 3.2. Khóa mẫu có $p < q$ (mục 3), nên `finish` đặt thừa số nhỏ hơn làm $p$ để so được với file.

### 7.1. Lộ $p$, $d_P$ hay chung thừa số

Ba trường hợp này chỉ cần nhiều nhất một phép mũ và một phép $\gcd$ để ra một thừa số:

- **Lộ $p$**: $q = n / p$, phép chia không dư.
- **Lộ $d_P$**: theo RFC 8017 mục 3.2, $e \cdot d_P \equiv 1 \pmod{p - 1}$. Theo Fermat nhỏ, $a^{e d_P} \equiv a \pmod{p}$ với mọi cơ số $a$, nên $p$ chia hết $2^{e d_P} - 2$. Modulo $q$ thì đẳng thức này gần như không bao giờ đúng, nên $\gcd(2^{e d_P} - 2,\; n) = p$. Lộ $d_Q$ cũng vậy, và ra $q$.
- **Hai khóa chung một thừa số**: nếu $n_1 = p \cdot q_1$ và $n_2 = p \cdot q_2$ thì $\gcd(n_1, n_2) = p$. Heninger và cộng sự (2012) tính $\gcd$ của mọi cặp trong 11 triệu modulus RSA thu từ Internet, và lấy được private key của 0.50 % số host TLS (mục 12).

Chương trình dưới đây chạy ba trường hợp trên khóa mẫu. Với trường hợp chung thừa số, nó sinh ba số nguyên tố mới $p$, $q_1$, $q_2$ dài 1024 bit, dựng hai khóa từ $\gcd$, rồi kiểm cả hai bằng `EVP_PKEY_check`. Một khóa có $q_{Inv}$ lệch 1 đóng vai trường hợp lỗi:

<details>
<summary>Code</summary>

```cpp
// One gcd gives a prime: from p by division, from dP or dQ with
// gcd(2^(e dX) - 2, n), and from a second modulus that shares a prime.
// The shared-prime keys are rebuilt and checked with EVP_PKEY_check. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra expose_gcd.cpp -o expose_gcd -lcrypto && ./expose_gcd
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/pem.h>

#include <cstdio>
#include <initializer_list>

static BN_CTX* ctx;

static const char* yes_no(bool b) {
    return b ? "yes" : "no";
}

static BIGNUM* get_bn(EVP_PKEY* pkey, const char* name) {
    BIGNUM* v = nullptr;
    EVP_PKEY_get_bn_param(pkey, name, &v);
    return v;
}

// x = 2^(e dx) mod n; dx belongs to the prime px, the other prime is qx
static void crt_leak(const char* name, const BIGNUM* n, const BIGNUM* e, const BIGNUM* dx,
                     const BIGNUM* px, const BIGNUM* qx, const char* px_name) {
    BIGNUM* two = BN_new();
    BIGNUM* ex = BN_new();
    BIGNUM* x = BN_new();
    BIGNUM* t = BN_new();
    BIGNUM* f = BN_new();
    BIGNUM* px1 = BN_new();
    BIGNUM* qx1 = BN_new();
    BN_set_word(two, 2);
    BN_mul(ex, e, dx, ctx);
    BN_sub(px1, px, BN_value_one());
    BN_sub(qx1, qx, BN_value_one());
    BN_nnmod(t, ex, px1, ctx);
    BN_mod_exp(x, two, ex, n, ctx);
    std::printf("%s: e %s: %d bits, e %s mod (%s - 1) = %s, x = 2^(e %s) mod n: %d bits\n", name,
                name, BN_num_bits(ex), name, px_name, BN_bn2dec(t), name, BN_num_bits(x));
    BIGNUM* xp = BN_new();
    BIGNUM* xq = BN_new();
    BN_nnmod(xp, x, px, ctx);
    BN_nnmod(xq, x, qx, ctx);
    BN_sub(t, x, two);
    BN_gcd(f, t, n, ctx);
    std::printf("  x mod %s = %s, x mod other prime == 2: %s, gcd(x - 2, n) == %s: %s\n", px_name,
                BN_bn2dec(xp), yes_no(BN_is_word(xq, 2)), px_name, yes_no(BN_cmp(f, px) == 0));
    // a^(e dx - 1) = 1 mod qx holds for exactly gcd(e dx - 1, qx - 1) values a in Z_qx^*
    BN_sub(t, ex, BN_value_one());
    BN_gcd(f, t, qx1, ctx);
    std::printf("  gcd(e %s - 1, other prime - 1) = %s: %d of %d bits, so a base a fails "
                "with chance below 2^-%d\n",
                name, BN_bn2dec(f), BN_num_bits(f), BN_num_bits(qx1),
                BN_num_bits(qx1) - 1 - BN_num_bits(f));
    for (BIGNUM* b : {two, ex, x, t, f, px1, qx1, xp, xq})
        BN_free(b);
}

// From (n, e) and one prime factor: the other prime, d = e^-1 mod lambda, dP, dQ,
// qInv; then OpenSSL checks the eight numbers (EVP_PKEY_check)
static int rebuild_and_check(const BIGNUM* n, const BIGNUM* e, const BIGNUM* f, bool corrupt) {
    BIGNUM* p = BN_dup(f);
    BIGNUM* q = BN_new();
    BIGNUM* rem = BN_new();
    BIGNUM* p1 = BN_new();
    BIGNUM* q1 = BN_new();
    BIGNUM* g = BN_new();
    BIGNUM* lambda = BN_new();
    BIGNUM* d = BN_new();
    BIGNUM* dp = BN_new();
    BIGNUM* dq = BN_new();
    BIGNUM* qinv = BN_new();
    BN_div(q, rem, n, p, ctx);
    BN_sub(p1, p, BN_value_one());
    BN_sub(q1, q, BN_value_one());
    BN_gcd(g, p1, q1, ctx);
    BN_div(lambda, nullptr, p1, g, ctx);
    BN_mul(lambda, lambda, q1, ctx);
    BN_mod_inverse(d, e, lambda, ctx);
    BN_nnmod(dp, d, p1, ctx);
    BN_nnmod(dq, d, q1, ctx);
    BN_mod_inverse(qinv, q, p, ctx);
    if (corrupt)
        BN_add_word(qinv, 1);

    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_N, n);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_E, e);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_D, d);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_FACTOR1, p);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_FACTOR2, q);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_EXPONENT1, dp);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_EXPONENT2, dq);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_COEFFICIENT1, qinv);
    OSSL_PARAM* params = OSSL_PARAM_BLD_to_param(bld);
    EVP_PKEY_CTX* kctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
    EVP_PKEY* pkey = nullptr;
    EVP_PKEY_fromdata_init(kctx);
    EVP_PKEY_fromdata(kctx, &pkey, EVP_PKEY_KEYPAIR, params);
    EVP_PKEY_CTX* cctx = EVP_PKEY_CTX_new_from_pkey(nullptr, pkey, nullptr);
    int ok = EVP_PKEY_check(cctx);

    EVP_PKEY_CTX_free(cctx);
    EVP_PKEY_free(pkey);
    EVP_PKEY_CTX_free(kctx);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(bld);
    for (BIGNUM* b : {p, q, rem, p1, q1, g, lambda, d, dp, dq, qinv})
        BN_free(b);
    return ok;
}

// 1024-bit prime x with gcd(e, x - 1) = 1, so that d exists
static void gen_prime(BIGNUM* x, const BIGNUM* e) {
    BIGNUM* g = BN_new();
    do {
        BN_generate_prime_ex(x, 1024, 0, nullptr, nullptr, nullptr);
        BN_sub(g, x, BN_value_one());
        BN_gcd(g, g, e, ctx);
    } while (!BN_is_one(g));
    BN_free(g);
}

int main() {
    ctx = BN_CTX_new();
    FILE* in = std::fopen("example/private.pem", "r");
    EVP_PKEY* pkey = PEM_read_PrivateKey(in, nullptr, nullptr, nullptr);
    std::fclose(in);
    BIGNUM* n = get_bn(pkey, OSSL_PKEY_PARAM_RSA_N);
    BIGNUM* e = get_bn(pkey, OSSL_PKEY_PARAM_RSA_E);
    BIGNUM* p = get_bn(pkey, OSSL_PKEY_PARAM_RSA_FACTOR1);
    BIGNUM* q = get_bn(pkey, OSSL_PKEY_PARAM_RSA_FACTOR2);
    BIGNUM* dp = get_bn(pkey, OSSL_PKEY_PARAM_RSA_EXPONENT1);
    BIGNUM* dq = get_bn(pkey, OSSL_PKEY_PARAM_RSA_EXPONENT2);

    BIGNUM* t = BN_new();
    BIGNUM* rem = BN_new();
    BN_div(t, rem, n, p, ctx);
    std::printf("p: n mod p = %s, n / p == q: %s\n", BN_bn2dec(rem), yes_no(BN_cmp(t, q) == 0));
    crt_leak("dP", n, e, dp, p, q, "p");
    crt_leak("dQ", n, e, dq, q, p, "q");

    // Two RSA-2048 moduli from fresh 1024-bit primes that share sp
    BIGNUM* sp = BN_new();
    BIGNUM* q1 = BN_new();
    BIGNUM* q2 = BN_new();
    BIGNUM* n1 = BN_new();
    BIGNUM* n2 = BN_new();
    BIGNUM* f = BN_new();
    gen_prime(sp, e);
    gen_prime(q1, e);
    gen_prime(q2, e);
    BN_mul(n1, sp, q1, ctx);
    BN_mul(n2, sp, q2, ctx);
    BN_gcd(f, n1, n2, ctx);
    std::printf("shared: n1 = p q1: %d bits, n2 = p q2: %d bits, gcd(n1, n2) == p: %s\n",
                BN_num_bits(n1), BN_num_bits(n2), yes_no(BN_cmp(f, sp) == 0));
    std::printf("  EVP_PKEY_check on rebuilt key 1: %d, key 2: %d, key 1 with qInv + 1: %d\n",
                rebuild_and_check(n1, e, f, false), rebuild_and_check(n2, e, f, false),
                rebuild_and_check(n1, e, f, true));
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra expose_gcd.cpp -o expose_gcd -lcrypto && ./expose_gcd
# -> p: n mod p = 0, n / p == q: yes
# -> dP: e dP: 1038 bits, e dP mod (p - 1) = 1, x = 2^(e dP) mod n: 2047 bits
# ->   x mod p = 2, x mod other prime == 2: no, gcd(x - 2, n) == p: yes
# ->   gcd(e dP - 1, other prime - 1) = 2: 2 of 1024 bits, so a base a fails with chance below 2^-1021
# -> dQ: e dQ: 1038 bits, e dQ mod (q - 1) = 1, x = 2^(e dQ) mod n: 2048 bits
# ->   x mod q = 2, x mod other prime == 2: no, gcd(x - 2, n) == q: yes
# ->   gcd(e dQ - 1, other prime - 1) = 6: 3 of 1024 bits, so a base a fails with chance below 2^-1020
# -> shared: n1 = p q1: 2048 bits, n2 = p q2: 2048 bits, gcd(n1, n2) == p: yes
# ->   EVP_PKEY_check on rebuilt key 1: 1, key 2: 1, key 1 with qInv + 1: 0
```

</details>

- `p: n mod p = 0, n / p == q: yes`: từ $p$, cả khóa chỉ cách một phép chia và bước `finish`.
- `e dP: 1038 bits`: $e$ dài 17 bit, $d_P$ dài 1022 bit (mục 3). `e dP mod (p - 1) = 1` là định nghĩa của $d_P$. Dòng `x mod p = 2` cho thấy $p$ chia hết $x - 2$.
- `x mod other prime == 2: no`: modulo $q$, $x = 2$ đòi $2^{e d_P - 1} \equiv 1 \pmod{q}$. Nhóm nhân modulo $q$ là nhóm cyclic cấp $q - 1$, nên đúng $\gcd(e d_P - 1, q - 1)$ cơ số thỏa điều đó. Chương trình in $\gcd$ này: `2`, trên $q - 1$ dài 1024 bit. Vậy một cơ số ngẫu nhiên thất bại với xác suất dưới $2^{-1021}$, và cơ số 2 không thất bại. Kết quả là `gcd(x - 2, n) == p: yes`.
- Thừa số tìm được là thừa số của số mũ bị lộ: $d_P$ cho $p$, $d_Q$ cho $q$. Với $d_Q$, $\gcd$ in ra là `6`, xác suất thất bại vẫn dưới $2^{-1020}$.
- `shared: ... gcd(n1, n2) == p: yes`: một phép $\gcd$ là toàn bộ phép tấn công.
- `EVP_PKEY_check on rebuilt key 1: 1, key 2: 1`: hai khóa dựng lại qua phép kiểm của OpenSSL (mục 10). `key 1 with qInv + 1: 0`: cùng phép kiểm từ chối khóa có $q_{Inv}$ lệch 1.

### 7.2. Lộ $d$, $\lambda(n)$ hay $\varphi(n)$

Biết $d$ thì $ed - 1$ là một bội của $\lambda(n)$. NIST SP 800-56B Rev. 2 phụ lục C đưa hai thuật toán tìm $p$, $q$ từ $(n, e, d)$. Mục này giữ tên biến của phụ lục C, và các tên đó chỉ dùng trong mục 7.2 và 7.3. Vì vậy $m$, $r$ và $b$ ở đây không phải thông điệp, số ngẫu nhiên của blinding hay số bit của $n$. Ngay trong phụ lục C, $r$ cũng có hai nghĩa: số dư ở C.2, và phần lẻ của bội đưa vào C.1. Phụ lục C.2 là thuật toán tất định:

1. $a = (de - 1) \cdot \gcd(n - 1,\; de - 1)$.
2. $m = \lfloor a / n \rfloor$ và $r = a - mn$.
3. $b = (n - r)/(m + 1) + 1$. Nếu mọi giả định đúng thì $b = p + q$.
4. $\Upsilon = \sqrt{b^{2} - 4n}$, tức $|p - q|$.
5. Hai thừa số là $(b + \Upsilon)/2$ và $(b - \Upsilon)/2$.

C.2 giả định $n$ dài từ 2048 bit, $e$ lẻ với $2^{16} < e < 2^{256}$, và $d < \lambda(n)$. Lý do bước 3 rơi đúng vào $p + q$: phần chứng minh của C.2 cho thấy $a$ là một bội $\mu\varphi(n)$ của $\varphi(n)$ (phương trình (4)), nên $a = (\mu - 1)n + (n - \mu(p + q - 1))$. Nếu $\mu(p + q - 1) < n$ thì số hạng sau nằm trong $[0, n)$. Khi đó bước 2 cho $m = \mu - 1$ và $r = n - \mu(p + q - 1)$, và bước 3 chia $n - r = \mu(p + q - 1)$ cho $\mu$ rồi cộng 1. Bổ đề 2 và 3 của phần chứng minh đó cho thấy các giả định trên giữ $\mu < e^{2} < 2^{512}$, còn $n/(p + q - 1) > 2^{1022}$, nên điều kiện đó luôn đúng. Ở khóa mẫu, $\mu = 30886$, và $\mu(p + q - 1)$ dài 1040 bit so với 2048 bit của $n$ (dòng `why` ở Output dưới đây).

$\varphi(n)$ cho thẳng $p + q = n - \varphi(n) + 1$, nên chỉ cần bước 4 và 5 ([public-key.md](../public-key/public-key.md) mục 11.1). $\lambda(n)$ thì không thay được $\varphi(n)$ trong phương trình đó, vì $n - \lambda(n) + 1$ không phải $p + q$. Có $\lambda(n)$ thì tính $d = e^{-1} \bmod \lambda(n)$, rồi chạy C.2.

Chương trình dưới đây chạy C.2 trên khóa mẫu, in mọi giá trị trung gian, và giải thích bước 3 bằng $\mu$. Căn bậc hai nguyên được tính bằng phương pháp Newton trên BIGNUM. Sau đó nó chạy phương trình của $\varphi(n)$ ba lần: với $\varphi(n)$, với $\lambda(n)$, và với $2\lambda(n)$:

<details>
<summary>Code</summary>

```cpp
// SP 800-56B Rev. 2 Appendix C.2 step by step on the example key, the
// quadratic from phi(n) with a Newton integer square root, and the same
// quadratic fed with lambda(n) instead of phi(n). Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra expose_c2.cpp -o expose_c2 -lcrypto && ./expose_c2
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <cstdio>
#include <string>
#include <vector>

static BN_CTX* ctx;

static const char* yes_no(bool b) {
    return b ? "yes" : "no";
}

// floor(sqrt(a)) by Newton's method, starting at 2^ceil(bits / 2) > sqrt(a).
// trace gets the bit length of x - floor(sqrt(a)) after each step.
static void isqrt(BIGNUM* x, const BIGNUM* a, std::string* trace) {
    BN_CTX_start(ctx);
    BIGNUM* y = BN_CTX_get(ctx);
    std::vector<BIGNUM*> steps;
    BN_zero(x);
    BN_set_bit(x, (BN_num_bits(a) + 1) / 2);
    steps.push_back(BN_dup(x));
    for (;;) {
        BN_div(y, nullptr, a, x, ctx);
        BN_add(y, y, x);
        BN_rshift1(y, y);
        if (BN_cmp(y, x) >= 0)
            break;
        BN_copy(x, y);
        steps.push_back(BN_dup(x));
    }
    if (trace != nullptr) {
        for (BIGNUM* s : steps) {
            BN_sub(y, s, x);
            *trace += " " + std::to_string(BN_num_bits(y));
        }
    }
    for (BIGNUM* s : steps)
        BN_free(s);
    BN_CTX_end(ctx);
}

static std::string head_tail(const BIGNUM* a) {
    char* hex = BN_bn2hex(a);
    std::string s(hex);
    OPENSSL_free(hex);
    return "0x" + s.substr(0, 12) + "..." + s.substr(s.size() - 12);
}

static BIGNUM* get_bn(EVP_PKEY* pkey, const char* name) {
    BIGNUM* v = nullptr;
    EVP_PKEY_get_bn_param(pkey, name, &v);
    return v;
}

int main() {
    ctx = BN_CTX_new();
    FILE* in = std::fopen("example/private.pem", "r");
    EVP_PKEY* pkey = PEM_read_PrivateKey(in, nullptr, nullptr, nullptr);
    std::fclose(in);
    BIGNUM* n = get_bn(pkey, OSSL_PKEY_PARAM_RSA_N);
    BIGNUM* e = get_bn(pkey, OSSL_PKEY_PARAM_RSA_E);
    BIGNUM* d = get_bn(pkey, OSSL_PKEY_PARAM_RSA_D);
    BIGNUM* p = get_bn(pkey, OSSL_PKEY_PARAM_RSA_FACTOR1);
    BIGNUM* q = get_bn(pkey, OSSL_PKEY_PARAM_RSA_FACTOR2);

    BIGNUM* p1 = BN_new();
    BIGNUM* q1 = BN_new();
    BIGNUM* g = BN_new();
    BIGNUM* phi = BN_new();
    BIGNUM* lambda = BN_new();
    BIGNUM* tmp = BN_new();
    BIGNUM* tmp2 = BN_new();
    BN_sub(p1, p, BN_value_one());
    BN_sub(q1, q, BN_value_one());
    BN_mul(phi, p1, q1, ctx);
    BN_gcd(g, p1, q1, ctx);
    BN_div(lambda, nullptr, phi, g, ctx);
    BIGNUM* sum = BN_new();
    BIGNUM* diff = BN_new();
    BN_add(sum, p, q);
    BN_sub(diff, q, p);

    // Assumptions of C.2, checked with the file's p and q
    BIGNUM* bound = BN_new();
    BN_set_bit(tmp, 16);
    BN_set_bit(tmp2, 256);
    bool e_ok = BN_cmp(e, tmp) > 0 && BN_cmp(e, tmp2) < 0 && BN_is_odd(e);
    BN_mod_mul(tmp, d, e, lambda, ctx);
    std::printf("n: %d bits, e = %s, d: %d bits, gcd(p - 1, q - 1) = %s\n", BN_num_bits(n),
                BN_bn2dec(e), BN_num_bits(d), BN_bn2dec(g));
    std::printf("assumptions: nBits >= 2048: %s, 2^16 < e < 2^256 odd: %s, d < lambda: %s, "
                "de = 1 mod lambda: %s\n",
                yes_no(BN_num_bits(n) >= 2048), yes_no(e_ok), yes_no(BN_cmp(d, lambda) < 0),
                yes_no(BN_is_one(tmp)));
    BN_mod_inverse(tmp, e, phi, ctx);
    std::printf("e^-1 mod phi == d: %s\n", yes_no(BN_cmp(tmp, d) == 0));

    // C.2 steps 1 to 5
    BIGNUM* k = BN_new();
    BIGNUM* n1 = BN_new();
    BIGNUM* gg = BN_new();
    BIGNUM* a = BN_new();
    BIGNUM* m = BN_new();
    BIGNUM* r = BN_new();
    BIGNUM* b = BN_new();
    BIGNUM* rem = BN_new();
    BIGNUM* disc = BN_new();
    BIGNUM* u = BN_new();
    BN_mul(k, d, e, ctx);
    BN_sub(k, k, BN_value_one());
    BN_sub(n1, n, BN_value_one());
    BN_gcd(gg, n1, k, ctx);
    BN_mul(a, k, gg, ctx);
    std::printf("step 1: de - 1: %d bits, GCD(n - 1, de - 1) = %s, a: %d bits\n", BN_num_bits(k),
                BN_bn2dec(gg), BN_num_bits(a));
    BN_div(m, r, a, n, ctx);
    std::printf("step 2: m = floor(a / n) = %s, r: %d bits\n", BN_bn2dec(m), BN_num_bits(r));
    BN_sub(b, n, r);
    BN_add(tmp, m, BN_value_one());
    BN_div(b, rem, b, tmp, ctx);
    BN_add(b, b, BN_value_one());
    std::printf("step 3: (n - r) mod (m + 1) = %s, b: %d bits, b == p + q: %s\n", BN_bn2dec(rem),
                BN_num_bits(b), yes_no(BN_cmp(b, sum) == 0));
    BN_sqr(disc, b, ctx);
    BN_lshift(tmp, n, 2);
    BN_sub(disc, disc, tmp);
    isqrt(u, disc, nullptr);
    BN_sqr(tmp, u, ctx);
    std::printf("step 4: b^2 - 4n: %d bits, Upsilon: %d bits, Upsilon^2 == b^2 - 4n: %s, "
                "Upsilon == q - p: %s\n",
                BN_num_bits(disc), BN_num_bits(u), yes_no(BN_cmp(tmp, disc) == 0),
                yes_no(BN_cmp(u, diff) == 0));
    BN_add(tmp, b, u);
    BN_rshift1(tmp, tmp);
    BN_sub(tmp2, b, u);
    BN_rshift1(tmp2, tmp2);
    std::printf("step 5: (b + Upsilon) / 2 == q: %s, (b - Upsilon) / 2 == p: %s\n",
                yes_no(BN_cmp(tmp, q) == 0), yes_no(BN_cmp(tmp2, p) == 0));

    // Why step 3 gives p + q: a = mu phi, so a = mu n - mu(p + q - 1)
    BN_div(tmp, rem, a, phi, ctx);
    BN_sub(tmp2, sum, BN_value_one());
    BN_mul(tmp2, tmp2, tmp, ctx);
    BN_add(m, m, BN_value_one());
    std::printf("why: a = mu phi with mu = %s (remainder %s), m + 1 == mu: %s, "
                "mu(p + q - 1): %d bits < n\n",
                BN_bn2dec(tmp), BN_bn2dec(rem), yes_no(BN_cmp(m, tmp) == 0), BN_num_bits(tmp2));
    BN_set_bit(bound, BN_num_bits(n) / 2 - 100);
    std::printf("|p - q|: %d bits, > 2^(nBits/2 - 100): %s\n", BN_num_bits(diff),
                yes_no(BN_cmp(diff, bound) > 0));

    // Quadratic from phi: p + q = n - phi + 1
    std::string trace;
    BN_sub(b, n, phi);
    BN_add(b, b, BN_value_one());
    BN_sqr(disc, b, ctx);
    BN_lshift(tmp, n, 2);
    BN_sub(disc, disc, tmp);
    isqrt(u, disc, &trace);
    BN_sqr(tmp, u, ctx);
    BN_sub(tmp2, b, u);
    BN_rshift1(tmp2, tmp2);
    std::printf("phi: b = n - phi + 1 == p + q: %s, b^2 - 4n square: %s, (b - root) / 2 == p: %s\n",
                yes_no(BN_cmp(b, sum) == 0), yes_no(BN_cmp(tmp, disc) == 0),
                yes_no(BN_cmp(tmp2, p) == 0));
    std::printf("newton: bits of x - root after each step:%s\n", trace.c_str());

    // The same quadratic fed with lambda, then with 2 lambda (phi = g lambda, g = 2)
    for (int c = 1; c <= 2; c++) {
        BN_copy(tmp2, lambda);
        BN_mul_word(tmp2, c);
        BN_sub(b, n, tmp2);
        BN_add(b, b, BN_value_one());
        BN_sqr(disc, b, ctx);
        BN_lshift(tmp, n, 2);
        BN_sub(disc, disc, tmp);
        isqrt(u, disc, nullptr);
        BN_sqr(tmp, u, ctx);
        BN_sub(rem, disc, tmp);
        std::printf("%d lambda: b: %d bits, b == p + q: %s, b^2 - 4n = %s (%d bits), "
                    "minus root^2: %d bits\n",
                    c, BN_num_bits(b), yes_no(BN_cmp(b, sum) == 0), head_tail(disc).c_str(),
                    BN_num_bits(disc), BN_num_bits(rem));
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra expose_c2.cpp -o expose_c2 -lcrypto && ./expose_c2
# -> n: 2048 bits, e = 65537, d: 2046 bits, gcd(p - 1, q - 1) = 2
# -> assumptions: nBits >= 2048: yes, 2^16 < e < 2^256 odd: yes, d < lambda: yes, de = 1 mod lambda: yes
# -> e^-1 mod phi == d: yes
# -> step 1: de - 1: 2062 bits, GCD(n - 1, de - 1) = 2, a: 2063 bits
# -> step 2: m = floor(a / n) = 30885, r: 2048 bits
# -> step 3: (n - r) mod (m + 1) = 0, b: 1025 bits, b == p + q: yes
# -> step 4: b^2 - 4n: 2043 bits, Upsilon: 1022 bits, Upsilon^2 == b^2 - 4n: yes, Upsilon == q - p: yes
# -> step 5: (b + Upsilon) / 2 == q: yes, (b - Upsilon) / 2 == p: yes
# -> why: a = mu phi with mu = 30886 (remainder 0), m + 1 == mu: yes, mu(p + q - 1): 1040 bits < n
# -> |p - q|: 1022 bits, > 2^(nBits/2 - 100): yes
# -> phi: b = n - phi + 1 == p + q: yes, b^2 - 4n square: yes, (b - root) / 2 == p: yes
# -> newton: bits of x - root after each step: 1021 1018 1013 1003 982 942 861 699 374 0
# -> 1 lambda: b: 2047 bits, b == p + q: no, b^2 - 4n = 0x1EF676BCD439...7BBF08C1FB84 (4093 bits), minus root^2: 1027 bits
# -> 2 lambda: b: 1025 bits, b == p + q: yes, b^2 - 4n = 0x07F78F7DF728...22D377311B84 (2043 bits), minus root^2: 0 bits
```

</details>

- Dòng đầu: $d$ dài 2046 bit và $\gamma = \gcd(p - 1, q - 1) = 2$, nên $\lambda(n) = \varphi(n)/2$. Dòng `assumptions` cho thấy khóa mẫu thỏa mọi giả định của C.2.
- `step 1`: $de - 1$ dài 2062 bit, tức 2046 bit của $d$ cộng 17 bit của $e$. $\gcd(n - 1, de - 1) = 2$, nên $a$ dài 2063 bit.
- `step 2` và `step 3`: $m = 30885$, phép chia ở bước 3 không dư, và $b$ dài 1025 bit, đúng bằng $p + q$.
- `step 4`: $b^{2} - 4n = (q - p)^{2}$ dài 2043 bit, căn của nó $\Upsilon$ dài 1022 bit và bằng $q - p$. C.2 gọi thừa số lớn hơn là $p$, ngược với nhãn trong file, nên ở đây $\Upsilon = q - p$. `step 5` ra đúng hai thừa số của file.
- `why`: $a = \mu\varphi(n)$ với $\mu = 30886$, không dư. $\mu(p + q - 1)$ chỉ dài 1040 bit, nhỏ hơn $n$, nên $m + 1 = \mu$.
- `phi: ...`: phương trình của $\varphi(n)$ cho đúng $p + q$ và một số chính phương, như [public-key.md](../public-key/public-key.md) mục 11.1 làm trên khóa nhỏ.
- `newton`: số bit của sai số sau mỗi bước Newton. Điểm xuất phát là lũy thừa của 2 ngay trên căn, nên sai số đầu dài 1021 bit. Sai số giảm chậm lúc đầu (1021, 1018, 1013), rồi số bit mất đi gần gấp đôi mỗi bước (982, 942, 861, 699, 374, 0), vì Newton hội tụ bậc hai. Chín bước tới căn, bước thứ mười thấy không giảm nữa thì dừng.
- `1 lambda`: $b = n - \lambda(n) + 1$ dài 2047 bit, không phải 1025, và $b^{2} - 4n$ trừ đi bình phương căn nguyên của nó còn dư 1027 bit, tức không phải số chính phương. Phương trình không có nghiệm nguyên.
- `2 lambda`: với khóa này $2\lambda(n) = \varphi(n)$, nên phương trình đúng trở lại. Kẻ có $\lambda(n)$ cũng có thể thử $\varphi(n) = \gamma \cdot \lambda(n)$ với vài giá trị nhỏ của $\gamma$, vì $\gamma = \gcd(p - 1, q - 1)$ thường nhỏ (mục 4.3).

Phụ lục C.1 là thuật toán xác suất, dựa trên Fact 1 của Boneh (1999). Nó gần với Miller-Rabin ở mục 2.3:

1. Viết $de - 1 = 2^{t} \cdot r$ với $r$ lẻ.
2. Lấy $g$ ngẫu nhiên trong $[0, n - 1]$ và tính $y = g^{r} \bmod n$. Nếu $y = 1$ hay $y = n - 1$ thì thử $g$ khác.
3. Bình phương $y$ tối đa $t$ lần. Nếu gặp $x = y^{2} \equiv 1$ mà $y \ne \pm 1$, thì $y$ là một căn bậc hai không tầm thường của 1, và $\gcd(y - 1, n)$ là một thừa số. Nếu gặp $x = n - 1$ thì thử $g$ khác.
4. Sau 100 lần $g$ mà chưa ra thì báo lỗi.

Ghi chú 1 của C.1 nói mỗi $g$ thành công với xác suất ít nhất 1/2, nên trung bình không quá hai lần thử. Thuật toán chỉ dùng tính chất $g^{de - 1} \equiv 1 \pmod{n}$, đúng với mọi bội của $\lambda(n)$. Vì vậy $\lambda(n)$ hay $\varphi(n)$ cũng đưa thẳng vào C.1 được, không cần $d$.

Xác suất thành công của một $g$ chỉ phụ thuộc vào $v_2(p - 1)$ và $v_2(q - 1)$, số mũ của lũy thừa 2 lớn nhất chia hết $p - 1$ và $q - 1$. Gọi $L_p$ là số lần bình phương ít nhất đưa $y = g^{r} \bmod n$ về 1 modulo $p$, và $L_q$ là số đó modulo $q$. Lý do đi qua bốn bước:

1. **Hai nửa độc lập.** $g$ đều trên $[0, n - 1]$, nên theo CRT, $g \bmod p$ và $g \bmod q$ độc lập và đều. Các $g$ chia hết cho $p$ hay $q$ hiếm tới mức bỏ qua được.
2. **$g^{r} \bmod p$ đều trên một nhóm con.** Bội $2^{t} r$ đưa vào C.1, dù là $de - 1$, $\lambda(n)$ hay $\varphi(n)$, là bội của $\lambda(n)$, nên cũng là bội của $p - 1$. Vậy phần lẻ của $p - 1$ chia hết $r$, và $t \ge v_2(p - 1)$. Nhóm nhân modulo $p$ là nhóm cyclic cấp $p - 1$. Lũy thừa bậc $r$ xóa phần của $g$ ứng với phần lẻ của $p - 1$. Trên nhóm con cấp $2^{v_2(p - 1)}$, nó là một song ánh, vì $r$ lẻ. Vậy $g^{r} \bmod p$ phân bố đều trên nhóm con đó.
3. **Phân phối của $L_p$.** Nhóm con đó cũng cyclic. Với $1 \le i \le v_2(p - 1)$, nó có đúng $2^{i - 1}$ phần tử bậc $2^{i}$, và một phần tử bậc 1. Phần tử bậc $2^{i}$ cần đúng $i$ lần bình phương để về 1. Vậy $P(L_p = 0) = 2^{-v_2(p - 1)}$ và $P(L_p = i) = 2^{i - 1 - v_2(p - 1)}$. $L_q$ có phân phối tương tự theo $v_2(q - 1)$, và độc lập với $L_p$.
4. **Thành công hay thất bại.** Xét dãy $y, y^{2}, y^{4}, \ldots$ modulo $n$ ở bước 2 và 3 của C.1. Số đứng ngay trước số 1 đầu tiên của dãy là một căn bậc hai của 1. Modulo $p$, nó là 1 nếu dãy đã về 1 modulo $p$ từ trước, và là $-1$ nếu chưa, vì $-1$ là phần tử duy nhất bậc 2 modulo $p$. Modulo $q$ cũng vậy.
   - $L_p = L_q = 0$: $y = 1$ ngay ở bước 2, nên C.1 thử $g$ khác.
   - $L_p = L_q \ge 1$: số đó là $-1$ modulo cả $p$ lẫn $q$, tức $n - 1$. Đó là $y = n - 1$ ở bước 2 khi $L_p = L_q = 1$, hay $x = n - 1$ ở bước 3 khi lớn hơn. C.1 thử $g$ khác.
   - $L_p < L_q$: số đó là 1 modulo $p$ nhưng $-1$ modulo $q$. Nó là một căn bậc hai không tầm thường của 1, và $\gcd(y - 1, n) = p$. Ngược lại, $L_q < L_p$ cho $q$. Vậy $\gcd$ trả thừa số mà dãy về 1 modulo nó sớm hơn.

Vậy $g$ thất bại khi và chỉ khi $L_p = L_q$. Số lần bình phương mỗi lần dựng lại cũng suy ra từ bốn bước đó. Một $g$ thành công dừng sau $\max(L_p, L_q)$ lần bình phương. Một $g$ thất bại với $L_p = L_q \ge 2$ dừng sau $L_p - 1$ lần, còn khi $L_p = L_q \le 1$ thì không bình phương lần nào. Số $g$ trung bình mỗi lần dựng lại là nghịch đảo của xác suất thành công. Vậy số lần bình phương trung bình mỗi lần dựng lại bằng số lần bình phương trung bình của một $g$, chia cho xác suất thành công. Hàm `predict` của chương trình tính đúng các tổng đó theo phân phối ở bước 3. Ở khóa mẫu, $v_2(p - 1) = 7$ và $v_2(q - 1) = 1$, nên $L_q \le 1$. Mọi $g$ có $L_p \ge 2$ vì vậy thành công sau đúng $L_p$ lần bình phương, và giá trị dự đoán gần bằng trung bình của $L_p$.

Chương trình dưới đây dự đoán các giá trị đó, rồi chạy C.1 10000 lần cho mỗi bội: $de - 1$, $\lambda(n)$ và $\varphi(n)$. Trong Output, nhãn `m = ...` là bội đưa vào C.1, không phải thương $m$ của C.2. Cuối cùng nó lặp lại với một khóa mới có $p \equiv q \equiv 3 \pmod{4}$, tức $v_2(p - 1) = v_2(q - 1) = 1$:

<details>
<summary>Code</summary>

```cpp
// SP 800-56B Rev. 2 Appendix C.1 run many times: how many random g it needs,
// how each g ends, and the prediction from v2(p - 1) and v2(q - 1). Runs on
// the example key with m = de - 1, lambda and phi, then on a fresh key with
// p = q = 3 mod 4. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra expose_c1.cpp -o expose_c1 -lcrypto && ./expose_c1
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

static BN_CTX* ctx;

// How the g values of all trials ended, and the work they did
struct stats {
    long g_hist[5] = {0};  // trials that needed 1, 2, 3, 4, 5 or more g
    long y_one = 0;        // step 3c, y = 1
    long y_minus = 0;      // step 3c, y = n - 1
    long x_minus = 0;      // step 3d.iii, x = n - 1
    long found = 0;        // step 5 reached
    long sqr = 0;          // squarings in steps 3d.i and 3e
    long got_p = 0, got_q = 0;
};

// SP 800-56B Rev. 2 Appendix C.1 with m given; returns the number of g used,
// 0 if no factor was found
static int c1_factor(const BIGNUM* n, const BIGNUM* m, BIGNUM* f, stats& st) {
    if (BN_is_odd(m))
        return 0;
    BN_CTX_start(ctx);
    BIGNUM* r = BN_CTX_get(ctx);
    BIGNUM* n1 = BN_CTX_get(ctx);
    BIGNUM* g = BN_CTX_get(ctx);
    BIGNUM* y = BN_CTX_get(ctx);
    BIGNUM* x = BN_CTX_get(ctx);
    BN_copy(r, m);
    int t = 0;
    while (!BN_is_odd(r)) {
        BN_rshift1(r, r);
        t++;
    }
    BN_sub(n1, n, BN_value_one());
    int used = 0;
    bool found = false;
    for (int i = 1; i <= 100 && !found; i++) {
        used = i;
        BN_rand_range(g, n);
        BN_mod_exp(y, g, r, n, ctx);
        if (BN_is_one(y)) {
            st.y_one++;
            continue;
        }
        if (BN_cmp(y, n1) == 0) {
            st.y_minus++;
            continue;
        }
        bool next_g = false;
        for (int j = 1; j <= t - 1 && !found && !next_g; j++) {
            BN_mod_sqr(x, y, n, ctx);
            st.sqr++;
            if (BN_is_one(x))
                found = true;
            else if (BN_cmp(x, n1) == 0)
                next_g = true;
            else
                BN_copy(y, x);
        }
        if (next_g) {
            st.x_minus++;
            continue;
        }
        if (!found) {
            BN_mod_sqr(x, y, n, ctx);
            st.sqr++;
            found = BN_is_one(x);
        }
    }
    if (found) {
        st.found++;
        BN_sub(y, y, BN_value_one());
        BN_gcd(f, y, n, ctx);
    }
    BN_CTX_end(ctx);
    return found ? used : 0;
}

static int v2(const BIGNUM* a) {
    int s = 0;
    while (!BN_is_bit_set(a, s))
        s++;
    return s;
}

// P(v2 of the order of g^r is l) for g uniform in Z_p^*, s = v2(p - 1)
static double level_prob(int l, int s) {
    if (l > s)
        return 0;
    if (l == 0)
        return std::ldexp(1.0, -s);
    return std::ldexp(1.0, l - 1 - s);
}

// One g succeeds when g^r reaches 1 mod p and mod q at different levels; the
// gcd then gives the prime that reaches 1 first. Returns P(success) and sets
// squarings per rebuild (squarings per g times g per rebuild) and P(gcd = p).
static double predict(int sp, int sq, double* sqr_per_rebuild, double* p_share) {
    double success = 0, sqr_per_g = 0, to_p = 0;
    for (int lp = 0; lp <= sp; lp++) {
        for (int lq = 0; lq <= sq; lq++) {
            double w = level_prob(lp, sp) * level_prob(lq, sq);
            int top = std::max(lp, lq);
            if (lp != lq) {
                success += w;
                if (lp < lq)
                    to_p += w;
                sqr_per_g += w * top;
            } else if (top > 1) {
                sqr_per_g += w * (top - 1);
            }
        }
    }
    *sqr_per_rebuild = sqr_per_g / success;
    *p_share = to_p / success;
    return success;
}

static void run(const char* label, const BIGNUM* n, const BIGNUM* m, const BIGNUM* p,
                const BIGNUM* q, int sp, int sq, int trials) {
    stats st;
    BIGNUM* f = BN_new();
    long bad = 0, g_total = 0;
    for (int i = 0; i < trials; i++) {
        int used = c1_factor(n, m, f, st);
        g_total += used;
        if (used == 0) {
            bad++;
            continue;
        }
        st.g_hist[std::min(used, 5) - 1]++;
        if (BN_cmp(f, p) == 0)
            st.got_p++;
        else if (BN_cmp(f, q) == 0)
            st.got_q++;
        else
            bad++;
    }
    double sqr_pred = 0, p_share = 0;
    double ps = predict(sp, sq, &sqr_pred, &p_share);
    int t = v2(m);
    std::printf("%s: %d bits, t = %d, %d trials, %ld failed\n", label, BN_num_bits(m), t, trials,
                bad);
    std::printf("  g needed 1 / 2 / 3 / 4 / 5+: %ld / %ld / %ld / %ld / %ld\n", st.g_hist[0],
                st.g_hist[1], st.g_hist[2], st.g_hist[3], st.g_hist[4]);
    std::printf("  predicted:                   %.1f / %.1f / %.1f / %.1f / %.1f\n",
                trials * ps, trials * (1 - ps) * ps, trials * std::pow(1 - ps, 2) * ps,
                trials * std::pow(1 - ps, 3) * ps, trials * std::pow(1 - ps, 4));
    std::printf("  g per rebuild %.4f (predicted %.4f), squarings per rebuild %.3f (predicted %.3f)\n",
                (double)g_total / trials, 1 / ps, (double)st.sqr / trials, sqr_pred);
    std::printf("  each g: y = 1: %ld, y = n - 1: %ld, x = n - 1: %ld, factor: %ld\n", st.y_one,
                st.y_minus, st.x_minus, st.found);
    std::printf("  factor = p: %ld (predicted %.1f), factor = q: %ld\n", st.got_p, trials * p_share,
                st.got_q);
    BN_free(f);
}

static BIGNUM* get_bn(EVP_PKEY* pkey, const char* name) {
    BIGNUM* v = nullptr;
    EVP_PKEY_get_bn_param(pkey, name, &v);
    return v;
}

int main() {
    ctx = BN_CTX_new();
    const int trials = 10000;
    FILE* in = std::fopen("example/private.pem", "r");
    EVP_PKEY* pkey = PEM_read_PrivateKey(in, nullptr, nullptr, nullptr);
    std::fclose(in);
    BIGNUM* n = get_bn(pkey, OSSL_PKEY_PARAM_RSA_N);
    BIGNUM* e = get_bn(pkey, OSSL_PKEY_PARAM_RSA_E);
    BIGNUM* d = get_bn(pkey, OSSL_PKEY_PARAM_RSA_D);
    BIGNUM* p = get_bn(pkey, OSSL_PKEY_PARAM_RSA_FACTOR1);
    BIGNUM* q = get_bn(pkey, OSSL_PKEY_PARAM_RSA_FACTOR2);

    BIGNUM* p1 = BN_new();
    BIGNUM* q1 = BN_new();
    BIGNUM* g = BN_new();
    BIGNUM* phi = BN_new();
    BIGNUM* lambda = BN_new();
    BIGNUM* m = BN_new();
    BN_sub(p1, p, BN_value_one());
    BN_sub(q1, q, BN_value_one());
    BN_mul(phi, p1, q1, ctx);
    BN_gcd(g, p1, q1, ctx);
    BN_div(lambda, nullptr, phi, g, ctx);
    BN_mul(m, d, e, ctx);
    BN_sub(m, m, BN_value_one());

    int sp = v2(p1), sq = v2(q1);
    double sqr_pred = 0, p_share = 0;
    double ps = predict(sp, sq, &sqr_pred, &p_share);
    std::printf("example key: v2(p - 1) = %d, v2(q - 1) = %d, P(one g factors n) = %.5f\n", sp, sq, ps);
    run("m = de - 1", n, m, p, q, sp, sq, trials);
    run("m = lambda", n, lambda, p, q, sp, sq, trials);
    run("m = phi", n, phi, p, q, sp, sq, trials);

    // Fresh RSA-2048 key with p = q = 3 mod 4, so v2(p - 1) = v2(q - 1) = 1
    BIGNUM* four = BN_new();
    BIGNUM* three = BN_new();
    BN_set_word(four, 4);
    BN_set_word(three, 3);
    BIGNUM* fp1 = BN_new();
    BIGNUM* fq1 = BN_new();
    BIGNUM* fp = BN_new();
    BIGNUM* fq = BN_new();
    BIGNUM* fn = BN_new();
    do {
        BN_generate_prime_ex(fp, 1024, 0, four, three, nullptr);
        BN_generate_prime_ex(fq, 1024, 0, four, three, nullptr);
        BN_sub(fp1, fp, BN_value_one());
        BN_sub(fq1, fq, BN_value_one());
        BN_gcd(g, fp1, e, ctx);
        BN_gcd(m, fq1, e, ctx);
        BN_mul(fn, fp, fq, ctx);
    } while (!BN_is_one(g) || !BN_is_one(m) || BN_cmp(fp, fq) == 0 || BN_num_bits(fn) != 2048);
    if (BN_cmp(fp, fq) > 0)
        BN_swap(fp, fq);
    BN_mul(phi, fp1, fq1, ctx);
    BN_gcd(g, fp1, fq1, ctx);
    BN_div(lambda, nullptr, phi, g, ctx);
    BIGNUM* fd = BN_new();
    BN_mod_inverse(fd, e, lambda, ctx);
    BN_mul(m, fd, e, ctx);
    BN_sub(m, m, BN_value_one());
    sp = v2(fp1);
    sq = v2(fq1);
    ps = predict(sp, sq, &sqr_pred, &p_share);
    std::printf("fresh key, %d bits: v2(p - 1) = %d, v2(q - 1) = %d, P(one g factors n) = %.5f\n",
                BN_num_bits(fn), sp, sq, ps);
    run("m = de - 1", fn, m, fp, fq, sp, sq, trials);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra expose_c1.cpp -o expose_c1 -lcrypto && ./expose_c1
# -> example key: v2(p - 1) = 7, v2(q - 1) = 1, P(one g factors n) = 0.99219
# -> m = de - 1: 2062 bits, t = 8, 10000 trials, 0 failed
# ->   g needed 1 / 2 / 3 / 4 / 5+: 9932 / 68 / 0 / 0 / 0
# ->   predicted:                   9921.9 / 77.5 / 0.6 / 0.0 / 0.0
# ->   g per rebuild 1.0068 (predicted 1.0079), squarings per rebuild 6.072 (predicted 6.055)
# ->   each g: y = 1: 32, y = n - 1: 36, x = n - 1: 0, factor: 10000
# ->   factor = p: 35 (predicted 39.4), factor = q: 9965
# -> m = lambda: 2047 bits, t = 7, 10000 trials, 0 failed
# ->   g needed 1 / 2 / 3 / 4 / 5+: 9925 / 75 / 0 / 0 / 0
# ->   predicted:                   9921.9 / 77.5 / 0.6 / 0.0 / 0.0
# ->   g per rebuild 1.0075 (predicted 1.0079), squarings per rebuild 6.045 (predicted 6.055)
# ->   each g: y = 1: 34, y = n - 1: 41, x = n - 1: 0, factor: 10000
# ->   factor = p: 47 (predicted 39.4), factor = q: 9953
# -> m = phi: 2048 bits, t = 8, 10000 trials, 0 failed
# ->   g needed 1 / 2 / 3 / 4 / 5+: 9924 / 74 / 2 / 0 / 0
# ->   predicted:                   9921.9 / 77.5 / 0.6 / 0.0 / 0.0
# ->   g per rebuild 1.0078 (predicted 1.0079), squarings per rebuild 6.078 (predicted 6.055)
# ->   each g: y = 1: 37, y = n - 1: 41, x = n - 1: 0, factor: 10000
# ->   factor = p: 38 (predicted 39.4), factor = q: 9962
# -> fresh key, 2048 bits: v2(p - 1) = 1, v2(q - 1) = 1, P(one g factors n) = 0.50000
# -> m = de - 1: 2060 bits, t = 2, 10000 trials, 0 failed
# ->   g needed 1 / 2 / 3 / 4 / 5+: 5056 / 2505 / 1259 / 555 / 625
# ->   predicted:                   5000.0 / 2500.0 / 1250.0 / 625.0 / 625.0
# ->   g per rebuild 1.9804 (predicted 2.0000), squarings per rebuild 1.000 (predicted 1.000)
# ->   each g: y = 1: 4801, y = n - 1: 5003, x = n - 1: 0, factor: 10000
# ->   factor = p: 4990 (predicted 5000.0), factor = q: 5010
```

</details>

- `v2(p - 1) = 7, v2(q - 1) = 1, P(one g factors n) = 0.99219`: $L_q$ bằng 0 hay 1, mỗi giá trị với xác suất 1/2. $L_p$ thì bằng 0 hay 1 chỉ với xác suất $2^{-7}$ mỗi giá trị. Vậy $g$ thất bại với xác suất $2^{-7}$, thành công với xác suất $1 - 2^{-7} = 0.99219$.
- `t = 8`, `t = 7`, `t = 8`: $t$ của mọi bội của $\lambda(n)$ ít nhất là $\max(v_2(p - 1), v_2(q - 1)) = 7$, và $\lambda(n)$ có đúng 7.
- `g needed 1 / 2 / 3 ...` so với `predicted` theo phân phối hình học: 9932 / 68 / 0 với $de - 1$, so với dự đoán 9921.9 / 77.5 / 0.6. `0 failed`: cả 10000 lần chạy đều ra thừa số trong giới hạn 100 lần $g$.
- `g per rebuild 1.0068 (predicted 1.0079)`: trung bình của phân phối hình học là $1/P$. Hai lần thử của ghi chú 1 là cận trên. Khóa mẫu chỉ cần khoảng 1.008 lần.
- `squarings per rebuild 6.072 (predicted 6.055)`: giá trị dự đoán theo cách tính ở trên. Ba bội đo được 6.072, 6.045 và 6.078.
- `each g: y = 1: 32, y = n - 1: 36, x = n - 1: 0`: các $g$ thất bại chia đều cho hai trường hợp $L_p = L_q = 0$ và $L_p = L_q = 1$. Trường hợp $x = n - 1$ cần $L_q \ge 2$, không thể xảy ra khi $v_2(q - 1) = 1$.
- `factor = p: 35 (predicted 39.4), factor = q: 9965`: $\gcd(y - 1, n)$ trả thừa số mà dãy về 1 modulo nó sớm hơn (bước 4 ở trên). Hầu như luôn có $L_q \le 1 < L_p$, nên C.1 gần như luôn trả $q$.
- Ba dòng `m = ...` cho cùng phân phối trong sai số lấy mẫu. Dòng `m = lambda` không dùng $d$: $\lambda(n)$ bị lộ đưa thẳng vào C.1.
- `fresh key ... P(one g factors n) = 0.50000`: khi $v_2(p - 1) = v_2(q - 1) = 1$, $L_p$ và $L_q$ trùng nhau với xác suất 1/2, đúng cận của ghi chú 1. Đo được 5056 / 2505 / 1259 / 555 / 625, so với 5000 / 2500 / 1250 / 625 / 625, trung bình 1.9804 lần $g$ so với 2. `squarings per rebuild 1.000`: $g$ thành công khi $L_p$, $L_q$ là 0 và 1 theo một thứ tự nào đó, sau đúng một lần bình phương, còn $g$ thất bại không bình phương lần nào. Khóa mới đổi sau mỗi lần chạy, nên $t$ và các số đếm đổi theo, còn xác suất 1/2 thì không.

### 7.3. Thời gian dựng lại khóa

Chương trình dưới đây gom các cách trên và đo thời gian. Với mỗi số bị lộ, nó dựng lại cả khóa 200 lần, và mỗi lần so từng số với file (`check 200/200`). Nó cũng đếm phép tính của mỗi lần dựng: `exp` là `BN_mod_exp`, `sqr` là `BN_mod_sqr`, `gcd` là `BN_gcd`, `inv` là `BN_mod_inverse`, `newton` là một bước chia của phép căn. Sau đó nó đo 5 lần, mỗi lần một vòng lặp khoảng 0.4 s bằng `std::chrono::steady_clock`, rồi in trung vị và min-max theo µs cho mỗi lần dựng. Khối thứ hai đo riêng từng phép tính cơ bản trên cùng các số. Trường hợp chung thừa số dùng $n_2 = p \cdot q_2$, với $p$ của file và $q_2$ mới, để so được khóa dựng lại với file:

<details>
<summary>Code</summary>

```cpp
// Rebuilds the whole private key of example/private.pem from the public key
// (n, e) plus one leaked value, checks all eight numbers against the file and
// times each rebuild. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra expose_time.cpp -o expose_time -lcrypto && taskset -c 2 ./expose_time
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

static BN_CTX* ctx;

// Counts of the expensive operations done by the rebuild functions
struct op_counts {
    double exp = 0, sqr = 0, gcd = 0, inv = 0, newton = 0;
};
static op_counts ops;

static void mod_exp(BIGNUM* r, const BIGNUM* a, const BIGNUM* x, const BIGNUM* n) {
    ops.exp++;
    BN_mod_exp(r, a, x, n, ctx);
}

static void mod_sqr(BIGNUM* r, const BIGNUM* a, const BIGNUM* n) {
    ops.sqr++;
    BN_mod_sqr(r, a, n, ctx);
}

static void gcd(BIGNUM* r, const BIGNUM* a, const BIGNUM* b) {
    ops.gcd++;
    BN_gcd(r, a, b, ctx);
}

static void mod_inv(BIGNUM* r, const BIGNUM* a, const BIGNUM* m) {
    ops.inv++;
    BN_mod_inverse(r, a, m, ctx);
}

// floor(sqrt(a)) by Newton's method, starting above the root
static void isqrt(BIGNUM* x, const BIGNUM* a) {
    BN_CTX_start(ctx);
    BIGNUM* y = BN_CTX_get(ctx);
    BN_zero(x);
    BN_set_bit(x, (BN_num_bits(a) + 1) / 2);
    for (;;) {
        ops.newton++;
        BN_div(y, nullptr, a, x, ctx);
        BN_add(y, y, x);
        BN_rshift1(y, y);
        if (BN_cmp(y, x) >= 0)
            break;
        BN_copy(x, y);
    }
    BN_CTX_end(ctx);
}

enum { f_n, f_e, f_d, f_p, f_q, f_dp, f_dq, f_qinv, f_count };

struct key8 {
    BIGNUM* v[f_count];
};

static key8 new_key() {
    key8 k;
    for (BIGNUM*& b : k.v)
        b = BN_new();
    return k;
}

// From (n, e) and one prime factor f: q = n / p, lambda, d, dP, dQ, qInv.
// The file stores the smaller prime first, so the rebuilt key does too.
static bool finish(const BIGNUM* n, const BIGNUM* e, const BIGNUM* f, key8& k) {
    BN_CTX_start(ctx);
    BIGNUM* other = BN_CTX_get(ctx);
    BIGNUM* rem = BN_CTX_get(ctx);
    BIGNUM* p1 = BN_CTX_get(ctx);
    BIGNUM* q1 = BN_CTX_get(ctx);
    BIGNUM* g = BN_CTX_get(ctx);
    BIGNUM* lambda = BN_CTX_get(ctx);
    BN_div(other, rem, n, f, ctx);
    bool ok = BN_is_zero(rem) && !BN_is_one(f) && !BN_is_one(other);
    if (ok) {
        if (BN_cmp(f, other) < 0) {
            BN_copy(k.v[f_p], f);
            BN_copy(k.v[f_q], other);
        } else {
            BN_copy(k.v[f_p], other);
            BN_copy(k.v[f_q], f);
        }
        BN_copy(k.v[f_n], n);
        BN_copy(k.v[f_e], e);
        BN_sub(p1, k.v[f_p], BN_value_one());
        BN_sub(q1, k.v[f_q], BN_value_one());
        gcd(g, p1, q1);
        BN_div(lambda, nullptr, p1, g, ctx);
        BN_mul(lambda, lambda, q1, ctx);
        mod_inv(k.v[f_d], e, lambda);
        BN_nnmod(k.v[f_dp], k.v[f_d], p1, ctx);
        BN_nnmod(k.v[f_dq], k.v[f_d], q1, ctx);
        mod_inv(k.v[f_qinv], k.v[f_q], k.v[f_p]);
    }
    BN_CTX_end(ctx);
    return ok;
}

// SP 800-56B Rev. 2 Appendix C.1 for any multiple m of lambda(n)
// (the standard uses m = de - 1). Returns one prime factor in f.
static bool c1_factor(const BIGNUM* n, const BIGNUM* m, BIGNUM* f) {
    if (BN_is_odd(m))
        return false;
    BN_CTX_start(ctx);
    BIGNUM* r = BN_CTX_get(ctx);
    BIGNUM* n1 = BN_CTX_get(ctx);
    BIGNUM* g = BN_CTX_get(ctx);
    BIGNUM* y = BN_CTX_get(ctx);
    BIGNUM* x = BN_CTX_get(ctx);
    BN_copy(r, m);
    int t = 0;
    while (!BN_is_odd(r)) {
        BN_rshift1(r, r);
        t++;
    }
    BN_sub(n1, n, BN_value_one());
    bool found = false;
    for (int i = 1; i <= 100 && !found; i++) {
        BN_rand_range(g, n);
        mod_exp(y, g, r, n);
        if (BN_is_one(y) || BN_cmp(y, n1) == 0)
            continue;
        bool next_g = false;
        for (int j = 1; j <= t - 1 && !found && !next_g; j++) {
            mod_sqr(x, y, n);
            if (BN_is_one(x))
                found = true;
            else if (BN_cmp(x, n1) == 0)
                next_g = true;
            else
                BN_copy(y, x);
        }
        if (next_g)
            continue;
        if (!found) {
            mod_sqr(x, y, n);
            found = BN_is_one(x);
        }
    }
    if (found) {
        BN_sub(y, y, BN_value_one());
        gcd(f, y, n);
    }
    BN_CTX_end(ctx);
    return found;
}

// SP 800-56B Rev. 2 Appendix C.2: p + q from (n, e, d), then the quadratic
static bool c2_factor(const BIGNUM* n, const BIGNUM* e, const BIGNUM* d, BIGNUM* f) {
    BN_CTX_start(ctx);
    BIGNUM* k = BN_CTX_get(ctx);
    BIGNUM* n1 = BN_CTX_get(ctx);
    BIGNUM* g = BN_CTX_get(ctx);
    BIGNUM* a = BN_CTX_get(ctx);
    BIGNUM* m = BN_CTX_get(ctx);
    BIGNUM* r = BN_CTX_get(ctx);
    BIGNUM* b = BN_CTX_get(ctx);
    BIGNUM* rem = BN_CTX_get(ctx);
    BIGNUM* disc = BN_CTX_get(ctx);
    BIGNUM* four_n = BN_CTX_get(ctx);
    BIGNUM* u = BN_CTX_get(ctx);
    BN_mul(k, d, e, ctx);
    BN_sub(k, k, BN_value_one());
    BN_sub(n1, n, BN_value_one());
    gcd(g, n1, k);
    BN_mul(a, k, g, ctx);
    BN_div(m, r, a, n, ctx);
    BN_sub(b, n, r);
    BN_add(m, m, BN_value_one());
    BN_div(b, rem, b, m, ctx);
    BN_add(b, b, BN_value_one());
    BN_sqr(disc, b, ctx);
    BN_lshift(four_n, n, 2);
    bool ok = BN_is_zero(rem) && BN_cmp(disc, four_n) > 0;
    if (ok) {
        BN_sub(disc, disc, four_n);
        isqrt(u, disc);
        BN_sqr(rem, u, ctx);
        ok = BN_cmp(rem, disc) == 0;
        BN_sub(f, b, u);
        BN_rshift1(f, f);
    }
    BN_CTX_end(ctx);
    return ok;
}

static bool from_p(const BIGNUM*, const BIGNUM*, const BIGNUM* p, BIGNUM* f) {
    return BN_copy(f, p) != nullptr;
}

static bool from_d_c1(const BIGNUM* n, const BIGNUM* e, const BIGNUM* d, BIGNUM* f) {
    BN_CTX_start(ctx);
    BIGNUM* m = BN_CTX_get(ctx);
    BN_mul(m, d, e, ctx);
    BN_sub(m, m, BN_value_one());
    bool ok = c1_factor(n, m, f);
    BN_CTX_end(ctx);
    return ok;
}

static bool from_d_c2(const BIGNUM* n, const BIGNUM* e, const BIGNUM* d, BIGNUM* f) {
    return c2_factor(n, e, d, f);
}

static bool from_lambda_c2(const BIGNUM* n, const BIGNUM* e, const BIGNUM* lambda, BIGNUM* f) {
    BN_CTX_start(ctx);
    BIGNUM* d = BN_CTX_get(ctx);
    mod_inv(d, e, lambda);
    bool ok = c2_factor(n, e, d, f);
    BN_CTX_end(ctx);
    return ok;
}

static bool from_lambda_c1(const BIGNUM* n, const BIGNUM*, const BIGNUM* lambda, BIGNUM* f) {
    return c1_factor(n, lambda, f);
}

// p + q = n - phi + 1 and p - q = sqrt((p + q)^2 - 4n)
static bool from_phi(const BIGNUM* n, const BIGNUM*, const BIGNUM* phi, BIGNUM* f) {
    BN_CTX_start(ctx);
    BIGNUM* b = BN_CTX_get(ctx);
    BIGNUM* disc = BN_CTX_get(ctx);
    BIGNUM* u = BN_CTX_get(ctx);
    BIGNUM* sq = BN_CTX_get(ctx);
    BN_sub(b, n, phi);
    BN_add(b, b, BN_value_one());
    BN_sqr(disc, b, ctx);
    BN_lshift(sq, n, 2);
    BN_sub(disc, disc, sq);
    isqrt(u, disc);
    BN_sqr(sq, u, ctx);
    bool ok = BN_cmp(sq, disc) == 0;
    BN_sub(f, b, u);
    BN_rshift1(f, f);
    BN_CTX_end(ctx);
    return ok;
}

// x = 2^(e * dX) mod n is 2 modulo the prime that dX belongs to
static bool from_crt_exp(const BIGNUM* n, const BIGNUM* e, const BIGNUM* dx, BIGNUM* f) {
    BN_CTX_start(ctx);
    BIGNUM* a = BN_CTX_get(ctx);
    BIGNUM* x = BN_CTX_get(ctx);
    BIGNUM* ex = BN_CTX_get(ctx);
    BN_set_word(a, 2);
    BN_mul(ex, e, dx, ctx);
    mod_exp(x, a, ex, n);
    BN_sub(x, x, a);
    gcd(f, x, n);
    bool ok = !BN_is_one(f) && BN_cmp(f, n) != 0;
    BN_CTX_end(ctx);
    return ok;
}

// Another modulus n2 that shares one prime with n
static bool from_shared(const BIGNUM* n, const BIGNUM*, const BIGNUM* n2, BIGNUM* f) {
    gcd(f, n, n2);
    return !BN_is_one(f) && BN_cmp(f, n) != 0;
}

using rebuild_fn = bool (*)(const BIGNUM*, const BIGNUM*, const BIGNUM*, BIGNUM*);

struct method {
    const char* leak;
    const char* how;
    rebuild_fn fn;
    const BIGNUM* value;
};

static bool rebuild(const method& m, const key8& file, key8& out, BIGNUM* f) {
    return m.fn(file.v[f_n], file.v[f_e], m.value, f) && finish(file.v[f_n], file.v[f_e], f, out);
}

static int matches(const key8& a, const key8& b) {
    int same = 0;
    for (int i = 0; i < f_count; i++)
        same += BN_cmp(a.v[i], b.v[i]) == 0;
    return same;
}

static double now_us() {
    using namespace std::chrono;
    return duration<double, std::micro>(steady_clock::now().time_since_epoch()).count();
}

struct timing {
    double median, lo, hi;
};

static double worst_spread = 0;  // largest (max - min) / median over all rows

// 5 runs of a loop sized to take about 0.4 s each; time per call in microseconds
static timing time_calls(const std::function<void()>& call) {
    const int runs = 5;
    long reps = 0;
    double t0 = now_us();
    while (now_us() - t0 < 50000) {
        call();
        reps++;
    }
    long loop = std::max(1L, (long)(reps * 400000.0 / (now_us() - t0)));
    std::vector<double> per;
    for (int run = 0; run < runs; run++) {
        double start = now_us();
        for (long i = 0; i < loop; i++)
            call();
        per.push_back((now_us() - start) / loop);
    }
    std::sort(per.begin(), per.end());
    worst_spread = std::max(worst_spread, (per.back() - per.front()) / per[runs / 2]);
    return {per[runs / 2], per.front(), per.back()};
}

static std::string fmt_us(double us) {
    char buf[32];
    if (us >= 100)
        std::snprintf(buf, sizeof buf, "%.0f", us);
    else
        std::snprintf(buf, sizeof buf, "%.1f", us);
    return buf;
}

static std::string fmt_ops(const op_counts& c) {
    std::string s;
    const char* labels[5] = {"exp", "sqr", "gcd", "inv", "newton"};
    double vals[5] = {c.exp, c.sqr, c.gcd, c.inv, c.newton};
    for (int i = 0; i < 5; i++) {
        if (vals[i] == 0)
            continue;
        char buf[32];
        double whole = (double)(long)vals[i];
        if (vals[i] == whole)
            std::snprintf(buf, sizeof buf, "%s%.0f %s", s.empty() ? "" : ", ", vals[i], labels[i]);
        else
            std::snprintf(buf, sizeof buf, "%s%.3f %s", s.empty() ? "" : ", ", vals[i], labels[i]);
        s += buf;
    }
    return s;
}

static BIGNUM* get_bn(EVP_PKEY* pkey, const char* name) {
    BIGNUM* v = nullptr;
    EVP_PKEY_get_bn_param(pkey, name, &v);
    return v;
}

int main() {
    ctx = BN_CTX_new();
    FILE* fp = std::fopen("example/private.pem", "r");
    EVP_PKEY* pkey = PEM_read_PrivateKey(fp, nullptr, nullptr, nullptr);
    std::fclose(fp);
    key8 file;
    const char* params[f_count] = {OSSL_PKEY_PARAM_RSA_N,         OSSL_PKEY_PARAM_RSA_E,
                                   OSSL_PKEY_PARAM_RSA_D,         OSSL_PKEY_PARAM_RSA_FACTOR1,
                                   OSSL_PKEY_PARAM_RSA_FACTOR2,   OSSL_PKEY_PARAM_RSA_EXPONENT1,
                                   OSSL_PKEY_PARAM_RSA_EXPONENT2, OSSL_PKEY_PARAM_RSA_COEFFICIENT1};
    for (int i = 0; i < f_count; i++)
        file.v[i] = get_bn(pkey, params[i]);

    // Leaked values, computed from the file once; the rebuilds never see the file
    BIGNUM* p1 = BN_new();
    BIGNUM* q1 = BN_new();
    BIGNUM* g = BN_new();
    BIGNUM* phi = BN_new();
    BIGNUM* lambda = BN_new();
    BIGNUM* q2 = BN_new();
    BIGNUM* n2 = BN_new();
    BN_sub(p1, file.v[f_p], BN_value_one());
    BN_sub(q1, file.v[f_q], BN_value_one());
    BN_mul(phi, p1, q1, ctx);
    BN_gcd(g, p1, q1, ctx);
    BN_div(lambda, nullptr, phi, g, ctx);
    // A second RSA-2048 modulus that reuses the file's p with a fresh 1024-bit prime
    BN_generate_prime_ex(q2, 1024, 0, nullptr, nullptr, nullptr);
    BN_mul(n2, file.v[f_p], q2, ctx);

    std::vector<method> methods = {
        {"p", "q = n / p", from_p, file.v[f_p]},
        {"d", "C.1, m = de - 1", from_d_c1, file.v[f_d]},
        {"d", "C.2", from_d_c2, file.v[f_d]},
        {"lambda", "d = e^-1 mod lambda, C.2", from_lambda_c2, lambda},
        {"lambda", "C.1, m = lambda", from_lambda_c1, lambda},
        {"phi", "quadratic", from_phi, phi},
        {"dP", "gcd(2^(e dP) - 2, n)", from_crt_exp, file.v[f_dp]},
        {"dQ", "gcd(2^(e dQ) - 2, n)", from_crt_exp, file.v[f_dq]},
        {"n2 = p q2", "gcd(n, n2)", from_shared, n2},
    };

    const int checks = 200;
    std::printf("RSA-%d, e = %s, n2 = %d bits; %d checked rebuilds and 5 timed runs per row\n",
                BN_num_bits(file.v[f_n]), BN_bn2dec(file.v[f_e]), BN_num_bits(n2), checks);
    std::printf("%-10s %-26s %8s %7s %-11s %s\n", "leaked", "method", "check", "median", "min-max",
                "ops per rebuild");
    key8 out = new_key();
    BIGNUM* f = BN_new();
    for (const method& m : methods) {
        // Every rebuild of the check pass must give all eight numbers of the file;
        // the same pass counts the operations
        ops = op_counts();
        int good = 0;
        for (int i = 0; i < checks; i++)
            good += rebuild(m, file, out, f) && matches(out, file) == f_count;
        op_counts avg = {ops.exp / checks, ops.sqr / checks, ops.gcd / checks,
                         ops.inv / checks, ops.newton / checks};
        timing t = time_calls([&] { rebuild(m, file, out, f); });
        std::string range = fmt_us(t.lo) + "-" + fmt_us(t.hi);
        char check[16];
        std::snprintf(check, sizeof check, "%d/%d", good, checks);
        std::printf("%-10s %-26s %8s %7s %-11s %s\n", m.leak, m.how, check,
                    fmt_us(t.median).c_str(), range.c_str(), fmt_ops(avg).c_str());
    }
    std::printf("(n, e) only: factoring n, not measured\n");

    // Cost of each primitive on the same numbers
    BIGNUM* r = BN_new();
    BIGNUM* x = BN_new();
    BIGNUM* m = BN_new();
    BN_mul(m, file.v[f_d], file.v[f_e], ctx);
    BN_sub(m, m, BN_value_one());
    int t2 = 0;
    while (!BN_is_bit_set(m, t2))
        t2++;
    BN_rshift(m, m, t2);
    BN_rand_range(x, file.v[f_n]);
    BIGNUM* edp = BN_new();
    BN_mul(edp, file.v[f_e], file.v[f_dp], ctx);
    BIGNUM* two = BN_new();
    BN_set_word(two, 2);
    struct prim {
        const char* name;
        std::function<void()> call;
    };
    char exp_r[64], exp_dp[64];
    std::snprintf(exp_r, sizeof exp_r, "exp, %d-bit exponent r of C.1", BN_num_bits(m));
    std::snprintf(exp_dp, sizeof exp_dp, "exp, %d-bit exponent e dP", BN_num_bits(edp));
    std::vector<prim> prims = {
        {exp_r, [&] { BN_mod_exp(r, x, m, file.v[f_n], ctx); }},
        {exp_dp, [&] { BN_mod_exp(r, two, edp, file.v[f_n], ctx); }},
        {"sqr mod n", [&] { BN_mod_sqr(r, x, file.v[f_n], ctx); }},
        {"gcd(n, n2), 2048 bits", [&] { BN_gcd(r, file.v[f_n], n2, ctx); }},
        {"gcd(p - 1, q - 1), 1024 bits", [&] { BN_gcd(r, p1, q1, ctx); }},
        {"inv, e^-1 mod lambda", [&] { BN_mod_inverse(r, file.v[f_e], lambda, ctx); }},
        {"inv, q^-1 mod p", [&] { BN_mod_inverse(r, file.v[f_q], file.v[f_p], ctx); }},
        {"newton step, 2048 / 1024 bits", [&] { BN_div(r, nullptr, n2, file.v[f_p], ctx); }},
    };
    std::printf("primitive (modulus n, 2048 bits)       median  min-max\n");
    for (const prim& pr : prims) {
        timing t = time_calls(pr.call);
        std::string range = fmt_us(t.lo) + "-" + fmt_us(t.hi);
        std::printf("%-38s %6s  %s\n", pr.name, fmt_us(t.median).c_str(), range.c_str());
    }
    std::printf("times in microseconds per call; largest (max - min) / median: %.1f%%\n",
                worst_spread * 100);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra expose_time.cpp -o expose_time -lcrypto && taskset -c 2 ./expose_time
# -> RSA-2048, e = 65537, n2 = 2048 bits; 200 checked rebuilds and 5 timed runs per row
# -> leaked     method                        check  median min-max     ops per rebuild
# -> p          q = n / p                   200/200     161 161-162     1 gcd, 2 inv
# -> d          C.1, m = de - 1             200/200    1999 1986-2017   1 exp, 5.985 sqr, 2 gcd, 2 inv
# -> d          C.2                         200/200     593 590-595     2 gcd, 2 inv, 10 newton
# -> lambda     d = e^-1 mod lambda, C.2    200/200     593 593-601     2 gcd, 3 inv, 10 newton
# -> lambda     C.1, m = lambda             200/200    2010 2007-2023   1 exp, 6.175 sqr, 2 gcd, 2 inv
# -> phi        quadratic                   200/200     171 170-171     1 gcd, 2 inv, 10 newton
# -> dP         gcd(2^(e dP) - 2, n)        200/200    1206 1205-1208   1 exp, 2 gcd, 2 inv
# -> dQ         gcd(2^(e dQ) - 2, n)        200/200    1216 1206-1216   1 exp, 2 gcd, 2 inv
# -> n2 = p q2  gcd(n, n2)                  200/200     596 593-600     2 gcd, 2 inv
# -> (n, e) only: factoring n, not measured
# -> primitive (modulus n, 2048 bits)       median  min-max
# -> exp, 2054-bit exponent r of C.1          1430  1425-1436
# -> exp, 1038-bit exponent e dP               625  622-625
# -> sqr mod n                                 2.0  2.0-2.0
# -> gcd(n, n2), 2048 bits                     423  420-423
# -> gcd(p - 1, q - 1), 1024 bits              115  115-115
# -> inv, e^-1 mod lambda                      1.3  1.3-1.3
# -> inv, q^-1 mod p                          45.1  45.0-45.5
# -> newton step, 2048 / 1024 bits             0.5  0.5-0.5
# -> times in microseconds per call; largest (max - min) / median: 1.5%
```

</details>

Các dòng, theo µs cho mỗi lần dựng lại cả khóa:

- `p ... 161`: chỉ có bước `finish`. Phần lớn là một phép $\gcd(p - 1, q - 1)$ trên 1024 bit (115) và $q^{-1} \bmod p$ (45.1). Mọi dòng khác đều chứa 161 µs này.
- `d, C.2 ... 593`: không có phép mũ nào. Phép $\gcd(n - 1, de - 1)$ là một phép $\gcd$ cỡ 2048 bit. Một phép như vậy tốn 423 µs, đo ở dòng `gcd(n, n2), 2048 bits` của khối thứ hai. Nó chiếm phần lớn dòng này, cộng 10 bước Newton (mỗi bước 0.5) và `finish`.
- `d, C.1 ... 1999`: một phép mũ $g^{r}$ (1430), khoảng 6 phép bình phương, một $\gcd(y - 1, n)$ trên 2048 bit, rồi `finish`. Ở lần chạy này, cả 200 lần dựng đều chỉ cần một $g$. Mỗi $g$ thất bại với xác suất $2^{-7}$ (mục 7.2), nên lần chạy khác có thể in `1.005 exp` hay `1.010 exp`: một hay hai lần dựng cần thêm một $g$.
- `lambda`: hai dòng giống hai dòng của $d$. C.2 thêm một phép nghịch đảo 1.3 µs để ra $d$, còn C.1 nhận thẳng $\lambda(n)$.
- `phi ... 171`: không có $\gcd$ 2048 bit, nên gần rẻ như biết $p$.
- `dP ... 1206` và `dQ ... 1216`: một phép mũ cơ số 2 với số mũ 1038 bit (625), một $\gcd$ 2048 bit (423), và `finish`.
- `n2 = p q2 ... 596`: một $\gcd$ 2048 bit và `finish`.
- Khối thứ hai là giá của từng phép. `BN_gcd` của OpenSSL 3.0.2 là thuật toán constant-time, luôn chạy $4 + 3 \cdot \max(\text{bits})$ bước trên cả độ dài số (mục 2.5). Vì vậy một phép $\gcd$ 2048 bit tốn 423 µs, gần bằng một phép mũ 1038 bit.
- `largest (max - min) / median: 1.5%`: độ dao động lớn nhất giữa 5 lần đo trong lần chạy này.

Script dưới đây cộng giá của từng phép theo số lần đếm ở mỗi dòng, rồi so với thời gian đo được:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# expose_sum.sh: adds up the primitive medians of expose_time (microseconds)
# for each row, then prints the ratios quoted in the text. Run:
#   bash expose_sum.sh
# Every constant is a median from the expose_time Output above. First line:
# the primitive rows exp r of C.1, exp e dP, sqr mod n, gcd(n, n2),
# gcd(p - 1, q - 1), inv e^-1 mod lambda, inv q^-1 mod p, newton step.
# Second line: the rows d C.1, d C.2, p, phi, dP and n2 = p q2. The count
# 5.985 is the sqr per rebuild of the d C.1 row.
python3 -c '
exp_r, exp_dp, sqr, gcd2k, gcd1k, inv_e, inv_q, newton = 1430, 625, 2.0, 423, 115, 1.3, 45.1, 0.5
c1, c2, p, phi, dp, n2 = 1999, 593, 161, 171, 1206, 596
fin = gcd1k + inv_e + inv_q
rows = [("p", fin, p), ("d, C.1", 1.0 * exp_r + 5.985 * sqr + gcd2k + fin, c1),
        ("d, C.2", gcd2k + 10 * newton + fin, c2), ("phi", 10 * newton + fin, phi),
        ("dP", exp_dp + gcd2k + fin, dp), ("n2", gcd2k + fin, n2)]
for name, s, m in rows:
    print(f"{name}: sum of primitives {s:.0f}, measured {m}, ratio {m / s:.2f}")
print(f"C.1 / C.2 = {c1 / c2:.2f}, exp / C.1 row = {exp_r / c1:.2f}, squarings / C.1 row = {5.985 * sqr / c1:.3f}")
print(f"gcd 2048 / gcd 1024 = {gcd2k / gcd1k:.2f}, gcd 2048 / C.2 row = {gcd2k / c2:.2f}")
'
```

</details>

<details>
<summary>Output</summary>

```bash
bash expose_sum.sh
# -> p: sum of primitives 161, measured 161, ratio 1.00
# -> d, C.1: sum of primitives 2026, measured 1999, ratio 0.99
# -> d, C.2: sum of primitives 589, measured 593, ratio 1.01
# -> phi: sum of primitives 166, measured 171, ratio 1.03
# -> dP: sum of primitives 1209, measured 1206, ratio 1.00
# -> n2: sum of primitives 584, measured 596, ratio 1.02
# -> C.1 / C.2 = 3.37, exp / C.1 row = 0.72, squarings / C.1 row = 0.006
# -> gcd 2048 / gcd 1024 = 3.68, gcd 2048 / C.2 row = 0.71
```

</details>

Mọi tỉ số nằm trong khoảng 0.99-1.03, nên thời gian của mỗi dòng chỉ là tổng các phép đã đếm. Phần còn lại là các phép nhân, phép chia và lời gọi `BN_rand_range` không được đếm. C.2 nhanh hơn C.1 3.37 lần trên khóa này, vì không cần phép mũ. Phép mũ chiếm 72 % dòng C.1, còn phép $\gcd$ 2048 bit chiếm 71 % dòng C.2.

Bảng tóm tắt, lấy từ Output của `expose_time` ở trên. Thời gian là trung vị và min-max của 5 lần đo, cho một lần dựng lại cả tám số trên RSA-2048, ghim CPU 2:

<div align="center">

| Số bị lộ | Cách tính | Trung vị (µs) | Min-max (µs) | Phép tính chính |
|:---|:---|---:|---:|:---|
| $p$ hay $q$ | $q = n / p$ | 161 | 161-162 | 1 gcd 1024 bit, 2 nghịch đảo |
| $\varphi(n)$ | phương trình bậc hai, căn Newton | 171 | 170-171 | như trên, cộng 10 bước Newton |
| $d$ | SP 800-56B C.2 | 593 | 590-595 | 1 gcd 2048 bit |
| $\lambda(n)$ | $d = e^{-1} \bmod \lambda(n)$, rồi C.2 | 593 | 593-601 | 1 gcd 2048 bit |
| khóa khác chung $p$ | $\gcd(n, n_2)$ | 596 | 593-600 | 1 gcd 2048 bit |
| $d_P$ | $\gcd(2^{e d_P} - 2, n)$ | 1206 | 1205-1208 | 1 phép mũ, 1 gcd 2048 bit |
| $d_Q$ | $\gcd(2^{e d_Q} - 2, n)$ | 1216 | 1206-1216 | 1 phép mũ, 1 gcd 2048 bit |
| $d$ | SP 800-56B C.1 | 1999 | 1986-2017 | 1 phép mũ, 6 bình phương, 1 gcd 2048 bit |
| $\lambda(n)$ | C.1 với bội $\lambda(n)$ | 2010 | 2007-2023 | như trên |
| không gì, chỉ $(n, e)$ | phân tích $n$ | không đo | | [public-key.md](../public-key/public-key.md) mục 11.2 |

</div>

> Trên khóa mẫu, lộ bất kỳ số nào trong bảng trên cũng dựng lại được cả khóa trong khoảng 2 ms. Chỉ có $(n, e)$ thì phải phân tích $n$. Vì vậy mọi số bí mật trong file khóa phải được giữ kín như $d$, kể cả $d_P$ và $d_Q$.

## 8. Blinding

Blinding nhân đầu vào của phép mũ private key với một số ngẫu nhiên, rồi khử số đó khỏi kết quả. Chữ ký không đổi, nhưng phép mũ chạy trên một số mà kẻ tấn công không biết. Vì vậy thời gian của phép mũ không còn gắn với đầu vào mà kẻ tấn công biết hay chọn. OpenSSL bật blinding mặc định cho mọi phép dùng private key, cả ký lẫn giải mã ([rsa_ossl.c L300-L306](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L300-L306), [L419-L425](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L419-L425)). Giá của blinding, tính bằng số phép nhân, ở [public-key.md](../public-key/public-key.md) mục 14.3.

### 8.1. Tấn công thời gian

Tấn công thời gian (timing attack) đo thời gian của phép private key để suy ra khóa. Kocher (1996) chỉ ra rằng đo đủ chính xác thời gian của các phép private key có thể đủ để phân tích modulus RSA. Tấn công cơ bản của ông nhắm vào phép mũ không dùng CRT. Nó cần biết đầu vào, modulus và thời gian của nhiều phép tính, những thứ một kẻ nghe lén thụ động cũng lấy được (mục 2 của bài báo). Với RSA dùng CRT, cách đơn giản nhất ông nêu là chọn đầu vào gần $p$ hay $q$ (mục 7 của bài báo). Ông phác thảo thêm một cách chỉ cần đầu vào biết trước, dựa vào số bước trừ của phép rút gọn theo $p$, và ghi rằng cách đó chỉ làm được trong vài trường hợp.

Brumley và Boneh (2003) làm được việc này qua mạng, với một server dùng OpenSSL 0.9.7. Thời gian giải mã một đầu vào phụ thuộc vào việc đầu vào nằm ngay dưới hay ngay trên một bội của $q$. Có hai nguyên nhân: số lần rút gọn thêm (extra reduction) của phép nhân Montgomery, và việc OpenSSL chọn phép nhân Karatsuba hay phép nhân thường. Họ chọn đầu vào để dò $q$ từng bit, từ bit cao xuống, như một phép tìm nhị phân. Với khoảng một triệu truy vấn, họ lấy được private key RSA 1024 bit trong khoảng hai giờ. Họ tấn công phép giải mã, nhưng OpenSSL 3.0.2 dùng cùng phép mũ CRT cho cả ký lẫn giải mã ([rsa_ossl.c L322](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L322), [L442](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L442)).

Cả hai tấn công cần biết số đi vào phép mũ, và tấn công thứ hai còn cần chọn được nó. Blinding cắt đúng điều kiện đó. Kocher đề xuất blinding ở mục 10 bài báo của ông. OpenSSL bật blinding mặc định sau [advisory ngày 17/3/2003](https://www.openssl.org/news/secadv/20030317.txt). Brumley và Boneh xác nhận bản 0.9.7b, có blinding mặc định, chặn được tấn công của họ. RFC 8017 không nhắc tới blinding, nên đây là biện pháp của phần cài đặt, không phải của chuẩn.

OpenSSL 3.0.2 còn chạy phép mũ với cờ `BN_FLG_CONSTTIME`, ở cả đường CRT lẫn đường dùng $d$ ([rsa_ossl.c L702](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L702), [L746](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L746), [L772](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L772), [L335](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L335)). Cờ này dẫn tới `BN_mod_exp_mont_consttime`, hàm dùng cửa sổ cố định để giảm tối đa sự phụ thuộc vào dữ liệu, nhằm bảo vệ số mũ bí mật ([bn_exp.c L583-L587](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L583-L587)). Hai lớp che hai thứ khác nhau: phép mũ constant-time che số mũ, còn blinding che đầu vào. Note này không đo thời gian ký khi tắt blinding trên OpenSSL 3.0.2, nên không nói được khi đó phần nào của đường ký còn lộ thông tin. Lab ở mục 8.4 chỉ cho thấy chữ ký không đổi. Man page `RSA_blinding_on(3)` của OpenSSL 3.0 vẫn ghi rằng blinding phải được dùng khi kẻ tấn công đo được thời gian ký hay giải mã ([RSA_blinding_on.pod L23-L25](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/RSA_blinding_on.pod#L23-L25)).

### 8.2. Phép toán của blinding

Gọi $m$ là số nguyên dựng từ $EM$ (mục 6), và $r$ là một số ngẫu nhiên nguyên tố cùng nhau với $n$. Blinding dùng một cặp số:

$$
A = r^{e} \bmod n, \qquad A_i = r^{-1} \bmod n
$$

Phép ký có blinding gồm ba bước: nhân đầu vào với $A$, tính phép mũ như thường (mục 5), rồi nhân kết quả với $A_i$:

$$
m_b = m \cdot A \bmod n, \qquad s_b = {m_b}^{d} \bmod n, \qquad s = s_b \cdot A_i \bmod n
$$

Kết quả vẫn là $m^{d} \bmod n$, vì $r^{ed} \equiv r \pmod{n}$ (mục 4.3):

$$
s_b \equiv m^{d} \cdot r^{ed} \equiv m^{d} \cdot r \pmod{n}, \qquad s \equiv m^{d} \cdot r \cdot r^{-1} \equiv m^{d} \pmod{n}
$$

Phép mũ chỉ thấy $m_b$. Khi $r$ ngẫu nhiên đều trong các số khả nghịch modulo $n$ thì $A = r^{e}$ cũng vậy, vì phép nâng lũy thừa $e$ có phép ngược là nâng lũy thừa $d$. Khi đó $m_b$ cũng ngẫu nhiên đều, và kẻ biết $m$ không biết gì thêm về $m_b$.

Hai điểm dễ nhầm:

- $A_i$ không phải nghịch đảo của $A$, vì $A \cdot A_i \equiv r^{e - 1} \pmod{n}$. Quan hệ đúng giữa hai số là $A \cdot A_i^{e} \equiv r^{e} \cdot r^{-e} \equiv 1 \pmod{n}$.
- Tạo cặp mới cần một phép nghịch đảo modulo $n$ và một phép mũ $r^{e}$. Kocher nhận xét phép nghịch đảo chậm, và đề xuất cách rẻ hơn: bình phương cả hai số trước mỗi lần dùng. Cặp $(A^{2}, A_i^{2})$ là cặp của $r^{2}$, vì $A^{2} = (r^{2})^{e}$ và $A_i^{2} = (r^{2})^{-1}$. Ông cũng lưu ý không được dùng lại nguyên một cặp, vì chính cặp đó có thể bị lộ qua thời gian.

### 8.3. Trạng thái `BN_BLINDING`

OpenSSL giữ cặp $(A, A_i)$ trong một cấu trúc `BN_BLINDING`, gắn vào đối tượng khóa RSA. Cấu trúc gồm `A`, `Ai`, $e$, $n$, mã thread đã tạo nó (`tid`), một bộ đếm (`counter`) và Montgomery context của $n$ ([bn_blind.c L16-L28](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L16-L28)). Vòng đời của nó có ba bước:

1. **Tạo.** Lần đầu khóa được dùng, `rsa_get_blinding` gọi `RSA_setup_blinding` ([rsa_ossl.c L169-L171](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L169-L171)). Hàm `BN_BLINDING_create_param` lấy $r$ ngẫu nhiên trong $[0, n)$, tính $A_i = r^{-1} \bmod n$, rồi tính $A = r^{e} \bmod n$ ([bn_blind.c L271-L296](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L271-L296)). $r$ không có nghịch đảo thì nó lấy $r$ khác, tối đa 32 lần thử lại ([L243](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L243), [L284-L287](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L284-L287)). Cả hai số được lưu ở dạng Montgomery ([L298-L302](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L298-L302)): số $x$ được lưu thành $x \cdot R \bmod n$, với $R = 2^{2048}$ khi $n$ dài 2048 bit (32 word 64 bit). Đó là dạng mà phép nhân Montgomery dùng ([public-key.md](../public-key/public-key.md) mục 4.3). $R$ ở mục 8 là hằng số Montgomery, khác $R$ của mục 2.3. Bộ đếm bắt đầu ở $-1$ ([L72](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L72)).
2. **Dùng.** Mỗi lần ký gọi `BN_BLINDING_convert_ex`. Bộ đếm bằng $-1$ thì hàm chỉ đặt nó về 0, nên cặp mới tạo được dùng nguyên. Ngược lại, hàm gọi `BN_BLINDING_update`. Sau đó nó nhân đầu vào với `A` ([L145-L157](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L145-L157)). Sau phép mũ, `BN_BLINDING_invert_ex` nhân kết quả với `Ai` ([L174](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L174), [L194](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L194)).
3. **Cập nhật.** `BN_BLINDING_update` tăng bộ đếm thêm 1. Bộ đếm chạm `BN_BLINDING_COUNTER`, tức 32 ([L14](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L14)), thì hàm tạo cặp mới bằng `create_param` rồi đặt bộ đếm về 0. Các lần khác, nó bình phương `Ai` và `A` bằng phép nhân Montgomery ([L105-L125](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L105-L125)).

Từ ba quy tắc này, 100 lần ký với cùng một đối tượng khóa phải cho `create_param` ở lần ký 1, 33, 65 và 97. `update` chạy ở mọi lần ký trừ lần đầu, tức 99 lần, gồm 3 lần tạo lại và 96 lần bình phương.

Chương trình dưới đây kiểm dự đoán đó. Nó nạp khóa mẫu một lần, rồi ký 100 thông điệp `message 1` tới `message 100` bằng `EVP_DigestSign`, dưới gdb. libcrypto export bốn hàm `BN_BLINDING_*`, nên gdb đặt được `dprintf` ở lệnh đầu của chúng mà không cần debug symbol. Mỗi `dprintf` in `counter` của `BN_BLINDING` được truyền vào: tham số thứ nhất (`rdi`) với `update`, tham số thứ ba (`rdx`) với `convert_ex` và `invert_ex`. `counter` nằm ở offset 40, tức `0x28`: trước nó là bốn con trỏ 8 byte và `tid`, một `pthread_t` 8 byte trên Linux. Chương trình tính offset này bằng `offsetof` trên một struct có cùng các trường đầu, và script tìm lại nó trong mã máy của `BN_BLINDING_update`. Hàm rỗng `sig_mark` chạy trước mỗi lần ký, để awk chia trace theo lần ký và gom các lần ký có cùng dãy lời gọi:

<details>
<summary>Code</summary>

```cpp
// Load example/private.pem once and sign N messages (SHA-256, PKCS#1 v1.5)
// with the same EVP_PKEY. sig_mark(i) runs before signature i so that gdb can
// tell the signatures apart. Build and run (blind_state.sh drives gdb):
//   g++ -std=c++17 -O2 -Wall -Wextra blind_state.cpp -o blind_state -lcrypto && bash blind_state.sh
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <string>

// First fields of struct bn_blinding_st (crypto/bn/bn_blind.c L16-L22), with
// the same types, to compute where counter sits.
struct blinding_head {
    BIGNUM* a;
    BIGNUM* ai;
    BIGNUM* e;
    BIGNUM* mod;
    CRYPTO_THREAD_ID tid;
    int counter;
};

extern "C" __attribute__((noinline)) void sig_mark(int index) {
    asm volatile("" : : "r"(index) : "memory");
}

int main(int argc, char** argv) {
    int count = argc > 1 ? std::atoi(argv[1]) : 100;
    std::printf("offsetof(counter) = %zu\n", offsetof(blinding_head, counter));
    FILE* f = std::fopen("example/private.pem", "r");
    if (f == nullptr)
        return 1;
    EVP_PKEY* pkey = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    if (pkey == nullptr)
        return 1;
    int ok = 0;
    for (int i = 1; i <= count; ++i) {
        std::string msg = "message " + std::to_string(i);
        unsigned char sig[256];
        size_t sig_len = sizeof(sig);
        EVP_MD_CTX* md = EVP_MD_CTX_new();
        sig_mark(i);
        if (EVP_DigestSignInit(md, nullptr, EVP_sha256(), nullptr, pkey) == 1 &&
            EVP_DigestSign(md, sig, &sig_len, (const unsigned char*)msg.data(), msg.size()) == 1)
            ++ok;
        EVP_MD_CTX_free(md);
    }
    std::printf("signatures made: %d of %d\n", ok, count);
    EVP_PKEY_free(pkey);
    return 0;
}
```

```bash
# Run blind_state under gdb. At each BN_BLINDING_* entry, print the counter
# field (offset 0x28) of the BN_BLINDING passed in: 1st argument (rdi) for
# update, 3rd argument (rdx) for convert_ex and invert_ex.
gdb -q -batch -ex 'break main' -ex run \
    -ex 'dprintf sig_mark,"sig %d\n",$rdi' \
    -ex 'dprintf BN_BLINDING_create_param,"create_param\n"' \
    -ex 'dprintf BN_BLINDING_update,"update %d\n",*(int*)($rdi+0x28)' \
    -ex 'dprintf BN_BLINDING_convert_ex,"convert %d\n",*(int*)($rdx+0x28)' \
    -ex 'dprintf BN_BLINDING_invert_ex,"invert %d\n",*(int*)($rdx+0x28)' \
    -ex continue ./blind_state > blind_state.trace 2>&1
grep '^offsetof' blind_state.trace
# The same offset in the machine code of BN_BLINDING_update: load, ++, == 32.
objdump -d --no-show-raw-insn /lib/x86_64-linux-gnu/libcrypto.so.3 \
    --disassemble=BN_BLINDING_update | grep -E '0x28\(%rbx\)|cmp    \$0x20,' | head -3
grep '^signatures made' blind_state.trace
# One row per run of signatures with the same call pattern; each number is the
# counter at entry to that call, first..last over the run.
awk '
/^sig / { s = $2; pat[s] = ""; next }
/^(create_param|update|convert|invert)/ {
    if (s == 0) { pre++; next }
    pat[s] = pat[s] " " $1; val[s, $1] = $2
    if ($1 == "create_param") { nc++; cs = cs " " s; if (prev == "update") nr++ }
    if ($1 == "update") nu++
    prev = $1
}
function emit(   k, n, parts, out, nm, a, b, rng) {
    n = split(substr(pat[first], 2), parts, " "); out = ""
    for (k = 1; k <= n; k++) {
        nm = parts[k]; a = val[first, nm]; b = val[last, nm]
        if (nm == "create_param") out = out " " nm
        else if (a == b) out = out " " nm "(" a ")"
        else out = out " " nm "(" a ".." b ")"
    }
    rng = (first == last) ? first : first "-" last
    printf "sig %-7s%s\n", rng, out
}
END {
    printf "events before sig 1: %d\n", pre
    for (i = 1; i in pat; i++) {
        if (i > 1 && pat[i] == pat[i - 1] && val[i, "convert"] == val[i - 1, "convert"] + 1) {
            last = i; continue
        }
        if (first) emit()
        first = i; last = i
    }
    emit()
    printf "create_param: %d calls, at sig%s\n", nc, cs
    printf "update: %d calls, %d re-create, %d squaring\n", nu, nr, nu - nr
}' blind_state.trace
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra blind_state.cpp -o blind_state -lcrypto && bash blind_state.sh
# -> offsetof(counter) = 40
# ->    e60a1:	mov    0x28(%rbx),%eax
# ->    e60b3:	mov    %eax,0x28(%rbx)
# ->    e60b6:	cmp    $0x20,%eax
# -> signatures made: 100 of 100
# -> events before sig 1: 0
# -> sig 1       create_param convert(-1) invert(0)
# -> sig 2-32    convert(0..30) update(0..30) invert(1..31)
# -> sig 33      convert(31) update(31) create_param invert(0)
# -> sig 34-64   convert(0..30) update(0..30) invert(1..31)
# -> sig 65      convert(31) update(31) create_param invert(0)
# -> sig 66-96   convert(0..30) update(0..30) invert(1..31)
# -> sig 97      convert(31) update(31) create_param invert(0)
# -> sig 98-100  convert(0..2) update(0..2) invert(1..3)
# -> create_param: 4 calls, at sig 1 33 65 97
# -> update: 99 calls, 3 re-create, 96 squaring
```

</details>

- `offsetof(counter) = 40` và ba dòng objdump: `0x28` trong mã máy là 40. Lệnh `mov 0x28(%rbx),%eax` đọc `counter`, lệnh `mov %eax,0x28(%rbx)` ghi nó lại sau phép cộng 1 (`++b->counter` ở L105), còn lệnh `cmp` so nó với `0x20`, tức 32. Các địa chỉ như `e60a1` là của bản build Ubuntu, không cần để hiểu.
- `events before sig 1: 0`: nạp khóa không đụng tới blinding. Mọi lời gọi đều thuộc về một lần ký.
- `sig 1 create_param convert(-1) invert(0)`: đối tượng khóa chưa có `blinding`, nên lần ký đầu tạo nó. `convert` thấy bộ đếm $-1$ và đặt nó về 0 mà không gọi `update`, nên `invert` thấy 0.
- `sig 2-32 ... update(0..30) invert(1..31)`: ở lần ký thứ 2 tới 32, `convert` thấy bộ đếm 0 tới 30 và gọi `update`. `update` tăng bộ đếm thêm 1 rồi bình phương `A` và `Ai`, nên `invert` thấy 1 tới 31.
- `sig 33 convert(31) update(31) create_param invert(0)`: phép tăng ra 32, bằng `BN_BLINDING_COUNTER`. `update` gọi `create_param` để lấy cặp mới, rồi đặt bộ đếm về 0.
- Chu kỳ lặp lại ở lần ký 65 và 97. Lần ký 98-100 là đầu của chu kỳ sau.
- `create_param: 4 calls, at sig 1 33 65 97` và `update: 99 calls, 3 re-create, 96 squaring`: khớp dự đoán. Cứ 32 lần ký, OpenSSL trả giá một cặp mới một lần: một phép nghịch đảo và một phép mũ $r^{e}$. 31 lần còn lại, mỗi lần chỉ tốn hai phép bình phương Montgomery.
- Bộ đếm chạy tiếp qua các lần ký, dù mỗi lần ký dùng một `EVP_MD_CTX` mới. `BN_BLINDING` nằm trong đối tượng RSA (`rsa->blinding`), và mọi context ký đều trỏ tới cùng đối tượng đó. Suy ra một process chỉ ký một lần, như mỗi lần chạy `openssl dgst -sign`, luôn dùng cặp vừa tạo, giống dòng `sig 1`.

Lab tiếp theo xem chính hai số `A` và `Ai`. Nó chạy lại chương trình trên với 4 lần ký. Mỗi lần vào `BN_BLINDING_update`, ở lần ký 2, 3 và 4, gdb gọi `BN_bn2hex` trên hai trường đầu của cấu trúc: `A` ở offset 0 và `Ai` ở offset 8. Đó là cặp mà lần ký trước vừa dùng. Hai số này ngẫu nhiên, nên giá trị hex đổi sau mỗi lần chạy, còn các câu trả lời `yes` và `no` thì không. Chương trình `blind_check` đọc $n$, $e$, $d$ từ khóa mẫu và đổi mỗi số về dạng thường. Đổi một số từ dạng Montgomery về dạng thường là nhân với $R^{-1} \bmod n$. Sau đó chương trình kiểm các quan hệ ở mục 8.2 bằng phép tính BIGNUM riêng, không qua code blinding:

<details>
<summary>Code</summary>

```cpp
// Check the A and Ai values that gdb dumped at three BN_BLINDING_update entries
// (signatures 2, 3, 4; blind_square.txt has one "A <hex>" and one "Ai <hex>"
// line per entry). Both are stored in Montgomery form x * R mod n, with
// R = 2^(64 * words of n); the plain value is x_mont * R^-1 mod n.
// Build and run (blind_square.sh makes the dump first):
//   g++ -std=c++17 -O2 -Wall -Wextra blind_check.cpp -o blind_check -lcrypto && bash blind_square.sh
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

static BN_CTX* ctx = BN_CTX_new();

static BIGNUM* mod_mul(const BIGNUM* a, const BIGNUM* b, const BIGNUM* n) {
    BIGNUM* r = BN_new();
    BN_mod_mul(r, a, b, n, ctx);
    return r;
}

static const char* yes_no(const BIGNUM* a, const BIGNUM* b) {
    return BN_cmp(a, b) == 0 ? "yes" : "no";
}

static std::string head(const BIGNUM* x) {
    char* hex = BN_bn2hex(x);
    std::string s = std::string(hex).substr(0, 16) + "...";
    OPENSSL_free(hex);
    return s;
}

int main() {
    FILE* f = std::fopen("example/private.pem", "r");
    EVP_PKEY* pkey = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    BIGNUM* n = nullptr;
    BIGNUM* e = nullptr;
    BIGNUM* d = nullptr;
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_N, &n);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_E, &e);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_D, &d);
    // Any message representative works; this one is 0x1234567890abcdef.
    BIGNUM* m = nullptr;
    BN_hex2bn(&m, "1234567890abcdef");
    BIGNUM* m_d = BN_new();
    BN_mod_exp(m_d, m, d, n, ctx);

    int words = (BN_num_bits(n) + 63) / 64;
    BIGNUM* r = BN_new();
    BN_set_bit(r, 64 * words);
    BIGNUM* r_mod = BN_new();
    BN_mod(r_mod, r, n, ctx);
    BIGNUM* r_inv = BN_mod_inverse(nullptr, r_mod, n, ctx);
    BIGNUM* one = BN_new();
    BN_one(one);
    std::printf("n: %d bits, %d words, R = 2^%d\n", BN_num_bits(n), words, 64 * words);

    std::vector<BIGNUM*> a_mont, ai_mont, a, ai;
    std::ifstream in("blind_square.txt");
    std::string tag, hex;
    while (in >> tag >> hex) {
        BIGNUM* x = nullptr;
        BN_hex2bn(&x, hex.c_str());
        std::vector<BIGNUM*>& dst = tag == "A" ? a_mont : ai_mont;
        dst.push_back(x);
        std::vector<BIGNUM*>& plain = tag == "A" ? a : ai;
        plain.push_back(mod_mul(x, r_inv, n));
    }

    for (size_t k = 0; k < a_mont.size(); ++k) {
        std::printf("sig %zu, update entry: A_mont = %s Ai_mont = %s\n", k + 2, head(a_mont[k]).c_str(),
                    head(ai_mont[k]).c_str());
        BIGNUM* plain = mod_mul(a[k], ai[k], n);
        BIGNUM* ai_e = BN_new();
        BN_mod_exp(ai_e, ai[k], e, n, ctx);
        BIGNUM* check = mod_mul(a[k], ai_e, n);
        std::printf("  A * Ai == 1 mod n: %s, A * Ai^e == 1 mod n: %s\n", yes_no(plain, one),
                    yes_no(check, one));
        BIGNUM* blinded = mod_mul(m, a[k], n);
        BIGNUM* raised = BN_new();
        BN_mod_exp(raised, blinded, d, n, ctx);
        BIGNUM* unblinded = mod_mul(raised, ai[k], n);
        std::printf("  (m * A)^d * Ai == m^d mod n: %s\n", yes_no(unblinded, m_d));
        if (k == 0)
            continue;
        BIGNUM* sq = mod_mul(a_mont[k - 1], a_mont[k - 1], n);
        BIGNUM* sq_mont = mod_mul(sq, r_inv, n);
        std::printf("  A_mont == prev A_mont^2 * R^-1 mod n: %s, == prev A_mont^2: %s\n",
                    yes_no(a_mont[k], sq_mont), yes_no(a_mont[k], sq));
        BIGNUM* sq_i = mod_mul(ai_mont[k - 1], ai_mont[k - 1], n);
        BIGNUM* sq_i_mont = mod_mul(sq_i, r_inv, n);
        std::printf("  Ai_mont == prev Ai_mont^2 * R^-1 mod n: %s\n", yes_no(ai_mont[k], sq_i_mont));
        BIGNUM* sq_plain = mod_mul(a[k - 1], a[k - 1], n);
        BIGNUM* sq_i_plain = mod_mul(ai[k - 1], ai[k - 1], n);
        std::printf("  A == prev A^2 mod n: %s, Ai == prev Ai^2 mod n: %s\n",
                    yes_no(a[k], sq_plain), yes_no(ai[k], sq_i_plain));
    }
    return 0;
}
```

```bash
# Sign 4 messages under gdb and dump A (1st field) and Ai (2nd field) at each
# BN_BLINDING_update entry (signatures 2, 3, 4) with BN_bn2hex, then check them.
gdb -q -batch -ex 'break main' -ex run \
    -ex 'dprintf BN_BLINDING_update,"A %s\nAi %s\n",(char*)((char*(*)(void*))BN_bn2hex)(*(void**)$rdi),(char*)((char*(*)(void*))BN_bn2hex)(*(void**)($rdi+8))' \
    -ex continue --args ./blind_state 4 > blind_square.trace 2>&1
grep -E '^Ai? ' blind_square.trace > blind_square.txt
echo "dumped lines: $(grep -c '' blind_square.txt)"
./blind_check
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra blind_check.cpp -o blind_check -lcrypto && bash blind_square.sh
# -> dumped lines: 6
# -> n: 2048 bits, 32 words, R = 2^2048
# -> sig 2, update entry: A_mont = 6A0D313D29023852... Ai_mont = 51021503F05475F5...
# ->   A * Ai == 1 mod n: no, A * Ai^e == 1 mod n: yes
# ->   (m * A)^d * Ai == m^d mod n: yes
# -> sig 3, update entry: A_mont = 87D8AB002508360D... Ai_mont = 2D36B2D3F2702A80...
# ->   A * Ai == 1 mod n: no, A * Ai^e == 1 mod n: yes
# ->   (m * A)^d * Ai == m^d mod n: yes
# ->   A_mont == prev A_mont^2 * R^-1 mod n: yes, == prev A_mont^2: no
# ->   Ai_mont == prev Ai_mont^2 * R^-1 mod n: yes
# ->   A == prev A^2 mod n: yes, Ai == prev Ai^2 mod n: yes
# -> sig 4, update entry: A_mont = 4F2DFB62C290070B... Ai_mont = 42AF5C7188357C9B...
# ->   A * Ai == 1 mod n: no, A * Ai^e == 1 mod n: yes
# ->   (m * A)^d * Ai == m^d mod n: yes
# ->   A_mont == prev A_mont^2 * R^-1 mod n: yes, == prev A_mont^2: no
# ->   Ai_mont == prev Ai_mont^2 * R^-1 mod n: yes
# ->   A == prev A^2 mod n: yes, Ai == prev Ai^2 mod n: yes
```

</details>

- `dumped lines: 6`: ba lần vào `update`, mỗi lần một dòng `A` và một dòng `Ai`. Lần vào ở lần ký 2 có bộ đếm 0, nên cặp in ra đúng là cặp `create_param` vừa tạo.
- `n: 2048 bits, 32 words, R = 2^2048`: chương trình tính $R$ từ `BN_num_bits(n)`.
- `A * Ai == 1 mod n: no, A * Ai^e == 1 mod n: yes`: đúng như mục 8.2. $A_i$ là nghịch đảo của $r$, không phải của $A = r^{e}$. Quan hệ $A \cdot A_i^{e} \equiv 1$ đúng ở cả ba lần in.
- `(m * A)^d * Ai == m^d mod n: yes`: blinding cho đúng kết quả. Phép kiểm dùng $m$ = `0x1234567890abcdef` và phép mũ với $d$, không qua CRT.
- `A_mont == prev A_mont^2 * R^-1 mod n: yes, == prev A_mont^2: no`: số lưu trong cấu trúc là tích Montgomery của số trước với chính nó ([bn_blind.c L112-L113](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L112-L113)), không phải bình phương thường của số được lưu. `Ai` cũng vậy.
- `A == prev A^2 mod n: yes, Ai == prev Ai^2 mod n: yes`: ở dạng thường, mỗi lần `update` biến $(r^{e}, r^{-1})$ thành $(r^{2e}, r^{-2})$, tức cặp của $r^{2}$. Vì vậy quan hệ $A \cdot A_i^{e} \equiv 1$ giữ được qua mọi lần bình phương.
- Lý do lưu ở dạng Montgomery: `BN_BLINDING_convert_ex` tính tích Montgomery của đầu vào với `A` đã lưu, tức $m \cdot (A R) \cdot R^{-1} \equiv m \cdot A \pmod{n}$. Một phép nhân Montgomery cho thẳng tích thường, không cần đổi dạng.

### 8.4. Chữ ký khi tắt blinding

Blinding chỉ đổi số đi vào phép mũ, không đổi kết quả, và PKCS#1 v1.5 là tất định (mục 6.3). Vậy chữ ký có blinding, chữ ký không có blinding và chữ ký của `openssl dgst` phải trùng từng byte. Chương trình dưới đây ký một thông điệp 39 byte hai lần bằng API RSA cũ: lần đầu với blinding mặc định, lần sau sau khi gọi `RSA_blinding_off`. Phải dùng API cũ vì `RSA_blinding_off` nhận một `RSA *`. OpenSSL 3.0 đánh dấu các hàm này deprecated nhưng vẫn export, nên lệnh build tắt cảnh báo đó bằng `-Wno-deprecated-declarations`. `RSA_sign` dựng DigestInfo rồi gọi `RSA_private_encrypt`, tức cùng hàm `rsa_ossl_private_encrypt` mà `EVP_DigestSign` dùng (mục 6.1). Script so ba file chữ ký, rồi chạy lại chương trình dưới gdb để đếm lời gọi `BN_BLINDING_*` ở mỗi lần ký:

<details>
<summary>Code</summary>

```cpp
// Sign one message with the legacy RSA API twice: blinding on (the default),
// then after RSA_blinding_off. sig_mark(1) and sig_mark(2) let gdb tell the two
// signatures apart. RSA_sign, RSA_blinding_off and PEM_read_RSAPrivateKey are
// deprecated in OpenSSL 3.0 but still exported, so the deprecation warning is
// turned off. Build and run (blind_off.sh compares with openssl dgst and runs gdb):
//   g++ -std=c++17 -O2 -Wall -Wextra -Wno-deprecated-declarations blind_off.cpp -o blind_off -lcrypto && bash blind_off.sh
#include <openssl/obj_mac.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/sha.h>

#include <cstdio>
#include <cstring>

extern "C" __attribute__((noinline)) void sig_mark(int index) {
    asm volatile("" : : "r"(index) : "memory");
}

static bool sign_to(RSA* rsa, const unsigned char* digest, const char* path) {
    unsigned char sig[512];
    unsigned int sig_len = 0;
    if (RSA_sign(NID_sha256, digest, SHA256_DIGEST_LENGTH, sig, &sig_len, rsa) != 1)
        return false;
    FILE* out = std::fopen(path, "wb");
    std::fwrite(sig, 1, sig_len, out);
    std::fclose(out);
    return true;
}

int main() {
    FILE* f = std::fopen("example/private.pem", "r");
    RSA* rsa = PEM_read_RSAPrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    if (rsa == nullptr)
        return 1;
    const char* msg = "blinding does not change the signature\n";
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256((const unsigned char*)msg, std::strlen(msg), digest);

    std::printf("RSA_FLAG_NO_BLINDING before: %d\n", RSA_test_flags(rsa, RSA_FLAG_NO_BLINDING) != 0);
    sig_mark(1);
    bool on_ok = sign_to(rsa, digest, "blind_on.sig");
    RSA_blinding_off(rsa);
    std::printf("RSA_FLAG_NO_BLINDING after RSA_blinding_off: %d\n",
                RSA_test_flags(rsa, RSA_FLAG_NO_BLINDING) != 0);
    sig_mark(2);
    bool off_ok = sign_to(rsa, digest, "blind_off.sig");
    std::printf("RSA_sign blinding on: %d, off: %d\n", on_ok, off_ok);
    RSA_free(rsa);
    return 0;
}
```

```bash
# The same message, signed by the program (blinding on, then off) and by
# openssl dgst; then gdb counts BN_BLINDING_* calls per signature.
printf 'blinding does not change the signature\n' > blind_msg.txt
./blind_off
openssl dgst -sha256 -sign example/private.pem -out blind_cli.sig blind_msg.txt
for s in blind_on.sig blind_off.sig blind_cli.sig; do
    echo "$s: $(stat -c %s "$s") bytes, sha256 $(sha256sum "$s" | cut -c1-16)"
done
cmp blind_on.sig blind_cli.sig && cmp blind_off.sig blind_cli.sig && echo "cmp: all three identical"
gdb -q -batch -ex 'break main' -ex run \
    -ex 'dprintf sig_mark,"sig %d\n",$rdi' \
    -ex 'dprintf BN_BLINDING_create_param,"create_param\n"' \
    -ex 'dprintf BN_BLINDING_convert_ex,"convert\n"' \
    -ex 'dprintf BN_BLINDING_invert_ex,"invert\n"' \
    -ex continue ./blind_off > blind_off.trace 2>&1
awk '/^sig / { s = $2; next }
     /^(create_param|convert|invert)$/ { c[s, $1]++ }
     END { for (i = 1; i <= 2; i++)
               printf "sig %d (%s): create_param %d, convert %d, invert %d\n", i,
                      i == 1 ? "blinding on" : "blinding off",
                      c[i, "create_param"], c[i, "convert"], c[i, "invert"] }' blind_off.trace
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -Wno-deprecated-declarations blind_off.cpp -o blind_off -lcrypto && bash blind_off.sh
# -> RSA_FLAG_NO_BLINDING before: 0
# -> RSA_FLAG_NO_BLINDING after RSA_blinding_off: 1
# -> RSA_sign blinding on: 1, off: 1
# -> blind_on.sig: 256 bytes, sha256 85aa41ebf9c27ab6
# -> blind_off.sig: 256 bytes, sha256 85aa41ebf9c27ab6
# -> blind_cli.sig: 256 bytes, sha256 85aa41ebf9c27ab6
# -> cmp: all three identical
# -> sig 1 (blinding on): create_param 1, convert 1, invert 1
# -> sig 2 (blinding off): create_param 0, convert 0, invert 0
```

</details>

- `RSA_FLAG_NO_BLINDING before: 0` và `after RSA_blinding_off: 1`: `RSA_blinding_off` giải phóng `rsa->blinding` rồi bật cờ `RSA_FLAG_NO_BLINDING` ([rsa_crpt.c L62-L68](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_crpt.c#L62-L68)).
- `RSA_sign blinding on: 1, off: 1`: cả hai lần ký đều thành công.
- Ba dòng `256 bytes, sha256 85aa41ebf9c27ab6` và `cmp: all three identical`: chữ ký không phụ thuộc blinding.
- `sig 1 (blinding on): create_param 1, convert 1, invert 1`: lần ký đầu trên đối tượng khóa mới tạo một cặp và dùng nó một lần, như dòng `sig 1` của lab ở mục 8.3.
- `sig 2 (blinding off): create_param 0, convert 0, invert 0`: khi có cờ, `rsa_ossl_private_encrypt` không gọi `rsa_get_blinding` ([rsa_ossl.c L300](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L300)). Biến `blinding` giữ NULL, nên cả `convert` lẫn `invert` đều không chạy ([L308-L315](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L308-L315), [L346-L348](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L346-L348)), và phép mũ chạy thẳng trên $m$.
- Bẫy khi đọc cờ: `RSA_flags(rsa)` không cho thấy `RSA_FLAG_NO_BLINDING`. Hàm này trả cờ của RSA_METHOD (`r->meth->flags`, [rsa_crpt.c L57-L60](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_crpt.c#L57-L60)), không phải cờ của đối tượng khóa. Cờ của đối tượng khóa đọc bằng `RSA_test_flags` ([rsa_lib.c L708-L711](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_lib.c#L708-L711)).

> Tắt blinding không làm sai chữ ký nào, nên không test chức năng nào phát hiện được nó. Advisory 2003 của OpenSSL cho phép tắt bằng `RSA_blinding_off()`, nhưng không khuyên làm vậy.

### 8.5. Blinding giữa các thread

Một đối tượng khóa có thể được nhiều thread dùng cùng lúc. `rsa->blinding` thuộc về thread đã tạo nó: `RSA_setup_blinding` ghi `pthread_self()` của thread đó vào `tid` ([rsa_crpt.c L165](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_crpt.c#L165), [threads_pthread.c L179-L182](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/threads_pthread.c#L179-L182)). Mỗi lần ký, `rsa_get_blinding` so thread hiện tại với `tid` ([rsa_ossl.c L162-L200](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L162-L200)):

- **Cùng thread**: dùng `rsa->blinding`. $A_i$ nằm luôn trong cấu trúc, và tham số thứ hai của `convert_ex` và `invert_ex`, chỗ để chép $A_i$ ra ngoài, là NULL.
- **Thread khác**: dùng cấu trúc thứ hai, `rsa->mt_blinding`, tạo ở lần đầu cần tới. Cấu trúc này dùng chung cho mọi thread khác. Vì vậy `convert_ex` chép $A_i$ ra biến `unblind` riêng của lời gọi, dưới lock của cấu trúc, và `invert_ex` dùng bản chép đó ([rsa_ossl.c L216-L220](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L216-L220), [bn_blind.c L151-L152](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L151-L152)). Hai thread dùng chung `mt_blinding` không ghi đè $A_i$ của nhau.

Phép so dùng `pthread_equal`, tức chỉ so hai giá trị `pthread_t` ([threads_pthread.c L184-L187](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/threads_pthread.c#L184-L187)). Trên glibc, `pthread_t` là địa chỉ descriptor của thread ([glibc 2.35 nptl/pthread_create.c L747](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_create.c;hb=glibc-2.35#l747)). Thread đã join để lại stack và descriptor trong một cache, và `pthread_create` sau đó lấy lại từ cache này ([nptl/allocatestack.c L361-L363](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/allocatestack.c;hb=glibc-2.35#l361)). Vậy một thread mới có thể nhận đúng `pthread_t` của thread đã tạo `rsa->blinding`.

Chương trình dưới đây cho hai thread A và B ký bằng cùng một `EVP_PKEY`. A ký trước, nên `rsa->blinding` mang `tid` của A. Giữa hai chế độ chỉ đổi một điều. Ở chế độ `join`, A đã kết thúc và được join trước khi B được tạo. Ở chế độ `alive`, A còn sống và chờ tới khi B ký xong. Mỗi chữ ký được xác minh lại bằng cùng khóa. Ở mỗi lời gọi `create_param`, `convert_ex` và `invert_ex`, gdb in thread đang chạy, lấy từ hàm rỗng `thread_mark`. Với `convert_ex` và `invert_ex`, nó in thêm con trỏ `BN_BLINDING` (tham số thứ ba, được awk đổi thành nhãn `#1`, `#2`) và cho biết tham số thứ hai có là NULL không (`r == NULL`). Chương trình in thêm `pthread_equal` của hai giá trị `pthread_self()`:

<details>
<summary>Code</summary>

```cpp
// Two threads sign with one shared EVP_PKEY. Thread A signs first, so its
// RSA_setup_blinding fills rsa->blinding with A's thread id; then thread B
// signs. Mode "join": A has exited (joined) before B starts. Mode "alive": A
// waits until B has signed. Each signature is verified with the same key.
// Build and run (blind_threads.sh runs both modes under gdb):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread blind_threads.cpp -o blind_threads -lcrypto && bash blind_threads.sh
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <pthread.h>

#include <cstdio>
#include <cstring>
#include <future>
#include <string>
#include <thread>

extern "C" __attribute__((noinline)) void thread_mark(char name) {
    asm volatile("" : : "r"(name) : "memory");
}

static pthread_t id_a;
static pthread_t id_b;

static void sign_and_verify(EVP_PKEY* pkey, char name) {
    thread_mark(name);
    const char* msg = "shared key, two threads";
    unsigned char sig[256];
    size_t sig_len = sizeof(sig);
    EVP_MD_CTX* md = EVP_MD_CTX_new();
    int signed_ok = EVP_DigestSignInit(md, nullptr, EVP_sha256(), nullptr, pkey) == 1 &&
                    EVP_DigestSign(md, sig, &sig_len, (const unsigned char*)msg,
                                   std::strlen(msg)) == 1;
    EVP_MD_CTX_free(md);
    md = EVP_MD_CTX_new();
    int verified = EVP_DigestVerifyInit(md, nullptr, EVP_sha256(), nullptr, pkey) == 1 &&
                   EVP_DigestVerify(md, sig, sig_len, (const unsigned char*)msg,
                                    std::strlen(msg)) == 1;
    EVP_MD_CTX_free(md);
    std::printf("thread %c: signed %d, verified %d\n", name, signed_ok, verified);
}

int main(int argc, char** argv) {
    bool keep_alive = argc > 1 && std::string(argv[1]) == "alive";
    FILE* f = std::fopen("example/private.pem", "r");
    EVP_PKEY* pkey = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    if (pkey == nullptr)
        return 1;
    std::promise<void> a_signed;
    std::promise<void> b_done;
    std::shared_future<void> b_done_f = b_done.get_future().share();
    std::thread a([&] {
        id_a = pthread_self();
        sign_and_verify(pkey, 'A');
        a_signed.set_value();
        if (keep_alive)
            b_done_f.wait();
    });
    a_signed.get_future().wait();
    if (!keep_alive)
        a.join();
    std::thread b([&] {
        id_b = pthread_self();
        sign_and_verify(pkey, 'B');
    });
    b.join();
    b_done.set_value();
    if (keep_alive)
        a.join();
    std::printf("mode %s: pthread_equal(A, B) = %d\n", keep_alive ? "alive" : "join",
                pthread_equal(id_a, id_b) != 0);
    EVP_PKEY_free(pkey);
    return 0;
}
```

```bash
# For each mode, gdb prints per BN_BLINDING_* call the thread that called it
# (from thread_mark) and, for convert_ex and invert_ex, the BN_BLINDING (3rd
# argument, rdx, labelled #1, #2 in order of appearance) and whether the 2nd
# argument r (rsi) is NULL. NULL: the factor Ai stays inside the BN_BLINDING
# (rsa->blinding). Non-NULL: shared mt_blinding, factor kept outside.
for mode in join alive; do
    gdb -q -batch -ex 'break main' -ex run \
        -ex 'dprintf thread_mark,"thread %c\n",$rdi' \
        -ex 'dprintf BN_BLINDING_create_param,"create_param\n"' \
        -ex 'dprintf BN_BLINDING_convert_ex,"convert %lx r_null %d\n",$rdx,$rsi == 0' \
        -ex 'dprintf BN_BLINDING_invert_ex,"invert %lx r_null %d\n",$rdx,$rsi == 0' \
        -ex continue --args ./blind_threads "$mode" > "blind_threads_$mode.trace" 2>&1
    grep -E '^(thread .: signed|mode )' "blind_threads_$mode.trace"
    awk '/^thread .$/ { t = $2; next }
         /^create_param/ { printf "  thread %s: create_param\n", t }
         /^(convert|invert) / {
             if (!($2 in id)) id[$2] = "#" (++nid)
             printf "  thread %s: %s BN_BLINDING %s, r == NULL: %d\n", t, $1, id[$2], $4 }' \
        "blind_threads_$mode.trace"
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread blind_threads.cpp -o blind_threads -lcrypto && bash blind_threads.sh
# -> thread A: signed 1, verified 1
# -> thread B: signed 1, verified 1
# -> mode join: pthread_equal(A, B) = 1
# ->   thread A: create_param
# ->   thread A: convert BN_BLINDING #1, r == NULL: 1
# ->   thread A: invert BN_BLINDING #1, r == NULL: 1
# ->   thread B: convert BN_BLINDING #1, r == NULL: 1
# ->   thread B: invert BN_BLINDING #1, r == NULL: 1
# -> thread A: signed 1, verified 1
# -> thread B: signed 1, verified 1
# -> mode alive: pthread_equal(A, B) = 0
# ->   thread A: create_param
# ->   thread A: convert BN_BLINDING #1, r == NULL: 1
# ->   thread A: invert BN_BLINDING #1, r == NULL: 1
# ->   thread B: create_param
# ->   thread B: convert BN_BLINDING #2, r == NULL: 0
# ->   thread B: invert BN_BLINDING #2, r == NULL: 0
```

</details>

- `signed 1, verified 1` ở cả hai thread và cả hai chế độ: blinding riêng hay chung đều không đổi kết quả.
- Chế độ `alive`: A tạo `BN_BLINDING` `#1`, tức `rsa->blinding`, và dùng nó với `r == NULL: 1`. B là một thread khác còn sống (`pthread_equal(A, B) = 0`), nên `rsa_get_blinding` tạo `mt_blinding` (`thread B: create_param`, nhãn `#2`). B dùng `#2` với `r == NULL: 0`, tức $A_i$ được chép ra ngoài cấu trúc.
- Chế độ `join`: B không nhận `mt_blinding`. Nó dùng `#1` với `r == NULL: 1`, như thể nó là A, và không có lần `create_param` thứ hai. Lý do là `pthread_equal(A, B) = 1`: B được tạo sau khi A đã join, và nhận lại descriptor của A từ cache của glibc. Việc này vô hại, vì A không còn dùng `#1` nữa.

> Câu "thread khác dùng `mt_blinding`" chỉ đúng khi hai thread có `pthread_t` khác nhau. OpenSSL nhận ra thread bằng `pthread_t`, và glibc dùng lại giá trị đó cho thread mới sau khi thread cũ đã join.

## 9. Định dạng lưu private key

File private key chứa tám số của mục 3 trong cấu trúc RSAPrivateKey của PKCS#1, mã hóa DER. OpenSSL 3.0.2 mặc định bọc cấu trúc này trong PrivateKeyInfo của PKCS#8, rồi ghi ra PEM: phần thân base64 kẹp giữa dòng `-----BEGIN` và dòng `-----END` ([public-key.md](../public-key/public-key.md) mục 6.1). Khi có passphrase, cấu trúc ngoài cùng là EncryptedPrivateKeyInfo, hoặc là dạng PEM cũ có header `DEK-Info`. Cách đọc tag, length và INTEGER của DER ở [public-key.md](../public-key/public-key.md) mục 9. Mục này chỉ đi vào các cấu trúc riêng của private key. Note về ASN.1 sẽ ở `security/asn1/`.

### 9.1. Bốn dạng file

Nhãn PEM cho biết cấu trúc nằm trong phần thân:

<div align="center">

| Nhãn PEM | Cấu trúc trong phần thân | Chuẩn | Mã hóa |
|:---|:---|:---|:---|
| `PRIVATE KEY` | PrivateKeyInfo (PKCS#8), bọc một RSAPrivateKey | RFC 5208 mục 5, RFC 7468 mục 10 | không |
| `RSA PRIVATE KEY` | RSAPrivateKey (PKCS#1) | RFC 8017 phụ lục A.1.2 | không |
| `ENCRYPTED PRIVATE KEY` | EncryptedPrivateKeyInfo (PKCS#8) | RFC 5208 mục 6, RFC 7468 mục 11 | PBES2 của RFC 8018 |
| `RSA PRIVATE KEY` có header `Proc-Type` và `DEK-Info` | RSAPrivateKey đã mã hóa, không có lớp ASN.1 nào bọc ngoài | RFC 1421 mục 4.6.1 cho hai header | `EVP_BytesToKey` của OpenSSL |

</div>

RFC 7468 chỉ định nghĩa nhãn `PRIVATE KEY` và `ENCRYPTED PRIVATE KEY`, không có nhãn `RSA PRIVATE KEY`. RFC 7468 mục 2 còn nói rằng, khác với PEM cũ của RFC 1421, dạng văn bản của nó không cho phép header. Hai dạng `RSA PRIVATE KEY` là dạng cũ mà OpenSSL vẫn đọc và ghi (mục 9.3).

Ngoài `example/private.pem`, note có hai file khóa mẫu đã mã hóa với passphrase `test-passphrase`. Salt và IV được chọn ngẫu nhiên ở mỗi lần ghi, nên hai file được tạo một lần bằng các lệnh dưới đây rồi giữ cố định. Các lab đọc file có sẵn trong `example/`. Chạy lại các lệnh này sẽ cho file khác byte:

```bash
# Encrypted PKCS#8: PBES2 + PBKDF2-HMAC-SHA256 (2048 iterations) + AES-256-CBC
openssl pkey -in example/private.pem -aes256 -passout pass:test-passphrase \
    -out example/private-encrypted.pem
# Legacy encrypted PEM: BEGIN RSA PRIVATE KEY + Proc-Type + DEK-Info
openssl rsa -in example/private.pem -aes256 -traditional -passout pass:test-passphrase \
    -out example/private-legacy-encrypted.pem
chmod 600 example/private-encrypted.pem example/private-legacy-encrypted.pem
```

### 9.2. PKCS#8 và PKCS#1

PrivateKeyInfo của RFC 5208 mục 5 có bốn trường:

$$
\begin{aligned}
&\texttt{PrivateKeyInfo ::= SEQUENCE \{} \\
&\quad \texttt{version INTEGER,} \\
&\quad \texttt{privateKeyAlgorithm AlgorithmIdentifier,} \\
&\quad \texttt{privateKey OCTET STRING,} \\
&\quad \texttt{attributes [0] IMPLICIT Attributes OPTIONAL \}}
\end{aligned}
$$

RFC 5208 đòi `version` bằng 0, nhưng OpenSSL 3.0.2 không kiểm trường này (lab ở cuối mục). `privateKeyAlgorithm` là OID `rsaEncryption` kèm tham số NULL. `privateKey` là một OCTET STRING, và với RSA thì nội dung của nó là DER của một RSAPrivateKey. RFC 5958 đổi tên cấu trúc thành OneAsymmetricKey và thêm trường `publicKey` tùy chọn: `version` bằng 1 khi có trường này, bằng 0 khi không. RSAPrivateKey của RFC 8017 phụ lục A.1.2 là một SEQUENCE gồm `version` rồi tám số theo đúng thứ tự ở bảng mục 3. RFC 8017 đòi `version` bằng 0 với khóa hai thừa số, và bằng 1 khi có thêm `otherPrimeInfos` cho các thừa số từ thứ ba trở đi.

Script dưới đây giải base64 của `example/private.pem` ra 1216 byte DER, cho `openssl asn1parse` in lớp ngoài, rồi in lớp RSAPrivateKey bên trong OCTET STRING bằng `-strparse 22`. Sau đó nó in mỗi TLV một dòng, với offset tính từ đầu file DER, byte header đọc bằng `xxd`, và với mỗi INTEGER thì số bit cùng việc nội dung có bắt đầu bằng byte dấu `00` không. Dòng cuối tính lại kích thước file PEM từ kích thước DER:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# PKCS#8 PrivateKeyInfo of example/private.pem: the outer TLVs, the
# RSAPrivateKey inside the OCTET STRING, then one row per TLV with its
# absolute offset in the DER file, header bytes, content length, end offset
# and the first content bytes. For an INTEGER it prints the bit length and
# whether the content starts with a 00 sign byte.
# Run from the note directory: bash format_pkcs8.sh
# The DER is the base64 body between the BEGIN and END lines.
sed '1d;$d' example/private.pem | openssl base64 -d -out format_pkcs8.der
# Long hex values are cut to their first 8 digits.
short() { sed 's/ *$//; s/\(:[0-9A-F]\{8\}\)[0-9A-F]\{3,\}$/\1.../'; }
openssl asn1parse -i -inform DER -in format_pkcs8.der | short
echo "-- strparse 22 (inner RSAPrivateKey, offsets relative to its start):"
openssl asn1parse -i -inform DER -in format_pkcs8.der -strparse 22 | short

# The OCTET STRING content starts after its header: offset 22 + hl.
oct_line=$(openssl asn1parse -inform DER -in format_pkcs8.der | grep 'OCTET STRING')
oct_off=$(echo "$oct_line" | sed 's/^ *\([0-9]*\):.*/\1/')
oct_hl=$(echo "$oct_line" | sed 's/.*hl=\([0-9]*\).*/\1/')
base=$((oct_off + oct_hl))
echo "-- OCTET STRING content starts at $oct_off + $oct_hl = $base"
tail -c +$((base + 1)) format_pkcs8.der > format_inner.der

# asn1parse prints "off:d=depth hl=header_len l=content_len ..."
tlv_rows() {
    openssl asn1parse -inform DER -in "$1" \
        | sed 's/^ *\([0-9]*\):d=\([0-9]*\) *hl=\([0-9]*\) l= *\([0-9]*\) \([a-z]*\): *\([A-Z ]*[A-Z]\).*/\1 \2 \3 \4 \6/' \
        | awk -v base="$2" -v depth="$3" '{ $1 += base; $2 += depth; print }'
}
names=(none version n e d p q dP dQ qInv)
i=0
{ tlv_rows format_pkcs8.der 0 0; tlv_rows format_inner.der "$base" 2; } | sort -n -k1,1 -s \
    | while read -r off depth hl len name; do
        hdr=$(xxd -p -s "$off" -l "$hl" format_pkcs8.der)
        nfirst=2
        if [ "$len" -lt 2 ]; then
            nfirst=$len
        fi
        first=$(xxd -p -s $((off + hl)) -l "$nfirst" format_pkcs8.der)
        if [ "$nfirst" -eq 0 ]; then
            first="-"
        fi
        extra=""
        if [ "$depth" -ge 3 ] && [ "$name" = "INTEGER" ]; then
            i=$((i + 1))
            # value bytes without a leading 00, then bits of the top byte
            skip=0
            if [ "$len" -gt 1 ] && [ "${first:0:2}" = "00" ]; then
                skip=1
            fi
            top=$((16#$(xxd -p -s $((off + hl + skip)) -l 1 format_pkcs8.der)))
            bits=$(( (len - skip - 1) * 8 ))
            while [ "$top" -gt 0 ]; do
                bits=$((bits + 1))
                top=$((top >> 1))
            done
            extra=" ${names[$i]} bits=$bits sign00=$skip"
            if [ "$i" -eq 1 ]; then
                extra=" version"
            fi
        fi
        printf 'off %4d d=%d header %-8s hl %d content %4d end %4d %-12s first %s%s\n' \
            "$off" "$depth" "$hdr" "$hl" "$len" $((off + hl + len)) "$name" "$first" "$extra"
    done

# PEM size from the DER size: base64 groups of 3 bytes -> 4 chars,
# 64 chars per line, each line ends with \n, plus the BEGIN and END lines.
der=$(wc -c < format_pkcs8.der)
b64=$(( (der + 2) / 3 * 4 ))
lines=$(( (b64 + 63) / 64 ))
begin="-----BEGIN PRIVATE KEY-----"
end="-----END PRIVATE KEY-----"
pem=$(( ${#begin} + 1 + b64 + lines + ${#end} + 1 ))
echo "der $der = 4 + $((der - 4)); inner RSAPrivateKey $(wc -c < format_inner.der)"
echo "base64 chars 4 * ceil($der / 3) = $b64, lines ceil($b64 / 64) = $lines"
echo "pem ${#begin}+1 + $b64 + $lines + ${#end}+1 = $pem; file $(wc -c < example/private.pem)"
```

</details>

<details>
<summary>Output</summary>

```bash
bash format_pkcs8.sh
# ->     0:d=0  hl=4 l=1212 cons: SEQUENCE
# ->     4:d=1  hl=2 l=   1 prim:  INTEGER           :00
# ->     7:d=1  hl=2 l=  13 cons:  SEQUENCE
# ->     9:d=2  hl=2 l=   9 prim:   OBJECT            :rsaEncryption
# ->    20:d=2  hl=2 l=   0 prim:   NULL
# ->    22:d=1  hl=4 l=1190 prim:  OCTET STRING      [HEX DUMP]:308204A2...
# -> -- strparse 22 (inner RSAPrivateKey, offsets relative to its start):
# ->     0:d=0  hl=4 l=1186 cons: SEQUENCE
# ->     4:d=1  hl=2 l=   1 prim:  INTEGER           :00
# ->     7:d=1  hl=4 l= 257 prim:  INTEGER           :B20FB6A4...
# ->   268:d=1  hl=2 l=   3 prim:  INTEGER           :010001
# ->   273:d=1  hl=4 l= 256 prim:  INTEGER           :29F53FF1...
# ->   533:d=1  hl=3 l= 129 prim:  INTEGER           :C01D0BE2...
# ->   665:d=1  hl=3 l= 129 prim:  INTEGER           :ED466389...
# ->   797:d=1  hl=3 l= 128 prim:  INTEGER           :25EAD5B8...
# ->   928:d=1  hl=3 l= 128 prim:  INTEGER           :33CC5100...
# ->  1059:d=1  hl=3 l= 128 prim:  INTEGER           :74E162EF...
# -> -- OCTET STRING content starts at 22 + 4 = 26
# -> off    0 d=0 header 308204bc hl 4 content 1212 end 1216 SEQUENCE     first 0201
# -> off    4 d=1 header 0201     hl 2 content    1 end    7 INTEGER      first 00
# -> off    7 d=1 header 300d     hl 2 content   13 end   22 SEQUENCE     first 0609
# -> off    9 d=2 header 0609     hl 2 content    9 end   20 OBJECT       first 2a86
# -> off   20 d=2 header 0500     hl 2 content    0 end   22 NULL         first -
# -> off   22 d=1 header 048204a6 hl 4 content 1190 end 1216 OCTET STRING first 3082
# -> off   26 d=2 header 308204a2 hl 4 content 1186 end 1216 SEQUENCE     first 0201
# -> off   30 d=3 header 0201     hl 2 content    1 end   33 INTEGER      first 00 version
# -> off   33 d=3 header 02820101 hl 4 content  257 end  294 INTEGER      first 00b2 n bits=2048 sign00=1
# -> off  294 d=3 header 0203     hl 2 content    3 end  299 INTEGER      first 0100 e bits=17 sign00=0
# -> off  299 d=3 header 02820100 hl 4 content  256 end  559 INTEGER      first 29f5 d bits=2046 sign00=0
# -> off  559 d=3 header 028181   hl 3 content  129 end  691 INTEGER      first 00c0 p bits=1024 sign00=1
# -> off  691 d=3 header 028181   hl 3 content  129 end  823 INTEGER      first 00ed q bits=1024 sign00=1
# -> off  823 d=3 header 028180   hl 3 content  128 end  954 INTEGER      first 25ea dP bits=1022 sign00=0
# -> off  954 d=3 header 028180   hl 3 content  128 end 1085 INTEGER      first 33cc dQ bits=1022 sign00=0
# -> off 1085 d=3 header 028180   hl 3 content  128 end 1216 INTEGER      first 74e1 qInv bits=1023 sign00=0
# -> der 1216 = 4 + 1212; inner RSAPrivateKey 1190
# -> base64 chars 4 * ceil(1216 / 3) = 1624, lines ceil(1624 / 64) = 26
# -> pem 27+1 + 1624 + 26 + 25+1 = 1704; file 1704
```

</details>

Bảng byte của 1216 byte DER, lấy từ các dòng `off` của Output:

<div align="center">

| Offset | Header + nội dung (byte) | Byte đầu | Trường | Ghi chú |
|---:|---:|:---|:---|:---|
| 0 | 4 + 1212 | `30 82 04 bc` | SEQUENCE PrivateKeyInfo | hết ở byte 1216, cuối DER |
| 4 | 2 + 1 | `02 01 00` | `version` = 0 | RFC 5208 đòi bằng 0 |
| 7 | 2 + 13 | `30 0d` | SEQUENCE `privateKeyAlgorithm` | |
| 9 | 2 + 9 | `06 09 2a 86 48 86 f7 0d 01 01 01` | OID `rsaEncryption` | 1.2.840.113549.1.1.1 |
| 20 | 2 + 0 | `05 00` | NULL | tham số của thuật toán |
| 22 | 4 + 1190 | `04 82 04 a6` | OCTET STRING `privateKey` | nội dung là DER của RSAPrivateKey |
| 26 | 4 + 1186 | `30 82 04 a2` | SEQUENCE RSAPrivateKey | offset 0 của `-strparse 22` |
| 30 | 2 + 1 | `02 01 00` | `version` = 0 | khóa hai thừa số |
| 33 | 4 + 257 | `02 82 01 01 00 b2` | $n$, 2048 bit | có `00` vì `b2` có bit cao bằng 1 |
| 294 | 2 + 3 | `02 03 01 00 01` | $e$ = 65537 | |
| 299 | 4 + 256 | `02 82 01 00 29 f5` | $d$, 2046 bit | `29` nhỏ hơn `80`, không có `00` |
| 559 | 3 + 129 | `02 81 81 00 c0` | $p$, 1024 bit | có `00` |
| 691 | 3 + 129 | `02 81 81 00 ed` | $q$, 1024 bit | có `00` |
| 823 | 3 + 128 | `02 81 80 25 ea` | $d_P$, 1022 bit | không có `00` |
| 954 | 3 + 128 | `02 81 80 33 cc` | $d_Q$, 1022 bit | không có `00` |
| 1085 | 3 + 128 | `02 81 80 74 e1` | $q_{Inv}$, 1023 bit | hết ở byte 1216 |

</div>

- Ba dạng length đều có mặt: một byte khi nhỏ hơn 128 (`0d`, `09`, `03`), `81 xx` cho 128-255 ($p$, $q$, $d_P$, $d_Q$, $q_{Inv}$), và `82 xx xx` cho 256-65535 ($n$, $d$, các SEQUENCE và OCTET STRING). Vì vậy header dài 2, 3 hay 4 byte ([public-key.md](../public-key/public-key.md) mục 9.1).
- `sign00=1` chỉ ở $n$, $p$ và $q$, ba số có bit cao của byte đầu bằng 1. INTEGER của DER là số bù hai, nên số dương như vậy cần thêm byte `00` phía trước ([public-key.md](../public-key/public-key.md) mục 9.3). $d$, $d_P$, $d_Q$ và $q_{Inv}$ ngắn hơn modulus của chúng vài bit, nên byte đầu nhỏ hơn `80` và không cần byte dấu.
- `asn1parse` in giá trị INTEGER đã bỏ byte dấu: $n$ in là `:B20FB6A4...`, dù nội dung bắt đầu bằng `00 b2`.
- OCTET STRING kết thúc đúng ở byte 1216, nên không có trường `attributes`. $q_{Inv}$ cũng kết thúc ở byte 1216, nên không có `otherPrimeInfos`.
- Kích thước PEM: 1216 byte DER thành $4 \cdot \lceil 1216 / 3 \rceil = 1624$ ký tự base64, chia thành $\lceil 1624 / 64 \rceil = 26$ dòng, tức thêm 26 byte `\n`. Dòng BEGIN dài 28 byte và dòng END dài 26 byte, tính cả `\n`. Tổng 28 + 1624 + 26 + 26 = 1704 đúng bằng kích thước file.

Dạng PKCS#1 của cùng khóa chính là phần nội dung của OCTET STRING. Script dưới đây ghi `example/private.pem` ra PKCS#1 bằng `-traditional`, giải base64, rồi so từng byte với 1190 byte nội dung OCTET STRING mà script trên đã cắt ra. Nó cũng kiểm hai lệnh ghi DER, `pkey -outform DER` và `pkcs8 -topk8 -nocrypt -outform DER`, ghi ra cấu trúc nào:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# PKCS#1 is the inner structure of PKCS#8: write example/private.pem as
# PKCS#1 with -traditional, decode its base64 body, and compare it byte for
# byte with the content of the PKCS#8 OCTET STRING (DER offset 26 to the end).
# Also checks what pkey -outform DER and pkcs8 -topk8 -outform DER write.
# Run from the note directory after format_pkcs8.sh: bash format_pkcs1.sh
openssl pkey -in example/private.pem -traditional -out format_pkcs1.pem
head -1 format_pkcs1.pem
tail -1 format_pkcs1.pem
sed '1d;$d' format_pkcs1.pem | openssl base64 -d -out format_pkcs1.der
# format_inner.der is the OCTET STRING content cut out by format_pkcs8.sh
echo "pkcs1 der $(wc -c < format_pkcs1.der) bytes, octet string content $(wc -c < format_inner.der) bytes"
cmp format_pkcs1.der format_inner.der && echo "cmp: identical"
p8=$(wc -c < format_pkcs8.der)
p1=$(wc -c < format_pkcs1.der)
echo "wrapper = $p8 - $p1 = $((p8 - p1)) bytes"
echo "  = SEQUENCE header 4 + version 3 + AlgorithmIdentifier 15 + OCTET STRING header 4 = $((4 + 3 + 15 + 4))"
xxd -g1 -l 26 format_pkcs8.der
# pkey -outform DER writes PKCS#1, not PKCS#8 (i2d_PrivateKey prefers "type-specific")
openssl pkey -in example/private.pem -outform DER -out format_pkey_der.der
cmp format_pkey_der.der format_pkcs1.der && echo "pkey -outform DER: same bytes as PKCS#1"
# pkcs8 -topk8 -nocrypt -outform DER writes the PKCS#8 DER
openssl pkcs8 -topk8 -nocrypt -in example/private.pem -outform DER -out format_p8_der.der
cmp format_p8_der.der format_pkcs8.der && echo "pkcs8 -topk8 -nocrypt -outform DER: same bytes as PKCS#8"
```

</details>

<details>
<summary>Output</summary>

```bash
bash format_pkcs1.sh
# -> -----BEGIN RSA PRIVATE KEY-----
# -> -----END RSA PRIVATE KEY-----
# -> pkcs1 der 1190 bytes, octet string content 1190 bytes
# -> cmp: identical
# -> wrapper = 1216 - 1190 = 26 bytes
# ->   = SEQUENCE header 4 + version 3 + AlgorithmIdentifier 15 + OCTET STRING header 4 = 26
# -> 00000000: 30 82 04 bc 02 01 00 30 0d 06 09 2a 86 48 86 f7  0......0...*.H..
# -> 00000010: 0d 01 01 01 05 00 04 82 04 a6                    ..........
# -> pkey -outform DER: same bytes as PKCS#1
# -> pkcs8 -topk8 -nocrypt -outform DER: same bytes as PKCS#8
```

</details>

- `cmp: identical`: 1190 byte của PKCS#1 trùng với nội dung OCTET STRING.
- `wrapper = 1216 - 1190 = 26 bytes`: PKCS#8 chỉ thêm 26 byte, gồm header SEQUENCE `30 82 04 bc` (4 byte), `version` `02 01 00` (3 byte), AlgorithmIdentifier `30 0d 06 09 ... 05 00` (2 + 13 = 15 byte) và header OCTET STRING `04 82 04 a6` (4 byte). Dòng `xxd` in đúng 26 byte này. Chỉ hai trường length trong đó phụ thuộc vào khóa.
- `pkey -outform DER: same bytes as PKCS#1`: cùng lệnh `pkey`, ghi PEM thì ra PKCS#8 nhưng ghi DER thì ra PKCS#1. Đường DER gọi `i2d_PrivateKey`, hàm này thử cấu trúc `"type-specific"` trước `"PrivateKeyInfo"` ([i2d_evp.c L95-L105](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/i2d_evp.c#L95-L105)).
- `pkcs8 -topk8 -nocrypt -outform DER: same bytes as PKCS#8`: lệnh này ghi thẳng PrivateKeyInfo ([apps/pkcs8.c L234-L243](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/pkcs8.c#L234-L243)).

> Muốn có DER dạng PKCS#8 thì dùng `openssl pkcs8 -topk8 -nocrypt -outform DER`. `openssl pkey -outform DER` cho DER dạng PKCS#1, khác cấu trúc với PEM của chính lệnh đó.

Khóa mẫu có hai thừa số, nên `version` bằng 0 và không có `otherPrimeInfos`. Khóa multi-prime (mục 2.1) dùng nốt hai phần này. RFC 8017 phụ lục A.1.2 định nghĩa phần thêm như sau:

$$
\begin{aligned}
&\texttt{Version ::= INTEGER \{ two-prime(0), multi(1) \}} \\
&\texttt{OtherPrimeInfos ::= SEQUENCE SIZE(1..MAX) OF OtherPrimeInfo} \\
&\texttt{OtherPrimeInfo ::= SEQUENCE \{} \\
&\quad \texttt{prime INTEGER,} \\
&\quad \texttt{exponent INTEGER,} \\
&\quad \texttt{coefficient INTEGER \}}
\end{aligned}
$$

Theo RFC 8017, `version` phải bằng 1 khi có `otherPrimeInfos`, và khi `version` bằng 1 thì `otherPrimeInfos` phải có ít nhất một phần tử. Mỗi `OtherPrimeInfo` giữ bộ ba $(r_i, d_i, t_i)$ của một thừa số, theo thứ tự $i = 3, \ldots, u$ (mục 3): `prime` là $r_i$, `exponent` là $d_i$, `coefficient` là $t_i$. OpenSSL khai báo đúng cấu trúc này trong template ASN.1. Trường cuối của RSAPrivateKey là `prime_infos`, kiểu `ASN1_SEQUENCE_OF_OPT` ([rsa_asn1.c L51-L68](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_asn1.c#L51-L68)).

Script dưới đây sinh một khóa 2048 bit ba thừa số mới, ghi ra PKCS#1 bằng `-traditional`, rồi giải base64 ra DER. Nó in DER bằng `openssl asn1parse`, rồi in mỗi TLV một dòng như `format_pkcs8.sh`. Chương trình C++ đi kèm đọc mười một số bằng `EVP_PKEY_get_bn_param` và kiểm $r_1 r_2 r_3 = n$. Nó tính lại $d_3$ và $t_3$ từ các số khác, rồi so với file. Cuối cùng script sinh thêm 50 khóa và đếm số khóa theo từng giá trị. Phần đếm này tách điều luôn đúng khỏi điều đổi theo khóa. Mỗi lần chạy là một khóa mới, nên giá trị và offset dưới đây chỉ là của một lần chạy:

<details>
<summary>Code</summary>

```cpp
// Read the eleven numbers of a three-prime RSA private key, show how OpenSSL
// names them against RFC 8017, check that p * q * r3 = n, and recompute
// d3 = d mod (r3 - 1) and t3 = (p * q)^-1 mod r3 from the other numbers.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra multi_prime.cpp -o multi_prime -lcrypto && bash multi_prime.sh
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <cstdio>
#include <cstdlib>
#include <string>

struct field_t {
    const char* name;
    const char* param;
    const char* asn1;
};

// RFC 8017 A.1.2 field names; p and q are r1 and r2 of RFC 8017 3.2.
static const field_t fields[] = {
    {"n", OSSL_PKEY_PARAM_RSA_N, "modulus"},
    {"e", OSSL_PKEY_PARAM_RSA_E, "publicExponent"},
    {"d", OSSL_PKEY_PARAM_RSA_D, "privateExponent"},
    {"p", OSSL_PKEY_PARAM_RSA_FACTOR1, "prime1"},
    {"q", OSSL_PKEY_PARAM_RSA_FACTOR2, "prime2"},
    {"r3", OSSL_PKEY_PARAM_RSA_FACTOR3, "otherPrimeInfos[0].prime"},
    {"dP", OSSL_PKEY_PARAM_RSA_EXPONENT1, "exponent1"},
    {"dQ", OSSL_PKEY_PARAM_RSA_EXPONENT2, "exponent2"},
    {"d3", OSSL_PKEY_PARAM_RSA_EXPONENT3, "otherPrimeInfos[0].exponent"},
    {"qInv", OSSL_PKEY_PARAM_RSA_COEFFICIENT1, "coefficient"},
    {"t3", OSSL_PKEY_PARAM_RSA_COEFFICIENT2, "otherPrimeInfos[0].coefficient"},
};
static const int n_fields = sizeof(fields) / sizeof(fields[0]);

static void die(const char* what) {
    std::fprintf(stderr, "error: %s\n", what);
    std::exit(1);
}

static const char* yes_no(bool v) {
    return v ? "yes" : "no";
}

static BIGNUM* new_bn() {
    BIGNUM* bn = BN_new();
    if (bn == nullptr)
        die("BN_new");
    return bn;
}

static void ok(int rc, const char* what) {
    if (rc != 1)
        die(what);
}

// First 8 hex digits, as openssl asn1parse prints them after a cut.
static std::string top_hex(const BIGNUM* bn) {
    char* s = BN_bn2hex(bn);
    if (s == nullptr)
        die("BN_bn2hex");
    std::string out = s;
    OPENSSL_free(s);
    if (out.size() > 8)
        out = out.substr(0, 8) + "...";
    return out;
}

static bool all_ok = true;

static void report(const char* what, bool v) {
    std::printf("%s: %s\n", what, yes_no(v));
    if (!v)
        all_ok = false;
}

int main(int argc, char** argv) {
    if (argc != 2)
        die("usage: multi_prime <private.pem>");
    FILE* f = std::fopen(argv[1], "r");
    if (f == nullptr)
        die("open");
    EVP_PKEY* pkey = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    if (pkey == nullptr)
        die("PEM_read_PrivateKey");

    BIGNUM* v[n_fields] = {};
    for (int i = 0; i < n_fields; i++) {
        if (EVP_PKEY_get_bn_param(pkey, fields[i].param, &v[i]) != 1)
            die(fields[i].param);
        std::printf("%-4s param %-16s field %-30s %4d bits %s\n", fields[i].name, fields[i].param,
                    fields[i].asn1, BN_num_bits(v[i]), top_hex(v[i]).c_str());
    }
    BIGNUM* extra = nullptr;
    bool has_r4 = EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_FACTOR4, &extra) == 1;
    ERR_clear_error();
    std::printf("param %s present: %s\n", OSSL_PKEY_PARAM_RSA_FACTOR4, yes_no(has_r4));

    BIGNUM *n = v[0], *e = v[1], *d = v[2], *p = v[3], *q = v[4], *r3 = v[5];
    BIGNUM *dp = v[6], *dq = v[7], *d3 = v[8], *qinv = v[9], *t3 = v[10];

    // rsa_gen.c splits the modulus bits evenly, the first (bits % primes)
    // primes get one bit more.
    int bits = BN_num_bits(n);
    int quo = bits / 3;
    int rmd = bits % 3;
    int want[3];
    for (int i = 0; i < 3; i++)
        want[i] = i < rmd ? quo + 1 : quo;
    std::printf("bit split %d / 3: expected %d %d %d, actual p q r3: %d %d %d\n", bits, want[0],
                want[1], want[2], BN_num_bits(p), BN_num_bits(q), BN_num_bits(r3));
    report("bits match the split",
           BN_num_bits(p) == want[0] && BN_num_bits(q) == want[1] && BN_num_bits(r3) == want[2]);
    report("p > q > r3", BN_cmp(p, q) > 0 && BN_cmp(q, r3) > 0);

    BN_CTX* ctx = BN_CTX_new();
    BIGNUM *t = new_bn(), *pq = new_bn(), *p1 = new_bn(), *q1 = new_bn(), *s1 = new_bn();
    BIGNUM *phi = new_bn(), *g = new_bn(), *lam = new_bn(), *calc = new_bn();

    ok(BN_mul(pq, p, q, ctx), "mul");
    ok(BN_mul(t, pq, r3, ctx), "mul");
    report("p * q * r3 == n", BN_cmp(t, n) == 0);

    ok(BN_sub(p1, p, BN_value_one()), "sub");
    ok(BN_sub(q1, q, BN_value_one()), "sub");
    ok(BN_sub(s1, r3, BN_value_one()), "sub");
    ok(BN_mod(t, d, p1, ctx), "mod");
    report("dP == d mod (p - 1)", BN_cmp(t, dp) == 0);
    ok(BN_mod(t, d, q1, ctx), "mod");
    report("dQ == d mod (q - 1)", BN_cmp(t, dq) == 0);
    ok(BN_mod_mul(t, qinv, q, p, ctx), "mod_mul");
    report("qInv * q mod p == 1", BN_is_one(t));

    // The two numbers RFC 8017 adds for the third prime.
    ok(BN_mod(calc, d, s1, ctx), "mod");
    report("recomputed d3 = d mod (r3 - 1) equals file", BN_cmp(calc, d3) == 0);
    ok(BN_mod_mul(t, e, d3, s1, ctx), "mod_mul");
    report("e * d3 mod (r3 - 1) == 1", BN_is_one(t));
    if (BN_mod_inverse(calc, pq, r3, ctx) == nullptr)
        die("inverse p * q mod r3");
    report("recomputed t3 = (p * q)^-1 mod r3 equals file", BN_cmp(calc, t3) == 0);
    report("t3 < r3", BN_cmp(t3, r3) < 0);

    // The legacy path inverts e modulo phi = (p - 1)(q - 1)(r3 - 1).
    ok(BN_mul(phi, p1, q1, ctx), "mul");
    ok(BN_mul(phi, phi, s1, ctx), "mul");
    if (BN_mod_inverse(calc, e, phi, ctx) == nullptr)
        die("inverse e mod phi");
    report("d == e^-1 mod phi", BN_cmp(calc, d) == 0);
    // lambda = lcm(p - 1, q - 1, r3 - 1)
    ok(BN_gcd(g, p1, q1, ctx), "gcd");
    ok(BN_div(lam, nullptr, p1, g, ctx), "div");
    ok(BN_mul(lam, lam, q1, ctx), "mul");
    ok(BN_gcd(g, lam, s1, ctx), "gcd");
    ok(BN_div(lam, nullptr, lam, g, ctx), "div");
    ok(BN_mul(lam, lam, s1, ctx), "mul");
    ok(BN_mul(t, e, d, ctx), "mul");
    ok(BN_mod(t, t, lam, ctx), "mod");
    report("e * d mod lambda == 1", BN_is_one(t));

    std::printf("all relations hold: %s\n", yes_no(all_ok));
    return all_ok ? 0 : 1;
}
```

```bash
#!/bin/bash
# Three-prime RSA key in PKCS#1: generate a fresh 2048-bit key, write it with
# -traditional, parse the DER, print one row per TLV (offset, header bytes,
# content length, end offset, first content bytes, bits), recompute with ./multi_prime, then
# repeat for 50 more keys and count which properties change.
# Build and run:
#   g++ -std=c++17 -O2 -Wall -Wextra multi_prime.cpp -o multi_prime -lcrypto && bash multi_prime.sh
gen() {
    openssl genpkey -quiet -algorithm RSA -pkeyopt rsa_keygen_bits:2048 \
        -pkeyopt rsa_keygen_primes:3 -out "$1.pem"
    openssl pkey -in "$1.pem" -traditional -out "$1_pkcs1.pem"
    sed '1d;$d' "$1_pkcs1.pem" | openssl base64 -d -out "$1.der"
}
# asn1parse prints "off:d=depth hl=header_len l=content_len ..."
tlv_rows() {
    openssl asn1parse -inform DER -in "$1" \
        | sed 's/^ *\([0-9]*\):d=\([0-9]*\) *hl=\([0-9]*\) l= *\([0-9]*\) \([a-z]*\): *\([A-Z]*\).*/\1 \2 \3 \4 \6/'
}
# bit length of an INTEGER: content bytes without a leading 00, then the top byte
int_bits() {
    local off=$1 hl=$2 len=$3 skip=0 top bits
    if [ "$len" -gt 1 ] && [ "$(xxd -p -s $((off + hl)) -l 1 "$4")" = "00" ]; then
        skip=1
    fi
    top=$((16#$(xxd -p -s $((off + hl + skip)) -l 1 "$4")))
    bits=$(( (len - skip - 1) * 8 ))
    while [ "$top" -gt 0 ]; do
        bits=$((bits + 1))
        top=$((top >> 1))
    done
    echo "$bits $skip"
}

gen multi_prime
openssl pkey -in multi_prime.pem -noout -text | head -1
head -1 multi_prime_pkcs1.pem
echo "pkcs1 der $(wc -c < multi_prime.der) bytes"
# Long hex values are cut to their first 8 digits.
openssl asn1parse -i -inform DER -in multi_prime.der \
    | sed 's/ *$//; s/\(:[0-9A-F]\{8\}\)[0-9A-F]\{3,\}$/\1.../'

top_names=(version n e d p q dP dQ qInv)
info_names=(r3 d3 t3)
i=0
j=0
tlv_rows multi_prime.der | while read -r off depth hl len name; do
    hdr=$(xxd -p -s "$off" -l "$hl" multi_prime.der)
    nfirst=2
    if [ "$len" -lt 2 ]; then
        nfirst=$len
    fi
    first=$(xxd -p -s $((off + hl)) -l "$nfirst" multi_prime.der)
    label=""
    if [ "$name" = "SEQUENCE" ]; then
        case $depth in
            0) label="RSAPrivateKey" ;;
            1) label="otherPrimeInfos" ;;
            2) label="OtherPrimeInfo" ;;
        esac
    elif [ "$depth" -eq 1 ] && [ "$i" -eq 0 ]; then
        label="version=$(xxd -p -s $((off + hl)) -l "$len" multi_prime.der)"
        i=1
    else
        read -r bits skip <<<"$(int_bits "$off" "$hl" "$len" multi_prime.der)"
        if [ "$depth" -eq 1 ]; then
            label="${top_names[$i]} bits=$bits sign00=$skip"
            i=$((i + 1))
        else
            label="${info_names[$j]} bits=$bits sign00=$skip"
            j=$((j + 1))
        fi
    fi
    printf 'off %4d d=%d header %-8s hl %d content %4d end %4d %-8s first %-4s %s\n' \
        "$off" "$depth" "$hdr" "$hl" "$len" $((off + hl + len)) "$name" "$first" "$label"
done

./multi_prime multi_prime_pkcs1.pem

# 50 more keys: each key prints one line per property, then the lines are
# counted. A property that every key shares gives one line with count 50.
echo "-- 50 more keys: number of keys per value"
for k in $(seq 50); do
    gen multi_prime_loop
    rows=$(tlv_rows multi_prime_loop.der)
    echo "version $(openssl asn1parse -inform DER -in multi_prime_loop.der | sed -n '2s/.*://p')"
    echo "OtherPrimeInfo count $(awk '$2 == 2 && $5 == "SEQUENCE"' <<<"$rows" | wc -l)"
    ./multi_prime multi_prime_loop_pkcs1.pem | sed -n 's/^bit split.*actual /bits /p; /^all relations hold/p'
    # d is the fourth INTEGER of RSAPrivateKey
    echo "d content $(awk '$2 == 1 && $5 == "INTEGER" && ++c == 4 { print $4 }' <<<"$rows")"
    echo "otherPrimeInfos at $(awk '$2 == 1 && $5 == "SEQUENCE" { print $1 }' <<<"$rows")"
    echo "der $(wc -c < multi_prime_loop.der)"
done | LC_ALL=C sort | uniq -c
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra multi_prime.cpp -o multi_prime -lcrypto && bash multi_prime.sh
# -> Private-Key: (2048 bit, 3 primes)
# -> -----BEGIN RSA PRIVATE KEY-----
# -> pkcs1 der 1245 bytes
# ->     0:d=0  hl=4 l=1241 cons: SEQUENCE
# ->     4:d=1  hl=2 l=   1 prim:  INTEGER           :01
# ->     7:d=1  hl=4 l= 257 prim:  INTEGER           :A25EBA5F...
# ->   268:d=1  hl=2 l=   3 prim:  INTEGER           :010001
# ->   273:d=1  hl=4 l= 256 prim:  INTEGER           :74CB18DA...
# ->   533:d=1  hl=2 l=  86 prim:  INTEGER           :078907A8...
# ->   621:d=1  hl=2 l=  86 prim:  INTEGER           :06F62E65...
# ->   709:d=1  hl=2 l=  86 prim:  INTEGER           :06D93FB1...
# ->   797:d=1  hl=2 l=  86 prim:  INTEGER           :06114B1E...
# ->   885:d=1  hl=2 l=  86 prim:  INTEGER           :01173311...
# ->   973:d=1  hl=4 l= 268 cons:  SEQUENCE
# ->   977:d=2  hl=4 l= 264 cons:   SEQUENCE
# ->   981:d=3  hl=2 l=  86 prim:    INTEGER           :031861F3...
# ->  1069:d=3  hl=2 l=  86 prim:    INTEGER           :027E970A...
# ->  1157:d=3  hl=2 l=  86 prim:    INTEGER           :902B9DA3...
# -> off    0 d=0 header 308204d9 hl 4 content 1241 end 1245 SEQUENCE first 0201 RSAPrivateKey
# -> off    4 d=1 header 0201     hl 2 content    1 end    7 INTEGER  first 01   version=01
# -> off    7 d=1 header 02820101 hl 4 content  257 end  268 INTEGER  first 00a2 n bits=2048 sign00=1
# -> off  268 d=1 header 0203     hl 2 content    3 end  273 INTEGER  first 0100 e bits=17 sign00=0
# -> off  273 d=1 header 02820100 hl 4 content  256 end  533 INTEGER  first 74cb d bits=2047 sign00=0
# -> off  533 d=1 header 0256     hl 2 content   86 end  621 INTEGER  first 0789 p bits=683 sign00=0
# -> off  621 d=1 header 0256     hl 2 content   86 end  709 INTEGER  first 06f6 q bits=683 sign00=0
# -> off  709 d=1 header 0256     hl 2 content   86 end  797 INTEGER  first 06d9 dP bits=683 sign00=0
# -> off  797 d=1 header 0256     hl 2 content   86 end  885 INTEGER  first 0611 dQ bits=683 sign00=0
# -> off  885 d=1 header 0256     hl 2 content   86 end  973 INTEGER  first 0117 qInv bits=681 sign00=0
# -> off  973 d=1 header 3082010c hl 4 content  268 end 1245 SEQUENCE first 3082 otherPrimeInfos
# -> off  977 d=2 header 30820108 hl 4 content  264 end 1245 SEQUENCE first 0256 OtherPrimeInfo
# -> off  981 d=3 header 0256     hl 2 content   86 end 1069 INTEGER  first 0318 r3 bits=682 sign00=0
# -> off 1069 d=3 header 0256     hl 2 content   86 end 1157 INTEGER  first 027e d3 bits=682 sign00=0
# -> off 1157 d=3 header 0256     hl 2 content   86 end 1245 INTEGER  first 0090 t3 bits=680 sign00=1
# -> n    param n                field modulus                        2048 bits A25EBA5F...
# -> e    param e                field publicExponent                   17 bits 010001
# -> d    param d                field privateExponent                2047 bits 74CB18DA...
# -> p    param rsa-factor1      field prime1                          683 bits 078907A8...
# -> q    param rsa-factor2      field prime2                          683 bits 06F62E65...
# -> r3   param rsa-factor3      field otherPrimeInfos[0].prime        682 bits 031861F3...
# -> dP   param rsa-exponent1    field exponent1                       683 bits 06D93FB1...
# -> dQ   param rsa-exponent2    field exponent2                       683 bits 06114B1E...
# -> d3   param rsa-exponent3    field otherPrimeInfos[0].exponent     682 bits 027E970A...
# -> qInv param rsa-coefficient1 field coefficient                     681 bits 01173311...
# -> t3   param rsa-coefficient2 field otherPrimeInfos[0].coefficient  680 bits 902B9DA3...
# -> param rsa-factor4 present: no
# -> bit split 2048 / 3: expected 683 683 682, actual p q r3: 683 683 682
# -> bits match the split: yes
# -> p > q > r3: yes
# -> p * q * r3 == n: yes
# -> dP == d mod (p - 1): yes
# -> dQ == d mod (q - 1): yes
# -> qInv * q mod p == 1: yes
# -> recomputed d3 = d mod (r3 - 1) equals file: yes
# -> e * d3 mod (r3 - 1) == 1: yes
# -> recomputed t3 = (p * q)^-1 mod r3 equals file: yes
# -> t3 < r3: yes
# -> d == e^-1 mod phi: yes
# -> e * d mod lambda == 1: yes
# -> all relations hold: yes
# -> -- 50 more keys: number of keys per value
# ->      50 OtherPrimeInfo count 1
# ->      50 all relations hold: yes
# ->      50 bits p q r3: 683 683 682
# ->      34 d content 256
# ->      16 d content 257
# ->       1 der 1242
# ->       2 der 1243
# ->      13 der 1244
# ->      26 der 1245
# ->       8 der 1246
# ->       1 otherPrimeInfos at 971
# ->       6 otherPrimeInfos at 972
# ->      28 otherPrimeInfos at 973
# ->      15 otherPrimeInfos at 974
# ->      50 version 01
```

</details>

Bảng byte của phần thêm, lấy từ các dòng `off` của Output:

<div align="center">

| Offset | Header + nội dung (byte) | Byte đầu | Trường | Ghi chú |
|---:|---:|:---|:---|:---|
| 4 | 2 + 1 | `02 01 01` | `version` = 1 | `multi(1)`, khóa mẫu có `02 01 00` |
| 973 | 4 + 268 | `30 82 01 0c` | SEQUENCE OF `otherPrimeInfos` | ngay sau $q_{Inv}$, hết ở byte 1245 |
| 977 | 4 + 264 | `30 82 01 08` | SEQUENCE `OtherPrimeInfo` | phần tử duy nhất, hết ở byte 1245 |
| 981 | 2 + 86 | `02 56 03 18` | `prime` = $r_3$, 682 bit | byte đầu chỉ mang 2 bit |
| 1069 | 2 + 86 | `02 56 02 7e` | `exponent` = $d_3$, 682 bit | $d \bmod (r_3 - 1)$ |
| 1157 | 2 + 86 | `02 56 00 90` | `coefficient` = $t_3$, 680 bit | có `00` vì `90` có bit cao bằng 1 |

</div>

- `Private-Key: (2048 bit, 3 primes)` là dòng đầu của `openssl pkey -text`: khóa có ba thừa số. `-----BEGIN RSA PRIVATE KEY-----` là nhãn PEM của PKCS#1 (mục 9.1). `pkcs1 der 1245 bytes` là kích thước DER, bằng `end` của dòng `off 0`.
- Khối `asn1parse` có 15 TLV. `INTEGER :01` ở offset 4 là `version`. Sau $q_{Inv}$ ở offset 885 có thêm hai SEQUENCE lồng nhau, rồi ba INTEGER ở độ sâu 3. `asn1parse` in SEQUENCE OF thành `SEQUENCE`, vì cả hai đều có tag `30` (header `3082010c`).
- Ở khóa này, các dòng `off` có header `0256` cho mọi thừa số và số CRT. Length `56` là 86, nhỏ hơn 128, nên chỉ cần một byte ([public-key.md](../public-key/public-key.md) mục 9.1). Ở khóa mẫu, $p$ dài 1024 bit và cần header `02 81 81` cùng byte dấu `00`.
- `p bits=683 sign00=0` và `q bits=683 sign00=0`: 683 bit là 85 byte cộng 3 bit, nên byte đầu chỉ mang 3 bit. OpenSSL đặt hai bit cao của mỗi thừa số bằng 1 ([bn_prime.c L486](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L486)). Vì vậy byte đầu của $p$, $q$ là `06` hay `07`, và của $r_3$ (682 bit) là `03`. Thừa số của khóa 2048 bit ba thừa số không bao giờ cần byte dấu.
- `t3 bits=680 sign00=1`: 680 bit lấp đầy 85 byte, và `90` có bit cao bằng 1. DER thêm `00`, nên $t_3$ vẫn dài 86 byte ([public-key.md](../public-key/public-key.md) mục 9.3). Một số nhỏ hơn $r_3$ không bao giờ cần quá 86 byte.
- Cột `end` của `otherPrimeInfos`, `OtherPrimeInfo` và $t_3$ đều là 1245, cuối DER. Vậy chỉ có một `OtherPrimeInfo`, và không còn byte nào sau nó.
- Mười một dòng `param` ghi tên ngắn, tên tham số OpenSSL, tên trường RFC, số bit và 8 chữ số hex đầu. Hex đầu khớp với giá trị `asn1parse` in ra. OpenSSL đánh số thừa số từ $p$ và số mũ từ $d_P$. Vì vậy $r_3$ là `rsa-factor3` và $d_3$ là `rsa-exponent3`, cùng chỉ số với RFC.
- Hệ số thì khác: dãy tên bắt đầu từ $q_{Inv}$ là `rsa-coefficient1` ([rsa_mp_names.c L63-L76](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_mp_names.c#L63-L76)). OpenSSL đẩy $q_{Inv}$ vào dãy trước, rồi tới $t_i$ của từng thừa số thêm ([rsa_lib.c L857-L870](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_lib.c#L857-L870)), và gán tên theo thứ tự đó ([rsa_backend.c L156-L166](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_backend.c#L156-L166)). Vì vậy $t_3$ là `rsa-coefficient2`: chỉ số của hệ số kém chỉ số trong RFC một đơn vị.
- `param rsa-factor4 present: no`: khóa không có thừa số thứ tư.
- `bit split 2048 / 3: expected 683 683 682`: đường legacy chia $b = 2048$ bit đều cho ba thừa số. Phần dư 2 dồn cho hai thừa số đầu, nên $\ell$ là 683, 683 và 682 ([rsa_gen.c L116-L121](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L116-L121), mục 2.2). `bits match the split: yes`: số bit thật đúng như vậy.
- `p > q > r3: yes`: đường legacy đổi chỗ để $p > q$ ([rsa_gen.c L314-L318](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L314-L318)). $r_3$ không tham gia phép đổi chỗ. Nó nhỏ nhất chỉ vì ngắn hơn một bit (mục 2.2).
- `p * q * r3 == n: yes`: $n$ là tích của cả ba thừa số. Ba dòng `dP`, `dQ`, `qInv` cho thấy năm số của dạng hai thừa số giữ nguyên định nghĩa ở mục 3.
- `recomputed d3 = d mod (r3 - 1) equals file: yes` là định nghĩa ở RFC 8017 phụ lục A.1.2. `e * d3 mod (r3 - 1) == 1: yes` là điều kiện ở RFC 8017 mục 3.2. OpenSSL tính $d_3$ đúng bằng $d \bmod (r_3 - 1)$ ([rsa_gen.c L371-L379](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L371-L379)).
- `recomputed t3 = (p * q)^-1 mod r3 equals file: yes` và `t3 < r3: yes`: $t_3$ là nghịch đảo của tích mọi thừa số đứng trước, không phải của riêng $q$. Lúc sinh khóa, OpenSSL lưu tích đó vào `pinfo->pp` trước khi nhân thêm $r_3$ ([rsa_gen.c L305-L307](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L305-L307)). Sau đó nó lấy nghịch đảo theo $r_3$ ([rsa_gen.c L398-L406](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L398-L406)). Phép đổi chỗ $p$, $q$ không đổi tích này.
- Lúc đọc file có `version` bằng 1, OpenSSL tính lại `pp` từ $p$, $q$ và các $r_i$ ([rsa_asn1.c L40-L46](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_asn1.c#L40-L46), [rsa_mp.c L61-L98](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_mp.c#L61-L98)).
- `d == e^-1 mod phi: yes`: đường legacy lấy nghịch đảo theo $\varphi(n) = (p - 1)(q - 1)(r_3 - 1)$ ([rsa_gen.c L322-L354](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_gen.c#L322-L354), mục 2.4). `e * d mod lambda == 1: yes`: điều kiện của RFC 8017 mục 3.2 vẫn đúng, vì $\lambda(n)$ là ước của $\varphi(n)$.
- Khối `50 more keys` đếm số khóa theo từng giá trị. Bốn dòng có số đếm 50 là điều luôn đúng: `version 01`, đúng một `OtherPrimeInfo`, số bit 683, 683, 682, và mọi quan hệ đều đúng.
- `d content` là 256 ở 34 khóa và 257 ở 16 khóa. $d$ có đủ 2048 bit thì byte đầu từ `80` trở lên, nên DER thêm `00`. Khóa ở trên có $d$ 2047 bit, nên $d$ dài 256 byte.
- $d_P$, $d_Q$, $q_{Inv}$, $d_3$ và $t_3$ ngắn đi một byte khi giá trị nhỏ hơn $2^{679}$. 85 byte chỉ chứa được số dương tới $2^{679} - 1$, vì bit cao là bit dấu. Mỗi byte thêm hay bớt dời mọi offset phía sau. Vì vậy `otherPrimeInfos at` chạy từ 971 tới 974, và `der` từ 1242 tới 1246.

> Bộ đọc RSAPrivateKey không dừng ở $q_{Inv}$. Khi `version` bằng 1, phần còn lại là `otherPrimeInfos`, và offset của mọi trường sau $d$ đổi theo khóa. Bộ đọc phải đi theo length của từng TLV, không dùng offset cố định.

RFC 5208 đòi `version` của PrivateKeyInfo bằng 0, và RFC 8017 đòi `version` của RSAPrivateKey bằng 0 với khóa hai thừa số. Chương trình dưới đây thử xem OpenSSL kiểm những gì khi đọc. Nó chép DER của `example/private.pem` thành mười file, mỗi file sai đúng một chỗ. Thêm vào đó là bản gốc `orig` và ca đối chứng `pss_no_null`. Khi thêm byte, nó tăng cả ba length bao ngoài ở offset 2, 24 và 28, để file chỉ có đúng một lỗi. OID không liên quan được chọn là `sha256WithRSAEncryption` (1.2.840.113549.1.1.11). OID này dài bằng `rsaEncryption`, nên chỉ byte cuối đổi. Nó là OID của một thuật toán ký, không phải của một loại khóa. Length bị tăng là length của SEQUENCE RSAPrivateKey, nằm trong OCTET STRING. Lớp ngoài vẫn đúng, nên lỗi chỉ lộ ra khi parse lớp trong. `pss_no_null` dùng OID `rsassaPss` và bỏ luôn tham số NULL.

Script chạy `openssl pkey -noout` trên từng file, ở dạng DER và ở dạng PEM của cùng các byte. Lệnh này chỉ in một lý do chung (mục 9.4). Vì vậy chương trình giải mã lại từng file bằng `d2i_PKCS8_PRIV_KEY_INFO` rồi `EVP_PKCS82PKEY`, và in mọi lỗi kèm số dòng. Khóa nào được nhận thì script ghi lại bằng `openssl pkcs8 -topk8`, rồi so với file vào và với file gốc:

<details>
<summary>Code</summary>

```cpp
// What a PKCS#8 reader checks: writes copies of the DER of
// example/private.pem with one defect each, then decodes one file with
// d2i_PKCS8_PRIV_KEY_INFO and EVP_PKCS82PKEY and prints every error with
// its reason, source line and data. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra der_err.cpp -o der_err -lcrypto && bash der_err.sh
// ./der_err        writes der_err_<tag>.der, one line per file
// ./der_err FILE   decodes FILE through the API
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/objects.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;

// DER offsets from the byte table of section 9.2
const size_t outer_len = 2;    // 04 bc in 30 82 04 bc: PrivateKeyInfo
const size_t p8_version = 6;   // 00 in 02 01 00
const size_t algid_len = 8;    // 0d in 30 0d: AlgorithmIdentifier
const size_t oid_last = 19;    // last byte of OID 06 09 2a 86 48 86 f7 0d 01 01 01
const size_t octet_len = 24;   // 04 a6 in 04 82 04 a6: privateKey
const size_t rsa_len = 28;     // 04 a2 in 30 82 04 a2: RSAPrivateKey
const size_t rsa_version = 32; // 00 in 02 01 00
const size_t e_header = 294;   // 02 in 02 03 01 00 01

static bytes read_der(const char* path) {
    FILE* f = std::fopen(path, "r");
    char* name = nullptr;
    char* header = nullptr;
    unsigned char* data = nullptr;
    long len = 0;
    PEM_read(f, &name, &header, &data, &len);
    std::fclose(f);
    bytes der(data, data + len);
    OPENSSL_free(name);
    OPENSSL_free(header);
    OPENSSL_free(data);
    return der;
}

// Adds delta to a two-byte length (the bytes after 82).
static void add_to_len2(bytes& der, size_t at, int delta) {
    int v = der[at] * 256 + der[at + 1] + delta;
    der[at] = (unsigned char)(v >> 8);
    der[at + 1] = (unsigned char)(v & 0xff);
}

// Inserts one byte inside RSAPrivateKey and grows the three enclosing lengths.
static void insert_inner(bytes& der, size_t at, unsigned char b) {
    der.insert(der.begin() + at, b);
    add_to_len2(der, outer_len, 1);
    add_to_len2(der, octet_len, 1);
    add_to_len2(der, rsa_len, 1);
}

static void write_file(const std::string& tag, const bytes& der, const char* what) {
    std::string path = "der_err_" + tag + ".der";
    FILE* f = std::fopen(path.c_str(), "wb");
    std::fwrite(der.data(), 1, der.size(), f);
    std::fclose(f);
    std::printf("%-11s %4zu bytes  %s\n", tag.c_str(), der.size(), what);
}

static void write_all() {
    const bytes base = read_der("example/private.pem");
    write_file("orig", base, "unchanged");

    bytes d = base;
    d[p8_version] = 1;
    write_file("p8_v1", d, "off 6: PrivateKeyInfo version 00 -> 01");
    d[p8_version] = 2;
    write_file("p8_v2", d, "off 6: PrivateKeyInfo version 00 -> 02");

    d = base;
    d[rsa_version] = 1;
    write_file("rsa_v1", d, "off 32: RSAPrivateKey version 00 -> 01");
    d[rsa_version] = 2;
    write_file("rsa_v2", d, "off 32: RSAPrivateKey version 00 -> 02");

    d = base;
    d[oid_last] = 0x0a;
    write_file("oid_pss", d, "off 19: OID ...1.1.1 -> ...1.1.10 rsassaPss, NULL kept");
    d[oid_last] = 0x0b;
    write_file("oid_sha256", d, "off 19: OID ...1.1.1 -> ...1.1.11 sha256WithRSAEncryption");

    d = base;
    d[oid_last] = 0x0a;
    d.erase(d.begin() + oid_last + 1, d.begin() + oid_last + 3);
    d[algid_len] = 0x0b;
    add_to_len2(d, outer_len, -2);
    write_file("pss_no_null", d, "off 19: rsassaPss and off 20: 05 00 removed (control)");

    d = base;
    d[e_header + 1] = 4;
    insert_inner(d, e_header + 2, 0x00);
    write_file("e_pad", d, "off 294: e 02 03 01 00 01 -> 02 04 00 01 00 01");

    d = base;
    d[rsa_version - 1] = 2;
    insert_inner(d, rsa_version, 0x00);
    write_file("rsa_v_pad", d, "off 30: RSAPrivateKey version 02 01 00 -> 02 02 00 00");

    d = base;
    d.push_back(0x05);
    d.push_back(0x00);
    write_file("trail", d, "off 1216: 05 00 after the outer SEQUENCE");

    d = base;
    add_to_len2(d, rsa_len, 1);
    write_file("rsa_len", d, "off 28: RSAPrivateKey length 04 a2 -> 04 a3 (1187)");
}

// One line per queued error: reason (file:line) data
static void print_errors() {
    const char* file = nullptr;
    const char* data = nullptr;
    int line = 0;
    int flags = 0;
    unsigned long code;
    while ((code = ERR_get_error_all(&file, &line, nullptr, &data, &flags)) != 0) {
        const char* base = std::strrchr(file, '/');
        if (base == nullptr)
            base = file;
        else
            base++;
        const char* reason = ERR_reason_error_string(code);
        if (reason == nullptr)
            reason = "?";
        std::string extra;
        if ((flags & ERR_TXT_STRING) != 0 && data != nullptr && data[0] != '\0')
            extra = std::string(" ") + data;
        std::printf("    %s (%s:%d)%s\n", reason, base, line, extra.c_str());
    }
}

static void decode(const char* path) {
    FILE* f = std::fopen(path, "rb");
    bytes der(4096);
    size_t len = std::fread(der.data(), 1, der.size(), f);
    std::fclose(f);

    const unsigned char* p = der.data();
    PKCS8_PRIV_KEY_INFO* p8 = d2i_PKCS8_PRIV_KEY_INFO(nullptr, &p, (long)len);
    if (p8 == nullptr) {
        std::printf("  api: d2i_PKCS8_PRIV_KEY_INFO failed\n");
        print_errors();
        return;
    }
    const ASN1_OBJECT* oid = nullptr;
    PKCS8_pkey_get0(&oid, nullptr, nullptr, nullptr, p8);
    std::printf("  api: d2i_PKCS8_PRIV_KEY_INFO read %ld of %zu bytes, oid %s; EVP_PKCS82PKEY ",
                (long)(p - der.data()), len, OBJ_nid2ln(OBJ_obj2nid(oid)));

    ERR_clear_error();
    EVP_PKEY* pkey = EVP_PKCS82PKEY(p8);
    if (pkey != nullptr) {
        std::printf("ok: %s %d bits\n", EVP_PKEY_get0_type_name(pkey), EVP_PKEY_get_bits(pkey));
        EVP_PKEY_free(pkey);
    } else {
        std::printf("failed\n");
    }
    print_errors();
    PKCS8_PRIV_KEY_INFO_free(p8);
}

int main(int argc, char** argv) {
    if (argc == 1)
        write_all();
    else
        decode(argv[1]);
    return 0;
}
```

```bash
#!/bin/bash
# der_err.sh: writes the mutated files, then for each one runs openssl pkey
# on the DER and on the same bytes as PEM, rewrites an accepted key as
# PKCS#8 and compares it with the input and the original, then decodes the
# file through the API. Build and run:
#   g++ -std=c++17 -O2 -Wall -Wextra der_err.cpp -o der_err -lcrypto && bash der_err.sh
./der_err
# keep reason and file:line of each error line, drop the per-process prefix
reasons() {
    sed -n -E 's/^[0-9A-F]+:error:[0-9A-F]+:[^:]+:[^:]+:([^:]+):\.\.\/[a-z_/]*\/([a-z_0-9]+\.c:[0-9]+):.*/\1 (\2)/p' | paste -sd ' ' -
}
for tag in orig p8_v1 p8_v2 rsa_v1 rsa_v2 oid_pss oid_sha256 pss_no_null e_pad rsa_v_pad trail rsa_len; do
    der=der_err_$tag.der
    pem=der_err_$tag.pem
    { echo "-----BEGIN PRIVATE KEY-----"; openssl base64 -in "$der"; echo "-----END PRIVATE KEY-----"; } > "$pem"
    der_err=$(openssl pkey -inform DER -in "$der" -noout 2>&1)
    der_rc=$?
    pem_err=$(openssl pkey -in "$pem" -noout 2>&1)
    pem_rc=$?
    der_why=$(echo "$der_err" | reasons)
    pem_why=$(echo "$pem_err" | reasons)
    pem_cmp="differs: exit $pem_rc $pem_why"
    if [ "$der_rc" = "$pem_rc" ] && [ "$der_why" = "$pem_why" ]; then
        pem_cmp="same"
    fi
    rewrite=""
    if [ "$der_rc" = 0 ]; then
        openssl pkcs8 -topk8 -nocrypt -inform DER -in "$der" -outform DER -out der_err_rewrite.der
        if cmp -s der_err_rewrite.der "$der"; then
            rewrite=", rewrite = input"
        elif cmp -s der_err_rewrite.der der_err_orig.der; then
            rewrite=", rewrite = orig"
        else
            rewrite=", rewrite = neither"
        fi
    fi
    echo "== $tag: cli exit $der_rc${der_why:+ $der_why}$rewrite; pem $pem_cmp"
    ./der_err "$der"
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra der_err.cpp -o der_err -lcrypto && bash der_err.sh
# -> orig        1216 bytes  unchanged
# -> p8_v1       1216 bytes  off 6: PrivateKeyInfo version 00 -> 01
# -> p8_v2       1216 bytes  off 6: PrivateKeyInfo version 00 -> 02
# -> rsa_v1      1216 bytes  off 32: RSAPrivateKey version 00 -> 01
# -> rsa_v2      1216 bytes  off 32: RSAPrivateKey version 00 -> 02
# -> oid_pss     1216 bytes  off 19: OID ...1.1.1 -> ...1.1.10 rsassaPss, NULL kept
# -> oid_sha256  1216 bytes  off 19: OID ...1.1.1 -> ...1.1.11 sha256WithRSAEncryption
# -> pss_no_null 1214 bytes  off 19: rsassaPss and off 20: 05 00 removed (control)
# -> e_pad       1217 bytes  off 294: e 02 03 01 00 01 -> 02 04 00 01 00 01
# -> rsa_v_pad   1217 bytes  off 30: RSAPrivateKey version 02 01 00 -> 02 02 00 00
# -> trail       1218 bytes  off 1216: 05 00 after the outer SEQUENCE
# -> rsa_len     1216 bytes  off 28: RSAPrivateKey length 04 a2 -> 04 a3 (1187)
# -> == orig: cli exit 0, rewrite = input; pem same
# ->   api: d2i_PKCS8_PRIV_KEY_INFO read 1216 of 1216 bytes, oid rsaEncryption; EVP_PKCS82PKEY ok: RSA 2048 bits
# -> == p8_v1: cli exit 0, rewrite = orig; pem same
# ->   api: d2i_PKCS8_PRIV_KEY_INFO read 1216 of 1216 bytes, oid rsaEncryption; EVP_PKCS82PKEY ok: RSA 2048 bits
# -> == p8_v2: cli exit 0, rewrite = orig; pem same
# ->   api: d2i_PKCS8_PRIV_KEY_INFO read 1216 of 1216 bytes, oid rsaEncryption; EVP_PKCS82PKEY ok: RSA 2048 bits
# -> == rsa_v1: cli exit 1 unsupported (store_result.c:151); pem same
# ->   api: d2i_PKCS8_PRIV_KEY_INFO read 1216 of 1216 bytes, oid rsaEncryption; EVP_PKCS82PKEY failed
# ->     unsupported (decoder_lib.c:101) No supported data to decode.  Input type: DER, Input structure: PrivateKeyInfo
# ->     aux error (tasn_dec.c:481) Type=RSAPrivateKey
# ->     RSA lib (rsa_backend.c:569)
# ->     private key decode error (evp_pkey.c:51)
# -> == rsa_v2: cli exit 0, rewrite = input; pem same
# ->   api: d2i_PKCS8_PRIV_KEY_INFO read 1216 of 1216 bytes, oid rsaEncryption; EVP_PKCS82PKEY ok: RSA 2048 bits
# -> == oid_pss: cli exit 1 unsupported (store_result.c:151); pem same
# ->   api: d2i_PKCS8_PRIV_KEY_INFO read 1216 of 1216 bytes, oid rsassaPss; EVP_PKCS82PKEY failed
# ->     unsupported (decoder_lib.c:101) No supported data to decode.  Input type: DER, Input structure: PrivateKeyInfo
# ->     invalid pss parameters (rsa_backend.c:544)
# ->     private key decode error (evp_pkey.c:51)
# -> == oid_sha256: cli exit 1 unsupported (store_result.c:151); pem same
# ->   api: d2i_PKCS8_PRIV_KEY_INFO read 1216 of 1216 bytes, oid sha256WithRSAEncryption; EVP_PKCS82PKEY failed
# ->     unsupported (decoder_lib.c:101) No supported data to decode.  Input type: DER, Input structure: PrivateKeyInfo
# ->     unsupported algorithm (p_lib.c:1534)
# ->     unsupported private key algorithm (evp_pkey.c:41) TYPE=sha256WithRSAEncryption
# -> == pss_no_null: cli exit 0, rewrite = input; pem same
# ->   api: d2i_PKCS8_PRIV_KEY_INFO read 1214 of 1214 bytes, oid rsassaPss; EVP_PKCS82PKEY ok: RSA-PSS 2048 bits
# -> == e_pad: cli exit 0, rewrite = orig; pem same
# ->   api: d2i_PKCS8_PRIV_KEY_INFO read 1217 of 1217 bytes, oid rsaEncryption; EVP_PKCS82PKEY ok: RSA 2048 bits
# -> == rsa_v_pad: cli exit 1 unsupported (store_result.c:151); pem same
# ->   api: d2i_PKCS8_PRIV_KEY_INFO read 1217 of 1217 bytes, oid rsaEncryption; EVP_PKCS82PKEY failed
# ->     unsupported (decoder_lib.c:101) No supported data to decode.  Input type: DER, Input structure: PrivateKeyInfo
# ->     illegal padding (a_int.c:193)
# ->     nested asn1 error (tasn_dec.c:685) Field=version, Type=RSAPrivateKey
# ->     RSA lib (rsa_backend.c:569)
# ->     private key decode error (evp_pkey.c:51)
# -> == trail: cli exit 0, rewrite = orig; pem same
# ->   api: d2i_PKCS8_PRIV_KEY_INFO read 1216 of 1218 bytes, oid rsaEncryption; EVP_PKCS82PKEY ok: RSA 2048 bits
# -> == rsa_len: cli exit 1 unsupported (store_result.c:151); pem same
# ->   api: d2i_PKCS8_PRIV_KEY_INFO read 1216 of 1216 bytes, oid rsaEncryption; EVP_PKCS82PKEY failed
# ->     unsupported (decoder_lib.c:101) No supported data to decode.  Input type: DER, Input structure: PrivateKeyInfo
# ->     too long (asn1_lib.c:95)
# ->     bad object header (tasn_dec.c:1188)
# ->     nested asn1 error (tasn_dec.c:349) Type=RSAPrivateKey
# ->     RSA lib (rsa_backend.c:569)
# ->     private key decode error (evp_pkey.c:51)
```

</details>

Mỗi lỗi và chỗ OpenSSL quyết định:

<div align="center">

| Trường hợp | OpenSSL làm gì | Dòng source |
|:---|:---|:---|
| `version` PKCS#8 bằng 1 hay 2 | Nhận, ghi lại thành 0 | [p8_pkey.c L29-L34](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/p8_pkey.c#L29-L34), [decode_der2key.c L108-L112](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/decode_der2key.c#L108-L112) |
| `version` RSAPrivateKey bằng 1 | Từ chối: thiếu `otherPrimeInfos` | [rsa_asn1.c L40-L45](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_asn1.c#L40-L45), [rsa_mp.c L68-L71](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_mp.c#L68-L71), [tasn_dec.c L472-L481](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/tasn_dec.c#L472-L481) |
| `version` RSAPrivateKey bằng 2 | Nhận, ghi lại vẫn là 2 | [rsa_asn1.c L41-L44](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_asn1.c#L41-L44), [L58](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_asn1.c#L58) |
| OID `rsassaPss`, tham số NULL | Từ chối: `invalid pss parameters` | [rsa_backend.c L541-L548](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_backend.c#L541-L548) |
| OID `rsassaPss`, không tham số (đối chứng) | Nhận, thành khóa RSA-PSS | [rsa_backend.c L543-L544](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_backend.c#L543-L544) |
| OID `sha256WithRSAEncryption` | Từ chối: không có loại khóa nào cho OID này | [decode_der2key.c L110](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/decode_der2key.c#L110), [evp_pkey.c L39-L44](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/evp_pkey.c#L39-L44), [p_lib.c L1528-L1538](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/p_lib.c#L1528-L1538) |
| $e$ thêm byte `00` thừa | Nhận, ghi lại không còn `00` | [x_bignum.c L115-L128](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/x_bignum.c#L115-L128) |
| `version` RSAPrivateKey thêm byte `00` thừa | Từ chối: `illegal padding` | [x_int64.c L197](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/x_int64.c#L197), [a_int.c L191-L195](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/a_int.c#L191-L195) |
| `05 00` sau SEQUENCE ngoài | Nhận, bỏ qua 2 byte thừa | [endecoder_common.c L96](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/endecoder_common.c#L96), [apps.c L970](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/lib/apps.c#L970) |
| Length RSAPrivateKey thừa 1 | Từ chối: `too long` | [asn1_lib.c L94-L95](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/asn1_lib.c#L94-L95), [tasn_dec.c L1177-L1179](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/tasn_dec.c#L1177-L1179) |

</div>

- Mười hai dòng đầu là các file chương trình ghi ra, với offset lấy từ bảng byte ở trên. `e_pad` và `rsa_v_pad` dài 1217 byte vì có thêm một byte `00`. `trail` dài 1218 byte vì có thêm `05 00` ở cuối.
- `pss_no_null` dài 1214 byte vì bỏ cặp `05 00`. Chương trình giảm length của AlgorithmIdentifier từ `0d` xuống `0b`, và length ngoài cùng giảm 2.
- Dòng `==` bắt đầu bằng `cli exit`, mã thoát của `openssl pkey -inform DER -noout`. Theo sau là lý do và số dòng của từng dòng lỗi, script chỉ giữ hai phần này.
- `rewrite` chỉ có khi khóa được nhận. `= input` nghĩa là bản ghi lại giống file vào từng byte. `= orig` nghĩa là bản ghi lại giống file gốc.
- `pem same` có ở cả 12 file: bọc cùng các byte trong PEM cho cùng mã thoát và cùng lý do.
- Mọi file hỏng đều cho đúng một dòng `unsupported (store_result.c:151)`. Decoder chạy `der2key_decode` giữa `ERR_set_mark` và `ERR_pop_to_mark`. Hàm này vẫn trả về thành công khi không dựng được khóa, nên lỗi parse bị xóa ([decode_der2key.c L268-L273](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/decode_der2key.c#L268-L273), [decoder_lib.c L954-L982](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/encode_decode/decoder_lib.c#L954-L982)).
- Khi không decoder nào dựng được khóa, decoder `der2obj` chuyển nguyên DER cho store ([file_store_any2obj.c L83-L106](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/storemgmt/file_store_any2obj.c#L83-L106)). Store thử khóa, cert, CRL và PKCS#12, mỗi lần giữa hai mark. Không loại nào khớp thì nó báo `unsupported` ([store_result.c L129-L151](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/store/store_result.c#L129-L151)).
- Dòng `api` in số byte `d2i_PKCS8_PRIV_KEY_INFO` đã đọc và OID nó thấy. Hàm này đọc được cả 12 file. Lớp PKCS#8 chỉ kiểm khung: INTEGER, AlgorithmIdentifier, OCTET STRING, rồi `[0]` tùy chọn ([p8_pkey.c L29-L34](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/p8_pkey.c#L29-L34)).
- Ca hỏng nào cũng có dòng lỗi đầu là `No supported data to decode.` ở `decoder_lib.c:101`. `EVP_PKCS82PKEY` thử decoder trước, và decoder chỉ để lại dòng này ([evp_pkey.c L84-L89](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/evp_pkey.c#L84-L89), [decoder_lib.c L99-L104](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/encode_decode/decoder_lib.c#L99-L104)).
- Sau đó `EVP_PKCS82PKEY` chạy đường cũ `evp_pkcs82pkey_legacy`. Đường này gọi cùng hàm `ossl_rsa_key_from_pkcs8` như decoder, nhưng không đặt mark, nên lý do thật còn lại. `private key decode error` ở `evp_pkey.c:51` là dòng nó thêm khi giải mã thất bại ([L49-L52](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/evp_pkey.c#L49-L52)).
- `p8_v1` và `p8_v2`: OpenSSL nhận cả hai. Template đọc `version` như một INTEGER bất kỳ. Trong `crypto/`, `providers/` và `apps/`, chỉ hàm ghi `PKCS8_pkey_set0` đụng tới trường này. Decoder chỉ so OID với loại khóa của nó ([decode_der2key.c L108-L112](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/decode_der2key.c#L108-L112)).
- `p8_v1` và `p8_v2` cho `rewrite = orig`: khóa không giữ `version` của PKCS#8, nên bản ghi lại có `version` bằng 0. RFC 5958 chỉ cho `version` bằng 1 khi có trường `publicKey`, mà template của OpenSSL không có trường này.
- `rsa_v1`: `version` bằng 1 báo rằng có `otherPrimeInfos`. Sau khi parse, `rsa_cb` gọi `ossl_rsa_multip_calc_product` ([rsa_asn1.c L40-L45](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_asn1.c#L40-L45)). Hàm này trả về 0 khi không có thừa số thêm ([rsa_mp.c L68-L71](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_mp.c#L68-L71)).
- Callback trả về 0, nên `asn1_item_embed_d2i` báo `aux error` ở `tasn_dec.c:481` ([L472-L481](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/tasn_dec.c#L472-L481)). `RSA lib` ở `rsa_backend.c:569` là `ossl_rsa_key_from_pkcs8` báo tiếp. Ở tag, dòng đó là 571 ([L567-L573](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_backend.c#L567-L573)).
- `rsa_v2`: `rsa_cb` chỉ so `version` với 1 ([rsa_asn1.c L41-L44](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_asn1.c#L41-L44)), nên 2 được đối xử như 0. `rewrite = input`: `version` là một trường của struct RSA ([L58](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_asn1.c#L58)), nên bản ghi lại vẫn mang số 2.
- `oid_pss`: `ossl_rsa_param_decode` nhận tham số vắng hoặc là SEQUENCE. Tham số NULL thì nó báo `invalid pss parameters` ([rsa_backend.c L541-L548](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_backend.c#L541-L548)). Dòng in ra là 544, ở tag là 546. RFC 4055 mục 3.1 cũng chỉ cho tham số vắng hoặc là RSASSA-PSS-params.
- `pss_no_null`: cùng OID nhưng không có tham số thì khóa được nhận thành `RSA-PSS 2048 bits`. Vậy `oid_pss` hỏng vì NULL, không phải vì OID.
- `oid_sha256`: decoder của RSA và RSA-PSS so OID với loại khóa của mình, rồi bỏ qua mà không báo lỗi ([decode_der2key.c L110](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/decode_der2key.c#L110)). Đường cũ gọi `EVP_PKEY_set_type` với NID của OID này.
- Không có phương thức nào cho NID đó, nên `pkey_set_type` báo `unsupported algorithm` ở `p_lib.c:1534`. Ở tag, dòng đó là 1536 ([L1528-L1538](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/p_lib.c#L1528-L1538)). `evp_pkey.c:41` thêm tên OID vào dòng lỗi ([L39-L44](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/evp_pkey.c#L39-L44)).
- `e_pad`: OpenSSL nhận $e$ có nội dung `00 01 00 01`. Kiểu `BIGNUM` đọc nội dung bằng `BN_bin2bn` và không kiểm byte đầu ([x_bignum.c L115-L128](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/x_bignum.c#L115-L128)). X.690 mục 8.3.2 cấm byte đầu toàn 0 khi bit cao của byte sau cũng bằng 0, kể cả ở BER.
- `e_pad` cho `rewrite = orig`: bản ghi lại dùng dạng ngắn nhất, nên byte `00` thừa biến mất.
- `rsa_v_pad`: cùng một byte `00` thừa, nhưng ở `version` thì bị từ chối. `version` có kiểu `INT32`, đọc qua `ossl_c2i_uint64_int` rồi `c2i_ibuf` ([x_int64.c L197](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/x_int64.c#L197), [a_int.c L624](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/a_int.c#L624)). `c2i_ibuf` báo `illegal padding` ([a_int.c L191-L195](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/a_int.c#L191-L195)).
- `nested asn1 error` ở `tasn_dec.c:685` ghi tên trường hỏng là `Field=version` ([L682-L686](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/tasn_dec.c#L682-L686)). Vậy OpenSSL kiểm byte `00` thừa ở `version`, nhưng không kiểm ở tám số của khóa. Cả tám số đều có kiểu `BIGNUM` hay `CBIGNUM`, và `CBIGNUM` cũng gọi `bn_c2i` ([rsa_asn1.c L59-L66](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_asn1.c#L59-L66), [x_bignum.c L139](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/x_bignum.c#L139)).
- `trail`: `d2i_PKCS8_PRIV_KEY_INFO` đọc 1216 trong 1218 byte và không báo lỗi. Hàm `d2i` đưa con trỏ tới byte kế tiếp, và người gọi phải tự so với độ dài.
- Decoder chỉ đọc TLV ngoài cùng, bằng `asn1_d2i_read_bio` ([endecoder_common.c L96](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/endecoder_common.c#L96)). `openssl pkey` dừng đọc ngay khi có khóa ([apps.c L970](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/lib/apps.c#L970)). Vì vậy 2 byte thừa không được xem tới, và bản ghi lại không còn chúng.
- `rsa_len`: header nói RSAPrivateKey dài 4 + 1187 = 1191 byte, nhưng OCTET STRING chỉ có 1190. `ASN1_get_object` báo `too long` ([asn1_lib.c L94-L95](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/asn1_lib.c#L94-L95)).
- `asn1_check_tlen` thêm `bad object header` ở `tasn_dec.c:1188`, tức dòng 1178 ở tag ([L1177-L1179](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/tasn_dec.c#L1177-L1179)). `nested asn1 error` ở `tasn_dec.c:349` cho biết lỗi nằm ở SEQUENCE `RSAPrivateKey` ([L346-L350](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/tasn_dec.c#L346-L350)).
- Số dòng trong output lệch so với tag ở ba file. `rsa_backend.c` và `p_lib.c` lệch -2. `tasn_dec.c` khớp tag ở dòng 349, 481 và 685, nhưng lệch +10 ở dòng 1188. Các số còn lại khớp tag, kể cả `decoder_lib.c:101`.

> OpenSSL 3.0.2 không kiểm `version` của PKCS#8, không kiểm byte `00` thừa trong tám số, và không kiểm byte thừa sau SEQUENCE ngoài. `version` RSAPrivateKey bằng 2 còn được chép nguyên sang file mới. `openssl pkey` đọc được một file chưa có nghĩa là file đó đúng DER.

### 9.3. Lệnh ghi ra từng dạng

Trong OpenSSL 3.0.2, mọi lệnh ghi khóa ra PEM đều ghi PKCS#8 nếu không có tùy chọn gì thêm (ghi ra DER thì khác, mục 9.2). `-traditional` chuyển sang PKCS#1. Thêm một cipher như `-aes256` thì PKCS#8 thành PKCS#8 mã hóa, còn PKCS#1 thành PEM mã hóa kiểu cũ. Script dưới đây chạy từng lệnh, in dòng đầu của output, và với output mã hóa thì in thêm thuật toán. Khóa sinh mới dài 1024 bit cho nhanh:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Which PEM label each OpenSSL 3.0.2 command writes, plain and encrypted.
# For an encrypted PKCS#8 output it also prints the algorithm OIDs and the
# PBKDF2 iteration count; for a legacy encrypted PEM, the DEK-Info header
# (its IV is random per run). New keys are 1024-bit for speed.
# Run from the note directory: bash format_which.sh
key=example/private.pem
pw="-passout pass:test-passphrase"
show() {
    local name="$1"
    shift
    "$@" > format_which.pem 2> /dev/null
    local info=""
    if grep -q '^DEK-Info' format_which.pem; then
        info=" | $(grep '^DEK-Info' format_which.pem)"
    elif grep -q 'BEGIN ENCRYPTED' format_which.pem; then
        local iter
        iter=$(openssl asn1parse -in format_which.pem | grep -m1 INTEGER | sed 's/.*://')
        info=" | $(openssl asn1parse -in format_which.pem | grep OBJECT \
            | sed 's/.*://' | paste -sd, -), iter $((16#$iter))"
    fi
    printf '%-34s %s%s\n' "$name" "$(head -1 format_which.pem)" "$info"
}
show "genrsa 1024" openssl genrsa 1024
show "genrsa -traditional 1024" openssl genrsa -traditional 1024
show "rsa" openssl rsa -in $key
show "rsa -traditional" openssl rsa -in $key -traditional
show "pkey" openssl pkey -in $key
show "pkey -traditional" openssl pkey -in $key -traditional
show "genpkey -algorithm RSA (1024)" openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:1024
show "pkcs8 -topk8 -nocrypt" openssl pkcs8 -topk8 -nocrypt -in $key
show "genrsa -aes256 1024" openssl genrsa -aes256 $pw 1024
show "rsa -aes256" openssl rsa -in $key -aes256 $pw
show "rsa -aes256 -traditional" openssl rsa -in $key -aes256 -traditional $pw
show "pkey -aes256" openssl pkey -in $key -aes256 $pw
show "pkcs8 -topk8 (default cipher)" openssl pkcs8 -topk8 -in $key $pw
```

</details>

<details>
<summary>Output</summary>

```bash
bash format_which.sh
# -> genrsa 1024                        -----BEGIN PRIVATE KEY-----
# -> genrsa -traditional 1024           -----BEGIN RSA PRIVATE KEY-----
# -> rsa                                -----BEGIN PRIVATE KEY-----
# -> rsa -traditional                   -----BEGIN RSA PRIVATE KEY-----
# -> pkey                               -----BEGIN PRIVATE KEY-----
# -> pkey -traditional                  -----BEGIN RSA PRIVATE KEY-----
# -> genpkey -algorithm RSA (1024)      -----BEGIN PRIVATE KEY-----
# -> pkcs8 -topk8 -nocrypt              -----BEGIN PRIVATE KEY-----
# -> genrsa -aes256 1024                -----BEGIN ENCRYPTED PRIVATE KEY----- | PBES2,PBKDF2,hmacWithSHA256,aes-256-cbc, iter 2048
# -> rsa -aes256                        -----BEGIN ENCRYPTED PRIVATE KEY----- | PBES2,PBKDF2,hmacWithSHA256,aes-256-cbc, iter 2048
# -> rsa -aes256 -traditional           -----BEGIN RSA PRIVATE KEY----- | DEK-Info: AES-256-CBC,E880AEB196267B556371B20A1C697D56
# -> pkey -aes256                       -----BEGIN ENCRYPTED PRIVATE KEY----- | PBES2,PBKDF2,hmacWithSHA256,aes-256-cbc, iter 2048
# -> pkcs8 -topk8 (default cipher)      -----BEGIN ENCRYPTED PRIVATE KEY----- | PBES2,PBKDF2,hmacWithSHA256,aes-256-cbc, iter 2048
```

</details>

IV trong dòng `DEK-Info` là ngẫu nhiên, nên đổi sau mỗi lần chạy. Dòng code quyết định từng kết quả:

<div align="center">

| Lệnh | Kết quả | Dòng quyết định |
|:---|:---|:---|
| `genrsa` | PKCS#8, hay PKCS#1 với `-traditional` | [genrsa.c L224-L231](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/genrsa.c#L224-L231) |
| `rsa` | như trên | [rsa.c L346-L360](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/rsa.c#L346-L360): `"PrivateKeyInfo"` hay `"pkcs1"` |
| `pkey` | như trên | [pkey.c L271-L288](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/pkey.c#L271-L288) |
| `genpkey` | PKCS#8, không có `-traditional` | [genpkey.c L191](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/genpkey.c#L191) |
| `pkcs8 -topk8` | PKCS#8 mã hóa, cipher mặc định AES-256-CBC | [pkcs8.c L214-L215](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/pkcs8.c#L214-L215) |
| PKCS#8 kèm cipher | PKCS#8 mã hóa bằng PBES2 | [encode_key2any.c L285-L287](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/encode_key2any.c#L285-L287), [L103-L123](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/encode_key2any.c#L103-L123) |
| PKCS#1 kèm cipher | PEM mã hóa kiểu cũ | [encode_key2any.c L395-L405](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/encode_key2any.c#L395-L405), [pem_lib.c L371-L386](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_lib.c#L371-L386) |

</div>

- `genrsa -aes256`, `rsa -aes256` và `pkey -aes256` đi qua encoder của provider tới `PKCS8_encrypt_ex(-1, cipher, ..., NULL, 0, 0, ...)`: salt và số vòng lặp đều để mặc định. `pkcs8 -topk8` tự dựng cùng bộ tham số. Cả bốn lệnh in cùng danh sách OID và `iter 2048`.
- Chỉ `-traditional` đi cùng một cipher mới cho PEM mã hóa kiểu cũ. `-traditional` không có cipher cho PKCS#1 không mã hóa.

> Từ OpenSSL 3.0, `genrsa` và `rsa` ghi PKCS#8 làm mặc định ([CHANGES.md L854-L856](https://github.com/openssl/openssl/blob/openssl-3.0.2/CHANGES.md#L854-L856)). File của `genrsa` vì vậy bắt đầu bằng `BEGIN PRIVATE KEY`. Code nào tìm chuỗi `BEGIN RSA PRIVATE KEY` để nhận ra private key sẽ bỏ sót file này.

### 9.4. PKCS#8 mã hóa

EncryptedPrivateKeyInfo (RFC 5208 mục 6) chỉ có hai trường: thuật toán mã hóa và bản mã. Với PBES2, thuật toán mang theo mọi tham số cần để giải mã (RFC 8018 phụ lục A.2, A.4):

$$
\begin{aligned}
&\texttt{EncryptedPrivateKeyInfo ::= SEQUENCE \{} \\
&\quad \texttt{encryptionAlgorithm AlgorithmIdentifier,} \\
&\quad \texttt{encryptedData OCTET STRING \}} \\
&\texttt{PBES2-params ::= SEQUENCE \{} \\
&\quad \texttt{keyDerivationFunc AlgorithmIdentifier,} \\
&\quad \texttt{encryptionScheme AlgorithmIdentifier \}} \\
&\texttt{PBKDF2-params ::= SEQUENCE \{} \\
&\quad \texttt{salt CHOICE \{ specified OCTET STRING, ... \},} \\
&\quad \texttt{iterationCount INTEGER,} \\
&\quad \texttt{keyLength INTEGER OPTIONAL,} \\
&\quad \texttt{prf AlgorithmIdentifier DEFAULT hmacWithSHA1 \}}
\end{aligned}
$$

Mã hóa theo PBES2 (RFC 8018 mục 6.2.1) có hai bước. Bước 1 dùng PBKDF2 kéo passphrase thành khóa $K$ dài 32 byte: PBKDF2 lặp một hàm PRF, ở đây là HMAC-SHA256, đúng `iterationCount` lần trên passphrase và salt. Bước 2 mã hóa DER của PrivateKeyInfo bằng AES-256 ở mode CBC, với khóa $K$ và một IV ngẫu nhiên 16 byte. Ở CBC, mỗi block bản rõ được XOR với block bản mã trước nó rồi mới mã hóa, và block đầu XOR với IV. Bên giải mã làm ngược lại theo RFC 8018 mục 6.2.2. HMAC ở [hmac.md](../../hash/hmac/hmac.md), AES ở [aes.md](../../encryption/aes/aes.md). PBKDF2 và mode CBC chưa có note riêng, sẽ viết ở `security/kdf/pbkdf2/` và `security/encryption/aes-cbc/`.

Script dưới đây in mỗi TLV của `example/private-encrypted.pem` một dòng, kèm giá trị của OID, salt, số vòng lặp và IV. Hai dòng cuối dự đoán độ dài bản mã từ 1216 byte của PKCS#8 không mã hóa:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# EncryptedPrivateKeyInfo of example/private-encrypted.pem: one row per TLV
# with offset, header bytes, content length, end offset and the content when
# it is 16 bytes or shorter; then the encryptedData length predicted from the
# plain PKCS#8 DER length and the CBC padding rule.
# Run from the note directory after format_pkcs8.sh: bash format_epki.sh
sed '1d;$d' example/private-encrypted.pem | openssl base64 -d -out format_epki.der
head -1 example/private-encrypted.pem
openssl asn1parse -inform DER -in format_epki.der \
    | sed 's/^ *\([0-9]*\):d=\([0-9]*\) *hl=\([0-9]*\) l= *\([0-9]*\) [a-z]*: *\([A-Z ]*[A-Z]\) *:*\(.*\)/\1 \2 \3 \4 \5:\6/' \
    | while IFS=' ' read -r off depth hl len rest; do
        name=${rest%%:*}
        text=${rest#*:}
        hdr=$(xxd -p -s "$off" -l "$hl" format_epki.der)
        val=""
        if [ "$len" -gt 0 ] && [ "$len" -le 16 ] && [ "$name" != "SEQUENCE" ]; then
            val=" = $(xxd -p -s $((off + hl)) -l "$len" format_epki.der)"
        fi
        if [ "$name" = "OBJECT" ]; then
            val="$val ($text)"
        fi
        if [ "$name" = "INTEGER" ]; then
            val="$val ($((16#$text)))"
        fi
        printf 'off %4d d=%d header %-8s hl %d content %4d end %4d %s%s\n' \
            "$off" "$depth" "$hdr" "$hl" "$len" $((off + hl + len)) "$name" "$val"
    done
plain=$(wc -c < format_pkcs8.der)
pad=$((16 - plain % 16))
echo "plain PKCS#8 DER $plain bytes, $plain mod 16 = $((plain % 16)), pad $pad bytes"
echo "encryptedData = $plain + $pad = $((plain + pad)) bytes"
echo "der file $(wc -c < format_epki.der) = 4 + $(( $(wc -c < format_epki.der) - 4 ))"
```

</details>

<details>
<summary>Output</summary>

```bash
bash format_epki.sh
# -> -----BEGIN ENCRYPTED PRIVATE KEY-----
# -> off    0 d=0 header 3082052d hl 4 content 1325 end 1329 SEQUENCE
# -> off    4 d=1 header 3057     hl 2 content   87 end   93 SEQUENCE
# -> off    6 d=2 header 0609     hl 2 content    9 end   17 OBJECT = 2a864886f70d01050d (PBES2)
# -> off   17 d=2 header 304a     hl 2 content   74 end   93 SEQUENCE
# -> off   19 d=3 header 3029     hl 2 content   41 end   62 SEQUENCE
# -> off   21 d=4 header 0609     hl 2 content    9 end   32 OBJECT = 2a864886f70d01050c (PBKDF2)
# -> off   32 d=4 header 301c     hl 2 content   28 end   62 SEQUENCE
# -> off   34 d=5 header 0408     hl 2 content    8 end   44 OCTET STRING = bd28f896628e31d3
# -> off   44 d=5 header 0202     hl 2 content    2 end   48 INTEGER = 0800 (2048)
# -> off   48 d=5 header 300c     hl 2 content   12 end   62 SEQUENCE
# -> off   50 d=6 header 0608     hl 2 content    8 end   60 OBJECT = 2a864886f70d0209 (hmacWithSHA256)
# -> off   60 d=6 header 0500     hl 2 content    0 end   62 NULL
# -> off   62 d=3 header 301d     hl 2 content   29 end   93 SEQUENCE
# -> off   64 d=4 header 0609     hl 2 content    9 end   75 OBJECT = 60864801650304012a (aes-256-cbc)
# -> off   75 d=4 header 0410     hl 2 content   16 end   93 OCTET STRING = fe74baeda178622412d666517acdcff2
# -> off   93 d=1 header 048204d0 hl 4 content 1232 end 1329 OCTET STRING
# -> plain PKCS#8 DER 1216 bytes, 1216 mod 16 = 0, pad 16 bytes
# -> encryptedData = 1216 + 16 = 1232 bytes
# -> der file 1329 = 4 + 1325
```

</details>

<div align="center">

| Offset | Header + nội dung (byte) | Byte | Trường | Giá trị và nguồn gốc |
|---:|---:|:---|:---|:---|
| 0 | 4 + 1325 | `30 82 05 2d` | SEQUENCE EncryptedPrivateKeyInfo | hết ở byte 1329, cuối DER |
| 4 | 2 + 87 | `30 57` | SEQUENCE `encryptionAlgorithm` | |
| 6 | 2 + 9 | `06 09 2a 86 48 86 f7 0d 01 05 0d` | OID `id-PBES2` | 1.2.840.113549.1.5.13 |
| 17 | 2 + 74 | `30 4a` | SEQUENCE PBES2-params | |
| 19 | 2 + 41 | `30 29` | SEQUENCE `keyDerivationFunc` | |
| 21 | 2 + 9 | `06 09 2a 86 48 86 f7 0d 01 05 0c` | OID `id-PBKDF2` | 1.2.840.113549.1.5.12 |
| 32 | 2 + 28 | `30 1c` | SEQUENCE PBKDF2-params | |
| 34 | 2 + 8 | `04 08 bd 28 f8 96 62 8e 31 d3` | `salt` | ngẫu nhiên, 8 byte |
| 44 | 2 + 2 | `02 02 08 00` | `iterationCount` = 2048 | mặc định của OpenSSL |
| | | | `keyLength` | vắng mặt |
| 48 | 2 + 12 | `30 0c` | SEQUENCE `prf` | có mặt vì khác giá trị DEFAULT |
| 50 | 2 + 8 | `06 08 2a 86 48 86 f7 0d 02 09` | OID `id-hmacWithSHA256` | 1.2.840.113549.2.9 |
| 60 | 2 + 0 | `05 00` | NULL | tham số của `prf` |
| 62 | 2 + 29 | `30 1d` | SEQUENCE `encryptionScheme` | |
| 64 | 2 + 9 | `06 09 60 86 48 01 65 03 04 01 2a` | OID `aes256-CBC` | 2.16.840.1.101.3.4.1.42 |
| 75 | 2 + 16 | `04 10 fe 74 ... f2` | IV | ngẫu nhiên, 16 byte bằng một block AES |
| 93 | 4 + 1232 | `04 82 04 d0` | OCTET STRING `encryptedData` | 1216 byte cộng 16 byte padding |

</div>

Mọi tham số trong bảng là giá trị mặc định của OpenSSL 3.0.2, đặt trong `PKCS5_pbe2_set_iv_ex` và `PKCS5_pbkdf2_set_ex` (crypto/asn1/p5_pbev2.c). Encoder truyền vào salt rỗng, số vòng lặp 0 và PRF chưa chọn, nên hàm dùng giá trị mặc định cho cả ba:

- **Salt**: độ dài 0 thành `PKCS5_SALT_LEN` = 8 byte, lấy từ `RAND_bytes_ex` ([p5_pbev2.c L180-L192](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/p5_pbev2.c#L180-L192), [evp.h L39](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/evp.h#L39)).
- **Số vòng lặp**: giá trị không dương thành `PKCS5_DEFAULT_ITER` = 2048 ([p5_pbev2.c L194-L195](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/p5_pbev2.c#L194-L195), [evp.h L41](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/evp.h#L41)).
- **PRF**: cipher AES-CBC không đòi PRF riêng, nên PRF thành HMAC-SHA256 ([p5_pbev2.c L88-L96](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/p5_pbev2.c#L88-L96)). Trường `prf` chỉ được ghi khi khác HMAC-SHA1 ([L209-L215](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/p5_pbev2.c#L209-L215)). Lý do là RFC 8018 phụ lục A.2 khai báo `prf` có DEFAULT là HMAC-SHA1, và DER bỏ trường nào bằng giá trị DEFAULT của nó.
- **`keyLength`**: chỉ được ghi khi độ dài khóa dương ([L202-L207](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/p5_pbev2.c#L202-L207)), và OpenSSL chỉ đặt độ dài đó cho cipher RC2 ([L103-L106](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/p5_pbev2.c#L103-L106)). Độ dài 32 byte của khóa suy ra từ OID của AES-256.
- **IV**: số byte ngẫu nhiên bằng độ dài IV của cipher, 16 byte với AES ([L68-L75](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/p5_pbev2.c#L68-L75)).
- **`encryptedData`**: RFC 8018 phụ lục B.2.5 thêm $16 - (L \bmod 16)$ byte padding, mỗi byte mang chính giá trị đó, với $L$ là độ dài bản rõ. $1216 \bmod 16 = 0$, nên cả một block 16 byte `10` được thêm vào: 1216 + 16 = 1232. Padding luôn dài 1 tới 16 byte, không bao giờ là 0, nên bên giải mã luôn bỏ được nó.

Chương trình dưới đây giải mã file mà không dùng hàm parse ASN.1 nào của OpenSSL. Nó tự duyệt các TLV, lấy salt, số vòng lặp và IV, tính khóa bằng `PKCS5_PBKDF2_HMAC` với SHA-256, rồi giải mã AES-256-CBC với padding tắt. Sau đó nó tự kiểm và bỏ padding, rồi so bản rõ với 1216 byte DER của PKCS#8 ở mục 9.2. Ở chế độ thứ hai, nó thử 25500 passphrase sai `wrong-0` tới `wrong-25499`. Với mỗi passphrase, nó chỉ giải mã block cuối, vì ở CBC block bản rõ cuối chỉ phụ thuộc vào hai block bản mã cuối. Passphrase nào qua phép kiểm padding thì nó giải mã thêm block đầu, để so với 4 byte đầu `30 82 04 bc` của DER. Cuối cùng script chạy `openssl pkey` với ba passphrase sai:

<details>
<summary>Code</summary>

```cpp
// Decrypt an encrypted PKCS#8 PEM (PBES2, PBKDF2-HMAC-SHA256, AES-256-CBC)
// with an own DER walker, PBKDF2 and raw AES-CBC (padding off), check the
// padding by hand and compare the plaintext with a PKCS#8 DER file.
// With a 4th argument N it tries N wrong passphrases and counts how many
// pass the padding check and how many of those also start like the DER.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra format_pbes2.cpp -o format_pbes2 -lcrypto
//   bash format_pbes2.sh
#include <openssl/evp.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;

struct tlv {
    int tag;
    size_t off, hl, len;
    size_t end() const { return off + hl + len; }
};

static void fail(const char* msg) {
    std::printf("error: %s\n", msg);
    std::exit(1);
}

static bytes read_file(const char* path) {
    std::ifstream f(path, std::ios::binary);
    if (!f)
        fail("cannot open file");
    return bytes(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// Base64 body of a PEM file: every line that is not a BEGIN or END line.
static bytes pem_body(const char* path) {
    std::ifstream f(path);
    std::string line, b64;
    while (std::getline(f, line))
        if (line.rfind("-----", 0) != 0)
            b64 += line;
    bytes out(b64.size() / 4 * 3);
    int n = EVP_DecodeBlock(out.data(), (const unsigned char*)b64.data(), (int)b64.size());
    if (n < 0)
        fail("bad base64");
    size_t pad = 0;
    while (pad < b64.size() && b64[b64.size() - 1 - pad] == '=')
        pad++;
    out.resize((size_t)n - pad);
    return out;
}

// One TLV at off; only definite lengths, as DER requires.
static tlv read_tlv(const bytes& b, size_t off, size_t limit) {
    if (off + 2 > limit)
        fail("truncated header");
    tlv t{b[off], off, 2, 0};
    unsigned first = b[off + 1];
    if (first < 0x80) {
        t.len = first;
    } else {
        size_t n = first & 0x7f;
        if (n == 0 || n > 4 || off + 2 + n > limit)
            fail("bad length");
        for (size_t i = 0; i < n; i++)
            t.len = t.len << 8 | b[off + 2 + i];
        t.hl = 2 + n;
    }
    if (t.end() > limit)
        fail("content runs past parent");
    return t;
}

static tlv expect(const bytes& b, size_t off, size_t limit, int tag, const char* what) {
    tlv t = read_tlv(b, off, limit);
    if (t.tag != tag) {
        std::printf("error: %s: tag %02x, expected %02x\n", what, t.tag, tag);
        std::exit(1);
    }
    return t;
}

static std::string oid_text(const bytes& b, const tlv& t) {
    std::ostringstream s;
    unsigned long v = 0;
    bool first = true;
    for (size_t i = t.off + t.hl; i < t.end(); i++) {
        v = v << 7 | (b[i] & 0x7f);
        if (b[i] & 0x80)
            continue;
        if (first) {
            unsigned long top = v < 80 ? v / 40 : 2;
            s << top << "." << v - top * 40;
            first = false;
        } else {
            s << "." << v;
        }
        v = 0;
    }
    return s.str();
}

static std::string hex(const unsigned char* p, size_t n) {
    std::string s;
    char buf[3];
    for (size_t i = 0; i < n; i++) {
        std::snprintf(buf, sizeof buf, "%02x", p[i]);
        s += buf;
    }
    return s;
}

static void aes_cbc_decrypt(const unsigned char* key, const unsigned char* iv,
                            const unsigned char* in, size_t n, unsigned char* out) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    int len1 = 0, len2 = 0;
    if (!EVP_DecryptInit_ex(ctx, EVP_aes_256_cbc(), nullptr, key, iv) ||
        !EVP_CIPHER_CTX_set_padding(ctx, 0) ||
        !EVP_DecryptUpdate(ctx, out, &len1, in, (int)n) ||
        !EVP_DecryptFinal_ex(ctx, out + len1, &len2))
        fail("aes");
    EVP_CIPHER_CTX_free(ctx);
}

// PKCS#7 padding (RFC 8018 B.2.5): last k bytes all equal k, 1 <= k <= 16.
// Returns k, or 0 when the padding is invalid.
static size_t pad_len(const unsigned char* p, size_t n) {
    size_t k = p[n - 1];
    if (k < 1 || k > 16 || k > n)
        return 0;
    for (size_t i = n - k; i < n; i++)
        if (p[i] != k)
            return 0;
    return k;
}

struct pbes2 {
    bytes salt, iv;
    long iter = 0;
    size_t ct_off = 0, ct_len = 0;
};

static pbes2 parse(const bytes& d) {
    static const unsigned char oid_pbes2[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x05, 0x0d};
    static const unsigned char oid_pbkdf2[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x05, 0x0c};
    static const unsigned char oid_sha256[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x02, 0x09};
    static const unsigned char oid_aes256[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x01, 0x2a};
    auto same = [&](const tlv& t, const unsigned char* oid, size_t n) {
        return t.len == n && std::memcmp(&d[t.off + t.hl], oid, n) == 0;
    };
    pbes2 r;
    tlv top = expect(d, 0, d.size(), 0x30, "EncryptedPrivateKeyInfo");
    if (top.end() != d.size())
        fail("trailing bytes");
    tlv alg = expect(d, top.off + top.hl, top.end(), 0x30, "encryptionAlgorithm");
    tlv o1 = expect(d, alg.off + alg.hl, alg.end(), 0x06, "algorithm");
    std::printf("off %4zu OID %s\n", o1.off, oid_text(d, o1).c_str());
    if (!same(o1, oid_pbes2, sizeof oid_pbes2))
        fail("not PBES2");
    tlv par = expect(d, o1.end(), alg.end(), 0x30, "PBES2-params");
    tlv kdf = expect(d, par.off + par.hl, par.end(), 0x30, "keyDerivationFunc");
    tlv o2 = expect(d, kdf.off + kdf.hl, kdf.end(), 0x06, "kdf OID");
    std::printf("off %4zu OID %s\n", o2.off, oid_text(d, o2).c_str());
    if (!same(o2, oid_pbkdf2, sizeof oid_pbkdf2))
        fail("not PBKDF2");
    tlv kp = expect(d, o2.end(), kdf.end(), 0x30, "PBKDF2-params");
    tlv salt = expect(d, kp.off + kp.hl, kp.end(), 0x04, "salt");
    r.salt.assign(d.begin() + salt.off + salt.hl, d.begin() + salt.end());
    tlv it = expect(d, salt.end(), kp.end(), 0x02, "iterationCount");
    for (size_t i = it.off + it.hl; i < it.end(); i++)
        r.iter = r.iter << 8 | d[i];
    std::printf("off %4zu salt %s (%zu bytes)\n", salt.off, hex(r.salt.data(), r.salt.size()).c_str(),
                r.salt.size());
    std::printf("off %4zu iterationCount %ld\n", it.off, r.iter);
    size_t pos = it.end();
    // prf is DEFAULT hmacWithSHA1 when absent; only hmacWithSHA256 is handled here
    if (pos == kp.end())
        fail("prf absent: hmacWithSHA1 (not handled)");
    if (read_tlv(d, pos, kp.end()).tag == 0x02)
        fail("keyLength present (not handled)");
    tlv prf = expect(d, pos, kp.end(), 0x30, "prf");
    tlv o3 = expect(d, prf.off + prf.hl, prf.end(), 0x06, "prf OID");
    std::printf("off %4zu OID %s\n", o3.off, oid_text(d, o3).c_str());
    if (!same(o3, oid_sha256, sizeof oid_sha256))
        fail("prf is not hmacWithSHA256");
    tlv enc = expect(d, kdf.end(), par.end(), 0x30, "encryptionScheme");
    tlv o4 = expect(d, enc.off + enc.hl, enc.end(), 0x06, "cipher OID");
    std::printf("off %4zu OID %s\n", o4.off, oid_text(d, o4).c_str());
    if (!same(o4, oid_aes256, sizeof oid_aes256))
        fail("cipher is not aes-256-cbc");
    tlv iv = expect(d, o4.end(), enc.end(), 0x04, "IV");
    if (iv.len != 16)
        fail("IV is not 16 bytes");
    r.iv.assign(d.begin() + iv.off + iv.hl, d.begin() + iv.end());
    std::printf("off %4zu iv %s\n", iv.off, hex(r.iv.data(), 16).c_str());
    tlv ct = expect(d, alg.end(), top.end(), 0x04, "encryptedData");
    r.ct_off = ct.off + ct.hl;
    r.ct_len = ct.len;
    std::printf("off %4zu encryptedData %zu bytes, %zu blocks\n", ct.off, ct.len, ct.len / 16);
    if (ct.len == 0 || ct.len % 16 != 0)
        fail("encryptedData is not whole blocks");
    return r;
}

static void derive(const pbes2& p, const std::string& pass, unsigned char key[32]) {
    if (!PKCS5_PBKDF2_HMAC(pass.data(), (int)pass.size(), p.salt.data(), (int)p.salt.size(),
                           (int)p.iter, EVP_sha256(), 32, key))
        fail("pbkdf2");
}

int main(int argc, char** argv) {
    if (argc < 4)
        fail("usage: format_pbes2 enc.pem plain.der passphrase [wrong_tries]");
    bytes d = pem_body(argv[1]);
    bytes want = read_file(argv[2]);
    std::string pass = argv[3];
    pbes2 p = parse(d);
    const unsigned char* ct = &d[p.ct_off];

    if (argc == 5) {
        long n = std::atol(argv[4]);
        long pad_ok = 0, der_ok = 0;
        std::string first_mismatch, first_valid;
        unsigned char key[32], last[16], head[16];
        for (long i = 0; i < n; i++) {
            std::string guess = "wrong-" + std::to_string(i);
            derive(p, guess, key);
            // CBC: last plaintext block = AES^-1(C_last) xor C_(last-1)
            aes_cbc_decrypt(key, ct + p.ct_len - 32, ct + p.ct_len - 16, 16, last);
            if (pad_len(last, 16) == 0) {
                // last byte in 1..16 but the bytes before it do not match
                if (first_mismatch.empty() && last[15] >= 1 && last[15] <= 16)
                    first_mismatch = guess + ", last 2 bytes " + hex(last + 14, 2);
                continue;
            }
            pad_ok++;
            if (first_valid.empty())
                first_valid = guess + ", last 2 bytes " + hex(last + 14, 2);
            aes_cbc_decrypt(key, p.iv.data(), ct, 16, head);
            if (std::memcmp(head, want.data(), 4) == 0)
                der_ok++;
        }
        double expect_pad = 0, q = 1;
        for (int k = 1; k <= 16; k++) {
            q /= 256;
            expect_pad += q;
        }
        std::printf("wrong passphrases tried: %ld\n", n);
        std::printf("padding valid: %ld (expected n * sum 256^-k, k=1..16 = %.2f)\n", pad_ok,
                    n * expect_pad);
        std::printf("padding valid and first 4 bytes %s: %ld\n", hex(want.data(), 4).c_str(), der_ok);
        std::printf("first guess with last byte 01..10 but bad padding: %s\n", first_mismatch.c_str());
        std::printf("first guess with valid padding: %s\n", first_valid.c_str());
        return 0;
    }

    unsigned char key[32];
    derive(p, pass, key);
    std::printf("passphrase \"%s\": key %s...\n", pass.c_str(), hex(key, 8).c_str());
    bytes pt(p.ct_len);
    aes_cbc_decrypt(key, p.iv.data(), ct, p.ct_len, pt.data());
    std::printf("plaintext first 8 bytes %s, last 16 bytes %s\n", hex(pt.data(), 8).c_str(),
                hex(pt.data() + p.ct_len - 16, 16).c_str());
    size_t k = pad_len(pt.data(), pt.size());
    if (k == 0) {
        std::printf("padding: INVALID (last byte %02x) -> wrong passphrase or corrupt data\n",
                    pt[pt.size() - 1]);
        return 1;
    }
    pt.resize(pt.size() - k);
    std::printf("padding: %zu bytes of %02zx, plaintext %zu bytes\n", k, k, pt.size());
    bool same = pt == want;
    std::printf("compare with %s (%zu bytes): %s\n", argv[2], want.size(), same ? "identical" : "DIFFERENT");
    return same ? 0 : 1;
}
```

```bash
#!/bin/bash
# Own PBES2 decryption with the right passphrase, with a wrong one, with
# 25500 wrong ones, then openssl pkey with three wrong passphrases (the
# thread id at the start of each error line and trailing spaces are cut).
# Run from the note directory after format_pkcs8.sh: bash format_pbes2.sh
enc=example/private-encrypted.pem
./format_pbes2 $enc format_pkcs8.der test-passphrase
echo "== wrong"
./format_pbes2 $enc format_pkcs8.der wrong | tail -n 3
# with a 4th argument the passphrase argument (x) is not used
echo "== 25500 wrong passphrases"
./format_pbes2 $enc format_pkcs8.der x 25500 | tail -n 5
for pw in wrong wrong-78 wrong-111; do
    echo "== openssl pkey -passin pass:$pw"
    openssl pkey -in $enc -passin pass:$pw -noout 2>&1 | sed 's/^[0-9A-F]*:error:/error:/; s/ *$//'
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra format_pbes2.cpp -o format_pbes2 -lcrypto && bash format_pbes2.sh
# -> off    6 OID 1.2.840.113549.1.5.13
# -> off   21 OID 1.2.840.113549.1.5.12
# -> off   34 salt bd28f896628e31d3 (8 bytes)
# -> off   44 iterationCount 2048
# -> off   50 OID 1.2.840.113549.2.9
# -> off   64 OID 2.16.840.1.101.3.4.1.42
# -> off   75 iv fe74baeda178622412d666517acdcff2
# -> off   93 encryptedData 1232 bytes, 77 blocks
# -> passphrase "test-passphrase": key 426697b2b52817c2...
# -> plaintext first 8 bytes 308204bc02010030, last 16 bytes 10101010101010101010101010101010
# -> padding: 16 bytes of 10, plaintext 1216 bytes
# -> compare with format_pkcs8.der (1216 bytes): identical
# -> == wrong
# -> passphrase "wrong": key e6e16d69af9ec815...
# -> plaintext first 8 bytes 413b89029ce6d27b, last 16 bytes 94bbc557f5f753776883afa2770dfe16
# -> padding: INVALID (last byte 16) -> wrong passphrase or corrupt data
# -> == 25500 wrong passphrases
# -> wrong passphrases tried: 25500
# -> padding valid: 101 (expected n * sum 256^-k, k=1..16 = 100.00)
# -> padding valid and first 4 bytes 308204bc: 0
# -> first guess with last byte 01..10 but bad padding: wrong-78, last 2 bytes 330c
# -> first guess with valid padding: wrong-111, last 2 bytes 8401
# -> == openssl pkey -passin pass:wrong
# -> Could not read key from example/private-encrypted.pem
# -> error:1608010C:STORE routines:ossl_store_handle_load_result:unsupported:../crypto/store/store_result.c:151:
# -> error:1C800064:Provider routines:ossl_cipher_unpadblock:bad decrypt:../providers/implementations/ciphers/ciphercommon_block.c:124:
# -> error:11800074:PKCS12 routines:PKCS12_pbe_crypt_ex:pkcs12 cipherfinal error:../crypto/pkcs12/p12_decr.c:86:maybe wrong password
# -> == openssl pkey -passin pass:wrong-78
# -> Could not read key from example/private-encrypted.pem
# -> error:1608010C:STORE routines:ossl_store_handle_load_result:unsupported:../crypto/store/store_result.c:151:
# -> error:1C800064:Provider routines:ossl_cipher_unpadblock:bad decrypt:../providers/implementations/ciphers/ciphercommon_block.c:129:
# -> error:11800074:PKCS12 routines:PKCS12_pbe_crypt_ex:pkcs12 cipherfinal error:../crypto/pkcs12/p12_decr.c:86:maybe wrong password
# -> == openssl pkey -passin pass:wrong-111
# -> Could not read key from example/private-encrypted.pem
# -> error:1E08010C:DECODER routines:OSSL_DECODER_from_bio:unsupported:../crypto/encode_decode/decoder_lib.c:101:No supported data to decode.
```

</details>

- Tám dòng `off`: chương trình tự duyệt TLV và ra đúng các trường của bảng trên. OID được in ở dạng số chấm.
- Passphrase đúng: bản rõ bắt đầu bằng `30 82 04 bc 02 01 00 30`, tám byte đầu của PKCS#8 (dòng `xxd` ở mục 9.2). Block cuối là 16 byte `10`, đúng block padding đã dự đoán. Bỏ padding xong, 1216 byte còn lại trùng với DER của PKCS#8.
- `wrong`: byte cuối của bản rõ là `16`, tức 22, lớn hơn 16, nên padding sai.
- 25500 passphrase sai: một passphrase qua phép kiểm padding khi $i$ byte cuối đều bằng $i$, với một $i$ nào đó từ 1 tới 16. Với khóa sai, block cuối coi như ngẫu nhiên, nên xác suất qua là $\sum_{i=1}^{16} 256^{-i} \approx 1/255$. Số dự đoán là 25500 nhân tổng đó, tức 100.00, còn số đo là 101. Không passphrase nào trong 101 cho bản rõ bắt đầu bằng `30 82 04 bc`, sự kiện có xác suất $2^{-32}$ mỗi lần. Điều này là số đo. Việc cả 101 đều bị bước parse DER từ chối thì là suy luận từ đó: chỉ `wrong-111` ở dưới được chạy qua OpenSSL.
- OpenSSL với `wrong`: byte cuối 22 lớn hơn 16, trượt phép kiểm đầu của `ossl_cipher_unpadblock` (`pad == 0 || pad > blocksize`). Lỗi in ra là `ciphercommon_block.c:124` ([ciphercommon_block.c L122-L126](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_block.c#L122-L126)).
- OpenSSL với `wrong-78`: hai byte cuối là `33 0c`. Byte cuối 12 hợp lệ, nhưng byte trước nó không phải `0c`, nên vòng lặp kiểm trượt ở `ciphercommon_block.c:129` ([L127-L131](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_block.c#L127-L131)). Hai chỗ báo cùng lý do `bad decrypt`, chỉ khác số dòng.
- Ở cả hai trường hợp, `PKCS12_pbe_crypt_ex` thêm dòng `maybe wrong password` ở `p12_decr.c:86` ([p12_decr.c L83-L89](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pkcs12/p12_decr.c#L83-L89)). `store_result.c:151` là bộ đọc khóa bỏ cuộc sau khi không loại dữ liệu nào khớp ([store_result.c L150-L151](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/store/store_result.c#L150-L151)).
- OpenSSL với `wrong-111`: hai byte cuối là `84 01`, một padding 1 byte hợp lệ. Phép giải mã "thành công" và trả về 1231 byte ngẫu nhiên. Decoder parse chúng như PrivateKeyInfo giữa `ERR_set_mark` và `ERR_pop_to_mark`, nên lỗi parse bị xóa ([decode_epki2pki.c L104-L124](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/decode_epki2pki.c#L104-L124)). Lỗi duy nhất còn lại là `No supported data to decode.` ở `decoder_lib.c:101`, đúng dòng 101 ở tag ([decoder_lib.c L99-L104](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/encode_decode/decoder_lib.c#L99-L104)).

> Padding không phải phép kiểm toàn vẹn. Khoảng 1 trong 255 passphrase sai qua được nó, và khi đó OpenSSL không báo `bad decrypt` mà báo `No supported data to decode.` Chỉ cấu trúc DER của bản rõ mới chặn được các passphrase này.

### 9.5. PEM mã hóa kiểu cũ

Dạng cũ đặt tham số trong hai dòng header văn bản thay vì trong ASN.1. `Proc-Type: 4,ENCRYPTED` nói phần thân đã được mã hóa (RFC 1421 mục 4.6.1.1). `DEK-Info: <thuật toán>,<tham số>` cho biết thuật toán và tham số của nó (RFC 1421 mục 4.6.1.3). OpenSSL ghi tham số là IV ở dạng hex chữ hoa ([pem_lib.c L69-L105](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_lib.c#L69-L105)). Khóa AES được kéo từ passphrase bằng `EVP_BytesToKey` với MD5, một vòng lặp, và salt là 8 byte đầu của IV:

$$
D_1 = \mathrm{MD5}(\text{pass} \| \text{salt}), \qquad D_2 = \mathrm{MD5}(D_1 \| \text{pass} \| \text{salt}), \qquad K = D_1 \| D_2
$$

Hai khối MD5 cho đúng 32 byte, độ dài khóa của AES-256. Chương trình dưới đây đọc hai dòng header, tính $D_1$ và $D_2$ bằng hai lời gọi MD5, rồi so khóa 32 byte với chính `EVP_BytesToKey`. Sau đó nó giải mã phần thân với padding tắt, tự bỏ padding, và so với DER của PKCS#1 ở mục 9.2:

<details>
<summary>Code</summary>

```cpp
// Decrypt a legacy encrypted PEM ("Proc-Type: 4,ENCRYPTED" and
// "DEK-Info: AES-256-CBC,<IV>") with the EVP_BytesToKey rule written out by
// hand: salt = first 8 bytes of the IV, one MD5 iteration,
// D1 = MD5(pass || salt), D2 = MD5(D1 || pass || salt), key = D1 || D2.
// The key is checked against EVP_BytesToKey itself; the plaintext is checked
// against a PKCS#1 DER file.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra format_legacy.cpp -o format_legacy -lcrypto
//   ./format_legacy example/private-legacy-encrypted.pem format_pkcs1.der test-passphrase
#include <openssl/evp.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;

static void fail(const char* msg) {
    std::printf("error: %s\n", msg);
    std::exit(1);
}

static std::string hex(const unsigned char* p, size_t n) {
    std::string s;
    char buf[3];
    for (size_t i = 0; i < n; i++) {
        std::snprintf(buf, sizeof buf, "%02x", p[i]);
        s += buf;
    }
    return s;
}

static bytes md5(const bytes& in) {
    bytes out(16);
    unsigned int n = 0;
    if (!EVP_Digest(in.data(), in.size(), out.data(), &n, EVP_md5(), nullptr))
        fail("md5");
    return out;
}

static void append(bytes& dst, const unsigned char* p, size_t n) {
    dst.insert(dst.end(), p, p + n);
}

int main(int argc, char** argv) {
    if (argc != 4)
        fail("usage: format_legacy legacy.pem pkcs1.der passphrase");
    std::ifstream f(argv[1]);
    std::ifstream g(argv[2], std::ios::binary);
    bytes want((std::istreambuf_iterator<char>(g)), std::istreambuf_iterator<char>());
    std::string pass = argv[3];

    // Header lines "Name: value" come before the first empty line.
    std::string line, b64, dek;
    bool in_body = false;
    while (std::getline(f, line)) {
        if (line.rfind("-----", 0) == 0)
            continue;
        if (!in_body && line.empty()) {
            in_body = true;
            continue;
        }
        if (!in_body) {
            std::printf("header: %s\n", line.c_str());
            if (line.rfind("DEK-Info: ", 0) == 0)
                dek = line.substr(10);
            continue;
        }
        b64 += line;
    }
    size_t comma = dek.find(',');
    if (comma == std::string::npos || dek.substr(0, comma) != "AES-256-CBC")
        fail("DEK-Info is not AES-256-CBC");
    std::string iv_hex = dek.substr(comma + 1);
    if (iv_hex.size() != 32)
        fail("IV is not 16 bytes");
    bytes iv(16);
    for (size_t i = 0; i < 16; i++)
        iv[i] = (unsigned char)std::strtoul(iv_hex.substr(2 * i, 2).c_str(), nullptr, 16);

    bytes ct(b64.size() / 4 * 3);
    int n = EVP_DecodeBlock(ct.data(), (const unsigned char*)b64.data(), (int)b64.size());
    if (n < 0)
        fail("bad base64");
    size_t eq = 0;
    while (eq < b64.size() && b64[b64.size() - 1 - eq] == '=')
        eq++;
    ct.resize((size_t)n - eq);
    std::printf("body: %zu base64 chars -> %zu bytes, %zu blocks\n", b64.size(), ct.size(),
                ct.size() / 16);

    // Key derivation, written out: salt is iv[0..7], count = 1.
    const unsigned char* salt = iv.data();
    bytes in1;
    append(in1, (const unsigned char*)pass.data(), pass.size());
    append(in1, salt, 8);
    bytes d1 = md5(in1);
    bytes in2 = d1;
    append(in2, (const unsigned char*)pass.data(), pass.size());
    append(in2, salt, 8);
    bytes d2 = md5(in2);
    bytes key = d1;
    append(key, d2.data(), d2.size());
    std::printf("salt = iv[0..7] = %s\n", hex(salt, 8).c_str());
    std::printf("D1 = MD5(pass || salt)      = %s\n", hex(d1.data(), 16).c_str());
    std::printf("D2 = MD5(D1 || pass || salt) = %s\n", hex(d2.data(), 16).c_str());

    unsigned char ref[32];
    if (EVP_BytesToKey(EVP_aes_256_cbc(), EVP_md5(), salt, (const unsigned char*)pass.data(),
                       (int)pass.size(), 1, ref, nullptr) != 32)
        fail("EVP_BytesToKey");
    bool key_same = std::memcmp(ref, key.data(), 32) == 0;
    std::printf("EVP_BytesToKey(aes-256-cbc, md5, salt, pass, count 1): %s\n",
                key_same ? "same 32-byte key" : "DIFFERENT key");

    bytes pt(ct.size());
    int len1 = 0, len2 = 0;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!EVP_DecryptInit_ex(ctx, EVP_aes_256_cbc(), nullptr, key.data(), iv.data()) ||
        !EVP_CIPHER_CTX_set_padding(ctx, 0) ||
        !EVP_DecryptUpdate(ctx, pt.data(), &len1, ct.data(), (int)ct.size()) ||
        !EVP_DecryptFinal_ex(ctx, pt.data() + len1, &len2))
        fail("aes");
    EVP_CIPHER_CTX_free(ctx);

    // PKCS#7 padding: last k bytes all equal k, 1 <= k <= 16
    size_t k = pt.back();
    bool pad_ok = k >= 1 && k <= 16;
    for (size_t i = pt.size() - k; pad_ok && i < pt.size(); i++)
        pad_ok = pt[i] == k;
    std::printf("last 16 bytes %s\n", hex(pt.data() + pt.size() - 16, 16).c_str());
    if (!pad_ok)
        fail("bad padding");
    pt.resize(pt.size() - k);
    std::printf("padding: %zu bytes of %02zx, plaintext %zu bytes, first 4 %s\n", k, k, pt.size(),
                hex(pt.data(), 4).c_str());
    bool same = pt == want;
    std::printf("compare with %s (%zu bytes): %s\n", argv[2], want.size(), same ? "identical" : "DIFFERENT");
    return same ? 0 : 1;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra format_legacy.cpp -o format_legacy -lcrypto && ./format_legacy example/private-legacy-encrypted.pem format_pkcs1.der test-passphrase
# -> header: Proc-Type: 4,ENCRYPTED
# -> header: DEK-Info: AES-256-CBC,9109ADCB4F7897FFE33C918579F8F454
# -> body: 1600 base64 chars -> 1200 bytes, 75 blocks
# -> salt = iv[0..7] = 9109adcb4f7897ff
# -> D1 = MD5(pass || salt)      = d26920d5e47926378739612dac80d135
# -> D2 = MD5(D1 || pass || salt) = bb55dc5a2a598fb549b46f96ba727551
# -> EVP_BytesToKey(aes-256-cbc, md5, salt, pass, count 1): same 32-byte key
# -> last 16 bytes 431c8588fe350a0a0a0a0a0a0a0a0a0a
# -> padding: 10 bytes of 0a, plaintext 1190 bytes, first 4 308204a2
# -> compare with format_pkcs1.der (1190 bytes): identical
```

</details>

- `salt = iv[0..7] = 9109adcb4f7897ff`: salt không được lưu riêng, nó là nửa đầu của IV. Khi ghi, OpenSSL lấy một IV ngẫu nhiên rồi dùng luôn làm salt ([pem_lib.c L371-L378](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_lib.c#L371-L378)). Khi đọc, `PEM_do_header` truyền IV vào chỗ salt ([L448-L449](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_lib.c#L448-L449)), và `EVP_BytesToKey` đọc 8 byte đầu của nó ([evp_key.c L107-L108](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/evp_key.c#L107-L108)).
- `D1` và `D2`: vòng lặp của `EVP_BytesToKey` băm khối của vòng trước, rồi passphrase, rồi salt. Với `count` = 1, nó không băm lại lần nào ([evp_key.c L99-L120](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/evp_key.c#L99-L120)). IV không được kéo ra từ passphrase mà lấy thẳng từ `DEK-Info`.
- `body: 1600 base64 chars -> 1200 bytes, 75 blocks`: $1190 \bmod 16 = 6$, nên padding dài 10 byte `0a`. 16 byte cuối gồm 6 byte cuối của $q_{Inv}$ (`43 1c 85 88 fe 35`) và mười byte `0a`.
- `first 4 308204a2` và `identical`: 1190 byte bản rõ bắt đầu bằng header của RSAPrivateKey (offset 26 ở bảng mục 9.2) và trùng với DER của PKCS#1.

Dạng cũ không có phép kiểm toàn vẹn nào ngoài padding của CBC. Lab dưới đây đo hai loại hỏng trên `example/private-legacy-encrypted.pem`. Loại thứ nhất là 25500 passphrase sai, từ `wrong-0` tới `wrong-25499`. Mỗi passphrase được kiểm hai lần. Chương trình tự giải mã và tự kiểm padding, rồi đọc file bằng `PEM_read_bio_PrivateKey` và lấy cả hàng đợi lỗi. Các passphrase được gom nhóm theo kết quả tự kiểm và danh sách lỗi của OpenSSL. Loại thứ hai là IV hỏng. Chương trình đổi bit thấp của một byte IV trong `DEK-Info`, ghi ra file PEM mới, rồi giải mã bằng passphrase đúng. Byte 0 thuộc nửa đầu của IV, tức thuộc salt. Byte 8 và byte 12 thuộc nửa sau. Ở block bản rõ đầu, chúng rơi vào header và giá trị của $n$. Script tự tạo DER của PKCS#1 để so, và chạy `openssl pkey` trên từng trường hợp:

<details>
<summary>Code</summary>

```cpp
// Failure cases of a legacy encrypted PEM ("Proc-Type: 4,ENCRYPTED",
// "DEK-Info: AES-256-CBC,<IV>", key = EVP_BytesToKey(MD5, salt = IV[0..7])).
// Mode "wrong": tries N wrong passphrases wrong-0 .. wrong-(N-1). Each one is
// checked twice: by hand (CBC padding of the decrypted body) and by OpenSSL
// (PEM_read_bio_PrivateKey on the file, error queue collected). Passphrases
// are grouped by the own verdict and the exact error list.
// Mode "iv": flips bits of one IV byte in DEK-Info, writes the changed PEM,
// decrypts it by hand with the right passphrase, compares the plaintext with
// the PKCS#1 DER, then reads the changed PEM with PEM_read_bio_PrivateKey.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra legacy_err.cpp -o legacy_err -lcrypto && bash legacy_err.sh
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;

static void fail(const char* msg) {
    std::printf("error: %s\n", msg);
    std::exit(1);
}

static std::string hex(const unsigned char* p, size_t n) {
    std::string s;
    char buf[3];
    for (size_t i = 0; i < n; i++) {
        std::snprintf(buf, sizeof buf, "%02x", p[i]);
        s += buf;
    }
    return s;
}

static bytes read_file(const char* path) {
    std::ifstream f(path, std::ios::binary);
    if (!f)
        fail("cannot open file");
    return bytes(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

struct legacy_pem {
    std::vector<std::string> lines;
    size_t dek_line = 0;
    bytes iv, ct;
};

static legacy_pem parse(const char* path) {
    legacy_pem p;
    std::ifstream f(path);
    std::string line, b64;
    bool in_body = false, have_dek = false;
    while (std::getline(f, line)) {
        p.lines.push_back(line);
        if (line.rfind("-----", 0) == 0)
            continue;
        if (!in_body && line.empty()) {
            in_body = true;
            continue;
        }
        if (in_body) {
            b64 += line;
        } else if (line.rfind("DEK-Info: AES-256-CBC,", 0) == 0) {
            have_dek = true;
            p.dek_line = p.lines.size() - 1;
            std::string iv_hex = line.substr(22);
            if (iv_hex.size() != 32)
                fail("IV is not 16 bytes");
            for (size_t i = 0; i < 16; i++) {
                std::string two = iv_hex.substr(2 * i, 2);
                p.iv.push_back((unsigned char)std::strtoul(two.c_str(), nullptr, 16));
            }
        }
    }
    if (!have_dek)
        fail("no DEK-Info: AES-256-CBC line");
    p.ct.resize(b64.size() / 4 * 3);
    int n = EVP_DecodeBlock(p.ct.data(), (const unsigned char*)b64.data(), (int)b64.size());
    if (n < 0)
        fail("bad base64");
    size_t eq = 0;
    while (eq < b64.size() && b64[b64.size() - 1 - eq] == '=')
        eq++;
    p.ct.resize((size_t)n - eq);
    return p;
}

// PEM_do_header: EVP_BytesToKey(cipher, MD5, salt = &iv[0], pass, count 1)
static bytes derive(const bytes& iv, const std::string& pass) {
    bytes key(32);
    if (EVP_BytesToKey(EVP_aes_256_cbc(), EVP_md5(), iv.data(), (const unsigned char*)pass.data(),
                       (int)pass.size(), 1, key.data(), nullptr) != 32)
        fail("EVP_BytesToKey");
    return key;
}

static bytes decrypt(const bytes& key, const bytes& iv, const bytes& ct) {
    bytes pt(ct.size());
    int len1 = 0, len2 = 0;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!EVP_DecryptInit_ex(ctx, EVP_aes_256_cbc(), nullptr, key.data(), iv.data()) ||
        !EVP_CIPHER_CTX_set_padding(ctx, 0) ||
        !EVP_DecryptUpdate(ctx, pt.data(), &len1, ct.data(), (int)ct.size()) ||
        !EVP_DecryptFinal_ex(ctx, pt.data() + len1, &len2))
        fail("aes");
    EVP_CIPHER_CTX_free(ctx);
    return pt;
}

// The two checks of ossl_cipher_unpadblock, in the same order.
enum pad_verdict { pad_bad_last, pad_bad_bytes, pad_ok };

static pad_verdict check_pad(const bytes& pt) {
    size_t k = pt.back();
    if (k == 0 || k > 16)
        return pad_bad_last;
    for (size_t i = pt.size() - k; i < pt.size(); i++)
        if (pt[i] != k)
            return pad_bad_bytes;
    return pad_ok;
}

static const char* verdict_text(pad_verdict v) {
    if (v == pad_bad_last)
        return "last byte 00 or above 10";
    if (v == pad_bad_bytes)
        return "last byte 01..10, earlier padding byte wrong";
    return "padding valid";
}

static std::string base_name(const char* path) {
    const char* slash = std::strrchr(path, '/');
    return slash != nullptr ? slash + 1 : path;
}

// Read the file with OpenSSL's reader (u = passphrase, used by
// PEM_def_callback); return the error queue, oldest first.
static std::string openssl_read(const char* path, const std::string& pass, bool& loaded) {
    ERR_clear_error();
    BIO* bio = BIO_new_file(path, "r");
    EVP_PKEY* pkey = PEM_read_bio_PrivateKey(bio, nullptr, nullptr, (void*)pass.c_str());
    loaded = pkey != nullptr;
    EVP_PKEY_free(pkey);
    BIO_free(bio);
    std::string out;
    const char *file, *func, *data;
    int line, flags;
    unsigned long e;
    while ((e = ERR_get_error_all(&file, &line, &func, &data, &flags)) != 0) {
        out += "  " + base_name(file) + ":" + std::to_string(line) + " " + func + ": " +
               ERR_reason_error_string(e);
        if ((flags & ERR_TXT_STRING) != 0 && data[0] != '\0')
            out += std::string(" [") + data + "]";
        out += "\n";
    }
    return out;
}

struct group {
    long count = 0;
    pad_verdict verdict;
    std::string first, head, errors;
};

static void run_wrong(const char* path, const bytes& want, long n) {
    legacy_pem p = parse(path);
    long per_verdict[3] = {0, 0, 0};
    long der_start = 0, loaded_count = 0;
    std::vector<group> groups;
    std::map<std::string, size_t> index;
    for (long i = 0; i < n; i++) {
        std::string pass = "wrong-" + std::to_string(i);
        bytes pt = decrypt(derive(p.iv, pass), p.iv, p.ct);
        pad_verdict v = check_pad(pt);
        per_verdict[v]++;
        if (v == pad_ok && std::memcmp(pt.data(), want.data(), 4) == 0)
            der_start++;
        bool loaded = false;
        std::string errors = openssl_read(path, pass, loaded);
        if (loaded)
            loaded_count++;
        std::string key = std::to_string(v) + "\n" + errors;
        auto it = index.find(key);
        if (it == index.end()) {
            it = index.emplace(key, groups.size()).first;
            groups.push_back({0, v, pass, hex(pt.data(), 4), errors});
        }
        groups[it->second].count++;
    }
    double s = 0, q = 1;
    for (int i = 1; i <= 16; i++) {
        q /= 256;
        s += q;
    }
    std::printf("wrong passphrases tried: %ld\n", n);
    std::printf("own check, %s: %ld (expected n * 240/256 = %.2f)\n", verdict_text(pad_bad_last),
                per_verdict[pad_bad_last], n * 240.0 / 256);
    std::printf("own check, %s: %ld (expected n * (16/256 - sum) = %.2f)\n",
                verdict_text(pad_bad_bytes), per_verdict[pad_bad_bytes], n * (16.0 / 256 - s));
    std::printf("own check, %s: %ld (expected n * sum 256^-i, i=1..16 = %.2f)\n",
                verdict_text(pad_ok), per_verdict[pad_ok], n * s);
    std::printf("padding valid and first 4 bytes %s: %ld\n", hex(want.data(), 4).c_str(), der_start);
    std::printf("PEM_read_bio_PrivateKey returned a key: %ld\n", loaded_count);
    for (size_t g = 0; g < groups.size(); g++) {
        const group& x = groups[g];
        std::printf("group %zu: %ld passphrases, own: %s, first %s, plaintext starts %s\n", g + 1,
                    x.count, verdict_text(x.verdict), x.first.c_str(), x.head.c_str());
        std::printf("%s", x.errors.c_str());
    }
}

static void run_iv(const char* path, const bytes& want, const std::string& pass, size_t idx,
                   unsigned mask, const char* out_path) {
    legacy_pem p = parse(path);
    bytes iv = p.iv;
    iv[idx] ^= (unsigned char)mask;
    std::string iv_hex;
    char buf[3];
    for (unsigned char c : iv) {
        std::snprintf(buf, sizeof buf, "%02X", c);
        iv_hex += buf;
    }
    p.lines[p.dek_line] = "DEK-Info: AES-256-CBC," + iv_hex;
    std::ofstream out(out_path);
    for (const std::string& line : p.lines)
        out << line << "\n";
    out.close();
    std::printf("%s: %s\n", base_name(out_path).c_str(), p.lines[p.dek_line].c_str());

    bytes key = derive(iv, pass);
    bool same_key = key == derive(p.iv, pass);
    std::printf("salt = iv[0..7] = %s, key %s... (%s)\n", hex(iv.data(), 8).c_str(),
                hex(key.data(), 8).c_str(),
                same_key ? "same as with the original IV" : "DIFFERENT from the original IV");
    bytes pt = decrypt(key, iv, p.ct);
    pad_verdict v = check_pad(pt);
    std::printf("own padding check: %s, last 2 bytes %s\n", verdict_text(v),
                hex(pt.data() + pt.size() - 2, 2).c_str());
    // CBC: P_1 = D_K(C_1) xor IV, P_i = D_K(C_i) xor C_(i-1) for i > 1
    size_t diff = 0, first = want.size();
    for (size_t i = 0; i < want.size(); i++) {
        if (pt[i] != want[i]) {
            diff++;
            if (first == want.size())
                first = i;
        }
    }
    if (diff == 0) {
        std::printf("first %zu bytes vs PKCS#1 DER: identical\n", want.size());
        return;
    }
    std::printf("first %zu bytes vs PKCS#1 DER: %zu differ, first at offset %zu (%02x -> %02x)\n",
                want.size(), diff, first, want[first], pt[first]);
    std::printf("block 1 now:  %s\n", hex(pt.data(), 16).c_str());
    std::printf("block 1 want: %s\n", hex(want.data(), 16).c_str());
    bool loaded = false;
    std::string errors = openssl_read(out_path, pass, loaded);
    std::printf("PEM_read_bio_PrivateKey: %s\n%s", loaded ? "key loaded" : "NULL", errors.c_str());
}

int main(int argc, char** argv) {
    if (argc == 5 && std::strcmp(argv[1], "wrong") == 0) {
        run_wrong(argv[2], read_file(argv[3]), std::atol(argv[4]));
        return 0;
    }
    if (argc == 8 && std::strcmp(argv[1], "iv") == 0) {
        run_iv(argv[2], read_file(argv[3]), argv[4], std::strtoul(argv[5], nullptr, 10),
               (unsigned)std::strtoul(argv[6], nullptr, 16), argv[7]);
        return 0;
    }
    fail("usage: legacy_err wrong enc.pem pkcs1.der N | iv enc.pem pkcs1.der pass byte mask out.pem");
}
```

```bash
#!/bin/bash
# Wrong passphrases and corrupted DEK-Info IVs on a legacy encrypted PEM.
# The thread id at the start of each openssl error line and trailing spaces
# are cut. Run from the note directory: bash legacy_err.sh
enc=example/private-legacy-encrypted.pem
pass=test-passphrase
cut_tid() { sed 's/^[0-9A-F]*:error:/error:/; s/ *$//'; }
# pkey -outform DER writes PKCS#1 (section 9.2)
openssl pkey -in example/private.pem -outform DER -out legacy_err_pkcs1.der
./legacy_err wrong $enc legacy_err_pkcs1.der 25500
for pw in wrong-0 wrong-23 wrong-309; do
    echo "== openssl pkey -passin pass:$pw"
    openssl pkey -in $enc -passin pass:$pw -noout 2>&1 | cut_tid
done
# byte 0: salt half of the IV; byte 8: header of n; byte 12: value of n
for b in 0 8 12; do
    out=legacy_err_iv$b.pem
    echo "== IV byte $b xor 01"
    ./legacy_err iv $enc legacy_err_pkcs1.der $pass $b 01 $out
    echo "-- openssl pkey -noout"
    openssl pkey -in $out -passin pass:$pass -noout 2>&1 | cut_tid
    rc=${PIPESTATUS[0]}
    echo "exit $rc"
    if [ "$rc" -eq 0 ]; then
        echo "-- openssl rsa -modulus, first 16 hex digits: original, then $out"
        openssl rsa -in example/private.pem -modulus -noout | cut -c 1-24
        openssl rsa -in $out -passin pass:$pass -modulus -noout | cut -c 1-24
        echo "-- openssl pkey -check -noout"
        openssl pkey -in $out -passin pass:$pass -check -noout 2>&1 | cut_tid
        echo "exit ${PIPESTATUS[0]}"
    fi
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra legacy_err.cpp -o legacy_err -lcrypto && bash legacy_err.sh
# -> wrong passphrases tried: 25500
# -> own check, last byte 00 or above 10: 23918 (expected n * 240/256 = 23906.25)
# -> own check, last byte 01..10, earlier padding byte wrong: 1479 (expected n * (16/256 - sum) = 1493.75)
# -> own check, padding valid: 103 (expected n * sum 256^-i, i=1..16 = 100.00)
# -> padding valid and first 4 bytes 308204a2: 0
# -> PEM_read_bio_PrivateKey returned a key: 0
# -> group 1: 23918 passphrases, own: last byte 00 or above 10, first wrong-0, plaintext starts c4112d42
# ->   ciphercommon_block.c:124 ossl_cipher_unpadblock: bad decrypt
# ->   pem_lib.c:467 PEM_do_header: bad decrypt
# -> group 2: 1479 passphrases, own: last byte 01..10, earlier padding byte wrong, first wrong-23, plaintext starts a98fa40c
# ->   ciphercommon_block.c:129 ossl_cipher_unpadblock: bad decrypt
# ->   pem_lib.c:467 PEM_do_header: bad decrypt
# -> group 3: 40 passphrases, own: padding valid, first wrong-309, plaintext starts cb6615bf
# ->   decoder_lib.c:101 OSSL_DECODER_from_bio: unsupported [No supported data to decode. Input type: PEM]
# ->   tasn_dec.c:1198 asn1_check_tlen: wrong tag
# ->   tasn_dec.c:349 asn1_item_embed_d2i: nested asn1 error [Type=RSAPrivateKey]
# ->   tasn_dec.c:1198 asn1_check_tlen: wrong tag
# ->   tasn_dec.c:349 asn1_item_embed_d2i: nested asn1 error [Type=PKCS8_PRIV_KEY_INFO]
# -> group 4: 55 passphrases, own: padding valid, first wrong-361, plaintext starts 8e943041
# ->   decoder_lib.c:101 OSSL_DECODER_from_bio: unsupported [No supported data to decode. Input type: PEM]
# ->   asn1_lib.c:105 ASN1_get_object: header too long
# ->   tasn_dec.c:1188 asn1_check_tlen: bad object header
# ->   tasn_dec.c:349 asn1_item_embed_d2i: nested asn1 error [Type=RSAPrivateKey]
# ->   asn1_lib.c:105 ASN1_get_object: header too long
# ->   tasn_dec.c:1188 asn1_check_tlen: bad object header
# ->   tasn_dec.c:349 asn1_item_embed_d2i: nested asn1 error [Type=PKCS8_PRIV_KEY_INFO]
# -> group 5: 7 passphrases, own: padding valid, first wrong-2313, plaintext starts 7b84d4df
# ->   decoder_lib.c:101 OSSL_DECODER_from_bio: unsupported [No supported data to decode. Input type: PEM]
# ->   asn1_lib.c:95 ASN1_get_object: too long
# ->   tasn_dec.c:1188 asn1_check_tlen: bad object header
# ->   tasn_dec.c:349 asn1_item_embed_d2i: nested asn1 error [Type=RSAPrivateKey]
# ->   asn1_lib.c:95 ASN1_get_object: too long
# ->   tasn_dec.c:1188 asn1_check_tlen: bad object header
# ->   tasn_dec.c:349 asn1_item_embed_d2i: nested asn1 error [Type=PKCS8_PRIV_KEY_INFO]
# -> group 6: 1 passphrases, own: padding valid, first wrong-11435, plaintext starts 303d5993
# ->   decoder_lib.c:101 OSSL_DECODER_from_bio: unsupported [No supported data to decode. Input type: PEM]
# ->   asn1_lib.c:105 ASN1_get_object: header too long
# ->   tasn_dec.c:1188 asn1_check_tlen: bad object header
# ->   tasn_dec.c:752 asn1_d2i_ex_primitive: nested asn1 error
# ->   tasn_dec.c:685 asn1_template_noexp_d2i: nested asn1 error [Field=version, Type=RSAPrivateKey]
# ->   asn1_lib.c:105 ASN1_get_object: header too long
# ->   tasn_dec.c:1188 asn1_check_tlen: bad object header
# ->   tasn_dec.c:752 asn1_d2i_ex_primitive: nested asn1 error
# ->   tasn_dec.c:685 asn1_template_noexp_d2i: nested asn1 error [Field=version, Type=PKCS8_PRIV_KEY_INFO]
# -> == openssl pkey -passin pass:wrong-0
# -> Could not read key from example/private-legacy-encrypted.pem
# -> error:1C800064:Provider routines:ossl_cipher_unpadblock:bad decrypt:../providers/implementations/ciphers/ciphercommon_block.c:124:
# -> error:04800065:PEM routines:PEM_do_header:bad decrypt:../crypto/pem/pem_lib.c:467:
# -> == openssl pkey -passin pass:wrong-23
# -> Could not read key from example/private-legacy-encrypted.pem
# -> error:1C800064:Provider routines:ossl_cipher_unpadblock:bad decrypt:../providers/implementations/ciphers/ciphercommon_block.c:129:
# -> error:04800065:PEM routines:PEM_do_header:bad decrypt:../crypto/pem/pem_lib.c:467:
# -> == openssl pkey -passin pass:wrong-309
# -> Could not read key from example/private-legacy-encrypted.pem
# -> error:1608010C:STORE routines:ossl_store_handle_load_result:unsupported:../crypto/store/store_result.c:151:
# -> == IV byte 0 xor 01
# -> legacy_err_iv0.pem: DEK-Info: AES-256-CBC,9009ADCB4F7897FFE33C918579F8F454
# -> salt = iv[0..7] = 9009adcb4f7897ff, key 90cf9785a33a0eac... (DIFFERENT from the original IV)
# -> own padding check: last byte 00 or above 10, last 2 bytes 46fc
# -> first 1190 bytes vs PKCS#1 DER: 1187 differ, first at offset 0 (30 -> a7)
# -> block 1 now:  a7e86b69447ba6eeec364baaab6e87c6
# -> block 1 want: 308204a20201000282010100b20fb6a4
# -> PEM_read_bio_PrivateKey: NULL
# ->   ciphercommon_block.c:124 ossl_cipher_unpadblock: bad decrypt
# ->   pem_lib.c:467 PEM_do_header: bad decrypt
# -> -- openssl pkey -noout
# -> Could not read key from legacy_err_iv0.pem
# -> error:1C800064:Provider routines:ossl_cipher_unpadblock:bad decrypt:../providers/implementations/ciphers/ciphercommon_block.c:124:
# -> error:04800065:PEM routines:PEM_do_header:bad decrypt:../crypto/pem/pem_lib.c:467:
# -> exit 1
# -> == IV byte 8 xor 01
# -> legacy_err_iv8.pem: DEK-Info: AES-256-CBC,9109ADCB4F7897FFE23C918579F8F454
# -> salt = iv[0..7] = 9109adcb4f7897ff, key d26920d5e4792637... (same as with the original IV)
# -> own padding check: padding valid, last 2 bytes 0a0a
# -> first 1190 bytes vs PKCS#1 DER: 1 differ, first at offset 8 (82 -> 83)
# -> block 1 now:  308204a20201000283010100b20fb6a4
# -> block 1 want: 308204a20201000282010100b20fb6a4
# -> PEM_read_bio_PrivateKey: NULL
# ->   decoder_lib.c:101 OSSL_DECODER_from_bio: unsupported [No supported data to decode. Input type: PEM]
# ->   asn1_lib.c:95 ASN1_get_object: too long
# ->   tasn_dec.c:1188 asn1_check_tlen: bad object header
# ->   tasn_dec.c:752 asn1_d2i_ex_primitive: nested asn1 error
# ->   tasn_dec.c:685 asn1_template_noexp_d2i: nested asn1 error [Field=n, Type=RSAPrivateKey]
# ->   asn1_lib.c:95 ASN1_get_object: too long
# ->   tasn_dec.c:1188 asn1_check_tlen: bad object header
# ->   tasn_dec.c:349 asn1_item_embed_d2i: nested asn1 error [Type=X509_ALGOR]
# ->   tasn_dec.c:685 asn1_template_noexp_d2i: nested asn1 error [Field=pkeyalg, Type=PKCS8_PRIV_KEY_INFO]
# -> -- openssl pkey -noout
# -> Could not read key from legacy_err_iv8.pem
# -> error:1608010C:STORE routines:ossl_store_handle_load_result:unsupported:../crypto/store/store_result.c:151:
# -> exit 1
# -> == IV byte 12 xor 01
# -> legacy_err_iv12.pem: DEK-Info: AES-256-CBC,9109ADCB4F7897FFE33C918578F8F454
# -> salt = iv[0..7] = 9109adcb4f7897ff, key d26920d5e4792637... (same as with the original IV)
# -> own padding check: padding valid, last 2 bytes 0a0a
# -> first 1190 bytes vs PKCS#1 DER: 1 differ, first at offset 12 (b2 -> b3)
# -> block 1 now:  308204a20201000282010100b30fb6a4
# -> block 1 want: 308204a20201000282010100b20fb6a4
# -> PEM_read_bio_PrivateKey: key loaded
# -> -- openssl pkey -noout
# -> exit 0
# -> -- openssl rsa -modulus, first 16 hex digits: original, then legacy_err_iv12.pem
# -> Modulus=B20FB6A43ECF8F33
# -> Modulus=B30FB6A43ECF8F33
# -> -- openssl pkey -check -noout
# -> Key is invalid
# -> error:0200007F:rsa routines:rsa_validate_keypair_multiprime:n does not equal p q:../crypto/rsa/rsa_chk.c:105:
# -> exit 1
```

</details>

**Passphrase sai: phép tự kiểm**

- Ba dòng `own check` làm đúng hai bước của `ossl_cipher_unpadblock`, theo cùng thứ tự ([ciphercommon_block.c L122-L131](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_block.c#L122-L131)). Byte cuối bằng `00` hay lớn hơn `10` thì trượt ngay. Byte cuối từ `01` tới `10` thì các byte padding trước nó còn phải bằng nó.
- Với khóa sai, block cuối coi như ngẫu nhiên. Byte cuối rơi vào 240 trên 256 giá trị xấu, nên số dự đoán là $25500 \cdot 240/256 = 23906.25$. Số đo là 23918.
- Xác suất qua padding là $\sum_{i=1}^{16} 256^{-i} \approx 1/255$, như ở mục 9.4. Số dự đoán là 100.00, số đo là 103. Độ lệch chuẩn của số này cỡ $\sqrt{100} = 10$, nên 103 nằm trong dao động ngẫu nhiên.
- Phần còn lại là byte cuối hợp lệ nhưng byte trước nó sai: $25500 \cdot 16/256 - 100 = 1493.75$. Số đo là 1479. Ba số đo cộng lại đúng 25500.
- `first 4 bytes 308204a2: 0`: không bản rõ nào trong 103 bắt đầu bằng header của RSAPrivateKey. Mỗi lần thử, sự kiện đó có xác suất $2^{-32}$.
- `returned a key: 0`: `PEM_read_bio_PrivateKey` từ chối cả 25500 passphrase sai.
- Sáu nhóm có tổng đúng bằng ba dòng `own check`: 23918, 1479, và $40 + 55 + 7 + 1 = 103$. Mỗi danh sách lỗi của OpenSSL ứng với đúng một kết quả tự kiểm. Không có passphrase nào mà hai bên kết luận khác nhau.
- Cột `plaintext starts` là 4 byte đầu bản rõ của passphrase đầu tiên trong nhóm.

**Nhóm 1 và 2: lỗi padding**

- `PEM_do_header` kéo khóa từ passphrase và 8 byte đầu của IV ([pem_lib.c L448-L449](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_lib.c#L448-L449)). Nó giải mã với cả 16 byte IV ([L456-L458](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_lib.c#L456-L458)).
- Padding chỉ được kiểm trong `EVP_DecryptFinal_ex` ([pem_lib.c L462](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_lib.c#L462), [ciphercommon.c L438](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon.c#L438)). Nhóm 1 trượt ở `ciphercommon_block.c:124`, nhóm 2 ở dòng 129, giống mục 9.4.
- Sau đó `PEM_do_header` thêm `bad decrypt` của riêng nó ở `pem_lib.c:467` ([L464-L467](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_lib.c#L464-L467)). Dòng 467 trùng dòng ở tag.
- Không có dòng `maybe wrong password` như ở mục 9.4. Dòng đó thuộc `PKCS12_pbe_crypt_ex`, còn dạng cũ chỉ đi qua `PEM_do_header`.

**Nhóm 3 tới 6: lỗi DER**

- `PEM_read_bio_PrivateKey` thử hai đường ([pem_pkey.c L232-L243](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_pkey.c#L232-L243)). Đường decoder chạy trước. Nó không ra khóa thì đường cũ (legacy) đọc lại file từ đầu. Cả hai cùng hỏng thì lỗi của cả hai được giữ.
- Ở đường decoder, `pem2der` gọi `PEM_get_EVP_CIPHER_INFO` và `PEM_do_header` ([decode_pem2der.c L155-L166](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/decode_pem2der.c#L155-L166)). Padding hỏng thì nó trả 0, và `decoder_process` giữ lỗi lại ([decoder_lib.c L977-L980](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/encode_decode/decoder_lib.c#L977-L980)).
- Padding qua thì `pem2der` chuyển DER cho decoder `type-specific` của RSA ([decode_pem2der.c L122](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/decode_pem2der.c#L122)). Decoder này parse hỏng nhưng vẫn trả 1, coi như không tìm thấy gì ([decode_der2key.c L268-L273](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/decode_der2key.c#L268-L273)). Vì nó trả 1, `decoder_process` xóa lỗi parse của nó ([decoder_lib.c L982](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/encode_decode/decoder_lib.c#L982)).
- Không còn lỗi mới nào, nên `OSSL_DECODER_from_bio` thêm `No supported data to decode.` ([decoder_lib.c L99-L104](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/encode_decode/decoder_lib.c#L99-L104)). Đó là dòng đầu của nhóm 3 tới 6. Dòng 101 trùng dòng `ERR_raise_data` ở tag.
- Đường cũ đặt mark trước khi đọc PEM ([pem_pkey.c L108-L115](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_pkey.c#L108-L115)). Padding hỏng thì nó xóa lỗi của lần giải mã thứ hai. Vì vậy nhóm 1 và 2 chỉ có một cặp lỗi.
- Padding qua thì đường cũ thấy tên `RSA PRIVATE KEY` và gọi `ossl_d2i_PrivateKey_legacy` ([pem_pkey.c L170-L176](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_pkey.c#L170-L176)). Hàm này thử `d2i_RSAPrivateKey`, rồi thử PKCS#8 ([d2i_pr.c L102-L113](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/d2i_pr.c#L102-L113), [rsa_ameth.c L131](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ameth.c#L131)).
- Lỗi của cả hai lần thử được giữ. Vì vậy mỗi lỗi DER xuất hiện hai lần, một lần với `Type=RSAPrivateKey` và một lần với `Type=PKCS8_PRIV_KEY_INFO`. Tên kiểu và tên trường được gắn vào lỗi cuối của mỗi lần ([tasn_dec.c L482-L487](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/tasn_dec.c#L482-L487)).
- `asn1_check_tlen` đọc header trước, rồi mới so tag ([tasn_dec.c L1158](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/tasn_dec.c#L1158), [L1177-L1190](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/tasn_dec.c#L1177-L1190)). Vì vậy vài byte đầu của bản rõ quyết định nhóm.
- Nhóm 3, `wrong-309`, bắt đầu bằng `cb 66`. `66` là length dạng ngắn, 102 byte, vừa trong dữ liệu. Header hợp lệ, nhưng tag `cb` không phải SEQUENCE `30`, nên lỗi là `wrong tag`.
- Nhóm 4, `wrong-361`, bắt đầu bằng `8e 94`. `94` là length dạng dài với 20 byte length. `asn1_get_length` từ chối hơn 8 byte ([asn1_lib.c L130-L140](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/asn1_lib.c#L130-L140)). `ASN1_get_object` báo `header too long` ([L88-L89](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/asn1_lib.c#L88-L89), [L104-L106](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/asn1_lib.c#L104-L106)).
- Nhóm 5, `wrong-2313`, bắt đầu bằng `7b 84 d4 df`. `84` là length dài 4 byte. Giá trị bắt đầu bằng `d4 df`, tức ít nhất 3571384320 byte, vượt xa dữ liệu còn lại. `ASN1_get_object` báo `too long` và bật bit lỗi `0x80` ([asn1_lib.c L94-L101](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/asn1_lib.c#L94-L101)).
- Ở nhóm 4 và 5, `asn1_check_tlen` thấy bit `0x80` và báo thêm `bad object header` ([tasn_dec.c L1177-L1180](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/tasn_dec.c#L1177-L1180)). Header của SEQUENCE hỏng thì `asn1_item_embed_d2i` báo `nested asn1 error` ([L346-L350](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/tasn_dec.c#L346-L350)).
- Nhóm 6, `wrong-11435`, bắt đầu bằng `30 3d`: một SEQUENCE dài 61 byte, header hợp lệ. Lỗi rơi vào trường đầu tiên. `59 93` có length dài 19 byte, nên lại là `header too long`.
- Lỗi đó được báo qua `asn1_d2i_ex_primitive` và `asn1_template_noexp_d2i` ([tasn_dec.c L749-L753](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/tasn_dec.c#L749-L753), [L682-L686](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/tasn_dec.c#L682-L686)). Vì vậy dòng cuối mang `Field=version`.
- Số dòng của `tasn_dec.c` in ra 1188 và 1198 ứng với dòng 1178 và 1188 ở tag, lệch +10. Hai lý do này mỗi lý do chỉ có một `ERR_raise` trong file. Các dòng 349, 685, 752 của `tasn_dec.c` và 95, 105 của `asn1_lib.c` trùng tag.

**`openssl pkey` với passphrase sai**

- `wrong-0` và `wrong-23` in đúng hai lỗi của nhóm 1 và 2. Không có dòng `store_result.c:151` như ở mục 9.4.
- Lý do: `openssl pkey` đọc khóa qua OSSL_STORE. Với dạng cũ, phép giải mã nằm trong `pem2der`, trước khi có đối tượng nào tới bộ xử lý kết quả của store. `pem2der` hỏng thì `file_load_file` giữ lỗi, vì lỗi cuối không phải `unsupported` của decoder ([file_store.c L537-L546](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/storemgmt/file_store.c#L537-L546)).
- `wrong-309` chỉ còn một dòng `store_result.c:151`. Decoder của store là `der2obj`, nhận mọi DER ([file_store.c L465-L490](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/storemgmt/file_store.c#L465-L490), [file_store_any2obj.c L256-L257](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/storemgmt/file_store_any2obj.c#L256-L257)). Các decoder thêm vào chỉ là decoder sinh ra DER cho nó, như `pem2der` ([decoder_lib.c L455-L459](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/encode_decode/decoder_lib.c#L455-L459)). Không decoder nào sinh ra khóa.
- DER sau giải mã tới `ossl_store_handle_load_result`. `try_key` parse hỏng giữa `ERR_set_mark` và `ERR_pop_to_mark`, nên lỗi DER bị xóa ([store_result.c L133-L136](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/store/store_result.c#L133-L136)). Không loại nào khớp, nên dòng 151 báo `unsupported` ([L150-L151](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/store/store_result.c#L150-L151)).
- Vì vậy `openssl pkey` không in lỗi DER của dạng cũ. Theo source, mọi passphrase sai qua được padding đều cho đúng dòng này. Muốn thấy lỗi DER thì phải gọi API.

**IV hỏng**

- `legacy_err_iv0.pem`: byte 0 của IV cũng là byte 0 của salt. Khóa đổi hoàn toàn, `90cf9785...` thay vì `d26920d5...`. Cả 75 block giải mã ra dữ liệu ngẫu nhiên.
- 1187 trên 1190 byte khác DER. 3 byte trùng là ngẫu nhiên, gần với kỳ vọng $1190/256 \approx 4.6$.
- Byte cuối `fc` trượt phép kiểm đầu, và OpenSSL báo y như một passphrase sai ở nhóm 1. Nhìn lỗi thì không phân biệt được IV hỏng với passphrase sai.
- `legacy_err_iv8.pem`: salt vẫn là `9109adcb4f7897ff`, nên khóa giữ nguyên. `d26920d5...` chính là $D_1$ của lab trên.
- IV chỉ tham gia block đầu: block bản rõ đầu là kết quả giải mã AES của block bản mã đầu, XOR với IV. Từ block thứ hai, phép XOR dùng block bản mã đứng trước thay cho IV, nên các block đó không đổi.
- Vì vậy chỉ byte 8 khác, và khác đúng bit vừa đổi: `82` thành `83`. Block cuối không đổi, nên padding vẫn hợp lệ, và phép giải mã "thành công".
- Byte 8 là byte thứ hai trong header của $n$. Header bắt đầu ở offset 7 của PKCS#1, tức offset 33 ở bảng mục 9.2 trừ 26.
- `82` nói length có 2 byte. `83` nói 3 byte, nên length đọc thành `01 01 00` = 65792. Sau header chỉ còn $1190 - 12 = 1178$ byte, nên `ASN1_get_object` báo `too long`, kèm `Field=n`.
- Lần thử PKCS#8 hỏng ở trường `pkeyalg`. Sau `version`, PKCS#8 chờ một SEQUENCE AlgorithmIdentifier ở offset 7, và gặp đúng header hỏng đó.
- `openssl pkey` chỉ in `store_result.c:151`, giống hệt một passphrase sai qua padding. Thông tin `Field=n` chỉ thấy được qua API.
- `legacy_err_iv12.pem`: byte 12 là byte cao nhất của giá trị $n$, ngay sau byte dấu `00` ở offset 11. `b2` thành `b3`, nên $n$ tăng thêm $256^{255} = 2^{2040}$.
- DER vẫn hợp lệ. `bn_c2i` chỉ gọi `BN_bin2bn`, không kiểm gì thêm ([x_bignum.c L115-L128](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/x_bignum.c#L115-L128)). Callback của RSAPrivateKey chỉ xử lý thêm khóa nhiều thừa số ([rsa_asn1.c L40-L46](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_asn1.c#L40-L46)).
- Không bước nào so $n$ với $p q$ khi đọc khóa. `PEM_read_bio_PrivateKey` trả về khóa, và `openssl pkey -noout` không in gì, thoát với mã 0.
- Hai dòng `Modulus=` cho thấy khóa đọc được mang $n$ sai: `B30F...` thay vì `B20F...`.
- Chỉ `openssl pkey -check` bắt được lỗi này. `rsa_validate_keypair_multiprime` tính $p q$ rồi so với $n$ ([rsa_chk.c L100-L106](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_chk.c#L100-L106), mục 10.1). Dòng 105 trùng dòng ở tag.
- Với khóa hai thừa số, các phép kiểm còn lại chỉ dùng $p$, $q$, $d$, $e$ và các số CRT. Vì vậy chỉ có một lý do `n does not equal p q`.

> Dạng cũ không có phép kiểm toàn vẹn: đổi một byte ở nửa sau của IV trong `DEK-Info` thì đúng một byte bản rõ đổi theo. Nếu byte đó nằm trong giá trị của $n$, khóa vẫn được đọc mà không báo lỗi, và chỉ `openssl pkey -check` phát hiện ra.

So với PBES2, dạng cũ không có số vòng lặp để chỉnh, và chỉ dùng MD5. Mục sau đo hệ quả của điều đó.

### 9.6. Giá của một lần đoán passphrase

Kẻ lấy được file khóa mã hóa sẽ đoán passphrase. Mỗi lần đoán phải kéo ra khóa AES, rồi giải mã block cuối để kiểm padding. Chương trình dưới đây đo giá của từng phần, ghim CPU 2, chạy 7 lần. Mỗi lần chạy đo một vòng lặp 2000 lời gọi PBKDF2 với số vòng lặp đọc từ `example/private-encrypted.pem`, 1000000 lời gọi `EVP_BytesToKey`, và 1000000 lần dựng khóa AES-256 rồi giải mã một block:

<details>
<summary>Code</summary>

```cpp
// Cost of one passphrase guess: PBKDF2-HMAC-SHA256 with the iteration count
// of the encrypted PKCS#8 file (32-byte key) versus the legacy PEM key
// derivation EVP_BytesToKey(aes-256-cbc, MD5, 8-byte salt, count 1), plus
// the AES-256-CBC check of the last block that both formats need.
// Each run times a loop of many operations and prints the time per operation.
// Build and run (format_cost.sh reads iter from the file and pins CPU 2):
//   g++ -std=c++17 -O2 -Wall -Wextra format_cost.cpp -o format_cost -lcrypto
//   bash format_cost.sh
#include <openssl/evp.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>

using clk = std::chrono::steady_clock;

static const char pass[] = "test-passphrase";
// The 8-byte salt of example/private-encrypted.pem; EVP_BytesToKey reads 8 bytes.
static const unsigned char salt[8] = {0xbd, 0x28, 0xf8, 0x96, 0x62, 0x8e, 0x31, 0xd3};

static double us_per_op(clk::time_point t0, long ops) {
    return std::chrono::duration<double, std::micro>(clk::now() - t0).count() / ops;
}

static double time_pbkdf2(int iter, long ops) {
    unsigned char key[32];
    auto t0 = clk::now();
    for (long i = 0; i < ops; i++)
        PKCS5_PBKDF2_HMAC(pass, sizeof pass - 1, salt, 8, iter, EVP_sha256(), 32, key);
    return us_per_op(t0, ops);
}

static double time_bytes_to_key(long ops) {
    unsigned char key[32];
    auto t0 = clk::now();
    for (long i = 0; i < ops; i++)
        EVP_BytesToKey(EVP_aes_256_cbc(), EVP_md5(), salt, (const unsigned char*)pass,
                       sizeof pass - 1, 1, key, nullptr);
    return us_per_op(t0, ops);
}

// Key schedule plus one block decrypted: what a guess needs to test the padding.
static double time_last_block(long ops) {
    unsigned char key[32] = {1}, iv[16] = {2}, in[16] = {3}, out[32];
    int len = 0;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    auto t0 = clk::now();
    for (long i = 0; i < ops; i++) {
        key[0] = (unsigned char)i;
        EVP_DecryptInit_ex(ctx, EVP_aes_256_cbc(), nullptr, key, iv);
        EVP_CIPHER_CTX_set_padding(ctx, 0);
        EVP_DecryptUpdate(ctx, out, &len, in, 16);
    }
    double r = us_per_op(t0, ops);
    EVP_CIPHER_CTX_free(ctx);
    return r;
}

struct stats {
    double median, lo, hi;
};

static stats summary(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    size_t n = v.size();
    double mid = v[n / 2];
    if (n % 2 == 0)
        mid = (v[n / 2 - 1] + v[n / 2]) / 2;
    return {mid, v.front(), v.back()};
}

int main(int argc, char** argv) {
    if (argc != 3) {
        std::printf("usage: format_cost iter runs\n");
        return 1;
    }
    int iter = std::atoi(argv[1]);
    int runs = std::atoi(argv[2]);
    const long n_pbkdf2 = 2000, n_btk = 1000000, n_block = 1000000;
    std::vector<double> a, b, c;
    for (int r = 0; r < runs; r++) {
        a.push_back(time_pbkdf2(iter, n_pbkdf2));
        b.push_back(time_bytes_to_key(n_btk));
        c.push_back(time_last_block(n_block));
        std::printf("run %d: pbkdf2 %.2f us, bytes_to_key %.4f us, last block %.4f us\n", r + 1,
                    a.back(), b.back(), c.back());
    }
    stats sa = summary(a), sb = summary(b), sc = summary(c);
    std::printf("%d runs; loops of %ld, %ld and %ld operations\n", runs, n_pbkdf2, n_btk, n_block);
    std::printf("PBKDF2-HMAC-SHA256 iter %d: median %.2f us (min %.2f, max %.2f)\n", iter,
                sa.median, sa.lo, sa.hi);
    std::printf("EVP_BytesToKey MD5 count 1: median %.4f us (min %.4f, max %.4f)\n", sb.median,
                sb.lo, sb.hi);
    std::printf("AES-256 key setup + 1 block: median %.4f us (min %.4f, max %.4f)\n", sc.median,
                sc.lo, sc.hi);
    std::printf("PBKDF2 per iteration (one HMAC-SHA256): %.4f us\n", sa.median / iter);
    std::printf("ratio of key derivations: %.0f\n", sa.median / sb.median);
    std::printf("ratio per guess (derivation + last block): %.0f\n",
                (sa.median + sc.median) / (sb.median + sc.median));
    return 0;
}
```

```bash
#!/bin/bash
# Read the PBKDF2 iteration count from the encrypted PKCS#8 file, then time
# 7 runs pinned on CPU 2 (a P-core thread).
# Run from the note directory: bash format_cost.sh
enc=example/private-encrypted.pem
iter=$((16#$(openssl asn1parse -in $enc | grep -m1 INTEGER | sed 's/.*://')))
echo "iterationCount in $enc: $iter"
taskset -c 2 ./format_cost "$iter" 7
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra format_cost.cpp -o format_cost -lcrypto && bash format_cost.sh
# -> iterationCount in example/private-encrypted.pem: 2048
# -> run 1: pbkdf2 403.10 us, bytes_to_key 0.9606 us, last block 0.4312 us
# -> run 2: pbkdf2 404.23 us, bytes_to_key 0.9510 us, last block 0.4298 us
# -> run 3: pbkdf2 403.79 us, bytes_to_key 0.9521 us, last block 0.4281 us
# -> run 4: pbkdf2 405.51 us, bytes_to_key 0.9585 us, last block 0.4290 us
# -> run 5: pbkdf2 404.13 us, bytes_to_key 0.9553 us, last block 0.4302 us
# -> run 6: pbkdf2 404.90 us, bytes_to_key 0.9527 us, last block 0.4307 us
# -> run 7: pbkdf2 405.13 us, bytes_to_key 0.9523 us, last block 0.4302 us
# -> 7 runs; loops of 2000, 1000000 and 1000000 operations
# -> PBKDF2-HMAC-SHA256 iter 2048: median 404.23 us (min 403.10, max 405.51)
# -> EVP_BytesToKey MD5 count 1: median 0.9527 us (min 0.9510, max 0.9606)
# -> AES-256 key setup + 1 block: median 0.4302 us (min 0.4281, max 0.4312)
# -> PBKDF2 per iteration (one HMAC-SHA256): 0.1974 us
# -> ratio of key derivations: 424
# -> ratio per guess (derivation + last block): 293
```

</details>

- `PBKDF2-HMAC-SHA256 iter 2048: median 404.23 us`: khoảng 404 µs một lần (min-max 403-406 µs qua 7 lần chạy), tức $404.23 / 2048 = 0.1974$ µs cho mỗi vòng lặp. Mỗi vòng lặp chép trạng thái HMAC đã có khóa rồi băm 32 byte của vòng trước ([pbkdf2.c L344-L349](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/pbkdf2.c#L344-L349)). Khóa 32 byte bằng đúng một output SHA-256, nên PBKDF2 chỉ cần một block (RFC 8018 mục 5.2).
- `EVP_BytesToKey MD5 count 1: median 0.9527 us`: khoảng 0.95 µs, gồm hai lời gọi MD5.
- `ratio of key derivations: 424`: $404.23 / 0.9527$. `ratio per guess: 293`: cộng thêm 0.4302 µs dựng khóa AES và giải mã một block, phần mà cả hai dạng đều phải trả: $(404.23 + 0.4302) / (0.9527 + 0.4302)$.

Vậy trên P-core của CPU đo, với OpenSSL 3.0.2, mỗi lần đoán passphrase của PKCS#8 mã hóa tốn khoảng 293 lần một lần đoán của PEM kiểu cũ. Tỉ số 293 tăng theo số vòng lặp, và số vòng lặp nằm ngay trong file, nên 293 không phải hằng số của định dạng. Hai thời gian tuyệt đối thì đổi theo GPU hay CPU.

> Số vòng lặp chỉ nhân giá của mỗi lần đoán lên, không làm passphrase yếu thành mạnh. Ở 404 µs một lần, một CPU core như CPU đo vẫn thử được $10^{6} / 404.23 \approx 2474$ passphrase mỗi giây. Muốn tăng số vòng lặp thì ghi lại file bằng `openssl pkcs8 -topk8 -iter` ([openssl-pkcs8.pod.in L98-L101](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man1/openssl-pkcs8.pod.in#L98-L101)).

### 9.7. Kích thước file

Script dưới đây tính kích thước của bốn file PEM từ độ dài phần thân đã giải base64, cộng các dòng BEGIN, END và header, rồi so với `wc -c`. Nó cũng dự đoán độ dài phần thân của hai file mã hóa từ độ dài DER không mã hóa và quy tắc padding của CBC:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Size of each PEM file computed from the length of its decoded body:
# BEGIN line + header lines + 4 * ceil(der / 3) base64 chars + one \n per
# 64-char line + END line. For the encrypted files the body length is also
# predicted from the plain DER length and the CBC padding (1 to 16 bytes).
# Run from the note directory after format_pkcs1.sh: bash format_sizes.sh
pad_to_block() { echo $(( $1 + 16 - $1 % 16 )); }
for f in example/private.pem format_pkcs1.pem example/private-encrypted.pem \
         example/private-legacy-encrypted.pem; do
    begin=$(head -1 "$f")
    end=$(tail -1 "$f")
    # header lines (legacy PEM only) end with an empty line
    hdr=0
    if grep -q '^Proc-Type' "$f"; then
        hdr=$(sed -n '2,/^$/p' "$f" | wc -c)
    fi
    der=$(grep -v -e '^-----' -e ':' -e '^$' "$f" | openssl base64 -d | wc -c)
    b64=$(( (der + 2) / 3 * 4 ))
    lines=$(( (b64 + 63) / 64 ))
    pem=$(( ${#begin} + 1 + hdr + b64 + lines + ${#end} + 1 ))
    echo "$f: $begin"
    echo "  der $der, base64 $b64 chars in $lines lines, headers $hdr"
    echo "  $(( ${#begin} + 1 )) + $hdr + $b64 + $lines + $(( ${#end} + 1 )) = $pem, file $(wc -c < "$f")"
done
echo "encrypted PKCS#8 data: pad_to_block(1216) = $(pad_to_block 1216); legacy body: pad_to_block(1190) = $(pad_to_block 1190)"
# headers and AlgorithmIdentifier content from format_epki.sh
echo "EncryptedPrivateKeyInfo = 4 + 2 + 87 + 4 + $(pad_to_block 1216) = $(( 4 + 2 + 87 + 4 + $(pad_to_block 1216) ))"
sed -n '2,3p' example/private-legacy-encrypted.pem | while read -r l; do echo "  header line ${#l} + 1: $l"; done
s8=$(wc -c < example/private.pem)
s1=$(wc -c < format_pkcs1.pem)
se=$(wc -c < example/private-encrypted.pem)
sl=$(wc -c < example/private-legacy-encrypted.pem)
echo "PKCS#8 - PKCS#1 file: $s8 - $s1 = $((s8 - s1)) = base64 (1624 - 1588) + lines (26 - 25) - labels 2 * 4 = $(( (1624 - 1588) + (26 - 25) - 2 * 4 ))"
echo "encrypted - plain: PKCS#8 $se - $s8 = $((se - s8)), legacy $sl - $s1 = $((sl - s1))"
```

</details>

<details>
<summary>Output</summary>

```bash
bash format_sizes.sh
# -> example/private.pem: -----BEGIN PRIVATE KEY-----
# ->   der 1216, base64 1624 chars in 26 lines, headers 0
# ->   28 + 0 + 1624 + 26 + 26 = 1704, file 1704
# -> format_pkcs1.pem: -----BEGIN RSA PRIVATE KEY-----
# ->   der 1190, base64 1588 chars in 25 lines, headers 0
# ->   32 + 0 + 1588 + 25 + 30 = 1675, file 1675
# -> example/private-encrypted.pem: -----BEGIN ENCRYPTED PRIVATE KEY-----
# ->   der 1329, base64 1772 chars in 28 lines, headers 0
# ->   38 + 0 + 1772 + 28 + 36 = 1874, file 1874
# -> example/private-legacy-encrypted.pem: -----BEGIN RSA PRIVATE KEY-----
# ->   der 1200, base64 1600 chars in 25 lines, headers 79
# ->   32 + 79 + 1600 + 25 + 30 = 1766, file 1766
# -> encrypted PKCS#8 data: pad_to_block(1216) = 1232; legacy body: pad_to_block(1190) = 1200
# -> EncryptedPrivateKeyInfo = 4 + 2 + 87 + 4 + 1232 = 1329
# ->   header line 22 + 1: Proc-Type: 4,ENCRYPTED
# ->   header line 54 + 1: DEK-Info: AES-256-CBC,9109ADCB4F7897FFE33C918579F8F454
# -> PKCS#8 - PKCS#1 file: 1704 - 1675 = 29 = base64 (1624 - 1588) + lines (26 - 25) - labels 2 * 4 = 29
# -> encrypted - plain: PKCS#8 1874 - 1704 = 170, legacy 1766 - 1675 = 91
```

</details>

<div align="center">

| File | Nhãn | Phần thân DER (byte) | Base64 + `\n` (byte) | Header (byte) | Kích thước (byte) |
|:---|:---|---:|---:|---:|---:|
| `private.pem` | `PRIVATE KEY` | 1216 | 1624 + 26 | 0 | 1704 |
| PKCS#1 (`-traditional`) | `RSA PRIVATE KEY` | 1190 | 1588 + 25 | 0 | 1675 |
| `private-encrypted.pem` | `ENCRYPTED PRIVATE KEY` | 1329 | 1772 + 28 | 0 | 1874 |
| `private-legacy-encrypted.pem` | `RSA PRIVATE KEY` | 1200 | 1600 + 25 | 79 | 1766 |

</div>

- File PKCS#8 lớn hơn file PKCS#1 1704 - 1675 = 29 byte. 26 byte vỏ DER (mục 9.2) thành thêm 1624 - 1588 = 36 ký tự base64 và một dòng nữa, còn nhãn ngắn hơn 4 byte (`RSA `) ở cả dòng BEGIN lẫn dòng END: 36 + 1 - 8 = 29.
- PKCS#8 mã hóa: 1216 + 16 byte padding = 1232 byte bản mã, cộng 4 byte header SEQUENCE, 2 + 87 byte AlgorithmIdentifier và 4 byte header OCTET STRING, thành 1329 byte DER.
- PEM kiểu cũ: phần thân chỉ là bản mã, 1190 + 10 byte padding = 1200 byte, không có lớp ASN.1 nào. Tham số nằm trong 79 byte header: `Proc-Type: 4,ENCRYPTED` (23 byte), dòng `DEK-Info` (55 byte) và một dòng trống (1 byte).
- Hai file mã hóa lớn hơn dạng không mã hóa của chúng do padding, tham số và phần base64 của hai thứ đó: 170 byte với PKCS#8, 91 byte với PEM kiểu cũ (dòng cuối của Output).

## 10. Kiểm tra private key

`openssl pkey -check` gọi `EVP_PKEY_check`. Với khóa RSA của provider mặc định, hàm này chạy `rsa_validate_keypair_multiprime` ([rsa_kmgmt.c L403-L405](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/keymgmt/rsa_kmgmt.c#L403-L405), [rsa_chk.c L243-L250](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_chk.c#L243-L250)). Phép kiểm chỉ xác nhận các số trong file nhất quán với nhau. Nó không đánh giá khóa mạnh hay yếu (mục 10.3).

### 10.1. Các phép kiểm

`rsa_validate_keypair_multiprime` chạy các phép kiểm dưới đây theo thứ tự ([rsa_chk.c L22-L230](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_chk.c#L22-L230)). Mỗi phép kiểm hỏng ghi một lý do vào hàng đợi lỗi, đặt `ret = 0`, rồi chạy tiếp. Vì vậy một số sai có thể sinh nhiều lý do:

<div align="center">

| Bước | Điều kiện | Lý do khi hỏng | Dòng | Phụ thuộc vào |
|---:|:---|:---|:---|:---|
| 1 | có đủ $p$, $q$, $n$, $e$, $d$ | `value missing`, dừng ngay | [L29-L33](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_chk.c#L29-L33) | |
| 2 | $e \ne 1$ | `bad e value` | [L58-L61](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_chk.c#L58-L61) | $e$ |
| 3 | $e$ lẻ | `bad e value` | [L62-L65](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_chk.c#L62-L65) | $e$ |
| 4 | `BN_check_prime(p)` | `p not prime` | [L67-L71](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_chk.c#L67-L71) | $p$ |
| 5 | `BN_check_prime(q)` | `q not prime` | [L73-L77](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_chk.c#L73-L77) | $q$ |
| 6 | $n = p \cdot q$ | `n does not equal p q` | [L88-L106](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_chk.c#L88-L106) | $n$, $p$, $q$ |
| 7 | $e \cdot d \equiv 1 \pmod{\lambda(n)}$ | `d e not congruent to 1` | [L108-L154](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_chk.c#L108-L154) | $e$, $d$, $p$, $q$ |
| 8 | $d_P = d \bmod (p - 1)$ | `dmp1 not congruent to d` | [L157-L169](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_chk.c#L157-L169) | $d$, $p$, $d_P$ |
| 9 | $d_Q = d \bmod (q - 1)$ | `dmq1 not congruent to d` | [L171-L183](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_chk.c#L171-L183) | $d$, $q$, $d_Q$ |
| 10 | $q_{Inv} = q^{-1} \bmod p$ | `iqmp not inverse of q` | [L185-L193](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_chk.c#L185-L193) | $p$, $q$, $q_{Inv}$ |

</div>

- Bước 4 và 5 dùng cùng phép thử Miller-Rabin như lúc sinh khóa: chia thử rồi 64 vòng với số 1024 bit (mục 2.3).
- Bước 7 tính $\lambda(n) = (p - 1)(q - 1) / \gcd(p - 1, q - 1)$ từ $p$ và $q$, không từ $n$. Man page `RSA_check_key(3)` lại ghi điều kiện là $d \cdot e \equiv 1$ modulo $(p - 1)(q - 1)$ ([RSA_check_key.pod L31](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/RSA_check_key.pod#L31)). Code mới là thứ chạy, và mục 10.3 cho thấy hai điều kiện khác nhau ở đâu.
- Bước 8 tới 10 chỉ chạy khi file có đủ ba số $d_P$, $d_Q$, $q_{Inv}$ ([L156](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_chk.c#L156)).
- Khóa nhiều thừa số còn qua thêm các bước cho từng thừa số $r_i$. Note này không đi vào chúng.

Chương trình dưới đây ghi mười khóa, mỗi khóa giống `example/private.pem` trừ đúng một số: $n + 2$; $e$ = 65539, $e$ = 1 và $e$ = 65536; $d + 2$; $p$ và $q$ đổi thành hợp số; $d_P + 2$, $d_Q + 2$ và $q_{Inv} + 2$. Nó đọc tám số bằng `EVP_PKEY_get_bn_param`, thay một số, dựng lại khóa bằng `EVP_PKEY_fromdata`, rồi ghi ra PKCS#8. Với $p$ và $q$, nó chọn bước chẵn nhỏ nhất cho ra số có ước nguyên tố dưới 1000, để số mới chắc chắn là hợp số. Script chạy `openssl pkey -check` trên từng file, rồi lọc mỗi dòng lỗi còn lý do và số dòng của `rsa_chk.c`:

<details>
<summary>Code</summary>

```cpp
// Writes keys that differ from example/private.pem in exactly one number,
// then the driver runs openssl pkey -check on each. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra check_mutate.cpp -o check_mutate -lcrypto && bash check_mutate.sh
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/pem.h>

#include <cstdio>
#include <string>

static const char* names[8] = {
    OSSL_PKEY_PARAM_RSA_N,         OSSL_PKEY_PARAM_RSA_E,         OSSL_PKEY_PARAM_RSA_D,
    OSSL_PKEY_PARAM_RSA_FACTOR1,   OSSL_PKEY_PARAM_RSA_FACTOR2,   OSSL_PKEY_PARAM_RSA_EXPONENT1,
    OSSL_PKEY_PARAM_RSA_EXPONENT2, OSSL_PKEY_PARAM_RSA_COEFFICIENT1};
enum { f_n, f_e, f_d, f_p, f_q, f_dp, f_dq, f_qinv };

struct key_nums {
    BIGNUM* v[8];
};

static key_nums load(const char* path) {
    key_nums k{};
    FILE* f = std::fopen(path, "r");
    EVP_PKEY* pkey = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    for (int i = 0; i < 8; i++)
        EVP_PKEY_get_bn_param(pkey, names[i], &k.v[i]);
    EVP_PKEY_free(pkey);
    return k;
}

// Builds an EVP_PKEY from the first count numbers (n, e, d, p, q, dP, dQ, qInv).
static EVP_PKEY* build(const key_nums& k, int count) {
    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    for (int i = 0; i < count; i++)
        OSSL_PARAM_BLD_push_BN(bld, names[i], k.v[i]);
    OSSL_PARAM* params = OSSL_PARAM_BLD_to_param(bld);
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
    EVP_PKEY* pkey = nullptr;
    EVP_PKEY_fromdata_init(ctx);
    EVP_PKEY_fromdata(ctx, &pkey, EVP_PKEY_KEYPAIR, params);
    EVP_PKEY_CTX_free(ctx);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(bld);
    return pkey;
}

// Writes a copy of base with number idx replaced by value.
static void write_mutant(const key_nums& base, int idx, const BIGNUM* value, const char* tag) {
    key_nums k = base;
    k.v[idx] = (BIGNUM*)value;
    EVP_PKEY* pkey = build(k, 8);
    std::string path = std::string("check_mut_") + tag + ".pem";
    FILE* f = std::fopen(path.c_str(), "w");
    PEM_write_PrivateKey(f, pkey, nullptr, nullptr, 0, nullptr, nullptr);
    std::fclose(f);
    EVP_PKEY_free(pkey);
}

static BIGNUM* plus(const BIGNUM* a, unsigned long w) {
    BIGNUM* r = BN_dup(a);
    BN_add_word(r, w);
    return r;
}

// Smallest prime factor below 1000, or 0 if there is none.
static unsigned long small_factor(const BIGNUM* a) {
    for (unsigned long f = 3; f < 1000; f += 2) {
        bool prime = true;
        for (unsigned long g = 3; g * g <= f; g += 2)
            if (f % g == 0)
                prime = false;
        if (prime && BN_mod_word(a, f) == 0)
            return f;
    }
    return 0;
}

// Smallest even delta such that x + delta has a prime factor below 1000.
static BIGNUM* composite_after(const BIGNUM* x, const char* label) {
    for (unsigned long delta = 2;; delta += 2) {
        BIGNUM* y = plus(x, delta);
        unsigned long f = small_factor(y);
        if (f != 0) {
            std::printf("%s + %lu is divisible by %lu, so it is composite\n", label, delta, f);
            return y;
        }
        std::printf("%s + %lu has no factor below 1000, skipped\n", label, delta);
        BN_free(y);
    }
}

int main() {
    key_nums k = load("example/private.pem");

    write_mutant(k, f_n, plus(k.v[f_n], 2), "n");
    BIGNUM* e_odd = BN_new();
    BN_set_word(e_odd, 65539);
    write_mutant(k, f_e, e_odd, "e_odd");
    write_mutant(k, f_e, BN_value_one(), "e_one");
    BIGNUM* e_even = BN_new();
    BN_set_word(e_even, 65536);
    write_mutant(k, f_e, e_even, "e_even");
    write_mutant(k, f_d, plus(k.v[f_d], 2), "d");
    write_mutant(k, f_p, composite_after(k.v[f_p], "p"), "p");
    write_mutant(k, f_q, composite_after(k.v[f_q], "q"), "q");
    write_mutant(k, f_dp, plus(k.v[f_dp], 2), "dp");
    write_mutant(k, f_dq, plus(k.v[f_dq], 2), "dq");
    write_mutant(k, f_qinv, plus(k.v[f_qinv], 2), "qinv");
    return 0;
}
```

```bash
# check_mutate.sh: checks the original, writes the mutants, then checks each one
echo "example/private.pem: $(openssl pkey -in example/private.pem -check -noout 2>&1)"
./check_mutate
for tag in n e_odd e_one e_even d p q dp dq qinv; do
    key=check_mut_$tag.pem
    # drop the per-process hex prefix and the library path: keep reason and line
    openssl pkey -in "$key" -check -noout 2>&1 |
        sed -E -e "s/^Key is/== $key: Key is/" \
               -e 's/^[0-9A-F]+:error:[0-9A-F]+:[^:]+:[^:]+:([^:]+):\.\.\/crypto\/rsa\/(rsa_chk\.c:[0-9]+):$/   \1 (\2)/'
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra check_mutate.cpp -o check_mutate -lcrypto && bash check_mutate.sh
# -> example/private.pem: Key is valid
# -> p + 2 is divisible by 3, so it is composite
# -> q + 2 has no factor below 1000, skipped
# -> q + 4 is divisible by 3, so it is composite
# -> == check_mut_n.pem: Key is invalid
# ->    n does not equal p q (rsa_chk.c:105)
# -> == check_mut_e_odd.pem: Key is invalid
# ->    d e not congruent to 1 (rsa_chk.c:153)
# -> == check_mut_e_one.pem: Key is invalid
# ->    bad e value (rsa_chk.c:60)
# ->    d e not congruent to 1 (rsa_chk.c:153)
# -> == check_mut_e_even.pem: Key is invalid
# ->    bad e value (rsa_chk.c:64)
# ->    d e not congruent to 1 (rsa_chk.c:153)
# -> == check_mut_d.pem: Key is invalid
# ->    d e not congruent to 1 (rsa_chk.c:153)
# ->    dmp1 not congruent to d (rsa_chk.c:168)
# ->    dmq1 not congruent to d (rsa_chk.c:182)
# -> == check_mut_p.pem: Key is invalid
# ->    p not prime (rsa_chk.c:70)
# ->    n does not equal p q (rsa_chk.c:105)
# ->    d e not congruent to 1 (rsa_chk.c:153)
# ->    dmp1 not congruent to d (rsa_chk.c:168)
# ->    iqmp not inverse of q (rsa_chk.c:192)
# -> == check_mut_q.pem: Key is invalid
# ->    q not prime (rsa_chk.c:76)
# ->    n does not equal p q (rsa_chk.c:105)
# ->    d e not congruent to 1 (rsa_chk.c:153)
# ->    dmq1 not congruent to d (rsa_chk.c:182)
# ->    iqmp not inverse of q (rsa_chk.c:192)
# -> == check_mut_dp.pem: Key is invalid
# ->    dmp1 not congruent to d (rsa_chk.c:168)
# -> == check_mut_dq.pem: Key is invalid
# ->    dmq1 not congruent to d (rsa_chk.c:182)
# -> == check_mut_qinv.pem: Key is invalid
# ->    iqmp not inverse of q (rsa_chk.c:192)
```

</details>

Mỗi số bị đổi sinh đúng các lý do của những bước phụ thuộc vào nó, theo thứ tự của các bước:

<div align="center">

| Số bị đổi | Lý do (dòng `rsa_chk.c`) |
|:---|:---|
| $n + 2$ | `n does not equal p q` (105) |
| $e$ = 65539 | `d e not congruent to 1` (153) |
| $e$ = 1 | `bad e value` (60), `d e not congruent to 1` (153) |
| $e$ = 65536 | `bad e value` (64), `d e not congruent to 1` (153) |
| $d + 2$ | `d e not congruent to 1` (153), `dmp1 not congruent to d` (168), `dmq1 not congruent to d` (182) |
| $p$ thành hợp số | `p not prime` (70), `n does not equal p q` (105), `d e not congruent to 1` (153), `dmp1 not congruent to d` (168), `iqmp not inverse of q` (192) |
| $q$ thành hợp số | `q not prime` (76), `n does not equal p q` (105), `d e not congruent to 1` (153), `dmq1 not congruent to d` (182), `iqmp not inverse of q` (192) |
| $d_P + 2$ | `dmp1 not congruent to d` (168) |
| $d_Q + 2$ | `dmq1 not congruent to d` (182) |
| $q_{Inv} + 2$ | `iqmp not inverse of q` (192) |

</div>

- `example/private.pem: Key is valid`: khóa gốc qua phép kiểm, nên mọi lý do bên dưới đến từ đúng một số bị đổi.
- `p + 2 is divisible by 3`: $p + 2$ chia hết cho 3, nên là hợp số. `q + 2 has no factor below 1000`: chương trình không chứng minh được $q + 2$ là hợp số bằng phép chia thử, nên chuyển sang $q + 4$, số chia hết cho 3.
- `bad e value` ở dòng 60 hay 64: hai phép kiểm khác nhau dùng cùng một lý do, chỉ số dòng cho biết phép nào hỏng. $e$ = 1 là số lẻ, nên chỉ hỏng ở dòng 60.
- $e$ = 65539 vẫn lẻ và khác 1, nên chỉ bước 7 hỏng: $d$ cũ không phải nghịch đảo của $e$ mới.
- $n + 2$ không làm hỏng bước 7, vì $\lambda(n)$ tính từ $p$ và $q$, không từ $n$.
- $d + 2$ sinh ba lý do, vì $d_P$ và $d_Q$ trong file vẫn là của $d$ cũ, và bước 8, 9 so chúng với $d$ mới.
- Các số trên dòng lỗi khớp với tag, vì gói Ubuntu không vá `rsa_chk.c`.

### 10.2. Giá trị thiếu và mã thoát

Bước 1 chỉ hỏng được với khóa dựng trong bộ nhớ: khóa thiếu $p$ hay $q$ không ghi ra file được, như lab dưới cho thấy. Chương trình dưới đây dựng một khóa chỉ có $n$, $e$, $d$ bằng `EVP_PKEY_fromdata`, rồi gọi ba hàm kiểm và thử ghi khóa ra PKCS#8, vào một BIO trong bộ nhớ. Script sau đó chạy `openssl rsa -check` và `openssl pkey -check` trên khóa $p$ hợp số của mục 10.1, rồi so mã thoát (exit status) và các dòng lý do của hai lệnh:

<details>
<summary>Code</summary>

```cpp
// A key with n, e, d only: it can be built in memory and checked with
// EVP_PKEY_check, but not written as RSAPrivateKey. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra check_missing.cpp -o check_missing -lcrypto && bash check_missing.sh
#include <openssl/bio.h>
#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/pem.h>

#include <cstdio>

static void print_error(const char* what, int r) {
    unsigned long err = ERR_peek_last_error();
    const char* reason = err != 0 ? ERR_reason_error_string(err) : "none";
    std::printf("%s = %d, last reason: %s\n", what, r, reason);
    ERR_clear_error();
}

int main() {
    FILE* f = std::fopen("example/private.pem", "r");
    EVP_PKEY* full = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    BIGNUM *n = nullptr, *e = nullptr, *d = nullptr;
    EVP_PKEY_get_bn_param(full, OSSL_PKEY_PARAM_RSA_N, &n);
    EVP_PKEY_get_bn_param(full, OSSL_PKEY_PARAM_RSA_E, &e);
    EVP_PKEY_get_bn_param(full, OSSL_PKEY_PARAM_RSA_D, &d);

    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_N, n);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_E, e);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_D, d);
    OSSL_PARAM* params = OSSL_PARAM_BLD_to_param(bld);
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
    EVP_PKEY* ned = nullptr;
    EVP_PKEY_fromdata_init(ctx);
    int r = EVP_PKEY_fromdata(ctx, &ned, EVP_PKEY_KEYPAIR, params);
    print_error("EVP_PKEY_fromdata(n, e, d)", r);

    EVP_PKEY_CTX* cctx = EVP_PKEY_CTX_new_from_pkey(nullptr, ned, nullptr);
    print_error("EVP_PKEY_check", EVP_PKEY_check(cctx));
    print_error("EVP_PKEY_private_check", EVP_PKEY_private_check(cctx));
    print_error("EVP_PKEY_public_check", EVP_PKEY_public_check(cctx));

    BIO* mem = BIO_new(BIO_s_mem());
    r = PEM_write_bio_PrivateKey(mem, ned, nullptr, nullptr, 0, nullptr, nullptr);
    std::printf("PEM_write_bio_PrivateKey = %d, errors:\n", r);
    ERR_print_errors_fp(stdout);
    std::printf("bytes written: %d\n", (int)BIO_pending(mem));

    BIO_free(mem);
    EVP_PKEY_CTX_free(cctx);
    EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(ned);
    EVP_PKEY_free(full);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(bld);
    BN_free(n);
    BN_free(e);
    BN_free(d);
    return 0;
}
```

```bash
# check_missing.sh: run after check_mutate.sh, which writes check_mut_p.pem
strip='s/^[0-9A-F]+:error:[0-9A-F]+:[^:]+:[^:]+:([^:]+):\.\.\/(.*):$/   \1 (\2)/'
./check_missing | sed -E "$strip"
openssl rsa -in check_mut_p.pem -check -noout > check_rsa.txt 2>&1
echo "openssl rsa -check: exit status $?, first line: $(head -1 check_rsa.txt)"
openssl pkey -in check_mut_p.pem -check -noout > check_pkey.txt 2>&1
echo "openssl pkey -check: exit status $?, first line: $(head -1 check_pkey.txt)"
sed -E "$strip" check_rsa.txt | grep '^   ' > check_rsa_reasons.txt
sed -E "$strip" check_pkey.txt | grep '^   ' > check_pkey_reasons.txt
wc -l < check_rsa_reasons.txt | xargs echo "reason lines from rsa:"
cmp check_rsa_reasons.txt check_pkey_reasons.txt && echo "same reasons, same order"
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra check_missing.cpp -o check_missing -lcrypto && bash check_missing.sh
# -> EVP_PKEY_fromdata(n, e, d) = 1, last reason: none
# -> EVP_PKEY_check = 0, last reason: value missing
# -> EVP_PKEY_private_check = 1, last reason: none
# -> EVP_PKEY_public_check = 1, last reason: none
# -> PEM_write_bio_PrivateKey = 0, errors:
# ->    illegal zero content (crypto/asn1/tasn_enc.c:374)
# ->    malloc failure (providers/implementations/encode_decode/encode_key2any.c:94)
# -> bytes written: 0
# -> openssl rsa -check: exit status 0, first line: RSA key not ok
# -> openssl pkey -check: exit status 1, first line: Key is invalid
# -> reason lines from rsa: 5
# -> same reasons, same order
```

</details>

- `EVP_PKEY_fromdata(n, e, d) = 1`: OpenSSL nhận khóa chỉ có $n$, $e$, $d$ ([rsa_backend.c L98](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_backend.c#L98)). Có $p$, $q$ thì phải có đủ $d_P$, $d_Q$ và $q_{Inv}$ ([rsa_lib.c L756-L758](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_lib.c#L756-L758)). Vì vậy không dựng được khóa có $p$, $q$ mà thiếu ba số CRT bằng cách này.
- `EVP_PKEY_check = 0, last reason: value missing`: bước 1 hỏng và hàm dừng, không kiểm gì thêm.
- `EVP_PKEY_private_check = 1` và `EVP_PKEY_public_check = 1`: hai hàm này chỉ chọn phần private hay phần public, nên `rsa_validate` không chạy phép kiểm cặp khóa ([rsa_kmgmt.c L403-L411](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/keymgmt/rsa_kmgmt.c#L403-L411)). Phép kiểm phần private chỉ xét $1 \le d < n$ ([rsa_sp800_56b_check.c L350-L355](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_check.c#L350-L355)).
- `PEM_write_bio_PrivateKey = 0`: RSAPrivateKey không có trường OPTIONAL nào, nên bộ mã hóa ASN.1 dừng ở `prime1` rỗng với lỗi `illegal zero content` ([tasn_enc.c L372-L375](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/tasn_enc.c#L372-L375)). Encoder sau đó báo `malloc failure` ([encode_key2any.c L89-L94](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/encode_key2any.c#L89-L94)), dù không có phép cấp phát nào hỏng. Vậy `value missing` chỉ gặp được với khóa trong bộ nhớ, không gặp với file.
- `openssl rsa -check: exit status 0, first line: RSA key not ok`: `apps/rsa.c` in `RSA key not ok` và các lý do ([rsa.c L299-L311](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/rsa.c#L299-L311)), nhưng không nhảy tới chỗ thoát lỗi. Với `-noout`, nó đặt `ret = 0` rồi thoát với mã 0 ([rsa.c L313-L316](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/rsa.c#L313-L316)).
- `openssl pkey -check: exit status 1, first line: Key is invalid`: `apps/pkey.c` nhảy tới `end` khi `ret` vẫn là 1 ([pkey.c L253-L268](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/pkey.c#L253-L268)).
- `reason lines from rsa: 5` và `same reasons, same order`: hai lệnh in cùng năm lý do, vì cùng gọi `EVP_PKEY_check`.

> Script nào chỉ xem mã thoát của `openssl rsa -check` sẽ coi khóa hỏng là khóa tốt. Dùng `openssl pkey -check`, lệnh trả mã 1 khi khóa hỏng.

### 10.3. Giới hạn của phép kiểm

Phép kiểm chỉ xét sự nhất quán. Chương trình dưới đây làm hai khóa khác file gốc nhưng vẫn qua phép kiểm. Khóa thứ nhất thay $d$ bằng $d + \lambda(n)$. Khóa thứ hai đổi chỗ $p$ và $q$, đổi chỗ $d_P$ và $d_Q$, rồi tính lại $q_{Inv}$ thành $p^{-1} \bmod q$. Với mỗi khóa, nó in $e \cdot d$ modulo $\lambda(n)$ và modulo $\varphi(n)$, gọi `EVP_PKEY_check`, rồi ký một digest cố định 32 byte bằng PKCS#1 v1.5 để so với chữ ký của khóa gốc:

<details>
<summary>Code</summary>

```cpp
// e * d modulo lambda and modulo phi for example/private.pem, then two keys that
// differ from it and still pass the check: d + lambda, and p and q swapped.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra check_pass.cpp -o check_pass -lcrypto && bash check_pass.sh
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/pem.h>

#include <cstdio>
#include <string>
#include <vector>

static const char* names[8] = {
    OSSL_PKEY_PARAM_RSA_N,         OSSL_PKEY_PARAM_RSA_E,         OSSL_PKEY_PARAM_RSA_D,
    OSSL_PKEY_PARAM_RSA_FACTOR1,   OSSL_PKEY_PARAM_RSA_FACTOR2,   OSSL_PKEY_PARAM_RSA_EXPONENT1,
    OSSL_PKEY_PARAM_RSA_EXPONENT2, OSSL_PKEY_PARAM_RSA_COEFFICIENT1};
enum { f_n, f_e, f_d, f_p, f_q, f_dp, f_dq, f_qinv };

struct key_nums {
    BIGNUM* v[8];
};

static EVP_PKEY* build(const key_nums& k) {
    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    for (int i = 0; i < 8; i++)
        OSSL_PARAM_BLD_push_BN(bld, names[i], k.v[i]);
    OSSL_PARAM* params = OSSL_PARAM_BLD_to_param(bld);
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
    EVP_PKEY* pkey = nullptr;
    EVP_PKEY_fromdata_init(ctx);
    EVP_PKEY_fromdata(ctx, &pkey, EVP_PKEY_KEYPAIR, params);
    EVP_PKEY_CTX_free(ctx);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(bld);
    return pkey;
}

// PKCS#1 v1.5 signature of a fixed SHA-256 digest (deterministic).
static std::vector<unsigned char> sign(EVP_PKEY* pkey) {
    unsigned char digest[32];
    for (int i = 0; i < 32; i++)
        digest[i] = (unsigned char)i;
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_pkey(nullptr, pkey, nullptr);
    EVP_PKEY_sign_init(ctx);
    EVP_PKEY_CTX_set_rsa_padding(ctx, RSA_PKCS1_PADDING);
    EVP_PKEY_CTX_set_signature_md(ctx, EVP_sha256());
    size_t len = 0;
    EVP_PKEY_sign(ctx, nullptr, &len, digest, sizeof(digest));
    std::vector<unsigned char> sig(len);
    EVP_PKEY_sign(ctx, sig.data(), &len, digest, sizeof(digest));
    EVP_PKEY_CTX_free(ctx);
    return sig;
}

static int check(EVP_PKEY* pkey) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_pkey(nullptr, pkey, nullptr);
    int r = EVP_PKEY_check(ctx);
    EVP_PKEY_CTX_free(ctx);
    return r;
}

static void report(const char* tag, const key_nums& k, const std::vector<unsigned char>& ref) {
    EVP_PKEY* pkey = build(k);
    std::string path = std::string("check_pass_") + tag + ".pem";
    FILE* f = std::fopen(path.c_str(), "w");
    PEM_write_PrivateKey(f, pkey, nullptr, nullptr, 0, nullptr, nullptr);
    std::fclose(f);
    const char* same = sign(pkey) == ref ? "same" : "different";
    std::printf("%s: EVP_PKEY_check = %d, signature %s as the original\n", path.c_str(),
                check(pkey), same);
    EVP_PKEY_free(pkey);
}

// Prints e * d modulo lambda and modulo phi, and d modulo p - 1 and q - 1.
static void show_d(const char* label, const key_nums& k, const BIGNUM* d, const BIGNUM* lam,
                   const BIGNUM* phi, BN_CTX* bn) {
    BIGNUM *r = BN_new(), *j = BN_new(), *m = BN_new();
    BN_mod_mul(r, k.v[f_e], d, lam, bn);
    std::printf("%s: d < lambda: %s, e * d mod lambda = %s, ", label,
                BN_cmp(d, lam) < 0 ? "yes" : "no", BN_bn2dec(r));
    BN_mod_mul(r, k.v[f_e], d, phi, bn);
    BN_sub(j, r, BN_value_one());
    BN_div(j, nullptr, j, lam, bn);
    std::printf("e * d mod phi = 1 + %s * lambda\n", BN_bn2dec(j));
    BN_sub(m, k.v[f_p], BN_value_one());
    BN_mod(r, d, m, bn);
    std::printf("%s: d mod (p - 1) == dP: %s, ", label, BN_cmp(r, k.v[f_dp]) == 0 ? "yes" : "no");
    BN_sub(m, k.v[f_q], BN_value_one());
    BN_mod(r, d, m, bn);
    std::printf("d mod (q - 1) == dQ: %s\n", BN_cmp(r, k.v[f_dq]) == 0 ? "yes" : "no");
    BN_free(r);
    BN_free(j);
    BN_free(m);
}

int main() {
    FILE* f = std::fopen("example/private.pem", "r");
    EVP_PKEY* orig = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    key_nums k{};
    for (int i = 0; i < 8; i++)
        EVP_PKEY_get_bn_param(orig, names[i], &k.v[i]);
    std::vector<unsigned char> ref = sign(orig);

    BN_CTX* bn = BN_CTX_new();
    BIGNUM *p1 = BN_new(), *q1 = BN_new(), *g = BN_new(), *phi = BN_new(), *lam = BN_new();
    BN_sub(p1, k.v[f_p], BN_value_one());
    BN_sub(q1, k.v[f_q], BN_value_one());
    BN_gcd(g, p1, q1, bn);
    BN_mul(phi, p1, q1, bn);
    BN_div(lam, nullptr, phi, g, bn);
    std::printf("gcd(p - 1, q - 1) = %s, so phi = %s * lambda\n", BN_bn2dec(g), BN_bn2dec(g));
    show_d("file d", k, k.v[f_d], lam, phi, bn);

    BIGNUM* d_phi = BN_mod_inverse(nullptr, k.v[f_e], phi, bn);
    std::printf("e^-1 mod phi == file d: %s\n", BN_cmp(d_phi, k.v[f_d]) == 0 ? "yes" : "no");

    key_nums a = k;
    BIGNUM* d_lam = BN_new();
    BN_add(d_lam, k.v[f_d], lam);
    a.v[f_d] = d_lam;
    show_d("d + lambda", a, d_lam, lam, phi, bn);
    report("dlam", a, ref);

    key_nums c = k;
    c.v[f_p] = k.v[f_q];
    c.v[f_q] = k.v[f_p];
    c.v[f_dp] = k.v[f_dq];
    c.v[f_dq] = k.v[f_dp];
    c.v[f_qinv] = BN_mod_inverse(nullptr, k.v[f_p], k.v[f_q], bn);
    std::printf("p < q in the file: %s, after the swap: %s\n",
                BN_cmp(k.v[f_p], k.v[f_q]) < 0 ? "yes" : "no",
                BN_cmp(c.v[f_p], c.v[f_q]) < 0 ? "yes" : "no");
    report("swap", c, ref);
    return 0;
}
```

```bash
# check_pass.sh: writes the two keys, then checks each one with the openssl tool
./check_pass
for key in check_pass_dlam.pem check_pass_swap.pem; do
    echo "$key: $(openssl pkey -in $key -check -noout 2>&1)"
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra check_pass.cpp -o check_pass -lcrypto && bash check_pass.sh
# -> gcd(p - 1, q - 1) = 2, so phi = 2 * lambda
# -> file d: d < lambda: yes, e * d mod lambda = 1, e * d mod phi = 1 + 0 * lambda
# -> file d: d mod (p - 1) == dP: yes, d mod (q - 1) == dQ: yes
# -> e^-1 mod phi == file d: yes
# -> d + lambda: d < lambda: no, e * d mod lambda = 1, e * d mod phi = 1 + 1 * lambda
# -> d + lambda: d mod (p - 1) == dP: yes, d mod (q - 1) == dQ: yes
# -> check_pass_dlam.pem: EVP_PKEY_check = 1, signature same as the original
# -> p < q in the file: yes, after the swap: no
# -> check_pass_swap.pem: EVP_PKEY_check = 1, signature same as the original
# -> check_pass_dlam.pem: Key is valid
# -> check_pass_swap.pem: Key is valid
```

</details>

- `gcd(p - 1, q - 1) = 2, so phi = 2 * lambda`: với khóa mẫu, $\varphi(n) = 2\lambda(n)$ (mục 4.3).
- `file d: ... e * d mod phi = 1 + 0 * lambda`: $d$ trong file là nghịch đảo của $e$ modulo $\lambda(n)$, như bộ sinh SP 800-56B tính ([rsa_sp800_56b_gen.c L269](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_gen.c#L269)). Tình cờ nó cũng là nghịch đảo modulo $\varphi(n)$ (dòng `e^-1 mod phi == file d: yes`), nên khóa mẫu thỏa cả điều kiện của man page.
- `d + lambda: ... e * d mod phi = 1 + 1 * lambda`: $e \cdot (d + \lambda) = e d + e \lambda$, và $e \lambda \bmod 2\lambda = \lambda$ vì $e$ lẻ. Điều kiện của man page hỏng, còn điều kiện của code vẫn đúng.
- `d + lambda: d mod (p - 1) == dP: yes, ...`: $\lambda(n)$ là bội của $p - 1$ và của $q - 1$, nên bước 8 và 9 không thấy gì khác.
- `check_pass_dlam.pem: EVP_PKEY_check = 1, signature same as the original` và `Key is valid`: khóa qua phép kiểm. Chữ ký trùng từng byte vì phép ký dùng $d_P$, $d_Q$, $q_{Inv}$, không dùng $d$ (mục 5.2).
- `p < q in the file: yes, after the swap: no`: không bước nào so $p$ với $q$, nên cả hai thứ tự đều qua. Khóa mẫu có $p < q$ vì bộ sinh SP 800-56B không sắp thứ tự hai thừa số (mục 2.2).

Chương trình tiếp theo làm bốn khóa yếu hay hỏng, đều mới sinh ở mỗi lần chạy. Khóa thứ nhất có $e$ = 3. Khóa thứ hai dài 1024 bit. Khóa thứ ba có $p$ là số nguyên tố ngẫu nhiên 1024 bit và $q$ là số nguyên tố ngay sau $p$. Khóa thứ tư có $q = p$, tức $n = p^{2}$, với $q_{Inv}$ đặt bằng 1 vì $q$ không có nghịch đảo modulo $p$. Chương trình gọi `EVP_PKEY_check` trên cả bốn, và `RSA_check_key` trên khóa $q = p$. Script chạy `openssl pkey -check` trên bốn file, rồi ký bằng khóa $q = p$ và xác minh bằng chính khóa đó:

<details>
<summary>Code</summary>

```cpp
// Weak keys that pass the check: e = 3, a 1024-bit modulus, and q = the next
// prime after p. Then p == q, where RSA_check_key returns -1 but EVP_PKEY_check
// returns 1. RSA_check_key and EVP_PKEY_get0_RSA are deprecated in 3.0, hence
// -Wno-deprecated-declarations. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -Wno-deprecated-declarations check_weak.cpp -o check_weak -lcrypto && bash check_weak.sh
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>

#include <cstdio>

static void save(EVP_PKEY* pkey, const char* path) {
    FILE* f = std::fopen(path, "w");
    PEM_write_PrivateKey(f, pkey, nullptr, nullptr, 0, nullptr, nullptr);
    std::fclose(f);
}

static int check(EVP_PKEY* pkey) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_pkey(nullptr, pkey, nullptr);
    int r = EVP_PKEY_check(ctx);
    EVP_PKEY_CTX_free(ctx);
    return r;
}

static EVP_PKEY* generate(int bits, unsigned long e_value) {
    BIGNUM* e = BN_new();
    BN_set_word(e, e_value);
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
    EVP_PKEY* pkey = nullptr;
    EVP_PKEY_keygen_init(ctx);
    EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, bits);
    EVP_PKEY_CTX_set1_rsa_keygen_pubexp(ctx, e);
    EVP_PKEY_generate(ctx, &pkey);
    EVP_PKEY_CTX_free(ctx);
    BN_free(e);
    return pkey;
}

// Key from p, q and e: d = e^-1 mod lcm(p - 1, q - 1), CRT values from d.
static EVP_PKEY* from_primes(const BIGNUM* p, const BIGNUM* q, const BIGNUM* e, BN_CTX* bn) {
    BIGNUM *n = BN_new(), *p1 = BN_new(), *q1 = BN_new(), *g = BN_new(), *lam = BN_new();
    BIGNUM *dp = BN_new(), *dq = BN_new(), *qinv = BN_new();
    BN_mul(n, p, q, bn);
    BN_sub(p1, p, BN_value_one());
    BN_sub(q1, q, BN_value_one());
    BN_gcd(g, p1, q1, bn);
    BN_mul(lam, p1, q1, bn);
    BN_div(lam, nullptr, lam, g, bn);
    BIGNUM* d = BN_mod_inverse(nullptr, e, lam, bn);
    BN_mod(dp, d, p1, bn);
    BN_mod(dq, d, q1, bn);
    if (BN_mod_inverse(qinv, q, p, bn) == nullptr) {
        std::printf("q has no inverse mod p, qInv set to 1\n");
        ERR_clear_error();
        BN_one(qinv);
    }
    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_N, n);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_E, e);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_D, d);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_FACTOR1, p);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_FACTOR2, q);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_EXPONENT1, dp);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_EXPONENT2, dq);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_COEFFICIENT1, qinv);
    OSSL_PARAM* params = OSSL_PARAM_BLD_to_param(bld);
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
    EVP_PKEY* pkey = nullptr;
    EVP_PKEY_fromdata_init(ctx);
    EVP_PKEY_fromdata(ctx, &pkey, EVP_PKEY_KEYPAIR, params);
    EVP_PKEY_CTX_free(ctx);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(bld);
    return pkey;
}

// For an OpenSSL-generated key: is d the inverse of e mod phi, or mod lambda?
static void show_d(EVP_PKEY* pkey, BN_CTX* bn) {
    BIGNUM *p = nullptr, *q = nullptr, *e = nullptr, *d = nullptr;
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_FACTOR1, &p);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_FACTOR2, &q);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_E, &e);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_D, &d);
    BIGNUM *p1 = BN_new(), *q1 = BN_new(), *g = BN_new(), *phi = BN_new(), *lam = BN_new();
    BN_sub(p1, p, BN_value_one());
    BN_sub(q1, q, BN_value_one());
    BN_gcd(g, p1, q1, bn);
    BN_mul(phi, p1, q1, bn);
    BN_div(lam, nullptr, phi, g, bn);
    BIGNUM* d_phi = BN_mod_inverse(nullptr, e, phi, bn);
    BIGNUM* d_lam = BN_mod_inverse(nullptr, e, lam, bn);
    std::printf("  p > q: %s, gcd(p - 1, q - 1) = %s, d == e^-1 mod phi: %s, "
                "d == e^-1 mod lambda: %s\n",
                BN_cmp(p, q) > 0 ? "yes" : "no", BN_bn2dec(g),
                BN_cmp(d, d_phi) == 0 ? "yes" : "no", BN_cmp(d, d_lam) == 0 ? "yes" : "no");
}

int main() {
    BN_CTX* bn = BN_CTX_new();

    EVP_PKEY* e3 = generate(2048, 3);
    save(e3, "check_weak_e3.pem");
    std::printf("e = 3, %d bits: EVP_PKEY_check = %d\n", EVP_PKEY_get_bits(e3), check(e3));

    EVP_PKEY* small = generate(1024, 65537);
    save(small, "check_weak_1024.pem");
    std::printf("e = 65537, %d bits: EVP_PKEY_check = %d\n", EVP_PKEY_get_bits(small),
                check(small));
    show_d(small, bn);

    BIGNUM *e = BN_new(), *p = BN_new(), *q = BN_new(), *t = BN_new();
    BN_set_word(e, 65537);
    do {
        BN_generate_prime_ex(p, 1024, 0, nullptr, nullptr, nullptr);
        BN_sub(t, p, BN_value_one());
    } while (BN_mod_word(t, 65537) == 0);
    BN_copy(q, p);
    do {
        BN_add_word(q, 2);
        BN_sub(t, q, BN_value_one());
    } while (BN_check_prime(q, bn, nullptr) != 1 || BN_mod_word(t, 65537) == 0);
    BN_sub(t, q, p);
    EVP_PKEY* close = from_primes(p, q, e, bn);
    save(close, "check_weak_close.pem");
    std::printf("q = next prime after p, q - p = %s, %d bits: EVP_PKEY_check = %d\n",
                BN_bn2dec(t), EVP_PKEY_get_bits(close), check(close));

    EVP_PKEY* same = from_primes(p, p, e, bn);
    save(same, "check_weak_same.pem");
    int r = check(same);
    const char* file = "";
    int line = 0;
    unsigned long err = ERR_peek_last_error_all(&file, &line, nullptr, nullptr, nullptr);
    std::printf("p == q, %d bits: EVP_PKEY_check = %d\n", EVP_PKEY_get_bits(same), r);
    std::printf("p == q: error left in the queue: %s (%s:%d)\n",
                err != 0 ? ERR_reason_error_string(err) : "none", file, line);
    ERR_clear_error();
    std::printf("p == q: RSA_check_key = %d\n", RSA_check_key(EVP_PKEY_get0_RSA(same)));
    return 0;
}
```

```bash
# check_weak.sh: writes the keys, checks each with the openssl tool, then signs
# with the p == q key and verifies the signature with the same key
./check_weak
for key in check_weak_e3.pem check_weak_1024.pem check_weak_close.pem check_weak_same.pem; do
    openssl pkey -in $key -check -noout > check_weak_out.txt 2>&1
    status=$?
    echo "$key: $(cat check_weak_out.txt), exit status $status"
done
echo "check_weak message" > check_weak_msg.txt
openssl dgst -sha256 -sign check_weak_same.pem -out check_weak_same.sig check_weak_msg.txt
openssl dgst -sha256 -prverify check_weak_same.pem -signature check_weak_same.sig \
    check_weak_msg.txt 2>&1 |
    sed -E 's/^[0-9A-F]+:error:[0-9A-F]+:[^:]+:([^:]+):([^:]+):\.\.\/(.*):$/   \1: \2 (\3)/'
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -Wno-deprecated-declarations check_weak.cpp -o check_weak -lcrypto && bash check_weak.sh
# -> e = 3, 2048 bits: EVP_PKEY_check = 1
# -> e = 65537, 1024 bits: EVP_PKEY_check = 1
# ->   p > q: yes, gcd(p - 1, q - 1) = 4, d == e^-1 mod phi: yes, d == e^-1 mod lambda: no
# -> q = next prime after p, q - p = 954, 2048 bits: EVP_PKEY_check = 1
# -> q has no inverse mod p, qInv set to 1
# -> p == q, 2048 bits: EVP_PKEY_check = 1
# -> p == q: error left in the queue: no inverse (../crypto/bn/bn_gcd.c:530)
# -> p == q: RSA_check_key = -1
# -> check_weak_e3.pem: Key is valid, exit status 0
# -> check_weak_1024.pem: Key is valid, exit status 0
# -> check_weak_close.pem: Key is valid, exit status 0
# -> check_weak_same.pem: Key is valid, exit status 0
# ->    RSA_padding_check_PKCS1_type_1: invalid padding (crypto/rsa/rsa_pk1.c:79)
# ->    rsa_ossl_public_decrypt: padding check failed (crypto/rsa/rsa_ossl.c:697)
# ->    rsa_verify: RSA lib (providers/implementations/signature/rsa_sig.c:774)
# -> Verification failure
```

</details>

- `e = 3, 2048 bits: EVP_PKEY_check = 1`: bộ sinh nhận $e$ = 3, vì ngoài chế độ FIPS nó chỉ đòi $e$ lẻ và lớn hơn 1 ([rsa_sp800_56b_check.c L232-L235](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_check.c#L232-L235)). Bước 2 và 3 cũng chỉ đòi như vậy.
- `e = 65537, 1024 bits: EVP_PKEY_check = 1`: không bước nào xét độ dài của $n$.
- `p > q: yes, gcd(p - 1, q - 1) = 4, d == e^-1 mod phi: yes, d == e^-1 mod lambda: no`: khóa 1024 bit đi đường legacy, nên $p > q$ và $d = e^{-1} \bmod \varphi(n)$ (mục 2.1). Hai chữ `yes` đầu do code quyết định. $\gcd$ và trường cuối đổi theo cặp số nguyên tố của từng lần chạy. Ở lần chạy này, $d$ do chính OpenSSL sinh không phải nghịch đảo modulo $\lambda(n)$, nhưng vẫn qua bước 7, vì $e d \equiv 1 \pmod{\varphi(n)}$ kéo theo $e d \equiv 1 \pmod{\lambda(n)}$.
- `q = next prime after p, q - p = 954, 2048 bits: EVP_PKEY_check = 1`: không bước nào so $p$ với $q$. Bộ sinh SP 800-56B tự loại $|p - q| \le 2^{b/2 - 100}$ ([rsa_sp800_56b_check.c L238-L245](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_check.c#L238-L245)), nhưng phép kiểm không gọi hàm đó. Hiệu $q - p$ đổi theo lần chạy.
- `p == q, 2048 bits: EVP_PKEY_check = 1`: $p$ và $q$ qua phép thử nguyên tố, $n = p \cdot q$ vẫn đúng, $\lambda(n)$ tính ra $p - 1$ và bước 7 đúng, $d_P$ và $d_Q$ khớp. Tới bước 10, `BN_mod_inverse(i, key->q, key->p, ctx)` hỏng ([rsa_chk.c L186-L189](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_chk.c#L186-L189)). Hàm đặt `ret = -1`, nghĩa là "lỗi trong lúc kiểm", rồi thoát. Lỗi `no inverse` từ `bn_gcd.c:530` còn lại trong hàng đợi.
- `p == q: RSA_check_key = -1`: API cũ trả thẳng giá trị đó ([rsa_chk.c L252-L265](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_chk.c#L252-L265)).
- `EVP_PKEY_check = 1` cho cùng khóa đó: provider viết `ok = ok && ossl_rsa_validate_pairwise(rsa);` ([rsa_kmgmt.c L405](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/keymgmt/rsa_kmgmt.c#L405)). Trong C, `1 && -1` bằng 1, nên $-1$ thành "hợp lệ". Vì vậy `openssl pkey -check` in `Key is valid` cho khóa có $n = p^{2}$. Mọi đường trả $-1$ khác trong hàm, kể cả lỗi cấp phát, cũng thành "hợp lệ" ở OpenSSL 3.0.2. Các bản OpenSSL sau chưa được kiểm.
- Bốn dòng cuối: chữ ký của khóa $p = q$ không xác minh được bằng chính khóa đó. Modulo $p^{2}$, số mũ phải nghịch đảo nhau modulo $p(p - 1)$, trong khi phép kiểm dùng $\lambda = p - 1$. Ba dòng lỗi đến từ phép kiểm padding của bên xác minh. Số dòng của chúng lệch so với tag như ghi ở đầu note: `rsa_pk1.c:79` là dòng 75, `rsa_ossl.c:697` là dòng 599, `rsa_sig.c:774` là dòng 775.

> `Key is valid` chỉ nói tám số khớp nhau. Khóa $e$ = 3, khóa 1024 bit, khóa có $p$ và $q$ sát nhau đều qua, và ở OpenSSL 3.0.2 cả khóa $p = q$ không ký được cũng qua.

Khóa có $q$ ngay sau $p$ bị phân tích ngay bằng phương pháp Fermat (mục 2.2). Chương trình dưới đây chỉ dùng $n$ của khóa đó, thử $a = \lceil \sqrt{n}\, \rceil$, $a + 1$, ... cho tới khi $a^{2} - n$ là số chính phương $c^{2}$, rồi kiểm $(a - c)(a + c) = n$. Nó đo 5 lần, mỗi lần 2000 phép phân tích, ghim CPU 2. Nó cũng tính số lần thử Fermat cần cho từng khóa, $(p + q)/2 - \lceil \sqrt{n}\, \rceil + 1$, kể cả khóa mẫu:

<details>
<summary>Code</summary>

```cpp
// Fermat's method on check_weak_close.pem (q = next prime after p): try
// a = ceil(sqrt(n)), a + 1, ... until a^2 - n is a square b^2, then n = (a - b)(a + b).
// Uses only n from the key; p and q are read only to compare. Build and run
// (after check_weak.sh):
//   g++ -std=c++17 -O2 -Wall -Wextra check_fermat.cpp -o check_fermat -lcrypto && taskset -c 2 ./check_fermat
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>

// Floor of the square root by Newton's method.
static void isqrt(BIGNUM* r, const BIGNUM* n, BN_CTX* bn) {
    BIGNUM *x = BN_new(), *y = BN_new();
    BN_zero(x);
    BN_set_bit(x, (BN_num_bits(n) + 1) / 2);
    for (;;) {
        BN_div(y, nullptr, n, x, bn);
        BN_add(y, y, x);
        BN_rshift1(y, y);
        if (BN_cmp(y, x) >= 0)
            break;
        BN_copy(x, y);
    }
    BN_copy(r, x);
    BN_free(x);
    BN_free(y);
}

// Returns the number of values of a tried; p_out = a - b, q_out = a + b.
static long fermat(const BIGNUM* n, BIGNUM* p_out, BIGNUM* q_out, BN_CTX* bn) {
    BIGNUM *a = BN_new(), *b = BN_new(), *b2 = BN_new(), *t = BN_new();
    isqrt(a, n, bn);
    BN_sqr(t, a, bn);
    if (BN_cmp(t, n) < 0)
        BN_add_word(a, 1);
    long tries = 0;
    for (;;) {
        tries++;
        BN_sqr(b2, a, bn);
        BN_sub(b2, b2, n);
        isqrt(b, b2, bn);
        BN_sqr(t, b, bn);
        if (BN_cmp(t, b2) == 0)
            break;
        BN_add_word(a, 1);
    }
    BN_sub(p_out, a, b);
    BN_add(q_out, a, b);
    BN_free(a);
    BN_free(b);
    BN_free(b2);
    BN_free(t);
    return tries;
}

static EVP_PKEY* load(const char* path) {
    FILE* f = std::fopen(path, "r");
    EVP_PKEY* pkey = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    return pkey;
}

// Values of a Fermat must try for this key: (p + q) / 2 - ceil(sqrt(n)) + 1.
static void tries_needed(const char* path, BN_CTX* bn) {
    EVP_PKEY* pkey = load(path);
    BIGNUM *n = nullptr, *p = nullptr, *q = nullptr;
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_N, &n);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_FACTOR1, &p);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_FACTOR2, &q);
    BIGNUM *a = BN_new(), *r = BN_new(), *t = BN_new(), *diff = BN_new();
    BN_add(a, p, q);
    BN_rshift1(a, a);
    isqrt(r, n, bn);
    BN_sqr(t, r, bn);
    if (BN_cmp(t, n) < 0)
        BN_add_word(r, 1);
    BN_sub(t, a, r);
    BN_add_word(t, 1);
    BN_sub(diff, q, p);
    BN_set_negative(diff, 0);
    char* s = BN_bn2dec(t);
    if (BN_num_bits(t) <= 20)
        std::printf("%s: |q - p| has %d bits, tries needed: %s\n", path, BN_num_bits(diff), s);
    else
        std::printf("%s: |q - p| has %d bits, tries needed: a %d-bit number\n", path,
                    BN_num_bits(diff), BN_num_bits(t));
    OPENSSL_free(s);
    EVP_PKEY_free(pkey);
}

int main() {
    BN_CTX* bn = BN_CTX_new();
    EVP_PKEY* pkey = load("check_weak_close.pem");
    BIGNUM *n = nullptr, *p = nullptr, *q = nullptr;
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_N, &n);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_FACTOR1, &p);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_FACTOR2, &q);
    BIGNUM *fp = BN_new(), *fq = BN_new(), *t = BN_new();
    long tries = fermat(n, fp, fq, bn);
    BN_mul(t, fp, fq, bn);
    std::printf("n: %d bits, Fermat tries: %ld\n", BN_num_bits(n), tries);
    std::printf("found a - b == p: %s, a + b == q: %s, (a - b)(a + b) == n: %s\n",
                BN_cmp(fp, p) == 0 ? "yes" : "no", BN_cmp(fq, q) == 0 ? "yes" : "no",
                BN_cmp(t, n) == 0 ? "yes" : "no");

    const int runs = 5, loops = 2000;
    for (int i = 0; i < loops; i++)
        fermat(n, fp, fq, bn);
    std::vector<double> us;
    for (int r = 0; r < runs; r++) {
        auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < loops; i++)
            fermat(n, fp, fq, bn);
        auto t1 = std::chrono::steady_clock::now();
        double per = std::chrono::duration<double, std::micro>(t1 - t0).count() / loops;
        us.push_back(per);
        std::printf("run %d: %d factorings, %.1f us each\n", r + 1, loops, per);
    }
    std::sort(us.begin(), us.end());
    std::printf("median %.1f us, min %.1f us, max %.1f us\n", us[runs / 2], us[0], us[runs - 1]);

    tries_needed("check_weak_close.pem", bn);
    tries_needed("example/private.pem", bn);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra check_fermat.cpp -o check_fermat -lcrypto && taskset -c 2 ./check_fermat
# -> n: 2048 bits, Fermat tries: 1
# -> found a - b == p: yes, a + b == q: yes, (a - b)(a + b) == n: yes
# -> run 1: 2000 factorings, 7.6 us each
# -> run 2: 2000 factorings, 7.7 us each
# -> run 3: 2000 factorings, 7.6 us each
# -> run 4: 2000 factorings, 7.4 us each
# -> run 5: 2000 factorings, 7.6 us each
# -> median 7.6 us, min 7.4 us, max 7.7 us
# -> check_weak_close.pem: |q - p| has 10 bits, tries needed: 1
# -> example/private.pem: |q - p| has 1022 bits, tries needed: a 1017-bit number
```

</details>

- `Fermat tries: 1`: ngay $a = \lceil \sqrt{n}\, \rceil$ đầu tiên đã đúng. Lý do là $(p + q)/2 - \sqrt{pq} = (q - p)^{2} / \big(2(\sqrt{p} + \sqrt{q})^{2}\big) \approx (q - p)^{2} / (8\sqrt{n})$. Với $q - p < 2^{10}$ và $\sqrt{n} \approx 2^{1024}$, hiệu này nhỏ hơn 1 rất nhiều, nên $\lceil \sqrt{n}\, \rceil = (p + q)/2$.
- `found a - b == p: yes, a + b == q: yes, ...`: Output gọi $c$ là `b`. Hai thừa số tìm được đúng là $p$ và $q$ của khóa.
- `median 7.6 us, min 7.4 us, max 7.7 us`: 5 lần chạy, mỗi lần 2000 phép phân tích. Mỗi phép phân tích gồm hai phép căn bậc hai nguyên bằng phương pháp Newton và vài phép nhân.
- `check_weak_close.pem: |q - p| has 10 bits, tries needed: 1`: khớp với số lần thử ở dòng đầu.
- `example/private.pem: |q - p| has 1022 bits, tries needed: a 1017-bit number`: với khóa sinh bình thường, $(q - p)^{2}$ dài khoảng $2 \cdot 1022$ bit và $8\sqrt{n}$ dài khoảng $3 + 1024$ bit. Thương của chúng là một số 1017 bit, tức nằm từ $2^{1016}$ tới $2^{1017}$. Fermat cần chừng ấy lần thử, không làm được.

Phương pháp Fermat chỉ chạy được khi $|p - q|$ nhỏ. Bộ sinh SP 800-56B loại trường hợp đó (mục 2.2), còn `-check` thì không kiểm.

### 10.4. Chi phí của phép kiểm

Gần như cả thời gian của phép kiểm nằm ở bước 4 và 5, hai lần `BN_check_prime` trên số 1024 bit. Chương trình dưới đây đếm số vòng Miller-Rabin của hai lần gọi đó bằng một callback `BN_GENCB`. Sau đó nó đo 5 lần, ghim CPU 2. Mỗi lần đo 20 lần `EVP_PKEY_check`, 20 cặp `BN_check_prime(p)` và `BN_check_prime(q)`, và 500 phép mũ `b^m mod p` của một vòng Miller-Rabin, với `b` là cơ số và `m` là phần lẻ của $p - 1$. Ba phép đo chạy liền nhau trong cùng một lần chạy, nên tỉ số giữa chúng được lấy ở cùng một tốc độ xung nhịp:

<details>
<summary>Code</summary>

```cpp
// Cost of EVP_PKEY_check on example/private.pem: counts the Miller-Rabin rounds
// of BN_check_prime(p) and BN_check_prime(q) through the callback, then times
// the whole check, the two prime tests, and one modular exponentiation mod p,
// back to back in each run so the ratios share one clock speed.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra check_time.cpp -o check_time -lcrypto && taskset -c 2 ./check_time
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <vector>

struct counts {
    int trial_done = 0;
    int mr_rounds = 0;
};

// BN_check_prime calls cb(1, -1) after trial division, cb(1, i) after round i.
static int count_cb(int a, int b, BN_GENCB* cb) {
    counts* c = (counts*)BN_GENCB_get_arg(cb);
    if (a == 1 && b == -1)
        c->trial_done++;
    else if (a == 1)
        c->mr_rounds++;
    return 1;
}

// Copies of calc_trial_divisions and bn_mr_min_checks (crypto/bn/bn_prime.c).
static int trial_divisions(int bits) {
    if (bits <= 512)
        return 64;
    if (bits <= 1024)
        return 128;
    if (bits <= 2048)
        return 384;
    if (bits <= 4096)
        return 1024;
    return 2048;
}

static int mr_min_checks(int bits) {
    if (bits > 2048)
        return 128;
    return 64;
}

// The k-th odd prime (k = 1 gives 3), as in primes[k] of crypto/bn/bn_prime.h.
static int odd_prime(int k) {
    int found = 0;
    for (int n = 3;; n += 2) {
        bool prime = true;
        for (int g = 3; g * g <= n; g += 2)
            if (n % g == 0)
                prime = false;
        if (prime && ++found == k)
            return n;
    }
}

// Milliseconds per call of f, over loops calls.
static double per_call_ms(int loops, const std::function<void()>& f) {
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < loops; i++)
        f();
    auto t1 = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(t1 - t0).count() / loops;
}

static void print_stats(const char* label, std::vector<double> v, int digits) {
    std::sort(v.begin(), v.end());
    std::printf("%s: median %.*f ms, min %.*f, max %.*f\n", label, digits, v[2], digits, v[0],
                digits, v[4]);
}

int main() {
    FILE* f = std::fopen("example/private.pem", "r");
    EVP_PKEY* pkey = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    BIGNUM *p = nullptr, *q = nullptr;
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_FACTOR1, &p);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_FACTOR2, &q);
    // RSA_set0_factors marks p and q constant-time, as in the key the check reads
    BN_set_flags(p, BN_FLG_CONSTTIME);
    BN_set_flags(q, BN_FLG_CONSTTIME);
    BN_CTX* bn = BN_CTX_new();

    int bits = BN_num_bits(p);
    int td = trial_divisions(bits) - 1;
    std::printf("p, q: %d and %d bits; source: %d trial divisions (primes 3 to %d), "
                "%d Miller-Rabin rounds each\n",
                bits, BN_num_bits(q), td, odd_prime(td), mr_min_checks(bits));
    const BIGNUM* primes[2] = {p, q};
    const char* labels[2] = {"p", "q"};
    for (int i = 0; i < 2; i++) {
        counts c;
        BN_GENCB* cb = BN_GENCB_new();
        BN_GENCB_set(cb, count_cb, &c);
        int r = BN_check_prime(primes[i], bn, cb);
        std::printf("BN_check_prime(%s) = %d: trial division passed %d time, "
                    "Miller-Rabin rounds %d\n",
                    labels[i], r, c.trial_done, c.mr_rounds);
        BN_GENCB_free(cb);
    }

    // one Miller-Rabin exponentiation: b^m mod p with m = (p - 1) / 2^s
    BIGNUM *m = BN_new(), *b = BN_new(), *z = BN_new();
    BN_sub(m, p, BN_value_one());
    int s = 0;
    while (!BN_is_bit_set(m, s))
        s++;
    BN_rshift(m, m, s);
    BN_set_word(b, 12345);
    BN_MONT_CTX* mont = BN_MONT_CTX_new();
    BN_MONT_CTX_set(mont, p, bn);

    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_pkey(nullptr, pkey, nullptr);
    auto check = [&] { EVP_PKEY_check(ctx); };
    auto prime_tests = [&] {
        BN_check_prime(p, bn, nullptr);
        BN_check_prime(q, bn, nullptr);
    };
    auto mod_exp = [&] { BN_mod_exp_mont_consttime(z, b, m, p, bn, mont); };
    per_call_ms(5, check);
    int rounds = 2 * mr_min_checks(bits);
    std::printf("each run: 20 checks, 20 prime-test pairs, 500 exponentiations; ms per call\n");
    std::vector<double> t_check, t_prime, t_exp;
    for (int r = 0; r < 5; r++) {
        t_check.push_back(per_call_ms(20, check));
        t_prime.push_back(per_call_ms(20, prime_tests));
        t_exp.push_back(per_call_ms(500, mod_exp));
        std::printf("run %d: check %.1f, prime tests %.1f, b^m mod p %.3f, "
                    "%d * b^m / check = %.2f\n",
                    r + 1, t_check[r], t_prime[r], t_exp[r], rounds,
                    rounds * t_exp[r] / t_check[r]);
    }
    print_stats("EVP_PKEY_check", t_check, 1);
    print_stats("BN_check_prime(p) + BN_check_prime(q)", t_prime, 1);
    print_stats("b^m mod p (1024-bit, constant time)", t_exp, 3);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra check_time.cpp -o check_time -lcrypto && taskset -c 2 ./check_time
# -> p, q: 1024 and 1024 bits; source: 127 trial divisions (primes 3 to 719), 64 Miller-Rabin rounds each
# -> BN_check_prime(p) = 1: trial division passed 1 time, Miller-Rabin rounds 64
# -> BN_check_prime(q) = 1: trial division passed 1 time, Miller-Rabin rounds 64
# -> each run: 20 checks, 20 prime-test pairs, 500 exponentiations; ms per call
# -> run 1: check 29.8, prime tests 29.4, b^m mod p 0.227, 128 * b^m / check = 0.97
# -> run 2: check 29.7, prime tests 29.5, b^m mod p 0.228, 128 * b^m / check = 0.98
# -> run 3: check 29.6, prime tests 29.5, b^m mod p 0.226, 128 * b^m / check = 0.98
# -> run 4: check 29.5, prime tests 29.9, b^m mod p 0.228, 128 * b^m / check = 0.99
# -> run 5: check 29.6, prime tests 29.2, b^m mod p 0.224, 128 * b^m / check = 0.97
# -> EVP_PKEY_check: median 29.6 ms, min 29.5, max 29.8
# -> BN_check_prime(p) + BN_check_prime(q): median 29.5 ms, min 29.2, max 29.9
# -> b^m mod p (1024-bit, constant time): median 0.227 ms, min 0.224, max 0.228
```

</details>

- `127 trial divisions (primes 3 to 719), 64 Miller-Rabin rounds each`: tính bằng bản chép của `calc_trial_divisions` và `bn_mr_min_checks` (mục 2.3). Vòng chia thử bỏ qua số nguyên tố đầu là 2, vì số chẵn đã bị loại trước đó ([bn_prime.c L294-L301](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L294-L301)). `BN_check_prime` truyền số vòng 0, và hàm bên trong nâng nó lên 64 cho số 1024 bit ([bn_prime.c L244-L258](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L244-L258)).
- `trial division passed 1 time, Miller-Rabin rounds 64` cho $p$ và cho $q$: callback xác nhận 64 vòng mỗi số trên thư viện của Ubuntu, tổng 128 vòng.
- `EVP_PKEY_check: median 29.6 ms, min 29.5, max 29.8`: giá của cả phép kiểm.
- `BN_check_prime(p) + BN_check_prime(q): median 29.5 ms`: riêng hai phép thử nguyên tố đã tốn bằng cả phép kiểm, trong khoảng dao động giữa các lần chạy.
- `b^m mod p ... median 0.227 ms`: một phép mũ của Miller-Rabin, số mũ tối đa 1023 bit, modulus 1024 bit, chạy constant-time.
- `128 * b^m / check = 0.97` tới `0.99`: 128 phép mũ chiếm 97-99 % thời gian của phép kiểm. Phần còn lại là vài phép bình phương sau mỗi `b^m`, việc chọn 128 cơ số ngẫu nhiên, 254 phép chia cho một word, và các phép tính rẻ của chính phép kiểm.

Tốc độ xung nhịp của CPU đo có thể đổi giữa các lần chạy chương trình, nên con số tuyệt đối 29.6 ms chỉ đúng cho lần chạy này. Ba phép đo chạy xen nhau trong cùng một lần chạy, nên tỉ số 0.97-0.99 không phụ thuộc vào tốc độ đó.

## 11. Ký bằng dòng lệnh

Ở dòng lệnh, `openssl dgst -sign` làm trọn quy trình ký của mục 6 trong một lệnh. [`script/sign.sh`](script/sign.sh) bọc lệnh đó. Script kiểm đầu vào, mã hóa chữ ký thành hex hay base64, rồi tự xác minh chữ ký vừa ký. Nó là cặp của `script/verify.sh` ở [public-key.md](../public-key/public-key.md) mục 10.8.

### 11.1. Lệnh `openssl dgst -sign`

Lệnh `openssl dgst -sha256 -sign private.pem -out sig.bin data` băm file `data` bằng SHA-256 rồi ký digest đó. Nó gọi `EVP_DigestSignInit` và `EVP_DigestSignFinal` ([apps/dgst.c L345](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/dgst.c#L345), [L570](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/dgst.c#L570)), nên phép ký đi đúng đường ở mục 6.1. Khi có khóa mà không có `-hex` hay `-binary`, `dgst` ghi ra $k$ byte thô của chữ ký ([apps/dgst.c L261-L268](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/dgst.c#L261-L268)). Đuôi của file output không đổi điều đó.

Chương trình dưới đây ký cùng một file 32 byte ba lần: ra file `.bin`, ra file `.txt` và ra stdout. Nó đếm các byte đặc biệt trong chữ ký. Sau đó nó cho chữ ký đi qua một biến của bash, rồi xác minh bản đi qua biến đó.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# openssl dgst -sign writes the k raw signature bytes, whatever the output
# file is called, and a shell variable cannot hold them.
# Run from the note directory: bash cli_raw.sh
printf 'pay 100 USD to account 12345678\n' > cli_data.txt
openssl dgst -sha256 -sign example/private.pem -out cli_raw.bin cli_data.txt
openssl dgst -sha256 -sign example/private.pem -out cli_raw.txt cli_data.txt
openssl dgst -sha256 -sign example/private.pem cli_data.txt > cli_raw_stdout
wc -c cli_data.txt cli_raw.bin cli_raw.txt cli_raw_stdout | head -n 4
cmp cli_raw.bin cli_raw.txt && cmp cli_raw.bin cli_raw_stdout && echo "all three identical"
printable=$(tr -dc '\040-\176' < cli_raw.bin | wc -c)
newline=$(tr -dc '\n' < cli_raw.bin | wc -c)
nul=$(tr -dc '\000' < cli_raw.bin | wc -c)
echo "printable 0x20..0x7e: $printable, 0x0a: $newline, 0x00: $nul"

# Round trip through a variable; drop the per-thread id in front of "error:".
sig=$(cat cli_raw.bin)
printf '%s' "$sig" > cli_raw_var.bin
echo "after sig=\$(cat cli_raw.bin): $(wc -c < cli_raw_var.bin) byte"
cmp cli_raw.bin cli_raw_var.bin
openssl dgst -sha256 -verify example/public.pem -signature cli_raw_var.bin cli_data.txt 2>&1 \
    | sed 's/^[0-9A-F]*:error:/error:/'
```

</details>

<details>
<summary>Output</summary>

```bash
bash cli_raw.sh
# ->  32 cli_data.txt
# -> 256 cli_raw.bin
# -> 256 cli_raw.txt
# -> 256 cli_raw_stdout
# -> all three identical
# -> printable 0x20..0x7e: 83, 0x0a: 1, 0x00: 1
# -> cli_raw.sh: line 17: warning: command substitution: ignored null byte in input
# -> after sig=$(cat cli_raw.bin): 255 byte
# -> cli_raw.bin cli_raw_var.bin differ: byte 34, line 1
# -> error:02000077:rsa routines:ossl_rsa_verify:wrong signature length:../crypto/rsa/rsa_sign.c:340:
# -> error:1C880004:Provider routines:rsa_verify:RSA lib:../providers/implementations/signature/rsa_sig.c:774:
# -> Verification failure
```

</details>

- `32 cli_data.txt`: chuỗi trong `printf` dài 31 ký tự, cộng byte `\n` ở cuối.
- `256` ở cả ba file và `all three identical`: chữ ký dài đúng $k = 2048 / 8 = 256$ byte (mục 6.2). `dgst` ghi thẳng bộ đệm chữ ký ra bằng `BIO_write` ([apps/dgst.c L595-L596](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/dgst.c#L595-L596)), không xét tên file.
- `printable 0x20..0x7e: 83, 0x0a: 1, 0x00: 1`: chữ ký là một số nhỏ hơn $n$ viết ra 256 byte, nên mỗi byte có thể mang giá trị bất kỳ. Chữ ký mẫu có 83 byte trong dải ký tự in được, một byte xuống dòng `0x0a` và một byte `0x00`.
- `ignored null byte in input` và `255 byte`: biến của bash không chứa được byte `0x00`. Bash bỏ byte đó và chỉ in một cảnh báo. Command substitution còn xóa mọi byte `0x0a` ở cuối, theo man page [bash(1)](https://manpages.ubuntu.com/manpages/jammy/man1/bash.1.html), mục Command Substitution. Chữ ký mẫu không kết thúc bằng `0x0a`, nên chỉ mất một byte.
- `differ: byte 34`: byte bị bỏ là byte thứ 34 của chữ ký. Mọi byte phía sau bị dời lên một vị trí.
- `wrong signature length` và `Verification failure`: bên xác minh từ chối chữ ký 255 byte ngay ở bước kiểm độ dài (mục 6.2).

> Chữ ký RSA là dữ liệu nhị phân. Muốn đưa chữ ký vào biến, JSON hay header HTTP thì mã hóa nó thành hex hay base64 trước, như `sign.sh` làm ở mục 11.2.

### 11.2. Script `sign.sh`

`script/sign.sh` chạy năm bước:

1. Kiểm tham số, giá trị của `-format` và các file đầu vào ([dòng 48-59](script/sign.sh#L48-L59)).
2. Nhận dạng file khóa theo dòng BEGIN (mục 9.1). Sau đó đọc khóa bằng `openssl pkey` và ghi lại thành PEM PKCS#8 trong một thư mục tạm. Khóa mã hóa được giải mã một lần ở bước này ([dòng 66-85](script/sign.sh#L66-L85)). Khóa đã giải mã nằm ở `$TMP/priv.pem`, trong một thư mục do `mktemp -d` tạo, và trap `EXIT` xóa thư mục đó khi script thoát ([dòng 61-62](script/sign.sh#L61-L62)). Process bị kill bằng SIGKILL thì không chạy trap, nên file khóa chưa mã hóa còn lại trên đĩa.
3. Đọc độ dài khóa từ output `-text` của `openssl pkey`, và xem output đó có trường `coefficient` của CRT không. Tách public key và tính fingerprint của nó ([dòng 87-103](script/sign.sh#L87-L103)).
4. Ký bằng `openssl dgst -sign` ra file tạm. Mã hóa chữ ký theo `-format` rồi ghi ra `-out` ([dòng 106-113](script/sign.sh#L106-L113)).
5. Xác minh file tạm bằng public key vừa tách ([dòng 117](script/sign.sh#L117)), rồi in báo cáo.

Mã thoát 0 nghĩa là đã ký, đã ghi file và chữ ký qua phép tự xác minh. Mã 1 nghĩa là chữ ký không qua phép tự xác minh. Mã 2 dành cho mọi lỗi khác: sai tham số, không đọc được khóa, không ký được hay không ghi được file.

Chương trình dưới đây ký file 32 byte của mục 11.1 bằng khóa mẫu, ở định dạng mặc định là hex.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Sign the 32-byte payload with sign.sh in the default format (hex).
# Run from the note directory after cli_raw.sh: bash cli_sign_hex.sh
bash script/sign.sh -key example/private.pem -data cli_data.txt -out cli_sig.hex
echo "exit status: $?"
```

</details>

<details>
<summary>Output</summary>

```bash
bash cli_sign_hex.sh
# -> private key : RSA 2048 bit   [PEM PKCS#8]
# ->               CRT parameters present : yes
# ->               public fingerprint SHA256(SPKI DER) = J0BPEnils9hdFmU8zJ0bQiZ/pd5CV4/xSvXt+5lcW/o=
# -> data        : 32 byte   [cli_data.txt]
# -> digest      : sha256
# -> signature   : 256 byte raw -> 512 byte on disk   [hex]
# ->               written to cli_sig.hex
# ->
# -> RESULT      : SIGNED, SELF-VERIFY OK
# -> exit status: 0
```

</details>

- `RSA 2048 bit [PEM PKCS#8]`: file khóa mở đầu bằng `BEGIN PRIVATE KEY`. Số 2048 lấy từ dòng `Private-Key: (2048 bit, 2 primes)` của `openssl pkey -text`.
- `CRT parameters present : yes`: output `-text` có trường `coefficient`, tức $q_{Inv}$ (mục 3). Script chỉ xem trường đó có mặt, không kiểm các số có khớp nhau. Phép kiểm đó là `openssl pkey -check` (mục 10).
- `public fingerprint SHA256(SPKI DER)`: SHA-256 của public key ở dạng SPKI DER, mã hóa base64. Đây là pin-sha256 ở [public-key.md](../public-key/public-key.md) mục 13.1. Người nhận chữ ký so nó với fingerprint của public key mình giữ.
- `256 byte raw -> 512 byte on disk [hex]`: hex dùng hai ký tự cho mỗi byte. Script xóa mọi ký tự xuống dòng ([dòng 111](script/sign.sh#L111)), nên file dài đúng $2k = 512$ byte.
- Dòng trống trước `RESULT` là `\n\n` ở cuối [dòng 128](script/sign.sh#L128).

Chương trình dưới đây ký cùng dữ liệu ở ba định dạng, rồi ký thêm một lần bằng khóa PKCS#8 mã hóa (mục 9.4). Nó so kích thước các file với công thức. Sau đó nó giải mã từng file về byte để so với nhau.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Sign cli_data.txt (made by cli_raw.sh) in all three formats, and once
# more with the encrypted PKCS#8 key; then compare sizes with the formulas
# for k = 256. Run from the note directory: bash cli_sign_formats.sh
for fmt in hex bin base64; do
    echo "== -format $fmt"
    bash script/sign.sh -key example/private.pem -data cli_data.txt \
        -format "$fmt" -out "cli_sig.$fmt" | grep -E '^(signature|RESULT)'
done
echo "== encrypted key, -format bin"
bash script/sign.sh -key example/private-encrypted.pem -pass pass:test-passphrase \
    -data cli_data.txt -format bin -out cli_sig_enc.bin | grep -E '^(private|signature|RESULT)'

echo "== sizes on disk"
wc -c cli_sig.hex cli_sig.bin cli_sig.base64 cli_sig_enc.bin | head -n 4
k=256
echo "expected: bin k = $k, hex 2k = $((2 * k)), base64 4*ceil(k/3) = $((4 * ((k + 2) / 3)))"

echo "== same bytes in every encoding"
xxd -r -p cli_sig.hex | cmp - cli_sig.bin && echo "hex decodes to cli_sig.bin"
openssl base64 -d -A -in cli_sig.base64 | cmp - cli_sig.bin && echo "base64 decodes to cli_sig.bin"
cmp cli_sig_enc.bin cli_sig.bin && echo "encrypted key gives the same signature"
cmp cli_raw.bin cli_sig.bin && echo "same bytes as openssl dgst -sign in cli_raw.sh"
echo "last 4 base64 chars: $(tail -c 4 cli_sig.base64)"
```

</details>

<details>
<summary>Output</summary>

```bash
bash cli_sign_formats.sh
# -> == -format hex
# -> signature   : 256 byte raw -> 512 byte on disk   [hex]
# -> RESULT      : SIGNED, SELF-VERIFY OK
# -> == -format bin
# -> signature   : 256 byte raw -> 256 byte on disk   [bin]
# -> RESULT      : SIGNED, SELF-VERIFY OK
# -> == -format base64
# -> signature   : 256 byte raw -> 344 byte on disk   [base64]
# -> RESULT      : SIGNED, SELF-VERIFY OK
# -> == encrypted key, -format bin
# -> private key : RSA 2048 bit   [PEM PKCS#8 encrypted]
# -> signature   : 256 byte raw -> 256 byte on disk   [bin]
# -> RESULT      : SIGNED, SELF-VERIFY OK
# -> == sizes on disk
# ->  512 cli_sig.hex
# ->  256 cli_sig.bin
# ->  344 cli_sig.base64
# ->  256 cli_sig_enc.bin
# -> expected: bin k = 256, hex 2k = 512, base64 4*ceil(k/3) = 344
# -> == same bytes in every encoding
# -> hex decodes to cli_sig.bin
# -> base64 decodes to cli_sig.bin
# -> encrypted key gives the same signature
# -> same bytes as openssl dgst -sign in cli_raw.sh
# -> last 4 base64 chars: ow==
```

</details>

- `512`, `256` và `344`: kích thước của ba định dạng khi $k = 256$. Hex dài $2k$ ký tự. Base64 đổi mỗi nhóm 3 byte thành 4 ký tự, nên dài $4 \lceil k/3 \rceil = 4 \cdot 86 = 344$ ký tự. Dòng `expected:` tính các số này bằng phép chia nguyên của shell.
- `last 4 base64 chars: ow==`: $256 = 3 \cdot 85 + 1$, nên nhóm cuối chỉ có một byte và được đệm bằng hai dấu `=` (RFC 4648 mục 4). `openssl base64 -A` ghi một dòng không có `\n` ở cuối, nên 344 là số chính xác.
- `encrypted key gives the same signature`: file mã hóa chứa cùng khóa. Chữ ký PKCS#1 v1.5 là tất định (mục 6.3), nên cùng khóa và cùng dữ liệu cho cùng 256 byte.
- `same bytes as openssl dgst -sign in cli_raw.sh`: `sign.sh` chỉ mã hóa lại đúng các byte mà `dgst -sign` ghi ra ở mục 11.1.

### 11.3. Ca lỗi của `sign.sh`

Chương trình dưới đây chạy `sign.sh` với sáu đầu vào bất thường. Đó là sai passphrase, thiếu file khóa, định dạng output không tồn tại, khóa hỏng cả $d_P$ lẫn $d$ từ lab ở mục 5.4, `-out` trong một thư mục không tồn tại, và đường dẫn dữ liệu có dấu cách.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Six unusual inputs for sign.sh; print each message and exit status.
# Run from the note directory after cli_sign_hex.sh and after the lab of
# section 5.4, which writes fault_key_both.pem: bash cli_sign_fail.sh
run() {
    echo "== $1"
    shift
    bash script/sign.sh "$@" 2>&1 | grep -vE 'CRT|fingerprint|^$'
    echo "exit status: ${PIPESTATUS[0]}"
}
mkdir -p "cli_dir with space"
cp cli_data.txt "cli_dir with space/cli_data.txt"

run "wrong passphrase" -key example/private-encrypted.pem -pass pass:wrong \
    -data cli_data.txt -out cli_fail1.hex
run "missing key file" -key example/cli_missing.pem -data cli_data.txt -out cli_fail2.hex
run "unknown -format" -key example/private.pem -data cli_data.txt -format der -out cli_fail3.hex
run "key with dP and d both wrong" -key fault_key_both.pem -data cli_data.txt -out cli_fail4.hex
run "-out in a missing directory" -key example/private.pem -data cli_data.txt -out cli_no_dir/sig
run "data path with a space" -key example/private.pem -data "cli_dir with space/cli_data.txt"
cmp "cli_dir with space/cli_data.txt.sig" cli_sig.hex && echo "space-path signature equals cli_sig.hex"
```

</details>

<details>
<summary>Output</summary>

```bash
bash cli_sign_fail.sh
# -> == wrong passphrase
# -> sign.sh: cannot load private key (wrong passphrase?): example/private-encrypted.pem
# -> exit status: 2
# -> == missing key file
# -> sign.sh: no such file: example/cli_missing.pem
# -> exit status: 2
# -> == unknown -format
# -> sign.sh: -format must be hex, bin or base64 (got: der)
# -> exit status: 2
# -> == key with dP and d both wrong
# -> private key : RSA 2048 bit   [PEM PKCS#8]
# -> data        : 32 byte   [cli_data.txt]
# -> digest      : sha256
# -> signature   : 256 byte raw -> 512 byte on disk   [hex]
# ->               written to cli_fail4.hex
# -> RESULT      : SIGNED BUT SELF-VERIFY FAILED -- do not use this signature
# -> exit status: 1
# -> == -out in a missing directory
# -> script/sign.sh: line 111: cli_no_dir/sig: No such file or directory
# -> sign.sh: cannot write signature: cli_no_dir/sig
# -> exit status: 2
# -> == data path with a space
# -> private key : RSA 2048 bit   [PEM PKCS#8]
# -> data        : 32 byte   [cli_dir with space/cli_data.txt]
# -> digest      : sha256
# -> signature   : 256 byte raw -> 512 byte on disk   [hex]
# ->               written to cli_dir with space/cli_data.txt.sig
# -> RESULT      : SIGNED, SELF-VERIFY OK
# -> exit status: 0
# -> space-path signature equals cli_sig.hex
```

</details>

- `wrong passphrase`: `openssl pkey` không giải mã được khóa (mục 9.4). Script bỏ stderr của openssl và in một dòng gợi ý ([dòng 83-84](script/sign.sh#L83-L84)).
- `missing key file` và `unknown -format`: script bắt hai lỗi này trước khi gọi openssl ([dòng 50-57](script/sign.sh#L50-L57)).
- `key with dP and d both wrong`: đây là khóa của trường hợp (iii) ở mục 5.4. Phép kiểm sau CRT thấy kết quả sai, nhưng đường lui dùng $d$ cũng sai, nên OpenSSL trả ra một chữ ký sai. Phép tự xác minh bắt được lỗi, và script trả mã 1. Dòng `512 byte on disk` cho thấy file `cli_fail4.hex` vẫn được ghi, nên bên gọi phải xem mã thoát trước khi dùng file.
- `-out in a missing directory`: bash không mở được `cli_no_dir/sig` để ghi output của [dòng 111](script/sign.sh#L111), nên bước ghi hex hỏng. Phép tự xác minh ở bước 5 chỉ đọc file tạm, nên không biết `-out` có được ghi hay không. Phần `|| die` ở [dòng 113](script/sign.sh#L113) bắt lỗi ghi file, và script dừng với mã 2 trước bước 5.
- `data path with a space`: script luôn đặt đường dẫn trong ngoặc kép, nên dấu cách không làm hỏng lệnh. Khi không có `-out`, chữ ký được ghi ra file dữ liệu cộng đuôi `.sig` ([dòng 49](script/sign.sh#L49)). Dòng cuối cho thấy chữ ký trùng với `cli_sig.hex`, vì cùng khóa và cùng dữ liệu.

### 11.4. Tiền tố của `-hex`

Với `-hex`, `dgst -sign` in chữ ký dạng hex kèm một tiền tố chứa tên file. Code lấy phần hex bằng cách tách theo dấu cách sẽ hỏng khi đường dẫn có dấu cách. Chương trình dưới đây in dòng `-hex` trong ba trường hợp: đọc từ file, đọc từ stdin và có thêm `-r`. Sau đó nó lấy phần hex bằng sáu cách. Mỗi kết quả được so với chữ ký thật, rồi được giải mã và xác minh.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# What -hex prints when signing, and which ways of extracting the hex give
# the real signature. Run from the note directory after cli_raw.sh:
#   bash cli_hex_prefix.sh
key=example/private.pem
data="cli_dir with space/cli_data.txt"
mkdir -p "cli_dir with space"
cp cli_data.txt "$data"

# Reference: the raw signature from -out, written as hex by od.
# Each candidate is compared with it and also decoded and verified.
openssl dgst -sha256 -sign "$key" -out cli_ref.bin "$data"
ref=$(od -An -v -tx1 cli_ref.bin | tr -d ' \n')
echo "reference: ${#ref} hex chars"

line=$(openssl dgst -sha256 -hex -sign "$key" "$data")
echo "file arg : ${line:0:60}..."
stdin_line=$(openssl dgst -sha256 -hex -sign "$key" < "$data")
echo "stdin    : ${stdin_line:0:40}..."
r_line=$(openssl dgst -sha256 -hex -r -sign "$key" "$data")
echo "-r       : ...${r_line: -40}"
openssl dgst -sha256 -r -sign "$key" "$data" | cmp - cli_ref.bin && echo "-r without -hex: raw bytes"

check() {
    printf '%-24s %-10s %3d chars  ' "$1" "${2:0:8}" "${#2}"
    if [[ "$2" == "$ref" ]]; then printf 'equal  '; else printf 'DIFFER '; fi
    printf '%s' "$2" | xxd -r -p > cli_try.bin
    openssl dgst -sha256 -verify example/public.pem -signature cli_try.bin "$data" 2>&1 | head -n 1
}
check "cut -d' ' -f2" "$(printf '%s\n' "$line" | cut -d' ' -f2)"
check "sed 's/^.*= //'" "$(printf '%s\n' "$line" | sed 's/^.*= //')"
openssl dgst -sha256 -sign "$key" -out cli_try_out.bin "$data"
check "-out, xxd -p | tr -d" "$(xxd -p cli_try_out.bin | tr -d '\n')"
check "no space, cut -d' ' -f2" "$(openssl dgst -sha256 -hex -sign "$key" cli_data.txt | cut -d' ' -f2)"
check "stdin, cut -d' ' -f2" "$(printf '%s\n' "$stdin_line" | cut -d' ' -f2)"
check "-r, cut -d' ' -f1" "$(printf '%s\n' "$r_line" | cut -d' ' -f1)"
```

</details>

<details>
<summary>Output</summary>

```bash
bash cli_hex_prefix.sh
# -> reference: 512 hex chars
# -> file arg : RSA-SHA2-256(cli_dir with space/cli_data.txt)= 6bbc21ae4dd4b...
# -> stdin    : SHA2-256(stdin)= 6bbc21ae4dd4b0a36bcda2a...
# -> -r       : ...e07f6a3 *cli_dir with space/cli_data.txt
# -> -r without -hex: raw bytes
# -> cut -d' ' -f2            with         4 chars  DIFFER Error reading signature file cli_try.bin
# -> sed 's/^.*= //'          6bbc21ae   512 chars  equal  Verified OK
# -> -out, xxd -p | tr -d     6bbc21ae   512 chars  equal  Verified OK
# -> no space, cut -d' ' -f2  6bbc21ae   512 chars  equal  Verified OK
# -> stdin, cut -d' ' -f2     6bbc21ae   512 chars  equal  Verified OK
# -> -r, cut -d' ' -f1        6bbc21ae   512 chars  equal  Verified OK
```

</details>

- `file arg`: dòng in ra mở đầu bằng `RSA-SHA2-256(cli_dir with space/cli_data.txt)= `, rồi mới tới hex. Script chỉ in 60 ký tự đầu.
- `cut -d' ' -f2` cho `with`, 4 ký tự: trường thứ hai sau khi tách theo dấu cách là một phần của tên thư mục. `xxd -r -p` biến chuỗi này thành file rỗng. `dgst -verify` dừng ở `Error reading signature file` vì đọc được 0 byte ([apps/dgst.c L386-L391](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/dgst.c#L386-L391)).
- `sed 's/^.*= //'` xóa mọi thứ tới cụm `= ` cuối cùng trên dòng. Hex không chứa dấu `=` hay dấu cách, nên cách này đúng với mọi tên file không chứa ký tự xuống dòng.
- `-out, xxd -p | tr -d` không đụng tới tiền tố, vì file chỉ chứa 256 byte thô. `xxd -p` xuống dòng sau mỗi 60 ký tự, và `tr -d '\n'` nối các dòng lại. `sign.sh` làm đúng cách này ở dòng 111.
- `no space` và `stdin`: `cut -d' ' -f2` cho kết quả đúng, vì dấu cách duy nhất trên dòng là dấu cách sau `=`. Lỗi chỉ hiện khi đường dẫn có dấu cách, nên dễ lọt qua lúc thử với tên file đơn giản.
- `stdin` in `SHA2-256(stdin)= `, không có `RSA-`. Với stdin, `dgst` truyền `NULL` vào chỗ tên loại khóa ([apps/dgst.c L416-L418](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/dgst.c#L416-L418)).
- `-r` in `<hex> *<file>` như `sha256sum` của coreutils, nên hex luôn là trường đầu tiên ([apps/dgst.c L597-L606](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/dgst.c#L597-L606)). Không có `-hex` thì `-r` vẫn ghi byte thô, vì nhánh byte thô được xét trước ([apps/dgst.c L595](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/dgst.c#L595)).
- Mọi cách đúng đều cho 512 ký tự, tức $2k$, và chữ ký giải mã ra được `openssl dgst -verify` chấp nhận.

Bảng dưới cho thấy `dgst` ghép tiền tố từ đâu. Biến `out_bin` quyết định ghi byte thô hay ghi hex:

<div align="center">

| Bước | Nguồn |
|:---|:---|
| Có khóa mà không có `-hex` hay `-binary` thì `out_bin = 1`. `-hex` đặt `out_bin = 0` | [apps/dgst.c L261-L268](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/dgst.c#L261-L268), [L179-L181](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/dgst.c#L179-L181) |
| Đọc từ file và `out_bin = 0`: `sig_name` là tên loại khóa | [apps/dgst.c L420-L425](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/dgst.c#L420-L425) |
| Đọc từ stdin: `sig_name` là `NULL` | [apps/dgst.c L416-L418](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/dgst.c#L416-L418) |
| In `sig_name`, dấu `-`, tên digest, rồi `(file)= ` | [apps/dgst.c L609-L615](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/dgst.c#L609-L615) |
| Tên digest là tên đầu tiên mà provider đăng ký cho SHA-256: `SHA2-256` | [evp_lib.c L737-L744](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/evp_lib.c#L737-L744), [names.h L210](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/include/prov/names.h#L210) |
| Tên loại khóa là tên đầu tiên mà provider đăng ký cho RSA: `RSA` | [evp_pkey.c L224-L230](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/evp_pkey.c#L224-L230), [names.h L322](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/include/prov/names.h#L322) |

</div>

`RSA-SHA2-256` vì vậy không phải tên chuẩn của thuật toán nào. Đó là chuỗi `dgst` tự ghép từ tên trong provider, và không có đặc tả nào cố định nó.

> Đừng parse dòng `-hex` của `dgst -sign`. Ghi chữ ký ra file bằng `-out` rồi tự mã hóa như `sign.sh`, hoặc dùng `-r` khi cần hex trên stdout.

## 12. Sai lầm thường gặp

1. **Sửa code sinh số ngẫu nhiên của thư viện.** Từ tháng 9/2006 tới tháng 5/2008, một bản vá riêng của Debian làm bộ sinh số ngẫu nhiên của OpenSSL đoán được (CVE-2008-0166). Bộ sinh chỉ còn lấy hạt giống (seed) từ process ID, nên mỗi kiến trúc chỉ có 32767 chuỗi số ngẫu nhiên. Debian khuyên sinh lại mọi khóa tạo bằng các bản đó (DSA-1571).
2. **Sinh khóa ngay khi thiết bị vừa khởi động.** Heninger và cộng sự (2012) lấy được private key RSA của 0.50 % số host TLS họ quét. Các khóa đó chung thừa số nguyên tố với khóa khác, nên chỉ cần một phép $\gcd$ (mục 7.1). Phần lớn là thiết bị nhúng. Bài báo chỉ ra một nguyên nhân: ngay sau khi khởi động, bộ sinh số ngẫu nhiên của Linux có thể còn đoán được, và thiết bị sinh khóa đúng lúc đó.
3. **Tin khóa sinh trong chip đã có chứng nhận.** Thư viện RSA của Infineon, dùng trong TPM, thẻ căn cước và token, sinh số nguyên tố theo một dạng có cấu trúc, nên mất nhiều entropy (ROCA, CVE-2017-15361). Khóa 2048 bit của nó phân tích được trong dưới 100 năm CPU trên một core ở trường hợp xấu nhất, dù chip có chứng nhận FIPS 140-2 và CC EAL 5+. Khóa bị ảnh hưởng nhận ra được từ modulus trong vài micro giây.
4. **Dùng khóa ngắn.** OpenSSL 3.0.2 vẫn sinh khóa 512 bit bình thường (mục 2.1). NIST không cho ký bằng khóa RSA ngắn hơn 2048 bit (SP 800-131A Rev. 2 mục 3, Table 2). Năm 2012, 0.96 % số host TLS mà Heninger và cộng sự quét vẫn dùng khóa 512 bit.
5. **Tự cài CRT mà không kiểm kết quả.** Một lỗi phần cứng ở một nửa CRT cho ra một chữ ký sai, và một phép $\gcd$ trên chữ ký đó cho ra $q$ (mục 5.3). OpenSSL kiểm mọi kết quả CRT bằng $e$ trước khi trả ra (mục 5.4).
6. **Tắt blinding.** Tắt blinding không làm sai chữ ký nào, nên test chức năng không phát hiện được (mục 8.4). Brumley và Boneh (2003) lấy được khóa RSA 1024 bit của một server OpenSSL qua mạng, bằng cách gửi đầu vào chọn sẵn và đo thời gian giải mã (mục 8.1). Kiểm cờ bằng `RSA_test_flags`, vì `RSA_flags` không cho thấy `RSA_FLAG_NO_BLINDING`.
7. **So hai private key bằng $d$.** Cùng $(n, e)$ có nhiều giá trị $d$ đúng, và `openssl pkey -check` nhận cả $d + \lambda(n)$ (mục 4.4, 10.3). Muốn biết hai file có phải một khóa không thì so $p$ và $q$.
8. **Tin mã thoát của `openssl rsa -check`.** Lệnh này trả 0 cả khi khóa hỏng (mục 10.2). Dùng `openssl pkey -check`, lệnh trả 1. Kết quả `Key is valid` cũng chỉ nói tám số khớp nhau: khóa có $e = 3$, khóa 1024 bit hay khóa có $p$, $q$ sát nhau đều qua (mục 10.3).
9. **Đoán định dạng file khóa.** Từ OpenSSL 3.0, `genrsa` và `rsa` ghi PKCS#8, nên code tìm chuỗi `BEGIN RSA PRIVATE KEY` bỏ sót file của chúng (mục 9.3). Ngược lại, `openssl pkey -outform DER` ghi PKCS#1, dù PEM của cùng lệnh là PKCS#8 (mục 9.2).
10. **Mã hóa khóa bằng PEM kiểu cũ.** Dạng này dẫn khóa AES bằng một lần MD5. Trên CPU đo, mỗi lần đoán passphrase của nó rẻ hơn của PKCS#8 mã hóa 293 lần (mục 9.5, 9.6). PKCS#8 cũng chỉ làm chậm việc đoán: với 2048 vòng PBKDF2 mặc định, một core của CPU đo vẫn thử khoảng 2474 passphrase mỗi giây.
11. **Ghi chữ ký bằng `BN_bn2bin`.** Hàm này bỏ các byte `00` ở đầu, nên khoảng 1 trong 178 thông điệp của khóa mẫu cho chữ ký 255 byte, và OpenSSL từ chối các chữ ký đó (mục 6.2). Dùng `BN_bn2binpad` với độ dài $k$.
12. **Xử lý chữ ký như văn bản.** Chữ ký mẫu có một byte `0x00`, và bash bỏ byte đó khi gán chữ ký vào biến (mục 11.1). Dòng `-hex` của `dgst -sign` có tên file ở đầu, nên `cut -d' ' -f2` hỏng khi đường dẫn có dấu cách (mục 11.4).

## 13. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Sinh khóa RSA-3072 | `openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:3072 -out key.pem` |
| Xem tám số của khóa | `openssl pkey -in key.pem -noout -text` |
| Kiểm tám số có khớp nhau | `openssl pkey -in key.pem -noout -check` |
| Tách public key | `openssl pkey -in key.pem -pubout -out pub.pem` |
| Đổi sang PKCS#1 | `openssl pkey -in key.pem -traditional -out pkcs1.pem` |
| Đổi sang PKCS#8 DER | `openssl pkcs8 -topk8 -nocrypt -in key.pem -outform DER -out key.der` |
| Mã hóa khóa bằng PKCS#8 | `openssl pkcs8 -topk8 -in key.pem -iter <iter> -out enc.pem` |
| Bỏ mã hóa | `openssl pkey -in enc.pem -out key.pem` |
| Ký PKCS#1 v1.5 | `openssl dgst -sha256 -sign key.pem -out sig.bin data` |
| Ký PSS | `openssl dgst -sha256 -sigopt rsa_padding_mode:pss -sign key.pem -out sig.bin data` |
| Ký, tự xác minh, ghi base64 | `bash script/sign.sh -key key.pem -data data -format base64` |
| In hex của chữ ký | `openssl dgst -sha256 -hex -r -sign key.pem data \| cut -d' ' -f1` |
| Fingerprint của public key | `openssl pkey -in key.pem -pubout -outform DER \| openssl dgst -sha256 -binary \| openssl base64` |

</div>

<div align="center">

| Thông báo | Nguyên nhân | Mục |
|:---|:---|:---|
| `key size too small` | `rsa_keygen_bits` nhỏ hơn 512 | 2.1 |
| `key prime num invalid` | Quá nhiều thừa số so với độ dài khóa | 2.1 |
| `value missing` | Khóa thiếu $p$, $q$, $n$, $e$ hay $d$ | 10.1, 10.2 |
| `bad e value` | $e = 1$ hay $e$ chẵn | 10.1 |
| `p not prime`, `q not prime` | $p$ hay $q$ là hợp số | 10.1 |
| `n does not equal p q` | $n \ne p \cdot q$ | 10.1 |
| `d e not congruent to 1` | $e \cdot d \bmod \lambda(n) \ne 1$ | 10.1 |
| `dmp1 not congruent to d` | $d_P \ne d \bmod (p - 1)$ | 10.1 |
| `dmq1 not congruent to d` | $d_Q \ne d \bmod (q - 1)$ | 10.1 |
| `iqmp not inverse of q` | $q_{Inv} \ne q^{-1} \bmod p$ | 10.1 |
| `bad decrypt`, `maybe wrong password` | Sai passphrase, padding của block cuối hỏng | 9.4 |
| `No supported data to decode.` | Sai passphrase mà padding vẫn hợp lệ, khoảng 1 trong 255 passphrase sai | 9.4 |
| `wrong signature length` | Chữ ký không dài đúng $k$ byte | 6.2, 11.1 |
| `invalid padding` | Chữ ký sai, khối mở ra bằng $e$ không bắt đầu bằng `00` | 5.3 |
| `Error reading signature file` | File chữ ký rỗng | 11.4 |
| `cannot load private key (wrong passphrase?)` | `sign.sh`: `openssl pkey` không đọc được khóa | 11.3 |
| `cannot write signature` | `sign.sh`: không ghi được file `-out` | 11.3 |
| `SIGNED BUT SELF-VERIFY FAILED` | `sign.sh`: OpenSSL ký ra chữ ký sai, ví dụ do khóa hỏng | 11.3 |

</div>

- Private key RSA gồm tám số, nhưng chỉ $p$, $q$ và $e$ là độc lập (mục 3).
- Mọi $d$ với $e \cdot d \equiv 1 \pmod{\lambda(n)}$ đều ký đúng. OpenSSL 3.0.2 chọn $d = e^{-1} \bmod \lambda(n)$ cho khóa hai thừa số từ 2048 bit (mục 2.4, 4).
- OpenSSL ký bằng CRT, kiểm kết quả bằng $e$, và che đầu vào của phép mũ bằng blinding (mục 5, 8).
- Lộ $p$, $d$, $d_P$, $\lambda(n)$ hay $\varphi(n)$ là lộ cả khóa. Dựng lại tám số tốn từ 0.16 tới 2 ms (mục 7).
- OpenSSL 3.0 ghi PEM dạng PKCS#8 làm mặc định, còn `pkey -outform DER` ghi PKCS#1 (mục 9.2, 9.3). PKCS#8 mã hóa dùng PBES2 với PBKDF2-HMAC-SHA256 2048 vòng và AES-256-CBC (mục 9).
- `openssl pkey -check` chỉ kiểm tám số có khớp nhau, không kiểm khóa có đủ mạnh (mục 10).
- Chữ ký là $k$ byte nhị phân. Lấy hex bằng `-out` rồi tự mã hóa, hay bằng `-hex -r` (mục 11).

## 14. Nguồn tham khảo

- K. Moriarty (Ed.), B. Kaliski, J. Jonsson, A. Rusch, RFC 8017, *PKCS #1: RSA Cryptography Specifications Version 2.2*, 2016, mục 3.1 và 3.2 về public key và private key, 4.1 về I2OSP, 5.2.1 về RSASP1, 8.2.1 về RSASSA-PKCS1-v1_5, phụ lục A.1.2 về RSAPrivateKey. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8017)
- B. Kaliski, RFC 5208, *Public-Key Cryptography Standards (PKCS) #8: Private-Key Information Syntax Specification Version 1.2*, 2008, mục 5 về PrivateKeyInfo và mục 6 về EncryptedPrivateKeyInfo. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5208)
- S. Turner, RFC 5958, *Asymmetric Key Packages*, 2010, mục 2 về OneAsymmetricKey và mục 3 về EncryptedPrivateKeyInfo. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5958)
- K. Moriarty (Ed.), B. Kaliski, A. Rusch, RFC 8018, *PKCS #5: Password-Based Cryptography Specification Version 2.1*, 2017, mục 5.2 về PBKDF2, 6.2 về PBES2, phụ lục A.2, A.4 và B.2.5. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8018)
- S. Josefsson, S. Leonard, RFC 7468, *Textual Encodings of PKIX, PKCS, and CMS Structures*, 2015, mục 2 về khung PEM, mục 10 và 11 về nhãn `PRIVATE KEY` và `ENCRYPTED PRIVATE KEY`. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7468)
- J. Linn, RFC 1421, *Privacy Enhancement for Internet Electronic Mail: Part I: Message Encryption and Authentication Procedures*, 1993, mục 4.6.1.1 về `Proc-Type` và 4.6.1.3 về `DEK-Info`. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1421)
- S. Josefsson, RFC 4648, *The Base16, Base32, and Base64 Data Encodings*, 2006, mục 4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4648)
- NIST, FIPS 186-4, *Digital Signature Standard (DSS)*, 2013, phụ lục B.3.1, B.3.6, C.3.1, C.9, F.1 và Bảng C.2. Bị thu hồi ngày 3/2/2024 và thay bằng FIPS 186-5. [doi.org](https://doi.org/10.6028/NIST.FIPS.186-4)
- NIST, FIPS 186-5, *Digital Signature Standard (DSS)*, 2023, phụ lục A.1 và Bảng B.1. [doi.org](https://doi.org/10.6028/NIST.FIPS.186-5)
- E. Barker và cộng sự, NIST SP 800-56B Rev. 2, *Recommendation for Pair-Wise Key Establishment Using Integer Factorization Cryptography*, 2019, mục 6.2.1 về khoảng giá trị của $d$, 6.3.1 về sinh khóa, phụ lục C.1 và C.2 về khôi phục $p$ và $q$. [doi.org](https://doi.org/10.6028/NIST.SP.800-56Br2)
- E. Barker, A. Roginsky, NIST SP 800-131A Rev. 2, *Transitioning the Use of Cryptographic Algorithms and Key Lengths*, 2019, mục 3, Table 2. [doi.org](https://doi.org/10.6028/NIST.SP.800-131Ar2)
- A. Menezes, P. van Oorschot, S. Vanstone, *Handbook of Applied Cryptography*, CRC Press, 1996: chương 4, Algorithm 4.24 và Fact 4.25 về Miller-Rabin; chương 8, Note 8.5 về $\lambda(n)$ và Note 8.8 về chọn số nguyên tố. [chương 4](https://cacr.uwaterloo.ca/hac/about/chap4.pdf), [chương 8](https://cacr.uwaterloo.ca/hac/about/chap8.pdf)
- R. Rivest, A. Shamir, L. Adleman, [*A Method for Obtaining Digital Signatures and Public-Key Cryptosystems*](https://people.csail.mit.edu/rivest/Rsapaper.pdf), Communications of the ACM 21(2), 1978, công thức (5) về cách chọn $d$.
- R. D. Carmichael, *Note on a new number theory function*, Bulletin of the American Mathematical Society 16(5), 1910, về hàm $\lambda$. [doi.org](https://doi.org/10.1090/S0002-9904-1910-01892-9)
- D. Boneh, R. DeMillo, R. Lipton, *On the Importance of Checking Cryptographic Protocols for Faults*, EUROCRYPT 1997, và bản tạp chí [*On the Importance of Eliminating Errors in Cryptographic Computations*](https://crypto.stanford.edu/~dabo/papers/faults.ps.gz), Journal of Cryptology 14(2), 101-119, 2001 ([doi.org](https://doi.org/10.1007/s001450010016)), về tấn công gây lỗi lên CRT. Cách của Lenstra dùng một chữ ký sai là bản memo ngày 28/9/1996, tham khảo [15] của bản tạp chí.
- P. Kocher, [*Timing Attacks on Implementations of Diffie-Hellman, RSA, DSS, and Other Systems*](https://paulkocher.com/doc/TimingAttacks.pdf), CRYPTO 1996, mục 2 về tấn công cơ bản, mục 7 về CRT và mục 10 về blinding.
- D. Brumley, D. Boneh, [*Remote Timing Attacks are Practical*](https://crypto.stanford.edu/~dabo/papers/ssl-timing.pdf), USENIX Security 2003.
- D. Boneh, [*Twenty Years of Attacks on the RSA Cryptosystem*](https://crypto.stanford.edu/~dabo/papers/RSA-survey.pdf), Notices of the AMS 46(2), 1999, Fact 1 về phân tích $n$ từ $d$, và mục 4.5 (định lý 9, 10) về lộ một phần bit của khóa.
- D. Coppersmith, *Finding a Small Root of a Bivariate Integer Equation; Factoring with High Bits Known*, EUROCRYPT 1996, LNCS 1070, 178-189 ([doi.org](https://doi.org/10.1007/3-540-68339-9_16)). Bản tạp chí: *Small Solutions to Polynomial Equations, and Low Exponent RSA Vulnerabilities*, Journal of Cryptology 10(4), 233-260, 1997, định lý 4 và 5 về phân tích $n$ khi biết $b/4$ bit cao hay bit thấp của $p$ ([doi.org](https://doi.org/10.1007/s001459900030)).
- D. Boneh, G. Durfee, Y. Frankel, *An Attack on RSA Given a Small Fraction of the Private Key Bits*, ASIACRYPT 1998, LNCS 1514, 25-34 ([doi.org](https://doi.org/10.1007/3-540-49649-1_3)). Kết quả dùng ở mục 7 được trích theo định lý 9 của bài tổng quan của Boneh (1999).
- N. Heninger, Z. Durumeric, E. Wustrow, J. A. Halderman, [*Mining Your Ps and Qs: Detection of Widespread Weak Keys in Network Devices*](https://factorable.net/weakkeys12.extended.pdf), USENIX Security 2012, phần tóm tắt và Table 2.
- M. Nemec, M. Sys, P. Svenda, D. Klinec, V. Matyas, [*The Return of Coppersmith's Attack: Practical Factorization of Widely Used RSA Moduli*](https://crocs.fi.muni.cz/_media/public/papers/nemec_roca_ccs17_preprint.pdf), ACM CCS 2017, phần tóm tắt. NIST NVD, [*CVE-2017-15361*](https://nvd.nist.gov/vuln/detail/CVE-2017-15361).
- Debian, [*DSA-1571-1 openssl: predictable random number generator*](https://lists.debian.org/debian-security-announce/2008/msg00152.html), 2008, và trang wiki [*SSLkeys*](https://wiki.debian.org/SSLkeys) về số chuỗi số ngẫu nhiên. NIST NVD, [*CVE-2008-0166*](https://nvd.nist.gov/vuln/detail/CVE-2008-0166).
- OpenSSL, [*Security Advisory 17 March 2003*](https://www.openssl.org/news/secadv/20030317.txt), về việc bật blinding mặc định.
- OpenSSL 3.0, man page [BN_generate_prime(3)](https://docs.openssl.org/3.0/man3/BN_generate_prime/), [RSA_check_key(3)](https://docs.openssl.org/3.0/man3/RSA_check_key/), [RSA_blinding_on(3)](https://docs.openssl.org/3.0/man3/RSA_blinding_on/), [openssl-dgst(1)](https://docs.openssl.org/3.0/man1/openssl-dgst/) và [openssl-pkcs8(1)](https://docs.openssl.org/3.0/man1/openssl-pkcs8/), xem tháng 12/2026. Mã nguồn tại tag [openssl-3.0.2](https://github.com/openssl/openssl/tree/openssl-3.0.2), 2022: `crypto/rsa/`, `crypto/bn/`, `crypto/evp/`, `crypto/pkcs12/`, `providers/implementations/`, `apps/` và `CHANGES.md`.
- glibc 2.35, mã nguồn tại tag [glibc-2.35](https://sourceware.org/git/?p=glibc.git;a=tree;hb=glibc-2.35), 2022: `nptl/pthread_create.c` và `nptl/allocatestack.c`.
- Ubuntu 22.04, man page [bash(1)](https://manpages.ubuntu.com/manpages/jammy/man1/bash.1.html), mục Command Substitution.
