# RSA public key

> Note này là nửa công khai của cặp khóa RSA. Nửa bí mật nằm ở [private-key.md](../private-key/private-key.md). Nên đọc sau [sha256.md](../../hash/sha/sha256/sha256.md), vì chữ ký RSA ký lên digest SHA-256 của dữ liệu, không ký lên chính dữ liệu. Note đi từ hai con số $(n, e)$, qua các lớp bọc trên đĩa (PEM, DER, SPKI), tới phép xác minh (verify) chữ ký và những gì bên nhận phải kiểm ở từng byte.
>
> Điều đáng ngạc nhiên nhất: cả khóa chỉ là hai số nguyên, và một trong hai số gần như giống nhau ở mọi khóa. Trong 73 khóa RSA của trust store Ubuntu, 72 khóa có $e = 65537$ (mục 4.4).
>
> Số đo lấy trên Ubuntu 22.04.5, kernel 6.8, OpenSSL 3.0.2 (gói `3.0.2-0ubuntu1.31`), curl 7.81.0, OpenSSH 8.9p1, ca-certificates 20261130ubuntu0.22.04.1 và CPU Intel Core Ultra 7 165H. Link tới mã nguồn OpenSSL trỏ vào tag `openssl-3.0.2`. Gói Ubuntu có thêm các bản vá bảo mật, nên số dòng in trong thông báo lỗi lệch so với tag: `rsa_ossl.c` lệch +98, `rsa_sp800_56b_check.c` lệch +5, `rsa_pk1.c` lệch +4, `rsa_sig.c` lệch -1. Các bản vá này không đổi quy tắc kiểm nào dùng trong note, trừ một chỗ ghi ở mục 4.3.

## 1. Ý chính cần nắm

> Public key RSA là hai số nguyên: modulus $n$ và số mũ $e$. Nó chỉ làm được một phép tính, $x^{e} \bmod n$. Bên xác minh dùng phép tính đó để mở chữ ký ra một khối byte $EM$. Từ dữ liệu nhận được, bên xác minh tự dựng một khối $EM'$, rồi so hai khối từng byte. Phần còn lại của file `.pem` chỉ là lớp bọc: tên thuật toán, các trường độ dài và base64.

- **Là gì**: cặp $(n, e)$. $n = p \cdot q$ là tích của hai số nguyên tố bí mật, còn $e$ là số mũ công khai, gần như luôn bằng 65537.
- **Để làm gì**: để bất kỳ ai cũng xác minh được chữ ký do chủ của private key tạo ra, mà không phải giữ bí mật nào. Public key không tạo được chữ ký.
- **Vì sao an toàn**: cách đã biết để tạo chữ ký là dùng số mũ bí mật $d$. Ai tính được $d$ từ $(n, e)$ thì cũng tìm được $p$ và $q$, nên việc này khó ngang việc phân tích $n$ ra thừa số nguyên tố (factoring). Kỷ lục phân tích hiện là một số 829 bit, còn khóa RSA trong trust store dài từ 2048 bit (mục 11).

$$
\underbrace{(n,\; e)}_{\text{public}}
\qquad\qquad
\underbrace{(n,\; d)}_{\text{private}}
\qquad\qquad
e \cdot d \equiv 1 \pmod{\lambda(n)}
$$

Xác minh chữ ký $s$ của dữ liệu $M$ là kiểm một đẳng thức, trong đó $\mathrm{encode}$ là cách đóng gói digest thành một khối $k$ byte, với $k$ là số byte của $n$ (mục 10.2):

$$
s^{e} \bmod n \;=\; EM' \;=\; \mathrm{encode}\big(\mathrm{SHA256}(M)\big)
$$

Vế trái tính từ chữ ký, vế phải tính từ dữ liệu. Cách đã biết để tạo một $s$ làm hai vế bằng nhau là dùng $d$ (mục 11).

## 2. Cặp khóa RSA

Cặp khóa RSA gồm public key $(n, e)$ và private key $(n, d)$. Hai khóa dùng chung $n$ và chỉ khác nhau ở số mũ. Cách sinh $p$, $q$ và $d$ có ở [private-key.md](../private-key/private-key.md) mục 2. Vì sao dùng $\lambda(n)$ thay cho $\varphi(n)$ có ở mục 4 của note đó. Ở đây chỉ cần quan hệ giữa các số:

$$
n = p \cdot q,
\qquad
\lambda(n) = \mathrm{lcm}(p - 1,\; q - 1),
\qquad
e \cdot d \equiv 1 \pmod{\lambda(n)}
$$

Với $p = 61$, $q = 53$ và $e = 17$, mọi bước tính được bằng tay:

<div align="center">

| Số | Giá trị | Cách tính | Công khai |
|:---|---:|:---|:---:|
| $p$, $q$ | 61, 53 | chọn hai số nguyên tố | không |
| $n$ | 3233 | $61 \cdot 53$ | có |
| $\lambda(n)$ | 780 | $\mathrm{lcm}(60, 52)$ | không |
| $e$ | 17 | chọn sao cho $\gcd(17, 780) = 1$ | có |
| $d$ | 413 | $17^{-1} \bmod 780$, bằng Euclid mở rộng | không |

</div>

Ký và xác minh là cùng một phép lũy thừa modulo (modular exponentiation), chỉ khác số mũ. Bên ký dùng $d$, bên xác minh dùng $e$:

$$
s = m^{d} \bmod n \quad (\text{ký})
\qquad\qquad
s^{e} \bmod n = m \quad (\text{xác minh})
$$

Chương trình dưới đây tính cả cặp khóa, ký $m = 65$, rồi xác minh ba lần: một lần đúng, một lần đổi $m$ và một lần đổi $s$.

<details>
<summary>Code</summary>

```cpp
// Toy RSA with p = 61, q = 53: key, one signature, its check and two forgeries
// that fail. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra toy.cpp -o toy && ./toy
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

// Extended Euclid on (lam, e); prints each row r, q, t where t * e == r mod lam.
static u64 mod_inverse(u64 e, u64 lam) {
    i64 r0 = (i64)lam, r1 = (i64)e;
    i64 t0 = 0, t1 = 1;
    std::printf("euclid: r = %lld, t = %lld\n", (long long)r0, (long long)t0);
    std::printf("euclid: r = %lld, t = %lld\n", (long long)r1, (long long)t1);
    while (r1 != 0) {
        i64 q = r0 / r1;
        i64 r2 = r0 - q * r1;
        i64 t2 = t0 - q * t1;
        std::printf("euclid: q = %lld, r = %lld, t = %lld\n", (long long)q, (long long)r2,
                    (long long)t2);
        r0 = r1;
        r1 = r2;
        t0 = t1;
        t1 = t2;
    }
    // r0 is gcd(e, lam) = 1 and t0 * e == 1 mod lam
    i64 d = t0 % (i64)lam;
    if (d < 0)
        d += (i64)lam;
    return (u64)d;
}

static u64 mod_pow(u64 base, u64 exp, u64 mod) {
    u64 result = 1;
    base %= mod;
    while (exp > 0) {
        if (exp & 1)
            result = result * base % mod;
        base = base * base % mod;
        exp >>= 1;
    }
    return result;
}

static void verify(const char* label, u64 s, u64 m, u64 e, u64 n) {
    u64 v = mod_pow(s, e, n);
    const char* verdict = v == m ? "valid" : "INVALID";
    std::printf("%s: s = %llu, s^e mod n = %llu, m = %llu -> %s\n", label,
                (unsigned long long)s, (unsigned long long)v, (unsigned long long)m, verdict);
}

int main() {
    const u64 p = 61, q = 53, e = 17;
    u64 n = p * q;
    u64 g = gcd(p - 1, q - 1);
    u64 lam = (p - 1) / g * (q - 1);
    std::printf("p = %llu, q = %llu\n", (unsigned long long)p, (unsigned long long)q);
    std::printf("n = p * q = %llu\n", (unsigned long long)n);
    std::printf("p - 1 = %llu, q - 1 = %llu, gcd = %llu\n", (unsigned long long)(p - 1),
                (unsigned long long)(q - 1), (unsigned long long)g);
    std::printf("lambda(n) = lcm(p - 1, q - 1) = %llu\n", (unsigned long long)lam);
    std::printf("e = %llu, gcd(e, lambda) = %llu\n", (unsigned long long)e,
                (unsigned long long)gcd(e, lam));
    u64 d = mod_inverse(e, lam);
    std::printf("d = e^-1 mod lambda = %llu\n", (unsigned long long)d);
    std::printf("e * d = %llu, e * d mod lambda = %llu\n", (unsigned long long)(e * d),
                (unsigned long long)(e * d % lam));
    std::printf("public key (n, e) = (%llu, %llu), private key (n, d) = (%llu, %llu)\n",
                (unsigned long long)n, (unsigned long long)e, (unsigned long long)n,
                (unsigned long long)d);

    const u64 m = 65;
    u64 s = mod_pow(m, d, n);
    std::printf("sign m = %llu: s = m^d mod n = %llu\n", (unsigned long long)m,
                (unsigned long long)s);
    verify("verify (m = 65, s)", s, m, e, n);
    verify("verify (m = 66, s)", s, 66, e, n);
    verify("verify (m = 65, s + 1)", s + 1, m, e, n);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra toy.cpp -o toy && ./toy
# -> p = 61, q = 53
# -> n = p * q = 3233
# -> p - 1 = 60, q - 1 = 52, gcd = 4
# -> lambda(n) = lcm(p - 1, q - 1) = 780
# -> e = 17, gcd(e, lambda) = 1
# -> euclid: r = 780, t = 0
# -> euclid: r = 17, t = 1
# -> euclid: q = 45, r = 15, t = -45
# -> euclid: q = 1, r = 2, t = 46
# -> euclid: q = 7, r = 1, t = -367
# -> euclid: q = 2, r = 0, t = 780
# -> d = e^-1 mod lambda = 413
# -> e * d = 7021, e * d mod lambda = 1
# -> public key (n, e) = (3233, 17), private key (n, d) = (3233, 413)
# -> sign m = 65: s = m^d mod n = 588
# -> verify (m = 65, s): s = 588, s^e mod n = 65, m = 65 -> valid
# -> verify (m = 66, s): s = 588, s^e mod n = 65, m = 66 -> INVALID
# -> verify (m = 65, s + 1): s = 589, s^e mod n = 2838, m = 65 -> INVALID
```

</details>

- Sáu dòng `euclid:` là các bước của thuật toán Euclid mở rộng trên cặp $(780, 17)$. Mỗi dòng giữ bất biến (invariant) $r \equiv t \cdot 17 \pmod{780}$. Dòng có $r = 1$ cho $t = -367$, nên $d = -367 + 780 = 413$.
- `s = 588` là chữ ký của $m = 65$. Bên xác minh chỉ dùng $(n, e) = (3233, 17)$ để tính $588^{17} \bmod 3233 = 65$, rồi so với $m$.
- Đổi $m$ thành 66 thì chữ ký cũ vẫn mở ra 65, khác 66, nên bị từ chối. Đổi $s$ thành 589 thì kết quả là 2838, khác 65.

Với số nhỏ như 3233, kẻ tấn công thử hết các $s$ là ra chữ ký hợp lệ cho mọi $m$. Với $n$ dài 2048 bit trở lên, tìm $s$ mà không có $d$ là bài toán ở mục 11. Bảng dưới tóm tắt ai giữ số nào:

<div align="center">

| Số | Bên ký | Bên xác minh |
|:---|:---:|:---:|
| $n$, $e$ | có | có |
| $d$ | có | không |
| $p$, $q$ | có, để ký nhanh hơn bằng CRT | không |
| Việc làm được | ký | xác minh |

</div>

> Bất đối xứng nằm ở đúng một số là $d$. Nhờ vậy một bên ký và vô số bên xác minh: public key chép ra bao nhiêu máy cũng không giúp ai ký được. Cách dùng $p$, $q$ để ký nhanh hơn có ở [private-key.md](../private-key/private-key.md) mục 5.

## 3. Vai trò của $n$ và $e$

$n$ quyết định độ dài khóa và độ dài chữ ký, còn $e$ quyết định chi phí xác minh. Trong phép $s^{e} \bmod n$, $e$ là số mũ và $n$ là số chia lấy dư. Thứ bị lũy thừa là chữ ký $s$, không phải khóa.

<div align="center">

| Số | Tên | Kích thước thường gặp | Vai trò trong $s^{e} \bmod n$ |
|:---|:---|:---|:---|
| $n$ | modulus | 2048 hoặc 4096 bit | số chia lấy dư |
| $e$ | public exponent | 17 bit (65537) | số mũ |

</div>

Độ dài khóa là số bit của $n$. RFC 8017 gọi số byte của $n$ là $k$ ([RFC 8017 mục 8.2.2](https://www.rfc-editor.org/rfc/rfc8017#section-8.2.2)): $k = 256$ với RSA-2048, $k = 512$ với RSA-4096. Chữ ký PKCS#1 v1.5 dài đúng $k$ byte, và khối $EM$ mở ra từ chữ ký cũng dài $k$ byte. Vì vậy hai phép kiểm đầu tiên khi xác minh là chữ ký dài đúng $k$ byte và nhỏ hơn $n$ (mục 10.1).

## 4. Số mũ $e$

Gần như mọi khóa RSA dùng $e = 65537$, vì ba lý do. Phép xác minh với số mũ này chỉ tốn 17 phép nhân. Số mũ này đủ lớn để tránh kiểu giả chữ ký nhắm vào $e = 3$. Và đó là số nhỏ nhất mà FIPS 186-5 cho phép.

### 4.1. Lũy thừa bằng square-and-multiply

Phép $x^{e} \bmod n$ không nhân $x$ với chính nó $e$ lần. Thuật toán square-and-multiply duyệt các bit của $e$ từ bit cao xuống ([HAC](https://cacr.uwaterloo.ca/hac/about/chap14.pdf), Algorithm 14.79, trang 615). HAC bắt đầu bằng $A = 1$, nên vòng đầu bình phương $1 \cdot 1$ rồi nhân $1 \cdot x$, hai phép hiển nhiên. Mục này dùng biến thể bắt đầu bằng $A = x$ ở bit cao nhất, bỏ vòng đó. Với mỗi bit tiếp theo, nó bình phương $A$, rồi nhân thêm với $x$ nếu bit đó bằng 1. Mọi phép đều lấy dư theo $n$. Số phép nhân vì vậy chỉ phụ thuộc vào số bit và số bit 1 của $e$:

$$
\mathrm{cost}(e) \;=\; \underbrace{\big(\mathrm{bits}(e) - 1\big)}_{\text{square}} \;+\; \underbrace{\big(\mathrm{ones}(e) - 1\big)}_{\text{multiply}}
$$

65537 có 17 bit nhưng chỉ có hai bit 1:

$$
65537 \;=\; 2^{16} + 1 \;=\; \mathtt{0x10001} \;=\; \mathtt{1\,0000\,0000\,0000\,0001}_2
\qquad\Longrightarrow\qquad
x^{65537} \;=\; x^{2^{16}} \cdot x
$$

Vậy $x^{65537}$ tốn 16 phép bình phương và 1 phép nhân, tổng 17 phép, không phải 65537 phép. Chương trình dưới đây chạy đúng thuật toán đó và đếm số phép cho $e = 3$, $e = 65537$, và cho các số mũ bí mật của một khóa RSA-4096: $d$ và hai số mũ CRT $d_P$, $d_Q$. Kết quả mỗi lần được so với `BN_mod_exp` của OpenSSL.

<details>
<summary>Code</summary>

```cpp
// Counts the squarings and multiplications of left-to-right binary
// exponentiation (HAC Algorithm 14.79) for e = 3, e = 65537 and the private
// exponents d, dP, dQ of an RSA-4096 key, and checks each result against
// BN_mod_exp. Make a key, build and run:
//   openssl genpkey -quiet -algorithm RSA -pkeyopt rsa_keygen_bits:4096 -out lab4096.key
//   g++ -std=c++17 -O2 -Wall -Wextra sqmul.cpp -o sqmul -lcrypto && ./sqmul lab4096.key
#include <cstdio>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

struct counts {
    int sqr = 0;
    int mul = 0;
};

// HAC 14.79 starting from A = g at the top bit, so the trivial 1 * 1 squaring
// and the 1 * g multiplication of step 1 are not performed.
static counts sq_mul(BIGNUM* r, const BIGNUM* g, const BIGNUM* x, const BIGNUM* m,
                     BN_CTX* ctx) {
    counts c;
    int bits = BN_num_bits(x);
    BN_copy(r, g);
    for (int i = bits - 2; i >= 0; i--) {
        BN_mod_sqr(r, r, m, ctx);
        c.sqr++;
        if (BN_is_bit_set(x, i)) {
            BN_mod_mul(r, r, g, m, ctx);
            c.mul++;
        }
    }
    return c;
}

static int ones(const BIGNUM* x) {
    int n = 0;
    for (int i = 0; i < BN_num_bits(x); i++)
        n += BN_is_bit_set(x, i);
    return n;
}

// Prints one exponent and returns its total operation count.
static int row(const char* name, const BIGNUM* x, const BIGNUM* m, BN_CTX* ctx) {
    BIGNUM* g = BN_new();
    BIGNUM* r = BN_new();
    BIGNUM* ref = BN_new();
    BN_rand_range(g, m);
    counts c = sq_mul(r, g, x, m, ctx);
    BN_mod_exp(ref, g, x, m, ctx);
    int bits = BN_num_bits(x);
    int w = ones(x);
    const char* sqr_ok = c.sqr == bits - 1 ? "yes" : "NO";
    const char* mul_ok = c.mul == w - 1 ? "yes" : "NO";
    const char* same = BN_cmp(r, ref) == 0 ? "yes" : "NO";
    std::printf("%-8s mod %4d bits: bits=%4d ones=%4d sqr=%4d mul=%4d total=%4d"
                " | sqr==bits-1 %s, mul==ones-1 %s, ==BN_mod_exp %s\n",
                name, BN_num_bits(m), bits, w, c.sqr, c.mul, c.sqr + c.mul, sqr_ok,
                mul_ok, same);
    BN_free(g);
    BN_free(r);
    BN_free(ref);
    return c.sqr + c.mul;
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s key.pem\n", argv[0]);
        return 1;
    }
    FILE* f = std::fopen(argv[1], "r");
    if (f == nullptr)
        return 1;
    EVP_PKEY* pkey = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    if (pkey == nullptr)
        return 1;

    BIGNUM *n = nullptr, *e = nullptr, *d = nullptr, *p = nullptr, *q = nullptr;
    BIGNUM *dp = nullptr, *dq = nullptr;
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_N, &n);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_E, &e);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_D, &d);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_FACTOR1, &p);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_FACTOR2, &q);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_EXPONENT1, &dp);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_EXPONENT2, &dq);
    if (dq == nullptr)
        return 1;

    BN_CTX* ctx = BN_CTX_new();
    BIGNUM* three = BN_new();
    BN_set_word(three, 3);
    char e_name[32];
    std::snprintf(e_name, sizeof e_name, "e=%lu", (unsigned long)BN_get_word(e));
    row("e=3", three, n, ctx);
    int t_e = row(e_name, e, n, ctx);
    int t_d = row("d", d, n, ctx);
    int t_dp = row("dP", dp, p, ctx);
    int t_dq = row("dQ", dq, q, ctx);

    // A multiplication modulo a b-bit number costs about (b/64)^2 word
    // multiplications, so a half-size operation counts as 1/4 of a full one.
    double half = (double)BN_num_bits(p) / BN_num_bits(n);
    double crt = (t_dp + t_dq) * half * half;
    std::printf("d / e operations: %d / %d = %.0f\n", t_d, t_e, (double)t_d / t_e);
    std::printf("CRT dP + dQ in full-size equivalents: (%d + %d) * %.2f^2 = %.0f\n",
                t_dp, t_dq, half, crt);
    std::printf("d / CRT: %.2f, CRT / e: %.0f\n", t_d / crt, crt / t_e);

    BN_free(three);
    BN_CTX_free(ctx);
    BN_free(n);
    BN_free(e);
    BN_free(d);
    BN_free(p);
    BN_free(q);
    BN_free(dp);
    BN_free(dq);
    EVP_PKEY_free(pkey);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
openssl genpkey -quiet -algorithm RSA -pkeyopt rsa_keygen_bits:4096 -out lab4096.key && g++ -std=c++17 -O2 -Wall -Wextra sqmul.cpp -o sqmul -lcrypto && ./sqmul lab4096.key
# -> e=3      mod 4096 bits: bits=   2 ones=   2 sqr=   1 mul=   1 total=   2 | sqr==bits-1 yes, mul==ones-1 yes, ==BN_mod_exp yes
# -> e=65537  mod 4096 bits: bits=  17 ones=   2 sqr=  16 mul=   1 total=  17 | sqr==bits-1 yes, mul==ones-1 yes, ==BN_mod_exp yes
# -> d        mod 4096 bits: bits=4095 ones=2024 sqr=4094 mul=2023 total=6117 | sqr==bits-1 yes, mul==ones-1 yes, ==BN_mod_exp yes
# -> dP       mod 2048 bits: bits=2045 ones= 994 sqr=2044 mul= 993 total=3037 | sqr==bits-1 yes, mul==ones-1 yes, ==BN_mod_exp yes
# -> dQ       mod 2048 bits: bits=2044 ones=1010 sqr=2043 mul=1009 total=3052 | sqr==bits-1 yes, mul==ones-1 yes, ==BN_mod_exp yes
# -> d / e operations: 6117 / 17 = 360
# -> CRT dP + dQ in full-size equivalents: (3037 + 3052) * 0.50^2 = 1522
# -> d / CRT: 4.02, CRT / e: 90
```

</details>

- `e=3` tốn 1 phép bình phương và 1 phép nhân. `e=65537` tốn 16 + 1 = 17 phép, đúng như công thức ở trên.
- `d` của khóa lab có 4095 bit, trong đó 2024 bit 1, gần một nửa như một số ngẫu nhiên. Nó tốn 6117 phép, gấp 360 lần $e = 65537$. $d$ có 4095 chứ không phải 4096 bit vì $d < \lambda(n) < n$, và số bit của $d$ đổi theo từng khóa.
- `dP` và `dQ` dài khoảng 2048 bit, lấy dư theo $p$ và $q$ dài 2048 bit. Dòng `CRT` quy đổi chúng ra phép nhân cỡ 4096 bit, với giả định một phép nhân trên số $b$ bit tốn khoảng $(b/64)^{2}$ phép nhân word. Nửa kích thước thì tốn $0.5^{2}$ lần, nên tổng là 1522 phép cỡ 4096 bit, vẫn gấp 90 lần phép công khai.

Note 14.81 của HAC đếm thuật toán gốc là $t + 1$ phép bình phương và $wt(e) - 1$ phép nhân, với $t + 1$ là số bit và $wt(e)$ là số bit 1 của $e$. Phép nhân $1 \cdot x$ không được đếm, còn phép bình phương $1 \cdot 1$ thì có. Cách đếm của mục này vì vậy ít hơn đúng một phép. OpenSSL chạy một biến thể khác, và mục 14 đo chi phí thật của nó.

### 4.2. Lý do chọn 65537

- **Rẻ.** Số mũ nào có 17 bit cũng tốn ít nhất 16 phép bình phương. 65537 chỉ thêm đúng một phép nhân, vì nó chỉ có hai bit 1.
- **Đủ lớn.** Với $e = 3$, một bộ xác minh parse lỏng (lenient) sẽ chấp nhận chữ ký giả (forged signature) làm ra không cần private key. Đó là tấn công của Bleichenbacher năm 2006, có lab ở mục 10.6. Bản tóm tắt của Hal Finney ghi rõ phạm vi: ["The attack is only good against keys with exponent of 3"](https://www.metzdowd.com/pipermail/cryptography/2006-August/011361.html).
- **Được chuẩn cho phép.** [RFC 8017 mục 3.1](https://www.rfc-editor.org/rfc/rfc8017#section-3.1) cho $e$ là số nguyên từ 3 tới $n - 1$, với $\gcd(e, \lambda(n)) = 1$. [FIPS 186-5](https://doi.org/10.6028/NIST.FIPS.186-5) mục 5.4 hẹp hơn: $e$ lẻ và $2^{16} < e < 2^{256}$. Số lẻ nhỏ nhất lớn hơn $2^{16} = 65536$ chính là 65537.
- **Là số nguyên tố.** 65537 là số Fermat $F_{4} = 2^{2^{4}} + 1$, số nguyên tố Fermat lớn nhất đã biết ([OEIS A019434](https://oeis.org/A019434)). Vì 65537 nguyên tố, điều kiện $\gcd(e, \lambda(n)) = 1$ đúng khi và chỉ khi 65537 không chia hết $p - 1$ và $q - 1$. OpenSSL đặt tên hằng này là `RSA_F4` ([rsa.h dòng 40](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/rsa.h#L40)).

> Hệ quả: $e$ không phân biệt các khóa với nhau. Hai khóa RSA khác nhau ở $n$. Muốn biết hai file có phải cùng một khóa không thì so fingerprint (mục 13), không so $e$.

### 4.3. Kiểm tra $e$ và $n$ trong OpenSSL

OpenSSL không kiểm giá trị của $e$ và $n$ lúc đọc khóa. `rsa_pub_decode` chỉ parse hai số rồi gán vào khóa ([rsa_ameth.c dòng 73-87](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ameth.c#L73-L87)). Các quy tắc chỉ chạy ở hai chỗ: khi dùng khóa để xác minh chữ ký, và khi gọi riêng bộ kiểm `EVP_PKEY_public_check` (lệnh `openssl pkey -pubcheck`). Hai chỗ dùng hai bộ quy tắc khác nhau:

<div align="center">

| Lúc | Quy tắc | Lỗi khi vi phạm |
|:---|:---|:---|
| Đọc khóa | không kiểm giá trị | - |
| Xác minh | $n$ dài tối đa 16384 bit | `modulus too large` |
| Xác minh | $e < n$ | `bad e value` |
| Xác minh | $n$ dài hơn 3072 bit thì $e$ dài tối đa 64 bit | `bad e value` |
| Xác minh | $n$ lẻ, do phép nhân Montgomery (Montgomery multiplication) cần | `no inverse` |
| `-pubcheck` | $n$ dài tối đa 16384 bit, chỉ có ở bản vá CVE-2023-6237 của Ubuntu | `modulus too large` |
| `-pubcheck` | $n$ lẻ | `invalid modulus` |
| `-pubcheck` | $e$ lẻ và $e > 1$ | `pub exponent out of range` |
| `-pubcheck` | $n$ không có ước nhỏ hơn 752 | `invalid modulus` |
| `-pubcheck` | $n$ là hợp số và không phải lũy thừa của một số nguyên tố, khi $n$ từ 512 bit | `invalid modulus` |

</div>

- Ba quy tắc đầu của bước xác minh nằm ở đầu `rsa_ossl_public_decrypt`, trước mọi phép tính ([rsa_ossl.c dòng 520-536](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L520-L536)). Ba hằng số 16384, 3072 và 64 nằm ở [rsa.h dòng 35-54](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/rsa.h#L35-L54).
- Không có dòng nào kiểm riêng "$n$ lẻ" lúc xác minh. Lỗi đến từ phép nhân Montgomery, cách OpenSSL nhân modulo $n$ trong phép lũy thừa. Với $w$ là số word 64 bit của $n$ và $R = 2^{64 w}$, phép này tính $a b R^{-1} \bmod n$ thay cho $a b \bmod n$. Nó thay phép chia cho $n$ bằng phép chia cho $R$, tức phép dịch bit, nhưng cần $\gcd(R, n) = 1$, tức $n$ lẻ ([HAC](https://cacr.uwaterloo.ca/hac/about/chap14.pdf) mục 14.3.2, Algorithm 14.36). Khi dựng ngữ cảnh (context), `BN_MONT_CTX_set` tính nghịch đảo của $2^{64}$ theo modulo $n \bmod 2^{64}$ để suy ra $n' = -n^{-1} \bmod 2^{64}$ ([bn_mont.c dòng 341-352](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_mont.c#L341-L352)). Với $n$ chẵn, hai số này cùng chẵn, nghịch đảo không tồn tại, và lỗi là `no inverse`.
- Các quy tắc của `-pubcheck` nằm ở `ossl_rsa_sp800_56b_check_public` ([rsa_sp800_56b_check.c dòng 281-341](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_check.c#L281-L341)). Bản build thường chỉ đòi $e$ lẻ và lớn hơn 1. Khoảng $2^{16} < e < 2^{256}$ của FIPS 186-5 chỉ áp dụng khi build FIPS module ([dòng 225-236](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_check.c#L225-L236)).
- Quy tắc ước nhỏ lấy $\gcd$ của $n$ với tích các số nguyên tố từ 3 tới 751 ([dòng 321-325](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_check.c#L321-L325), [bn_prime.c dòng 38-68](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L38-L68)). Quy tắc cuối chạy Miller-Rabin bản mở rộng của FIPS 186-4 phụ lục C.3.2. Bản này báo $n$ là số nguyên tố, hợp số có tìm ra ước, hay hợp số không phải lũy thừa của một số nguyên tố ([bn_prime.c dòng 322-335](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L322-L335)). Với $n$ từ 512 bit, chỉ kết quả cuối mới qua ([rsa_sp800_56b_check.c dòng 327-338](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_check.c#L327-L338)).

Lab dưới đây và nhiều lab sau dùng chung một ví dụ thật. ISRG Root X1 là root RSA-4096 của Let's Encrypt, có trong trust store của Ubuntu. Public key của nó được chép ở `example/isrg-root-x1.pem`. R11 là một certificate trung gian do ISRG Root X1 ký, chép ở `example/lets-encrypt-r11.pem`. Phần được ký của một certificate là tbsCertificate, xem cấu trúc ở [certificate.md](../../../network/application/tls/certificate/certificate.md) mục 2. Mục 10.3 cho thấy cách cắt phần này ra.

Script dưới đây dựng mười một khóa, đều có $n$ 4096 bit trừ một khóa 3072 bit. Khóa đầu là chính ISRG Root X1, xác minh với chữ ký thật của nó trên tbsCertificate của R11. Ba khóa có private key, sinh bằng `genpkey`, và mỗi khóa tự ký tbsCertificate đó. Bảy khóa còn lại chỉ có public key và dùng chữ ký thật của R11. Bốn trong số đó sửa khóa ISRG Root X1: $e = 1$, $e = 65536$, $e = n + 2$, và $n + 1$ (chẵn). Ba khóa sau giữ $e = 65537$ với $n$ mới: một số nguyên tố, một bội của 3, và bình phương của một số nguyên tố. Khóa chỉ có public key là một SPKI ghép từ $n$ và $e$ bằng `openssl asn1parse -genconf` (cấu trúc SPKI ở mục 8). Mỗi khóa đi qua ba bước: đọc khóa, `-pubcheck` và xác minh. Lỗi `invalid padding` ở bước xác minh nghĩa là $s^{e} \bmod n$ không có dạng `00 01 ff ...` của mục 10.2.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Loads, pubchecks and verifies RSA public keys with unusual e and n, and shows which OpenSSL check fires.
# Run: bash echeck.sh   (needs example/ in the current directory; generates three RSA keys and two primes)
pem=example/isrg-root-x1.pem
# Real data: R11's tbsCertificate (at offset 4) and its 512-byte signature by ISRG Root X1
openssl x509 -in example/lets-encrypt-r11.pem -outform DER -out r11.der
openssl asn1parse -inform DER -in r11.der -strparse 4 -noout -out r11_tbs.der
openssl asn1parse -inform DER -in r11.der | tail -1 | cut -c1-40 | sed 's/ *$//'
echo "r11.der: $(stat -c %s r11.der) bytes = 773 + 4 + 513 = $((773 + 4 + 513)); signature = last 512 bytes"
tail -c 512 r11.der > r11_sig.bin
echo "first byte of r11_sig.bin: $(head -c 1 r11_sig.bin | od -An -tx1 | tr -d ' ')"
n=$(openssl rsa -pubin -in $pem -noout -modulus | cut -d= -f2)
plus() { echo "${n:0:-8}$(printf %08X $((16#${n: -8} + $1)))"; }   # n + small k

# Public key DER built by OpenSSL's ASN.1 generator from n and e in hex
build() {
    printf '%s\n' 'asn1=SEQUENCE:spki' '[spki]' 'alg=SEQUENCE:alg' 'key=BITWRAP,SEQUENCE:rsa' \
        '[alg]' 'oid=OID:rsaEncryption' 'par=NULL' '[rsa]' "n=INTEGER:0x$2" "e=INTEGER:0x$3" > $1.cnf
    openssl asn1parse -genconf $1.cnf -noout -out $1.der
}
# Key pair with a given size and e, plus a real signature over r11_tbs.der
pair() {
    openssl genpkey -quiet -algorithm RSA -pkeyopt rsa_keygen_bits:$2 -pkeyopt rsa_keygen_pubexp:$3 -out $1.key
    openssl pkey -in $1.key -pubout -outform DER -out $1.der
    openssl dgst -sha256 -sign $1.key -out $1.sig r11_tbs.der
}
# Runs an openssl command; prints exit code, its status line and its first error as function:reason:file:line
run() {
    "$@" > run.out 2>&1
    local rc=$? st err
    st=$(grep -v ':error:' run.out | grep -v '^Detailed' | head -1)
    err=$(grep -m1 ':error:' run.out | cut -d: -f5-8 | sed 's|\.\./||')
    echo "exit $rc${st:+, $st}${err:+, $err}"
}
check() {   # name, signature file, description
    echo "== $1: $3"
    echo "   load:     $(run openssl pkey -pubin -inform DER -in $1.der -noout)"
    echo "   pubcheck: $(run openssl pkey -pubin -inform DER -in $1.der -pubcheck -noout)"
    echo "   verify:   $(run openssl dgst -sha256 -keyform DER -verify $1.der -signature $2 r11_tbs.der)"
}

pair e3 4096 3
pair e64 4096 18446744073709551617
pair e64s 3072 18446744073709551617
openssl pkey -pubin -in $pem -outform DER -out root.der
echo "last 8 hex digits: n ${n: -8}, n + 1 $(plus 1 | tail -c 9), n + 2 $(plus 2 | tail -c 9)"
echo "signature sizes: e3 $(stat -c %s e3.sig), e64 $(stat -c %s e64.sig), e64s $(stat -c %s e64s.sig) bytes"
build e1 $n 01
build e65536 $n 010000
build neven $(plus 1) 010001
build ebig $n $(plus 2)
check e3 e3.sig "e = 3, own signature"
check root r11_sig.bin "ISRG Root X1, e = 65537, R11 signature"
check e64 e64.sig "e = 2^64+1, own signature"
check e64s e64s.sig "e = 2^64+1, 3072-bit n, own signature"
check e1 r11_sig.bin "ISRG n, e = 1, R11 signature"
check e65536 r11_sig.bin "ISRG n, e = 65536, R11 signature"
check neven r11_sig.bin "ISRG n + 1 (even), e = 65537, R11 signature"
check ebig r11_sig.bin "ISRG n, e = n + 2, R11 signature"

# Moduli that break the last two rules: a prime, a multiple of 3, the square of a prime
np=$(openssl prime -generate -bits 4096 -hex)
m=4${n:1}   # ISRG n with its top hex digit A replaced by 4: still odd, and 3 * m stays below 2^4096
n3=$(echo "obase=16; ibase=16; 3 * $m" | BC_LINE_LENGTH=0 bc)
p=$(openssl prime -generate -bits 2048 -hex)
n2=$(echo "obase=16; ibase=16; $p * $p" | BC_LINE_LENGTH=0 bc)
build nprime $np 010001
build nthree $n3 010001
build nsquare $n2 010001
bits() { openssl pkey -pubin -inform DER -in $1.der -noout -text | sed -n '1s/[^0-9]//gp'; }
echo "nprime:  n $(bits nprime) bits, $(openssl prime -hex $np | sed 's/.* is/is/')"
echo "nthree:  n $(bits nthree) bits, n mod 3 = $(echo "ibase=16; $n3 % 3" | bc)"
echo "nsquare: n $(bits nsquare) bits, n = p * p, p $((${#p} * 4)) bits"
check nprime r11_sig.bin "n = a 4096-bit prime, e = 65537, R11 signature"
check nthree r11_sig.bin "n = 3 * m, e = 65537, R11 signature"
check nsquare r11_sig.bin "n = p^2, e = 65537, R11 signature"
```

</details>

<details>
<summary>Output</summary>

```bash
bash echeck.sh
# ->   773:d=1  hl=4 l= 513 prim: BIT STRING
# -> r11.der: 1290 bytes = 773 + 4 + 513 = 1290; signature = last 512 bytes
# -> first byte of r11_sig.bin: 4e
# -> last 8 hex digits: n F533434F, n + 1 F5334350, n + 2 F5334351
# -> signature sizes: e3 512, e64 512, e64s 384 bytes
# -> == e3: e = 3, own signature
# ->    load:     exit 0
# ->    pubcheck: exit 0, Key is valid
# ->    verify:   exit 0, Verified OK
# -> == root: ISRG Root X1, e = 65537, R11 signature
# ->    load:     exit 0
# ->    pubcheck: exit 0, Key is valid
# ->    verify:   exit 0, Verified OK
# -> == e64: e = 2^64+1, own signature
# ->    load:     exit 0
# ->    pubcheck: exit 0, Key is valid
# ->    verify:   exit 1, Verification failure, rsa_ossl_public_decrypt:bad e value:crypto/rsa/rsa_ossl.c:631
# -> == e64s: e = 2^64+1, 3072-bit n, own signature
# ->    load:     exit 0
# ->    pubcheck: exit 0, Key is valid
# ->    verify:   exit 0, Verified OK
# -> == e1: ISRG n, e = 1, R11 signature
# ->    load:     exit 0
# ->    pubcheck: exit 1, Key is invalid, ossl_rsa_sp800_56b_check_public:pub exponent out of range:crypto/rsa/rsa_sp800_56b_check.c:313
# ->    verify:   exit 1, Verification failure, RSA_padding_check_PKCS1_type_1:invalid padding:crypto/rsa/rsa_pk1.c:79
# -> == e65536: ISRG n, e = 65536, R11 signature
# ->    load:     exit 0
# ->    pubcheck: exit 1, Key is invalid, ossl_rsa_sp800_56b_check_public:pub exponent out of range:crypto/rsa/rsa_sp800_56b_check.c:313
# ->    verify:   exit 1, Verification failure, RSA_padding_check_PKCS1_type_1:invalid padding:crypto/rsa/rsa_pk1.c:79
# -> == neven: ISRG n + 1 (even), e = 65537, R11 signature
# ->    load:     exit 0
# ->    pubcheck: exit 1, Key is invalid, ossl_rsa_sp800_56b_check_public:invalid modulus:crypto/rsa/rsa_sp800_56b_check.c:308
# ->    verify:   exit 1, Verification failure, BN_mod_inverse:no inverse:crypto/bn/bn_gcd.c:530
# -> == ebig: ISRG n, e = n + 2, R11 signature
# ->    load:     exit 0
# ->    pubcheck: exit 0, Key is valid
# ->    verify:   exit 1, Verification failure, rsa_ossl_public_decrypt:bad e value:crypto/rsa/rsa_ossl.c:624
# -> nprime:  n 4096 bits, is prime
# -> nthree:  n 4096 bits, n mod 3 = 0
# -> nsquare: n 4096 bits, n = p * p, p 2048 bits
# -> == nprime: n = a 4096-bit prime, e = 65537, R11 signature
# ->    load:     exit 0
# ->    pubcheck: exit 1, Key is invalid, ossl_rsa_sp800_56b_check_public:invalid modulus:crypto/rsa/rsa_sp800_56b_check.c:341
# ->    verify:   exit 1, Verification failure, RSA_padding_check_PKCS1_type_1:invalid padding:crypto/rsa/rsa_pk1.c:79
# -> == nthree: n = 3 * m, e = 65537, R11 signature
# ->    load:     exit 0
# ->    pubcheck: exit 1, Key is invalid, ossl_rsa_sp800_56b_check_public:invalid modulus:crypto/rsa/rsa_sp800_56b_check.c:328
# ->    verify:   exit 1, Verification failure, RSA_padding_check_PKCS1_type_1:invalid padding:crypto/rsa/rsa_pk1.c:79
# -> == nsquare: n = p^2, e = 65537, R11 signature
# ->    load:     exit 0
# ->    pubcheck: exit 1, Key is invalid, ossl_rsa_sp800_56b_check_public:invalid modulus:crypto/rsa/rsa_sp800_56b_check.c:341
# ->    verify:   exit 1, Verification failure, RSA_padding_check_PKCS1_type_1:invalid padding:crypto/rsa/rsa_pk1.c:79
```

</details>

- **Đọc khóa:** cả mười một khóa đều đọc được (`load: exit 0`).
- **$e = 3$ và ISRG Root X1:** qua cả ba bước. OpenSSL không có quy tắc nào chặn $e = 3$ với $n$ 4096 bit.
- **$e = 2^{64} + 1$ với $n$ 4096 bit:** `genpkey` sinh được khóa và ký được. Nhưng khi xác minh, quy tắc "$n$ dài hơn 3072 bit thì $e$ tối đa 64 bit" chặn ngay, vì $e$ có 65 bit. Dòng lỗi in `rsa_ossl.c:631`, tức dòng 533 ở tag. Cùng $e$ đó với $n$ đúng 3072 bit thì xác minh được, vì điều kiện là "dài hơn 3072 bit".
- **$e = 1$:** `-pubcheck` từ chối. Bước xác minh không có quy tắc nào chặn $e = 1$, nên nó tính $s^{1} \bmod n = s$. Kết quả chính là chữ ký, có byte đầu `4e` thay vì `00`, nên hỏng ở bước kiểm padding (`invalid padding`, mục 10.4).
- **$e = 65536$ (chẵn):** `-pubcheck` từ chối vì $e$ chẵn. Bước xác minh không xét $e$ chẵn, và cũng hỏng ở bước kiểm padding.
- **$n$ chẵn:** `-pubcheck` từ chối ở quy tắc $n$ lẻ. Bước xác minh hỏng ở `BN_mod_inverse: no inverse`, trước phép lũy thừa.
- **$e = n + 2$:** `-pubcheck` báo `Key is valid`, vì bộ kiểm này không so $e$ với $n$. Bước xác minh chặn bằng quy tắc $e < n$: dòng lỗi in `rsa_ossl.c:624`, tức dòng 526 ở tag.
- **$n$ nguyên tố, $n = 3m$ và $n = p^{2}$:** cả ba $n$ lẻ, dài 4096 bit, với $e = 65537$, nên qua hai quy tắc đầu của `-pubcheck`. $n = 3m$ trượt ở quy tắc ước nhỏ, vì $\gcd(n, 3 \cdot 5 \cdots 751) = 3$. $n$ nguyên tố trượt ở Miller-Rabin, vì nó không phải hợp số. $n = p^{2}$ là hợp số nhưng là lũy thừa của một số nguyên tố. Bước $\gcd(x - 1, n)$ của Miller-Rabin bản mở rộng tìm ra ước $p$ ([bn_prime.c dòng 426-444](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_prime.c#L426-L444)), nên khóa này cũng bị từ chối. Bước xác minh không xét các tính chất đó, nên cả ba khóa chỉ hỏng ở bước kiểm padding.
- **Số dòng của `rsa_sp800_56b_check.c`.** Output in số dòng của bản Ubuntu, khớp bố cục của OpenSSL 3.0.13. Khối `modulus too large` của bản vá đẩy các dòng sau xuống 5 dòng, và từ lời gọi Miller-Rabin trở đi là 6 dòng. Vì vậy dòng 308, 313, 328 và 341 trong Output là dòng [303](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_check.c#L302-L305), [308](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_check.c#L306-L310), [323](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_check.c#L321-L325) và [335](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sp800_56b_check.c#L327-L338) ở tag.

> `-pubcheck` báo `Key is valid` cho hai khóa mà chính OpenSSL từ chối lúc xác minh: $e = 2^{64} + 1$ với $n$ 4096 bit, và $e = n + 2$. Nó cũng nhận $e = 3$. Bên nhận khóa từ bên ngoài nên tự đặt quy tắc cho $e$, ví dụ chỉ nhận 65537.

Quy tắc giới hạn 16384 bit cần một khóa lớn hơn. Script dưới đây ghép $n$ của ISRG Root X1 năm lần thành một số 20480 bit, giữ $e = 65537$, rồi xác minh với hai chữ ký: một chữ ký dài đúng $k = 2560$ byte và một chữ ký 512 byte.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Builds a public key whose n has more than 16384 bits and shows which OpenSSL check rejects it.
# Run: bash bign.sh   (needs example/ in the current directory)
n=$(openssl rsa -pubin -in example/isrg-root-x1.pem -noout -modulus | cut -d= -f2)
big=$n$n$n$n$n
printf '%s\n' 'asn1=SEQUENCE:spki' '[spki]' 'alg=SEQUENCE:alg' 'key=BITWRAP,SEQUENCE:rsa' \
    '[alg]' 'oid=OID:rsaEncryption' 'par=NULL' '[rsa]' "n=INTEGER:0x$big" 'e=INTEGER:0x010001' > nbig.cnf
openssl asn1parse -genconf nbig.cnf -noout -out nbig.der
echo "n = ISRG n written 5 times: ${#big} hex digits = $((${#big} / 2)) bytes, top digit ${big:0:1}"
openssl pkey -pubin -inform DER -in nbig.der -noout -text | head -1
# Signed data: R11's tbsCertificate; signatures of k = 2560 bytes and of 512 bytes
openssl x509 -in example/lets-encrypt-r11.pem -outform DER -out r11.der
openssl asn1parse -inform DER -in r11.der -strparse 4 -noout -out r11_tbs.der
tail -c 512 r11.der > r11_sig.bin
{ head -c $((${#big} / 2 - 512)) /dev/zero; cat r11_sig.bin; } > nbig.sig
echo "nbig.sig: $(stat -c %s nbig.sig) bytes, r11_sig.bin: $(stat -c %s r11_sig.bin) bytes"

run() {
    "$@" > run.out 2>&1
    local rc=$? st err
    st=$(grep -v ':error:' run.out | grep -v '^Detailed' | head -1)
    err=$(grep -m1 ':error:' run.out | cut -d: -f5-8 | sed 's|\.\./||')
    echo "exit $rc${st:+, $st}${err:+, $err}"
}
echo "load:          $(run openssl pkey -pubin -inform DER -in nbig.der -noout)"
echo "pubcheck:      $(run openssl pkey -pubin -inform DER -in nbig.der -pubcheck -noout)"
echo "verify 2560 B: $(run openssl dgst -sha256 -keyform DER -verify nbig.der -signature nbig.sig r11_tbs.der)"
echo "verify 512 B:  $(run openssl dgst -sha256 -keyform DER -verify nbig.der -signature r11_sig.bin r11_tbs.der)"
```

</details>

<details>
<summary>Output</summary>

```bash
bash bign.sh
# -> n = ISRG n written 5 times: 5120 hex digits = 2560 bytes, top digit A
# -> Public-Key: (20480 bit)
# -> nbig.sig: 2560 bytes, r11_sig.bin: 512 bytes
# -> load:          exit 0
# -> pubcheck:      exit 1, Key is invalid, ossl_rsa_sp800_56b_check_public:modulus too large:crypto/rsa/rsa_sp800_56b_check.c:293
# -> verify 2560 B: exit 1, Verification failure, rsa_ossl_public_decrypt:modulus too large:crypto/rsa/rsa_ossl.c:619
# -> verify 512 B:  exit 1, Verification failure, ossl_rsa_verify:wrong signature length:crypto/rsa/rsa_sign.c:340
```

</details>

- Khóa 20480 bit vẫn đọc được, vì lúc đọc không có kiểm tra kích thước.
- Chữ ký 2560 byte qua bước kiểm độ dài, rồi bị chặn ở quy tắc đầu tiên: $20480 > 16384$, nên `modulus too large`.
- Chữ ký 512 byte bị chặn sớm hơn, ở bước kiểm độ dài chữ ký của `ossl_rsa_verify` ([rsa_sign.c dòng 339-342](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sign.c#L339-L342)). Bước này chạy trước `rsa_ossl_public_decrypt` (mục 10.4).
- `-pubcheck` báo `modulus too large`. Kiểm tra này không có ở tag `openssl-3.0.2`. Nó đến từ bản vá CVE-2023-6237 mà Ubuntu đưa vào gói ([commit 18c0249](https://github.com/openssl/openssl/commit/18c02492138d1eb8b6548cb26e7b625fb2414a2a), có trong OpenSSL 3.0.13). CHANGES.md của 3.0.13 ghi lý do: Miller-Rabin trên một $n$ nguyên tố quá lớn chạy rất lâu, nên khóa dài hơn 16384 bit nay bị từ chối ngay ([CHANGES.md dòng 53-73](https://github.com/openssl/openssl/blob/openssl-3.0.13/CHANGES.md?plain=1#L53-L73), [rsa_sp800_56b_check.c dòng 291-295](https://github.com/openssl/openssl/blob/openssl-3.0.13/crypto/rsa/rsa_sp800_56b_check.c#L291-L295)). Đây là chỗ duy nhất trong note mà bản vá đổi kết quả.

### 4.4. $e$ trong trust store

Trust store là tập chứng chỉ gốc mà hệ điều hành tin, xem [certificate.md](../../../network/application/tls/certificate/certificate.md) mục 9. Chương trình dưới đây đọc mọi chứng chỉ trong trust store của Ubuntu và đếm public key theo loại, theo độ dài $n$ và theo $e$.

<details>
<summary>Code</summary>

```cpp
// Read every certificate of a PEM bundle (the system trust store) and count
// the public keys by type, RSA modulus size, RSA exponent e and EC curve,
// and name the organization of every RSA key whose e is not 65537.
// Also count the RSA-4096 keys whose base64 SPKI starts with the 44-character
// prefix shared by RSA-4096 keys with e = 65537. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra trust_scan.cpp -o trust_scan -lcrypto
//   ./trust_scan /etc/ssl/certs/ca-certificates.crt
#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <cstdio>
#include <map>
#include <string>

static const std::string prefix_44 = "MIICIjANBgkqhkiG9w0BAQEFAAOCAg8AMIICCgKCAgEA";

int main(int argc, char **argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s bundle.pem\n", argv[0]);
        return 1;
    }
    BIO *in = BIO_new_file(argv[1], "r");
    if (in == nullptr) {
        std::fprintf(stderr, "cannot open %s\n", argv[1]);
        return 1;
    }
    int total = 0;
    int rsa4096 = 0;
    int with_prefix = 0;
    std::map<std::string, int> by_type;
    std::map<int, int> rsa_bits;
    std::map<std::string, int> rsa_e;
    std::map<std::string, int> ec_curve;

    X509 *cert;
    while ((cert = PEM_read_bio_X509(in, nullptr, nullptr, nullptr)) != nullptr) {
        total++;
        EVP_PKEY *key = X509_get0_pubkey(cert);
        int id = EVP_PKEY_get_base_id(key);
        if (id == EVP_PKEY_RSA) {
            by_type["RSA"]++;
            int bits = EVP_PKEY_get_bits(key);
            rsa_bits[bits]++;
            BIGNUM *e = nullptr;
            EVP_PKEY_get_bn_param(key, OSSL_PKEY_PARAM_RSA_E, &e);
            char *e_dec = BN_bn2dec(e);
            rsa_e[e_dec]++;
            if (!BN_is_word(e, 65537)) {
                char org[128] = "";
                X509_NAME_get_text_by_NID(X509_get_subject_name(cert),
                                          NID_organizationName, org, sizeof(org));
                std::printf("rsa_e_not_65537 e %s bits %d subject_O %s\n", e_dec, bits, org);
            }
            OPENSSL_free(e_dec);
            BN_free(e);
            if (bits == 4096) {
                rsa4096++;
                unsigned char *der = nullptr;
                i2d_PUBKEY(key, &der);
                unsigned char b64[45];
                EVP_EncodeBlock(b64, der, 33);
                if (prefix_44 == reinterpret_cast<char *>(b64))
                    with_prefix++;
                OPENSSL_free(der);
            }
        } else if (id == EVP_PKEY_EC) {
            by_type["EC"]++;
            char curve[64];
            size_t len = 0;
            EVP_PKEY_get_utf8_string_param(key, OSSL_PKEY_PARAM_GROUP_NAME,
                                           curve, sizeof(curve), &len);
            ec_curve[curve]++;
        } else {
            by_type[OBJ_nid2sn(id)]++;
        }
        X509_free(cert);
    }
    ERR_clear_error();
    BIO_free(in);

    std::printf("certificates %d\n", total);
    for (const auto &[name, count] : by_type)
        std::printf("type %s %d\n", name.c_str(), count);
    for (const auto &[bits, count] : rsa_bits)
        std::printf("rsa_bits %d %d\n", bits, count);
    for (const auto &[e, count] : rsa_e)
        std::printf("rsa_e %s %d\n", e.c_str(), count);
    for (const auto &[curve, count] : ec_curve)
        std::printf("ec_curve %s %d\n", curve.c_str(), count);
    std::printf("rsa4096 %d with_prefix %s %d\n", rsa4096, prefix_44.c_str(), with_prefix);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
dpkg-query -W -f '${Package} ${Version}\n' ca-certificates
# -> ca-certificates 20261130ubuntu0.22.04.1
grep -c "BEGIN CERTIFICATE" /etc/ssl/certs/ca-certificates.crt
# -> 112
g++ -std=c++17 -O2 -Wall -Wextra trust_scan.cpp -o trust_scan -lcrypto && ./trust_scan /etc/ssl/certs/ca-certificates.crt
# -> rsa_e_not_65537 e 43147 bits 2048 subject_O NetLock Kft.
# -> certificates 112
# -> type EC 39
# -> type RSA 73
# -> rsa_bits 2048 19
# -> rsa_bits 4096 54
# -> rsa_e 43147 1
# -> rsa_e 65537 72
# -> ec_curve prime256v1 3
# -> ec_curve secp384r1 35
# -> ec_curve secp521r1 1
# -> rsa4096 54 with_prefix MIICIjANBgkqhkiG9w0BAQEFAAOCAg8AMIICCgKCAgEA 54
```

</details>

- Trust store có 112 chứng chỉ: 73 khóa RSA và 39 khóa EC.
- 73 khóa RSA chỉ có hai cỡ: 19 khóa 2048 bit và 54 khóa 4096 bit.
- 72 khóa RSA dùng $e = 65537$. Khóa còn lại, của NetLock Kft., dùng $e = 43147$. Số này lẻ và lớn hơn 3, nên hợp lệ theo RFC 8017, nhưng nhỏ hơn $2^{16} = 65536$, nên không đạt quy tắc của FIPS 186-5.
- Cả 54 khóa RSA-4096 có SPKI mã hóa base64 bắt đầu bằng cùng 44 ký tự. Mục 6.1 giải thích vì sao.

## 5. Công dụng của public key

Public key dùng để xác minh chữ ký, và trong các giao thức cũ còn dùng để mã hóa. Hai việc dùng chung phép $x^{e} \bmod n$, nhưng đi theo hai chiều ngược nhau và dùng hai kiểu padding khác nhau:

<div align="center">

| | Mã hóa | Chữ ký |
|:---|:---|:---|
| Bên dùng public key | người gửi tính $c = m^{e} \bmod n$ | mọi người tính $s^{e} \bmod n$ |
| Bên dùng private key | chủ khóa tính $m = c^{d} \bmod n$ | chủ khóa tính $s = m^{d} \bmod n$ |
| Tính chất | ai cũng gửi được, một người đọc được | một người tạo được, ai cũng kiểm được |
| Public key không làm được | giải mã | ký |
| Padding | RSAES-OAEP, PKCS#1 v1.5 kiểu 2 | PKCS#1 v1.5 kiểu 1, RSA-PSS |

</div>

Note này chỉ nói phía chữ ký. Mã hóa RSA dùng padding RSAES-OAEP ([RFC 8017 mục 7.1](https://www.rfc-editor.org/rfc/rfc8017#section-7.1)) và chưa có note riêng. Note đó sẽ nằm ở `security/rsa/encryption/`.

TLS 1.3 không còn dùng RSA để trao khóa. [RFC 9846 mục 1.3](https://www.rfc-editor.org/rfc/rfc9846#section-1.3) ghi: "Static RSA and Diffie-Hellman cipher suites have been removed; all public-key based key exchange mechanisms now provide forward secrecy". Trong TLS 1.3, RSA chỉ còn dùng để ký, ở hai chỗ:

- **Chữ ký trong chứng chỉ**, do CA tạo. Đây là chỗ của PKCS#1 v1.5: theo [RFC 9846 mục 4.3.3](https://www.rfc-editor.org/rfc/rfc9846#section-4.3.3), các mã `rsa_pkcs1_*` "refer solely to signatures which appear in certificates". Mục 10.3 xác minh bằng tay một chữ ký như vậy.
- **Chữ ký CertificateVerify**, do server tạo trong mỗi handshake. Server dùng RSA-PSS, tức các mã `rsa_pss_rsae_*` (mục 10.7). [authentication.md](../../../network/application/tls/message/authentication/authentication.md) mục 3.3 kiểm một chữ ký như vậy từ capture. [RFC 9963](https://www.rfc-editor.org/rfc/rfc9963#section-4) có thêm các mã `rsa_pkcs1_*_legacy`, nhưng chỉ cho CertificateVerify của client, và ghi rõ: "RSASSA-PSS continues to be required for TLS 1.3 servers using RSA keys".

Vì vậy một client TLS 1.3 phải xác minh được cả hai kiểu padding. [RFC 9846 mục 9.1](https://www.rfc-editor.org/rfc/rfc9846#section-9.1) bắt buộc hỗ trợ `rsa_pkcs1_sha256` cho chứng chỉ, và `rsa_pss_rsae_sha256` cho CertificateVerify lẫn chứng chỉ.

## 6. PEM, DER và ASN.1

Một public key trên đĩa có ba lớp. Lớp ngoài là PEM: văn bản ASCII, để chép qua email hay dán vào file cấu hình. Bỏ lớp PEM ra là DER: chuỗi byte nhị phân mã hóa một cấu trúc ASN.1. Đọc cấu trúc đó ra là hai số $n$ và $e$. Hình dưới cho thấy ba lớp của khóa ISRG Root X1 (mục 4.3), với byte thật lấy từ file `example/isrg-root-x1.pem`.

<p align="center">
  <img src="images/layers.svg" alt="Ba lớp của public key ISRG Root X1. Lớp PEM là văn bản 800 byte, bắt đầu bằng dòng BEGIN PUBLIC KEY. Bỏ header, footer và giải base64 ra lớp DER nhị phân 550 byte, bắt đầu bằng 30 82 02 22. Parse các TLV của DER ra hai số: n dài 4096 bit và e bằng 65537">
</p>

ASN.1 (Abstract Syntax Notation One) là ngôn ngữ mô tả cấu trúc dữ liệu. DER (Distinguished Encoding Rules) là một cách mã hóa cấu trúc đó thành byte, theo chuẩn [ITU-T X.690](https://www.itu.int/rec/T-REC-X.690-202102-I/en). Mỗi phần tử DER là một bộ ba TLV (tag, length, value): một byte tag cho biết kiểu, vài byte length, rồi đúng length byte nội dung (content). Length dưới 128 nằm gọn trong một byte, còn từ 128 trở lên thì dùng dạng dài (long form) như `82 02 22`, tức 2 byte length mang giá trị 546 (mục 9.1). Note này chỉ dùng các quy tắc DER cần để đọc một public key (mục 9). Note riêng về ASN.1 và DER sẽ nằm ở `security/asn1/`.

> Giải base64 một file PEM ra DER nhị phân, không ra văn bản. Mở kết quả bằng công cụ đọc text sẽ thấy ký tự rác, và đó là kết quả đúng. Muốn đọc DER thì dùng công cụ hiểu ASN.1, như `openssl asn1parse` (mục 9.4).

### 6.1. Lớp PEM

[RFC 7468 mục 2](https://www.rfc-editor.org/rfc/rfc7468#section-2) định nghĩa khung văn bản: một dòng `-----BEGIN ` + nhãn + `-----`, phần thân (body) base64 theo [RFC 4648 mục 4](https://www.rfc-editor.org/rfc/rfc4648#section-4), rồi một dòng `-----END ` + nhãn + `-----`. Nhãn `PUBLIC KEY` nghĩa là phần thân là một SubjectPublicKeyInfo ([RFC 7468 mục 13](https://www.rfc-editor.org/rfc/rfc7468#section-13)), viết tắt là SPKI (mục 7). Bên tạo file phải ngắt base64 thành dòng đúng 64 ký tự, trừ dòng cuối. Bên đọc thì được phép nhận độ dài dòng khác.

Script dưới đây tách 800 byte của file PEM thành từng phần, giải base64 ra DER, rồi so phần đầu của file với một khóa RSA-4096 sinh mới.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Split the 800-byte PEM file of ISRG Root X1 into header, base64 body,
# newlines and footer, decode the body to DER and show the fixed prefix
# shared by every RSA-4096 SPKI with e = 65537 (a key with e = 3 differs).
# Run from the note directory: bash pem-layer.sh
f=example/isrg-root-x1.pem
total=$(wc -c < "$f")
head_chars=$(head -n 1 "$f" | tr -d '\n' | wc -c)
foot_chars=$(tail -n 1 "$f" | tr -d '\n' | wc -c)
body_lines=$(grep -vc -- ----- "$f")
b64_chars=$(grep -v -- ----- "$f" | tr -d '\n' | wc -c)
newlines=$(tr -cd '\n' < "$f" | wc -c)
echo "file_bytes $total"
echo "header_line '$(head -n 1 "$f")' chars $head_chars"
echo "footer_line '$(tail -n 1 "$f")' chars $foot_chars"
echo "body_lines $body_lines"
grep -v -- ----- "$f" | awk '{print length($0)}' | uniq -c \
    | awk '{print "  lines_of_" $2 "_chars " $1}'
echo "base64_chars $b64_chars"
echo "newlines $newlines"
echo "sum $head_chars + $b64_chars + $foot_chars + $newlines = $((head_chars + b64_chars + foot_chars + newlines))"

grep -v -- ----- "$f" | base64 -d > isrg.der
der=$(wc -c < isrg.der)
echo "der_bytes $der"
echo "full_groups_of_3 $((der / 3)) remainder $((der % 3))"
echo "base64_groups_of_4 $(((der + 2) / 3)) chars $((((der + 2) / 3) * 4))"
echo "last_4_chars $(grep -v -- ----- "$f" | tr -d '\n' | tail -c 4)"

echo "prefix_44_chars $(sed -n 2p "$f" | cut -c1-44)"
echo "prefix_bytes $((44 / 4 * 3))"
xxd -l 33 -g1 isrg.der

openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:4096 \
    -pkeyopt rsa_keygen_pubexp:65537 2>/dev/null \
    | openssl pkey -pubout -out lab-4096.pem
echo "lab_key_bits $(openssl pkey -pubin -in lab-4096.pem -text -noout | head -n 1)"
echo "lab_prefix_44_chars $(sed -n 2p lab-4096.pem | cut -c1-44)"
echo "lab_char_45_isrg $(sed -n 2p "$f" | cut -c45-50) lab $(sed -n 2p lab-4096.pem | cut -c45-50)"
openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:4096 \
    -pkeyopt rsa_keygen_pubexp:3 2>/dev/null \
    | openssl pkey -pubout -out lab-4096-e3.pem
echo "e3_prefix_44_chars  $(sed -n 2p lab-4096-e3.pem | cut -c1-44)"
grep -v -- ----- lab-4096-e3.pem | base64 -d | xxd -l 33 -g1
```

</details>

<details>
<summary>Output</summary>

```bash
bash pem-layer.sh
# -> file_bytes 800
# -> header_line '-----BEGIN PUBLIC KEY-----' chars 26
# -> footer_line '-----END PUBLIC KEY-----' chars 24
# -> body_lines 12
# ->   lines_of_64_chars 11
# ->   lines_of_32_chars 1
# -> base64_chars 736
# -> newlines 14
# -> sum 26 + 736 + 24 + 14 = 800
# -> der_bytes 550
# -> full_groups_of_3 183 remainder 1
# -> base64_groups_of_4 184 chars 736
# -> last_4_chars AQ==
# -> prefix_44_chars MIICIjANBgkqhkiG9w0BAQEFAAOCAg8AMIICCgKCAgEA
# -> prefix_bytes 33
# -> 00000000: 30 82 02 22 30 0d 06 09 2a 86 48 86 f7 0d 01 01  0.."0...*.H.....
# -> 00000010: 01 05 00 03 82 02 0f 00 30 82 02 0a 02 82 02 01  ........0.......
# -> 00000020: 00                                               .
# -> lab_key_bits Public-Key: (4096 bit)
# -> lab_prefix_44_chars MIICIjANBgkqhkiG9w0BAQEFAAOCAg8AMIICCgKCAgEA
# -> lab_char_45_isrg regkc/ lab rN3vPb
# -> e3_prefix_44_chars  MIICIDANBgkqhkiG9w0BAQEFAAOCAg0AMIICCAKCAgEA
# -> 00000000: 30 82 02 20 30 0d 06 09 2a 86 48 86 f7 0d 01 01  0.. 0...*.H.....
# -> 00000010: 01 05 00 03 82 02 0d 00 30 82 02 08 02 82 02 01  ........0.......
# -> 00000020: 00                                               .
```

</details>

- **800 byte** gồm header 26 ký tự, 736 ký tự base64, footer 24 ký tự và 14 ký tự xuống dòng: một ở cuối header, mười hai ở cuối các dòng thân, một ở cuối footer. Phần thân có 11 dòng 64 ký tự và một dòng 32 ký tự.
- **550 byte DER.** Base64 đổi mỗi 3 byte thành 4 ký tự. $550 = 183 \cdot 3 + 1$, nên cần 184 nhóm, tức 736 ký tự. Nhóm cuối chỉ mang một byte, nên có hai ký tự dữ liệu và hai ký tự đệm (padding) `==`. Byte đó là `01`, byte cuối của $e$ = `01 00 01`, và nó được viết thành `AQ==`.
- **44 ký tự đầu chung.** 44 ký tự base64 mã hóa đúng 33 byte, vì $44 / 4 \cdot 3 = 33$, nên chúng chỉ phụ thuộc vào 33 byte đầu của DER. 33 byte này không chứa bit nào của giá trị $n$. Chúng gồm các tag và độ dài, OID của RSA, byte `05 00`, byte unused-bits và byte dấu (sign byte) `00` của $n$ (mục 8). Vì vậy mọi SPKI RSA-4096 có $e$ dài 3 byte đều bắt đầu bằng `MIICIjANBgkqhkiG9w0BAQEFAAOCAg8AMIICCgKCAgEA`. Khóa sinh mới chỉ khác ISRG Root X1 từ ký tự thứ 45, nơi bắt đầu giá trị $n$.
- **Khóa có $e = 3$** có phần đầu khác: `MIICIDAN...`. Ba trường độ dài nhỏ đi 2 (`02 22` thành `02 20`, `02 0f` thành `02 0d`, `02 0a` thành `02 08`), vì INTEGER $e$ chỉ còn 1 byte nội dung thay vì 3.

Cả 54 khóa RSA-4096 trong trust store đều có $e = 65537$, nên cả 54 có cùng 44 ký tự đầu (mục 4.4).

### 6.2. Bộ đọc PEM của OpenSSL

Đặt cạnh RFC 7468, bộ đọc PEM của OpenSSL dùng hai chỗ nới mà RFC cho phép (MAY): đọc thân dưới nhãn của một cấu trúc khác (m01, và m11 với `openssl pkey`), và nhận dòng dài khác 64 ký tự (m06, m07). Nó chặt (strict) hơn RFC ở một chỗ: ký tự ngoài bảng base64 là lỗi (m04), dù RFC khuyên bỏ qua (SHOULD). Nó cũng không phát hiện được một ký tự base64 bị đổi thành ký tự hợp lệ khác (m05). Script dưới đây tạo 11 bản sao của file PEM, mỗi bản đổi đúng một chỗ, và một file ghép certificate R11 trước khối khóa (m12).

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Make eleven copies of the ISRG Root X1 PEM file, each with one change, and
# one file with the R11 certificate block in front of the key block. Print the
# size of each file and what the base64 change in m05 does to the DER.
# Run from the note directory after pem-layer.sh (it needs isrg.der):
#   bash pem-mutate.sh
f=example/isrg-root-x1.pem
body() { grep -v -- ----- "$f"; }
begin='-----BEGIN PUBLIC KEY-----'
end='-----END PUBLIC KEY-----'

# m01 PKCS#1 label on an SPKI body, m02 END label differs from BEGIN,
# m03 no END line, m04 '*' at line 6 column 10, m05 'A' at the same place,
# m06 76-character lines, m07 body on one line, m08 CRLF line endings,
# m09 text before BEGIN, m10 empty file, m11 DSA label on an RSA SPKI,
# m12 CERTIFICATE block of R11 first, then the PUBLIC KEY block
sed 's/PUBLIC KEY/RSA PUBLIC KEY/' "$f" > m01-label-rsa.pem
sed '$s/PUBLIC KEY/RSA PUBLIC KEY/' "$f" > m02-label-mismatch.pem
sed '$d' "$f" > m03-no-end.pem
sed '6s/^\(.\{9\}\)./\1*/' "$f" > m04-bad-char.pem
sed '6s/^\(.\{9\}\)./\1A/' "$f" > m05-valid-swap.pem
{ echo "$begin"; body | tr -d '\n' | fold -w 76; echo; echo "$end"; } > m06-wrap76.pem
{ echo "$begin"; body | tr -d '\n'; echo; echo "$end"; } > m07-one-line.pem
sed 's/$/\r/' "$f" > m08-crlf.pem
{ echo "Subject: CN=ISRG Root X1"; echo "key below"; cat "$f"; } > m09-text-before.pem
: > m10-empty.pem
sed 's/PUBLIC KEY/DSA PUBLIC KEY/' "$f" > m11-label-dsa.pem
cat example/lets-encrypt-r11.pem "$f" > m12-cert-first.pem

wc -c m*.pem | head -n 12
echo "m04 line 6: $(sed -n 6p m04-bad-char.pem | cut -c1-16)"
echo "m05 line 6: $(sed -n 6p m05-valid-swap.pem | cut -c1-16) was $(sed -n 6p "$f" | cut -c1-16)"
idx=$(((6 - 2) * 64 + 9))
echo "m05 body_char_index $idx group_of_4 $((idx / 4)) decodes_to_bytes $((idx / 4 * 3))-$((idx / 4 * 3 + 2))"
grep -v -- ----- m05-valid-swap.pem | base64 -d > m05.der
cmp -l isrg.der m05.der | while read -r off old new; do
    printf 'm05 der_diff offset %d old %02x new %02x\n' $((off - 1)) $((8#$old)) $((8#$new))
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash pem-mutate.sh
# ->   808 m01-label-rsa.pem
# ->   804 m02-label-mismatch.pem
# ->   775 m03-no-end.pem
# ->   800 m04-bad-char.pem
# ->   800 m05-valid-swap.pem
# ->   798 m06-wrap76.pem
# ->   789 m07-one-line.pem
# ->   814 m08-crlf.pem
# ->   835 m09-text-before.pem
# ->     0 m10-empty.pem
# ->   808 m11-label-dsa.pem
# ->  2601 m12-cert-first.pem
# -> m04 line 6: wo4RS37PC*j/tXcu
# -> m05 line 6: wo4RS37PCAj/tXcu was wo4RS37PC+j/tXcu
# -> m05 body_char_index 265 group_of_4 66 decodes_to_bytes 198-200
# -> m05 der_diff offset 198 old 0b new 08
# -> m05 der_diff offset 199 old e8 new 08
```

</details>

Chương trình dưới đây đọc từng file bằng hai lớp của OpenSSL. Dòng `raw` dùng `PEM_read_bio`, lớp văn bản: nó chỉ đọc nhãn và giải base64. Dòng `key` dùng `PEM_read_bio_PUBKEY`, bộ đọc public key đầy đủ. Giá trị `sha256` là 4 byte đầu của SHA-256 trên SPKI DER mà OpenSSL mã hóa lại từ khóa đã đọc. Hai dòng cùng giá trị `sha256` là cùng một khóa.

<details>
<summary>Code</summary>

```cpp
// For each PEM file on the command line, show two layers of the OpenSSL 3.0
// PEM reader:
//   raw: PEM_read_bio, the text layer only (label and base64), and
//   key: PEM_read_bio_PUBKEY, the full public key reader.
// Prints the label and decoded size, or OK with the key size and a short
// SHA-256 of the re-encoded SPKI DER, or FAIL and every error in the error
// queue on the same line, separated by |.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra pem_read.cpp -o pem_read -lcrypto
//   ./pem_read example/isrg-root-x1.pem m*.pem
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <cstdio>

static void print_errors(const char *what)
{
    std::printf("  %s FAIL", what);
    const char *data = nullptr;
    int flags = 0;
    unsigned long code;
    while ((code = ERR_get_error_all(nullptr, nullptr, nullptr, &data, &flags)) != 0) {
        char buf[256];
        ERR_error_string_n(code, buf, sizeof(buf));
        if ((flags & ERR_TXT_STRING) && data[0] != '\0')
            std::printf(" | %s (%s)", buf, data);
        else
            std::printf(" | %s", buf);
    }
    std::printf("\n");
}

static void read_raw(const char *path)
{
    BIO *in = BIO_new_file(path, "r");
    char *name = nullptr;
    char *header = nullptr;
    unsigned char *data = nullptr;
    long len = 0;
    if (PEM_read_bio(in, &name, &header, &data, &len) == 1) {
        std::printf("  raw OK label '%s' der_bytes %ld\n", name, len);
        OPENSSL_free(name);
        OPENSSL_free(header);
        OPENSSL_free(data);
    } else {
        print_errors("raw");
    }
    BIO_free(in);
}

static void read_key(const char *path)
{
    BIO *in = BIO_new_file(path, "r");
    EVP_PKEY *key = PEM_read_bio_PUBKEY(in, nullptr, nullptr, nullptr);
    if (key == nullptr) {
        print_errors("key");
    } else {
        unsigned char *der = nullptr;
        int der_len = i2d_PUBKEY(key, &der);
        unsigned char md[32];
        EVP_Digest(der, der_len, md, nullptr, EVP_sha256(), nullptr);
        std::printf("  key OK bits %d spki_der_bytes %d sha256 %02x%02x%02x%02x\n",
                    EVP_PKEY_get_bits(key), der_len, md[0], md[1], md[2], md[3]);
        OPENSSL_free(der);
        EVP_PKEY_free(key);
    }
    BIO_free(in);
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        std::printf("%s\n", argv[i]);
        read_raw(argv[i]);
        read_key(argv[i]);
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra pem_read.cpp -o pem_read -lcrypto && ./pem_read example/isrg-root-x1.pem m*.pem
# -> example/isrg-root-x1.pem
# ->   raw OK label 'PUBLIC KEY' der_bytes 550
# ->   key OK bits 4096 spki_der_bytes 550 sha256 0b9fa5a5
# -> m01-label-rsa.pem
# ->   raw OK label 'RSA PUBLIC KEY' der_bytes 550
# ->   key OK bits 4096 spki_der_bytes 550 sha256 0b9fa5a5
# -> m02-label-mismatch.pem
# ->   raw FAIL | error:04800066:PEM routines::bad end line
# ->   key FAIL | error:1E08010C:DECODER routines::unsupported (No supported data to decode. Input type: PEM)
# -> m03-no-end.pem
# ->   raw FAIL | error:04800066:PEM routines::bad end line
# ->   key FAIL | error:1E08010C:DECODER routines::unsupported (No supported data to decode. Input type: PEM)
# -> m04-bad-char.pem
# ->   raw FAIL | error:04800064:PEM routines::bad base64 decode
# ->   key FAIL | error:1E08010C:DECODER routines::unsupported (No supported data to decode. Input type: PEM)
# -> m05-valid-swap.pem
# ->   raw OK label 'PUBLIC KEY' der_bytes 550
# ->   key OK bits 4096 spki_der_bytes 550 sha256 b747f3f7
# -> m06-wrap76.pem
# ->   raw OK label 'PUBLIC KEY' der_bytes 550
# ->   key OK bits 4096 spki_der_bytes 550 sha256 0b9fa5a5
# -> m07-one-line.pem
# ->   raw OK label 'PUBLIC KEY' der_bytes 550
# ->   key OK bits 4096 spki_der_bytes 550 sha256 0b9fa5a5
# -> m08-crlf.pem
# ->   raw OK label 'PUBLIC KEY' der_bytes 550
# ->   key OK bits 4096 spki_der_bytes 550 sha256 0b9fa5a5
# -> m09-text-before.pem
# ->   raw OK label 'PUBLIC KEY' der_bytes 550
# ->   key OK bits 4096 spki_der_bytes 550 sha256 0b9fa5a5
# -> m10-empty.pem
# ->   raw FAIL | error:0480006C:PEM routines::no start line
# ->   key FAIL | error:1E08010C:DECODER routines::unsupported (No supported data to decode. Input type: PEM)
# -> m11-label-dsa.pem
# ->   raw OK label 'DSA PUBLIC KEY' der_bytes 550
# ->   key FAIL | error:1E08010C:DECODER routines::unsupported (No supported data to decode. Input type: PEM)
# -> m12-cert-first.pem
# ->   raw OK label 'CERTIFICATE' der_bytes 1290
# ->   key OK bits 4096 spki_der_bytes 550 sha256 0b9fa5a5
```

</details>

Lệnh `openssl pkey` đọc khóa theo một đường khác, qua OSSL_STORE:

<details>
<summary>Output</summary>

```bash
for f in m*.pem; do err=$(openssl pkey -pubin -in "$f" -noout 2>&1 >/dev/null); echo "$f pkey_exit $?${err:+ $err}"; done
# -> m01-label-rsa.pem pkey_exit 0
# -> m02-label-mismatch.pem pkey_exit 1 Could not read key of Public Key from m02-label-mismatch.pem
# -> m03-no-end.pem pkey_exit 1 Could not read key of Public Key from m03-no-end.pem
# -> m04-bad-char.pem pkey_exit 1 Could not read key of Public Key from m04-bad-char.pem
# -> m05-valid-swap.pem pkey_exit 0
# -> m06-wrap76.pem pkey_exit 0
# -> m07-one-line.pem pkey_exit 0
# -> m08-crlf.pem pkey_exit 0
# -> m09-text-before.pem pkey_exit 0
# -> m10-empty.pem pkey_exit 1 Could not read key of Public Key from m10-empty.pem
# -> m11-label-dsa.pem pkey_exit 0
# -> m12-cert-first.pem pkey_exit 0
openssl pkey -pubin -in m11-label-dsa.pem -noout -text | head -n 2
# -> Public-Key: (4096 bit)
# -> Modulus:
openssl pkey -pubin -in m12-cert-first.pem -noout -text | head -n 1
# -> Public-Key: (4096 bit)
```

</details>

Bảng dưới gom kết quả của ba cách đọc:

<div align="center">

| File | Thay đổi | `PEM_read_bio` | `PEM_read_bio_PUBKEY` | `openssl pkey` |
|:---|:---|:---|:---|:---|
| m01 | nhãn `RSA PUBLIC KEY` cho thân SPKI | đọc được | cùng khóa | đọc được |
| m02 | nhãn ở END khác nhãn ở BEGIN | `bad end line` | lỗi | lỗi |
| m03 | thiếu dòng END | `bad end line` | lỗi | lỗi |
| m04 | một ký tự đổi thành `*` | `bad base64 decode` | lỗi | lỗi |
| m05 | một ký tự `+` đổi thành `A` | đọc được | khóa khác | đọc được |
| m06 | dòng 76 ký tự | đọc được | cùng khóa | đọc được |
| m07 | cả thân trên một dòng | đọc được | cùng khóa | đọc được |
| m08 | xuống dòng CRLF | đọc được | cùng khóa | đọc được |
| m09 | văn bản trước dòng BEGIN | đọc được | cùng khóa | đọc được |
| m10 | file rỗng | `no start line` | lỗi | lỗi |
| m11 | nhãn `DSA PUBLIC KEY` cho khóa RSA | đọc được | lỗi | đọc được |
| m12 | khối CERTIFICATE của R11 đứng trước khối khóa | đọc khối đầu, nhãn `CERTIFICATE` | bỏ qua khối đầu, cùng khóa | bỏ qua khối đầu, đọc được |

</div>

Các quy tắc mà lớp văn bản thật sự kiểm:

- **Nhãn ở dòng END phải giống dòng BEGIN** (m02, [pem_lib.c dòng 869-877](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_lib.c#L869-L877)). RFC 7468 cho phép bên đọc bỏ qua chỗ lệch này, nhưng OpenSSL chọn kiểm. Thiếu hẳn dòng END (m03) cũng là `bad end line`, còn file không có dòng BEGIN (m10) là `no start line`.
- **Ký tự ngoài bảng base64 là lỗi** (m04). Bảng giải mã ánh xạ `*` sang giá trị lỗi ([encode.c dòng 64-89](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/encode.c#L64-L89)). Ở chỗ này OpenSSL chặt hơn RFC 7468, vốn khuyên bên đọc bỏ qua ký tự không phải base64 (SHOULD).
- **Không giới hạn độ dài dòng** với PEM không mã hóa (m06, m07). Kiểm tra 64 ký tự chỉ chạy với khối PEM có header kiểu `Proc-Type:` của private key mã hóa ([pem_lib.c dòng 894-903](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_lib.c#L894-L903)).
- **CR ở cuối dòng bị cắt** (m08, [pem_lib.c dòng 704-709](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_lib.c#L704-L709)), và **mọi dòng trước BEGIN bị bỏ qua** (m09, [dòng 759-774](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_lib.c#L759-L774)). Cả hai đúng như RFC 7468 đòi hỏi (MUST).

Bộ đọc public key đầy đủ có thêm ba hành vi đáng nhớ:

- **Nhãn chỉ chọn loại khóa, không chọn cấu trúc DER.** Nhãn `RSA PUBLIC KEY` vốn dành cho định dạng PKCS#1 (mục 7), nhưng thân SPKI dưới nhãn đó vẫn đọc được (m01). Bộ giải PEM ánh xạ nhãn sang loại khóa RSA, rồi thử mọi bộ giải DER của RSA, kể cả bộ cho SPKI ([decode_pem2der.c dòng 108-134](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/decode_pem2der.c#L108-L134)). Nhãn `DSA PUBLIC KEY` (m11) thì `PEM_read_bio_PUBKEY` từ chối, còn `openssl pkey` vẫn đọc ra khóa RSA, vì OSSL_STORE thử lại bằng `d2i_PUBKEY_ex` trên DER mà không nhìn nhãn ([store_result.c dòng 286-303](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/store/store_result.c#L286-L303)). Hai công cụ của cùng một OpenSSL cho hai kết luận khác nhau về cùng một file.
- **Lỗi thật bị mất.** Mọi dòng `key FAIL` chỉ in một lỗi chung `DECODER routines::unsupported`, vì bộ giải PEM coi việc không đọc được PEM là "không có dữ liệu", không phải lỗi ([decode_pem2der.c dòng 145-147](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/decode_pem2der.c#L145-L147)). Cần biết lý do thì đọc lại file bằng `PEM_read_bio`, như dòng `raw`.
- **Khối có nhãn khác bị bỏ qua, mỗi bộ đọc một cách** (m12). Theo RFC 7468 mục 2, một file có thể chứa nhiều khối. `PEM_read_bio` chỉ đọc khối đầu, ở đây là certificate R11. `PEM_read_bio_PUBKEY` trả về khóa ISRG Root X1 (`sha256 0b9fa5a5`), không phải khóa 2048 bit của R11. Đường decoder dừng ở khối đầu mà không ghi lỗi nào ([pem_pkey.c dòng 59-75](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_pkey.c#L59-L75)), nên hàm quay về đầu file và chạy bộ đọc cũ ([dòng 232-243](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_pkey.c#L232-L243)). Bộ đọc cũ đọc lần lượt từng khối và bỏ mọi khối có nhãn khác `PUBLIC KEY` ([pem_lib.c dòng 246-255](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_lib.c#L246-L255), [dòng 126-130](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_lib.c#L126-L130)). `openssl pkey` đi đường OSSL_STORE. Nó chờ một public key, nên hủy object certificate rồi đọc khối kế ([store_lib.c dòng 461-470](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/store/store_lib.c#L461-L470)).

> PEM và DER không có checksum. Ở m05, đổi một ký tự base64 thành ký tự hợp lệ khác cho ra một khóa RSA-4096 hợp lệ khác (`sha256 b747f3f7` thay vì `0b9fa5a5`), và không bộ đọc nào báo lỗi. Tính toàn vẹn của một public key chỉ đến từ chữ ký trên chứng chỉ chứa nó, hoặc từ việc so fingerprint với giá trị đã biết (mục 13).

## 7. Định dạng SPKI và PKCS#1

Public key RSA có hai định dạng DER. SPKI (SubjectPublicKeyInfo) bọc khóa trong một tên thuật toán, nên dùng được cho mọi loại khóa. PKCS#1 (RSAPublicKey) chỉ có hai số $n$ và $e$, nên chỉ dùng cho RSA. Chứng chỉ X.509 luôn chứa SPKI, và nhãn `PUBLIC KEY` của PEM cũng là SPKI.

<div align="center">

| | SPKI | PKCS#1 |
|:---|:---|:---|
| Nhãn PEM | `PUBLIC KEY` | `RSA PUBLIC KEY` |
| Nội dung | tên thuật toán, rồi khóa | `SEQUENCE { n, e }` |
| Loại khóa | mọi loại: RSA, EC, Ed25519 | chỉ RSA |
| Chuẩn | [RFC 5280 mục 4.1](https://www.rfc-editor.org/rfc/rfc5280#section-4.1), [RFC 3279 mục 2.3.1](https://www.rfc-editor.org/rfc/rfc3279#section-2.3.1) | [RFC 8017 phụ lục A.1.1](https://www.rfc-editor.org/rfc/rfc8017#appendix-A.1.1) |
| Kích thước với RSA-4096 | 550 byte | 526 byte |

</div>

Nhãn `RSA PUBLIC KEY` không có trong RFC 7468. Đó là quy ước của OpenSSL, khai báo cạnh nhãn `PUBLIC KEY` trong [pem.h dòng 39-41](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/pem.h#L39-L41). Hai định dạng gắn nhau rất chặt: nội dung BIT STRING của một SPKI RSA chính là RSAPublicKey DER ([RFC 3279 mục 2.3.1](https://www.rfc-editor.org/rfc/rfc3279#section-2.3.1)). Script dưới đây đổi khóa ISRG Root X1 từ SPKI sang PKCS#1 rồi đổi ngược lại, so kích thước, và so phần đuôi của hai file DER.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Convert the ISRG Root X1 key from SPKI to PKCS#1 and back, compare the
# sizes and show that the PKCS#1 DER is the tail of the SPKI DER.
# Run from the note directory after pem-layer.sh (it needs isrg.der):
#   bash spki-pkcs1.sh
f=example/isrg-root-x1.pem
openssl rsa -pubin -in "$f" -RSAPublicKey_out -out isrg-pkcs1.pem 2>/dev/null
openssl rsa -RSAPublicKey_in -in isrg-pkcs1.pem -pubout -out isrg-back.pem 2>/dev/null
cmp "$f" isrg-back.pem && echo "round_trip identical"
echo "pkcs1_pem_first_line $(head -n 1 isrg-pkcs1.pem)"
grep -v -- ----- isrg-pkcs1.pem | base64 -d > isrg-pkcs1.der
spki=$(wc -c < isrg.der)
pkcs1=$(wc -c < isrg-pkcs1.der)
echo "spki_pem_bytes $(wc -c < "$f") pkcs1_pem_bytes $(wc -c < isrg-pkcs1.pem)"
hc=$(head -n 1 isrg-pkcs1.pem | tr -d '\n' | wc -c)
fc=$(tail -n 1 isrg-pkcs1.pem | tr -d '\n' | wc -c)
bc=$(grep -v -- ----- isrg-pkcs1.pem | tr -d '\n' | wc -c)
nl=$(tr -cd '\n' < isrg-pkcs1.pem | wc -c)
echo "pkcs1_pem header $hc base64 $bc footer $fc newlines $nl body_lines $(grep -vc -- ----- isrg-pkcs1.pem) sum $((hc + bc + fc + nl))"
echo "spki_der_bytes $spki pkcs1_der_bytes $pkcs1 diff $((spki - pkcs1))"
echo "spki_head_24 $(head -c 24 isrg.der | xxd -p)"
echo "  outer_seq_header $(head -c 4 isrg.der | xxd -p) bytes 4"
echo "  algorithm_id     $(tail -c +5 isrg.der | head -c 15 | xxd -p) bytes 15"
echo "  bit_string_hdr   $(tail -c +20 isrg.der | head -c 4 | xxd -p) bytes 4"
echo "  unused_bits      $(tail -c +24 isrg.der | head -c 1 | xxd -p) bytes 1"
echo "  sum $((4 + 15 + 4 + 1))"
tail -c "$pkcs1" isrg.der | cmp - isrg-pkcs1.der && echo "last_${pkcs1}_bytes_of_spki == pkcs1_der"
```

</details>

<details>
<summary>Output</summary>

```bash
bash spki-pkcs1.sh
# -> round_trip identical
# -> pkcs1_pem_first_line -----BEGIN RSA PUBLIC KEY-----
# -> spki_pem_bytes 800 pkcs1_pem_bytes 775
# -> pkcs1_pem header 30 base64 704 footer 28 newlines 13 body_lines 11 sum 775
# -> spki_der_bytes 550 pkcs1_der_bytes 526 diff 24
# -> spki_head_24 30820222300d06092a864886f70d01010105000382020f00
# ->   outer_seq_header 30820222 bytes 4
# ->   algorithm_id     300d06092a864886f70d0101010500 bytes 15
# ->   bit_string_hdr   0382020f bytes 4
# ->   unused_bits      00 bytes 1
# ->   sum 24
# -> last_526_bytes_of_spki == pkcs1_der
```

</details>

- Đổi qua PKCS#1 rồi đổi lại cho ra đúng 800 byte ban đầu (`round_trip identical`).
- File PEM PKCS#1 dài 775 byte. Nhãn `RSA PUBLIC KEY` dài hơn `PUBLIC KEY` 4 ký tự, nên header dài 30 và footer dài 28 ký tự. $526 = 175 \cdot 3 + 1$, nên cần 176 nhóm 3 byte, nhóm cuối được đệm, tức $176 \cdot 4 = 704$ ký tự base64, vừa đúng 11 dòng 64 ký tự.
- 24 byte chênh lệch là phần bọc của SPKI: header SEQUENCE ngoài 4 byte, AlgorithmIdentifier 15 byte (OID rsaEncryption cùng `05 00`), header BIT STRING 4 byte, và byte unused-bits 1 byte. 526 byte còn lại, từ offset 24, trùng từng byte với file PKCS#1.

OpenSSL 3.0 có ba hàm đọc public key RSA từ PEM. Theo man page [PEM_read_bio_PrivateKey(3)](https://docs.openssl.org/3.0/man3/PEM_read_bio_PrivateKey/), các hàm `PUBKEY` đọc SPKI vào `EVP_PKEY`, các hàm `RSAPublicKey` đọc PKCS#1, còn các hàm `RSA_PUBKEY` đọc SPKI nhưng báo lỗi nếu khóa không phải RSA. Hai hàm riêng cho RSA đã deprecated từ 3.0. Chương trình dưới đây gọi cả ba hàm trên cả hai file. Nó cần cờ `-Wno-deprecated-declarations`, và dòng đầu của Output đếm số cảnh báo khi build không có cờ đó.

<details>
<summary>Code</summary>

```cpp
// Call the three OpenSSL public key PEM readers on an SPKI file and on a
// PKCS#1 file and print OK with the key size, or every error in the queue.
// PEM_read_bio_RSA_PUBKEY and PEM_read_bio_RSAPublicKey are deprecated in
// OpenSSL 3.0, so the build turns that warning off. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -Wno-deprecated-declarations pubkey_read.cpp -o pubkey_read -lcrypto
//   ./pubkey_read example/isrg-root-x1.pem isrg-pkcs1.pem
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <cstdio>

static void report(const char *fn, const char *path, int bits)
{
    std::printf("%-26s %-24s", fn, path);
    if (bits > 0) {
        std::printf(" OK bits %d\n", bits);
        return;
    }
    std::printf(" FAIL\n");
    const char *data = nullptr;
    int flags = 0;
    unsigned long code;
    while ((code = ERR_get_error_all(nullptr, nullptr, nullptr, &data, &flags)) != 0) {
        char buf[256];
        ERR_error_string_n(code, buf, sizeof(buf));
        if ((flags & ERR_TXT_STRING) && data[0] != '\0')
            std::printf("    %s (%s)\n", buf, data);
        else
            std::printf("    %s\n", buf);
    }
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        const char *path = argv[i];

        BIO *in = BIO_new_file(path, "r");
        EVP_PKEY *pkey = PEM_read_bio_PUBKEY(in, nullptr, nullptr, nullptr);
        report("PEM_read_bio_PUBKEY", path, pkey ? EVP_PKEY_get_bits(pkey) : 0);
        EVP_PKEY_free(pkey);
        BIO_free(in);

        in = BIO_new_file(path, "r");
        RSA *rsa = PEM_read_bio_RSA_PUBKEY(in, nullptr, nullptr, nullptr);
        report("PEM_read_bio_RSA_PUBKEY", path, rsa ? RSA_bits(rsa) : 0);
        RSA_free(rsa);
        BIO_free(in);

        in = BIO_new_file(path, "r");
        rsa = PEM_read_bio_RSAPublicKey(in, nullptr, nullptr, nullptr);
        report("PEM_read_bio_RSAPublicKey", path, rsa ? RSA_bits(rsa) : 0);
        RSA_free(rsa);
        BIO_free(in);
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra pubkey_read.cpp -o pubkey_read -lcrypto 2>&1 | grep -c 'warning: .* is deprecated'
# -> 6
g++ -std=c++17 -O2 -Wall -Wextra -Wno-deprecated-declarations pubkey_read.cpp -o pubkey_read -lcrypto && ./pubkey_read example/isrg-root-x1.pem isrg-pkcs1.pem
# -> PEM_read_bio_PUBKEY        example/isrg-root-x1.pem OK bits 4096
# -> PEM_read_bio_RSA_PUBKEY    example/isrg-root-x1.pem OK bits 4096
# -> PEM_read_bio_RSAPublicKey  example/isrg-root-x1.pem FAIL
# ->     error:0480006C:PEM routines::no start line (Expecting: RSA PUBLIC KEY)
# -> PEM_read_bio_PUBKEY        isrg-pkcs1.pem           OK bits 4096
# -> PEM_read_bio_RSA_PUBKEY    isrg-pkcs1.pem           FAIL
# ->     error:0480006C:PEM routines::no start line (Expecting: PUBLIC KEY)
# -> PEM_read_bio_RSAPublicKey  isrg-pkcs1.pem           OK bits 4096
```

</details>

- Build không có cờ cho 6 cảnh báo deprecated, mỗi chỗ gọi một cảnh báo: `PEM_read_bio_RSA_PUBKEY` và `PEM_read_bio_RSAPublicKey` mỗi hàm một chỗ, `RSA_bits` và `RSA_free` mỗi hàm hai chỗ, tức 1 + 1 + 2 + 2 = 6. Mọi hàm làm việc trên kiểu `RSA *` đều deprecated từ 3.0.
- `PEM_read_bio_PUBKEY` đọc được cả hai file. Nhãn `RSA PUBLIC KEY` chỉ chọn loại khóa RSA, như ca m01 ở mục 6.2, và bộ giải DER của RSA nhận cả RSAPublicKey.
- `PEM_read_bio_RSA_PUBKEY` chỉ đọc SPKI, còn `PEM_read_bio_RSAPublicKey` chỉ đọc PKCS#1. Mỗi hàm tìm một khối PEM có đúng nhãn của nó ([pem_all.c dòng 89-90](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_all.c#L89-L90)). Không có khối nào như vậy thì nó đọc tới hết file, và báo `no start line` kèm nhãn mong đợi ([pem_lib.c dòng 246-255](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/pem/pem_lib.c#L246-L255)).

> Hai hàm deprecated khác nhau đúng một dấu gạch dưới (`RSA_PUBKEY` và `RSAPublicKey`), và không đọc được định dạng của nhau. Dùng nhầm thì không lỗi lúc biên dịch, mà lỗi lúc chạy với thông báo `no start line`, dù file vẫn có dòng BEGIN. Code mới dùng `PEM_read_bio_PUBKEY`, hàm đọc được cả hai định dạng.

## 8. Cấu trúc 550 byte của SPKI RSA-4096

Ba định nghĩa ASN.1 lồng nhau làm nên một SPKI RSA. [RFC 5280 mục 4.1](https://www.rfc-editor.org/rfc/rfc5280#section-4.1) định nghĩa vỏ ngoài và tên thuật toán, còn [RFC 3279 mục 2.3.1](https://www.rfc-editor.org/rfc/rfc3279#section-2.3.1) định nghĩa phần dành riêng cho RSA:

$$
\begin{aligned}
&\texttt{SubjectPublicKeyInfo ::= SEQUENCE \{ algorithm AlgorithmIdentifier, subjectPublicKey BIT STRING \}} \\
&\texttt{AlgorithmIdentifier ::= SEQUENCE \{ algorithm OBJECT IDENTIFIER, parameters ANY OPTIONAL \}} \\
&\texttt{RSAPublicKey ::= SEQUENCE \{ modulus INTEGER, publicExponent INTEGER \}}
\end{aligned}
$$

Với RSA, RFC 3279 mục 2.3.1 quy định ba điều. OID là rsaEncryption (1.2.840.113549.1.1.1). Ô `parameters` "MUST have ASN.1 type NULL". Và RSAPublicKey dạng DER là nội dung của BIT STRING `subjectPublicKey`.

Khóa chỉ được dùng cho chữ ký RSA-PSS (mục 10.7) mang OID khác là id-RSASSA-PSS, tức 1.2.840.113549.1.1.10 ([RFC 4055 mục 1.2](https://www.rfc-editor.org/rfc/rfc4055#section-1.2)). Tham số của OID này, khi có mặt, cố định hàm hash và hàm MGF, và đặt độ dài salt tối thiểu cho mọi chữ ký của khóa ([RFC 4055 mục 3.1](https://www.rfc-editor.org/rfc/rfc4055#section-3.1), [mục 3.3](https://www.rfc-editor.org/rfc/rfc4055#section-3.3)). Bộ parse ở mục 9.5 chỉ nhận rsaEncryption, nên từ chối OID này.

Hình dưới vẽ 550 byte của ISRG Root X1 theo các lớp lồng nhau của SPKI, kèm offset của từng phần tử.

<p align="center">
  <img src="images/spki_layout.svg" alt="Sơ đồ khối lồng nhau của 550 byte SPKI. SEQUENCE ngoài từ offset 0 chứa AlgorithmIdentifier ở offset 4 gồm OID rsaEncryption ở offset 6 và NULL ở offset 17, rồi BIT STRING ở offset 19 gồm byte unused-bits ở offset 23 và RSAPublicKey ở offset 24. RSAPublicKey chứa INTEGER n ở offset 28, dài 513 byte kể cả byte dấu, và INTEGER e ở offset 545">
</p>

Script dưới đây in hex của 48 byte đầu và 16 byte cuối, rồi in offset, header và độ dài của từng phần tử, kể cả các phần tử bên trong BIT STRING.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Hex dump of the 550-byte SPKI DER of ISRG Root X1, then the absolute
# offset, header bytes, content length and short contents of every TLV,
# including the TLVs inside the BIT STRING. Run from the note directory
# after pem-layer.sh and spki-pkcs1.sh (it needs isrg.der and
# isrg-pkcs1.der): bash spki-hex.sh
xxd -g1 -l 48 isrg.der
echo "..."
xxd -g1 -s -16 isrg.der
der_len=$(wc -c < isrg.der)
inner=$((der_len - $(wc -c < isrg-pkcs1.der)))
echo "unused_bits_byte off $((inner - 1)) value $(xxd -p -s $((inner - 1)) -l 1 isrg.der)"

# asn1parse prints "off:d=depth hl=header_len l=content_len ..."
tlv_rows() {
    openssl asn1parse -inform DER -in "$1" \
        | sed 's/^ *\([0-9]*\):d=\([0-9]*\) *hl=\([0-9]*\) l= *\([0-9]*\) \([a-z]*\): *\([A-Z ]*[A-Z]\).*/\1 \2 \3 \4 \6/' \
        | awk -v base="$2" -v depth="$3" '{ $1 += base; $2 += depth; print }'
}
{ tlv_rows isrg.der 0 0; tlv_rows isrg-pkcs1.der "$inner" 2; } | sort -n -k1,1 \
    | while read -r off depth hl len name; do
        hdr=$(xxd -p -s "$off" -l "$hl" isrg.der)
        val=""
        if [ "$len" -gt 0 ] && [ "$len" -le 16 ]; then
            val=" = $(xxd -p -s $((off + hl)) -l "$len" isrg.der)"
        fi
        printf 'off %3d depth %d header %-8s hl %d content %3d end %3d %s%s\n' \
            "$off" "$depth" "$hdr" "$hl" "$len" $((off + hl + len)) "$name" "$val"
    done
```

</details>

<details>
<summary>Output</summary>

```bash
bash spki-hex.sh
# -> 00000000: 30 82 02 22 30 0d 06 09 2a 86 48 86 f7 0d 01 01  0.."0...*.H.....
# -> 00000010: 01 05 00 03 82 02 0f 00 30 82 02 0a 02 82 02 01  ........0.......
# -> 00000020: 00 ad e8 24 73 f4 14 37 f3 9b 9e 2b 57 28 1c 87  ...$s..7...+W(..
# -> ...
# -> 00000216: dd 27 51 6e ff bc 64 f5 33 43 4f 02 03 01 00 01  .'Qn..d.3CO.....
# -> unused_bits_byte off 23 value 00
# -> off   0 depth 0 header 30820222 hl 4 content 546 end 550 SEQUENCE
# -> off   4 depth 1 header 300d     hl 2 content  13 end  19 SEQUENCE = 06092a864886f70d0101010500
# -> off   6 depth 2 header 0609     hl 2 content   9 end  17 OBJECT = 2a864886f70d010101
# -> off  17 depth 2 header 0500     hl 2 content   0 end  19 NULL
# -> off  19 depth 1 header 0382020f hl 4 content 527 end 550 BIT STRING
# -> off  24 depth 2 header 3082020a hl 4 content 522 end 550 SEQUENCE
# -> off  28 depth 3 header 02820201 hl 4 content 513 end 545 INTEGER
# -> off 545 depth 3 header 0203     hl 2 content   3 end 550 INTEGER = 010001
```

</details>

Bảng dưới đọc lại Output theo từng trường. Cột cuối là quy tắc của chuẩn cho trường đó. Mục 9.6 cho thấy OpenSSL thật sự kiểm những quy tắc nào.

<div align="center">

| Offset | Header + nội dung | Byte đầu | Ý nghĩa | Quy tắc |
|---:|---:|:---|:---|:---|
| 0 | 4 + 546 | `30 82 02 22` | SEQUENCE SubjectPublicKeyInfo | kết thúc đúng ở byte 550 |
| 4 | 2 + 13 | `30 0d` | SEQUENCE AlgorithmIdentifier | |
| 6 | 2 + 9 | `06 09 2a 86 48 ...` | OID rsaEncryption | thuật toán phải được hỗ trợ |
| 17 | 2 + 0 | `05 00` | NULL, ô parameters | RSA phải dùng NULL |
| 19 | 4 + 527 | `03 82 02 0f` | BIT STRING subjectPublicKey | |
| 23 | 1 | `00` | số bit không dùng ở byte cuối | phải là 0 |
| 24 | 4 + 522 | `30 82 02 0a` | SEQUENCE RSAPublicKey | |
| 28 | 4 + 513 | `02 82 02 01` | INTEGER $n$ | dương, mã hóa tối giản |
| 32 | 1 | `00` | byte dấu của $n$ | chỉ có khi byte sau có bit cao bằng 1 |
| 33 | 512 | `ad e8 24 73 ...` | giá trị $n$, 4096 bit | |
| 545 | 2 + 3 | `02 03 01 00 01` | INTEGER $e$ = 65537 | dương, mã hóa tối giản |

</div>

- Header 4 byte dùng dạng độ dài dài: byte `82` nghĩa là 2 byte độ dài theo sau. Header 2 byte dùng dạng ngắn. Mục 9.1 giải thích hai dạng này.
- Nội dung của BIT STRING dài 527 byte, hay 531 byte kể cả header 4 byte như trên hình: 1 byte unused-bits, rồi 526 byte RSAPublicKey. 526 byte đó chính là file PKCS#1 ở mục 7.
- Nội dung của INTEGER $n$ dài 513 byte, hay 517 byte kể cả header, vì byte đầu của giá trị là `ad`, có bit cao bằng 1. INTEGER trong DER là số có dấu, nên phải chèn `00` phía trước để giữ $n$ dương (mục 9.3).
- Bốn phần tử kết thúc cùng ở byte 550: SEQUENCE ngoài, BIT STRING, RSAPublicKey và $e$. Đó là cuối file.

Phần không phải giá trị $n$ có độ dài cố định, nên kích thước SPKI chỉ phụ thuộc vào độ dài khóa. Script dưới đây sinh bốn khóa từ 2048 tới 8192 bit và in kích thước cùng các header.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Generate RSA keys of 2048, 3072, 4096 and 8192 bits (e = 65537) and print
# the SPKI and PKCS#1 DER sizes, the four TLV headers that grow with n
# (the first 5 bytes of n include the 00 sign byte) and the 5 bytes of e.
# Run from the note directory: bash spki-sizes.sh
for bits in 2048 3072 4096 8192; do
    openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:$bits \
        -pkeyopt rsa_keygen_pubexp:65537 2>/dev/null \
        | openssl pkey -pubout -outform DER -out rsa-$bits.der
    openssl rsa -pubin -inform DER -in rsa-$bits.der \
        -RSAPublicKey_out -outform DER -out rsa-$bits-pkcs1.der 2>/dev/null
    spki=$(wc -c < rsa-$bits.der)
    pkcs1=$(wc -c < rsa-$bits-pkcs1.der)
    # INTEGER n starts at offset 28; its two length bytes are at 30 and 31
    n_len=$((0x$(xxd -p -s 30 -l 2 rsa-$bits.der)))
    echo "bits $bits spki_der $spki pkcs1_der $pkcs1 n_content $n_len n_bytes $((bits / 8)) spki_minus_n_bytes $((spki - bits / 8))"
    echo "  seq $(xxd -p -l 4 rsa-$bits.der) bitstr $(xxd -p -s 19 -l 4 rsa-$bits.der)" \
        "seq $(xxd -p -s 24 -l 4 rsa-$bits.der) n $(xxd -p -s 28 -l 5 rsa-$bits.der)" \
        "e $(xxd -p -s $((spki - 5)) -l 5 rsa-$bits.der)"
done
echo "fixed 4 seq + 15 alg + 4 bitstr + 1 unused + 4 seq + 4 n_hdr + 1 sign + 5 e = $((4 + 15 + 4 + 1 + 4 + 4 + 1 + 5))"
```

</details>

<details>
<summary>Output</summary>

```bash
bash spki-sizes.sh
# -> bits 2048 spki_der 294 pkcs1_der 270 n_content 257 n_bytes 256 spki_minus_n_bytes 38
# ->   seq 30820122 bitstr 0382010f seq 3082010a n 0282010100 e 0203010001
# -> bits 3072 spki_der 422 pkcs1_der 398 n_content 385 n_bytes 384 spki_minus_n_bytes 38
# ->   seq 308201a2 bitstr 0382018f seq 3082018a n 0282018100 e 0203010001
# -> bits 4096 spki_der 550 pkcs1_der 526 n_content 513 n_bytes 512 spki_minus_n_bytes 38
# ->   seq 30820222 bitstr 0382020f seq 3082020a n 0282020100 e 0203010001
# -> bits 8192 spki_der 1062 pkcs1_der 1038 n_content 1025 n_bytes 1024 spki_minus_n_bytes 38
# ->   seq 30820422 bitstr 0382040f seq 3082040a n 0282040100 e 0203010001
# -> fixed 4 seq + 15 alg + 4 bitstr + 1 unused + 4 seq + 4 n_hdr + 1 sign + 5 e = 38
```

</details>

Ở cả bốn khóa, SPKI dài hơn $n$ đúng 38 byte, và dòng `fixed` tách 38 byte đó ra từng phần. Gọi $k$ là số byte của $n$. Độ dài khai trong các header lần lượt là $k + 1$ cho INTEGER $n$, $k + 10$ cho RSAPublicKey, $k + 15$ cho BIT STRING và $k + 34$ cho SEQUENCE ngoài:

$$
\mathrm{size}_{\text{SPKI}} \;=\; \underbrace{4}_{\text{outer hdr}} + \underbrace{15}_{\text{AlgId}} + \underbrace{4 + 1}_{\text{BIT STRING}} + \underbrace{4}_{\text{RSAPublicKey hdr}} + \underbrace{4 + 1 + k}_{n} + \underbrace{5}_{e} \;=\; k + 38
$$

Với $k = 512$, bốn độ dài là `0x201` = 513, `0x20a` = 522, `0x20f` = 527 và `0x222` = 546, khớp các header in ra. Công thức chỉ đúng khi cả bốn độ dài nằm trong khoảng 256 tới 65535, tức khi mọi header dùng dạng `82 xx xx`. Bốn khóa đo ở đây đều thỏa điều đó.

Ô `parameters` có mặt vì SPKI là vỏ chung cho mọi loại khóa. Mỗi thuật toán tự quy định nội dung của ô đó. Script dưới đây in SPKI của một khóa EC P-256 và một khóa Ed25519 để so với RSA.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Show the parameters slot of the AlgorithmIdentifier in three SPKIs:
# RSA (NULL), EC P-256 (curve OID) and Ed25519 (absent).
# Run from the note directory after pem-layer.sh (it needs isrg.der):
#   bash spki-params.sh
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 2>/dev/null \
    | openssl pkey -pubout -outform DER -out p256.der
openssl genpkey -algorithm ED25519 2>/dev/null \
    | openssl pkey -pubout -outform DER -out ed25519.der
echo "p256_spki_der_bytes $(wc -c < p256.der)"
xxd -g1 -l 27 p256.der
openssl asn1parse -inform DER -in p256.der | sed 's/ *$//'
p256_len=$(wc -c < p256.der)
echo "p256_bit_string off 23 unused_byte $(xxd -p -s 25 -l 1 p256.der)" \
    "point_format $(xxd -p -s 26 -l 1 p256.der) x_bytes $(((p256_len - 27) / 2))" \
    "y_bytes $(((p256_len - 27) / 2))"
echo "ed25519_spki_der_bytes $(wc -c < ed25519.der)"
openssl asn1parse -inform DER -in ed25519.der | sed 's/ *$//'
# The AlgorithmIdentifier SEQUENCE follows the outer SEQUENCE header:
# offset 4 for RSA (82 long form), offset 2 for EC and Ed25519 (short form).
# Its total size is 2 + its own length byte.
alg() { xxd -p -s "$2" -l $((2 + 0x$(xxd -p -s $(($2 + 1)) -l 1 "$1"))) "$1"; }
echo "alg_rsa     $(alg isrg.der 4)"
echo "alg_p256    $(alg p256.der 2)"
echo "alg_ed25519 $(alg ed25519.der 2)"
```

</details>

<details>
<summary>Output</summary>

```bash
bash spki-params.sh
# -> p256_spki_der_bytes 91
# -> 00000000: 30 59 30 13 06 07 2a 86 48 ce 3d 02 01 06 08 2a  0Y0...*.H.=....*
# -> 00000010: 86 48 ce 3d 03 01 07 03 42 00 04                 .H.=....B..
# ->     0:d=0  hl=2 l=  89 cons: SEQUENCE
# ->     2:d=1  hl=2 l=  19 cons: SEQUENCE
# ->     4:d=2  hl=2 l=   7 prim: OBJECT            :id-ecPublicKey
# ->    13:d=2  hl=2 l=   8 prim: OBJECT            :prime256v1
# ->    23:d=1  hl=2 l=  66 prim: BIT STRING
# -> p256_bit_string off 23 unused_byte 00 point_format 04 x_bytes 32 y_bytes 32
# -> ed25519_spki_der_bytes 44
# ->     0:d=0  hl=2 l=  42 cons: SEQUENCE
# ->     2:d=1  hl=2 l=   5 cons: SEQUENCE
# ->     4:d=2  hl=2 l=   3 prim: OBJECT            :ED25519
# ->     9:d=1  hl=2 l=  33 prim: BIT STRING
# -> alg_rsa     300d06092a864886f70d0101010500
# -> alg_p256    301306072a8648ce3d020106082a8648ce3d030107
# -> alg_ed25519 300506032b6570
```

</details>

- **EC P-256**, SPKI 91 byte. Ô `parameters` chứa OID của đường cong, prime256v1 (1.2.840.10045.3.1.7), theo [RFC 5480 mục 2.1.1](https://www.rfc-editor.org/rfc/rfc5480#section-2.1.1). Thiếu ô đó thì không biết điểm thuộc đường cong nào. BIT STRING dài 66 byte: byte unused-bits `00`, byte `04` báo điểm không nén ([RFC 5480 mục 2.2](https://www.rfc-editor.org/rfc/rfc5480#section-2.2)), rồi tọa độ X và Y, mỗi tọa độ 32 byte.
- **Ed25519**, SPKI 44 byte. AlgorithmIdentifier chỉ có OID 1.3.101.112. [RFC 8410 mục 3](https://www.rfc-editor.org/rfc/rfc8410#section-3) quy định ô `parameters` "MUST be absent". BIT STRING chứa khóa 32 byte.
- **RSA** không cần tham số, vì độ dài khóa đã nằm trong $n$. Ô đó vẫn có mặt dưới dạng `05 00`, vì RFC 3279 đòi NULL.

$$
\begin{aligned}
\texttt{RSA}: \quad & \texttt{SEQUENCE \{ OID rsaEncryption, NULL \}} && \leftarrow \text{parameters} = \text{NULL} \\
\texttt{EC}: \quad & \texttt{SEQUENCE \{ OID id-ecPublicKey, OID prime256v1 \}} && \leftarrow \text{parameters} = \text{curve} \\
\texttt{Ed25519}: \quad & \texttt{SEQUENCE \{ OID id-Ed25519 \}} && \leftarrow \text{no parameters}
\end{aligned}
$$

## 9. Đọc DER

Bên nhận đọc khóa bằng một vòng lặp: đọc header của một phần tử, kiểm độ dài, rồi đi vào trong hay đi qua phần tử đó. Mục này đủ để tự viết bộ đọc SPKI RSA (mục 9.5). Nó cũng cho thấy OpenSSL 3.0.2 nhận những byte nào mà DER cấm (mục 9.6). SPKI RSA chỉ dùng năm kiểu ASN.1, và mục này chỉ nói về năm kiểu đó.

### 9.1. Trường Length

Như ở mục 6, mỗi phần tử DER là một bộ ba TLV: một byte tag, vài byte length, rồi đúng length byte nội dung. Byte tag gồm ba phần: hai bit cao là lớp (class), bit `0x20` báo kiểu cấu trúc (constructed), năm bit thấp là số hiệu kiểu ([include/openssl/asn1.h.in#L44-L72](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/asn1.h.in#L44-L72)). SPKI RSA chỉ dùng năm tag:

<div align="center">

| Byte tag | Kiểu | Số hiệu | Content |
|:---|:---|---:|:---|
| `30` | SEQUENCE | 16 | các phần tử con, bit `0x20` bật |
| `06` | OBJECT IDENTIFIER | 6 | OID đã mã hóa |
| `05` | NULL | 5 | rỗng |
| `03` | BIT STRING | 3 | byte unused-bits, rồi dữ liệu |
| `02` | INTEGER | 2 | số bù hai, byte cao trước |

</div>

Byte length đầu tiên quyết định cách đọc độ dài, theo [X.690 mục 8.1.3](https://www.itu.int/rec/T-REC-X.690-202102-I/en):

- **Dạng ngắn (short form).** Bit cao bằng 0. Bảy bit còn lại là độ dài, từ 0 tới 127.
- **Dạng dài (long form).** Bit cao bằng 1. Bảy bit còn lại là số byte length theo sau. Các byte đó ghép thành độ dài, byte cao trước. Giá trị `ff` không được dùng.
- **Dạng không xác định (indefinite).** Byte `80`: header không ghi độ dài ([crypto/asn1/asn1_lib.c#L125-L127](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/asn1_lib.c#L125-L127)).

BER cho phép một độ dài có nhiều cách viết. X.690 mục 8.1.3.5 ghi: "it is a sender's option whether to use more length octets than the minimum necessary". DER thì không. [X.690 mục 10.1](https://www.itu.int/rec/T-REC-X.690-202102-I/en) ghi: "The definite form of length encoding shall be used, encoded in the minimum number of octets." Với bên đọc DER, điều đó thành ba quy tắc:

- Byte `80` là lỗi.
- Độ dài dưới 128 phải dùng dạng ngắn.
- Ở dạng dài, byte đầu tiên sau byte `8x` không được bằng `00`.

Bảng dưới lấy byte thật từ khóa ISRG Root X1 (mục 8) và từ hai file đột biến ở mục 9.6.

<div align="center">

| Byte length | Dạng | Độ dài | Trong DER |
|:---|:---|---:|:---|
| `0d` | ngắn | 13 | đúng |
| `82 02 22` | dài, 2 byte theo sau | 546 | đúng |
| `81 0d` | dài, 1 byte theo sau | 13 | sai, dưới 128 phải dùng dạng ngắn |
| `83 00 02 22` | dài, 3 byte theo sau | 546 | sai, thừa byte `00` |

</div>

Header dài 2 byte ở dạng ngắn. Ở dạng dài, header dài 2 byte cộng số byte theo sau, nên `82 02 22` cho header 4 byte. Đó là cột `hl=` của `openssl asn1parse` (mục 9.4).

Ràng buộc "chỉ một cách viết" có lý do: hash và chữ ký tính trên byte, không tính trên giá trị. Cùng một khóa mà viết bằng hai dãy byte khác nhau thì cho hai SHA-256 khác nhau (mục 9.6).

### 9.2. Thuật toán duyệt TLV

Bộ đọc giữ hai vị trí: `pos` là đầu phần tử đang đọc, `end` là điểm kết thúc của phần tử cha. Mỗi bước đọc header tại `pos` ra `hl` (độ dài header) và `len` (độ dài content). Nó kiểm phần tử nằm gọn trong cha, rồi chọn một trong hai cách đi tiếp:

$$
\begin{aligned}
&\text{check:} && \texttt{len} \le \texttt{end} - \texttt{pos} - \texttt{hl} \\
&\text{into:} && \texttt{end} \leftarrow \texttt{pos} + \texttt{hl} + \texttt{len}, \quad \texttt{pos} \leftarrow \texttt{pos} + \texttt{hl} \\
&\text{over:} && \texttt{pos} \leftarrow \texttt{pos} + \texttt{hl} + \texttt{len}
\end{aligned}
$$

- **Into** (đi vào) dùng cho SEQUENCE. Content của nó là các phần tử con, đọc bằng cùng vòng lặp với `end` mới.
- **Over** (đi qua) dùng cho phần tử không cần đọc. Bộ đọc certificate chẳng hạn đi qua các trường đứng trước subjectPublicKeyInfo trong tbsCertificate ([certificate.md](../../../network/application/tls/certificate/certificate.md) mục 2).
- Phép kiểm `check` chạy ở mọi bước, với `end` của cha chứ không phải của file. Thiếu nó, một length khai sai làm bộ đọc đọc lấn sang phần tử bên cạnh, hoặc ra ngoài buffer.
- Đọc xong các con thì phần tử con cuối phải kết thúc đúng tại `end` của cha. Còn byte thừa là lỗi.

Với SPKI RSA, thứ tự là: vào SPKI, vào AlgorithmIdentifier, đọc OID, đọc NULL, vào BIT STRING, vào RSAPublicKey, đọc $n$, đọc $e$. Parser ở mục 9.5 in đúng thứ tự này.

BIT STRING là kiểu primitive, nhưng trong SPKI content của nó chứa một cấu trúc DER khác. Byte đầu của content là số bit không dùng (unused bits) ở byte cuối, từ 0 tới 7 ([X.690 mục 8.6.2.2](https://www.itu.int/rec/T-REC-X.690-202102-I/en)). DER đòi mọi bit không dùng bằng 0 (X.690 mục 11.2.1). DER của RSAPublicKey là một dãy byte nguyên, nên không có bit nào không dùng, và byte đó phải là `00`. Vì vậy bộ đọc vào RSAPublicKey tại `pos + hl + 1` của BIT STRING. Với ISRG Root X1 đó là offset 24 (dòng `start` trong Output ở mục 9.4).

### 9.3. Chuyển byte thành số

Content của INTEGER là một số bù hai (two's complement), byte cao đứng trước (big-endian), theo [X.690 mục 8.3.3](https://www.itu.int/rec/T-REC-X.690-202102-I/en). Vì là số có dấu, số dương có bit cao của byte đầu bằng 1 phải có thêm byte `00` phía trước. X.690 mục 8.3.2 cấm chiều ngược lại: content dài hơn 1 byte thì 9 bit đầu không được toàn 0 hay toàn 1. Chuẩn giải thích: "These rules ensure that an integer value is always encoded in the smallest possible number of octets."

Hai INTEGER của ISRG Root X1 rơi vào hai trường hợp:

<div align="center">

| Phần tử | Content | Byte đầu của giá trị | Byte dấu `00` |
|:---|:---|:---|:---:|
| $n$ | 513 byte, `00 ad e8 24 73 ...` | `ad` = `1010 1101`, bit cao bằng 1 | cần |
| $e$ | 3 byte, `01 00 01` | `01`, bit cao bằng 0 | không cần |

</div>

Bỏ byte dấu, gọi $c_0, \ldots, c_{L-1}$ là $L$ byte còn lại. Giá trị là các byte đó ghép theo cơ số 256:

$$
v = \sum_{i=0}^{L-1} c_i \cdot 256^{\,L-1-i}, \qquad e = 1 \cdot 256^{2} + 0 \cdot 256^{1} + 1 \cdot 256^{0} = 65537
$$

Số bit của giá trị bằng $8(L-1)$ cộng số bit của byte đầu. Với $n$, $L = 512$ và byte đầu `ad` có bit cao bằng 1, nên $n$ dài $8 \cdot 511 + 8 = 4096$ bit. Parser ở mục 9.5 tính đúng hai con số này.

OpenSSL không đọc $n$ và $e$ bằng bộ đọc INTEGER tổng quát. Template `RSAPublicKey` khai hai trường kiểu `BIGNUM` ([crypto/rsa/rsa_asn1.c#L71-L74](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_asn1.c#L71-L74)). Hàm giải mã của kiểu đó, `bn_c2i`, chỉ gọi `BN_bin2bn` trên content ([crypto/asn1/x_bignum.c#L115-L128](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/x_bignum.c#L115-L128)). `BN_bin2bn` bỏ các byte 0 đầu, rồi đọc phần còn lại như số không dấu ([crypto/bn/bn_lib.c#L433-L476](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_lib.c#L433-L476)). Comment đầu file `x_bignum.c` ghi: "Currently it ignores the sign" ([L14-L19](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/x_bignum.c#L14-L19)). Bộ đọc `ASN1_INTEGER` thì khác: `c2i_ibuf` từ chối byte đệm thừa theo X.690 mục 8.3.2 ([crypto/asn1/a_int.c#L154-L195](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/a_int.c#L154-L195)). Mục 9.6 chạy cả hai bộ đọc trên cùng byte.

### 9.4. Đọc output của `openssl asn1parse`

`openssl asn1parse` in mỗi phần tử một dòng, theo đúng thứ tự duyệt ở mục 9.2. Mặc định lệnh đọc PEM ([man page 3.0](https://docs.openssl.org/3.0/man1/openssl-asn1parse/)). Script dưới đây chạy lệnh ba lần trên khóa ISRG Root X1: mặc định, với `-i`, và với `-strparse 19`. Sau đó nó kiểm phép cộng offset giữa các dòng.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Prints the openssl asn1parse lines of the ISRG Root X1 public key and checks the offset arithmetic.
# Run: bash asn1.sh   (needs example/ in the current directory)
pem=example/isrg-root-x1.pem
echo "--- asn1parse"
openssl asn1parse -in $pem | cut -c1-100 | sed 's/ *$//'
echo "--- asn1parse -i"
openssl asn1parse -in $pem -i | cut -c1-100 | sed 's/ *$//'
echo "--- asn1parse -strparse 19 -i"
openssl asn1parse -in $pem -strparse 19 -i | cut -c1-100 | sed 's/ *$//'
echo "--- offset + hl + l = offset of the next element at the same depth"
add() { printf '%-6s %-13s = %3d  %s\n' "$1" "$2" "$(($2))" "$3"; }
add OID "6 + 2 + 9" "NULL starts here (d=2)"
add AlgId "4 + 2 + 13" "BIT STRING starts here (d=1)"
add n "4 + 4 + 513" "e starts here (d=1, -strparse offsets)"
add SPKI "0 + 4 + 546" "end of SPKI; DER file has $(grep -v -- ----- $pem | base64 -d | wc -c) bytes"
add key "0 + 4 + 522" "end of RSAPublicKey; BIT STRING content 527 - 1 unused-bits byte = $((527 - 1))"
add start "19 + 4 + 1" "file offset of -strparse offset 0"
line=$(openssl asn1parse -in $pem -strparse 19 | sed -n 2p)
echo "full n line: ${#line} characters; value after the last colon: $(echo "$line" | cut -d: -f4 | tr -d '\n' | wc -c) hex digits"
echo "n content: 513 bytes = 1 sign byte 00 + $((513 - 1)) bytes; $((513 - 1)) * 2 = $(((513 - 1) * 2)) hex digits"
```

</details>

<details>
<summary>Output</summary>

```bash
bash asn1.sh
# -> --- asn1parse
# ->     0:d=0  hl=4 l= 546 cons: SEQUENCE
# ->     4:d=1  hl=2 l=  13 cons: SEQUENCE
# ->     6:d=2  hl=2 l=   9 prim: OBJECT            :rsaEncryption
# ->    17:d=2  hl=2 l=   0 prim: NULL
# ->    19:d=1  hl=4 l= 527 prim: BIT STRING
# -> --- asn1parse -i
# ->     0:d=0  hl=4 l= 546 cons: SEQUENCE
# ->     4:d=1  hl=2 l=  13 cons:  SEQUENCE
# ->     6:d=2  hl=2 l=   9 prim:   OBJECT            :rsaEncryption
# ->    17:d=2  hl=2 l=   0 prim:   NULL
# ->    19:d=1  hl=4 l= 527 prim:  BIT STRING
# -> --- asn1parse -strparse 19 -i
# ->     0:d=0  hl=4 l= 522 cons: SEQUENCE
# ->     4:d=1  hl=4 l= 513 prim:  INTEGER           :ADE82473F41437F39B9E2B57281C87BEDCB7DF38908C6E3CE65
# ->   521:d=1  hl=2 l=   3 prim:  INTEGER           :010001
# -> --- offset + hl + l = offset of the next element at the same depth
# -> OID    6 + 2 + 9     =  17  NULL starts here (d=2)
# -> AlgId  4 + 2 + 13    =  19  BIT STRING starts here (d=1)
# -> n      4 + 4 + 513   = 521  e starts here (d=1, -strparse offsets)
# -> SPKI   0 + 4 + 546   = 550  end of SPKI; DER file has 550 bytes
# -> key    0 + 4 + 522   = 526  end of RSAPublicKey; BIT STRING content 527 - 1 unused-bits byte = 526
# -> start  19 + 4 + 1    =  24  file offset of -strparse offset 0
# -> full n line: 1072 characters; value after the last colon: 1024 hex digits
# -> n content: 513 bytes = 1 sign byte 00 + 512 bytes; 512 * 2 = 1024 hex digits
```

</details>

Mỗi dòng được in bằng format `%5ld:d=%-2d hl=%ld l=%4ld %s` ([crypto/asn1/asn1_parse.c#L32-L44](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/asn1_parse.c#L32-L44)). Bảng dưới tách dòng thứ hai của Output thành từng phần.

<div align="center">

| Phần | Giá trị | Ý nghĩa |
|:---|:---|:---|
| offset | `4:` | vị trí byte tag, đếm từ đầu buffer đang parse, số thập phân |
| `d=` | `d=1` | độ sâu lồng nhau, SPKI là 0 |
| `hl=` | `hl=2` | độ dài header: 1 byte tag cộng các byte length |
| `l=` | `l=  13` | độ dài content, không tính header |
| `cons` hay `prim` | `cons:` | bit `0x20` của byte tag |
| kiểu, giá trị | `SEQUENCE` | tên kiểu; phần tử primitive có thêm giá trị sau dấu `:` |

</div>

- **`cons` thì asn1parse đi vào, `prim` thì không.** BIT STRING là `prim`, nên khóa nằm trong nó không hiện ở hai lệnh đầu.
- **`hl=4` là length dạng dài 2 byte** (`82 xx xx`), còn `hl=2` là dạng ngắn (mục 9.1).
- **`-i` chỉ thụt tên kiểu.** Mỗi mức `d=` thêm một dấu cách trước tên kiểu. Các cột số không đổi.
- **Offset + `hl` + `l` là offset của phần tử kế tiếp cùng độ sâu.** Đó là bước over ở mục 9.2. Với phần tử con cuối, tổng là điểm kết thúc của cha. SPKI kết thúc ở 0 + 4 + 546 = 550, đúng bằng kích thước file DER.
- **`-strparse 19` parse lại content của phần tử ở offset 19 như một buffer mới**, nên offset đếm lại từ 0 ([apps/asn1parse.c#L229-L263](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/asn1parse.c#L229-L263)). Content đã giải mã của BIT STRING không gồm byte unused-bits ([crypto/asn1/a_bitstr.c#L104-L122](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/a_bitstr.c#L104-L122)). Vì vậy offset 0 của `-strparse` là offset 19 + 4 + 1 = 24 trong file.
- **Giá trị $n$ in ra không có byte dấu.** Content dài 513 byte, nhưng asn1parse in 1024 chữ số hex, tức 512 byte. Lệnh giải mã INTEGER thành `ASN1_INTEGER` (đã bỏ byte đệm), rồi in dấu `-` nếu số âm và các byte trị tuyệt đối ([crypto/asn1/asn1_parse.c#L261-L279](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/asn1_parse.c#L261-L279)). Dòng đầy đủ dài 1072 ký tự, nên script cắt ở cột 100.

### 9.5. Bộ parse tự viết

Chương trình dưới đây là một bộ đọc SPKI RSA không dùng OpenSSL. Hàm `head` đọc header và kiểm length theo mục 9.1 và 9.2. Hàm `integer` kiểm INTEGER theo mục 9.3. Hàm `main` đi đúng thứ tự của SPKI RSA, in một dòng cho mỗi phần tử, rồi in $n$ và $e$. Gặp lỗi đầu tiên, chương trình in offset cùng lý do rồi dừng.

<details>
<summary>Code</summary>

```cpp
// Walks an RSA SubjectPublicKeyInfo in DER, rejects what DER forbids, prints n and e.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra spki.cpp -o spki && ./spki isrg.der
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

struct tlv { size_t off, hl, len, end; };
static std::vector<uint8_t> buf;

static void fail(size_t off, const char *msg) {
    printf("REJECT at offset %zu: %s\n", off, msg);
    exit(1);
}

// Reads the header at pos; the element must fit before end.
static tlv head(size_t pos, size_t end, uint8_t tag, const char *act) {
    if (end - pos < 2) fail(pos, "element missing or header cut short");
    if (buf[pos] != tag) fail(pos, "unexpected tag");
    size_t hl = 2, len = buf[pos + 1];
    if (len == 0x80) fail(pos, "indefinite length (0x80)");
    if (len > 0x80) {
        size_t cnt = len & 0x7f;
        if (cnt > 4) fail(pos, "more than 4 length bytes");
        if (end - pos - 2 < cnt) fail(pos, "length bytes past the end");
        if (buf[pos + 2] == 0) fail(pos, "long-form length starts with 00");
        len = 0;
        for (size_t i = 0; i < cnt; i++) len = len << 8 | buf[pos + 2 + i];
        if (len < 128) fail(pos, "long form used for a length below 128");
        hl += cnt;
    }
    if (len > end - pos - hl) fail(pos, "length larger than the remaining bytes");
    printf("off %4zu  tag %02x  hl %zu  len %4zu  %s\n", pos, tag, hl, len, act);
    return {pos, hl, len, pos + hl + len};
}

// Checks a positive minimal INTEGER; returns the offset of its magnitude.
static size_t integer(const tlv &t) {
    const uint8_t *c = &buf[t.off + t.hl];
    if (t.len == 0) fail(t.off, "empty INTEGER");
    if (c[0] & 0x80) fail(t.off, "negative INTEGER");
    if (t.len > 1 && c[0] == 0 && !(c[1] & 0x80)) fail(t.off, "INTEGER not minimal (extra 00)");
    size_t mag = t.off + t.hl + (c[0] == 0 ? 1 : 0);
    if (mag == t.end) fail(t.off, "zero INTEGER");
    return mag;
}

// Prints the bytes [from, to) in hex.
static void print_hex(size_t from, size_t to) {
    for (size_t i = from; i < to; i++) printf("%02x", buf[i]);
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    std::ifstream in(argv[1], std::ios::binary);
    buf.assign(std::istreambuf_iterator<char>(in), {});
    static const uint8_t rsa_oid[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01};
    tlv spki = head(0, buf.size(), 0x30, "into SubjectPublicKeyInfo");
    tlv alg = head(spki.off + spki.hl, spki.end, 0x30, "into AlgorithmIdentifier");
    tlv oid = head(alg.off + alg.hl, alg.end, 0x06, "read algorithm OID");
    if (oid.len != sizeof rsa_oid || memcmp(&buf[oid.off + oid.hl], rsa_oid, oid.len) != 0)
        fail(oid.off, "OID is not rsaEncryption");
    tlv nul = head(oid.end, alg.end, 0x05, "read parameters NULL");
    if (nul.len != 0) fail(nul.off, "NULL with content");
    if (nul.end != alg.end) fail(nul.end, "bytes left in AlgorithmIdentifier");
    tlv bits = head(alg.end, spki.end, 0x03, "into BIT STRING");
    if (bits.len < 1 || buf[bits.off + bits.hl] != 0) fail(bits.off, "unused-bits byte is not 0");
    if (bits.end != spki.end) fail(bits.end, "bytes left in SubjectPublicKeyInfo");
    if (spki.end != buf.size()) fail(spki.end, "bytes after SubjectPublicKeyInfo");
    tlv key = head(bits.off + bits.hl + 1, bits.end, 0x30, "into RSAPublicKey");
    tlv n = head(key.off + key.hl, key.end, 0x02, "read n");
    size_t n_mag = integer(n);
    tlv e = head(n.end, key.end, 0x02, "read e");
    size_t e_mag = integer(e);
    if (e.end != key.end) fail(e.end, "bytes left in RSAPublicKey");
    if (key.end != bits.end) fail(key.end, "bytes left in BIT STRING");
    if (e.end - e_mag > 8) fail(e.off, "e wider than 64 bits, not printed");
    size_t n_len = n.end - n_mag;
    int top = 8;
    while (top > 0 && !(buf[n_mag] >> (top - 1) & 1)) top--;
    printf("n: %zu bits, ", (n_len - 1) * 8 + top);
    if (n_len >= 4) {
        printf("first 4 bytes ");
        print_hex(n_mag, n_mag + 4);
        printf(", last 4 bytes ");
        print_hex(n.end - 4, n.end);
    } else {
        printf("bytes ");
        print_hex(n_mag, n.end);
    }
    printf("\n");
    uint64_t ev = 0;
    for (size_t i = e_mag; i < e.end; i++) ev = ev << 8 | buf[i];
    printf("e: %llu\nACCEPT\n", (unsigned long long)ev);
}
```

</details>

<details>
<summary>Output</summary>

```bash
grep -v -- ----- example/isrg-root-x1.pem | base64 -d > isrg.der
g++ -std=c++17 -O2 -Wall -Wextra spki.cpp -o spki && ./spki isrg.der
# -> off    0  tag 30  hl 4  len  546  into SubjectPublicKeyInfo
# -> off    4  tag 30  hl 2  len   13  into AlgorithmIdentifier
# -> off    6  tag 06  hl 2  len    9  read algorithm OID
# -> off   17  tag 05  hl 2  len    0  read parameters NULL
# -> off   19  tag 03  hl 4  len  527  into BIT STRING
# -> off   24  tag 30  hl 4  len  522  into RSAPublicKey
# -> off   28  tag 02  hl 4  len  513  read n
# -> off  545  tag 02  hl 2  len    3  read e
# -> n: 4096 bits, first 4 bytes ade82473, last 4 bytes f533434f
# -> e: 65537
# -> ACCEPT
openssl rsa -pubin -in example/isrg-root-x1.pem -noout -modulus | sed -E 's/^(Modulus=.{8}).*(.{8})$/\1...\2/'
# -> Modulus=ADE82473...F533434F
openssl pkey -pubin -in example/isrg-root-x1.pem -noout -text | grep -E 'Public-Key|Exponent'
# -> Public-Key: (4096 bit)
# -> Exponent: 65537 (0x10001)
```

</details>

Cột `off` là offset trong file. `hl` và `len` có nghĩa như `hl=` và `l=` của asn1parse. Năm offset đầu trùng năm dòng của lệnh asn1parse đầu tiên ở mục 9.4. Ba offset sau là offset của `-strparse` cộng 24: RSAPublicKey ở 24, $n$ ở 4 + 24 = 28, $e$ ở 521 + 24 = 545.

Bảng dưới liệt kê các quy tắc parser kiểm, mỗi quy tắc một thông báo riêng. Mục 9.6 dùng các thông báo này.

<div align="center">

| Quy tắc | Nguồn | Thông báo khi sai |
|:---|:---|:---|
| Đúng tag và đủ phần tử ở mỗi vị trí | RFC 5280 mục 4.1, RFC 3279 mục 2.3.1 | `unexpected tag`, `element missing or header cut short` |
| Length xác định | X.690 mục 10.1 | `indefinite length (0x80)` |
| Length tối giản | X.690 mục 10.1 | `long-form length starts with 00`, `long form used for a length below 128` |
| Length không vượt phần còn lại của cha | mục 9.2 | `length larger than the remaining bytes` |
| OID là rsaEncryption, tham số là `05 00` | RFC 3279 mục 2.3.1 | `OID is not rsaEncryption`, `unexpected tag` |
| Byte unused-bits bằng 0 | X.690 mục 11.2.1 (bit không dùng bằng 0); RSAPublicKey là dãy byte nguyên | `unused-bits byte is not 0` |
| INTEGER dương, tối giản | RFC 8017 mục 3.1, X.690 mục 8.3.2 | `negative INTEGER`, `zero INTEGER`, `INTEGER not minimal (extra 00)` |
| Không còn byte thừa | mục 9.2 | `bytes left in ...`, `bytes after SubjectPublicKeyInfo` |

</div>

[RFC 8017 mục 3.1](https://www.rfc-editor.org/rfc/rfc8017#section-3.1) định nghĩa cả $n$ và $e$ là "a positive integer", nên INTEGER âm hay bằng 0 là lỗi dù DER của nó hợp lệ. Thông báo `more than 4 length bytes` là giới hạn riêng của parser này, không phải của DER. Dòng `e wider than 64 bits` cũng vậy: parser chỉ in được $e$ vừa 64 bit.

Các lệnh `openssl` cuối Output dùng để so. Bốn byte đầu `ade82473` và bốn byte cuối `f533434f` của $n$ khớp đầu và cuối dòng `Modulus=`. Số bit 4096 và $e$ = 65537 khớp `openssl pkey -text`.

### 9.6. Phép kiểm của bên nhận

OpenSSL 3.0.2 không phải bộ đọc DER chặt. Nó từ chối OID lạ và length vượt phần còn lại. Nhưng nó nhận length không tối giản, tham số sai, INTEGER sai dấu hay thừa byte đệm, byte unused-bits khác 0, $e$ bằng 0 và byte thừa sau SPKI. Lab dưới đây chạy từng quy tắc trên file thật.

Script đầu tiên tạo 13 file từ DER của ISRG Root X1. Mỗi file sửa đúng một trường, rồi sửa lại length của các phần tử bao ngoài để chỉ trường đó sai. Output in kích thước, 34 byte đầu và 5 byte cuối của từng file.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Makes one mutated copy of isrg.der per case, fixing enclosing lengths so only the named field is wrong.
# Run: bash mutate.sh   (needs isrg.der in the current directory)
set -e
src=isrg.der
cut_at() { tail -c +$(($1 + 1)) "$src" | head -c "$2"; }   # bytes [off, off+len)
from() { tail -c +$(($1 + 1)) "$src"; }                     # bytes [off, end)
hex() { printf "$(echo "$1" | sed 's/\(..\)/\\x\1/g')"; }    # "3082" -> raw bytes

# 1: last OID byte 01 -> 7f gives 1.2.840.113549.1.1.127, an unknown OID
{ cut_at 0 16; hex 7f; from 17; } > m01-oid.der
# 2: NULL parameters removed; AlgorithmIdentifier 13 -> 11, outer 546 -> 544
{ hex 30820220300b; cut_at 6 11; from 19; } > m02-no-null.der
# 3: NULL (05 00) replaced by an empty OCTET STRING (04 00)
{ cut_at 0 17; hex 0400; from 19; } > m03-octet.der
# 4a: AlgorithmIdentifier length in long form 81 0d; outer 546 -> 547
{ hex 30820223; hex 30810d; from 6; } > m04a-long13.der
# 4b: outer length with a leading zero byte: 83 00 02 22
{ hex 3083000222; from 4; } > m04b-zero-len.der
# 5a, 5b: outer length one too long (547) and one too short (545)
{ hex 30820223; from 4; } > m05a-len-plus1.der
{ hex 30820221; from 4; } > m05b-len-minus1.der
# 6: extra 00 before n; n 513 -> 514, RSAPublicKey 522 -> 523, BIT STRING 527 -> 528, outer -> 547
{ hex 30820223; cut_at 4 15; hex 03820210; hex 00; hex 3082020b; hex 0282020200; from 32; } > m06-extra-00.der
# 7: sign byte of n removed; n 513 -> 512, RSAPublicKey -> 521, BIT STRING -> 526, outer -> 545
{ hex 30820221; cut_at 4 15; hex 0382020e; hex 00; hex 30820209; hex 02820200; from 33; } > m07-negative.der
# 8: BIT STRING unused-bits byte 00 -> 01
{ cut_at 0 23; hex 01; from 24; } > m08-unused1.der
# 9: two bytes appended after the SPKI
{ cat "$src"; hex 0000; } > m09-trailing.der
# 10: last byte removed
head -c $(($(stat -c %s "$src") - 1)) "$src" > m10-truncated.der
# 11: e = 0 as 02 01 00; RSAPublicKey 522 -> 520, BIT STRING 527 -> 525, outer -> 544
{ hex 30820220; cut_at 4 15; hex 0382020d; hex 00; hex 30820208; cut_at 28 517; hex 020100; } > m11-e-zero.der

# Size, first 34 bytes and last 5 bytes of the original and of each mutation
hexof() { od -An -tx1 -v | tr -d ' \n'; }
for f in "$src" m*.der; do
    printf '%-19s %3d  %s .. %s\n' "$f" "$(stat -c %s "$f")" "$(head -c 34 "$f" | hexof)" "$(tail -c 5 "$f" | hexof)"
done
# Hex length fields used above, in decimal
for g in "0220 0221 0222 0223 020d 020e 020f 0210" "0200 0201 0202 0208 0209 020a 020b"; do
    echo "lengths:$(for h in $g; do printf ' %s=%d' $h $((16#$h)); done)"
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash mutate.sh
# -> isrg.der            550  30820222300d06092a864886f70d01010105000382020f003082020a0282020100ad .. 0203010001
# -> m01-oid.der         550  30820222300d06092a864886f70d01017f05000382020f003082020a0282020100ad .. 0203010001
# -> m02-no-null.der     548  30820220300b06092a864886f70d0101010382020f003082020a0282020100ade824 .. 0203010001
# -> m03-octet.der       550  30820222300d06092a864886f70d01010104000382020f003082020a0282020100ad .. 0203010001
# -> m04a-long13.der     551  3082022330810d06092a864886f70d01010105000382020f003082020a0282020100 .. 0203010001
# -> m04b-zero-len.der   551  3083000222300d06092a864886f70d01010105000382020f003082020a0282020100 .. 0203010001
# -> m05a-len-plus1.der  550  30820223300d06092a864886f70d01010105000382020f003082020a0282020100ad .. 0203010001
# -> m05b-len-minus1.der 550  30820221300d06092a864886f70d01010105000382020f003082020a0282020100ad .. 0203010001
# -> m06-extra-00.der    551  30820223300d06092a864886f70d010101050003820210003082020b028202020000 .. 0203010001
# -> m07-negative.der    549  30820221300d06092a864886f70d01010105000382020e003082020902820200ade8 .. 0203010001
# -> m08-unused1.der     550  30820222300d06092a864886f70d01010105000382020f013082020a0282020100ad .. 0203010001
# -> m09-trailing.der    552  30820222300d06092a864886f70d01010105000382020f003082020a0282020100ad .. 0100010000
# -> m10-truncated.der   549  30820222300d06092a864886f70d01010105000382020f003082020a0282020100ad .. 4f02030100
# -> m11-e-zero.der      548  30820220300d06092a864886f70d01010105000382020d00308202080282020100ad .. 434f020100
# -> lengths: 0220=544 0221=545 0222=546 0223=547 020d=525 020e=526 020f=527 0210=528
# -> lengths: 0200=512 0201=513 0202=514 0208=520 0209=521 020a=522 020b=523
```

</details>

Mỗi dòng đọc bằng cách so với dòng `isrg.der`. Hai dòng `lengths:` cuối đổi các length hex sang thập phân.

- `m01`: byte cuối của OID, ở offset 16, đổi `01` thành `7f`. OID thành 1.2.840.113549.1.1.127, không có trong bảng OID của OpenSSL.
- `m02`: bỏ `05 00`. AlgorithmIdentifier từ `0d` thành `0b`, SPKI từ `0222` thành `0220`.
- `m03`: `05 00` thành `04 00`, một OCTET STRING rỗng.
- `m04a`, `m04b`: hai length không tối giản ở bảng mục 9.1, `30 81 0d` và `30 83 00 02 22`.
- `m05a`, `m05b`: chỉ sửa length của SPKI thành 547 và 545, file vẫn 550 byte.
- `m06`: thêm một `00` trước $n$, content của $n$ thành `00 00 ad ...`.
- `m07`: bỏ byte dấu của $n$, content bắt đầu bằng `ad`. Theo DER, đó là một số âm.
- `m08`: byte unused-bits ở offset 23 đổi từ `00` thành `01`.
- `m09`: thêm `00 00` sau SPKI. `m10`: bỏ byte cuối.
- `m11`: $e$ từ `02 03 01 00 01` thành `02 01 00`, tức $e = 0$. RSAPublicKey từ `020a` thành `0208`, BIT STRING từ `020f` thành `020d`, SPKI từ `0222` thành `0220`.

Chương trình thứ hai gọi `d2i_PUBKEY`, hàm đọc SPKI DER của OpenSSL 3.0. Nó in mọi lỗi trong hàng đợi lỗi (error queue), mỗi lỗi một dòng `hàm: lý do`.

<details>
<summary>Code</summary>

```cpp
// Loads a DER SubjectPublicKeyInfo with d2i_PUBKEY and prints the full OpenSSL error queue.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra d2i.cpp -o d2i -lcrypto && ./d2i isrg.der
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    std::ifstream in(argv[1], std::ios::binary);
    std::vector<unsigned char> buf(std::istreambuf_iterator<char>(in), {});
    const unsigned char *p = buf.data();
    EVP_PKEY *key = d2i_PUBKEY(nullptr, &p, (long)buf.size());
    if (key != nullptr) {
        printf("d2i_PUBKEY OK: %d-bit %s key, consumed %ld of %zu bytes\n", EVP_PKEY_get_bits(key),
               EVP_PKEY_get0_type_name(key), (long)(p - buf.data()), buf.size());
        EVP_PKEY_free(key);
        return 0;
    }
    printf("d2i_PUBKEY failed\n");
    const char *func = nullptr;
    unsigned long err;
    while ((err = ERR_get_error_all(nullptr, nullptr, &func, nullptr, nullptr)) != 0)
        printf("  %s: %s\n", func, ERR_reason_error_string(err));
    return 1;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra d2i.cpp -o d2i -lcrypto && ./d2i isrg.der; ./d2i m01-oid.der
# -> d2i_PUBKEY OK: 4096-bit RSA key, consumed 550 of 550 bytes
# -> d2i_PUBKEY failed
# ->   X509_PUBKEY_get0: decode error
```

</details>

`d2i_PUBKEY` và lệnh `openssl pkey` đi tới cùng một bộ giải mã. `d2i_PUBKEY` parse khung SPKI bằng template ASN.1 ([crypto/x509/x_pubkey.c#L63-L66](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/x509/x_pubkey.c#L63-L66)), rồi giao phần khóa cho decoder RSA. Decoder đó gọi `d2i_RSA_PUBKEY` ([decode_der2key.c#L510](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/decode_der2key.c#L510)), và cuối cùng tới `rsa_pub_decode` ([crypto/rsa/rsa_ameth.c#L73-L87](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ameth.c#L73-L87)). Lệnh CLI tới cùng decoder qua OSSL_STORE ([decode_der2key.c#L176-L249](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/decode_der2key.c#L176-L249)). Hai đường chỉ khác nhau ở cách báo lỗi và ở byte thừa (ca 9).

Script cuối chạy ba bộ đọc trên mỗi file: CLI `openssl pkey` (exit code và dòng lỗi đầu tiên), `d2i_PUBKEY`, và parser ở mục 9.5. Với file OpenSSL nhận, script in khóa đọc được. Nó cũng mã hóa lại khóa đó ra DER rồi so với file, từng byte bằng `cmp` và qua 16 chữ số hex đầu của SHA-256.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Runs three DER readers on each file given: the openssl CLI, d2i_PUBKEY (./d2i) and the own parser (./spki).
# For each file OpenSSL accepts, re-encodes it and compares bytes and SHA-256.
# Run: bash verdict.sh m01-oid.der ...   (after building d2i and spki and running mutate.sh)
for f in "$@"; do
    echo "== $f ($(stat -c %s $f) bytes)"
    openssl pkey -pubin -inform DER -in $f -noout 2> cli.err
    rc=$?
    err=$(grep -m1 ':error:' cli.err | cut -d: -f5,6)
    echo "   cli: exit $rc${err:+, $err}"
    ./d2i $f | sed 's/^/   d2i: /'
    echo "   own: $(./spki $f | tail -1)"
    if [ $rc -eq 0 ]; then
        echo "   cli: $(openssl pkey -pubin -inform DER -in $f -noout -text | grep -E 'Public-Key|Exponent' | paste -sd ' ')"
        openssl pkey -pubin -inform DER -in $f -outform DER -out re.der
        if cmp -s $f re.der; then same=same; else same=differs; fi
        echo "   re-encoded DER $same; sha256 file $(sha256sum < $f | cut -c1-16)," \
             "re-encoded $(sha256sum < re.der | cut -c1-16)"
    fi
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash verdict.sh isrg.der m01-oid.der m02-no-null.der m03-octet.der m04a-long13.der m04b-zero-len.der m05a-len-plus1.der m05b-len-minus1.der
# -> == isrg.der (550 bytes)
# ->    cli: exit 0
# ->    d2i: d2i_PUBKEY OK: 4096-bit RSA key, consumed 550 of 550 bytes
# ->    own: ACCEPT
# ->    cli: Public-Key: (4096 bit) Exponent: 65537 (0x10001)
# ->    re-encoded DER same; sha256 file 0b9fa5a59eed715c, re-encoded 0b9fa5a59eed715c
# -> == m01-oid.der (550 bytes)
# ->    cli: exit 1, ossl_store_handle_load_result:unsupported
# ->    d2i: d2i_PUBKEY failed
# ->    d2i:   X509_PUBKEY_get0: decode error
# ->    own: REJECT at offset 6: OID is not rsaEncryption
# -> == m02-no-null.der (548 bytes)
# ->    cli: exit 0
# ->    d2i: d2i_PUBKEY OK: 4096-bit RSA key, consumed 548 of 548 bytes
# ->    own: REJECT at offset 17: element missing or header cut short
# ->    cli: Public-Key: (4096 bit) Exponent: 65537 (0x10001)
# ->    re-encoded DER differs; sha256 file d705daaf825b5e45, re-encoded 0b9fa5a59eed715c
# -> == m03-octet.der (550 bytes)
# ->    cli: exit 0
# ->    d2i: d2i_PUBKEY OK: 4096-bit RSA key, consumed 550 of 550 bytes
# ->    own: REJECT at offset 17: unexpected tag
# ->    cli: Public-Key: (4096 bit) Exponent: 65537 (0x10001)
# ->    re-encoded DER differs; sha256 file 9504bec4288fa3d3, re-encoded 0b9fa5a59eed715c
# -> == m04a-long13.der (551 bytes)
# ->    cli: exit 0
# ->    d2i: d2i_PUBKEY OK: 4096-bit RSA key, consumed 551 of 551 bytes
# ->    own: REJECT at offset 4: long form used for a length below 128
# ->    cli: Public-Key: (4096 bit) Exponent: 65537 (0x10001)
# ->    re-encoded DER differs; sha256 file b906f5c7d9b38076, re-encoded 0b9fa5a59eed715c
# -> == m04b-zero-len.der (551 bytes)
# ->    cli: exit 0
# ->    d2i: d2i_PUBKEY OK: 4096-bit RSA key, consumed 551 of 551 bytes
# ->    own: REJECT at offset 0: long-form length starts with 00
# ->    cli: Public-Key: (4096 bit) Exponent: 65537 (0x10001)
# ->    re-encoded DER differs; sha256 file 41fb9c539141089f, re-encoded 0b9fa5a59eed715c
# -> == m05a-len-plus1.der (550 bytes)
# ->    cli: exit 1
# ->    d2i: d2i_PUBKEY failed
# ->    d2i:   ASN1_get_object: too long
# ->    d2i:   asn1_check_tlen: bad object header
# ->    d2i:   asn1_item_embed_d2i: nested asn1 error
# ->    own: REJECT at offset 0: length larger than the remaining bytes
# -> == m05b-len-minus1.der (550 bytes)
# ->    cli: exit 1, ossl_store_handle_load_result:unsupported
# ->    d2i: d2i_PUBKEY failed
# ->    d2i:   ASN1_get_object: too long
# ->    d2i:   asn1_check_tlen: bad object header
# ->    d2i:   asn1_d2i_ex_primitive: nested asn1 error
# ->    d2i:   asn1_template_noexp_d2i: nested asn1 error
# ->    own: REJECT at offset 19: length larger than the remaining bytes
bash verdict.sh m06-extra-00.der m07-negative.der m08-unused1.der m09-trailing.der m10-truncated.der m11-e-zero.der
# -> == m06-extra-00.der (551 bytes)
# ->    cli: exit 0
# ->    d2i: d2i_PUBKEY OK: 4096-bit RSA key, consumed 551 of 551 bytes
# ->    own: REJECT at offset 28: INTEGER not minimal (extra 00)
# ->    cli: Public-Key: (4096 bit) Exponent: 65537 (0x10001)
# ->    re-encoded DER differs; sha256 file 66e0aa0a78e8d878, re-encoded 0b9fa5a59eed715c
# -> == m07-negative.der (549 bytes)
# ->    cli: exit 0
# ->    d2i: d2i_PUBKEY OK: 4096-bit RSA key, consumed 549 of 549 bytes
# ->    own: REJECT at offset 28: negative INTEGER
# ->    cli: Public-Key: (4096 bit) Exponent: 65537 (0x10001)
# ->    re-encoded DER differs; sha256 file 785dd6d4b83d0a1f, re-encoded 0b9fa5a59eed715c
# -> == m08-unused1.der (550 bytes)
# ->    cli: exit 0
# ->    d2i: d2i_PUBKEY OK: 4096-bit RSA key, consumed 550 of 550 bytes
# ->    own: REJECT at offset 19: unused-bits byte is not 0
# ->    cli: Public-Key: (4096 bit) Exponent: 65536 (0x10000)
# ->    re-encoded DER differs; sha256 file 07a98d2fe1fdaab4, re-encoded 80450166df4c7870
# -> == m09-trailing.der (552 bytes)
# ->    cli: exit 0
# ->    d2i: d2i_PUBKEY OK: 4096-bit RSA key, consumed 550 of 552 bytes
# ->    own: REJECT at offset 550: bytes after SubjectPublicKeyInfo
# ->    cli: Public-Key: (4096 bit) Exponent: 65537 (0x10001)
# ->    re-encoded DER differs; sha256 file d0244f51864f1e8e, re-encoded 0b9fa5a59eed715c
# -> == m10-truncated.der (549 bytes)
# ->    cli: exit 1
# ->    d2i: d2i_PUBKEY failed
# ->    d2i:   ASN1_get_object: too long
# ->    d2i:   asn1_check_tlen: bad object header
# ->    d2i:   asn1_item_embed_d2i: nested asn1 error
# ->    own: REJECT at offset 0: length larger than the remaining bytes
# -> == m11-e-zero.der (548 bytes)
# ->    cli: exit 0
# ->    d2i: d2i_PUBKEY OK: 4096-bit RSA key, consumed 548 of 548 bytes
# ->    own: REJECT at offset 545: zero INTEGER
# ->    cli: Public-Key: (4096 bit) Exponent: 0
# ->    re-encoded DER same; sha256 file c3d8104605cc91cc, re-encoded c3d8104605cc91cc
openssl asn1parse -inform DER -in m06-extra-00.der -strparse 19 | sed -n 2p | cut -c1-80
# ->     4:d=1  hl=4 l= 514 prim: INTEGER           :BAD INTEGER:[0000ADE82473F41437F
openssl asn1parse -inform DER -in m07-negative.der -strparse 19 | sed -n 2p | cut -c1-80
# ->     4:d=1  hl=4 l= 512 prim: INTEGER           :-5217DB8C0BEBC80C6461D4A8D7E3784
```

</details>

Bảng dưới tóm tắt 13 ca. Cột cuối là quy tắc mà file vi phạm.

<div align="center">

| Ca | OpenSSL 3.0.2 | Parser mục 9.5 | Quy tắc bị vi phạm |
|:---|:---:|:---:|:---|
| 1 OID lạ | từ chối | từ chối | OID phải là thuật toán đã biết |
| 2 thiếu NULL | nhận | từ chối | RFC 3279 mục 2.3.1 |
| 3 OCTET STRING thay NULL | nhận | từ chối | RFC 3279 mục 2.3.1 |
| 4a `81 0d`, 4b `83 00 02 22` | nhận | từ chối | X.690 mục 10.1 |
| 5a length SPKI 547, 5b length SPKI 545 | từ chối | từ chối | length vượt phần còn lại |
| 6 thừa `00` trước $n$ | nhận | từ chối | X.690 mục 8.3.2 |
| 7 $n$ mất byte dấu | nhận | từ chối | RFC 8017 mục 3.1 |
| 8 unused bits bằng 1 | nhận, $e$ thành 65536 | từ chối | X.690 mục 11.2.1 (bit không dùng bằng 0); RSAPublicKey là dãy byte nguyên |
| 9 byte thừa sau SPKI | nhận | từ chối | không còn byte thừa |
| 10 file cụt 1 byte | từ chối | từ chối | length vượt phần còn lại |
| 11 $e = 0$ | nhận, in `Exponent: 0` | từ chối | RFC 8017 mục 3.1 |

</div>

**OID lạ (ca 1): OpenSSL chặt.** `d2i_PUBKEY` parse được khung, nhưng `EVP_PKEY_set_type` không tìm thấy phương thức cho OID ([x_pubkey.c#L423-L426](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/x509/x_pubkey.c#L423-L426)). Lỗi của bước giải mã này bị xóa bằng `ERR_pop_to_mark` ([L230](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/x509/x_pubkey.c#L230)). Dòng lỗi duy nhất còn lại là `decode error`, sinh ra khi `X509_PUBKEY_get0` thấy chưa có khóa ([L456-L459](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/x509/x_pubkey.c#L456-L459)). Ở CLI, không decoder nào cho ra khóa, nên OSSL_STORE báo `unsupported` ([crypto/store/store_result.c#L150-L151](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/store/store_result.c#L150-L151)).

**Length vượt phần còn lại (ca 5a, 5b, 10): OpenSSL chặt.** `ASN1_get_object` so length với số byte còn lại và báo `too long` ([crypto/asn1/asn1_lib.c#L94-L101](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/asn1_lib.c#L94-L101)). `asn1_check_tlen` đổi kết quả đó thành `bad object header` ([crypto/asn1/tasn_dec.c#L1177-L1180](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/tasn_dec.c#L1177-L1180)). Mỗi tầng template bao ngoài thêm một dòng `nested asn1 error`.

- Ca 5a và 10: lỗi nằm ở header SPKI, offset 0. CLI trả exit 1 mà không in dòng lý do. Bước đọc DER của CLI đòi đủ số byte mà header khai, và gặp hết file trước ([crypto/asn1/a_d2i_fp.c#L188-L217](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/a_d2i_fp.c#L188-L217)). Decoder vì thế không có dữ liệu để thử ([decode_der2key.c#L203-L205](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/encode_decode/decode_der2key.c#L203-L205)).
- Ca 5b: header SPKI hợp lệ, vì 545 không vượt 546 byte còn lại. Nhưng BIT STRING bên trong vẫn khai 527 byte, nên vượt điểm kết thúc mới của SPKI 1 byte. Lỗi vì thế nằm ở BIT STRING, offset 19, cả ở OpenSSL ([tasn_dec.c#L749-L753](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/tasn_dec.c#L749-L753)) lẫn ở parser mục 9.5.

**Length không tối giản (ca 4a, 4b): OpenSSL lỏng theo BER.** `asn1_get_length` đọc dạng dài mà không kiểm giá trị có dưới 128 không, và tự bỏ các byte 0 đầu ([crypto/asn1/asn1_lib.c#L129-L147](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/asn1_lib.c#L129-L147)). BER cho phép cả hai cách viết (mục 9.1), DER thì không.

**Tham số thuật toán (ca 2, 3): OpenSSL không kiểm.** Template `X509_ALGOR` khai `parameter` là `ASN1_OPT(..., ASN1_ANY)` ([crypto/asn1/x_algor.c#L18-L21](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/x_algor.c#L18-L21)): được vắng mặt, và được mang kiểu bất kỳ. Sau đó `ossl_rsa_param_decode` trả 1 ngay khi OID không phải RSASSA-PSS, không nhìn tham số ([crypto/rsa/rsa_backend.c#L540-L542](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_backend.c#L540-L542)). Chỉ với OID id-RSASSA-PSS (mục 8), hàm mới đọc tham số: vắng mặt thì nhận, có mặt thì phải là SEQUENCE RSASSA-PSS-params ([L543-L553](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_backend.c#L543-L553)).

**INTEGER (ca 6, 7): OpenSSL lỏng hơn cả BER.** $n$ đi qua `BN_bin2bn` (mục 9.3). Ở ca 6, byte 0 thừa bị bỏ. Ở ca 7, `ad ...` được đọc như số không dấu. Cả hai cho đúng $n$ cũ, và `openssl pkey -text` in khóa 4096 bit.

- Hai lệnh `asn1parse` cuối Output đọc cùng byte bằng `ASN1_INTEGER`. Ca 6 bị báo `BAD INTEGER`, vì byte đệm sai ([crypto/asn1/a_int.c#L191-L195](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/a_int.c#L191-L195)). Ca 7 được in thành số âm `-5217DB8C...`.
- Trong cùng một thư viện, bộ đọc INTEGER tổng quát từ chối ca 6, còn bộ đọc khóa RSA thì nhận. Quy tắc 8.3.2 nằm trong phần BER của X.690, nên ca 6 sai cả theo BER.
- Ca 7 là DER hợp lệ của một số âm. OpenSSL không từ chối khóa có $n$ âm, mà đọc ra một số dương khác với giá trị DER mã hóa.

**Unused bits (ca 8): OpenSSL đổi khóa mà không báo lỗi.** `ossl_c2i_ASN1_BIT_STRING` chỉ từ chối số unused bits lớn hơn 7 ([crypto/asn1/a_bitstr.c#L104-L108](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/a_bitstr.c#L104-L108)). Rồi nó xóa các bit không dùng ở byte cuối bằng `s[len - 1] &= (0xff << i)` ([L123](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/a_bitstr.c#L123)). Byte cuối của BIT STRING là byte cuối của $e$. Với $i = 1$, byte đó từ `01` thành `00`, nên $e$ từ `01 00 01` thành `01 00 00`. CLI in `Exponent: 65536 (0x10000)`. DER mã hóa lại có SHA-256 `80450166df4c7870`, khác khóa gốc: đó là một khóa khác.

**Byte thừa (ca 9): việc của bên gọi.** `d2i_PUBKEY` đọc một phần tử, tiến con trỏ, và báo `consumed 550 of 552 bytes`. CLI cũng nhận, vì bước đọc DER chỉ lấy đúng một đối tượng theo length trong header ([crypto/asn1/a_d2i_fp.c#L109-L217](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/a_d2i_fp.c#L109-L217)). Code gọi `d2i_PUBKEY` phải tự so con trỏ sau khi đọc với cuối buffer.

**$e = 0$ (ca 11): DER đúng, giá trị sai.** `02 01 00` là DER hợp lệ của số 0. Template RSAPublicKey đọc $e$ bằng `BN_bin2bn`, không kiểm dấu hay giá trị ([crypto/asn1/x_bignum.c#L115-L128](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/x_bignum.c#L115-L128)), nên `openssl pkey -text` in `Exponent: 0`. Mã hóa lại cho đúng các byte của file, vì `bn_i2c` viết số 0 thành đúng một byte `00` ([L102-L112](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1/x_bignum.c#L102-L112)). Phép so byte của script vì vậy không bắt được ca này. Chỉ phép kiểm giá trị theo RFC 8017 mục 3.1, như parser ở mục 9.5, mới từ chối nó.

> **Một khóa, nhiều fingerprint.** Chín file OpenSSL nhận đều có SHA-256 khác file gốc. Mã hóa lại thì bảy file cho đúng DER gốc `0b9fa5a59eed715c`, còn ca 8 và ca 11 cho một khóa khác. Bên băm byte nhận được và bên băm khóa đã giải mã sẽ ra hai fingerprint khác nhau cho cùng một khóa (mục 13).

Muốn chặt như DER khi dùng OpenSSL thì làm đúng phép so của script: mã hóa lại khóa vừa đọc, so từng byte với input, khác thì từ chối. Phép so này từ chối 8 trên 9 file mà OpenSSL nhận. Ca 11 lọt qua vì nó là DER đúng của một giá trị sai, nên bên nhận còn phải kiểm giá trị của $e$, ví dụ chỉ nhận 65537 như ở mục 4.3. Bộ parse lỏng ở DigestInfo của chữ ký thì có hậu quả nặng hơn: giả mạo được chữ ký (mục 10.6).

## 10. Xác minh chữ ký

Bên xác minh có public key $(n, e)$, thông điệp $M$ và chữ ký $S$, một chuỗi $k$ byte ($k$ là số byte của $n$, mục 3). Theo RFC 8017, $S$ là chuỗi byte, còn $s$ là số nguyên mà các byte đó biểu diễn (bước OS2IP ở mục 10.1). Bên xác minh mở chữ ký bằng $e$ ra một khối $EM$, tự dựng lại khối $EM'$ từ $M$, rồi so hai khối. Chữ ký hợp lệ khi hai khối trùng từng byte ([RFC 8017 mục 8.2.2](https://www.rfc-editor.org/rfc/rfc8017#section-8.2.2)). Mục 10.1 tới 10.6 đi qua các bước đó với PKCS#1 v1.5. Mục 10.7 làm lại với RSA-PSS, và mục 10.8 gói tất cả vào code.

### 10.1. Phép kiểm RSAVP1

Bước 1 và 2 của RFC 8017 mục 8.2.2 biến chữ ký thành khối $EM$. Bước 2 gọi phép toán RSAVP1 ([RFC 8017 mục 5.2.2](https://www.rfc-editor.org/rfc/rfc8017#section-5.2.2)):

$$
\begin{aligned}
&\text{1. length:} && |S| = k \text{ bytes} \\
&\text{2a. OS2IP:} && s = \text{the integer whose big-endian bytes are } S \\
&\text{2b. RSAVP1:} && 0 \le s \le n - 1, \quad m = s^{e} \bmod n \\
&\text{2c. I2OSP:} && EM = m \text{ written as exactly } k \text{ bytes, zeros on the left}
\end{aligned}
$$

- **Độ dài đúng $k$ byte.** $k$ là số byte của $n$ (mục 3). Chữ ký dài hay ngắn hơn bị từ chối trước mọi phép tính, với kết quả "invalid signature".
- **$s$ nhỏ hơn $n$.** RFC gọi lỗi này là "signature representative out of range". Thiếu phép kiểm này thì $s$ và $s - n$ cho cùng một $m$, vì $(s - n)^{e} \equiv s^{e} \pmod n$. Một thông điệp khi đó có hai chữ ký khác byte mà đều hợp lệ.
- **$EM$ dài đúng $k$ byte.** I2OSP thêm byte 0 bên trái cho đủ $k$ byte, nên byte đầu của $EM$ là `00` (mục 10.2).

Phép kiểm RSAVP1 chỉ cần $n$ và $e$, không cần biết $M$. Các bước sau so $EM$ với $M$.

### 10.2. Cấu trúc EM của PKCS#1 v1.5

[RFC 8017 mục 9.2](https://www.rfc-editor.org/rfc/rfc8017#section-9.2) định nghĩa khối $EM$ dài $k$ byte:

$$
EM = \texttt{0x00} \,\|\, \texttt{0x01} \,\|\, PS \,\|\, \texttt{0x00} \,\|\, T
$$

- $T$ là DER của một DigestInfo: tên hàm hash và giá trị hash $H$ của thông điệp.
- $PS$ gồm $k - |T| - 3$ byte `ff`. RFC đòi $k \ge |T| + 11$, nên "The length of PS will be at least 8 octets".
- Byte `00` sau $PS$ là dấu ngăn (separator): bên đọc biết $T$ bắt đầu ở byte ngay sau nó.
- Byte đầu `00` làm $EM$ nhỏ hơn $256^{k-1}$. $n$ có đúng $k$ byte với byte đầu khác 0, nên $EM$ luôn nhỏ hơn $n$.

DigestInfo là một cấu trúc ASN.1, mã hóa bằng DER như SPKI (mục 9):

$$
\begin{aligned}
&\texttt{DigestInfo ::= SEQUENCE \{ digestAlgorithm AlgorithmIdentifier, digest OCTET STRING \}}
\end{aligned}
$$

Với một hàm hash cố định, mọi byte của $T$ trước $H$ là hằng số. Note 1 của RFC 8017 mục 9.2 liệt kê chúng. Với SHA-256 là 19 byte `30 31 30 0d 06 09 60 86 48 01 65 03 04 02 01 05 00 04 20`:

<div align="center">

| Byte | Phần tử | Ý nghĩa |
|:---|:---|:---|
| `30 31` | SEQUENCE | DigestInfo, content 49 byte |
| `30 0d` | SEQUENCE | AlgorithmIdentifier, content 13 byte |
| `06 09 60 86 48 01 65 03 04 02 01` | OBJECT IDENTIFIER | id-sha256 |
| `05 00` | NULL | tham số của hàm hash |
| `04 20` | OCTET STRING | 32 byte $H$ theo sau |

</div>

Ô tham số ở đây là `05 00`. [RFC 8017 phụ lục B.1](https://www.rfc-editor.org/rfc/rfc8017#appendix-B.1) cho phép hàm hash SHA bỏ trống ô này trong AlgorithmIdentifier nói chung. Riêng trong DigestInfo của EMSA-PKCS1-v1_5 thì nó "shall have a value of type NULL".

Hình dưới vẽ $EM$ của chữ ký mà ISRG Root X1 ($k = 512$) đặt trên certificate R11, với offset thật lấy từ mục 10.3.

<p align="center">
  <img src="images/em_layout.svg" alt="Khối EM 512 byte của PKCS#1 v1.5. Offset 0 và 1 là 00 01. Từ offset 2 tới 459 là PS gồm 458 byte ff. Offset 460 là byte ngăn 00. Từ offset 461 là 19 byte đầu của DigestInfo cho SHA-256, rồi từ offset 480 tới 511 là 32 byte hash H">
</p>

Phần thay đổi theo độ dài khóa chỉ là $PS$. Với SHA-256, $PS$ dài $k - 54$ byte: 202 byte khi $k = 256$, 458 byte khi $k = 512$. Dòng `EM layout` ở Output thứ ba của mục 10.3 tính hai con số này.

### 10.3. Kiểm một chữ ký thật

Ví dụ dùng chữ ký thật: ISRG Root X1 ký certificate trung gian R11 của Let's Encrypt. Phần được ký là tbsCertificate, phần tử đầu tiên của certificate ([certificate.md](../../../network/application/tls/certificate/certificate.md) mục 2). Script dưới đây tách nó và chữ ký ra hai file.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Splits the Let's Encrypt R11 certificate into the signed bytes (r11_tbs.der)
# and the signature (r11_sig.bin) of ISRG Root X1. Run: bash r11_extract.sh
set -e
openssl x509 -in example/lets-encrypt-r11.pem -outform DER -out r11.der
total=$(stat -c %s r11.der)
echo "r11.der: $total bytes"

# tbsCertificate is the first element inside the outer SEQUENCE (offset 4).
openssl asn1parse -inform DER -in r11.der -strparse 4 -noout -out r11_tbs.der
tbs_len=$(stat -c %s r11_tbs.der)
tbs_end=$((4 + tbs_len))
echo "r11_tbs.der: $tbs_len bytes = offsets 4..$((tbs_end - 1)), first 4 bytes $(head -c 4 r11_tbs.der | xxd -p)"
same=$(head -c $tbs_end r11.der | tail -c $tbs_len | cmp -s - r11_tbs.der && echo yes || echo no)
echo "r11.der bytes 4..$((tbs_end - 1)) equal r11_tbs.der: $same"

echo "== asn1parse: depth 0 and 1, then every line after tbsCertificate"
openssl asn1parse -inform DER -in r11.der -i > r11.asn1
awk -v end=$tbs_end '{ split($0, a, "d="); split(a[2], b, " ");
    if (b[1] <= 1 || $1 + 0 >= end) print }' r11.asn1 | sed 's/ *$//' | cut -c1-100

sig_off=$((total - 512))
tail -c 512 r11.der > r11_sig.bin
echo "r11_sig.bin: $(stat -c %s r11_sig.bin) bytes = offsets $sig_off..$((total - 1))"
echo "5 bytes before it (offsets $((sig_off - 5))..$((sig_off - 1))): $(head -c $sig_off r11.der | tail -c 5 | xxd -p)"
echo "r11_sig.bin first 8 bytes: $(head -c 8 r11_sig.bin | xxd -p), last 8: $(tail -c 8 r11_sig.bin | xxd -p)"
```

</details>

<details>
<summary>Output</summary>

```bash
bash r11_extract.sh
# -> r11.der: 1290 bytes
# -> r11_tbs.der: 754 bytes = offsets 4..757, first 4 bytes 308202ee
# -> r11.der bytes 4..757 equal r11_tbs.der: yes
# -> == asn1parse: depth 0 and 1, then every line after tbsCertificate
# ->     0:d=0  hl=4 l=1286 cons: SEQUENCE
# ->     4:d=1  hl=4 l= 750 cons:  SEQUENCE
# ->   758:d=1  hl=2 l=  13 cons:  SEQUENCE
# ->   760:d=2  hl=2 l=   9 prim:   OBJECT            :sha256WithRSAEncryption
# ->   771:d=2  hl=2 l=   0 prim:   NULL
# ->   773:d=1  hl=4 l= 513 prim:  BIT STRING
# -> r11_sig.bin: 512 bytes = offsets 778..1289
# -> 5 bytes before it (offsets 773..777): 0382020100
# -> r11_sig.bin first 8 bytes: 4ee2895d0a031c90, last 8: 45ce3046526bc0c0
```

</details>

- `r11.der` dài 1290 byte. tbsCertificate là phần tử ở offset 4 (`hl=4 l= 750`), nên `r11_tbs.der` dài 754 byte, từ offset 4 tới 757. Bốn byte đầu `30 82 02 ee` là header của nó.
- Offset 758 là signatureAlgorithm: OID `sha256WithRSAEncryption` và NULL. Bên xác minh lấy tên hàm hash từ đây.
- Offset 773 là signatureValue, một BIT STRING `hl=4 l= 513`. Năm byte `03 82 02 01 00` là tag, length 513 và byte unused-bits. 512 byte còn lại là chữ ký, đúng bằng $k$ của khóa ISRG Root X1.

Chương trình dưới đây kiểm chữ ký theo đúng mục 10.1 và 10.2. OpenSSL chỉ dùng để đọc khóa, làm phép tính số lớn và tính SHA-256. Chương trình in $EM$ từng trường, rồi dựng $EM'$ từ SHA-256 của `r11_tbs.der` và so cả 512 byte.

<details>
<summary>Code</summary>

```cpp
// Checks an RSA PKCS#1 v1.5 SHA-256 signature by hand (RFC 8017 8.2.2 and 9.2):
// computes m = s^e mod n, prints the encoded message EM field by field, then
// rebuilds EM' from SHA-256(data) and compares all k bytes.
// OpenSSL is used only to read the key, for big-number arithmetic and for SHA-256.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra em.cpp -o em -lcrypto
//   ./em example/isrg-root-x1.pem r11_sig.bin r11_tbs.der
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;

// DigestInfo prefix for SHA-256, RFC 8017 section 9.2, Note 1.
static const unsigned char sha256_prefix[19] = {0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60,
                                                0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02,
                                                0x01, 0x05, 0x00, 0x04, 0x20};

static bytes read_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    return bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

static std::string hex(const unsigned char* p, size_t len) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < len; i++) {
        out += digits[p[i] >> 4];
        out += digits[p[i] & 15];
    }
    return out;
}

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s pubkey.pem sig.bin data\n", argv[0]);
        return 2;
    }
    BIO* bio = BIO_new_file(argv[1], "r");
    if (bio == nullptr)
        return 2;
    EVP_PKEY* pkey = PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    BIGNUM* n = nullptr;
    BIGNUM* e = nullptr;
    if (pkey == nullptr || !EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_N, &n) ||
        !EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_E, &e)) {
        std::fprintf(stderr, "cannot read RSA public key\n");
        return 2;
    }
    size_t k = (size_t)BN_num_bytes(n);
    char* e_dec = BN_bn2dec(e);
    std::printf("key: n has %d bits, k = %zu bytes, e = %s\n", BN_num_bits(n), k, e_dec);
    OPENSSL_free(e_dec);

    bytes sig = read_file(argv[2]);
    bytes data = read_file(argv[3]);
    std::printf("signature: %zu bytes, data: %zu bytes\n", sig.size(), data.size());

    // RFC 8017 8.2.2 step 1: the signature must be exactly k bytes.
    if (sig.size() != k) {
        std::printf("REJECT: signature length %zu != k = %zu\n", sig.size(), k);
        return 1;
    }
    BN_CTX* ctx = BN_CTX_new();
    BIGNUM* s = BN_bin2bn(sig.data(), (int)sig.size(), nullptr);
    BIGNUM* m = BN_new();
    // RFC 8017 5.2.2 step 1: 0 <= s < n.
    int cmp = BN_cmp(s, n);
    std::printf("check s < n: %s\n", cmp < 0 ? "yes" : "no");
    if (cmp >= 0)
        return 1;
    // RFC 8017 5.2.2 step 2: m = s^e mod n, then I2OSP(m, k).
    BN_mod_exp(m, s, e, n, ctx);
    bytes em(k);
    BN_bn2binpad(m, em.data(), (int)k);
    std::printf("m = s^e mod n has %d bits, I2OSP gives %zu bytes\n", BN_num_bits(m), em.size());

    std::printf("EM[0..1] = %s\n", hex(em.data(), 2).c_str());
    size_t ff = 0;
    while (2 + ff < k && em[2 + ff] == 0xff)
        ff++;
    size_t sep = 2 + ff;
    std::printf("PS: %zu bytes of ff (offsets 2..%zu)\n", ff, sep - 1);
    std::printf("separator: byte %02x at offset %zu\n", em[sep], sep);
    size_t t_off = sep + 1;
    std::printf("DigestInfo prefix (offset %zu, 19 bytes): %s\n", t_off,
                hex(em.data() + t_off, 19).c_str());
    size_t h_off = t_off + 19;
    std::printf("H (offset %zu, %zu bytes): %s\n", h_off, k - h_off,
                hex(em.data() + h_off, k - h_off).c_str());

    unsigned char digest[32];
    unsigned int dlen = 0;
    EVP_Digest(data.data(), data.size(), digest, &dlen, EVP_sha256(), nullptr);
    std::printf("SHA-256(data): %s\n", hex(digest, dlen).c_str());

    // EMSA-PKCS1-v1_5-ENCODE, RFC 8017 9.2: 00 01 ff..ff 00 || prefix || H.
    bytes expect(k, 0xff);
    expect[0] = 0x00;
    expect[1] = 0x01;
    size_t ps_len = k - 3 - sizeof(sha256_prefix) - dlen;
    expect[2 + ps_len] = 0x00;
    std::copy(sha256_prefix, sha256_prefix + 19, expect.begin() + 3 + ps_len);
    std::copy(digest, digest + dlen, expect.begin() + 3 + ps_len + 19);
    size_t diff = 0;
    for (size_t i = 0; i < k; i++)
        diff += em[i] != expect[i];
    std::printf("EM' built from data: PS length %zu, bytes that differ from EM: %zu of %zu\n",
                ps_len, diff, k);
    std::printf("verdict: %s\n", diff == 0 ? "signature valid" : "signature INVALID");

    BN_free(s);
    BN_free(m);
    BN_free(n);
    BN_free(e);
    BN_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    return diff == 0 ? 0 : 1;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra em.cpp -o em -lcrypto && ./em example/isrg-root-x1.pem r11_sig.bin r11_tbs.der
# -> key: n has 4096 bits, k = 512 bytes, e = 65537
# -> signature: 512 bytes, data: 754 bytes
# -> check s < n: yes
# -> m = s^e mod n has 4081 bits, I2OSP gives 512 bytes
# -> EM[0..1] = 0001
# -> PS: 458 bytes of ff (offsets 2..459)
# -> separator: byte 00 at offset 460
# -> DigestInfo prefix (offset 461, 19 bytes): 3031300d060960864801650304020105000420
# -> H (offset 480, 32 bytes): 2aae3fb7bf05e4c81c4194dca44511d4f9af304786ec1ae7218409cf62a08355
# -> SHA-256(data): 2aae3fb7bf05e4c81c4194dca44511d4f9af304786ec1ae7218409cf62a08355
# -> EM' built from data: PS length 458, bytes that differ from EM: 0 of 512
# -> verdict: signature valid
```

</details>

- `k = 512 bytes` là $\lceil 4096 / 8 \rceil$. Chữ ký dài 512 byte, đúng bước 1. `check s < n: yes` là bước 2b.
- `m = s^e mod n has 4081 bits`. $EM$ dài 4096 bit, nhưng byte đầu `00` không góp bit nào, và byte `01` có 7 bit 0 đứng đầu. Vì vậy số $m$ chỉ có 4096 − 8 − 7 = 4081 bit, và I2OSP thêm byte 0 cho đủ 512 byte.
- Các offset khớp hình ở mục 10.2: $PS$ từ 2 tới 459, byte ngăn ở 460, tiền tố (prefix) DigestInfo ở 461, $H$ ở 480. Tiền tố là đúng 19 byte của RFC 8017 mục 9.2 Note 1.
- Dòng `H` và dòng `SHA-256(data)` trùng nhau. $EM'$ dựng từ dữ liệu khác $EM$ ở `0 of 512` byte, nên chữ ký hợp lệ. Đó là bước 3 và 4 của RFC 8017 mục 8.2.2.

Cùng chữ ký đó, kiểm lại bằng công cụ của OpenSSL:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Checks the same R11 signature with OpenSSL's own tools and computes the EM
# byte layout for 2048-bit and 4096-bit keys. Run after r11_extract.sh:
#   bash r11_openssl.sh
key=example/isrg-root-x1.pem
echo "== sha256sum r11_tbs.der"
sha256sum r11_tbs.der
echo "== pkeyutl -verifyrecover: what is left after the padding check"
openssl pkeyutl -verifyrecover -pubin -inkey $key -in r11_sig.bin -out di.der
echo "di.der: $(stat -c %s di.der) bytes"
openssl asn1parse -inform DER -in di.der -i | sed 's/ *\[HEX DUMP\].*//; s/ *$//'
echo "first 19 bytes: $(head -c 19 di.der | xxd -p -c 19)"
echo "last 32 bytes:  $(tail -c 32 di.der | xxd -p -c 32)"
echo "== dgst -sha256 -verify"
openssl dgst -sha256 -verify $key -signature r11_sig.bin r11_tbs.der
echo "== EM layout: 00 01 | PS | 00 | DigestInfo prefix (19) | H (32)"
for k in 256 512; do
    echo "k = $k: 2 + PS $((k - 3 - 19 - 32)) + 1 + 19 + 32 = $((2 + (k - 3 - 19 - 32) + 1 + 19 + 32)), separator at offset $((2 + k - 3 - 19 - 32)), H at offset $((k - 32))"
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash r11_openssl.sh
# -> == sha256sum r11_tbs.der
# -> 2aae3fb7bf05e4c81c4194dca44511d4f9af304786ec1ae7218409cf62a08355  r11_tbs.der
# -> == pkeyutl -verifyrecover: what is left after the padding check
# -> di.der: 51 bytes
# ->     0:d=0  hl=2 l=  49 cons: SEQUENCE
# ->     2:d=1  hl=2 l=  13 cons:  SEQUENCE
# ->     4:d=2  hl=2 l=   9 prim:   OBJECT            :sha256
# ->    15:d=2  hl=2 l=   0 prim:   NULL
# ->    17:d=1  hl=2 l=  32 prim:  OCTET STRING
# -> first 19 bytes: 3031300d060960864801650304020105000420
# -> last 32 bytes:  2aae3fb7bf05e4c81c4194dca44511d4f9af304786ec1ae7218409cf62a08355
# -> == dgst -sha256 -verify
# -> Verified OK
# -> == EM layout: 00 01 | PS | 00 | DigestInfo prefix (19) | H (32)
# -> k = 256: 2 + PS 202 + 1 + 19 + 32 = 256, separator at offset 204, H at offset 224
# -> k = 512: 2 + PS 458 + 1 + 19 + 32 = 512, separator at offset 460, H at offset 480
```

</details>

- `sha256sum` in đúng 32 byte $H$ ở trên.
- `pkeyutl -verifyrecover` không có `-digest` trả về 51 byte còn lại sau khi bỏ `00 01 ff..ff 00`. Ở đường này, provider chỉ gọi `RSA_public_decrypt` với padding PKCS#1 ([providers/implementations/signature/rsa_sig.c#L742-L749](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/signature/rsa_sig.c#L742-L749)). Nó kiểm padding, không kiểm DigestInfo.
- asn1parse đọc 51 byte đó thành đúng DigestInfo của bảng ở mục 10.2: SEQUENCE `l=  49`, AlgorithmIdentifier `l=  13`, OID `sha256`, NULL, OCTET STRING `l=  32`.
- `Verified OK` là của `openssl dgst -verify`. Lệnh in dòng này khi `EVP_DigestVerifyFinal` trả giá trị dương ([apps/dgst.c#L543-L551](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/dgst.c#L543-L551)).

### 10.4. Quy tắc kiểm của OpenSSL

OpenSSL 3.0.2 kiểm chữ ký PKCS#1 v1.5 qua bốn hàm lồng nhau. Hàm trong cùng kiểm padding, hàm ngoài so phần còn lại với DigestInfo tự dựng:

1. `EVP_DigestVerifyFinal` gọi `digest_verify_final` của provider và trả thẳng kết quả của nó ([crypto/evp/m_sigver.c#L601-L617](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/m_sigver.c#L601-L617)). Provider RSA tính xong SHA-256 rồi gọi `RSA_verify` ([rsa_sig.c#L938-L962](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/signature/rsa_sig.c#L938-L962), [L772-L778](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/signature/rsa_sig.c#L772-L778)).
2. `ossl_rsa_verify` kiểm độ dài chữ ký bằng `RSA_size` ([crypto/rsa/rsa_sign.c#L339-L342](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sign.c#L339-L342)), rồi gọi phép công khai ([L351-L354](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sign.c#L351-L354)).
3. `rsa_ossl_public_decrypt` kiểm $s < n$ ([crypto/rsa/rsa_ossl.c#L562-L565](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L562-L565)), tính $s^{e} \bmod n$ ([L572-L574](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L572-L574)), đệm kết quả về $k$ byte ([L580](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L580)), rồi gọi bộ kiểm padding ([L584-L599](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L584-L599)).
4. `RSA_padding_check_PKCS1_type_1` kiểm byte `00` đầu ([crypto/rsa/rsa_pk1.c#L73-L79](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pk1.c#L73-L79)) và byte `01` ([L81-L84](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pk1.c#L81-L84)). Nó đi qua các byte `ff` tới byte `00` đầu tiên, gặp byte khác là lỗi ([L86-L99](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pk1.c#L86-L99)). Không có byte `00` là lỗi ([L101-L104](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pk1.c#L101-L104)), ít hơn 8 byte `ff` cũng là lỗi ([L106-L109](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pk1.c#L106-L109)). Nó trả về các byte sau `00`.

Sau bước 4, `ossl_rsa_verify` dựng lại DigestInfo $\|$ $H$ từ hàm hash mà bên gọi chọn. Nó so độ dài, rồi so từng byte bằng `memcmp` ([rsa_sign.c#L424-L432](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sign.c#L424-L432)). OpenSSL không parse DigestInfo trong chữ ký. Đó đúng là cách "dựng lại rồi so" của bước 3 và 4 trong RFC 8017 mục 8.2.2.

Lab dưới đây có 12 ca trên một khóa RSA-2048. Script sinh khóa vào `lab.key` nếu file chưa có, và mục 10.5, 10.7 dùng lại file đó. Ca 0 là khối $EM$ đúng, để đối chứng. Ca 1 cắt ngắn chữ ký của ca 0, ca 2 dùng chính $n$ làm chữ ký. Chín ca còn lại dựng một khối $EM$ sai đúng một quy tắc rồi ký nó. Phép ký là phép private key thô (raw private operation) $EM^{d} \bmod n$, không thêm padding: `pkeyutl -decrypt` với `rsa_padding_mode:none`. Lệnh `pkeyutl -sign` không dùng được ở đây, vì nó từ chối dữ liệu vào dài hơn 64 byte ([apps/pkeyutl.c#L441-L449](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/pkeyutl.c#L441-L449)). Chương trình đầu gọi `EVP_DigestVerify*` rồi in giá trị trả về và mọi lỗi trong hàng đợi.

<details>
<summary>Code</summary>

```cpp
// Verifies an RSA PKCS#1 v1.5 SHA-256 signature with the OpenSSL 3.0 EVP API
// and prints the return value of EVP_DigestVerifyFinal and every queued error.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra check_sig.cpp -o check_sig -lcrypto
//   ./check_sig lab.pub msg.txt sig.bin
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

using bytes = std::vector<unsigned char>;

static bytes read_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    return bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s pubkey.pem data sig.bin\n", argv[0]);
        return 2;
    }
    BIO* bio = BIO_new_file(argv[1], "r");
    EVP_PKEY* pkey = nullptr;
    if (bio != nullptr)
        pkey = PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    if (pkey == nullptr) {
        std::fprintf(stderr, "cannot read public key\n");
        return 2;
    }
    bytes data = read_file(argv[2]);
    bytes sig = read_file(argv[3]);

    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    int ret = EVP_DigestVerifyInit(ctx, nullptr, EVP_sha256(), nullptr, pkey);
    if (ret == 1)
        ret = EVP_DigestVerifyUpdate(ctx, data.data(), data.size());
    if (ret == 1) {
        ret = EVP_DigestVerifyFinal(ctx, sig.data(), sig.size());
        std::printf("  sig %zu bytes, EVP_DigestVerifyFinal = %d\n", sig.size(), ret);
    } else {
        std::printf("  init/update failed: %d\n", ret);
    }
    unsigned long code;
    char buf[256];
    while ((code = ERR_get_error()) != 0) {
        ERR_error_string_n(code, buf, sizeof(buf));
        std::printf("  queue: %s\n", buf);
    }
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    return ret == 1 ? 0 : 1;
}
```

```bash
#!/bin/bash
# Builds one 256-byte EM per case, each breaking one PKCS#1 v1.5 rule, signs it
# with the raw private operation of a lab RSA-2048 key, then verifies it with
# check_sig (EVP_DigestVerify*) and with openssl dgst.
# Build check_sig first, then run: bash v15_cases.sh 0 1 2 3 4 5 (any case numbers 0-11)
if [ ! -f lab.key ]; then
    openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 -out lab.key 2> /dev/null
    openssl pkey -in lab.key -pubout -out lab.pub
fi
echo "Transfer 1000 USD to account 12345" > msg.txt
echo "Transfer 9000 USD to account 66666" > other.txt

fill() { printf "$2%.0s" $(seq 1 "$1"); }        # fill N HEXBYTE
h=$(openssl dgst -sha256 -binary msg.txt | xxd -p -c 32)
h_other=$(openssl dgst -sha256 -binary other.txt | xxd -p -c 32)
di=3031300d060960864801650304020105000420         # SHA-256, RFC 8017 9.2 Note 1
di_sha1_oid=302d300906052b0e03021a05000420        # SHA-1 OID, OCTET STRING of 32
di_no_null=302f300b06096086480165030402010420     # SHA-256 OID, no NULL
n_hex=$(openssl rsa -pubin -in lab.pub -modulus -noout | cut -d= -f2)

em_hex() {
    case $1 in
        0) echo "0001$(fill 202 ff)00$di$h" ;;
        3) echo "0101$(fill 202 ff)00$di$h" ;;
        4) echo "0002$(fill 202 ff)00$di$h" ;;
        5) echo "0001$(fill 7 ff)00$(fill 195 00)$di$h" ;;
        6) echo "0001$(fill 203 ff)$di$h" ;;
        7) echo "0001$(fill 206 ff)00$di_sha1_oid$h" ;;
        8) echo "0001$(fill 204 ff)00$di_no_null$h" ;;
        9) echo "0001$(fill 198 ff)00$di${h}deadbeef" ;;
        10) echo "0001$(fill 202 ff)00$di$h_other" ;;
        11) echo "0001$(fill 254 ff)" ;;
    esac
}
desc=("correct EM (control)" "signature truncated to 255 bytes" "s = n"
      "first byte 01" "block type 02" "PS of 7 ff bytes" "no 00 separator"
      "SHA-1 OID with a SHA-256 hash" "DigestInfo without NULL"
      "4 bytes after H, PS 198 bytes" "H of another message" "00 01 then ff to the end")

# Raw private operation sig = em^d mod n, no padding added. pkeyutl -sign
# refuses inputs longer than 64 bytes, so the decrypt operation is used.
sign_raw() {
    echo -n "$1" | xxd -r -p > em.bin
    openssl pkeyutl -decrypt -inkey lab.key -pkeyopt rsa_padding_mode:none -in em.bin -out sig.bin
}

for c in "$@"; do
    case $c in
        1) sign_raw "$(em_hex 0)"; head -c 255 sig.bin > cut.bin; mv cut.bin sig.bin
           echo "case 1: ${desc[1]}" ;;
        2) echo -n "$n_hex" | xxd -r -p > sig.bin
           echo "case 2: ${desc[2]} (sig.bin = the $(stat -c %s sig.bin) bytes of n)" ;;
        *) sign_raw "$(em_hex "$c")"
           echo "case $c: ${desc[$c]}, EM $(stat -c %s em.bin) bytes, starts $(head -c 4 em.bin | xxd -p)" ;;
    esac
    ./check_sig lab.pub msg.txt sig.bin
    verdict=$(openssl dgst -sha256 -verify lab.pub -signature sig.bin msg.txt 2> dgst.err)
    # dgst error lines are thread:error:code:library:function:reason:file:line:
    # print the reason, file and line of the first one.
    if [ -s dgst.err ]; then
        echo "  dgst: $verdict ($(head -n 1 dgst.err | cut -d: -f6-8 | sed 's#:\.\./#, #'))"
    else
        echo "  dgst: $verdict"
    fi
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra check_sig.cpp -o check_sig -lcrypto && bash v15_cases.sh 0 1 2 3 4 5
# -> case 0: correct EM (control), EM 256 bytes, starts 0001ffff
# ->   sig 256 bytes, EVP_DigestVerifyFinal = 1
# ->   dgst: Verified OK
# -> case 1: signature truncated to 255 bytes
# ->   sig 255 bytes, EVP_DigestVerifyFinal = 0
# ->   queue: error:02000077:rsa routines::wrong signature length
# ->   queue: error:1C880004:Provider routines::RSA lib
# ->   dgst: Verification failure (wrong signature length, crypto/rsa/rsa_sign.c:340)
# -> case 2: s = n (sig.bin = the 256 bytes of n)
# ->   sig 256 bytes, EVP_DigestVerifyFinal = 0
# ->   queue: error:02000084:rsa routines::data too large for modulus
# ->   queue: error:1C880004:Provider routines::RSA lib
# ->   dgst: Verification failure (data too large for modulus, crypto/rsa/rsa_ossl.c:661)
# -> case 3: first byte 01, EM 256 bytes, starts 0101ffff
# ->   sig 256 bytes, EVP_DigestVerifyFinal = 0
# ->   queue: error:0200008A:rsa routines::invalid padding
# ->   queue: error:02000072:rsa routines::padding check failed
# ->   queue: error:1C880004:Provider routines::RSA lib
# ->   dgst: Verification failure (invalid padding, crypto/rsa/rsa_pk1.c:79)
# -> case 4: block type 02, EM 256 bytes, starts 0002ffff
# ->   sig 256 bytes, EVP_DigestVerifyFinal = 0
# ->   queue: error:0200006A:rsa routines::block type is not 01
# ->   queue: error:02000072:rsa routines::padding check failed
# ->   queue: error:1C880004:Provider routines::RSA lib
# ->   dgst: Verification failure (block type is not 01, crypto/rsa/rsa_pk1.c:86)
# -> case 5: PS of 7 ff bytes, EM 256 bytes, starts 0001ffff
# ->   sig 256 bytes, EVP_DigestVerifyFinal = 0
# ->   queue: error:02000067:rsa routines::bad pad byte count
# ->   queue: error:02000072:rsa routines::padding check failed
# ->   queue: error:1C880004:Provider routines::RSA lib
# ->   dgst: Verification failure (bad pad byte count, crypto/rsa/rsa_pk1.c:111)
bash v15_cases.sh 6 7 8 9 10 11
# -> case 6: no 00 separator, EM 256 bytes, starts 0001ffff
# ->   sig 256 bytes, EVP_DigestVerifyFinal = 0
# ->   queue: error:02000066:rsa routines::bad fixed header decrypt
# ->   queue: error:02000072:rsa routines::padding check failed
# ->   queue: error:1C880004:Provider routines::RSA lib
# ->   dgst: Verification failure (bad fixed header decrypt, crypto/rsa/rsa_pk1.c:98)
# -> case 7: SHA-1 OID with a SHA-256 hash, EM 256 bytes, starts 0001ffff
# ->   sig 256 bytes, EVP_DigestVerifyFinal = 0
# ->   queue: error:02000068:rsa routines::bad signature
# ->   queue: error:1C880004:Provider routines::RSA lib
# ->   dgst: Verification failure (bad signature, crypto/rsa/rsa_sign.c:430)
# -> case 8: DigestInfo without NULL, EM 256 bytes, starts 0001ffff
# ->   sig 256 bytes, EVP_DigestVerifyFinal = 0
# ->   queue: error:02000068:rsa routines::bad signature
# ->   queue: error:1C880004:Provider routines::RSA lib
# ->   dgst: Verification failure (bad signature, crypto/rsa/rsa_sign.c:430)
# -> case 9: 4 bytes after H, PS 198 bytes, EM 256 bytes, starts 0001ffff
# ->   sig 256 bytes, EVP_DigestVerifyFinal = 0
# ->   queue: error:02000068:rsa routines::bad signature
# ->   queue: error:1C880004:Provider routines::RSA lib
# ->   dgst: Verification failure (bad signature, crypto/rsa/rsa_sign.c:430)
# -> case 10: H of another message, EM 256 bytes, starts 0001ffff
# ->   sig 256 bytes, EVP_DigestVerifyFinal = 0
# ->   queue: error:02000068:rsa routines::bad signature
# ->   queue: error:1C880004:Provider routines::RSA lib
# ->   dgst: Verification failure (bad signature, crypto/rsa/rsa_sign.c:430)
# -> case 11: 00 01 then ff to the end, EM 256 bytes, starts 0001ffff
# ->   sig 256 bytes, EVP_DigestVerifyFinal = 0
# ->   queue: error:02000071:rsa routines::null before block missing
# ->   queue: error:02000072:rsa routines::padding check failed
# ->   queue: error:1C880004:Provider routines::RSA lib
# ->   dgst: Verification failure (null before block missing, crypto/rsa/rsa_pk1.c:106)
```

</details>

Khóa sinh ngẫu nhiên, nhưng không phán quyết nào phụ thuộc vào nó. Mọi $EM$ bắt đầu bằng `00` hay `01`, nên nhỏ hơn $n$. Ca 2 dùng chính $n$ của khóa. Bảng dưới đọc Output theo từng ca. Dòng lỗi trong hàng đợi xếp lỗi cũ nhất trước, nên phép kiểm trong cùng đứng đầu.

<div align="center">

| Ca | Khối $EM$ hay chữ ký | Lỗi đầu tiên | Chỗ báo lỗi | Quy tắc RFC 8017 |
|:---|:---|:---|:---|:---|
| 0 | khối đúng, đối chứng | không có lỗi | | |
| 1 | chữ ký 255 byte | `wrong signature length` | `ossl_rsa_verify` | 8.2.2 bước 1 |
| 2 | $s = n$ | `data too large for modulus` | `rsa_ossl_public_decrypt` | 5.2.2 bước 1 |
| 3 | byte đầu `01` | `invalid padding` | bộ kiểm padding | 9.2 bước 5 |
| 4 | block type `02` | `block type is not 01` | bộ kiểm padding | 9.2 bước 5 |
| 5 | $PS$ 7 byte | `bad pad byte count` | bộ kiểm padding | 9.2 bước 4 |
| 6 | không có byte ngăn | `bad fixed header decrypt` | bộ kiểm padding | 9.2 bước 5 |
| 11 | `00 01` rồi `ff` tới hết | `null before block missing` | bộ kiểm padding | 9.2 bước 5 |
| 7 | OID SHA-1, hash SHA-256 | `bad signature` | `ossl_rsa_verify` | 8.2.2 bước 4 |
| 8 | DigestInfo thiếu NULL | `bad signature` | `ossl_rsa_verify` | 8.2.2 bước 4 |
| 9 | 4 byte thừa sau $H$ | `bad signature` | `ossl_rsa_verify` | 8.2.2 bước 4 |
| 10 | $H$ của thông điệp khác | `bad signature` | `ossl_rsa_verify` | 8.2.2 bước 4 |

</div>

- **Ca 1 bị chặn trước mọi phép tính.** Bản thân `rsa_ossl_public_decrypt` nhận chữ ký ngắn hơn $k$ byte, với comment "PGP does evil things" ([rsa_ossl.c#L550-L557](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L550-L557)). Quy tắc đúng $k$ byte nằm ở tầng trên, trong `ossl_rsa_verify`.
- **Ca 6 và ca 11 khác nhau ở byte mà vòng quét gặp.** Ở ca 6, các byte `ff` chạy thẳng vào DigestInfo. Vòng quét gặp `30`, không phải `ff` cũng không phải `00`, nên báo `bad fixed header decrypt`. Chỉ khối toàn `ff` như ca 11 mới tới được `null before block missing`.
- **Ca 7 tới 10 cùng một lỗi.** DigestInfo $\|$ $H$ tự dựng dài 51 byte, như `di.der` ở mục 10.3. Ở ca 7, 8 và 9, phần sau byte ngăn có độ dài khác: tiền tố SHA-1 ngắn hơn, thiếu `05 00` thì ngắn hơn 2 byte, 4 byte thừa thì dài hơn. Ca 10 đúng độ dài nhưng khác ở `memcmp`. Vì OpenSSL so chứ không parse, nó không phân biệt OID sai, thiếu NULL, byte thừa hay hash sai. Byte thừa sau $H$ (ca 9) cũng không giấu được: đó là chỗ mục 10.6 khai thác ở bộ kiểm lỏng.
- **`EVP_DigestVerifyFinal` trả 1 ở ca 0 và 0 ở mọi ca khác.** Không ca nào trả số âm, vì provider RSA chỉ trả 0 hay 1. `openssl dgst` in `Verification failure` khi giá trị là 0, và `Error verifying data` khi giá trị âm ([apps/dgst.c#L543-L551](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/dgst.c#L543-L551)). Mục 10.8 có ca trả số âm.
- **Số dòng trong ngoặc của dòng `dgst` là của bản Ubuntu.** Như blockquote đầu note đã ghi, `rsa_ossl.c` lệch +98 và `rsa_pk1.c` lệch +4 so với tag. Link trong bảng trỏ tới dòng ở tag.

### 10.5. Vai trò của padding

RSA không padding có tính nhân: $(s_1 s_2)^{e} \equiv s_1^{e} s_2^{e} \pmod n$. Có chữ ký của $m_1$ và $m_2$ thì ai cũng tính được chữ ký của $m_1 m_2 \bmod n$, không cần private key. Theo Handbook of Applied Cryptography mục 11.9, Davida là người đầu tiên khai thác tính chất này (1982). Tấn công của Desmedt và Odlyzko (CRYPTO '85) là một trong các tấn công mà phần định dạng của PKCS #1 nhằm chặn ([chương 11](https://cacr.uwaterloo.ca/hac/about/chap11.pdf), trang 482-483).

Lab dưới đây dùng lại `lab.key` của mục 10.4 nếu đã có. Chương trình đầu nhân hai số $k$ byte modulo $n$, chỉ đọc public key. Script chạy hai phần. Phần (a) ký thô hai số $m_1, m_2$ có 32 byte thấp là SHA-256 của "pay 10 USD" và "pay 20 USD", rồi nhân hai chữ ký. Phần (b) làm y như vậy với hai chữ ký PKCS#1 v1.5 thật.

<details>
<summary>Code</summary>

```cpp
// Multiplies two k-byte numbers modulo the n of an RSA public key and writes
// the k-byte result. It reads only the public key. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra mulmod.cpp -o mulmod -lcrypto
//   ./mulmod lab.pub s1.bin s2.bin s3.bin
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

using bytes = std::vector<unsigned char>;

static bytes read_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    return bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

int main(int argc, char** argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: %s pubkey.pem a.bin b.bin out.bin\n", argv[0]);
        return 2;
    }
    BIO* bio = BIO_new_file(argv[1], "r");
    EVP_PKEY* pkey = nullptr;
    if (bio != nullptr)
        pkey = PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    BIGNUM* n = nullptr;
    if (pkey == nullptr || !EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_N, &n)) {
        std::fprintf(stderr, "cannot read RSA public key\n");
        return 2;
    }
    int k = BN_num_bytes(n);
    bytes a = read_file(argv[2]);
    bytes b = read_file(argv[3]);
    BIGNUM* x = BN_bin2bn(a.data(), (int)a.size(), nullptr);
    BIGNUM* y = BN_bin2bn(b.data(), (int)b.size(), nullptr);
    BIGNUM* r = BN_new();
    BN_CTX* ctx = BN_CTX_new();
    BN_mod_mul(r, x, y, n, ctx);
    bytes out(k);
    BN_bn2binpad(r, out.data(), k);
    std::ofstream(argv[4], std::ios::binary).write((const char*)out.data(), k);

    BN_free(x);
    BN_free(y);
    BN_free(r);
    BN_free(n);
    BN_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    return 0;
}
```

```bash
#!/bin/bash
# RSA is multiplicative: (s1 * s2)^e = s1^e * s2^e mod n. Part (a) forges a raw
# (textbook) signature of m1 * m2 from two raw signatures; part (b) shows that
# the same product of two PKCS#1 v1.5 signatures fails the padding check.
# Build mulmod and check_sig first, then run: bash multiply.sh
if [ ! -f lab.key ]; then
    openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 -out lab.key 2> /dev/null
    openssl pkey -in lab.key -pubout -out lab.pub
fi
k=$(($(openssl rsa -pubin -in lab.pub -modulus -noout | cut -d= -f2 | tr -d '\n' | wc -c) / 2))
echo "lab key: k = $k bytes"

# Raw RSA without padding: private x^d mod n, public x^e mod n.
priv_raw() { openssl pkeyutl -decrypt -inkey lab.key -pkeyopt rsa_padding_mode:none -in "$1" -out "$2"; }
pub_raw() { openssl pkeyutl -verifyrecover -pubin -inkey lab.pub -pkeyopt rsa_padding_mode:none -in "$1" -out "$2"; }
# k-byte big-endian number whose low 32 bytes are SHA-256 of a string.
num32() { { head -c $((k - 32)) /dev/zero; echo -n "$1" | openssl dgst -sha256 -binary; } > "$2"; }

echo "== (a) textbook RSA"
num32 "pay 10 USD" m1.bin
num32 "pay 20 USD" m2.bin
priv_raw m1.bin s1.bin                       # holder of d signs m1
priv_raw m2.bin s2.bin                       # holder of d signs m2
./mulmod lab.pub s1.bin s2.bin s3.bin        # attacker: s3 = s1 * s2 mod n
./mulmod lab.pub m1.bin m2.bin m12.bin       # target: m1 * m2 mod n
pub_raw s3.bin v3.bin                        # verifier: s3^e mod n
# Prints the number of leading zero bytes of a file, then the next 8 bytes.
show() {
    local z=$(xxd -p -c 1 "$1" | awk '$1 != "00" { print NR - 1; exit }')
    echo "$z leading zero bytes, then $(tail -c +$((z + 1)) "$1" | head -c 8 | xxd -p)..."
}
# Prints the bit length of the big-endian number stored in a file.
bits() {
    local hex=$(xxd -p "$1" | tr -d '\n' | tr a-f A-F)
    echo "obase=2; ibase=16; $hex" | BC_LINE_LENGTH=0 bc | tr -d '\n' | wc -c
}
echo "m1 has $(bits m1.bin) bits, m2 has $(bits m2.bin) bits"
b12=$(bits m12.bin)
echo "m1 * m2 mod n has $b12 bits = $(((b12 + 7) / 8)) of $k bytes"
echo "m1 * m2 mod n: $(show m12.bin)"
echo "s3^e mod n:    $(show v3.bin)"
echo "s3^e mod n == m1 * m2 mod n over $k bytes: $(cmp -s v3.bin m12.bin && echo yes || echo no)"

echo "== (b) PKCS#1 v1.5 signatures"
echo "pay 10 USD" > msg1.txt
echo "pay 20 USD" > msg2.txt
openssl dgst -sha256 -sign lab.key -out p1.bin msg1.txt
openssl dgst -sha256 -sign lab.key -out p2.bin msg2.txt
./mulmod lab.pub p1.bin p2.bin p3.bin
for f in p1 p2 p3; do
    pub_raw $f.bin $f.em
    echo "$f.bin: s^e mod n starts $(head -c 8 $f.em | xxd -p)"
done
for m in msg1.txt msg2.txt; do
    echo "p3.bin against $m:"
    ./check_sig lab.pub $m p3.bin
    verdict=$(openssl dgst -sha256 -verify lab.pub -signature p3.bin $m 2> dgst.err)
    echo "  dgst: $verdict ($(head -n 1 dgst.err | cut -d: -f6-8 | sed 's#:\.\./#, #'))"
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra mulmod.cpp -o mulmod -lcrypto && bash multiply.sh
# -> lab key: k = 256 bytes
# -> == (a) textbook RSA
# -> m1 has 255 bits, m2 has 249 bits
# -> m1 * m2 mod n has 504 bits = 63 of 256 bytes
# -> m1 * m2 mod n: 193 leading zero bytes, then 804bd4eea5610713...
# -> s3^e mod n:    193 leading zero bytes, then 804bd4eea5610713...
# -> s3^e mod n == m1 * m2 mod n over 256 bytes: yes
# -> == (b) PKCS#1 v1.5 signatures
# -> p1.bin: s^e mod n starts 0001ffffffffffff
# -> p2.bin: s^e mod n starts 0001ffffffffffff
# -> p3.bin: s^e mod n starts 62ad1cd8958e23a5
# -> p3.bin against msg1.txt:
# ->   sig 256 bytes, EVP_DigestVerifyFinal = 0
# ->   queue: error:0200008A:rsa routines::invalid padding
# ->   queue: error:02000072:rsa routines::padding check failed
# ->   queue: error:1C880004:Provider routines::RSA lib
# ->   dgst: Verification failure (invalid padding, crypto/rsa/rsa_pk1.c:79)
# -> p3.bin against msg2.txt:
# ->   sig 256 bytes, EVP_DigestVerifyFinal = 0
# ->   queue: error:0200008A:rsa routines::invalid padding
# ->   queue: error:02000072:rsa routines::padding check failed
# ->   queue: error:1C880004:Provider routines::RSA lib
# ->   dgst: Verification failure (invalid padding, crypto/rsa/rsa_pk1.c:79)
```

</details>

- **(a) Không padding: giả mạo được.** $s_3 = s_1 s_2 \bmod n$ được tính chỉ từ public key. $s_3^{e} \bmod n$ trùng $m_1 m_2 \bmod n$ trên cả 256 byte. Số byte 0 đứng đầu đến từ độ dài bit của hai số. $m_1$ dài 255 bit, còn $m_2$ chỉ dài 249 bit, vì SHA-256 của "pay 20 USD" bắt đầu bằng byte `01`. Tích dài 504 bit, tức 63 byte, nhỏ hơn nhiều so với $n$ 2048 bit, nên phép mod $n$ không đổi gì. Còn lại $256 - 63 = 193$ byte 0.
- **(b) Có padding: tích không qua.** `p1.bin` và `p2.bin` mở ra `0001ffff...`, đầu của một $EM$ hợp lệ. `p3.bin` mở ra $EM_1 \cdot EM_2 \bmod n$, một số không có cấu trúc, ở lần chạy này bắt đầu bằng `62ad1cd8`. Byte đầu khác `00`, nên bộ kiểm báo `invalid padding` với cả hai thông điệp.

Với PKCS#1 v1.5, $EM'$ của một thông điệp cố định cả $k$ byte. Tích của hai $EM$ phải trùng đúng giá trị đó mới qua được. Tích bất kỳ như ở (b) thì không.

DigestInfo còn có vai trò thứ hai: nó gắn tên hàm hash vào phần được ký. Bên xác minh dựng $EM'$ bằng hàm hash mà chính nó chọn, không đọc tên hàm hash từ chữ ký. Vì vậy chữ ký mang OID SHA-1 bị từ chối bởi bộ kiểm SHA-256, dù cả khối padding đúng (ca 7, mục 10.4).

### 10.6. Giả mạo khi parser lỏng

Bộ kiểm nào đọc $EM$ từ trái sang rồi dừng sau $H$ thì có lỗ hổng. Với $e = 3$, ai cũng giả được chữ ký cho thông điệp bất kỳ mà không cần private key. Daniel Bleichenbacher trình bày tấn công này ở CRYPTO 2006. Bản tóm tắt của Hal Finney ghi rõ lỗi và phạm vi ([thư ngày 28/8/2006](https://www.metzdowd.com/pipermail/cryptography/2006-August/011361.html)):

- "The error that Bleichenbacher exploits is if the implementation does not check that the hash+ASN.1 data is right-justified within the PKCS-1 padding."
- "The attack is only good against keys with exponent of 3."

Hàm dưới đây là một bộ kiểm như vậy. Nó kiểm đủ `00 01`, ít nhất 8 byte `ff`, byte ngăn, DigestInfo và $H$, nhưng không nhìn các byte sau $H$:

```cpp
// The flawed parser: walks EM from the left and never looks past H.
static bool lenient(const bytes& em, const unsigned char* h) {
    if (em.size() < 2 || em[0] != 0x00 || em[1] != 0x01)
        return false;
    size_t i = 2;
    while (i < em.size() && em[i] == 0xff)
        i++;
    if (i - 2 < 8 || i == em.size() || em[i] != 0x00)
        return false;
    i++;
    if (em.size() - i < 19 + 32)
        return false;
    if (std::memcmp(&em[i], di, 19) != 0)
        return false;
    return std::memcmp(&em[i + 19], h, 32) == 0;   // bytes after H: ignored
}
```

Kẻ giả mạo dùng các byte sau $H$ làm vùng tự do (free bytes). Gọi $P$ là 62 byte đầu mà bộ kiểm đọc: `00 01`, 8 byte `ff`, `00`, 19 byte tiền tố DigestInfo và 32 byte $H$. Gọi $g = k - 62$ là số byte tự do. Cách dựng là lấy căn bậc ba trên số nguyên, làm tròn lên:

$$
\begin{aligned}
&T = P \cdot 2^{8g}, \qquad s = \lceil T^{1/3} \rceil \\
&0 \le s^{3} - T < s^{3} - (s-1)^{3} < 3s^{2} \\
&s^{3} < n \;\Longrightarrow\; s^{3} \bmod n = s^{3}
\end{aligned}
$$

- $T$ là khối $k$ byte có $P$ ở đầu và $g$ byte 0 ở sau.
- $s$ là số nhỏ nhất có $s^{3} \ge T$, nên $s^{3}$ vượt $T$ ít hơn khoảng cách giữa hai lập phương liên tiếp, tức ít hơn $3s^{2}$. Nếu $3s^{2}$ nhỏ hơn $2^{8g}$ thì phần vượt nằm gọn trong vùng tự do, và $s^{3}$ vẫn bắt đầu bằng $P$.
- $s^{3}$ nhỏ hơn $n$, nên phép mod $n$ không xảy ra. Kẻ giả mạo chỉ cần căn bậc ba trên số nguyên, tính được bằng tìm kiếm nhị phân (binary search). Căn bậc ba modulo $n$ thì cần $d$ (mục 11).

Chương trình dưới đây làm đúng các bước đó. Nó chỉ đọc public key và thông điệp, không có đường nào đọc private key. Script sinh một cặp khóa RSA-4096 với $e = 3$. Private key chỉ dùng để ký chữ ký thật đối chứng ở bước sau, còn chương trình giả mạo chỉ nhận `pub3.pem`.

<details>
<summary>Code</summary>

```cpp
// Forges a PKCS#1 v1.5 SHA-256 signature without the private key
// (Bleichenbacher 2006). It reads only a public key and a message, fixes the
// first bytes 00 01 ff*8 00 DigestInfo H, leaves the other bytes of the k-byte
// block free, and takes the integer e-th root of that number, rounded up.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra forge.cpp -o forge -lcrypto
//   ./forge pub3.pem forge_msg.txt forged.sig
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

using bytes = std::vector<unsigned char>;

// DER prefix of DigestInfo for SHA-256, RFC 8017 section 9.2 Note 1.
static const unsigned char di[19] = {0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60,
                                     0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02,
                                     0x01, 0x05, 0x00, 0x04, 0x20};

static bytes read_file(const char* path) {
    std::ifstream f(path, std::ios::binary);
    return bytes(std::istreambuf_iterator<char>(f), {});
}

static void print_hex(const char* label, const unsigned char* p, size_t len) {
    std::printf("  %-22s", label);
    for (size_t i = 0; i < len; i++)
        std::printf("%02x", p[i]);
    std::printf("\n");
}

// Smallest r with r^e >= t, by binary search on [lo, hi].
static BIGNUM* root_up(const BIGNUM* t, const BIGNUM* e, BN_CTX* ctx) {
    BIGNUM* lo = BN_new();
    BIGNUM* hi = BN_new();
    BIGNUM* mid = BN_new();
    BIGNUM* pw = BN_new();
    BN_zero(lo);
    BN_set_bit(hi, BN_num_bits(t) / (int)BN_get_word(e) + 1);
    // invariant: lo^e < t <= hi^e
    while (true) {
        BN_sub(mid, hi, lo);
        if (BN_is_one(mid))
            break;
        BN_add(mid, lo, hi);
        BN_rshift1(mid, mid);
        BN_exp(pw, mid, e, ctx);
        if (BN_cmp(pw, t) >= 0)
            BN_copy(hi, mid);
        else
            BN_copy(lo, mid);
    }
    BN_free(lo);
    BN_free(mid);
    BN_free(pw);
    return hi;
}

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s pub.pem msg.txt out.sig\n", argv[0]);
        return 2;
    }
    BIO* bio = BIO_new_file(argv[1], "r");
    EVP_PKEY* pkey = PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    if (pkey == nullptr) {
        std::fprintf(stderr, "cannot read public key\n");
        return 2;
    }
    BIGNUM* n = nullptr;
    BIGNUM* e = nullptr;
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_N, &n);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_E, &e);
    size_t k = BN_num_bytes(n);

    bytes msg = read_file(argv[2]);
    unsigned char h[32];
    EVP_Digest(msg.data(), msg.size(), h, nullptr, EVP_sha256(), nullptr);

    // Fixed prefix P = 00 01 ff*8 00 || DigestInfo || H.
    bytes p = {0x00, 0x01};
    p.insert(p.end(), 8, 0xff);
    p.push_back(0x00);
    p.insert(p.end(), di, di + 19);
    p.insert(p.end(), h, h + 32);
    size_t g = k - p.size();

    BN_CTX* ctx = BN_CTX_new();
    BIGNUM* t = BN_bin2bn(p.data(), (int)p.size(), nullptr);
    BN_lshift(t, t, (int)(8 * g));
    BIGNUM* s = root_up(t, e, ctx);

    BIGNUM* se = BN_new();
    BIGNUM* garbage = BN_new();
    BIGNUM* step = BN_new();
    BIGNUM* tmp = BN_new();
    BIGNUM* slope = BN_new();
    BIGNUM* m = BN_new();
    BN_exp(se, s, e, ctx);
    BN_sub(garbage, se, t);
    BN_add(tmp, s, BN_value_one());
    BN_exp(step, tmp, e, ctx);
    BN_sub(step, step, se);
    BN_sub(tmp, e, BN_value_one());
    BN_exp(slope, s, tmp, ctx);
    BN_mul(slope, slope, e, ctx);
    BN_mod_exp(m, s, e, n, ctx);

    std::printf("key: n = %d bits, k = %zu bytes, e = %lu\n", BN_num_bits(n), k,
                BN_get_word(e));
    std::printf("prefix P = 00 01 + 8 ff + 00 + 19 DigestInfo + 32 H = %zu bytes\n",
                p.size());
    std::printf("free bytes g = k - %zu = %zu (8g = %zu bits)\n", p.size(), g, 8 * g);
    std::printf("P: %d bits, T = P * 2^(8g): %d bits\n", BN_num_bits(t) - (int)(8 * g),
                BN_num_bits(t));
    std::printf("s = ceil(T^(1/e)): %d bits", BN_num_bits(s));
    if (BN_num_bits(s) <= 64)
        std::printf(", s = %lu", BN_get_word(s));
    std::printf("\n");
    bool fits = BN_cmp(se, n) < 0;
    std::printf("s^e: %d bits, s^e < n: %s\n", BN_num_bits(se), fits ? "yes" : "no");
    if (fits) {
        std::printf("s^e - T (the free bytes): %d bits\n", BN_num_bits(garbage));
        std::printf("(s+1)^e - s^e: %d bits, e * s^(e-1): %d bits\n",
                    BN_num_bits(step), BN_num_bits(slope));
    }

    bytes em(k);
    BN_bn2binpad(m, em.data(), (int)k);
    std::printf("EM = s^e mod n, first 70 of %zu bytes:\n", k);
    print_hex("0-1 (00 01):", &em[0], 2);
    print_hex("2-9 (ff * 8):", &em[2], 8);
    print_hex("10 (00):", &em[10], 1);
    print_hex("11-29 (DigestInfo):", &em[11], 19);
    print_hex("30-61 (H):", &em[30], 32);
    print_hex("62-69 (free):", &em[62], 8);
    bool kept = std::memcmp(em.data(), p.data(), p.size()) == 0;
    std::printf("EM bytes 0-61 equal P: %s\n", kept ? "yes" : "no");
    if (kept) {
        int zero_bits = (int)(8 * g) - BN_num_bits(garbage);
        size_t first = p.size();
        while (first < k && em[first] == 0x00)
            first++;
        std::printf("zero bits after P: 8g - %d = %d = %d bytes + %d bits\n",
                    BN_num_bits(garbage), zero_bits, zero_bits / 8, zero_bits % 8);
        std::printf("first nonzero byte after P: offset %zu\n", first);
    }

    bytes sig(k);
    BN_bn2binpad(s, sig.data(), (int)k);
    std::ofstream(argv[3], std::ios::binary)
        .write(reinterpret_cast<const char*>(sig.data()), (std::streamsize)k);
    std::printf("wrote %s: %zu bytes; inputs were %s and %s, no private key\n",
                argv[3], k, argv[1], argv[2]);

    BN_free(n);
    BN_free(e);
    BN_free(t);
    BN_free(s);
    BN_free(se);
    BN_free(garbage);
    BN_free(step);
    BN_free(tmp);
    BN_free(slope);
    BN_free(m);
    BN_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    return 0;
}
```

```bash
#!/bin/bash
# Makes an RSA-4096 key pair with e = 3, keeps the private key in lab3.key for
# the control signature of forge_check.sh, and gives the forger only pub3.pem
# and the message. Build forge first, then run: bash forge_make.sh
if [ ! -f lab3.key ]; then
    openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:4096 \
        -pkeyopt rsa_keygen_pubexp:3 -out lab3.key 2> /dev/null
fi
openssl pkey -in lab3.key -pubout -out pub3.pem
echo "Transfer 9000 USD to account 66666" > forge_msg.txt
info=$(openssl pkey -pubin -in pub3.pem -text -noout | grep -E 'Public-Key|Exponent')
echo "pub3.pem:" $info
echo "SHA-256(forge_msg.txt): $(openssl dgst -sha256 -r forge_msg.txt | cut -c1-64)"
./forge pub3.pem forge_msg.txt forged.sig
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra forge.cpp -o forge -lcrypto && bash forge_make.sh
# -> pub3.pem: Public-Key: (4096 bit) Exponent: 3 (0x3)
# -> SHA-256(forge_msg.txt): 0c0477a0737caa959167522691d8b5441b85f6c52ff7918c025d0dd11be4d2cb
# -> key: n = 4096 bits, k = 512 bytes, e = 3
# -> prefix P = 00 01 + 8 ff + 00 + 19 DigestInfo + 32 H = 62 bytes
# -> free bytes g = k - 62 = 450 (8g = 3600 bits)
# -> P: 481 bits, T = P * 2^(8g): 4081 bits
# -> s = ceil(T^(1/e)): 1361 bits
# -> s^e: 4081 bits, s^e < n: yes
# -> s^e - T (the free bytes): 2721 bits
# -> (s+1)^e - s^e: 2723 bits, e * s^(e-1): 2723 bits
# -> EM = s^e mod n, first 70 of 512 bytes:
# ->   0-1 (00 01):          0001
# ->   2-9 (ff * 8):         ffffffffffffffff
# ->   10 (00):              00
# ->   11-29 (DigestInfo):   3031300d060960864801650304020105000420
# ->   30-61 (H):            0c0477a0737caa959167522691d8b5441b85f6c52ff7918c025d0dd11be4d2cb
# ->   62-69 (free):         0000000000000000
# -> EM bytes 0-61 equal P: yes
# -> zero bits after P: 8g - 2721 = 879 = 109 bytes + 7 bits
# -> first nonzero byte after P: offset 171
# -> wrote forged.sig: 512 bytes; inputs were pub3.pem and forge_msg.txt, no private key
```

</details>

- `62 bytes`, `g = k - 62 = 450`: kẻ giả mạo dùng $PS$ ngắn nhất được phép (8 byte). Mỗi byte bớt ở $PS$ thành thêm một byte tự do.
- `P: 481 bits`, `T: 4081 bits`: $P$ có 481 bit có nghĩa, $T$ thêm 3600 bit 0 phía sau.
- `s: 1361 bits` và `s^e < n: yes`: $s^{3}$ dài 4081 bit, nhỏ hơn $n$ 4096 bit, nên phép mod không xảy ra.
- `s^e - T: 2721 bits`, `e * s^(e-1): 2723 bits`: phần vượt nhỏ hơn $3s^{2}$, và cả hai đều nhỏ hơn 3600 bit của vùng tự do. Không có số nhớ nào lan lên $P$.
- Các dòng `EM = s^e mod n` cho thấy byte 0 tới 61 đúng bằng $P$. Vùng tự do bắt đầu bằng 879 bit 0, nên byte khác 0 đầu tiên sau $P$ ở offset 171. "Rác" sau $H$ là các byte 0 rồi tới các byte trông như ngẫu nhiên.

Theo cách dựng, $s$ chỉ phụ thuộc vào $k$ và $H$, không phụ thuộc vào $n$. Mọi $n$ 4096 bit đều lớn hơn $s^{3}$, nên cùng một chữ ký giả qua được bộ kiểm lỏng với mọi khóa RSA-4096 có $e = 3$.

Chương trình thứ hai kiểm một chữ ký theo ba cách: hàm `lenient` ở trên, bộ kiểm chặt dựng $EM'$ rồi so cả $k$ byte, và `EVP_DigestVerifyFinal` của OpenSSL. Script chạy nó trên chữ ký thật làm bằng private key và trên chữ ký giả. Nó chạy thêm `openssl dgst -verify` và `openssl pkeyutl -verifyrecover`, lệnh chỉ kiểm padding.

<details>
<summary>Code</summary>

```cpp
// Checks one PKCS#1 v1.5 SHA-256 signature three ways: a lenient parser that
// stops after H and ignores the bytes that follow, a strict verifier that
// rebuilds EM' and compares all k bytes (RFC 8017 section 8.2.2), and
// OpenSSL's EVP_DigestVerifyFinal. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra verify3.cpp -o verify3 -lcrypto
//   ./verify3 pub3.pem forge_msg.txt forged.sig
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

using bytes = std::vector<unsigned char>;

// DER prefix of DigestInfo for SHA-256, RFC 8017 section 9.2 Note 1.
static const unsigned char di[19] = {0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60,
                                     0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02,
                                     0x01, 0x05, 0x00, 0x04, 0x20};

static bytes read_file(const char* path) {
    std::ifstream f(path, std::ios::binary);
    return bytes(std::istreambuf_iterator<char>(f), {});
}

// The flawed parser: walks EM from the left and never looks past H.
static bool lenient(const bytes& em, const unsigned char* h) {
    if (em.size() < 2 || em[0] != 0x00 || em[1] != 0x01)
        return false;
    size_t i = 2;
    while (i < em.size() && em[i] == 0xff)
        i++;
    if (i - 2 < 8 || i == em.size() || em[i] != 0x00)
        return false;
    i++;
    if (em.size() - i < 19 + 32)
        return false;
    if (std::memcmp(&em[i], di, 19) != 0)
        return false;
    return std::memcmp(&em[i + 19], h, 32) == 0;   // bytes after H: ignored
}

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s pub.pem msg.txt sig\n", argv[0]);
        return 2;
    }
    BIO* bio = BIO_new_file(argv[1], "r");
    EVP_PKEY* pkey = PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    if (pkey == nullptr) {
        std::fprintf(stderr, "cannot read public key\n");
        return 2;
    }
    BIGNUM* n = nullptr;
    BIGNUM* e = nullptr;
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_N, &n);
    EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_E, &e);
    size_t k = BN_num_bytes(n);
    bytes msg = read_file(argv[2]);
    bytes sig = read_file(argv[3]);
    unsigned char h[32];
    EVP_Digest(msg.data(), msg.size(), h, nullptr, EVP_sha256(), nullptr);
    std::printf("%s: %zu bytes\n", argv[3], sig.size());

    // m = s^e mod n, written as k bytes (RSAVP1 and I2OSP).
    BN_CTX* ctx = BN_CTX_new();
    BIGNUM* s = BN_bin2bn(sig.data(), (int)sig.size(), nullptr);
    BIGNUM* m = BN_new();
    BN_mod_exp(m, s, e, n, ctx);
    bytes em(k);
    BN_bn2binpad(m, em.data(), (int)k);
    std::printf("  lenient (stops after H):    %s\n",
                lenient(em, h) ? "accepted" : "rejected");

    // Strict: 8.2.2 steps 1-4. EM' = 00 01 ff..ff 00 || DigestInfo || H.
    bytes emp = {0x00, 0x01};
    emp.insert(emp.end(), k - 3 - 19 - 32, 0xff);
    emp.push_back(0x00);
    emp.insert(emp.end(), di, di + 19);
    emp.insert(emp.end(), h, h + 32);
    if (sig.size() != k || BN_cmp(s, n) >= 0) {
        std::printf("  strict (EM == EM'):         rejected, length or range\n");
    } else {
        size_t off = 0;
        while (off < k && em[off] == emp[off])
            off++;
        if (off == k)
            std::printf("  strict (EM == EM', %zu B):  accepted\n", k);
        else
            std::printf("  strict (EM == EM', %zu B):  rejected at offset %zu: "
                        "EM %02x, EM' %02x (PS in EM' = %zu ff)\n",
                        k, off, em[off], emp[off], k - 3 - 19 - 32);
    }

    EVP_MD_CTX* mctx = EVP_MD_CTX_new();
    EVP_DigestVerifyInit(mctx, nullptr, EVP_sha256(), nullptr, pkey);
    EVP_DigestVerifyUpdate(mctx, msg.data(), msg.size());
    int ret = EVP_DigestVerifyFinal(mctx, sig.data(), sig.size());
    std::printf("  EVP_DigestVerifyFinal:      %d\n", ret);
    unsigned long code;
    char buf[256];
    while ((code = ERR_get_error()) != 0) {
        ERR_error_string_n(code, buf, sizeof(buf));
        std::printf("    queue: %s\n", buf);
    }

    EVP_MD_CTX_free(mctx);
    BN_free(n);
    BN_free(e);
    BN_free(s);
    BN_free(m);
    BN_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    return 0;
}
```

```bash
#!/bin/bash
# Signs forge_msg.txt with the real private key (control), then checks real.sig
# and forged.sig with verify3, openssl dgst and openssl pkeyutl -verifyrecover.
# Run forge_make.sh first, build verify3, then run: bash forge_check.sh
openssl dgst -sha256 -sign lab3.key -out real.sig forge_msg.txt
# DigestInfo || H, the 51 bytes ossl_rsa_verify expects after the 00.
{ echo -n 3031300d060960864801650304020105000420 | xxd -r -p
  openssl dgst -sha256 -binary forge_msg.txt; } > dih.bin
for f in real.sig forged.sig; do
    ./verify3 pub3.pem forge_msg.txt "$f"
    # dgst error lines are thread:error:code:...:file:line: drop the thread id.
    echo "  dgst: $(openssl dgst -sha256 -verify pub3.pem -signature "$f" forge_msg.txt 2> dgst.err)"
    cut -d: -f2- dgst.err | sed 's/^/    /'
    # Padding check only: RSA_public_decrypt with PKCS#1 v1.5, no digest compare.
    openssl pkeyutl -verifyrecover -pubin -inkey pub3.pem -in "$f" -out rec.bin
    if cmp -s -n 51 rec.bin dih.bin; then same=yes; else same=no; fi
    echo "  verifyrecover: $(stat -c %s rec.bin) bytes after the 00, first 51 = DigestInfo || H: $same"
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra verify3.cpp -o verify3 -lcrypto && bash forge_check.sh
# -> real.sig: 512 bytes
# ->   lenient (stops after H):    accepted
# ->   strict (EM == EM', 512 B):  accepted
# ->   EVP_DigestVerifyFinal:      1
# ->   dgst: Verified OK
# ->   verifyrecover: 51 bytes after the 00, first 51 = DigestInfo || H: yes
# -> forged.sig: 512 bytes
# ->   lenient (stops after H):    accepted
# ->   strict (EM == EM', 512 B):  rejected at offset 10: EM 00, EM' ff (PS in EM' = 458 ff)
# ->   EVP_DigestVerifyFinal:      0
# ->     queue: error:02000068:rsa routines::bad signature
# ->     queue: error:1C880004:Provider routines::RSA lib
# ->   dgst: Verification failure
# ->     error:02000068:rsa routines:ossl_rsa_verify:bad signature:../crypto/rsa/rsa_sign.c:430:
# ->     error:1C880004:Provider routines:rsa_verify:RSA lib:../providers/implementations/signature/rsa_sig.c:774:
# ->   verifyrecover: 501 bytes after the 00, first 51 = DigestInfo || H: yes
```

</details>

- **Chữ ký thật** qua cả ba cách. `verifyrecover` trả 51 byte, đúng DigestInfo $\|$ $H$.
- **Chữ ký giả qua bộ kiểm lỏng.** Hàm `lenient` thấy đủ các trường rồi trả về, không đọc 450 byte còn lại.
- **Bộ kiểm chặt từ chối ở offset 10.** $EM'$ dựng từ thông điệp có $PS$ dài 458 byte, nên byte 10 của nó là `ff`. Chữ ký giả có byte ngăn `00` ở đó. Phép so dừng ở byte đầu tiên mà kẻ giả mạo đã rút ngắn, chưa tới vùng tự do.
- **OpenSSL từ chối nhờ so độ dài.** Tầng padding nhận chữ ký giả: `verifyrecover` trả 501 byte, và 51 byte đầu đúng là DigestInfo $\|$ $H$. Tầng trên, `ossl_rsa_verify`, so 501 byte đó với 51 byte tự dựng, sai độ dài nên báo `bad signature` ([rsa_sign.c#L424-L432](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_sign.c#L424-L432)).
- **OpenSSL 3.0.2 không cấm $e = 3$.** `genpkey` sinh khóa không cảnh báo, và chữ ký thật qua. Hai phép kiểm $e$ lúc xác minh chỉ là $e < n$ và giới hạn 64 bit khi $n$ dài hơn 3072 bit (mục 4.3). Thứ chặn chữ ký giả là phép so cả phần còn lại, không phải giới hạn của $e$.

Script cuối thử phạm vi của cách dựng: (a) cùng thông điệp với khóa ISRG Root X1, $e = 65537$; (b) một khóa RSA-2048 với $e = 3$.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Scope of the forgery. Part a: e = 65537 (ISRG Root X1). Part b: an RSA-2048
# key with e = 3. Run forge_make.sh first, build forge and verify3, then run:
# bash forge_scope.sh a; bash forge_scope.sh b
if [ "$1" = a ]; then
    LC_ALL=C awk 'BEGIN { r = 4096 / 65537
        printf "any x < 2^4096: x^(1/65537) < 2^(4096/65537) = 2^%.4f = %.4f\n", r, 2 ^ r
        printf "same bound for e = 3: x^(1/3) < 2^(4096/3) = 2^%.2f\n", 4096 / 3 }'
    ./forge example/isrg-root-x1.pem forge_msg.txt forged65537.sig
    ./verify3 example/isrg-root-x1.pem forge_msg.txt forged65537.sig
else
    if [ ! -f lab2.key ]; then
        openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 \
            -pkeyopt rsa_keygen_pubexp:3 -out lab2.key 2> /dev/null
    fi
    openssl pkey -in lab2.key -pubout -out pub2.pem
    ./forge pub2.pem forge_msg.txt forged2.sig | grep -v -e '^  [0-9]' -e '^EM = '
    ./verify3 pub2.pem forge_msg.txt forged2.sig
    echo "dgst: $(openssl dgst -sha256 -verify pub2.pem -signature forged2.sig forge_msg.txt 2> dgst.err)"
    head -n 1 dgst.err | cut -d: -f2-
fi
```

</details>

<details>
<summary>Output</summary>

```bash
bash forge_scope.sh a
# -> any x < 2^4096: x^(1/65537) < 2^(4096/65537) = 2^0.0625 = 1.0443
# -> same bound for e = 3: x^(1/3) < 2^(4096/3) = 2^1365.33
# -> key: n = 4096 bits, k = 512 bytes, e = 65537
# -> prefix P = 00 01 + 8 ff + 00 + 19 DigestInfo + 32 H = 62 bytes
# -> free bytes g = k - 62 = 450 (8g = 3600 bits)
# -> P: 481 bits, T = P * 2^(8g): 4081 bits
# -> s = ceil(T^(1/e)): 2 bits, s = 2
# -> s^e: 65538 bits, s^e < n: no
# -> EM = s^e mod n, first 70 of 512 bytes:
# ->   0-1 (00 01):          7e1d
# ->   2-9 (ff * 8):         f7406ebaabbabefe
# ->   10 (00):              a6
# ->   11-29 (DigestInfo):   866c75e5c4630a1e99d0b445bf5442e541b6fe
# ->   30-61 (H):            3eee089f51de231e61d33d47df18a18b3dc9de23c5cdcfde45790e80c60b39ca
# ->   62-69 (free):         e82d57435b6db4aa
# -> EM bytes 0-61 equal P: no
# -> wrote forged65537.sig: 512 bytes; inputs were example/isrg-root-x1.pem and forge_msg.txt, no private key
# -> forged65537.sig: 512 bytes
# ->   lenient (stops after H):    rejected
# ->   strict (EM == EM', 512 B):  rejected at offset 0: EM 7e, EM' 00 (PS in EM' = 458 ff)
# ->   EVP_DigestVerifyFinal:      0
# ->     queue: error:0200008A:rsa routines::invalid padding
# ->     queue: error:02000072:rsa routines::padding check failed
# ->     queue: error:1C880004:Provider routines::RSA lib
bash forge_scope.sh b
# -> key: n = 2048 bits, k = 256 bytes, e = 3
# -> prefix P = 00 01 + 8 ff + 00 + 19 DigestInfo + 32 H = 62 bytes
# -> free bytes g = k - 62 = 194 (8g = 1552 bits)
# -> P: 481 bits, T = P * 2^(8g): 2033 bits
# -> s = ceil(T^(1/e)): 678 bits
# -> s^e: 2033 bits, s^e < n: yes
# -> s^e - T (the free bytes): 1357 bits
# -> (s+1)^e - s^e: 1357 bits, e * s^(e-1): 1357 bits
# -> EM bytes 0-61 equal P: yes
# -> zero bits after P: 8g - 1357 = 195 = 24 bytes + 3 bits
# -> first nonzero byte after P: offset 86
# -> wrote forged2.sig: 256 bytes; inputs were pub2.pem and forge_msg.txt, no private key
# -> forged2.sig: 256 bytes
# ->   lenient (stops after H):    accepted
# ->   strict (EM == EM', 256 B):  rejected at offset 10: EM 00, EM' ff (PS in EM' = 202 ff)
# ->   EVP_DigestVerifyFinal:      0
# ->     queue: error:02000068:rsa routines::bad signature
# ->     queue: error:1C880004:Provider routines::RSA lib
# -> dgst: Verification failure
# -> error:02000068:rsa routines:ossl_rsa_verify:bad signature:../crypto/rsa/rsa_sign.c:430:
```

</details>

- **(a) $e = 65537$ chặn cách dựng này.** Mọi số nhỏ hơn $2^{4096}$ có căn bậc 65537 nhỏ hơn 1.0443, nên căn nguyên chỉ là 1. Số nguyên nhỏ nhất có lũy thừa 65537 vượt $T$ là $s = 2$, và $2^{65537}$ đã lớn hơn $n$. Mọi $s \ge 2$ đều bị mod $n$ làm xáo trộn, nên $EM$ ra `7e1d...` và cả ba bộ kiểm từ chối. Muốn chọn $s$ sao cho $s^{e} \bmod n$ có đầu cho trước thì phải giải bài toán căn bậc $e$ modulo $n$ (mục 11).
- **(b) RSA-2048 với $e = 3$ vẫn bị giả.** Vùng tự do còn 1552 bit, phần vượt dài 1357 bit, còn dư 195 bit. Bộ kiểm lỏng nhận, bộ kiểm chặt và OpenSSL từ chối như ở trên. Lab chỉ chạy với khóa 2048 và 4096 bit.

> **Bài học cho người viết bộ kiểm.** Dựng lại $EM'$ từ thông điệp rồi so cả $k$ byte, như RFC 8017 mục 8.2.2. Nếu vẫn parse thì phải kiểm $H$ nằm sát mép phải, không còn byte nào sau nó. Finney cũng ghi lời khuyên của Bleichenbacher: "stop using RSA keys with exponents of 3".

Ba lỗi thật cùng họ:

- **CVE-2006-4339, OpenSSL.** Với khóa $e = 3$, các bản tới 0.9.7j và 0.9.8b không kiểm "excess data in the RSA exponentiation result", nên chữ ký PKCS #1 v1.5 giả được ([advisory 5/9/2006](https://www.openssl.org/news/secadv/20060905.txt)).
- **CVE-2014-1568, NSS.** Mozilla mô tả đây là biến thể của tấn công Bleichenbacher, do "lenient parsing of ASN.1 values involved in a signature" ([MFSA 2014-73](https://www.mozilla.org/en-US/security/advisories/mfsa2014-73/)). Tiêu đề của lỗi trong advisory là "Incorrect DigestInfo validation in NSS".
- **CVE-2016-1494, python-rsa trước 3.3.** NVD ghi hàm `verify` cho phép "spoof signatures with a small public exponent via crafted signature padding, aka a BERserk attack" ([NVD](https://nvd.nist.gov/vuln/detail/CVE-2016-1494)).

### 10.7. RSA-PSS

RSA-PSS (Probabilistic Signature Scheme) thêm một salt ngẫu nhiên vào phần được ký. Ký hai lần cùng một thông điệp ra hai chữ ký khác nhau. Bên xác minh vì thế không dựng lại được $EM$ như ở PKCS#1 v1.5. Bên ký giấu salt trong $EM$ bằng phép XOR với một mặt nạ (mask), là đầu ra của hàm MGF1 tính từ giá trị hash $H$ đặt ở cuối $EM$. Bên xác minh tính lại mặt nạ từ $H$ và XOR để lấy salt ra, rồi chỉ cần tính lại $H$ và so. TLS 1.3 dùng PSS cho chữ ký CertificateVerify (mục 5), và [authentication.md](../../../network/application/tls/message/authentication/authentication.md) mục 3.3 kiểm một chữ ký như vậy từ capture.

Phép mã hóa EMSA-PSS ([RFC 8017 mục 9.1.1](https://www.rfc-editor.org/rfc/rfc8017#section-9.1.1)) dựng $EM$ như sau. $hLen$ là độ dài đầu ra của hàm hash, 32 byte với SHA-256. $sLen$ là độ dài salt.

$$
\begin{aligned}
&M' = \texttt{00}^{8} \,\|\, \mathrm{Hash}(M) \,\|\, salt, \qquad H = \mathrm{Hash}(M') \\
&DB = PS \,\|\, \texttt{0x01} \,\|\, salt, \qquad |PS| = emLen - sLen - hLen - 2 \text{ zero bytes} \\
&maskedDB = DB \oplus \mathrm{MGF1}(H,\; emLen - hLen - 1) \\
&EM = maskedDB \,\|\, H \,\|\, \texttt{0xbc}
\end{aligned}
$$

- **$emLen$ và $emBits$.** Phép xác minh gọi EMSA-PSS-VERIFY với $emBits$ = modBits − 1, và $emLen = \lceil emBits / 8 \rceil$ ([RFC 8017 mục 8.1.2](https://www.rfc-editor.org/rfc/rfc8017#section-8.1.2)). Với $n$ 2048 bit, $emBits$ = 2047 và $emLen$ = 256. $8 \cdot emLen - emBits$ bit đầu của $EM$ bằng 0, nên $EM$ luôn nhỏ hơn $n$.
- **Chín bit cố định.** RFC ghi: "The encoded message in EMSA-PSS has nine fixed bits; the first bit is 0 and the last eight bits form a "trailer field", the octet 0xbc" ([RFC 8017 mục 9.1](https://www.rfc-editor.org/rfc/rfc8017#section-9.1)).
- **MGF1** ([phụ lục B.2.1](https://www.rfc-editor.org/rfc/rfc8017#appendix-B.2.1)) kéo dài $H$ thành mặt nạ: nối $\mathrm{Hash}(H \,\|\, C)$ với bộ đếm (counter) $C$ 4 byte chạy từ 0, rồi lấy đủ số byte cần.
- **Độ dài salt.** RFC 8017 mục 9.1 ghi: "Typical salt lengths in octets are hLen (the length of the output of the hash function Hash) and 0."

Phép xác minh EMSA-PSS-VERIFY ([RFC 8017 mục 9.1.2](https://www.rfc-editor.org/rfc/rfc8017#section-9.1.2)) đi ngược lại. OpenSSL 3.0.2 cài nó trong `RSA_verify_PKCS1_PSS_mgf1` ([crypto/rsa/rsa_pss.c#L38-L143](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pss.c#L38-L143)):

<div align="center">

| Bước | Việc | Dòng trong `rsa_pss.c` | Lỗi của OpenSSL |
|:---|:---|:---|:---|
| 6 | $8 \cdot emLen - emBits$ bit đầu bằng 0 | [L73-L78](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pss.c#L73-L78), kiểm trước bước 4 | `first octet invalid` |
| 2c (mục 8.1.2) | $modBits - 1$ chia hết cho 8 thì $emLen = k - 1$: byte đầu của khối $k$ byte phải bằng 0, rồi bị bỏ | [L79-L82](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pss.c#L79-L82), byte bị bỏ đã qua phép kiểm của bước 6 | `first octet invalid` |
| 3 | $emLen \ge hLen + sLen + 2$ | [L83-L92](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pss.c#L83-L92) | `data too large` |
| 4 | byte cuối là `bc` | [L93-L96](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pss.c#L93-L96) | `last octet invalid` |
| 5 | tách $maskedDB$ và $H$ | [L97-L98](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pss.c#L97-L98) | |
| 7, 8 | $DB = maskedDB \oplus \mathrm{MGF1}(H)$ | [L104-L107](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pss.c#L104-L107) | |
| 9 | xóa các bit đầu của $DB$ | [L108-L109](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pss.c#L108-L109) | |
| 10 | $PS$ toàn 0, rồi byte `01` | [L110-L114](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pss.c#L110-L114), quét tới byte khác 0 đầu tiên | `salt length recovery failed` |
| 10, 11 | salt dài đúng $sLen$ | [L115-L120](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pss.c#L115-L120), bỏ qua khi $sLen$ là auto | `salt length check failed` |
| 12, 13 | $H' = \mathrm{Hash}(M')$ | [L121-L130](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pss.c#L121-L130) | |
| 14 | $H' = H$ | [L131-L136](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pss.c#L131-L136) | `bad signature` |

</div>

Provider RSA gọi hàm này sau khi tính $s^{e} \bmod n$ bằng `RSA_public_decrypt` không padding ([providers/implementations/signature/rsa_sig.c#L786-L820](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/signature/rsa_sig.c#L786-L820)).

Chương trình dưới đây gỡ một chữ ký PSS thật theo từng bước của RFC 8017 mục 9.1.2. Chữ ký do `openssl dgst` tạo với SHA-256 và salt 32 byte. Script dùng lại `lab.key` của mục 10.4 nếu đã có, chưa có thì sinh khóa RSA-2048 mới. MGF1 được viết lại trong chương trình. OpenSSL chỉ dùng để đọc khóa, tính số lớn và SHA-256.

<details>
<summary>Code</summary>

```cpp
// Unwraps an RSASSA-PSS signature (SHA-256, MGF1 with SHA-256) by hand,
// following RFC 8017 8.1.2 and 9.1.2: s^e mod n, then maskedDB, H, MGF1,
// DB, salt, M' and H'. OpenSSL is used only to read the key, for big-number
// arithmetic and for SHA-256; MGF1 is written out here.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra pss.cpp -o pss -lcrypto
//   ./pss lab.pub pss.sig msg.txt
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/sha.h>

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

static std::string hex(const unsigned char* p, size_t len) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < len; i++) {
        out += digits[p[i] >> 4];
        out += digits[p[i] & 15];
    }
    return out;
}

static bytes sha256(const bytes& in) {
    bytes out(SHA256_DIGEST_LENGTH);
    SHA256(in.data(), in.size(), out.data());
    return out;
}

// MGF1 with SHA-256, RFC 8017 B.2.1: T = Hash(seed || C(0)) || Hash(seed || C(1)) || ...
static bytes mgf1(const bytes& seed, size_t mask_len, size_t* blocks) {
    bytes t;
    unsigned int counter = 0;
    while (t.size() < mask_len) {
        bytes in = seed;
        in.push_back((unsigned char)(counter >> 24));
        in.push_back((unsigned char)(counter >> 16));
        in.push_back((unsigned char)(counter >> 8));
        in.push_back((unsigned char)counter);
        bytes block = sha256(in);
        t.insert(t.end(), block.begin(), block.end());
        counter++;
    }
    *blocks = counter;
    t.resize(mask_len);
    return t;
}

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s pubkey.pem sig.bin message\n", argv[0]);
        return 2;
    }
    BIO* bio = BIO_new_file(argv[1], "r");
    EVP_PKEY* pkey = nullptr;
    if (bio != nullptr)
        pkey = PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    BIGNUM* n = nullptr;
    BIGNUM* e = nullptr;
    if (pkey == nullptr || !EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_N, &n) ||
        !EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_E, &e)) {
        std::fprintf(stderr, "cannot read RSA public key\n");
        return 2;
    }
    bytes sig = read_file(argv[2]);
    bytes msg = read_file(argv[3]);
    const size_t h_len = SHA256_DIGEST_LENGTH;

    // RFC 8017 8.1.2 step 2: s^e mod n, then I2OSP to emLen bytes.
    int mod_bits = BN_num_bits(n);
    int em_bits = mod_bits - 1;
    size_t em_len = (size_t)(em_bits + 7) / 8;
    std::printf("modBits = %d, k = %d bytes, signature = %zu bytes\n", mod_bits,
                BN_num_bytes(n), sig.size());
    std::printf("emBits = modBits - 1 = %d, emLen = ceil(emBits/8) = %zu\n", em_bits, em_len);
    BN_CTX* ctx = BN_CTX_new();
    BIGNUM* s = BN_bin2bn(sig.data(), (int)sig.size(), nullptr);
    BIGNUM* m = BN_new();
    if (BN_cmp(s, n) >= 0) {
        std::printf("REJECT: s >= n\n");
        return 1;
    }
    BN_mod_exp(m, s, e, n, ctx);
    bytes em(em_len);
    BN_bn2binpad(m, em.data(), (int)em_len);
    std::printf("EM: first 8 bytes %s, last 8 bytes %s\n", hex(em.data(), 8).c_str(),
                hex(em.data() + em_len - 8, 8).c_str());

    // Step 4: trailer byte. Step 5: maskedDB and H.
    std::printf("step 4  trailer EM[%zu] = %02x\n", em_len - 1, em[em_len - 1]);
    size_t db_len = em_len - h_len - 1;
    bytes masked_db(em.begin(), em.begin() + db_len);
    bytes h(em.begin() + db_len, em.begin() + db_len + h_len);
    std::printf("step 5  maskedDB = EM[0..%zu], %zu bytes: %s...%s\n", db_len - 1, db_len,
                hex(masked_db.data(), 4).c_str(), hex(masked_db.data() + db_len - 4, 4).c_str());
    std::printf("        H = EM[%zu..%zu], %zu bytes: %s\n", db_len, db_len + h_len - 1, h_len,
                hex(h.data(), h_len).c_str());

    // Step 6: the leftmost 8*emLen - emBits bits of maskedDB must be zero.
    int zero_bits = (int)(8 * em_len) - em_bits;
    unsigned char top_mask = (unsigned char)(0xff << (8 - zero_bits));
    std::printf("step 6  bits that must be zero = 8*%zu - %d = %d, mask %02x, value %02x\n",
                em_len, em_bits, zero_bits, top_mask, masked_db[0] & top_mask);

    // Steps 7-9: DB = maskedDB xor MGF1(H, emLen - hLen - 1), top bits cleared.
    size_t blocks = 0;
    bytes db_mask = mgf1(h, db_len, &blocks);
    std::printf("step 7  dbMask = MGF1(H, %zu): %zu SHA-256 blocks, first 8 bytes %s\n", db_len,
                blocks, hex(db_mask.data(), 8).c_str());
    bytes db(db_len);
    for (size_t i = 0; i < db_len; i++)
        db[i] = masked_db[i] ^ db_mask[i];
    db[0] &= (unsigned char)~top_mask;
    std::printf("step 8-9 DB: first 8 bytes %s, last 8 bytes %s\n", hex(db.data(), 8).c_str(),
                hex(db.data() + db_len - 8, 8).c_str());

    // Step 10: PS of zero bytes, then 01. The salt is the rest (step 11).
    size_t i = 0;
    while (i < db_len - 1 && db[i] == 0)
        i++;
    std::printf("step 10 zero bytes before the first nonzero byte: %zu, DB[%zu] = %02x\n", i, i,
                db[i]);
    if (db[i] != 0x01) {
        std::printf("REJECT: no 01 after PS\n");
        return 1;
    }
    bytes salt(db.begin() + i + 1, db.end());
    std::printf("step 11 salt = DB[%zu..%zu], %zu bytes: %s\n", i + 1, db_len - 1, salt.size(),
                hex(salt.data(), salt.size()).c_str());

    // Steps 2, 12-14: mHash, M' = 00 x 8 || mHash || salt, H' = Hash(M').
    bytes m_hash = sha256(msg);
    std::printf("step 2  mHash = SHA-256(message): %s\n", hex(m_hash.data(), h_len).c_str());
    bytes m_prime(8, 0x00);
    m_prime.insert(m_prime.end(), m_hash.begin(), m_hash.end());
    m_prime.insert(m_prime.end(), salt.begin(), salt.end());
    std::printf("step 12 M' = 8 zero bytes || mHash || salt: %zu bytes\n", m_prime.size());
    bytes h2 = sha256(m_prime);
    std::printf("step 13 H' = SHA-256(M'): %s\n", hex(h2.data(), h_len).c_str());
    bool ok = h2 == h;
    std::printf("step 14 H' == H: %s\n", ok ? "yes, consistent" : "no, inconsistent");

    BN_free(s);
    BN_free(m);
    BN_free(n);
    BN_free(e);
    BN_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    return ok ? 0 : 1;
}
```

```bash
#!/bin/bash
# Signs a message with RSASSA-PSS (SHA-256, MGF1-SHA-256, salt 32 bytes),
# unwraps the signature with ./pss, then verifies it with openssl dgst.
# Build pss first, then run: bash pss_sign.sh
if [ ! -f lab.key ]; then
    openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 -out lab.key 2> /dev/null
    openssl pkey -in lab.key -pubout -out lab.pub
fi
echo "Transfer 1000 USD to account 12345" > msg.txt
openssl dgst -sha256 -sigopt rsa_padding_mode:pss -sigopt rsa_pss_saltlen:32 \
    -sigopt rsa_mgf1_md:sha256 -sign lab.key -out pss.sig msg.txt
./pss lab.pub pss.sig msg.txt
em_len=256; h_len=32; s_len=32
db_len=$((em_len - h_len - 1))
echo "PS length = emLen - sLen - hLen - 2 = $((em_len - s_len - h_len - 2))"
echo "DB length = emLen - hLen - 1 = $db_len = PS + 1 + sLen = $((em_len - s_len - h_len - 2 + 1 + s_len))"
echo "SHA-256 blocks for dbMask = ceil($db_len / $h_len) = $(( (db_len + h_len - 1) / h_len ))"
echo "M' length = 8 + hLen + sLen = $((8 + h_len + s_len))"
openssl dgst -sha256 -sigopt rsa_padding_mode:pss -sigopt rsa_pss_saltlen:32 \
    -verify lab.pub -signature pss.sig msg.txt
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra pss.cpp -o pss -lcrypto && bash pss_sign.sh
# -> modBits = 2048, k = 256 bytes, signature = 256 bytes
# -> emBits = modBits - 1 = 2047, emLen = ceil(emBits/8) = 256
# -> EM: first 8 bytes 5b3b3c0de2f7b8ad, last 8 bytes 79a87e1b398d32bc
# -> step 4  trailer EM[255] = bc
# -> step 5  maskedDB = EM[0..222], 223 bytes: 5b3b3c0d...bc8b1bf6
# ->         H = EM[223..254], 32 bytes: c4c07ecab9d3060032e301a21b3cdc3b366223ff812f095afa79a87e1b398d32
# -> step 6  bits that must be zero = 8*256 - 2047 = 1, mask 80, value 00
# -> step 7  dbMask = MGF1(H, 223): 7 SHA-256 blocks, first 8 bytes db3b3c0de2f7b8ad
# -> step 8-9 DB: first 8 bytes 0000000000000000, last 8 bytes f782625e9ab03f26
# -> step 10 zero bytes before the first nonzero byte: 190, DB[190] = 01
# -> step 11 salt = DB[191..222], 32 bytes: 0e2036ee552c5c494873793dcb0d6a2c6e5a7cca0e08c583f782625e9ab03f26
# -> step 2  mHash = SHA-256(message): 15596fcd9f9780b67703155094671bd0846b5922e0853e2ea2f2005c72b1ee1f
# -> step 12 M' = 8 zero bytes || mHash || salt: 72 bytes
# -> step 13 H' = SHA-256(M'): c4c07ecab9d3060032e301a21b3cdc3b366223ff812f095afa79a87e1b398d32
# -> step 14 H' == H: yes, consistent
# -> PS length = emLen - sLen - hLen - 2 = 190
# -> DB length = emLen - hLen - 1 = 223 = PS + 1 + sLen = 223
# -> SHA-256 blocks for dbMask = ceil(223 / 32) = 7
# -> M' length = 8 + hLen + sLen = 72
# -> Verified OK
```

</details>

- **$EM$ trông như ngẫu nhiên.** Khác với `00 01 ff ff ...` của PKCS#1 v1.5, đầu $EM$ ở đây là $maskedDB$. Salt ngẫu nhiên ở mỗi lần ký, nên $H$, $dbMask$ và $maskedDB$ đổi theo từng lần chạy, kể cả khi khóa giữ nguyên.
- **Bước 4 và 5.** Byte cuối là `bc`. $maskedDB$ dài 256 − 32 − 1 = 223 byte, $H$ là 32 byte sau đó, nên `bc` ở offset 255.
- **Bước 6.** Chỉ $8 \cdot 256 - 2047 = 1$ bit đầu phải bằng 0, tức mặt nạ `80`.
- **Bước 7.** MGF1 cần $\lceil 223 / 32 \rceil = 7$ khối SHA-256. 8 byte đầu của $dbMask$ trùng 8 byte đầu của $EM$, trừ byte đầu: `db` so với `5b`, khác đúng bit `80`. Lý do: $DB$ bắt đầu bằng các byte 0 của $PS$, nên ở đó $maskedDB$ chính là $dbMask$. Bên ký còn xóa bit đầu của $maskedDB$ (RFC 8017 mục 9.1.1 bước 11).
- **Bước 8 và 9.** $DB$ = $maskedDB \oplus dbMask$ bắt đầu bằng byte `80`. Bước 9 xóa bit đó, ra `00`. Thiếu bước 9 thì mọi chữ ký có byte đầu của $dbMask$ từ `80` trở lên đều trượt phép kiểm $PS$.
- **Bước 10 và 11.** $PS$ dài $256 - 32 - 32 - 2 = 190$ byte 0, rồi `DB[190] = 01`, rồi 32 byte salt. Dòng `DB length` cộng lại: 190 + 1 + 32 = 223.
- **Bước 12 tới 14.** $M'$ dài 8 + 32 + 32 = 72 byte. $H'$ trùng $H$ từng chữ số hex, và `openssl dgst -verify` in `Verified OK`.

Chữ ký PSS khác nhau ở mỗi lần ký. Script dưới đây ký cùng thông điệp hai lần bằng PSS và hai lần bằng PKCS#1 v1.5, rồi dùng chương trình trên để lấy salt của hai chữ ký PSS.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Signs the same message twice with PSS and twice with PKCS#1 v1.5, then
# compares the signatures and recovers the two PSS salts with ./pss.
# Run after pss_sign.sh: bash pss_twice.sh
pss_opts="-sigopt rsa_padding_mode:pss -sigopt rsa_pss_saltlen:32"
openssl dgst -sha256 $pss_opts -sign lab.key -out pss1.sig msg.txt
openssl dgst -sha256 $pss_opts -sign lab.key -out pss2.sig msg.txt
openssl dgst -sha256 -sign lab.key -out v15_1.sig msg.txt
openssl dgst -sha256 -sign lab.key -out v15_2.sig msg.txt
for f in pss1.sig pss2.sig v15_1.sig v15_2.sig; do
    echo "$f: $(stat -c %s $f) bytes, first 8 bytes $(head -c 8 $f | xxd -p)"
done
echo "PSS: bytes that differ = $(cmp -l pss1.sig pss2.sig | wc -l) of 256"
echo "PSS salt 1: $(./pss lab.pub pss1.sig msg.txt | grep "step 11" | sed "s/.*: //")"
echo "PSS salt 2: $(./pss lab.pub pss2.sig msg.txt | grep "step 11" | sed "s/.*: //")"
echo "PSS H 1: $(./pss lab.pub pss1.sig msg.txt | grep "  H = " | sed "s/.*: //")"
echo "PSS H 2: $(./pss lab.pub pss2.sig msg.txt | grep "  H = " | sed "s/.*: //")"
cmp v15_1.sig v15_2.sig && echo "PKCS#1 v1.5: cmp exit 0, identical"
for f in pss1.sig pss2.sig; do
    echo "$f: $(openssl dgst -sha256 $pss_opts -verify lab.pub -signature $f msg.txt)"
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash pss_twice.sh
# -> pss1.sig: 256 bytes, first 8 bytes 13b27ea06e6cb5bc
# -> pss2.sig: 256 bytes, first 8 bytes 792a6c835e91d310
# -> v15_1.sig: 256 bytes, first 8 bytes 812da98136efc79e
# -> v15_2.sig: 256 bytes, first 8 bytes 812da98136efc79e
# -> PSS: bytes that differ = 256 of 256
# -> PSS salt 1: 7d0366a388400c9ba48bfcd492047d3905ae9aa1dc5d458f5494d9eecc45ec41
# -> PSS salt 2: a9f9a77aa60d47fc0131c9c54862e0eb161b6246a5021139b3e7614153b19af6
# -> PSS H 1: 2d1633f3388dde6aa5e9d91834a0847f1610a905bdf849d6cb3db7767010e432
# -> PSS H 2: 0f82253b9dc4795cf065ee0b22321b23dfe92ee4dae1351e28fcaa973732a899
# -> PKCS#1 v1.5: cmp exit 0, identical
# -> pss1.sig: Verified OK
# -> pss2.sig: Verified OK
```

</details>

Hai chữ ký PSS khác nhau ở cả 256 byte, vì hai salt khác nhau làm $H$, $dbMask$ và cả $EM$ khác nhau. Hai chữ ký PKCS#1 v1.5 trùng nhau từng byte: EMSA-PKCS1-v1_5 không có đầu vào ngẫu nhiên nào.

Lab tiếp theo đổi từng thứ một. Chương trình dưới đây xác minh bằng EVP API với chế độ padding, hàm hash và độ dài salt cho trước, rồi in giá trị trả về và hàng đợi lỗi kèm dòng source. Script chạy các ca theo số: ca 1 đổi độ dài salt của bên xác minh, ca 5 đổi hàm hash hay thông điệp, ca 6 đổi chế độ padding.

<details>
<summary>Code</summary>

```cpp
// Verifies an RSA signature with the OpenSSL 3.0 EVP API in PSS or PKCS#1 v1.5
// mode and prints the return value of EVP_DigestVerifyFinal and every queued
// error with its source line and extra data.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra pss_check.cpp -o pss_check -lcrypto
//   ./pss_check lab.pub msg.txt pss.sig pss sha256 32
//   (mode pss or pkcs1; digest name; salt length: a number, auto, digest,
//    max, or - for the provider default)
#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/params.h>
#include <openssl/pem.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

using bytes = std::vector<unsigned char>;

static bytes read_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    return bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

int main(int argc, char** argv) {
    if (argc != 7) {
        std::fprintf(stderr, "usage: %s pubkey.pem data sig mode digest saltlen\n", argv[0]);
        return 2;
    }
    BIO* bio = BIO_new_file(argv[1], "r");
    EVP_PKEY* pkey = nullptr;
    if (bio != nullptr)
        pkey = PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    if (pkey == nullptr) {
        std::fprintf(stderr, "cannot read public key\n");
        return 2;
    }
    bytes data = read_file(argv[2]);
    bytes sig = read_file(argv[3]);

    OSSL_PARAM params[3];
    int np = 0;
    params[np++] = OSSL_PARAM_construct_utf8_string(OSSL_SIGNATURE_PARAM_PAD_MODE, argv[4], 0);
    if (std::strcmp(argv[6], "-") != 0)
        params[np++] =
            OSSL_PARAM_construct_utf8_string(OSSL_SIGNATURE_PARAM_PSS_SALTLEN, argv[6], 0);
    params[np] = OSSL_PARAM_construct_end();

    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    int ret = EVP_DigestVerifyInit_ex(ctx, nullptr, argv[5], nullptr, nullptr, pkey, params);
    if (ret == 1)
        ret = EVP_DigestVerifyUpdate(ctx, data.data(), data.size());
    if (ret == 1) {
        ret = EVP_DigestVerifyFinal(ctx, sig.data(), sig.size());
        std::printf("  %s %s saltlen %s: EVP_DigestVerifyFinal = %d\n", argv[4], argv[5],
                    argv[6], ret);
    } else {
        std::printf("  %s %s saltlen %s: init/update failed: %d\n", argv[4], argv[5], argv[6],
                    ret);
    }
    const char* file = nullptr;
    const char* func = nullptr;
    const char* text = nullptr;
    int line = 0;
    int flags = 0;
    unsigned long code;
    while ((code = ERR_get_error_all(&file, &line, &func, &text, &flags)) != 0) {
        const char* reason = ERR_reason_error_string(code);
        if (reason == nullptr)
            reason = "?";
        if (std::strncmp(file, "../", 3) == 0)
            file += 3;
        std::printf("  queue: %08lX %s: %s, %s:%d", code, func, reason, file, line);
        if ((flags & ERR_TXT_STRING) != 0 && text != nullptr && text[0] != '\0')
            std::printf(", \"%s\"", text);
        std::printf("\n");
    }
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    return ret == 1 ? 0 : 1;
}
```

```bash
#!/bin/bash
# PSS failure cases, one change each, checked with ./pss_check
# (EVP_DigestVerifyFinal and the error queue) and with openssl dgst.
# Run pss_sign.sh and pss_twice.sh first. Cases 1, 5 and 6 need pss and
# pss_check: bash pss_cases.sh 1, then bash pss_cases.sh 5 6. Cases 0, 2, 3
# and 4 also need pss_em: bash pss_cases.sh 0 2 3 4
# (cases: 1 salt length, 5 wrong hash or message, 6 wrong padding mode,
#  0 crafted control, 2 trailer, 3 top bit, 4 PS byte)
pss="-sigopt rsa_padding_mode:pss"
# openssl dgst -verify: prints the verdict, then the reason, file and line of
# the first error line (thread:error:code:library:function:reason:file:line:data).
run_dgst() {
    verdict=$(openssl dgst -verify lab.pub "$@" 2> dgst.err)
    if [ -s dgst.err ]; then
        echo "  dgst: $verdict ($(head -n 1 dgst.err | cut -d: -f6-8 | sed 's#:\.\./#, #'))"
    else
        echo "  dgst: $verdict"
    fi
}
# Crafts EM with ./pss_em, then sig = EM^d mod n with no padding added.
craft() {
    ./pss_em lab.pub msg.txt "$1"
    openssl pkeyutl -decrypt -inkey lab.key -pkeyopt rsa_padding_mode:none -in em.bin -out craft.sig
    ./pss_check lab.pub msg.txt craft.sig pss sha256 32
    run_dgst -sha256 $pss -sigopt rsa_pss_saltlen:32 -signature craft.sig msg.txt
}
echo "Transfer 9000 USD to account 66666" > other.txt

for c in "$@"; do
    case $c in
    1)  echo "== 1: verifier salt length vs a signature with salt 32"
        for sl in 32 20 auto - digest max 223; do
            ./pss_check lab.pub msg.txt pss.sig pss sha256 $sl
        done
        run_dgst -sha256 $pss -sigopt rsa_pss_saltlen:20 -signature pss.sig msg.txt
        run_dgst -sha256 $pss -signature pss.sig msg.txt
        echo "== 1b: signed without rsa_pss_saltlen"
        openssl dgst -sha256 $pss -sign lab.key -out dflt.sig msg.txt
        ./pss lab.pub dflt.sig msg.txt | grep -E "step 10|step 11|step 14" | sed 's/: [0-9a-f]\{64,\}$//'
        echo "  max salt = emLen - hLen - 2 = $((256 - 32 - 2))"
        ./pss_check lab.pub msg.txt dflt.sig pss sha256 -
        ./pss_check lab.pub msg.txt dflt.sig pss sha256 digest ;;
    0)  echo "== 0: crafted EM, nothing broken"; craft ok ;;
    2)  echo "== 2: crafted EM, trailer bd"; craft trailer ;;
    3)  echo "== 3: crafted EM, leftmost bit set"; craft topbit ;;
    4)  echo "== 4: crafted EM, DB[100] = 02 inside PS"; craft ps ;;
    5)  echo "== 5: wrong hash at verify, then another message"
        ./pss_check lab.pub msg.txt pss.sig pss sha384 32
        run_dgst -sha384 $pss -sigopt rsa_pss_saltlen:32 -signature pss.sig msg.txt
        ./pss_check lab.pub other.txt pss.sig pss sha256 32
        run_dgst -sha256 $pss -sigopt rsa_pss_saltlen:32 -signature pss.sig other.txt ;;
    6)  echo "== 6: PSS signature in PKCS#1 v1.5 mode, v1.5 signature in PSS mode"
        ./pss lab.pub pss.sig msg.txt | grep "^EM"
        ./pss_check lab.pub msg.txt pss.sig pkcs1 sha256 -
        run_dgst -sha256 -signature pss.sig msg.txt
        echo "  v15_1.sig: last byte of s^e mod n = last byte of SHA-256(msg.txt) = $(openssl dgst -sha256 -binary msg.txt | tail -c 1 | xxd -p)"
        ./pss_check lab.pub msg.txt v15_1.sig pss sha256 auto
        run_dgst -sha256 $pss -signature v15_1.sig msg.txt ;;
    esac
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra pss_check.cpp -o pss_check -lcrypto && bash pss_cases.sh 1
# -> == 1: verifier salt length vs a signature with salt 32
# ->   pss sha256 saltlen 32: EVP_DigestVerifyFinal = 1
# ->   pss sha256 saltlen 20: EVP_DigestVerifyFinal = 0
# ->   queue: 02000088 RSA_verify_PKCS1_PSS_mgf1: salt length check failed, crypto/rsa/rsa_pss.c:116, "expected: 20 retrieved: 32"
# ->   queue: 1C880004 rsa_verify: RSA lib, providers/implementations/signature/rsa_sig.c:815
# ->   pss sha256 saltlen auto: EVP_DigestVerifyFinal = 1
# ->   pss sha256 saltlen -: EVP_DigestVerifyFinal = 1
# ->   pss sha256 saltlen digest: EVP_DigestVerifyFinal = 1
# ->   pss sha256 saltlen max: EVP_DigestVerifyFinal = 0
# ->   queue: 02000088 RSA_verify_PKCS1_PSS_mgf1: salt length check failed, crypto/rsa/rsa_pss.c:116, "expected: 222 retrieved: 32"
# ->   queue: 1C880004 rsa_verify: RSA lib, providers/implementations/signature/rsa_sig.c:815
# ->   pss sha256 saltlen 223: EVP_DigestVerifyFinal = 0
# ->   queue: 0200006D RSA_verify_PKCS1_PSS_mgf1: data too large, crypto/rsa/rsa_pss.c:90
# ->   queue: 1C880004 rsa_verify: RSA lib, providers/implementations/signature/rsa_sig.c:815
# ->   dgst: Verification failure (salt length check failed, crypto/rsa/rsa_pss.c:116)
# ->   dgst: Verified OK
# -> == 1b: signed without rsa_pss_saltlen
# -> step 10 zero bytes before the first nonzero byte: 0, DB[0] = 01
# -> step 11 salt = DB[1..222], 222 bytes
# -> step 14 H' == H: yes, consistent
# ->   max salt = emLen - hLen - 2 = 222
# ->   pss sha256 saltlen -: EVP_DigestVerifyFinal = 1
# ->   pss sha256 saltlen digest: EVP_DigestVerifyFinal = 0
# ->   queue: 02000088 RSA_verify_PKCS1_PSS_mgf1: salt length check failed, crypto/rsa/rsa_pss.c:116, "expected: 32 retrieved: 222"
# ->   queue: 1C880004 rsa_verify: RSA lib, providers/implementations/signature/rsa_sig.c:815
bash pss_cases.sh 5 6
# -> == 5: wrong hash at verify, then another message
# ->   pss sha384 saltlen 32: EVP_DigestVerifyFinal = 0
# ->   queue: 02000087 RSA_verify_PKCS1_PSS_mgf1: salt length recovery failed, crypto/rsa/rsa_pss.c:112
# ->   queue: 1C880004 rsa_verify: RSA lib, providers/implementations/signature/rsa_sig.c:815
# ->   dgst: Verification failure (salt length recovery failed, crypto/rsa/rsa_pss.c:112)
# ->   pss sha256 saltlen 32: EVP_DigestVerifyFinal = 0
# ->   queue: 02000068 RSA_verify_PKCS1_PSS_mgf1: bad signature, crypto/rsa/rsa_pss.c:132
# ->   queue: 1C880004 rsa_verify: RSA lib, providers/implementations/signature/rsa_sig.c:815
# ->   dgst: Verification failure (bad signature, crypto/rsa/rsa_pss.c:132)
# -> == 6: PSS signature in PKCS#1 v1.5 mode, v1.5 signature in PSS mode
# -> EM: first 8 bytes 5b3b3c0de2f7b8ad, last 8 bytes 79a87e1b398d32bc
# ->   pkcs1 sha256 saltlen -: EVP_DigestVerifyFinal = 0
# ->   queue: 0200008A RSA_padding_check_PKCS1_type_1: invalid padding, crypto/rsa/rsa_pk1.c:79
# ->   queue: 02000072 rsa_ossl_public_decrypt: padding check failed, crypto/rsa/rsa_ossl.c:697
# ->   queue: 1C880004 rsa_verify: RSA lib, providers/implementations/signature/rsa_sig.c:774
# ->   dgst: Verification failure (invalid padding, crypto/rsa/rsa_pk1.c:79)
# ->   v15_1.sig: last byte of s^e mod n = last byte of SHA-256(msg.txt) = 1f
# ->   pss sha256 saltlen auto: EVP_DigestVerifyFinal = 0
# ->   queue: 02000086 RSA_verify_PKCS1_PSS_mgf1: last octet invalid, crypto/rsa/rsa_pss.c:94
# ->   queue: 1C880004 rsa_verify: RSA lib, providers/implementations/signature/rsa_sig.c:815
# ->   dgst: Verification failure (last octet invalid, crypto/rsa/rsa_pss.c:94)
```

</details>

**Độ dài salt (ca 1 và 1b).** OpenSSL 3.0.2 dùng hai mặc định khác nhau. Lúc ký, salt dài tối đa: $emLen - hLen - 2$ = 222 byte, và $PS$ rỗng (ca 1b). Lúc xác minh, độ dài salt là auto: hàm bỏ qua phép so ở L115, nên salt dài bao nhiêu cũng qua. Comment trong provider ghi "Maximum for sign, auto for verify" ([rsa_sig.c#L193-L195](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/signature/rsa_sig.c#L193-L195)).

- `saltlen 32` và `digest` (tức $hLen$) khớp chữ ký salt 32 byte. `20` và `max` không khớp, và OpenSSL in cả hai số: `"expected: 20 retrieved: 32"`, `"expected: 222 retrieved: 32"`.
- `saltlen 223` trượt ở bước 3: $hLen + sLen + 2$ = 32 + 223 + 2 = 257 byte, lớn hơn $emLen$ = 256. Phép kiểm này chỉ so các độ dài, nên chữ ký nào cũng trượt. OpenSSL báo `data too large` ở [L90](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_pss.c#L90), mã `0200006D`. Vậy với khóa 2048 bit và SHA-256, salt dài nhất là 222 byte, đúng giá trị mà `max` đặt.
- Chữ ký salt 222 byte của ca 1b qua với mặc định auto, nhưng trượt với `digest`.
- TLS 1.3 đòi "The length of the Salt MUST be equal to the length of the output of the digest algorithm" ([RFC 9846 mục 4.3.3](https://www.rfc-editor.org/rfc/rfc9846#section-4.3.3)). Bộ xác minh muốn bắt quy tắc đó phải tự đặt `saltlen` là `digest`. Để mặc định thì OpenSSL nhận mọi độ dài.

**Hàm hash và thông điệp (ca 5).** Xác minh bằng SHA-384 cho `salt length recovery failed`, không phải `bad signature`. Hàm hash quyết định cả $hLen$ lẫn hàm hash của MGF1 ([rsa_sig.c#L325-L333](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/signature/rsa_sig.c#L325-L333)). Với $hLen$ = 48, $H$ bị cắt sai chỗ, $dbMask$ sai, và $DB$ thành nhiễu. Byte `bc` và bit đầu vẫn qua, vì chúng không phụ thuộc hàm hash. Thông điệp khác với đúng SHA-256 thì gỡ ra đúng salt, chỉ $H'$ khác: `bad signature`, bước 14.

**Sai chế độ padding (ca 6).** Chữ ký PSS kiểm ở chế độ PKCS#1 v1.5 trượt ngay byte đầu: `5b` không phải `00`, nên báo `invalid padding`. Chữ ký PKCS#1 v1.5 kiểm ở chế độ PSS trượt ở byte cuối: $EM$ của nó kết thúc bằng byte cuối của SHA-256, ở đây là `1f`, không phải `bc`.

Các ca 0, 2, 3 và 4 đổi từng trường của $EM$. Chương trình dưới đây dựng $EM$ theo RFC 8017 mục 9.1.1 với salt cố định `00 01 .. 1f`, có thể làm hỏng đúng một trường. Script ở trên ký $EM$ đó bằng phép private key thô như ở mục 10.4.

<details>
<summary>Code</summary>

```cpp
// Builds an RSASSA-PSS encoded message EM from scratch (RFC 8017 9.1.1,
// SHA-256, MGF1-SHA-256, a fixed 32-byte salt), optionally breaking one field,
// and writes it to em.bin for the raw private operation.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra pss_em.cpp -o pss_em -lcrypto
//   ./pss_em lab.pub msg.txt ok        (or: trailer, topbit, ps)
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/sha.h>

#include <cstdio>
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

static std::string hex(const unsigned char* p, size_t len) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < len; i++) {
        out += digits[p[i] >> 4];
        out += digits[p[i] & 15];
    }
    return out;
}

static bytes sha256(const bytes& in) {
    bytes out(SHA256_DIGEST_LENGTH);
    SHA256(in.data(), in.size(), out.data());
    return out;
}

// MGF1 with SHA-256, RFC 8017 B.2.1.
static bytes mgf1(const bytes& seed, size_t mask_len) {
    bytes t;
    for (unsigned int counter = 0; t.size() < mask_len; counter++) {
        bytes in = seed;
        in.push_back((unsigned char)(counter >> 24));
        in.push_back((unsigned char)(counter >> 16));
        in.push_back((unsigned char)(counter >> 8));
        in.push_back((unsigned char)counter);
        bytes block = sha256(in);
        t.insert(t.end(), block.begin(), block.end());
    }
    t.resize(mask_len);
    return t;
}

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s pubkey.pem message ok|trailer|topbit|ps\n", argv[0]);
        return 2;
    }
    std::string mode = argv[3];
    BIO* bio = BIO_new_file(argv[1], "r");
    EVP_PKEY* pkey = nullptr;
    if (bio != nullptr)
        pkey = PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    BIGNUM* n = nullptr;
    if (pkey == nullptr || !EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_N, &n)) {
        std::fprintf(stderr, "cannot read RSA public key\n");
        return 2;
    }
    const size_t h_len = SHA256_DIGEST_LENGTH;
    const size_t s_len = 32;
    int em_bits = BN_num_bits(n) - 1;
    size_t em_len = (size_t)(em_bits + 7) / 8;
    int zero_bits = (int)(8 * em_len) - em_bits;

    // Steps 2-6: mHash, a fixed salt, M' and H = Hash(M').
    bytes m_hash = sha256(read_file(argv[2]));
    bytes salt(s_len);
    for (size_t i = 0; i < s_len; i++)
        salt[i] = (unsigned char)i;
    bytes m_prime(8, 0x00);
    m_prime.insert(m_prime.end(), m_hash.begin(), m_hash.end());
    m_prime.insert(m_prime.end(), salt.begin(), salt.end());
    bytes h = sha256(m_prime);

    // Steps 7-8: DB = PS (zeros) || 01 || salt.
    size_t db_len = em_len - h_len - 1;
    size_t ps_len = em_len - s_len - h_len - 2;
    bytes db(db_len, 0x00);
    db[ps_len] = 0x01;
    std::memcpy(db.data() + ps_len + 1, salt.data(), s_len);
    if (mode == "ps")
        db[100] = 0x02;

    // Steps 9-12: maskedDB = DB xor MGF1(H), clear the top bits, EM = maskedDB || H || bc.
    bytes mask = mgf1(h, db_len);
    bytes em(em_len);
    for (size_t i = 0; i < db_len; i++)
        em[i] = db[i] ^ mask[i];
    em[0] &= (unsigned char)(0xff >> zero_bits);
    std::memcpy(em.data() + db_len, h.data(), h_len);
    em[em_len - 1] = 0xbc;
    if (mode == "trailer")
        em[em_len - 1] = 0xbd;
    if (mode == "topbit")
        em[0] |= 0x80;

    std::printf("case %s: PS %zu bytes, DB[100] = %02x, EM[0] = %02x, EM[%zu] = %02x\n",
                mode.c_str(), ps_len, db[100], em[0], em_len - 1, em[em_len - 1]);
    BIGNUM* m = BN_bin2bn(em.data(), (int)em.size(), nullptr);
    bytes n_bytes(BN_num_bytes(n));
    BN_bn2bin(n, n_bytes.data());
    std::printf("  EM < n: %s (n[0] = %02x), H = %s...\n", BN_cmp(m, n) < 0 ? "yes" : "no",
                n_bytes[0], hex(h.data(), 8).c_str());
    std::ofstream("em.bin", std::ios::binary).write((const char*)em.data(), (long)em.size());
    BN_free(m);
    BN_free(n);
    EVP_PKEY_free(pkey);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra pss_em.cpp -o pss_em -lcrypto && bash pss_cases.sh 0 2 3 4
# -> == 0: crafted EM, nothing broken
# -> case ok: PS 190 bytes, DB[100] = 00, EM[0] = 0c, EM[255] = bc
# ->   EM < n: yes (n[0] = e5), H = 5e792418600693b1...
# ->   pss sha256 saltlen 32: EVP_DigestVerifyFinal = 1
# ->   dgst: Verified OK
# -> == 2: crafted EM, trailer bd
# -> case trailer: PS 190 bytes, DB[100] = 00, EM[0] = 0c, EM[255] = bd
# ->   EM < n: yes (n[0] = e5), H = 5e792418600693b1...
# ->   pss sha256 saltlen 32: EVP_DigestVerifyFinal = 0
# ->   queue: 02000086 RSA_verify_PKCS1_PSS_mgf1: last octet invalid, crypto/rsa/rsa_pss.c:94
# ->   queue: 1C880004 rsa_verify: RSA lib, providers/implementations/signature/rsa_sig.c:815
# ->   dgst: Verification failure (last octet invalid, crypto/rsa/rsa_pss.c:94)
# -> == 3: crafted EM, leftmost bit set
# -> case topbit: PS 190 bytes, DB[100] = 00, EM[0] = 8c, EM[255] = bc
# ->   EM < n: yes (n[0] = e5), H = 5e792418600693b1...
# ->   pss sha256 saltlen 32: EVP_DigestVerifyFinal = 0
# ->   queue: 02000085 RSA_verify_PKCS1_PSS_mgf1: first octet invalid, crypto/rsa/rsa_pss.c:76
# ->   queue: 1C880004 rsa_verify: RSA lib, providers/implementations/signature/rsa_sig.c:815
# ->   dgst: Verification failure (first octet invalid, crypto/rsa/rsa_pss.c:76)
# -> == 4: crafted EM, DB[100] = 02 inside PS
# -> case ps: PS 190 bytes, DB[100] = 02, EM[0] = 0c, EM[255] = bc
# ->   EM < n: yes (n[0] = e5), H = 5e792418600693b1...
# ->   pss sha256 saltlen 32: EVP_DigestVerifyFinal = 0
# ->   queue: 02000087 RSA_verify_PKCS1_PSS_mgf1: salt length recovery failed, crypto/rsa/rsa_pss.c:112
# ->   queue: 1C880004 rsa_verify: RSA lib, providers/implementations/signature/rsa_sig.c:815
# ->   dgst: Verification failure (salt length recovery failed, crypto/rsa/rsa_pss.c:112)
```

</details>

**Các trường của $EM$ (ca 0, 2, 3, 4).** Ca 0 là $EM$ dựng đúng, để đối chứng: nó qua, nên lỗi ở các ca sau đến từ đúng trường bị đổi.

- Ca 2, byte cuối `bd`: `last octet invalid`, bước 4.
- Ca 3, bit đầu bật (`8c` thay `0c`): `first octet invalid`, bước 6. OpenSSL kiểm bước 6 trước bước 4. Phép ký thô cần $EM < n$: byte đầu của $n$ là `e5`, lớn hơn `8c`, nên ca này chạy được với khóa đó.
- Ca 4, byte `02` ở `DB[100]`, giữa 190 byte của $PS$: `salt length recovery failed`. OpenSSL không kiểm từng vị trí như bước 10 của RFC. Nó bỏ qua các byte 0, dừng ở byte khác 0 đầu tiên, ở đây là `02`, và đòi byte đó là `01`. Phán quyết giống RFC, chỉ cơ chế khác.

Đường PSS của OpenSSL 3.0.2 còn thiếu một phép kiểm của RFC: độ dài chữ ký. Script dưới đây ký tới khi được một chữ ký PSS có byte đầu `00`, bỏ byte đó đi, rồi thử thêm một byte `00` vào đầu.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Signature length in the PSS path: signs until a PSS signature starts with a
# 00 byte, removes that byte (255 bytes), then also tries a 00 byte added in
# front (257 bytes). Run after pss_sign.sh with pss_check built:
# bash pss_length.sh
pss="-sigopt rsa_padding_mode:pss -sigopt rsa_pss_saltlen:32"
tries=0
while true; do
    tries=$((tries + 1))
    openssl dgst -sha256 $pss -sign lab.key -out lead0.sig msg.txt
    [ "$(head -c 1 lead0.sig | xxd -p)" = "00" ] && break
done
echo "signatures made until the first byte is 00: $tries"
tail -c 255 lead0.sig > short.sig
{ printf '\x00'; cat lead0.sig; } > long.sig
for f in lead0.sig short.sig long.sig; do
    echo "$f: $(stat -c %s $f) bytes, first 4 bytes $(head -c 4 $f | xxd -p)"
    ./pss_check lab.pub msg.txt $f pss sha256 32
    verdict=$(openssl dgst -sha256 $pss -verify lab.pub -signature $f msg.txt 2> dgst.err)
    echo "  dgst: $verdict"
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash pss_length.sh
# -> signatures made until the first byte is 00: 16
# -> lead0.sig: 256 bytes, first 4 bytes 00094ae5
# ->   pss sha256 saltlen 32: EVP_DigestVerifyFinal = 1
# ->   dgst: Verified OK
# -> short.sig: 255 bytes, first 4 bytes 094ae556
# ->   pss sha256 saltlen 32: EVP_DigestVerifyFinal = 1
# ->   dgst: Verified OK
# -> long.sig: 257 bytes, first 4 bytes 0000094a
# ->   pss sha256 saltlen 32: EVP_DigestVerifyFinal = 0
# ->   queue: 0200006C rsa_ossl_public_decrypt: data greater than mod len, crypto/rsa/rsa_ossl.c:653
# ->   queue: 1C880004 rsa_verify: RSA lib, providers/implementations/signature/rsa_sig.c:807
# ->   dgst: Verification failure
```

</details>

- Số lần ký trước khi gặp byte đầu `00` là ngẫu nhiên, đổi theo lần chạy.
- Chữ ký 255 byte qua cả `pss_check` lẫn `openssl dgst`, dù [RFC 8017 mục 8.1.2](https://www.rfc-editor.org/rfc/rfc8017#section-8.1.2) bước 1 đòi đúng $k$ byte. Nhánh PSS của provider đưa thẳng độ dài chữ ký vào `RSA_public_decrypt` mà không so với `RSA_size` ([rsa_sig.c#L803-L810](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/signature/rsa_sig.c#L803-L810)). `rsa_ossl_public_decrypt` chỉ từ chối chữ ký dài hơn $k$ byte, theo comment "PGP does evil things" ở mục 10.4.
- Chữ ký 257 byte bị từ chối: `data greater than mod len`.
- Nhánh PKCS#1 v1.5 không có lỗ này, vì `ossl_rsa_verify` so độ dài với `RSA_size` (ca 1, mục 10.4).

Lỗ này không cho giả chữ ký, vì chữ ký 255 byte và 256 byte biểu diễn cùng một số nguyên $s$. Nhưng cùng một chữ ký hợp lệ có hai dạng byte. Điều đó quan trọng với hệ thống nào dùng byte của chữ ký làm định danh. Phạm vi đo: OpenSSL 3.0.2 của Ubuntu 22.04, các bản sau chưa kiểm.

### 10.8. Xác minh trong code

Với OpenSSL 3.0, xác minh chữ ký là bốn lệnh gọi: đọc khóa bằng `PEM_read_bio_PUBKEY` (mục 7), rồi `EVP_DigestVerifyInit` với hàm hash, `EVP_DigestVerifyUpdate` với dữ liệu và `EVP_DigestVerifyFinal` với chữ ký. Có hai bẫy. Chữ ký chỉ hợp lệ khi giá trị trả về bằng đúng 1. Và đầu vào của `EVP_DigestVerifyUpdate` là chính dữ liệu đã được ký, không phải hash của nó.

Hàm `verify` của chương trình dưới đây là phần cốt lõi. Nó dừng ở lệnh gọi đầu tiên không trả 1:

```cpp
// Returns the value of the first call that did not return 1, or of Final.
static int verify(EVP_PKEY* key, const bytes& data, const bytes& sig, const char** step) {
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    *step = "Init";
    int ret = EVP_DigestVerifyInit(ctx, nullptr, EVP_sha256(), nullptr, key);
    for (size_t off = 0; ret == 1 && off < data.size(); off += 64) {
        *step = "Update";
        ret = EVP_DigestVerifyUpdate(ctx, data.data() + off, std::min<size_t>(64, data.size() - off));
    }
    if (ret == 1) {
        *step = "Final";
        ret = EVP_DigestVerifyFinal(ctx, sig.data(), sig.size());
    }
    EVP_MD_CTX_free(ctx);
    return ret;
}
```

Chương trình xác minh chữ ký của ISRG Root X1 trên tbsCertificate của R11 (mục 10.3), rồi đổi từng đầu vào một. Mỗi dòng in lệnh gọi cho ra giá trị, giá trị đó, quyết định của `if (ret)` và của `if (ret == 1)`, rồi hàng đợi lỗi.

<details>
<summary>Code</summary>

```cpp
// Signature verification with the OpenSSL 3.0 API: PEM_read_bio_PUBKEY, then
// EVP_DigestVerifyInit with SHA-256, EVP_DigestVerifyUpdate in chunks of 64
// bytes and EVP_DigestVerifyFinal. Data: the tbsCertificate of Let's Encrypt
// R11; signature: the one ISRG Root X1 made over it. Each case changes one
// input and prints the return value, what "if (ret)" and "if (ret == 1)"
// decide, and the error queue. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra verify.cpp -o verify -lcrypto
//   ./verify example/isrg-root-x1.pem r11_tbs.der r11_sig.bin r11-key.pem lab-key.pem ec-key.pem ed-key.pem
#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

using bytes = std::vector<unsigned char>;

static bytes read_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    return bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

static EVP_PKEY* read_key(const char* path) {
    BIO* bio = BIO_new_file(path, "r");
    EVP_PKEY* key = PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    return key;
}

static void print_queue() {
    const char* file = nullptr;
    const char* func = nullptr;
    int line = 0;
    unsigned long code;
    while ((code = ERR_get_error_all(&file, &line, &func, nullptr, nullptr)) != 0) {
        char text[256];
        ERR_error_string_n(code, text, sizeof text);
        const char* path = std::strncmp(file, "../", 3) == 0 ? file + 3 : file;   // build-relative path
        std::printf("    queue: %s (%s, %s:%d)\n", text, func, path, line);
    }
}

// Returns the value of the first call that did not return 1, or of Final.
static int verify(EVP_PKEY* key, const bytes& data, const bytes& sig, const char** step) {
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    *step = "Init";
    int ret = EVP_DigestVerifyInit(ctx, nullptr, EVP_sha256(), nullptr, key);
    for (size_t off = 0; ret == 1 && off < data.size(); off += 64) {
        *step = "Update";
        ret = EVP_DigestVerifyUpdate(ctx, data.data() + off, std::min<size_t>(64, data.size() - off));
    }
    if (ret == 1) {
        *step = "Final";
        ret = EVP_DigestVerifyFinal(ctx, sig.data(), sig.size());
    }
    EVP_MD_CTX_free(ctx);
    return ret;
}

static void run(const char* label, EVP_PKEY* key, const bytes& data, const bytes& sig) {
    const char* step = "";
    int ret = verify(key, data, sig, &step);
    std::printf("%-30s %-6s = %2d   if (ret): %-6s   if (ret == 1): %s\n", label, step, ret,
                ret ? "accept" : "reject", ret == 1 ? "accept" : "reject");
    print_queue();
}

int main(int argc, char** argv) {
    if (argc != 8)
        return 2;
    EVP_PKEY* root = read_key(argv[1]);
    bytes tbs = read_file(argv[2]);
    bytes sig = read_file(argv[3]);
    EVP_PKEY* r11 = read_key(argv[4]);
    EVP_PKEY* lab = read_key(argv[5]);
    EVP_PKEY* ec = read_key(argv[6]);
    EVP_PKEY* ed = read_key(argv[7]);
    if (!root || !r11 || !lab || !ec || !ed)
        return 1;
    for (EVP_PKEY* k : {root, r11, lab, ec, ed})
        std::printf("key %-7s %4d bits\n", EVP_PKEY_get0_type_name(k), EVP_PKEY_get_bits(k));
    std::printf("tbs %zu bytes, signature %zu bytes\n", tbs.size(), sig.size());

    run("ok", root, tbs, sig);

    bytes flipped = tbs;
    flipped[100] ^= 0x01;
    run("tbs byte 100 flipped", root, flipped, sig);

    run("key of R11", r11, tbs, sig);
    run("lab RSA-4096 key", lab, tbs, sig);

    bytes short_sig(sig.begin(), sig.end() - 1);
    run("signature of 511 bytes", root, tbs, short_sig);

    BIGNUM* n = nullptr;
    EVP_PKEY_get_bn_param(root, OSSL_PKEY_PARAM_RSA_N, &n);
    bytes n_sig(512);
    BN_bn2binpad(n, n_sig.data(), (int)n_sig.size());
    run("signature = n", root, tbs, n_sig);

    run("EC P-256 key", ec, tbs, sig);
    run("Ed25519 key", ed, tbs, sig);

    bytes digest(EVP_MAX_MD_SIZE);
    unsigned int digest_len = 0;
    EVP_Digest(tbs.data(), tbs.size(), digest.data(), &digest_len, EVP_sha256(), nullptr);
    digest.resize(digest_len);
    run("SHA-256(tbs) given as data", root, digest, sig);

    BN_free(n);
    for (EVP_PKEY* k : {root, r11, lab, ec, ed})
        EVP_PKEY_free(k);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
openssl x509 -in example/lets-encrypt-r11.pem -outform DER -out r11.der
openssl asn1parse -inform DER -in r11.der -strparse 4 -noout -out r11_tbs.der
tail -c 512 r11.der > r11_sig.bin
echo "r11.der $(stat -c %s r11.der) bytes, r11_tbs.der $(stat -c %s r11_tbs.der) bytes"
echo "5 bytes before the last 512: $(tail -c 517 r11.der | head -c 5 | xxd -p), r11_sig.bin starts $(head -c 4 r11_sig.bin | xxd -p)"
openssl x509 -in example/lets-encrypt-r11.pem -pubkey -noout > r11-key.pem
openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:4096 2> /dev/null | openssl pkey -pubout -out lab-key.pem
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 | openssl pkey -pubout -out ec-key.pem
openssl genpkey -algorithm ED25519 | openssl pkey -pubout -out ed-key.pem
g++ -std=c++17 -O2 -Wall -Wextra verify.cpp -o verify -lcrypto && ./verify example/isrg-root-x1.pem r11_tbs.der r11_sig.bin r11-key.pem lab-key.pem ec-key.pem ed-key.pem
# -> r11.der 1290 bytes, r11_tbs.der 754 bytes
# -> 5 bytes before the last 512: 0382020100, r11_sig.bin starts 4ee2895d
# -> key RSA     4096 bits
# -> key RSA     2048 bits
# -> key RSA     4096 bits
# -> key EC       256 bits
# -> key ED25519  256 bits
# -> tbs 754 bytes, signature 512 bytes
# -> ok                             Final  =  1   if (ret): accept   if (ret == 1): accept
# -> tbs byte 100 flipped           Final  =  0   if (ret): reject   if (ret == 1): reject
# ->     queue: error:02000068:rsa routines::bad signature (ossl_rsa_verify, crypto/rsa/rsa_sign.c:430)
# ->     queue: error:1C880004:Provider routines::RSA lib (rsa_verify, providers/implementations/signature/rsa_sig.c:774)
# -> key of R11                     Final  =  0   if (ret): reject   if (ret == 1): reject
# ->     queue: error:02000077:rsa routines::wrong signature length (ossl_rsa_verify, crypto/rsa/rsa_sign.c:340)
# ->     queue: error:1C880004:Provider routines::RSA lib (rsa_verify, providers/implementations/signature/rsa_sig.c:774)
# -> lab RSA-4096 key               Final  =  0   if (ret): reject   if (ret == 1): reject
# ->     queue: error:0200008A:rsa routines::invalid padding (RSA_padding_check_PKCS1_type_1, crypto/rsa/rsa_pk1.c:79)
# ->     queue: error:02000072:rsa routines::padding check failed (rsa_ossl_public_decrypt, crypto/rsa/rsa_ossl.c:697)
# ->     queue: error:1C880004:Provider routines::RSA lib (rsa_verify, providers/implementations/signature/rsa_sig.c:774)
# -> signature of 511 bytes         Final  =  0   if (ret): reject   if (ret == 1): reject
# ->     queue: error:02000077:rsa routines::wrong signature length (ossl_rsa_verify, crypto/rsa/rsa_sign.c:340)
# ->     queue: error:1C880004:Provider routines::RSA lib (rsa_verify, providers/implementations/signature/rsa_sig.c:774)
# -> signature = n                  Final  =  0   if (ret): reject   if (ret == 1): reject
# ->     queue: error:02000084:rsa routines::data too large for modulus (rsa_ossl_public_decrypt, crypto/rsa/rsa_ossl.c:661)
# ->     queue: error:1C880004:Provider routines::RSA lib (rsa_verify, providers/implementations/signature/rsa_sig.c:774)
# -> EC P-256 key                   Final  = -1   if (ret): accept   if (ret == 1): reject
# -> Ed25519 key                    Init   =  0   if (ret): reject   if (ret == 1): reject
# ->     queue: error:1C80007A:Provider routines::invalid digest (eddsa_digest_signverify_init, providers/implementations/signature/eddsa_sig.c:99)
# -> SHA-256(tbs) given as data     Final  =  0   if (ret): reject   if (ret == 1): reject
# ->     queue: error:02000068:rsa routines::bad signature (ossl_rsa_verify, crypto/rsa/rsa_sign.c:430)
# ->     queue: error:1C880004:Provider routines::RSA lib (rsa_verify, providers/implementations/signature/rsa_sig.c:774)
```

</details>

<div align="center">

| Ca | Giá trị | `if (ret)` | `if (ret == 1)` | Lý do |
|:---|---:|:---:|:---:|:---|
| đúng | 1 | nhận | nhận | |
| sửa byte 100 của dữ liệu | 0 | từ chối | từ chối | $H$ khác, `bad signature` (mục 10.4) |
| khóa của R11, RSA-2048 | 0 | từ chối | từ chối | chữ ký 512 byte, khóa cần 256 byte |
| khóa RSA-4096 khác | 0 | từ chối | từ chối | $s^{e} \bmod n$ ra khối rác, `invalid padding` |
| chữ ký 511 byte | 0 | từ chối | từ chối | `wrong signature length` |
| chữ ký bằng $n$ | 0 | từ chối | từ chối | $s \ge n$, mục 10.1 |
| khóa EC P-256 | −1 | **nhận** | từ chối | chữ ký không phải DER của ECDSA |
| khóa Ed25519 | 0 ở Init | từ chối | từ chối | Ed25519 không nhận tên hàm hash |
| SHA-256 của dữ liệu thay cho dữ liệu | 0 | từ chối | từ chối | hash bị tính hai lần |

</div>

**Khóa EC: giá trị −1 và hàng đợi lỗi rỗng.** `EVP_DigestVerifyFinal` trả nguyên giá trị của provider ([crypto/evp/m_sigver.c#L601-L617](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/m_sigver.c#L601-L617)). Với khóa EC, giá trị đó đến từ `ossl_ecdsa_verify`. Hàm này đặt `ret = -1` rồi gọi `d2i_ECDSA_SIG`, và lệnh đó thất bại vì 512 byte chữ ký RSA không phải DER của `SEQUENCE { r, s }` ([crypto/ec/ecdsa_ossl.c#L331-L354](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecdsa_ossl.c#L331-L354)). Bộ đọc chữ ký ECDSA của 3.0.2 không ghi lỗi nào vào hàng đợi ([crypto/asn1_dsa.c#L233-L252](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/asn1_dsa.c#L233-L252)). Man page cho phép đúng hành vi đó ([EVP_DigestVerifyInit(3)](https://docs.openssl.org/3.0/man3/EVP_DigestVerifyInit/)):

> "EVP_DigestVerifyFinal() and EVP_DigestVerify() return 1 for success; any other value indicates failure. A return value of zero indicates that the signature did not verify successfully ..., while other values indicate a more serious error (and sometimes also indicate an invalid signature form)."

Code viết `if (ret)` sẽ nhận chữ ký đó. Lỗi này đã xảy ra trong chính OpenSSL: CVE-2008-5077, nhiều hàm "incorrectly checked the result after calling the EVP_VerifyFinal function, allowing a malformed signature to be treated as a good signature rather than as an error". Advisory ghi lỗi ảnh hưởng chữ ký DSA và ECDSA trong SSL/TLS. Client kết nối tới server có certificate dùng khóa RSA thì "is NOT affected" ([advisory 7/1/2009](https://www.openssl.org/news/secadv/20090107.txt)). Ở OpenSSL 3.0.2, mọi ca RSA trong note này đều trả 0 hay 1. Nhưng loại khóa thường đến từ dữ liệu không tin được, như một certificate, nên code vẫn phải so `== 1`.

**Ed25519 dừng ở Init.** Provider EdDSA từ chối mọi tên hàm hash truyền vào Init ([providers/implementations/signature/eddsa_sig.c#L98-L101](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/signature/eddsa_sig.c#L98-L101)). Init chỉ trả 1 hay 0, nên `if (ret)` an toàn ở bước này.

**Tham số là dữ liệu, không phải hash.** `EVP_DigestVerifyUpdate` tự băm đầu vào. Truyền SHA-256 của dữ liệu thì OpenSSL băm thêm một lần nữa và so SHA-256(SHA-256(dữ liệu)) với $H$ trong chữ ký, nên báo `bad signature`. Xác minh trên một hash đã tính sẵn là việc của `EVP_PKEY_verify` ([EVP_PKEY_verify(3)](https://docs.openssl.org/3.0/man3/EVP_PKEY_verify/)), lab này không chạy hàm đó.

> **Ba quy tắc khi gọi API.** So `EVP_DigestVerifyFinal(...) == 1`, không dùng `if (ret)`. Truyền đúng các byte đã được ký, ví dụ cả tbsCertificate kể cả header DER của nó. Với PSS, tự đặt độ dài salt và tự so độ dài chữ ký với $k$, vì mặc định của OpenSSL 3.0.2 không kiểm hai điều đó (mục 10.7).

Ở dòng lệnh, [`script/verify.sh`](script/verify.sh) làm cùng việc và đối xứng với `script/sign.sh` của [private-key.md](../private-key/private-key.md). Script nhận khóa dạng SPKI, PKCS#1, certificate hay DER, chữ ký dạng nhị phân, hex hay base64, và in fingerprint của khóa (mục 13) trước kết quả. Exit code 0 là chữ ký hợp lệ, 1 là không hợp lệ, 2 là sai tham số hay không đọc được đầu vào.

## 11. Cơ sở an toàn

Giả mạo chữ ký mà không có private key là tìm $s$ sao cho $s^{e} \bmod n = EM'$. Khối $EM'$ đã cố định khi biết dữ liệu (mục 10.2). Vì vậy việc cần làm là tính căn bậc $e$ của $EM'$ modulo $n$, gọi là bài toán RSA (RSA problem). Cách đã biết để giải bài toán này là dựng lại $d$, và dựng lại $d$ khó ngang việc phân tích $n$ ra thừa số nguyên tố. Theo ước lượng của NIST, phân tích một modulus 2048 bit tốn gấp khoảng $2^{38}$ lần kỷ lục phân tích hiện có (mục 11.3).

### 11.1. Chuỗi phụ thuộc

Chuỗi dưới đây đọc từ phải sang trái. Mỗi mũi tên nghĩa là có vế phải thì tính được vế trái bằng vài phép tính nhanh.

$$
\underbrace{{EM'}^{d} \bmod n}_{\text{forged } s}
\;\Longleftarrow\;
d
\;\Longleftarrow\;
\lambda(n)
\;\Longleftarrow\;
p,\; q
\;\Longleftarrow\;
\text{factor}(n)
$$

- $s = {EM'}^{d} \bmod n$ chính là phép ký ([private-key.md](../private-key/private-key.md) mục 6).
- $d = e^{-1} \bmod \lambda(n)$, tính bằng Euclid mở rộng như khóa 3233 ở mục 2.
- $\lambda(n) = \mathrm{lcm}(p - 1,\, q - 1)$.
- $p$ và $q$ là kết quả của phép phân tích $n$.

Độ an toàn nằm ở chiều ngược lại. Đi ngược được một mũi tên bằng đường nhanh thì kẻ tấn công không cần phân tích $n$ nữa.

- **Từ $d$ ra $p$ và $q$: đi được.** [SP 800-56B Rev. 2](https://doi.org/10.6028/NIST.SP.800-56Br2) Appendix C đưa hai thuật toán cho việc này: "The following algorithm recovers the prime factors of a modulus, given the public and private exponents". Vậy ai tính được $d$ thì cũng phân tích được $n$.
- **Từ $\lambda(n)$ hay $\varphi(n)$ ra $p$ và $q$: đi được.** Có $\lambda(n)$ thì tính ngay được $d$, rồi dùng Appendix C. Có $\varphi(n)$ thì chỉ cần giải một phương trình bậc hai, trình bày ngay dưới đây.
- **Từ một cách tính căn bậc $e$ ra $p$ và $q$: chưa biết.** [Handbook of Applied Cryptography](https://cacr.uwaterloo.ca/hac/about/chap3.pdf) mục 3.3 (Fact 3.30) cho thấy bài toán RSA không khó hơn bài toán phân tích. Ngay sau đó sách viết: "It is widely believed that the RSA and the integer factorization problems are computationally equivalent, although no proof of this is known."

> **Mọi mắt xích bên phải chữ ký giả đều khó ngang việc phân tích $n$.** Lộ $d$, $\lambda(n)$, $\varphi(n)$, $p$ hay $q$ đều là lộ cả private key. [private-key.md](../private-key/private-key.md) mục 7 đo thời gian dựng lại khóa từ từng phần bị lộ.

Với $\varphi(n) = (p - 1)(q - 1)$ ([private-key.md](../private-key/private-key.md) mục 4), tổng và hiệu của $p$ và $q$ đều tính được từ $n$ và $\varphi(n)$:

$$
\begin{aligned}
p + q &= n - \varphi(n) + 1 \\
(p - q)^{2} &= (p + q)^{2} - 4n \\
p &= \frac{(p + q) + (p - q)}{2}, \qquad q = \frac{(p + q) - (p - q)}{2}
\end{aligned}
$$

Dòng đầu đúng vì $(p - 1)(q - 1) = pq - (p + q) + 1 = n - (p + q) + 1$. Dòng hai đúng vì $(p + q)^{2} - (p - q)^{2} = 4pq$. Các bước 3-5 của Appendix C.2 trong SP 800-56B Rev. 2 làm đúng phép tính này: $b = p + q$, $\Upsilon = (b^{2} - 4n)^{1/2} = p - q$, rồi $p = (b + \Upsilon)/2$ và $q = (b - \Upsilon)/2$.

Chương trình dưới đây chạy phép tính đó trên khóa 3233 của mục 2. Nó cũng kiểm hai thừa số của RSA-250 (mục 11.2) và tính công thức độ mạnh của NIST (mục 11.3).

<details>
<summary>Code</summary>

```cpp
// Recovers p and q of the toy key from n and phi(n), checks the RSA-250
// factors given in the announcement of the record, and evaluates the
// security-strength formula of NIST SP 800-56B Rev. 2, Appendix D. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra strength.cpp -o strength -lcrypto && ./strength
#include <openssl/bn.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>

// E = (1.923 * x^(1/3) * (ln x)^(2/3) - 4.69) / ln 2, with x = n_bits * ln 2
static double strength(int n_bits) {
    double x = n_bits * std::log(2.0);
    return (1.923 * std::cbrt(x) * std::cbrt(std::log(x) * std::log(x)) - 4.69) / std::log(2.0);
}

// RSA-250 and its two factors, copied from the announcement
static const char* n_dec =
    "2140324650240744961264423072839333563008614715144755017797754920"
    "8814180234471401366433455190958046796109928518724709145876873962"
    "6192155736304745477052080511905649310668769159001975940569345745"
    "2230589325976697471681738069364894699871578494975937497937";
static const char* p_dec =
    "6413528947707158027879019017057738908482501474294344720811685963"
    "2024532344630238623598752668347708737661925585694639798853367";
static const char* q_dec =
    "3337202759497815655622601060535511422794076034476755466678452098"
    "7023841729210037080257448673296881877565718986258036932062711";

int main() {
    // Toy key of section 2: n = 61 * 53
    long long n = 61 * 53, phi = (61 - 1) * (53 - 1);
    long long sum = n - phi + 1;            // p + q
    long long disc = sum * sum - 4 * n;     // (p - q)^2
    long long diff = std::llround(std::sqrt((double)disc));
    std::printf("toy: n = %lld, phi = %lld, p + q = %lld, (p - q)^2 = %lld = %lld^2, p = %lld, q = %lld\n",
                n, phi, sum, disc, diff, (sum + diff) / 2, (sum - diff) / 2);

    BIGNUM *big_n = nullptr, *big_p = nullptr, *big_q = nullptr;
    BN_dec2bn(&big_n, n_dec);
    BN_dec2bn(&big_p, p_dec);
    BN_dec2bn(&big_q, q_dec);
    BN_CTX* ctx = BN_CTX_new();
    BIGNUM* prod = BN_new();
    BN_mul(prod, big_p, big_q, ctx);
    std::printf("RSA-250: %zu decimal digits, %d bits, p * q == n: %s\n", std::strlen(n_dec),
                BN_num_bits(big_n), BN_cmp(prod, big_n) == 0 ? "yes" : "no");
    std::printf("factors: %d bits and %d bits\n", BN_num_bits(big_p), BN_num_bits(big_q));

    for (int n_bits : {829, 2048, 3072, 4096, 8192}) {
        double e = strength(n_bits);
        std::printf("n_bits %d: E = %.2f, nearest multiple of 8 = %lld\n", n_bits, e, 8 * std::llround(e / 8));
    }
    double gap = strength(2048) - strength(829);
    std::printf("E(2048) - E(829) = %.2f bits, 2^%.2f = %.1e\n", gap, gap, std::pow(2.0, gap));
    std::printf("E(4096) - E(2048) = %.2f bits\n", strength(4096) - strength(2048));
    BN_free(prod);
    BN_free(big_q);
    BN_free(big_p);
    BN_free(big_n);
    BN_CTX_free(ctx);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra strength.cpp -o strength -lcrypto && ./strength
# -> toy: n = 3233, phi = 3120, p + q = 114, (p - q)^2 = 64 = 8^2, p = 61, q = 53
# -> RSA-250: 250 decimal digits, 829 bits, p * q == n: yes
# -> factors: 415 bits and 414 bits
# -> n_bits 829: E = 72.36, nearest multiple of 8 = 72
# -> n_bits 2048: E = 110.12, nearest multiple of 8 = 112
# -> n_bits 3072: E = 131.97, nearest multiple of 8 = 128
# -> n_bits 4096: E = 149.73, nearest multiple of 8 = 152
# -> n_bits 8192: E = 201.71, nearest multiple of 8 = 200
# -> E(2048) - E(829) = 37.76 bits, 2^37.76 = 2.3e+11
# -> E(4096) - E(2048) = 39.61 bits
```

</details>

Dòng `toy:` cho $p + q = 3233 - 3120 + 1 = 114$ và $(p - q)^{2} = 114^{2} - 4 \cdot 3233 = 64 = 8^{2}$. Từ đó $p = (114 + 8)/2 = 61$ và $q = (114 - 8)/2 = 53$, đúng hai số nguyên tố của mục 2. Với khóa thật, các bước giống hệt, chỉ khác cỡ số.

### 11.2. Kỷ lục phân tích

Số nguyên lớn nhất từng được phân tích bằng thuật toán tổng quát (general-purpose) là RSA-250, một số 829 bit. RSA-250 có 250 chữ số thập phân và nằm trong danh sách RSA challenge. Boudot, Gaudry, Guillevic, Heninger, Thomé và Zimmermann công bố hai thừa số của nó ngày 28/2/2020 ([thông báo](https://caramba.loria.fr/rsa250.txt)). Thông báo ghi phép tính chạy "with the Number Field Sieve algorithm, using the open-source CADO-NFS software". Tổng thời gian là "roughly 2700 core-years, using Intel Xeon Gold 6130 CPUs as a reference (2.1GHz)", gồm 2450 core-year cho bước sàng (sieving) và 250 core-year cho bước ma trận (matrix).

- Dòng `RSA-250:` cho thấy số này dài 829 bit. Thông báo chỉ ghi số thập phân, nên số bit do chương trình tính bằng `BN_num_bits`. Tích hai thừa số trong thông báo bằng đúng số RSA-250.
- Dòng `factors:` cho hai thừa số dài 415 và 414 bit.

Trang kỷ lục phân tích số của [Paul Zimmermann](https://members.loria.fr/PZimmermann/records/factor.html), xem tháng 12/2026, vẫn ghi "the largest integer factored with a general-purpose algorithm is RSA-250". Khóa RSA ngắn nhất trong trust store Ubuntu dài 2048 bit (mục 4.4).

### 11.3. Độ mạnh theo NIST

NIST đo độ an toàn bằng độ mạnh (security strength), tính theo bit. Theo [SP 800-57 Part 1 Rev. 5](https://doi.org/10.6028/NIST.SP.800-57pt1r5) mục 5.6.1, độ mạnh là con số gắn với số phép tính (work) cần để phá một thuật toán hay một hệ thống. SP 800-57 mục 5.6.1.1 quy đổi con số này về thời gian: phá một thuật toán có độ mạnh $X$ bit tốn trung bình $2^{X-1} T$, với $T$ là thời gian thử một phép mã hóa. Đó cũng là chi phí thử hết khóa của một mã đối xứng $X$ bit.

[SP 800-56B Rev. 2](https://doi.org/10.6028/NIST.SP.800-56Br2) Appendix D cho công thức ước lượng độ mạnh tối đa $E$ của một modulus dài $n_{\text{bits}}$ bit:

$$
E = \frac{1.923 \cdot \sqrt[3]{x} \cdot \sqrt[3]{(\ln x)^{2}} - 4.69}{\ln 2},
\qquad x = n_{\text{bits}} \cdot \ln 2
$$

Sau đó $E$ được làm tròn tới bội số gần nhất của 8: "ES(nBits) = the nearest multiple of 8 to E".

Công thức này đếm số phép tính của thuật toán phân tích. Vì $x = \ln n$, $E$ là logarit cơ số 2 của $e^{-4.69} \exp\big(1.923\,(\ln n)^{1/3} (\ln \ln n)^{2/3}\big)$. Hằng số $1.923 = (64/9)^{1/3}$ là hằng số trong thời gian chạy của general number field sieve (GNFS) theo [HAC](https://cacr.uwaterloo.ca/hac/about/chap3.pdf) mục 3.2.7. HAC gọi GNFS là thuật toán phân tích nhanh nhất được biết về mặt tiệm cận vào lúc sách in, và RSA-250 năm 2020 vẫn được phân tích bằng Number Field Sieve.

- Bốn dòng `n_bits` từ 2048 tới 8192 cho $E$ = 110.12, 131.97, 149.73 và 201.71, làm tròn thành 112, 128, 152 và 200. Đây là các số trong Table 4 của Appendix D, và cũng là Table 2 ở mục 6.3 của SP 800-56B Rev. 2.
- Dòng `n_bits 829` áp cùng công thức cho RSA-250 và được 72.36 bit.
- Dòng `E(2048) - E(829)` cho khoảng cách 37.76 bit. Theo công thức này, phân tích một modulus 2048 bit tốn gấp khoảng $2^{37.76} \approx 2.3 \cdot 10^{11}$ lần RSA-250. Đây là ước lượng từ công thức, không phải số đo.
- Dòng `E(4096) - E(2048)` cho 39.61 bit. Gấp đôi độ dài $n$ chỉ thêm khoảng 40 bit độ mạnh, vì $E$ tăng theo $\sqrt[3]{x}$ chứ không tăng theo $x$. Cái giá của 40 bit đó là thời gian ký và xác minh, đo ở mục 14.

[SP 800-57 Part 1 Rev. 5](https://doi.org/10.6028/NIST.SP.800-57pt1r5) mục 5.6.1.1, Table 2, đặt độ dài $n$ cạnh mã đối xứng có cùng độ mạnh:

<div align="center">

| Độ mạnh (bit) | Mã đối xứng | Độ dài $n$ (bit) |
|---:|:---|---:|
| 112 | 3TDEA | 2048 |
| 128 | AES-128 | 3072 |
| 192 | AES-192 | 7680 |
| 256 | AES-256 | 15360 |

</div>

Bảng này không có dòng cho 4096 bit. Con số 152 bit cho 4096 bit chỉ có ở SP 800-56B. Mọi ước lượng ở mục này chỉ xét máy tính cổ điển. [NIST IR 8547](https://doi.org/10.6028/NIST.IR.8547) mục 2.1.1 ghi RSA và các thuật toán chữ ký khác "are vulnerable to Shor's Algorithm on a cryptanalytically relevant quantum computer". Lịch chuyển đổi nằm ở mục 15.

> **Public key và private key làm cùng một phép lũy thừa modulo $n$, chỉ khác số mũ.** Số mũ $d$ còn bí mật chừng nào chưa ai phân tích được $n$. Độ dài của $n$ quyết định việc phân tích khó tới đâu.

## 12. Public key trần và certificate

Public key trần chỉ có thuật toán, $n$ và $e$. Nó không nói khóa thuộc về ai, dùng được tới khi nào và dùng vào việc gì. Certificate bọc chính SPKI đó cùng các thông tin này, rồi một CA ký lên cả khối ([certificate.md](../../../network/application/tls/certificate/certificate.md) mục 2).

Hai lệnh dưới đây in những gì đọc được từ một public key trần và từ một certificate. Lệnh đầu lọc bỏ các dòng thụt lề, là 512 byte hex của $n$.

<details>
<summary>Output</summary>

```bash
openssl pkey -pubin -in example/isrg-root-x1.pem -noout -text | grep -v '^ '
# -> Public-Key: (4096 bit)
# -> Modulus:
# -> Exponent: 65537 (0x10001)
openssl x509 -in example/lets-encrypt-r11.pem -noout -serial -issuer -subject -dates -ext keyUsage,basicConstraints
# -> serial=8A7D3E13D62F30EF2386BD29076B34F8
# -> issuer=C = US, O = Internet Security Research Group, CN = ISRG Root X1
# -> subject=C = US, O = Let's Encrypt, CN = R11
# -> notBefore=Mar 13 00:00:00 2024 GMT
# -> notAfter=Mar 12 23:59:59 2027 GMT
# -> X509v3 Key Usage: critical
# ->     Digital Signature, Certificate Sign, CRL Sign
# -> X509v3 Basic Constraints: critical
# ->     CA:TRUE, pathlen:0
```

</details>

Từ file ISRG Root X1, OpenSSL chỉ in được độ dài khóa, $n$ và $e$. Mục 8 cho thấy 550 byte của file không chứa gì khác ngoài OID `rsaEncryption`, $n$ và $e$. Certificate R11 có thêm các trường của `TBSCertificate` ([RFC 5280 mục 4.1](https://www.rfc-editor.org/rfc/rfc5280#section-4.1)):

<div align="center">

| Thông tin | Public key trần | Certificate | Trường trong certificate |
|:---|:---:|:---:|:---|
| Thuật toán, $n$, $e$ | có | có | `subjectPublicKeyInfo` |
| Chủ của khóa | không | có | `subject` |
| Bên bảo đảm | không | có | `issuer`, cùng chữ ký của bên đó |
| Thời hạn | không | có | `validity` (`notBefore`, `notAfter`) |
| Việc được dùng | không | có | extension Key Usage, Basic Constraints |
| Số để thu hồi | không | có | `serialNumber` |

</div>

Nhúng thẳng một public key trần vào chương trình, ví dụ bộ cập nhật chỉ nhận gói ký bằng một khóa cố định, là một dạng pinning: chỉ đúng khóa đó được tin.

- **Được**: không CA nào trong 112 certificate của trust store (mục 4.4) thay được khóa đó. Bên cấp certificate sai cũng không làm chương trình nhận chữ ký giả.
- **Mất**: khóa không có thời hạn và không có cách thu hồi. Lộ private key thì phải đổi khóa bằng một bản cập nhật. Nhưng bản cập nhật đó lại được kiểm bằng chính khóa đã lộ, nên kẻ tấn công cũng ký được một bản "cập nhật" của mình.

> **Cần có khóa dự phòng ngay từ đầu.** [RFC 7469 mục 4.3](https://www.rfc-editor.org/rfc/rfc7469#section-4.3) gặp đúng vấn đề này với pin cho HTTPS, và xử lý bằng Backup Pin: "a fingerprint for the public key of a secondary, not-yet-deployed key pair". RFC bắt buộc: "UAs MUST require that hosts set a Backup Pin". Chương trình nhúng khóa làm được điều tương tự: nhúng thêm public key của một cặp khóa dự phòng, private key của nó cất offline.

## 13. Fingerprint

Fingerprint của một khóa là hash của một chuỗi byte biểu diễn khóa đó. Hash ngắn, nên dùng được để so hai khóa hay ghim (pin) một khóa vào cấu hình. Cùng một khóa có nhiều fingerprint khác nhau, vì mỗi hệ thống băm một chuỗi byte khác nhau và in kết quả theo kiểu riêng. Bảng dưới đặt hai fingerprint của khóa ISRG Root X1 (pin-sha256 và SSH) cạnh fingerprint của certificate chứa khóa đó. Fingerprint của certificate đổi khi certificate được cấp lại, dù khóa giữ nguyên (mục 13.1). Các mục con tính lại từng loại từ chính các byte được băm.

<div align="center">

| Fingerprint | Chuỗi byte được băm | Dạng in | Nơi dùng |
|:---|:---|:---|:---|
| pin-sha256 | SPKI DER, 550 byte | base64, giữ `=` | RFC 7469, curl `--pinnedpubkey` |
| SHA-256 của certificate | cả certificate DER, 1391 byte | hex, cách nhau bằng `:` | `openssl x509 -fingerprint` |
| SHA256 của SSH | blob của RFC 4253, 535 byte | `SHA256:` rồi base64, bỏ `=` | `ssh-keygen -l` |

</div>

> **Chỉ so được hai fingerprint cùng loại.** Hai fingerprint khác loại của cùng một khóa không có liên hệ gì với nhau. Mục 9.6 còn cho thấy cùng một khóa có thể tới dưới dạng nhiều chuỗi byte khác nhau, mỗi chuỗi một hash.

### 13.1. SPKI fingerprint (pin-sha256)

[RFC 7469 mục 2.4](https://www.rfc-editor.org/rfc/rfc7469#section-2.4) định nghĩa SPKI fingerprint là "the output of a known cryptographic hash algorithm whose input is the DER-encoded ASN.1 representation of the Subject Public Key Info (SPKI) of an X.509 certificate". Thuật toán hash duy nhất trong RFC là SHA-256, và kết quả được mã hóa base64. Trong header HTTP, pin được viết là `pin-sha256="<base64>"` ([RFC 7469 mục 2.1.1](https://www.rfc-editor.org/rfc/rfc7469#section-2.1.1)).

Script dưới đây tính pin của ISRG Root X1 hai lần: một lần bằng openssl, một lần chỉ từ các byte của file PEM. Sau đó nó băm cả certificate ISRG Root X1 trong trust store (`/etc/ssl/certs/ISRG_Root_X1.pem` của gói ca-certificates) và tính pin của khóa R11.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The pin of RFC 7469 2.4 for the key of ISRG Root X1: base64 of SHA-256 over
# the DER SubjectPublicKeyInfo. Computed once with openssl, once from the bytes
# of the PEM file alone. Then the SHA-256 of the whole certificate, which is a
# different fingerprint, and the pin of another key, Let's Encrypt R11. Run:
#   bash spki.sh
set -eu
pem=example/isrg-root-x1.pem
echo "== pin with openssl"
pin=$(openssl pkey -pubin -in $pem -outform DER | openssl dgst -sha256 -binary | openssl base64)
echo "pin-sha256: $pin (${#pin} characters)"
echo "== pin from the bytes of the PEM file"
sed '1d;$d' $pem | base64 -d > isrg.der                 # the base64 body between BEGIN and END
echo "DER SPKI: $(stat -c %s isrg.der) bytes"
openssl pkey -pubin -in $pem -outform DER | cmp - isrg.der && echo "same bytes as openssl pkey -outform DER"
hex=$(sha256sum isrg.der | cut -d' ' -f1)
echo "sha256sum: $hex"
echo "hex to base64: $(echo $hex | xxd -r -p | base64)"
echo "== the whole certificate of ISRG Root X1"
crt=/etc/ssl/certs/ISRG_Root_X1.pem
openssl x509 -in $crt -outform DER -out isrg-crt.der
echo "certificate DER: $(stat -c %s isrg-crt.der) bytes"
openssl x509 -in $crt -pubkey -noout | cmp - $pem && echo "its public key is the PEM file above"
off=$(openssl asn1parse -inform DER -in isrg-crt.der | grep ' l= 546 cons' | cut -d: -f1 | tr -d ' ')
tail -c +$((off + 1)) isrg-crt.der | head -c 550 | cmp - isrg.der &&
    echo "the 550 SPKI bytes sit at offset $off of the certificate"
echo "sha256sum of the certificate: $(sha256sum isrg-crt.der | cut -d' ' -f1)"
openssl x509 -in $crt -noout -fingerprint -sha256
echo "== another key: Let's Encrypt R11"
r11=$(openssl x509 -in example/lets-encrypt-r11.pem -pubkey -noout | openssl pkey -pubin -outform DER |
    openssl dgst -sha256 -binary | openssl base64)
echo "pin-sha256 of R11: $r11"
```

</details>

<details>
<summary>Output</summary>

```bash
bash spki.sh
# -> == pin with openssl
# -> pin-sha256: C5+lpZ7tcVwmwQIMcRtPbsQtWLABXhQzejna0wHFr8M= (44 characters)
# -> == pin from the bytes of the PEM file
# -> DER SPKI: 550 bytes
# -> same bytes as openssl pkey -outform DER
# -> sha256sum: 0b9fa5a59eed715c26c1020c711b4f6ec42d58b0015e14337a39dad301c5afc3
# -> hex to base64: C5+lpZ7tcVwmwQIMcRtPbsQtWLABXhQzejna0wHFr8M=
# -> == the whole certificate of ISRG Root X1
# -> certificate DER: 1391 bytes
# -> its public key is the PEM file above
# -> the 550 SPKI bytes sit at offset 241 of the certificate
# -> sha256sum of the certificate: 96bcec06264976f37460779acf28c5a7cfe8a3c0aae11a8ffcee05c0bddf08c6
# -> sha256 Fingerprint=96:BC:EC:06:26:49:76:F3:74:60:77:9A:CF:28:C5:A7:CF:E8:A3:C0:AA:E1:1A:8F:FC:EE:05:C0:BD:DF:08:C6
# -> == another key: Let's Encrypt R11
# -> pin-sha256 of R11: bdrBhpj38ffhxpubzkINl0rG+UyossdhcBYj+Zx2fcc=
```

</details>

- `pin-sha256` dài 44 ký tự. SHA-256 cho 32 byte, và base64 đổi mỗi nhóm 3 byte thành 4 ký tự, nên cần $4 \cdot \lceil 32/3 \rceil = 44$ ký tự. Nhóm cuối chỉ có 2 byte, nên có một dấu `=` ([RFC 4648 mục 4](https://www.rfc-editor.org/rfc/rfc4648#section-4)).
- Dòng `DER SPKI: 550 bytes` lấy từ phần base64 của file PEM, giải mã bằng `base64 -d` của coreutils, không qua OpenSSL. `cmp` không báo khác biệt với output của `openssl pkey -outform DER`. Với khóa này, "DER của SPKI" chỉ có một chuỗi byte.
- Dòng `sha256sum` là cùng 32 byte đó viết bằng hex. Đổi hex về byte rồi mã hóa base64 thì ra đúng pin của dòng đầu.
- Certificate DER dài 1391 byte và chứa nguyên 550 byte SPKI ở offset 241. Script tìm offset này từ dòng asn1parse có `l= 546`, vì header dài 4 byte và $4 + 546 = 550$ (mục 9.4).
- Fingerprint của certificate (`96bcec06...`) là SHA-256 của cả 1391 byte. `openssl x509 -fingerprint -sha256` in cùng giá trị bằng hex chữ hoa, cách nhau bằng `:`. Nó khác pin vì còn phủ serial, thời hạn, extension và chữ ký. Certificate cấp lại cho cùng khóa có fingerprint mới nhưng giữ nguyên pin. RFC 7469 mục 2.4 nêu đúng lý do này khi chọn ghim khóa: "to enable operators to generate new certificates containing old public keys".
- Pin của R11 (`bdrBhpj3...`) khác hẳn, vì đó là một khóa khác.

### 13.2. Pinning trong curl

Chrome đã gỡ HPKP, cơ chế gửi pin qua header HTTP, ở bản 72 ([Chrome Platform Status](https://chromestatus.com/feature/5903385005916160)), phát hành ngày 29/1/2019. Trang đó ghi lý do: "It has very low adoption, and although it provides security against certificate misissuance, it also creates risks of denial of service and hostile pinning." Dạng pin của RFC 7469 vẫn dùng trong curl. Theo [tài liệu của curl 7.81.0](https://github.com/curl/curl/blob/curl-7_81_0/docs/cmdline-opts/pinnedpubkey.d#L11-L19), `--pinnedpubkey` nhận một file public key dạng PEM hay DER, hoặc một danh sách `sha256//<base64>` cách nhau bằng `;`.

Lab dưới đây chạy trong mạng văn phòng, dùng `office.sh` của [tls.md](../../../network/application/tls/tls.md) mục 3 và `tlsnet.sh` của [handshake.md](../../../network/application/tls/handshake/handshake.md) mục 3, đặt cạnh script. Trong PKI của `tlsnet.sh`, Example Root CA ký Example Issuing CA 1, và CA này ký certificate của www.example.net. Laptop tải trang của www.example.net bằng curl, mỗi lần với một kiểu pin.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The laptop fetches the
# page of www.example.net with curl --pinnedpubkey: with the pin of the key of
# www.example.net, with a wrong pin, with the pins of the two CA keys, with a
# list of pins, with the public key file instead of a hash, and without the
# lab root CA. Each case prints the exit code of curl and its error message.
# Needs no root:
#   unshare --user --map-root-user --net --mount bash pin.sh
. ./office.sh
. ./tlsnet.sh
pin() {                                       # pin CERT: sha256// + base64 of SHA-256 over the DER SPKI of CERT
    echo "sha256//$(openssl x509 -in $1 -pubkey -noout | openssl pkey -pubin -outform DER |
        openssl dgst -sha256 -binary | openssl base64)"
}
bare() {                                      # bare URL [CURL_OPTIONS]: curl on the laptop, without the lab root
    ip netns exec laptop curl -s --resolve www.example.net:443:198.51.100.10 "$@"
}
try() {                                       # try LABEL https|bare PIN [CURL_OPTIONS]: fetch, print the first line
    local label=$1 fetch=$2 out rc
    shift 2
    out=$($fetch https://www.example.net/index.html -S --pinnedpubkey "$@" 2>&1) && rc=0 || rc=$?
    printf '%-27s exit=%-3s %s\n' "$label" $rc "$(echo "$out" | head -n 1)"
}
cd /run/tls
echo '<h1>Example</h1>' > htdocs/index.html
tls_server
www=$(pin www.pem)
issuing=$(pin issuing.pem)
root=$(pin root.pem)
echo "== pins"
echo "www.example.net      $www"
echo "Example Issuing CA 1 $issuing"
echo "Example Root CA      $root"
echo "== the hash curl computes"
https https://www.example.net/index.html -o /dev/null -v --pinnedpubkey "$www" 2>&1 | grep 'public key hash'
echo "== one pin per case"
try "(a) pin of www" https "$www"
try "(b) pin of ISRG Root X1" https "sha256//C5+lpZ7tcVwmwQIMcRtPbsQtWLABXhQzejna0wHFr8M="
try "(c) pin of issuing CA" https "$issuing"
try "(c) pin of root CA" https "$root"
try "(c) list: root;www" https "$root;$www"
openssl x509 -in www.pem -pubkey -noout > www.pub
openssl pkey -pubin -in www.pub -outform DER -out www.pub.der
openssl x509 -in issuing.pem -pubkey -noout > issuing.pub
echo "www.pub $(stat -c %s www.pub) bytes, www.pub.der $(stat -c %s www.pub.der) bytes"
try "(d) file www.pub (PEM)" https www.pub
try "(d) file www.pub.der (DER)" https www.pub.der
try "(d) file issuing.pub" https issuing.pub
try "(d) file that is missing" https missing.pub
try "(e) system CAs, pin of www" bare "$www"
try "(e) -k, pin of www" bare "$www" -k
try "(e) -k, pin of root CA" bare "$root" -k
tls_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash pin.sh
# -> == pins
# -> www.example.net      sha256//1lWIB/Kazn1nnwI7ywcv3fmHlOfG0HPOTnOqtT5F3/c=
# -> Example Issuing CA 1 sha256//0QmRjS8tNOvFgzENEGdUoCLk5BEzYILAV5HN3M/0YPE=
# -> Example Root CA      sha256//3FDYufdjE/X/kWLd21LfcSP1nkwNh56gllk/ME8Qz9g=
# -> == the hash curl computes
# -> *  public key hash: sha256//1lWIB/Kazn1nnwI7ywcv3fmHlOfG0HPOTnOqtT5F3/c=
# -> == one pin per case
# -> (a) pin of www              exit=0   <h1>Example</h1>
# -> (b) pin of ISRG Root X1     exit=90  curl: (90) SSL: public key does not match pinned public key!
# -> (c) pin of issuing CA       exit=90  curl: (90) SSL: public key does not match pinned public key!
# -> (c) pin of root CA          exit=90  curl: (90) SSL: public key does not match pinned public key!
# -> (c) list: root;www          exit=0   <h1>Example</h1>
# -> www.pub 178 bytes, www.pub.der 91 bytes
# -> (d) file www.pub (PEM)      exit=0   <h1>Example</h1>
# -> (d) file www.pub.der (DER)  exit=0   <h1>Example</h1>
# -> (d) file issuing.pub        exit=90  curl: (90) SSL: public key does not match pinned public key!
# -> (d) file that is missing    exit=90  curl: (90) SSL: public key does not match pinned public key!
# -> (e) system CAs, pin of www  exit=60  curl: (60) SSL certificate problem: unable to get local issuer certificate
# -> (e) -k, pin of www          exit=0   <h1>Example</h1>
# -> (e) -k, pin of root CA      exit=90  curl: (90) SSL: public key does not match pinned public key!
```

</details>

Khóa của `tlsnet.sh` là ECDSA P-256 và được sinh lại ở mỗi lần chạy, nên ba pin đổi theo từng lần chạy. Pin không phụ thuộc thuật toán của khóa: nó là hash của các byte SPKI, ở đây dài 91 byte (`www.pub.der 91 bytes`).

- Dòng `public key hash` là dòng curl in khi chạy với `-v` ([vtls.c L980](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/vtls.c#L980)). Nó trùng pin mà openssl tính từ `www.pem`, nên curl băm đúng SPKI DER của certificate server. curl lấy các byte này bằng cách mã hóa lại khóa với `i2d_X509_PUBKEY` ([openssl.c L3831-L3853](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L3831-L3853)), rồi băm SHA-256 và mã hóa base64 có dấu `=` ([vtls.c L951-L980](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/vtls.c#L951-L980)).
- **(a)** Pin khớp: `exit=0`, và curl in trang.
- **(b)** Pin của ISRG Root X1 ở mục 13.1, một khóa không nằm trong chuỗi: `exit=90`. Thông báo đến từ `failf` ở [openssl.c L4048-L4053](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L4048-L4053). Mã 90 là `CURLE_SSL_PINNEDPUBKEYNOTMATCH` ([libcurl-errors.3 L251-L252](https://github.com/curl/curl/blob/curl-7_81_0/docs/libcurl/libcurl-errors.3#L251-L252)).
- **(c)** Pin của Example Issuing CA 1 hay Example Root CA cũng cho `exit=90`, dù cả hai khóa đều nằm trong chuỗi curl vừa kiểm. curl chỉ so pin với khóa của certificate server (leaf). Hàm kiểm pin được gọi một lần, với `backend->server_cert` ([openssl.c L4048-L4053](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L4048-L4053)), là certificate lấy bằng `SSL_get1_peer_certificate` ([openssl.c L3899](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L3899)). HPKP thì khác: [RFC 7469 mục 2.6](https://www.rfc-editor.org/rfc/rfc7469#section-2.6) tính fingerprint "for each certificate in the Pinned Host's validated certificate chain", và chấp nhận khi tập fingerprint đó giao với tập pin.
- **(c)** Danh sách `root;www` cho `exit=0`. curl đi qua từng pin trong danh sách và nhận khi có một pin khớp ([vtls.c L986-L1016](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/vtls.c#L986-L1016)). Đặt pin của khóa dự phòng cạnh pin hiện tại là cách chuẩn bị đổi khóa (mục 12).
- **(d)** File `www.pub` (PEM, 178 byte) và `www.pub.der` (DER, 91 byte) đều cho `exit=0`. Nhánh đọc file ([vtls.c L1022-L1083](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/vtls.c#L1022-L1083)) coi file có kích thước bằng độ dài SPKI là DER và so từng byte ([L1061-L1065](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/vtls.c#L1061-L1065)). File có kích thước khác được giải mã như PEM rồi mới so ([L1072-L1082](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/vtls.c#L1072-L1082)).
- **(d)** File không tồn tại cũng cho `exit=90`, với cùng thông báo. Biến `result` khởi đầu bằng `CURLE_SSL_PINNEDPUBKEYNOTMATCH` ([vtls.c L942](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/vtls.c#L942)), và khi `fopen` lỗi thì hàm trả nguyên giá trị đó ([L1022-L1024](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/vtls.c#L1022-L1024)). Vì vậy gõ sai đường dẫn file pin trông y như sai khóa.
- **(e)** Không có `--cacert`, laptop không tin Example Root CA. curl dừng với `exit=60` và `unable to get local issuer certificate`, dù pin đúng. Pin chỉ được kiểm khi bước kiểm certificate đã thành công, theo điều kiện `if(!result && ptr)` ([openssl.c L4048-L4049](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L4048-L4049)). Mã 60 là `CURLE_PEER_FAILED_VERIFICATION` ([libcurl-errors.3 L182-L185](https://github.com/curl/curl/blob/curl-7_81_0/docs/libcurl/libcurl-errors.3#L182-L185)).
- **(e)** Với `-k`, curl bỏ qua lỗi kiểm certificate ([openssl.c L4044-L4046](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L4044-L4046)), nên chỉ còn pin quyết định. Pin của www cho `exit=0`. Pin của root CA vẫn cho `exit=90`, vì pin vẫn chỉ so với leaf.

> **Trong curl, pin là một phép kiểm thêm, không thay cho việc kiểm certificate, và chỉ so với khóa của leaf.** Ghim khóa của CA như HPKP cho phép thì không dùng được với `--pinnedpubkey`.

### 13.3. Fingerprint của SSH

OpenSSH băm một chuỗi byte khác cho cùng khóa. [RFC 4253 mục 6.6](https://www.rfc-editor.org/rfc/rfc4253#section-6.6) định nghĩa khóa `ssh-rsa` gồm `string "ssh-rsa"`, `mpint e` và `mpint n`, theo đúng thứ tự đó. [RFC 4251 mục 5](https://www.rfc-editor.org/rfc/rfc4251#section-5) định nghĩa hai kiểu dữ liệu:

- `string`: 4 byte độ dài, byte cao trước, rồi tới các byte của chuỗi.
- `mpint`: số bù hai, byte cao trước, lưu như một `string`. "If the most significant bit would be set for a positive number, the number MUST be preceded by a zero byte." Đây cũng là quy tắc byte dấu của INTEGER trong DER (mục 9.3).

Chương trình dưới đây dựng lại blob này từ SPKI DER của ISRG Root X1, băm SHA-256 và in kết quả theo kiểu của `ssh-keygen -l`. Các lệnh trong Output so kết quả với chính `ssh-keygen`.

<details>
<summary>Code</summary>

```cpp
// The SSH fingerprint of an RSA key, rebuilt from its DER SubjectPublicKeyInfo:
// the key blob of RFC 4253 6.6 (string "ssh-rsa", mpint e, mpint n) with the
// string and mpint encodings of RFC 4251 5, its SHA-256, and that hash in
// base64 without the '=' padding, as ssh-keygen -l prints it. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra ssh_fp.cpp -o ssh_fp -lcrypto
//   ./ssh_fp isrg.der blob.bin
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;

// string: uint32 length, most significant byte first, then the bytes
static void put_string(bytes& out, const bytes& v) {
    size_t len = v.size();
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push_back((unsigned char)(len >> shift));
    out.insert(out.end(), v.begin(), v.end());
}

// mpint: big-endian two's complement; a positive number whose top bit is set
// gets a 00 byte in front
static bytes mpint(const char* name, const BIGNUM* bn) {
    bytes v(BN_num_bytes(bn));
    BN_bn2bin(bn, v.data());
    bool pad = !v.empty() && (v[0] & 0x80);
    std::printf("%s: %zu bytes, first byte %02x, top bit %s", name, v.size(), v[0],
                pad ? "set -> 00 added" : "clear -> nothing added");
    if (pad)
        v.insert(v.begin(), 0x00);
    std::printf(", mpint data %zu bytes\n", v.size());
    return v;
}

int main(int argc, char** argv) {
    if (argc != 3)
        return 2;
    std::ifstream in(argv[1], std::ios::binary);
    bytes der((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const unsigned char* p = der.data();
    EVP_PKEY* pkey = d2i_PUBKEY(nullptr, &p, (long)der.size());
    BIGNUM* n = nullptr;
    BIGNUM* e = nullptr;
    if (!pkey || !EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_N, &n) ||
        !EVP_PKEY_get_bn_param(pkey, OSSL_PKEY_PARAM_RSA_E, &e))
        return 1;
    char* e_dec = BN_bn2dec(e);
    std::printf("SPKI DER: %zu bytes, n: %d bits, e: %s\n", der.size(), BN_num_bits(n), e_dec);
    OPENSSL_free(e_dec);

    std::string type = "ssh-rsa";
    bytes t(type.begin(), type.end());
    bytes me = mpint("e", e);
    bytes mn = mpint("n", n);
    bytes blob;
    put_string(blob, t);
    put_string(blob, me);
    put_string(blob, mn);
    std::printf("blob: (4 + %zu) + (4 + %zu) + (4 + %zu) = %zu bytes\n", t.size(), me.size(),
                mn.size(), blob.size());
    std::printf("blob first 24 bytes:");
    for (size_t i = 0; i < 24; i++)
        std::printf(" %02x", blob[i]);
    std::printf("\n");
    std::ofstream(argv[2], std::ios::binary).write((const char*)blob.data(), (long)blob.size());

    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int md_len = 0;
    EVP_Digest(blob.data(), blob.size(), md, &md_len, EVP_sha256(), nullptr);
    unsigned char b64[64];
    int b64_len = EVP_EncodeBlock(b64, md, (int)md_len);
    std::string fp((const char*)b64, b64_len);
    std::printf("SHA-256 of blob: %u bytes, base64 %d characters: %s\n", md_len, b64_len, fp.c_str());
    fp.erase(fp.find_last_not_of('=') + 1);
    std::printf("without '=': SHA256:%s\n", fp.c_str());
    BN_free(n);
    BN_free(e);
    EVP_PKEY_free(pkey);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
ssh-keygen -i -m PKCS8 -f example/isrg-root-x1.pem > isrg.pub
echo "isrg.pub: $(wc -c < isrg.pub) bytes, field 1: $(cut -d' ' -f1 isrg.pub), field 2: $(cut -d' ' -f2 isrg.pub | tr -d '\n' | wc -c) characters"
echo "field 2 starts: $(cut -d' ' -f2 isrg.pub | cut -c 1-32)"
ssh-keygen -l -f isrg.pub
openssl pkey -pubin -in example/isrg-root-x1.pem -outform DER -out isrg.der
g++ -std=c++17 -O2 -Wall -Wextra ssh_fp.cpp -o ssh_fp -lcrypto && ./ssh_fp isrg.der blob.bin
cut -d' ' -f2 isrg.pub | base64 -d > key.bin
cmp blob.bin key.bin && echo "blob.bin = field 2 of isrg.pub, base64-decoded: $(stat -c %s key.bin) bytes"
# -> isrg.pub: 725 bytes, field 1: ssh-rsa, field 2: 716 characters
# -> field 2 starts: AAAAB3NzaC1yc2EAAAADAQABAAACAQCt
# -> 4096 SHA256:3f6I99PQYv2hUWZhD4//vieXPXjTJZ4UdkhF0djAnAc no comment (RSA)
# -> SPKI DER: 550 bytes, n: 4096 bits, e: 65537
# -> e: 3 bytes, first byte 01, top bit clear -> nothing added, mpint data 3 bytes
# -> n: 512 bytes, first byte ad, top bit set -> 00 added, mpint data 513 bytes
# -> blob: (4 + 7) + (4 + 3) + (4 + 513) = 535 bytes
# -> blob first 24 bytes: 00 00 00 07 73 73 68 2d 72 73 61 00 00 00 03 01 00 01 00 00 02 01 00 ad
# -> SHA-256 of blob: 32 bytes, base64 44 characters: 3f6I99PQYv2hUWZhD4//vieXPXjTJZ4UdkhF0djAnAc=
# -> without '=': SHA256:3f6I99PQYv2hUWZhD4//vieXPXjTJZ4UdkhF0djAnAc
# -> blob.bin = field 2 of isrg.pub, base64-decoded: 535 bytes
```

</details>

- `ssh-keygen -i -m PKCS8` đọc SPKI bằng `PEM_read_PUBKEY` ([ssh-keygen.c L684-L691](https://github.com/openssh/openssh-portable/blob/V_8_9_P1/ssh-keygen.c#L684-L691)) và ghi ra dạng một dòng của OpenSSH. File dài 725 byte, gồm `ssh-rsa`, một khoảng trắng, 716 ký tự base64 và một ký tự xuống dòng: $7 + 1 + 716 + 1 = 725$. Blob 535 byte cần $4 \cdot \lceil 535/3 \rceil = 716$ ký tự base64.
- Dòng `field 2 starts` là base64 của 24 byte ở dòng `blob first 24 bytes`. `00 00 00 07` và `ssh-rsa` là string dài 7. `00 00 00 03` và `01 00 01` là mpint $e = 65537$. `00 00 02 01` rồi `00 ad` là phần đầu của mpint $n$ dài 513 byte. Phần đầu này giống nhau ở mọi khóa `ssh-rsa`, nên mọi dòng `ssh-rsa` đều bắt đầu bằng `AAAAB3NzaC1yc2E`.
- Dòng của `ssh-keygen -l` gồm số bit của $n$, fingerprint, chú thích (file không có) và loại khóa.
- Hai dòng `e:` và `n:` áp quy tắc mpint. Byte đầu của $e$ là `01`, bit cao bằng 0, nên không thêm gì. Byte đầu của $n$ là `ad`, bit cao bằng 1, nên thêm `00` và mpint dài 513 byte. OpenSSH làm đúng việc này trong `sshbuf_put_bignum2` ([sshbuf-getput-crypto.c L141-L143](https://github.com/openssh/openssh-portable/blob/V_8_9_P1/sshbuf-getput-crypto.c#L141-L143)). Một số đúng 4096 bit có bit cao nhất nằm ở bit cao của byte đầu, nên mpint của $n$ 4096 bit luôn dài 513 byte.
- Dòng `blob` cộng ba phần $(4 + 7) + (4 + 3) + (4 + 513) = 535$ byte, theo thứ tự `string`, `mpint e`, `mpint n`. OpenSSH ghi đúng thứ tự này trong `to_blob_buf` ([sshkey.c L896-L903](https://github.com/openssh/openssh-portable/blob/V_8_9_P1/sshkey.c#L896-L903)).
- OpenSSH băm blob này ([sshkey.c L1033-L1041](https://github.com/openssh/openssh-portable/blob/V_8_9_P1/sshkey.c#L1033-L1041)), rồi in `SHA256:` cùng base64 đã cắt dấu `=` ở cuối ([sshkey.c L1058-L1078](https://github.com/openssh/openssh-portable/blob/V_8_9_P1/sshkey.c#L1058-L1078), lệnh cắt ở L1076). 43 ký tự còn lại trùng dòng của `ssh-keygen -l`.
- Dòng cuối cho thấy trường thứ hai của file `.pub`, sau khi giải mã base64, chính là blob 535 byte được băm.

> **Cùng $(n, e)$, hai chuỗi byte, hai hash không liên quan.** Pin băm 550 byte SPKI (OID, NULL, INTEGER của DER), còn SSH băm blob 535 byte (tên loại khóa, mpint). Hai dạng in cũng khác nhau: pin giữ dấu `=`, còn SSH cắt dấu `=` và thêm tiền tố `SHA256:`.

## 14. Chi phí thực tế

Trên một P-core của Intel Core Ultra 7 165H, OpenSSL 3.0.2 xác minh một chữ ký RSA-2048 trong 13.8 µs và ký trong 473 µs, chậm hơn 34 lần. Với khóa 4096 bit, xác minh tốn 52 µs và ký tốn 3284 µs, chênh 63 lần. Xác minh rẻ vì số mũ $e = 65537$ chỉ có 17 bit. Ký đắt vì số mũ bí mật dài cỡ $n$, dù CRT đã chia phép lũy thừa thành hai nửa ([private-key.md](../private-key/private-key.md) mục 5).

### 14.1. Thời gian ký và xác minh

`openssl speed` đếm số lần ký và xác minh trong một khoảng thời gian cố định. Script dưới đây chạy nó 5 lần trên CPU 2, một P-core, và in điều kiện của mỗi lần chạy.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Runs "openssl speed" for RSA-2048/3072/4096 five times on one logical CPU and
# prints the core types, the conditions of each run and the machine-readable
# result lines. Run: bash speed.sh 2 | tee speed.txt
cpu=$1
# Logical CPUs grouped by maximum clock: P-cores have the highest MAXMHZ.
LC_ALL=C lscpu --all --extended=CPU,MAXMHZ |
    awk 'NR > 1 { c[$2] = c[$2] " " $1 } END { for (m in c) print "MAXMHZ " m ": CPU" c[m] }' |
    sort -k2,2 -rn
echo "P-cores (cpu_core): $(cat /sys/devices/cpu_core/cpus)," \
     "E-cores (cpu_atom): $(cat /sys/devices/cpu_atom/cpus)"
echo "CPU $cpu: SMT siblings $(cat /sys/devices/system/cpu/cpu$cpu/topology/thread_siblings_list)," \
     "driver $(cat /sys/devices/system/cpu/cpu$cpu/cpufreq/scaling_driver)," \
     "governor $(cat /sys/devices/system/cpu/cpu$cpu/cpufreq/scaling_governor)"
for i in 1 2 3 4 5; do
    echo "run $i, load average before: $(cut -d ' ' -f 1-3 /proc/loadavg)"
    taskset -c "$cpu" openssl speed -seconds 2 -mr rsa2048 rsa3072 rsa4096 2>/dev/null |
        grep '^+F2:'
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash speed.sh 2 | tee speed.txt
# -> MAXMHZ 5000.0000: CPU 1 2 3 4
# -> MAXMHZ 4700.0000: CPU 0 5 6 7 8 9 10 11
# -> MAXMHZ 3800.0000: CPU 12 13 14 15 16 17 18 19
# -> MAXMHZ 2500.0000: CPU 20 21
# -> P-cores (cpu_core): 0-11, E-cores (cpu_atom): 12-21
# -> CPU 2: SMT siblings 1-2, driver intel_pstate, governor powersave
# -> run 1, load average before: 3.31 3.33 3.17
# -> +F2:2:2048:2209.000000:74908.500000
# -> +F2:3:3072:715.500000:34710.000000
# -> +F2:4:4096:315.000000:19887.000000
# -> run 2, load average before: 3.34 3.33 3.17
# -> +F2:2:2048:2173.500000:73231.155779
# -> +F2:3:3072:694.500000:34001.507538
# -> +F2:4:4096:305.500000:18866.500000
# -> run 3, load average before: 3.49 3.37 3.18
# -> +F2:2:2048:2110.000000:72366.500000
# -> +F2:3:3072:693.500000:33636.000000
# -> +F2:4:4096:304.500000:19313.000000
# -> run 4, load average before: 3.41 3.35 3.18
# -> +F2:2:2048:2114.500000:71882.914573
# -> +F2:3:3072:689.500000:33475.500000
# -> +F2:4:4096:303.500000:19278.000000
# -> run 5, load average before: 3.69 3.42 3.20
# -> +F2:2:2048:2116.000000:72087.000000
# -> +F2:3:3072:690.500000:33656.500000
# -> +F2:4:4096:302.487562:19273.500000
```

</details>

- Bốn dòng `MAXMHZ` nhóm 22 CPU logic theo xung nhịp tối đa. CPU 0-11 là P-core (`cpu_core`), CPU 12-21 là E-core (`cpu_atom`). CPU 20-21 có `MAXMHZ` thấp hơn nhóm 12-19, khớp với các LP E-core của Core Ultra 7 165H. CPU 2 chung một core vật lý với CPU 1 (`SMT siblings 1-2`).
- Mỗi dòng `+F2` có dạng `+F2:<chỉ số>:<số bit>:<lần ký mỗi giây>:<lần verify mỗi giây>` ([speed.c L3155-L3156](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/speed.c#L3155-L3156)).
- Tốc độ không giảm đều. Ký RSA-2048 đạt 2209 lần mỗi giây ở lần 1 và 2173.5 ở lần 2, rồi nằm trong khoảng 2110-2116 ở lần 3 tới 5. Load average một phút đo trước mỗi lần chạy đi từ 3.31 ở lần 1 lên 3.69 ở lần 5. Median giảm bớt ảnh hưởng của độ trôi này, còn min-max cho thấy nó.

Chương trình dưới đây đổi tốc độ ra thời gian cho một phép, bằng $10^{6} / \text{rate}$ µs, rồi in median và min-max của 5 lần chạy. Số chữ số in ra theo độ dao động: chữ số cuối không mịn hơn khoảng max - min.

<details>
<summary>Code</summary>

```cpp
// Reads the "+F2:index:bits:sign/s:verify/s" lines of "openssl speed -mr" and
// prints, per key size, the median and min-max time per operation in
// microseconds and the cost ratios. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra stats.cpp -o stats && grep '^+F2:' speed.txt | ./stats
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <map>
#include <string>
#include <vector>

struct series {
    std::vector<double> sign_us;
    std::vector<double> verify_us;
};

static double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    size_t n = v.size();
    if (n % 2 == 1)
        return v[n / 2];
    return (v[n / 2 - 1] + v[n / 2]) / 2;
}

// Decimals such that the last printed digit is not finer than the spread.
static int decimals(const std::vector<double>& v) {
    double spread = *std::max_element(v.begin(), v.end()) - *std::min_element(v.begin(), v.end());
    if (spread <= 0)
        return 2;
    int d = -(int)std::floor(std::log10(spread));
    return std::max(0, d);
}

static void show(const char* what, const std::vector<double>& v) {
    int d = decimals(v);
    std::printf("  %-6s runs=%zu median=%.*f us min-max=%.*f-%.*f us\n", what, v.size(), d,
                median(v), d, *std::min_element(v.begin(), v.end()), d,
                *std::max_element(v.begin(), v.end()));
}

int main() {
    std::map<int, series> by_bits;
    std::string line;
    while (std::getline(std::cin, line)) {
        int idx, bits;
        double sign_per_s, verify_per_s;
        if (std::sscanf(line.c_str(), "+F2:%d:%d:%lf:%lf", &idx, &bits, &sign_per_s,
                        &verify_per_s) != 4)
            continue;
        by_bits[bits].sign_us.push_back(1e6 / sign_per_s);
        by_bits[bits].verify_us.push_back(1e6 / verify_per_s);
    }
    for (auto& [bits, s] : by_bits) {
        std::printf("RSA-%d\n", bits);
        show("sign", s.sign_us);
        show("verify", s.verify_us);
        std::printf("  sign/verify (median/median) = %.0f\n", median(s.sign_us) / median(s.verify_us));
    }
    if (by_bits.count(2048) == 0)
        return 0;
    const series& base = by_bits[2048];
    for (int bits : {3072, 4096}) {
        if (by_bits.count(bits) == 0)
            continue;
        const series& s = by_bits[bits];
        std::printf("%d/2048: verify %.1f, sign %.1f (median/median)\n", bits,
                    median(s.verify_us) / median(base.verify_us),
                    median(s.sign_us) / median(base.sign_us));
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra stats.cpp -o stats && grep '^+F2:' speed.txt | ./stats
# -> RSA-2048
# ->   sign   runs=5 median=473 us min-max=453-474 us
# ->   verify runs=5 median=13.8 us min-max=13.3-13.9 us
# ->   sign/verify (median/median) = 34
# -> RSA-3072
# ->   sign   runs=5 median=1442 us min-max=1398-1450 us
# ->   verify runs=5 median=30 us min-max=29-30 us
# ->   sign/verify (median/median) = 49
# -> RSA-4096
# ->   sign   runs=5 median=3284 us min-max=3175-3306 us
# ->   verify runs=5 median=52 us min-max=50-53 us
# ->   sign/verify (median/median) = 63
# -> 3072/2048: verify 2.2, sign 3.1 (median/median)
# -> 4096/2048: verify 3.8, sign 6.9 (median/median)
```

</details>

<div align="center">

| Khóa | Ký (µs) | Xác minh (µs) | Ký / xác minh |
|:---|---:|---:|---:|
| RSA-2048 | 473 (453-474) | 13.8 (13.3-13.9) | 34 |
| RSA-3072 | 1442 (1398-1450) | 30 (29-30) | 49 |
| RSA-4096 | 3284 (3175-3306) | 52 (50-53) | 63 |

</div>

Bảng ghi median của 5 lần chạy, trong ngoặc là min-max. Phép đo có các điều kiện sau, đọc từ `apps/speed.c`:

- Khóa là khóa thử có sẵn trong mã nguồn, đọc vào như một private key đầy đủ ([speed.c L2354-L2369](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/speed.c#L2354-L2369)). Vì khóa có $p$, $q$ và các số của CRT, phép ký đi đường CRT ([rsa_ossl.c L317-L323](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L317-L323)).
- Phép ký là `EVP_PKEY_sign` trên 36 byte ngẫu nhiên, với padding PKCS#1 v1.5 kiểu 1 nhưng không có hash ([speed.c L2330-L2331](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/speed.c#L2330-L2331)). Phép xác minh là `EVP_PKEY_verify` trên cùng 36 byte, gồm phép mũ công khai, kiểm padding và `memcmp` ([speed.c L2392-L2401](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/speed.c#L2392-L2401), [rsa_sig.c L826-L839](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/signature/rsa_sig.c#L826-L839)). Số đo vì vậy không gồm thời gian băm dữ liệu.
- Mỗi lần ký đều có blinding ([rsa_ossl.c L300-L315](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L300-L315), xem [private-key.md](../private-key/private-key.md) mục 8). Montgomery context của $n$, $p$ và $q$ chỉ dựng một lần rồi dùng lại ([rsa_ossl.c L979-L983](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L979-L983)).
- Đồng hồ là thời gian CPU ở user mode, không phải thời gian thực: `usertime = 1` ([speed.c L102](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/speed.c#L102)), và `app_tminterval` đọc `tms_utime` của `times()` ([apps.c L2748-L2769](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/lib/apps.c#L2748-L2769)).

### 14.2. Đường code của phép mũ

OpenSSL có nhiều bản cài phép lũy thừa modulo, và chọn bản nào tùy vào CPU. Script dưới đây in các cờ CPU mà các nhánh chọn bản cài kiểm tra, cùng mã máy của hàm `rsaz_avx2_eligible()` trong thư viện đã cài.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows the facts that decide which modular exponentiation code OpenSSL 3.0.2
# runs for RSA on an x86_64 CPU: the library build, the CPU flags, and the
# installed rsaz_avx2_eligible() function. Run: bash path.sh
dpkg-query -W -f '${Package} ${Version}\n' libssl3
for f in avx2 bmi2 adx avx512f avx512ifma; do
    if grep -q -w "$f" /proc/cpuinfo; then
        echo "cpu flag $f: yes"
    else
        echo "cpu flag $f: no"
    fi
done
# rsaz_avx2_eligible() loads the second capability word (OPENSSL_ia32cap_P+8)
# and returns its AVX2 bit (64+5) unless BMI2 (64+8) and ADX (64+19) are both
# set: 1<<8 | 1<<19 = 0x80100.
objdump -d --no-show-raw-insn /lib/x86_64-linux-gnu/libcrypto.so.3 |
    grep -m1 -B1 -A7 'mov    \$0x80100,%ecx' | sed 's/ *#.*//; s/ *$//'
```

</details>

<details>
<summary>Output</summary>

```bash
bash path.sh
# -> libssl3 3.0.2-0ubuntu1.31
# -> cpu flag avx2: yes
# -> cpu flag bmi2: yes
# -> cpu flag adx: yes
# -> cpu flag avx512f: no
# -> cpu flag avx512ifma: no
# ->   2b1f00:	mov    0x1925b2(%rip),%eax
# ->   2b1f06:	mov    $0x80100,%ecx
# ->   2b1f0b:	mov    $0x0,%edx
# ->   2b1f10:	and    %eax,%ecx
# ->   2b1f12:	cmp    $0x80100,%ecx
# ->   2b1f18:	cmove  %edx,%eax
# ->   2b1f1b:	and    $0x20,%eax
# ->   2b1f1e:	shr    $0x5,%eax
# ->   2b1f21:	repz ret
```

</details>

- CPU có AVX2, BMI2 và ADX, nhưng không có AVX-512.
- Đoạn mã máy khớp từng lệnh với `rsaz_avx2_eligible` trong [rsaz-avx2.pl L1766-L1780](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/asm/rsaz-avx2.pl#L1766-L1780). Hàm nạp word thứ hai của `OPENSSL_ia32cap_P`. Nếu cả hai bit trong `0x80100` đều bật thì kết quả về 0 (`cmove %edx,%eax` với `%edx = 0`), còn không thì hàm trả bit `0x20`. Theo [man page OPENSSL_ia32cap của 3.0](https://docs.openssl.org/3.0/man3/OPENSSL_ia32cap/), trong word này bit 5 là AVX2, bit 8 là BMI2 và bit 19 là ADCX/ADOX. CPU có cả BMI2 lẫn ADX, nên hàm trả 0.
- Nhánh RSAZ AVX2 cho modulus 1024 bit đòi `rsaz_avx2_eligible()` trả 1 ([bn_exp.c L657-L681](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L657-L681)). Vì vậy hai nửa CRT của RSA-2048 không đi nhánh này. Không có AVX-512 IFMA thì hai nửa CRT là hai lời gọi `BN_mod_exp_mont_consttime` nối tiếp nhau ([bn_exp.c L1459-L1462](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L1459-L1462)).
- Cả ba cỡ khóa vì vậy đi cùng một đường: phép mũ hằng thời gian (constant-time) với cửa sổ (window) cố định 5 bit ([bn_exp.c L695-L701](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L695-L701)), mỗi cửa sổ một lời gọi `bn_power5` ([bn_exp.c L1001-L1006](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L1001-L1006)). Hàm assembly `bn_mul_mont` tự chọn bản dùng lệnh MULX, ADCX và ADOX khi các bit BMI2 và ADX bật ([x86_64-mont.pl L380-L382](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/asm/x86_64-mont.pl#L380-L382)).

### 14.3. Mô hình số phép nhân

Mô hình dưới đây đếm số phép nhân Montgomery mà đường code ở mục 14.2 thực hiện. Đơn vị là một phép nhân Montgomery trên số $b$ bit, với $b$ là độ dài bit của $n$. Một phép nhân như vậy tốn khoảng $(b/64)^{2}$ phép nhân word. Vì vậy một phép trên số $b/2$ bit, gọi là phép cỡ nửa (`half` trong output), tính là 0.25 đơn vị. Phép bình phương tính như phép nhân. Một phép rút gọn Montgomery (Montgomery reduction) đứng riêng tính là nửa đơn vị, theo [HAC](https://cacr.uwaterloo.ca/hac/about/chap14.pdf) Note 14.34 và 14.38: rút gọn tốn $w(w+1)$ phép nhân word, còn nhân Montgomery tốn $2w(w+1)$, với $w = b/64$ là số word.

Phép xác minh gọi `BN_mod_exp_mont(s, e, n)` ([bn_exp.c L294-L467](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L294-L467)) và tốn 19.5 đơn vị ở mọi cỡ khóa:

- Với số mũ 17 bit, cửa sổ chỉ rộng 1 bit ([bn_local.h L297-L302](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_local.h#L297-L302)), nên không có bảng tính trước.
- 1 phép đưa $s$ vào dạng Montgomery ([bn_exp.c L357-L358](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L357-L358)).
- Vòng lặp tốn 16 bình phương và 2 phép nhân ([bn_exp.c L394-L441](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L394-L441)). Thuật toán ở mục 4.1 chỉ cần 1 phép nhân. Ở đây biến `start` bỏ qua phép bình phương đầu nhưng không bỏ phép nhân, nên bit 1 đầu tiên tốn một phép nhân "1" với cơ số.
- 1 phép rút gọn cuối, nửa đơn vị ([bn_exp.c L458](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L458)).

Ký gọi `rsa_ossl_private_encrypt` ([rsa_ossl.c L241-L371](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L241-L371)) và gồm ba phần:

- **Blinding**, trung bình 4.61 đơn vị, là tổng ba phần `update`, `convert` và `invert` của Output. Cặp số blinding là $A = r^{e} \bmod n$ và $A_i = r^{-1} \bmod n$, với $r$ ngẫu nhiên. `update` làm mới cặp này trước mỗi lần ký ([bn_blind.c L93-L127](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L93-L127)): 31 trên 32 lần, nó bình phương cả hai số, tốn 2 phép. Lần thứ 32, nó tạo cặp mới bằng một phép mũ $r^{e}$, 19.5 đơn vị như phép xác minh, cộng 2 phép đưa $A$ và $A_i$ vào dạng Montgomery ([bn_blind.c L290-L302](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L290-L302)), tức 21.5 đơn vị. Trung bình là $(31 \cdot 2 + 21.5)/32 = 2.61$, chưa tính phép nghịch đảo modulo lúc tạo cặp. `convert` là 1 phép nhân thông điệp với $A$ trong `BN_BLINDING_convert_ex` ([rsa_ossl.c L209](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L209), [bn_blind.c L154-L157](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L154-L157)). `invert` là 1 phép nhân kết quả với $A_i$ trong `BN_BLINDING_invert_ex` ([rsa_ossl.c L237](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L237), [bn_blind.c L194](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_blind.c#L194)), không phải phép nghịch đảo.
- **Hai nửa CRT**, mỗi nửa là một `BN_mod_exp_mont_consttime` theo modulo $p$ hay $q$. Số bit được duyệt là `p->top * 64`, tức đủ độ dài của $p$ dù $d_P$ ngắn hơn ([bn_exp.c L621](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L621)), để không lộ độ dài thật của số mũ. Mỗi nửa gồm 1 phép đưa vào dạng Montgomery, bảng $a^{2}, a^{3}, \ldots, a^{31}$ tốn 15 bình phương và 15 phép nhân ([bn_exp.c L939-L971](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L939-L971)), các cửa sổ 5 bit và 1 phép rút gọn cuối. Mỗi cửa sổ là 5 bình phương và 1 phép nhân với phần tử bảng, kể cả khi cửa sổ toàn bit 0. Đây là phép mũ k-ary cửa sổ cố định ([HAC](https://cacr.uwaterloo.ca/hac/about/chap14.pdf) Algorithm 14.82), không phải cửa sổ trượt (Algorithm 14.85).
- **Kiểm lỗi sau CRT**: OpenSSL tính lại $r_0^{e} \bmod n$ rồi so với đầu vào. Lệch thì nó tính lại chữ ký bằng $d$, không qua CRT ([rsa_ossl.c L913-L960](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L913-L960)). Mỗi lần ký vì vậy chứa một lần xác minh, 19.5 đơn vị.

Chương trình dưới đây cộng các phần trên cho từng cỡ khóa, rồi đặt tỉ lệ dự đoán cạnh tỉ lệ đo ở mục 14.1, đọc từ file `speed.txt`.

<details>
<summary>Code</summary>

```cpp
// Expected number of Montgomery multiplications in one RSA verify and one RSA
// sign of OpenSSL 3.0.2 on an x86_64 CPU with BMI2 and ADX but without
// AVX512-IFMA, next to the ratios measured by "openssl speed".
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra model.cpp -o model && ./model speed.txt
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <vector>

// Costs in Montgomery multiplications at the size of their own modulus.
// A squaring counts as a multiplication. A Montgomery reduction alone, or a
// plain product without reduction, counts as half of one.
const double redc = 0.5;
const double plain_mul = 0.5;

struct tally {
    int sqr = 0;
    int mul = 0;
    double total() const { return sqr + mul; }
};

// bn_exp.c BN_window_bits_for_exponent_size (bn_local.h).
static int window_bits(int b) {
    if (b > 671) return 6;
    if (b > 239) return 5;
    if (b > 79) return 4;
    if (b > 23) return 3;
    return 1;
}

// Main loop of BN_mod_exp_mont (bn_exp.c), table precomputation included.
static tally mont_loop(unsigned long p) {
    int bits = 0;
    while ((p >> bits) != 0) bits++;
    int window = window_bits(bits);
    tally t;
    if (window > 1) {
        t.sqr += 1;
        t.mul += (1 << (window - 1)) - 1;
    }
    bool start = true;
    int wstart = bits - 1;
    for (;;) {
        if (((p >> wstart) & 1) == 0) {
            if (!start) t.sqr++;
            if (wstart == 0) break;
            wstart--;
            continue;
        }
        int wend = 0;
        for (int i = 1; i < window; i++) {
            if (wstart - i < 0) break;
            if ((p >> (wstart - i)) & 1) wend = i;
        }
        if (!start) t.sqr += wend + 1;
        t.mul++;
        wstart -= wend + 1;
        start = false;
        if (wstart < 0) break;
    }
    return t;
}

// Table of BN_mod_exp_mont_consttime with window 5 (OPENSSL_BN_ASM_MONT5).
static tally table5() {
    tally t;
    t.sqr++;                                     // a^2
    for (int i = 4; i < 32; i *= 2) t.sqr++;     // a^4, a^8, a^16
    int i = 3;
    for (; i < 8; i += 2) {
        t.mul++;
        for (int j = 2 * i; j < 32; j *= 2) t.sqr++;
    }
    for (; i < 16; i += 2) {
        t.mul++;
        t.sqr++;
    }
    for (; i < 32; i += 2) t.mul++;
    return t;
}

struct result {
    double verify;
    double sign;
};

static result model(int bits, bool print) {
    const unsigned long e = 65537;
    int h = bits / 2;
    double q = (double)h / bits * (double)h / bits;    // half-size cost in full-size units

    // Verify: BN_mod_exp_mont(s, e, n). r = R mod n costs nothing because the
    // top bit of n is set; the base costs one conversion into Montgomery form.
    tally v = mont_loop(e);
    double verify = 1 + v.total() + redc;

    // Blinding: 31 of 32 calls square A and Ai; every 32nd call recreates
    // them with r^e (one public exponentiation) and two conversions. The
    // modular inverse of the recreation is not counted.
    double update = (31.0 * 2 + 1.0 * (verify + 2)) / 32;
    double blind = update + 1 + 1;

    // One CRT half: BN_mod_exp_mont_consttime with window 5 on the
    // p->top * 64 = h bits of dP.
    tally tb = table5();
    int window0 = (h - 1) % 5 + 1;
    int windows = (h - window0) / 5;
    double half_exp = 1 + tb.total() + windows * 6 + redc;
    double reduce = 2 * (redc + 1);              // I mod q and I mod p
    double recombine = 1 + 1 + plain_mul;        // to_mont, * iqmp, * q
    double crt_half_units = 2 * half_exp + reduce + recombine;
    double crt = crt_half_units * q;
    double fault_check = verify;                 // BN_mod_exp_mont(r0, e, n)
    double sign = blind + crt + fault_check;

    if (print) {
        std::printf("RSA-%d (primes %d bits, half-size op = %.2f full-size op)\n", bits, h, q);
        std::printf("  verify: to_mont 1 + loop %d sqr + %d mul + from_mont %.1f = %.1f\n",
                    v.sqr, v.mul, redc, verify);
        std::printf("  sign blinding: update %.2f + convert 1 + invert 1 = %.2f\n", update,
                    blind);
        std::printf("  sign one CRT exp: to_mont 1 + table %d sqr + %d mul + %d windows x"
                    " (5 sqr + 1 mul) + from_mont %.1f = %.1f half\n",
                    tb.sqr, tb.mul, windows, redc, half_exp);
        std::printf("  sign CRT: 2 x %.1f + reduce %.1f + recombine %.1f = %.1f half = %.1f\n",
                    half_exp, reduce, recombine, crt_half_units, crt);
        std::printf("  sign fault check (public exp of the result) = %.1f\n", fault_check);
        std::printf("  sign total = %.1f, sign/verify = %.1f\n", sign, sign / verify);
    }
    return {verify, sign};
}

static double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    size_t n = v.size();
    if (n % 2 == 1) return v[n / 2];
    return (v[n / 2 - 1] + v[n / 2]) / 2;
}

int main(int argc, char** argv) {
    std::map<int, std::vector<double>> sign_us, verify_us;
    if (argc == 2) {
        std::ifstream in(argv[1]);
        std::string line;
        while (std::getline(in, line)) {
            int idx, bits;
            double s, v;
            if (std::sscanf(line.c_str(), "+F2:%d:%d:%lf:%lf", &idx, &bits, &s, &v) != 4)
                continue;
            sign_us[bits].push_back(1e6 / s);
            verify_us[bits].push_back(1e6 / v);
        }
    }
    std::map<int, result> r;
    for (int bits : {2048, 3072, 4096}) r[bits] = model(bits, true);

    std::printf("sign/verify          model   measured (median/median)\n");
    for (int bits : {2048, 3072, 4096}) {
        double meas = 0;
        if (!sign_us[bits].empty()) meas = median(sign_us[bits]) / median(verify_us[bits]);
        std::printf("  RSA-%d          %5.1f   %3.0f\n", bits, r[bits].sign / r[bits].verify, meas);
    }
    // A full-size operation costs (bits/64)^2 word multiplications.
    std::printf("size ratio           model   measured (median/median)\n");
    for (int bits : {3072, 4096}) {
        double unit = (bits / 64.0) * (bits / 64.0) / ((2048 / 64.0) * (2048 / 64.0));
        double mv = 0, ms = 0;
        if (!sign_us[bits].empty() && !sign_us[2048].empty()) {
            mv = median(verify_us[bits]) / median(verify_us[2048]);
            ms = median(sign_us[bits]) / median(sign_us[2048]);
        }
        std::printf("  verify %d/2048     %5.2f   %4.1f\n", bits, unit * r[bits].verify / r[2048].verify, mv);
        std::printf("  sign   %d/2048     %5.2f   %4.1f\n", bits, unit * r[bits].sign / r[2048].sign, ms);
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra model.cpp -o model && ./model speed.txt
# -> RSA-2048 (primes 1024 bits, half-size op = 0.25 full-size op)
# ->   verify: to_mont 1 + loop 16 sqr + 2 mul + from_mont 0.5 = 19.5
# ->   sign blinding: update 2.61 + convert 1 + invert 1 = 4.61
# ->   sign one CRT exp: to_mont 1 + table 15 sqr + 15 mul + 204 windows x (5 sqr + 1 mul) + from_mont 0.5 = 1255.5 half
# ->   sign CRT: 2 x 1255.5 + reduce 3.0 + recombine 2.5 = 2516.5 half = 629.1
# ->   sign fault check (public exp of the result) = 19.5
# ->   sign total = 653.2, sign/verify = 33.5
# -> RSA-3072 (primes 1536 bits, half-size op = 0.25 full-size op)
# ->   verify: to_mont 1 + loop 16 sqr + 2 mul + from_mont 0.5 = 19.5
# ->   sign blinding: update 2.61 + convert 1 + invert 1 = 4.61
# ->   sign one CRT exp: to_mont 1 + table 15 sqr + 15 mul + 307 windows x (5 sqr + 1 mul) + from_mont 0.5 = 1873.5 half
# ->   sign CRT: 2 x 1873.5 + reduce 3.0 + recombine 2.5 = 3752.5 half = 938.1
# ->   sign fault check (public exp of the result) = 19.5
# ->   sign total = 962.2, sign/verify = 49.3
# -> RSA-4096 (primes 2048 bits, half-size op = 0.25 full-size op)
# ->   verify: to_mont 1 + loop 16 sqr + 2 mul + from_mont 0.5 = 19.5
# ->   sign blinding: update 2.61 + convert 1 + invert 1 = 4.61
# ->   sign one CRT exp: to_mont 1 + table 15 sqr + 15 mul + 409 windows x (5 sqr + 1 mul) + from_mont 0.5 = 2485.5 half
# ->   sign CRT: 2 x 2485.5 + reduce 3.0 + recombine 2.5 = 4976.5 half = 1244.1
# ->   sign fault check (public exp of the result) = 19.5
# ->   sign total = 1268.2, sign/verify = 65.0
# -> sign/verify          model   measured (median/median)
# ->   RSA-2048           33.5    34
# ->   RSA-3072           49.3    49
# ->   RSA-4096           65.0    63
# -> size ratio           model   measured (median/median)
# ->   verify 3072/2048      2.25    2.2
# ->   sign   3072/2048      3.31    3.1
# ->   verify 4096/2048      4.00    3.8
# ->   sign   4096/2048      7.77    6.9
```

</details>

- Cửa sổ đầu dài `(bits - 1) % 5 + 1` bit ([bn_exp.c L982-L986](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/bn_exp.c#L982-L986)), tức 4, 1 và 3 bit với $p$ dài 1024, 1536 và 2048 bit. Phần còn lại chia đều thành 204, 307 và 409 cửa sổ 5 bit.
- Dòng `sign CRT` ghép hai nửa: $2 \cdot 1255.5$ phép cỡ nửa, cộng 3 cho phép lấy dư đầu vào theo $p$ và $q$, cộng 2.5 cho phép ghép kết quả ([rsa_ossl.c L670-L725](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L670-L725)). Tổng 2516.5 phép cỡ nửa, bằng 629.1 đơn vị.
- Tỉ lệ ký/xác minh của mô hình là 33.5, 49.3 và 65.0. Số đo là 34, 49 và 63. Làm tròn tới số nguyên thì hai cỡ đầu khớp, còn RSA-4096 đo được thấp hơn mô hình.
- Tỉ lệ theo cỡ khóa lệch nhiều hơn. Mô hình cho xác minh 4096/2048 là 4.00 và ký là 7.77, đo được 3.8 và 6.9. Mục 14.4 tìm nguyên nhân.
- So với cách đếm ở mục 4.1, đường code thật rẻ hơn ở phần ký. Mục 4.1 đếm 3037 và 3052 phép cho hai nửa CRT của khóa 4096 bit bằng thuật toán nhị phân. Cửa sổ 5 bit chỉ cần 2485.5 phép cỡ nửa cho mỗi nửa, vì mỗi 5 bit chỉ có một phép nhân.

### 14.4. Giá của từng phép

Chương trình dưới đây đo riêng từng phần trên cùng P-core: một phép nhân và một phép bình phương Montgomery theo modulo $n$ và $p$, phép mũ công khai, một nửa CRT, và cả `EVP_PKEY_verify` lẫn `EVP_PKEY_sign`. Khóa là khóa RSA mới sinh, với $e = 65537$ và hai số nguyên tố cùng độ dài. Mỗi giá trị là kết quả của 5 lần chạy. Trong mỗi lần chạy, các phép của cả ba cỡ khóa được đo xen kẽ, nên xung nhịp trôi thì mọi cỡ khóa chịu như nhau.

<details>
<summary>Code</summary>

```cpp
// Times the building blocks of RSA verify and sign in OpenSSL 3.0.2: one
// Montgomery multiplication and squaring modulo n and modulo p, the public
// exponentiation BN_mod_exp_mont(a, 65537, n), one CRT half
// BN_mod_exp_mont_consttime(a, dP, p), and the whole EVP_PKEY_verify and
// EVP_PKEY_sign of 36 bytes with PKCS#1 v1.5 padding and no hash, as
// "openssl speed" does. 5 runs; in each run every operation of every key size
// is timed for at least 0.2 s, so slow drifts of the clock frequency hit all
// sizes alike. Build and run on one P-core:
//   g++ -std=c++17 -O2 -Wall -Wextra timing.cpp -o timing -lcrypto && taskset -c 2 ./timing
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <vector>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>

using clk = std::chrono::steady_clock;

enum { mul_n, sqr_n, mul_p, sqr_p, pub, half, ver, sgn, n_ops };
const char* op_name[n_ops] = {"mont mul mod n", "mont sqr mod n", "mont mul mod p",
                              "mont sqr mod p", "BN_mod_exp_mont(a, e, n)",
                              "consttime exp(a, dP, p)", "EVP_PKEY_verify", "EVP_PKEY_sign"};

struct key_state {
    int k;
    EVP_PKEY* pkey;
    BIGNUM *n = nullptr, *e = nullptr, *p = nullptr, *dp = nullptr;
    BIGNUM *a, *b, *ah, *bh, *r;
    BN_MONT_CTX *mn, *mp;
    EVP_PKEY_CTX *sctx, *vctx;
    unsigned char msg[36], sig[512];
    size_t siglen = sizeof sig;
    int ok;
    std::vector<double> us[n_ops];
};

// Microseconds per call: doubles the batch until one batch takes 0.2 s.
static double one_run(const std::function<void()>& op) {
    for (long cnt = 16;; cnt *= 2) {
        auto t0 = clk::now();
        for (long i = 0; i < cnt; i++) op();
        double s = std::chrono::duration<double>(clk::now() - t0).count();
        if (s >= 0.2) return s * 1e6 / cnt;
    }
}

static double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

// Decimals such that the last printed digit is not finer than the spread.
static int decimals(const std::vector<double>& v) {
    double spread = *std::max_element(v.begin(), v.end()) - *std::min_element(v.begin(), v.end());
    if (spread <= 0) return 3;
    return std::max(0, -(int)std::floor(std::log10(spread)));
}

static void setup(key_state& s, BN_CTX* ctx) {
    s.pkey = EVP_RSA_gen(s.k);
    EVP_PKEY_get_bn_param(s.pkey, OSSL_PKEY_PARAM_RSA_N, &s.n);
    EVP_PKEY_get_bn_param(s.pkey, OSSL_PKEY_PARAM_RSA_E, &s.e);
    EVP_PKEY_get_bn_param(s.pkey, OSSL_PKEY_PARAM_RSA_FACTOR1, &s.p);
    EVP_PKEY_get_bn_param(s.pkey, OSSL_PKEY_PARAM_RSA_EXPONENT1, &s.dp);
    s.mn = BN_MONT_CTX_new();
    s.mp = BN_MONT_CTX_new();
    BN_MONT_CTX_set(s.mn, s.n, ctx);
    BN_MONT_CTX_set(s.mp, s.p, ctx);
    s.a = BN_new();
    s.b = BN_new();
    s.ah = BN_new();
    s.bh = BN_new();
    s.r = BN_new();
    BN_rand_range(s.a, s.n);
    BN_rand_range(s.b, s.n);
    BN_rand_range(s.ah, s.p);
    BN_rand_range(s.bh, s.p);
    RAND_bytes(s.msg, sizeof s.msg);
    s.sctx = EVP_PKEY_CTX_new(s.pkey, nullptr);
    s.vctx = EVP_PKEY_CTX_new(s.pkey, nullptr);
    EVP_PKEY_sign_init(s.sctx);
    EVP_PKEY_verify_init(s.vctx);
    EVP_PKEY_sign(s.sctx, s.sig, &s.siglen, s.msg, sizeof s.msg);
    s.ok = EVP_PKEY_verify(s.vctx, s.sig, s.siglen, s.msg, sizeof s.msg);
}

static void run_once(key_state& s, BN_CTX* ctx) {
    s.us[mul_n].push_back(one_run([&] { BN_mod_mul_montgomery(s.r, s.a, s.b, s.mn, ctx); }));
    s.us[sqr_n].push_back(one_run([&] { BN_mod_mul_montgomery(s.r, s.a, s.a, s.mn, ctx); }));
    s.us[mul_p].push_back(one_run([&] { BN_mod_mul_montgomery(s.r, s.ah, s.bh, s.mp, ctx); }));
    s.us[sqr_p].push_back(one_run([&] { BN_mod_mul_montgomery(s.r, s.ah, s.ah, s.mp, ctx); }));
    s.us[pub].push_back(one_run([&] { BN_mod_exp_mont(s.r, s.a, s.e, s.n, ctx, s.mn); }));
    s.us[half].push_back(
        one_run([&] { BN_mod_exp_mont_consttime(s.r, s.ah, s.dp, s.p, ctx, s.mp); }));
    s.us[ver].push_back(one_run([&] {
        EVP_PKEY_verify(s.vctx, s.sig, s.siglen, s.msg, sizeof s.msg);
    }));
    s.us[sgn].push_back(one_run([&] {
        size_t len = sizeof s.sig;
        EVP_PKEY_sign(s.sctx, s.sig, &len, s.msg, sizeof s.msg);
    }));
}

int main() {
    BN_CTX* ctx = BN_CTX_new();
    std::vector<key_state> keys(3);
    keys[0].k = 2048;
    keys[1].k = 3072;
    keys[2].k = 4096;
    for (auto& s : keys) setup(s, ctx);
    for (int run = 0; run < 5; run++)
        for (auto& s : keys) run_once(s, ctx);

    for (auto& s : keys) {
        std::printf("RSA-%d (n %d bits, p %d bits, verify of a fresh signature = %d), 5 runs\n",
                    s.k, BN_num_bits(s.n), BN_num_bits(s.p), s.ok);
        double m[n_ops];
        for (int i = 0; i < n_ops; i++) {
            const std::vector<double>& v = s.us[i];
            int d = decimals(v);
            m[i] = median(v);
            std::printf("  %-25s median %.*f us, min-max %.*f-%.*f us\n", op_name[i], d, m[i],
                        d, *std::min_element(v.begin(), v.end()), d,
                        *std::max_element(v.begin(), v.end()));
        }
        // Derived from the medians.
        std::printf("  mul n / mul p %.2f, sqr/mul mod n %.2f, sqr/mul mod p %.2f\n",
                    m[mul_n] / m[mul_p], m[sqr_n] / m[mul_n], m[sqr_p] / m[mul_p]);
        std::printf("  public exp from parts: 3.5 mul + 16 sqr = %.1f us (measured %.1f us)\n",
                    3.5 * m[mul_n] + 16 * m[sqr_n], m[pub]);
        std::printf("  verify minus public exp: %.2f us (%.0f%% of verify)\n", m[ver] - m[pub],
                    100 * (m[ver] - m[pub]) / m[ver]);
        double parts = 2 * m[half] + m[pub];
        std::printf("  sign minus (2 CRT exp + 1 public exp): %.0f us (%.1f%% of sign)\n",
                    m[sgn] - parts, 100 * (m[sgn] - parts) / m[sgn]);
        // Counts of BN_mod_exp_mont_consttime with window 5 on h-bit primes:
        // to_mont 1 + table 15 sqr + 15 mul + windows x (5 sqr + 1 mul) + 0.5.
        int h = s.k / 2;
        int windows = (h - ((h - 1) % 5 + 1)) / 5;
        double half_pred = (1 + 15 + windows + 0.5) * m[mul_p] + (15 + 5 * windows) * m[sqr_p];
        std::printf("  CRT exp from parts: %.1f mul + %d sqr = %.0f us (measured %.0f us)\n",
                    1 + 15 + windows + 0.5, 15 + 5 * windows, half_pred, m[half]);
    }
    for (int j = 1; j < 3; j++) {
        std::printf("%d/2048:", keys[j].k);
        for (int i : {mul_n, sqr_n, ver, sgn})
            std::printf(" %s %.2f%s", op_name[i], median(keys[j].us[i]) / median(keys[0].us[i]),
                        i == sgn ? "\n" : ",");
    }
    BN_CTX_free(ctx);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra timing.cpp -o timing -lcrypto && taskset -c 2 ./timing
# -> RSA-2048 (n 2048 bits, p 1024 bits, verify of a fresh signature = 1), 5 runs
# ->   mont mul mod n            median 0.83 us, min-max 0.80-0.83 us
# ->   mont sqr mod n            median 0.60 us, min-max 0.58-0.60 us
# ->   mont mul mod p            median 0.216 us, min-max 0.211-0.217 us
# ->   mont sqr mod p            median 0.166 us, min-max 0.160-0.167 us
# ->   BN_mod_exp_mont(a, e, n)  median 13.0 us, min-max 12.5-13.1 us
# ->   consttime exp(a, dP, p)   median 220 us, min-max 214-221 us
# ->   EVP_PKEY_verify           median 13.7 us, min-max 13.3-13.8 us
# ->   EVP_PKEY_sign             median 467 us, min-max 456-468 us
# ->   mul n / mul p 3.84, sqr/mul mod n 0.72, sqr/mul mod p 0.77
# ->   public exp from parts: 3.5 mul + 16 sqr = 12.5 us (measured 13.0 us)
# ->   verify minus public exp: 0.79 us (6% of verify)
# ->   sign minus (2 CRT exp + 1 public exp): 14 us (3.0% of sign)
# ->   CRT exp from parts: 220.5 mul + 1035 sqr = 219 us (measured 220 us)
# -> RSA-3072 (n 3072 bits, p 1536 bits, verify of a fresh signature = 1), 5 runs
# ->   mont mul mod n            median 1.85 us, min-max 1.80-1.86 us
# ->   mont sqr mod n            median 1.31 us, min-max 1.28-1.31 us
# ->   mont mul mod p            median 0.47 us, min-max 0.46-0.47 us
# ->   mont sqr mod p            median 0.34 us, min-max 0.34-0.35 us
# ->   BN_mod_exp_mont(a, e, n)  median 28.4 us, min-max 27.8-28.6 us
# ->   consttime exp(a, dP, p)   median 686 us, min-max 676-698 us
# ->   EVP_PKEY_verify           median 29.6 us, min-max 29.0-29.7 us
# ->   EVP_PKEY_sign             median 1428 us, min-max 1416-1432 us
# ->   mul n / mul p 3.98, sqr/mul mod n 0.71, sqr/mul mod p 0.74
# ->   public exp from parts: 3.5 mul + 16 sqr = 27.4 us (measured 28.4 us)
# ->   verify minus public exp: 1.16 us (4% of verify)
# ->   sign minus (2 CRT exp + 1 public exp): 28 us (1.9% of sign)
# ->   CRT exp from parts: 323.5 mul + 1550 sqr = 685 us (measured 686 us)
# -> RSA-4096 (n 4096 bits, p 2048 bits, verify of a fresh signature = 1), 5 runs
# ->   mont mul mod n            median 3.30 us, min-max 3.24-3.32 us
# ->   mont sqr mod n            median 2.29 us, min-max 2.26-2.31 us
# ->   mont mul mod p            median 0.83 us, min-max 0.82-0.83 us
# ->   mont sqr mod p            median 0.60 us, min-max 0.59-0.60 us
# ->   BN_mod_exp_mont(a, e, n)  median 50.1 us, min-max 49.7-50.5 us
# ->   consttime exp(a, dP, p)   median 1587 us, min-max 1568-1588 us
# ->   EVP_PKEY_verify           median 52 us, min-max 51-52 us
# ->   EVP_PKEY_sign             median 3267 us, min-max 3222-3352 us
# ->   mul n / mul p 3.98, sqr/mul mod n 0.69, sqr/mul mod p 0.72
# ->   public exp from parts: 3.5 mul + 16 sqr = 48.3 us (measured 50.1 us)
# ->   verify minus public exp: 1.41 us (3% of verify)
# ->   sign minus (2 CRT exp + 1 public exp): 44 us (1.3% of sign)
# ->   CRT exp from parts: 425.5 mul + 2060 sqr = 1583 us (measured 1587 us)
# -> 3072/2048: mont mul mod n 2.24, mont sqr mod n 2.18, EVP_PKEY_verify 2.15, EVP_PKEY_sign 3.06
# -> 4096/2048: mont mul mod n 3.99, mont sqr mod n 3.83, EVP_PKEY_verify 3.75, EVP_PKEY_sign 7.00
```

</details>

- Phép bình phương tốn 0.69-0.77 lần phép nhân (dòng `sqr/mul`). Theo HAC Note 14.17, phần tích của phép bình phương chỉ cần khoảng một nửa số phép nhân word, còn phần rút gọn thì giữ nguyên. `bn_mul_mont` nhận ra hai thừa số trùng nhau và chuyển sang bản bình phương `sqr8x` ([x86_64-mont.pl L108-L126](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/bn/asm/x86_64-mont.pl#L108-L126)).
- Dòng `CRT exp from parts` lấy số phép của mục 14.3 nhân với giá đo của mỗi phép, ra 219, 685 và 1583 µs. Số đo trực tiếp là 220, 686 và 1587 µs. Vậy số phép của mô hình, nhân với giá đo của từng phép, khớp số đo trực tiếp trong vòng 1% ở cả ba độ dài khóa.
- Dòng `public exp from parts` làm tương tự cho phép mũ công khai: 3.5 phép nhân và 16 bình phương ra 12.5, 27.4 và 48.3 µs, so với số đo 13.0, 28.4 và 50.1 µs.
- Phép nhân tăng gần đúng theo bình phương số word: `mul n / mul p` bằng 3.84, 3.98 và 3.98, gần $2^{2} = 4$. Phép bình phương tăng chậm hơn: dòng cuối cho bình phương 4096/2048 là 3.83, phép nhân là 3.99.
- Dòng `verify minus public exp` cho phần nằm ngoài phép mũ: 0.79, 1.16 và 1.41 µs, tức 6%, 4% và 3% thời gian xác minh. Phần này gồm provider, `BN_bin2bn`, cấp phát, kiểm padding và `memcmp`. Nó tăng chậm hơn nhiều so với $b^{2}$, nên kéo tỉ lệ xác minh 4096/2048 xuống 3.75.
- `EVP_PKEY_verify` của RSA-2048 tốn 13.7 µs và `EVP_PKEY_sign` tốn 467 µs. Hai số này gần 13.8 µs và 473 µs của `openssl speed`, dù khóa khác và đồng hồ khác: chương trình này đo thời gian thực bằng `std::chrono::steady_clock`.

Mô hình ở mục 14.3 cho tỉ lệ ký 4096/2048 là 7.77, còn dòng cuối của Output trên đo được 7.00. Phép ký gần như toàn phép bình phương mod $p$: với RSA-4096, mỗi nửa CRT có 2060 bình phương trong 2485.5 phép. Lệnh dưới đây tách 7.77 thành hai thừa số, rồi thay giá giả định của mỗi phép bằng giá đo của phép bình phương mod $p$.

<details>
<summary>Code</summary>

```bash
# Ratio 4096/2048 of the model's sign count, of a half-size squaring cost, and their product
LC_ALL=C awk -v count_2048=653.2 -v count_4096=1268.2 -v sqr_p_2048=0.166 -v sqr_p_4096=0.60 'BEGIN { c = count_4096 / count_2048; s = sqr_p_4096 / sqr_p_2048; printf "sign count 4096/2048: %.2f\nmodel (count x 4): %.2f\nmont sqr mod p 4096/2048: %.2f\ncount x sqr cost: %.2f (measured 7.00)\n", c, c * 4, s, c * s }'
```

</details>

<details>
<summary>Output</summary>

```bash
LC_ALL=C awk -v count_2048=653.2 -v count_4096=1268.2 -v sqr_p_2048=0.166 -v sqr_p_4096=0.60 'BEGIN { c = count_4096 / count_2048; s = sqr_p_4096 / sqr_p_2048; printf "sign count 4096/2048: %.2f\nmodel (count x 4): %.2f\nmont sqr mod p 4096/2048: %.2f\ncount x sqr cost: %.2f (measured 7.00)\n", c, c * 4, s, c * s }'
# -> sign count 4096/2048: 1.94
# -> model (count x 4): 7.77
# -> mont sqr mod p 4096/2048: 3.61
# -> count x sqr cost: 7.02 (measured 7.00)
```

</details>

- `sign count 4096/2048: 1.94` là $1268.2 / 653.2$, hai dòng `sign total` của mô hình. Khóa dài gấp đôi thì số phép gần gấp đôi: số mũ của mỗi nửa CRT dài gấp đôi, còn blinding và phép kiểm lỗi sau CRT giữ nguyên.
- `model (count x 4): 7.77` nhân thêm 4, vì mô hình cho mỗi phép của RSA-4096 đắt gấp $2^{2} = 4$ lần phép của RSA-2048.
- `mont sqr mod p 4096/2048: 3.61` là $0.60 / 0.166$, giá đo của một phép bình phương mod $p$ khi $p$ dài từ 1024 lên 2048 bit. Phép này chỉ đắt thêm 3.61 lần, không phải 4.
- `count x sqr cost: 7.02` thay 4 bằng 3.61 và ra gần đúng tỉ lệ đo 7.00. Khoảng cách từ 7.77 xuống 7.00 vì vậy chủ yếu đến từ phép bình phương cỡ nửa, không phải từ phép bình phương mod $n$.
- Tính kỹ hơn, phép nhân mod $p$ chiếm khoảng một phần sáu số phép và tăng 3.84 lần, nên riêng phép mũ CRT tăng $1587 / 220 = 7.21$ lần. Phép kiểm lỗi sau CRT (13.0 lên 50.1 µs) và phần còn lại của phép ký (14 lên 44 µs) tăng chậm hơn, kéo cả phép ký xuống 7.00.

### 14.5. Chi phí so với độ mạnh

Đổi từ RSA-2048 sang RSA-4096 làm phép xác minh chậm đi 3.8 lần và ký chậm đi 6.9 lần (mục 14.1). Theo công thức của NIST ở mục 11.3, độ mạnh tăng 39.61 bit, tức số phép tính để phân tích $n$ tăng khoảng $2^{39.61}$ lần.

> **Chi phí của người dùng tăng theo đa thức của $b$, chi phí phân tích tăng nhanh hơn mọi đa thức.** Phép xác minh tăng cỡ $b^{2}$ vì $e$ cố định, và đo được 3.8 lần khi $b$ gấp đôi. Ký tăng cỡ $b^{3}$ theo mô hình vì số mũ cũng dài ra, và đo được 6.9 lần. Bên xác minh trả 52 µs thay vì 13.8 µs cho mỗi lần xác minh, còn bên ký trả 3284 µs thay vì 473 µs.

## 15. Kích thước khóa và tương lai

Ở cùng độ mạnh 128 bit, RSA cần SPKI và chữ ký lớn hơn đường cong elliptic nhiều lần. SPKI của RSA-3072 dài 422 byte và chữ ký dài 384 byte, còn ECDSA P-256 chỉ cần 91 byte và khoảng 70 byte. Khóa RSA từ 2048 bit vẫn đạt mức tối thiểu của NIST hiện nay. Nhưng NIST IR 8547 đã đặt lịch bỏ RSA vì máy tính lượng tử, bất kể độ dài khóa: "Deprecated after 2030", "Disallowed after 2035".

### 15.1. Kích thước khóa và chữ ký

Chương trình dưới đây sinh khóa RSA-2048, RSA-3072, RSA-4096, ECDSA P-256 và Ed25519. Nó in kích thước SPKI DER và kích thước một chữ ký của mỗi khóa. Sau đó nó ký 10000 thông điệp khác nhau bằng P-256 và đếm độ dài các chữ ký.

<details>
<summary>Code</summary>

```cpp
// Generate RSA-2048/3072/4096 (PKCS#1 v1.5, SHA-256), ECDSA P-256 (SHA-256)
// and Ed25519 keys, print the SPKI DER size and the size of one signature,
// then sign 10000 different messages with P-256 and count the DER signature
// lengths and the INTEGER content lengths of r and s. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra key_sizes.cpp -o key_sizes -lcrypto && ./key_sizes
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <cstdio>
#include <cstring>
#include <map>
#include <utility>

static size_t sign(EVP_PKEY *key, const EVP_MD *md, const unsigned char *msg,
                   size_t msg_len, unsigned char *sig, size_t sig_cap)
{
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    size_t sig_len = sig_cap;
    if (EVP_DigestSignInit(ctx, nullptr, md, nullptr, key) != 1
        || EVP_DigestSign(ctx, sig, &sig_len, msg, msg_len) != 1)
        sig_len = 0;
    EVP_MD_CTX_free(ctx);
    return sig_len;
}

static void show(const char *name, EVP_PKEY *key, const EVP_MD *md)
{
    const unsigned char msg[] = "public key size table";
    unsigned char sig[1024];
    size_t sig_len = sign(key, md, msg, sizeof(msg) - 1, sig, sizeof(sig));
    std::printf("%-10s bits %4d spki_der_bytes %3d signature_bytes %3zu\n", name,
                EVP_PKEY_get_bits(key), i2d_PUBKEY(key, nullptr), sig_len);
}

// Content length of the DER INTEGER that encodes a non-negative BIGNUM:
// its byte length, plus one 00 byte when the top bit of the first byte is set.
static int int_content_len(const BIGNUM *v)
{
    int len = BN_num_bytes(v);
    return BN_num_bits(v) % 8 == 0 ? len + 1 : len;
}

int main()
{
    EVP_PKEY *rsa2048 = EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", (size_t)2048);
    EVP_PKEY *rsa3072 = EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", (size_t)3072);
    EVP_PKEY *rsa4096 = EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", (size_t)4096);
    EVP_PKEY *p256 = EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256");
    EVP_PKEY *ed25519 = EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519");

    show("RSA-2048", rsa2048, EVP_sha256());
    show("RSA-3072", rsa3072, EVP_sha256());
    show("RSA-4096", rsa4096, EVP_sha256());
    show("P-256", p256, EVP_sha256());
    show("Ed25519", ed25519, nullptr);

    const int runs = 10000;
    std::map<size_t, int> by_der_len;
    std::map<std::pair<int, int>, int> by_rs_len;
    for (int i = 0; i < runs; i++) {
        unsigned char msg[32];
        std::snprintf(reinterpret_cast<char *>(msg), sizeof(msg), "message %d", i);
        unsigned char sig[80];
        size_t sig_len = sign(p256, EVP_sha256(), msg, std::strlen(reinterpret_cast<char *>(msg)),
                              sig, sizeof(sig));
        by_der_len[sig_len]++;
        const unsigned char *p = sig;
        ECDSA_SIG *es = d2i_ECDSA_SIG(nullptr, &p, (long)sig_len);
        by_rs_len[{int_content_len(ECDSA_SIG_get0_r(es)), int_content_len(ECDSA_SIG_get0_s(es))}]++;
        ECDSA_SIG_free(es);
    }
    std::printf("p256_signatures %d\n", runs);
    for (const auto &[len, count] : by_der_len)
        std::printf("  der_len %zu count %d\n", len, count);
    for (const auto &[rs, count] : by_rs_len)
        std::printf("  r_int_len %d s_int_len %d der_len %d count %d\n", rs.first, rs.second,
                    2 + 2 + rs.first + 2 + rs.second, count);

    EVP_PKEY_free(rsa2048);
    EVP_PKEY_free(rsa3072);
    EVP_PKEY_free(rsa4096);
    EVP_PKEY_free(p256);
    EVP_PKEY_free(ed25519);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra key_sizes.cpp -o key_sizes -lcrypto && ./key_sizes
# -> RSA-2048   bits 2048 spki_der_bytes 294 signature_bytes 256
# -> RSA-3072   bits 3072 spki_der_bytes 422 signature_bytes 384
# -> RSA-4096   bits 4096 spki_der_bytes 550 signature_bytes 512
# -> P-256      bits  256 spki_der_bytes  91 signature_bytes  71
# -> Ed25519    bits  256 spki_der_bytes  44 signature_bytes  64
# -> p256_signatures 10000
# ->   der_len 69 count 17
# ->   der_len 70 count 2461
# ->   der_len 71 count 5039
# ->   der_len 72 count 2483
# ->   r_int_len 31 s_int_len 32 der_len 69 count 7
# ->   r_int_len 31 s_int_len 33 der_len 70 count 8
# ->   r_int_len 32 s_int_len 31 der_len 69 count 10
# ->   r_int_len 32 s_int_len 32 der_len 70 count 2447
# ->   r_int_len 32 s_int_len 33 der_len 71 count 2542
# ->   r_int_len 33 s_int_len 31 der_len 70 count 6
# ->   r_int_len 33 s_int_len 32 der_len 71 count 2497
# ->   r_int_len 33 s_int_len 33 der_len 72 count 2483
```

</details>

- Chữ ký RSA dài đúng $k$ byte: 256, 384 và 512. [RFC 8017 mục 8.2.1](https://www.rfc-editor.org/rfc/rfc8017#section-8.2.1) xuất chữ ký là một chuỗi $k$ octet, và mục 10.1 kiểm đúng độ dài này. SPKI dài 294, 422 và 550 byte, chênh nhau vì độ dài $n$ (mục 8).
- SPKI của P-256 dài 91 byte, với OID của đường cong nằm ở ô parameters (mục 8). Chữ ký ECDSA trong X.509 là DER của `SEQUENCE { r INTEGER, s INTEGER }` ([RFC 3279 mục 2.2.3](https://www.rfc-editor.org/rfc/rfc3279#section-2.2.3)). Độ dài của nó là $2 + (2 + |r|) + (2 + |s|)$, với $|r|$ và $|s|$ là độ dài nội dung hai INTEGER.
- $|r|$ và $|s|$ đổi theo từng chữ ký, vì byte dấu `00` (mục 9.3) và các byte 0 đầu của $r$, $s$, nên 10000 chữ ký của lần chạy này dài từ 69 tới 72 byte. Note về ECDSA sẽ viết ở `security/ecdsa/`.
- SPKI của Ed25519 dài 44 byte và chữ ký luôn dài 64 byte. [RFC 8032](https://www.rfc-editor.org/rfc/rfc8032#section-5.1.5) mục 5.1.5 cho public key 32 byte, và RFC 8032 mục 5.1.6 ghép chữ ký từ "R (32 octets)" và "S (32 octets)". `bits 256` là giá trị `EVP_PKEY_get_bits` trả về cho Ed25519.

Bảng dưới đặt các kích thước này cạnh độ mạnh. Độ mạnh của RSA lấy từ mục 11.3. P-256 có $f = 256$, thuộc khoảng $f$ = 256-383 ứng với 128 bit trong Table 2 của [SP 800-57 Part 1 Rev. 5](https://doi.org/10.6028/NIST.SP.800-57pt1r5). [FIPS 186-5](https://doi.org/10.6028/NIST.FIPS.186-5) mục 7.1 ghi "Ed25519 is intended to provide approximately 128-bits of security".

<div align="center">

| Khóa | Độ mạnh (bit) | SPKI (byte) | Chữ ký (byte) |
|:---|---:|---:|---:|
| RSA-2048 | 112 | 294 | 256 |
| RSA-3072 | 128 | 422 | 384 |
| RSA-4096 | 152 | 550 | 512 |
| ECDSA P-256 | 128 | 91 | 69-72 |
| Ed25519 | 128 | 44 | 64 |

</div>

Một certificate chứa SPKI của chủ khóa và chữ ký của CA (mục 12). Vì vậy kích thước ở bảng trên lặp lại ở mỗi certificate trong chuỗi mà server gửi cho client.

### 15.2. Lộ trình của NIST

Ba tài liệu của NIST quyết định độ dài khóa RSA được dùng tới khi nào:

- **[SP 800-131A Rev. 2](https://doi.org/10.6028/NIST.SP.800-131Ar2), Table 2.** Sinh chữ ký với $n$ ngắn hơn 2048 bit là "Disallowed", từ 2048 bit là "Acceptable". Xác minh chữ ký với $n$ từ 1024 tới dưới 2048 bit là "Legacy use", tức chỉ để đọc lại dữ liệu cũ. SP 800-131A Rev. 2 mục 3 ghi: "The length of the modulus n shall be 2048 bits or more to meet the minimum security-strength requirement of 112 bits for Federal Government use."
- **[SP 800-57 Part 1 Rev. 5](https://doi.org/10.6028/NIST.SP.800-57pt1r5), Table 4.** Độ mạnh 112 bit được dùng tới hết 2030 ("Through 2030"). Từ 2031, nó không còn được dùng để bảo vệ dữ liệu mới, chỉ còn để xử lý dữ liệu cũ.
- **[NIST IR 8547](https://doi.org/10.6028/NIST.IR.8547), bản chính thức tháng 10/2026, Table 2.** RSA với độ mạnh cổ điển từ 112 bit trở lên là "Deprecated after 2030" và "Disallowed after 2035". ECDSA và EdDSA có cùng lịch. Lịch này thay cho dự kiến cũ của SP 800-57: NIST "will instead deprecate all quantum-vulnerable digital signature algorithms after 2030". Deprecated nghĩa là vẫn được dùng trong lúc chuyển đổi: "Organizations may continue using these algorithms and parameter sets as they migrate to the post-quantum signatures identified in Table 3."

Lý do của lịch mới là thuật toán Shor. Theo NIST IR 8547 mục 2.1.1, các thuật toán chữ ký của FIPS 186, gồm cả RSA, "are vulnerable to Shor's Algorithm on a cryptanalytically relevant quantum computer". Thuật toán Shor phân tích $n$ bằng máy tính lượng tử, tức đánh thẳng vào mắt xích cuối của chuỗi ở mục 11.1. Thêm bit cho $n$ không cứu được RSA khỏi rủi ro này, nên lịch áp dụng cho mọi độ dài.

Thuật toán thay thế chính là ML-DSA trong [FIPS 204](https://doi.org/10.6028/NIST.FIPS.204), công bố ngày 13/8/2024. Kích thước của nó lớn hơn RSA, theo Table 2 của FIPS 204 và Table 3 của NIST IR 8547:

<div align="center">

| Bộ tham số | Độ mạnh cổ điển (bit) | Public key (byte) | Chữ ký (byte) |
|:---|---:|---:|---:|
| ML-DSA-44 | 128 | 1312 | 2420 |
| ML-DSA-65 | 192 | 1952 | 3309 |
| ML-DSA-87 | 256 | 2592 | 4627 |

</div>

> **Độ dài khóa RSA chỉ chống được máy tính cổ điển.** Trước 2030, RSA-2048 vẫn đạt mức tối thiểu 112 bit của NIST. Sau 2030, mọi khóa RSA đều bị coi là deprecated, dù dài 2048 hay 4096 bit. Hệ thống mới nên tính trước chỗ cho khóa và chữ ký lớn gấp nhiều lần, như của ML-DSA.

## 16. Sai lầm thường gặp

1. **Kiểm kết quả xác minh bằng `if (ret)`.** `EVP_DigestVerifyFinal` trả −1 khi khóa EC nhận chữ ký RSA, và `if (ret)` coi đó là chữ ký hợp lệ. Chỉ chấp nhận khi kết quả bằng 1 (mục 10.8).
2. **Truyền hash vào chỗ cần dữ liệu.** `EVP_DigestVerifyUpdate` tự băm đầu vào, nên SHA-256 truyền vào bị băm thêm một lần, và chữ ký đúng cũng bị báo `bad signature` (mục 10.8).
3. **Tự parse khối $EM$ rồi chỉ đọc hash.** Bộ kiểm không đòi hash nằm sát mép phải của $EM$ sẽ nhận chữ ký giả dựng bằng căn bậc ba khi $e = 3$ (mục 10.6). Cách đúng là dựng lại $EM'$ từ dữ liệu rồi so cả $k$ byte.
4. **Để OpenSSL tự dò độ dài salt khi xác minh PSS.** Mặc định của OpenSSL 3.0.2 nhận salt dài bao nhiêu cũng được, và nhận cả chữ ký 255 byte của khóa 2048 bit (mục 10.7). Giao thức quy định độ dài salt, như TLS 1.3, thì phải đặt độ dài đó khi xác minh.
5. **Tin `-pubcheck` khi nhận khóa từ bên ngoài.** `-pubcheck` báo `Key is valid` cho $e = 3$ và cho hai khóa mà chính OpenSSL từ chối lúc xác minh (mục 4.3). Bên nhận nên tự đặt quy tắc cho $e$, ví dụ chỉ nhận 65537.
6. **Băm các byte nhận được để nhận diện khóa.** OpenSSL đọc được cả những cách mã hóa không đúng DER của cùng một khóa, và mỗi cách cho một hash khác (mục 9.6). Mã hóa lại khóa thành DER rồi mới băm.
7. **Dùng fingerprint của certificate làm pin.** Fingerprint của certificate đổi khi certificate được cấp lại, dù khóa giữ nguyên. Pin của RFC 7469 là SHA-256 của SPKI (mục 13.1).
8. **Ghim khóa của CA bằng `curl --pinnedpubkey`.** curl chỉ so pin với khóa của leaf, nên pin của intermediate hay root cho exit code 90 (mục 13.2). Gõ sai đường dẫn file pin cũng cho đúng mã đó.
9. **Coi file PEM đọc được là file đúng.** PEM và DER không có checksum. Một ký tự base64 bị đổi có thể cho ra một khóa hợp lệ khác mà không bộ đọc nào báo lỗi (mục 6). Khóa chỉ đáng tin khi đến từ một certificate đã kiểm, hay khớp một pin đã biết.
10. **Nhầm `PEM_read_bio_RSA_PUBKEY` với `PEM_read_bio_RSAPublicKey`.** Hai hàm đọc hai định dạng khác nhau là SPKI và PKCS#1. Dùng nhầm thì chỉ lỗi lúc chạy (mục 7). Với OpenSSL 3.0, dùng `PEM_read_bio_PUBKEY`.
11. **Tăng độ dài khóa RSA để chống máy tính lượng tử.** NIST IR 8547 coi mọi khóa RSA là deprecated sau 2030, bất kể độ dài (mục 15.2). Trong khi đó RSA-4096 ký chậm hơn RSA-2048 6.9 lần (mục 14.1).

## 17. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Lấy public key từ private key | `openssl pkey -in key.pem -pubout -out pub.pem` |
| Lấy public key từ certificate | `openssl x509 -in cert.pem -pubkey -noout > pub.pem` |
| Xem độ dài, $n$ và $e$ | `openssl pkey -pubin -in pub.pem -noout -text` |
| Đổi PEM sang DER | `openssl pkey -pubin -in pub.pem -outform DER -out pub.der` |
| Đổi SPKI sang PKCS#1 và ngược lại | `openssl rsa -pubin -in pub.pem -RSAPublicKey_out`, `openssl rsa -RSAPublicKey_in -in pkcs1.pem -pubout` |
| Xem cấu trúc DER | `openssl asn1parse -i -in pub.pem` |
| Kiểm khóa theo SP 800-56B | `openssl pkey -pubin -in pub.pem -pubcheck -noout` |
| Xác minh chữ ký PKCS#1 v1.5 | `openssl dgst -sha256 -verify pub.pem -signature sig.bin data` |
| Xác minh chữ ký PSS, salt 32 byte | `openssl dgst -sha256 -sigopt rsa_padding_mode:pss -sigopt rsa_pss_saltlen:32 -verify pub.pem -signature sig.bin data` |
| Mở chữ ký ra $EM$ | `openssl pkeyutl -verifyrecover -pubin -inkey pub.pem -pkeyopt rsa_padding_mode:none -in sig.bin -out em.bin` |
| Tính pin-sha256 | `openssl pkey -pubin -in pub.pem -outform DER \| openssl dgst -sha256 -binary \| openssl base64` |
| Ghim khóa của server trong curl | `curl --pinnedpubkey 'sha256//<pin>;sha256//<backup>' https://host/` |
| Fingerprint SSH của cùng khóa | `ssh-keygen -i -m PKCS8 -f pub.pem > k.pub && ssh-keygen -l -f k.pub` |
| Đo tốc độ ký và xác minh | `taskset -c <cpu> openssl speed -seconds 2 rsa2048 rsa3072 rsa4096` |

</div>

<div align="center">

| Thông báo của OpenSSL | Nguyên nhân | Mục |
|:---|:---|:---|
| `wrong signature length` | Chữ ký không dài đúng $k$ byte | 10.4 |
| `data too large for modulus` | $s \ge n$ | 10.4 |
| `block type is not 01` | Byte thứ hai của $EM$ khác `01` | 10.4 |
| `bad pad byte count` | $PS$ ngắn hơn 8 byte | 10.4 |
| `bad signature` | DigestInfo hay hash khác $EM'$ | 10.4, 10.7 |
| `last octet invalid` | Byte cuối của $EM$ PSS khác `bc` | 10.7 |
| `salt length check failed` | Salt khác độ dài đã đặt | 10.7 |
| `modulus too large` | $n$ dài hơn 16384 bit | 4.3 |
| `bad e value` | $e \ge n$, hay $e$ dài hơn 64 bit khi $n$ dài hơn 3072 bit | 4.3 |
| `no start line` | Không có dòng BEGIN hợp lệ | 6.2 |
| `invalid padding` | Byte đầu của $EM$ khác `00`: sai khóa, sai chữ ký, hay chữ ký PSS kiểm ở chế độ PKCS#1 v1.5 | 4.3, 10.4, 10.7 |
| `bad fixed header decrypt` | Trong $PS$ có byte khác `ff` trước byte `00` | 10.4 |
| `null before block missing` | Sau $PS$ không có byte `00` | 10.4 |
| `salt length recovery failed` | Byte khác 0 đầu tiên của $DB$ PSS không phải `01`: sai hàm hash, hay $PS$ hỏng | 10.7 |
| `no inverse` | $n$ chẵn khi xác minh, phép nhân Montgomery không chạy được | 4.3 |
| `invalid modulus` | `-pubcheck`: $n$ chẵn, có ước nhỏ hơn 752, là số nguyên tố hay lũy thừa của một số nguyên tố | 4.3 |
| `pub exponent out of range` | `-pubcheck`: $e$ chẵn hay $e \le 1$ | 4.3 |

</div>

- Public key RSA là $(n, e)$. $k$ là số byte của $n$, và chữ ký dài đúng $k$ byte.
- Xác minh PKCS#1 v1.5: tính $s^{e} \bmod n$ ra $EM$, tự dựng $EM'$ gồm `00 01`, các byte `ff`, byte `00`, DigestInfo và $H$, rồi so cả $k$ byte.
- SPKI DER của RSA-4096 với $e = 65537$ dài 550 byte, và file PEM của nó dài 800 byte.
- Fingerprint chỉ so được khi cùng loại: pin-sha256 băm SPKI DER, fingerprint SSH băm blob của RFC 4253.
- Ký RSA-2048 tốn khoảng 34 lần xác minh. Theo NIST, RSA-2048 có độ mạnh 112 bit, RSA-3072 có 128 bit.
- `EVP_DigestVerifyFinal` thành công khi và chỉ khi trả về 1.

## 18. Nguồn tham khảo

- K. Moriarty (Ed.), B. Kaliski, J. Jonsson, A. Rusch, RFC 8017, *PKCS #1: RSA Cryptography Specifications Version 2.2*, 2016, mục 3.1 về public key, 5.2.2 về RSAVP1, 8.2 về RSASSA-PKCS1-v1_5, 9.1 về EMSA-PSS, 9.2 về EMSA-PKCS1-v1_5 và DigestInfo, phụ lục A.1.1 về RSAPublicKey. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8017)
- D. Cooper và cộng sự, RFC 5280, *Internet X.509 Public Key Infrastructure Certificate and Certificate Revocation List (CRL) Profile*, 2008, mục 4.1 về SubjectPublicKeyInfo và TBSCertificate. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5280)
- L. Bassham, W. Polk, R. Housley, RFC 3279, *Algorithms and Identifiers for the Internet X.509 Public Key Infrastructure Certificate and Certificate Revocation List (CRL) Profile*, 2002, mục 2.3.1 về khóa RSA và 2.2.3 về chữ ký ECDSA. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3279)
- J. Schaad, B. Kaliski, R. Housley, RFC 4055, *Additional Algorithms and Identifiers for RSA Cryptography for use in the Internet X.509 Public Key Infrastructure Certificate and Certificate Revocation List (CRL) Profile*, 2005, mục 1.2, 3.1 và 3.3 về khóa id-RSASSA-PSS. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4055)
- S. Turner và cộng sự, RFC 5480, *Elliptic Curve Cryptography Subject Public Key Information*, 2009, mục 2.1.1 và 2.2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5480)
- S. Josefsson, J. Schaad, RFC 8410, *Algorithm Identifiers for Ed25519, Ed448, X25519, and X448 for Use in the Internet X.509 Public Key Infrastructure*, 2018, mục 3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8410)
- S. Josefsson, I. Liusvaara, RFC 8032, *Edwards-Curve Digital Signature Algorithm (EdDSA)*, 2017, mục 5.1.5 và 5.1.6 về kích thước khóa và chữ ký Ed25519. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8032)
- S. Josefsson, S. Leonard, RFC 7468, *Textual Encodings of PKIX, PKCS, and CMS Structures*, 2015, mục 2 về khung PEM và mục 13 về nhãn `PUBLIC KEY`. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7468)
- S. Josefsson, RFC 4648, *The Base16, Base32, and Base64 Data Encodings*, 2006, mục 4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4648)
- ITU-T, X.690 (02/2021), *ASN.1 encoding rules: Specification of Basic Encoding Rules (BER), Canonical Encoding Rules (CER) and Distinguished Encoding Rules (DER)*, 2021, mục 8.1.3 về trường length, 8.3 về INTEGER, 8.6 về BIT STRING, 10.1 và 11.2 về DER. [itu.int](https://www.itu.int/rec/T-REC-X.690-202102-I/en)
- E. Rescorla, RFC 9846, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2026, mục 1.3, 4.3.3 và 9.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9846)
- D. Benjamin, A. Popov, RFC 9963, *Legacy RSASSA-PKCS1-v1_5 Code Points for TLS 1.3*, 2026, mục 4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9963)
- C. Evans, C. Palmer, R. Sleevi, RFC 7469, *Public Key Pinning Extension for HTTP*, 2015, mục 2.4 về SPKI fingerprint, 2.6 về kiểm pin trên chuỗi, 4.3 về Backup Pin. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7469)
- T. Ylonen, C. Lonvick (Ed.), RFC 4251, *The Secure Shell (SSH) Protocol Architecture*, 2006, mục 5 về `string` và `mpint`, và RFC 4253, *The Secure Shell (SSH) Transport Layer Protocol*, 2006, mục 6.6 về khóa `ssh-rsa`. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4251), [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4253)
- NIST, FIPS 186-5, *Digital Signature Standard (DSS)*, 2023, mục 5.4 về khoảng giá trị của $e$ và mục 7.1 về Ed25519. [doi.org](https://doi.org/10.6028/NIST.FIPS.186-5)
- NIST, FIPS 204, *Module-Lattice-Based Digital Signature Standard*, 2024, mục 4, Table 2. [doi.org](https://doi.org/10.6028/NIST.FIPS.204)
- E. Barker và cộng sự, NIST SP 800-56B Rev. 2, *Recommendation for Pair-Wise Key Establishment Using Integer Factorization Cryptography*, 2019, mục 6.3, Appendix C về khôi phục $p$ và $q$, Appendix D về công thức độ mạnh. [doi.org](https://doi.org/10.6028/NIST.SP.800-56Br2)
- E. Barker, NIST SP 800-57 Part 1 Rev. 5, *Recommendation for Key Management: Part 1 - General*, 2020, mục 5.6.1 về độ mạnh, Table 2 và Table 4. [doi.org](https://doi.org/10.6028/NIST.SP.800-57pt1r5)
- E. Barker, A. Roginsky, NIST SP 800-131A Rev. 2, *Transitioning the Use of Cryptographic Algorithms and Key Lengths*, 2019, mục 3, Table 2. [doi.org](https://doi.org/10.6028/NIST.SP.800-131Ar2)
- D. Moody và cộng sự, NIST IR 8547, *Transition to Post-Quantum Cryptography Standards*, 2026, mục 2.1.1 và 4.1.1, Table 2 và Table 3. [doi.org](https://doi.org/10.6028/NIST.IR.8547)
- A. Menezes, P. van Oorschot, S. Vanstone, *Handbook of Applied Cryptography*, CRC Press, 1996: chương 3, mục 3.2.7 về number field sieve và mục 3.3 về bài toán RSA; chương 11, mục 11.9 về tấn công nhân của Davida, Desmedt và Odlyzko; chương 14, Algorithm 14.79 và Note 14.81 về lũy thừa nhị phân từ trái sang phải, mục 14.3.2 và Algorithm 14.36 về phép nhân Montgomery, Note 14.17 về phép bình phương, Note 14.34 và 14.38 về chi phí của phép rút gọn và phép nhân Montgomery, Algorithm 14.82 và 14.85 về lũy thừa theo cửa sổ. [chương 3](https://cacr.uwaterloo.ca/hac/about/chap3.pdf), [chương 11](https://cacr.uwaterloo.ca/hac/about/chap11.pdf), [chương 14](https://cacr.uwaterloo.ca/hac/about/chap14.pdf)
- F. Boudot, P. Gaudry, A. Guillevic, N. Heninger, E. Thomé, P. Zimmermann, [*Factorization of RSA-250*](https://caramba.loria.fr/rsa250.txt), 2020, thông báo kỷ lục và chi phí tính toán.
- P. Zimmermann, [*Integer Factoring Records*](https://members.loria.fr/PZimmermann/records/factor.html), xem tháng 12/2026.
- OEIS, [*A019434: Fermat primes*](https://oeis.org/A019434), xem tháng 12/2026, về 65537 là số nguyên tố Fermat lớn nhất đã biết.
- H. Finney, [*Bleichenbacher's RSA signature forgery based on implementation error*](https://www.metzdowd.com/pipermail/cryptography/2006-August/011361.html), cryptography mailing list, 2006.
- OpenSSL, [*Security Advisory 5/9/2006*](https://www.openssl.org/news/secadv/20060905.txt), 2006, về CVE-2006-4339, và [*Security Advisory 7/1/2009*](https://www.openssl.org/news/secadv/20090107.txt), 2009, về CVE-2008-5077.
- Mozilla, [*MFSA 2014-73: RSA Signature Forgery in NSS*](https://www.mozilla.org/en-US/security/advisories/mfsa2014-73/), 2014, về CVE-2014-1568.
- NIST NVD, [*CVE-2016-1494*](https://nvd.nist.gov/vuln/detail/CVE-2016-1494), 2016, về python-rsa.
- Chrome Platform Status, [*Remove HTTP-Based Public Key Pinning*](https://chromestatus.com/feature/5903385005916160), Chrome 72, 2019.
- OpenSSL 3.0, man page [EVP_DigestVerifyInit(3)](https://docs.openssl.org/3.0/man3/EVP_DigestVerifyInit/), [EVP_PKEY_verify(3)](https://docs.openssl.org/3.0/man3/EVP_PKEY_verify/), [PEM_read_bio_PrivateKey(3)](https://docs.openssl.org/3.0/man3/PEM_read_bio_PrivateKey/), [openssl-asn1parse(1)](https://docs.openssl.org/3.0/man1/openssl-asn1parse/) và [OPENSSL_ia32cap(3)](https://docs.openssl.org/3.0/man3/OPENSSL_ia32cap/), xem tháng 12/2026. Mã nguồn tại tag [openssl-3.0.2](https://github.com/openssl/openssl/tree/openssl-3.0.2), 2022: `crypto/asn1/`, `crypto/x509/`, `crypto/rsa/`, `crypto/bn/`, `crypto/evp/`, `providers/implementations/` và `apps/speed.c`.
- curl 7.81.0, mã nguồn tại tag [curl-7_81_0](https://github.com/curl/curl/tree/curl-7_81_0), 2022: `docs/cmdline-opts/pinnedpubkey.d`, `lib/vtls/openssl.c`, `lib/vtls/vtls.c` và `docs/libcurl/libcurl-errors.3`.
- OpenSSH 8.9p1, mã nguồn tại tag [V_8_9_P1](https://github.com/openssh/openssh-portable/tree/V_8_9_P1), 2022: `sshkey.c`, `sshbuf-getput-crypto.c` và `ssh-keygen.c`.
