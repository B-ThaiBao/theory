# ECDH (Elliptic Curve Diffie-Hellman)

> Không cần note tiền đề. Phép toán trên đường cong elliptic được giải thích ở mục 3 và 4, ở mức đủ để tự cài ECDH. Bí mật chung của ECDH đi tiếp vào HKDF ([hkdf.md](../../kdf/hkdf/hkdf.md)) và vào key schedule của TLS 1.3 ([key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md) mục 3). Khóa tạm thời (ephemeral key) và forward secrecy nằm ở note [ecdhe.md](../ecdhe/ecdhe.md).
>
> Điều đáng ngạc nhiên nhất: công thức cộng điểm không dùng hệ số $b$ của đường cong. Vì vậy một server không kiểm khóa công khai của client sẽ tính trên một đường cong khác, do kẻ tấn công chọn. Lab ở mục 8.2 lấy lại khóa riêng của một server như vậy sau 260 handshake, trên một nhóm có bậc 62 bit. Pollard rho trên cùng nhóm cần khoảng $2^{30.3}$ phép cộng điểm. Ngược lại, X25519 nhận mọi chuỗi 32 byte làm khóa công khai, và chỉ cần kiểm xem bí mật chung có toàn byte 0 không (mục 8.3).
>
> Số đo lấy trên Ubuntu 22.04 (kernel 6.8), OpenSSL 3.0.2, g++ 11.4, Python 3.10 và CPU Intel Core Ultra 7 165H. CPU này là x86-64, có BMI2 và ADX, và có hai loại lõi là P-core và E-core. Các chương trình dùng thư viện tự cài [code/ec.hpp](code/ec.hpp) (đường cong dạng Weierstrass, gồm P-256) và [code/x25519.hpp](code/x25519.hpp) (X25519 theo RFC 7748). Mọi chương trình lưu vào thư mục của note, cạnh `ecdh.md`, vì chúng include thư viện theo đường dẫn tương đối.

## 1. Ý chính cần nắm

> ECDH là trao đổi khóa Diffie-Hellman trên nhóm điểm của một đường cong elliptic. Hai bên dùng chung một đường cong và một điểm sinh $G$. Mỗi bên chọn một số nguyên bí mật $d$ làm khóa riêng, rồi gửi khóa công khai $Q = dG$, tức $G$ cộng với chính nó $d$ lần. Mỗi bên nhân khóa công khai của bên kia với khóa riêng của mình, và cả hai ra cùng một điểm $d_A d_B G$. Tọa độ x của điểm đó là bí mật chung $Z$. Người nghe trộm thấy $G$, $Q_A$ và $Q_B$, nhưng không có khóa riêng nào. $Z$ không phải chuỗi ngẫu nhiên đều, nên phải qua một hàm dẫn xuất khóa (key derivation function, KDF) trước khi dùng làm khóa.

- **Là gì**: giao thức thỏa thuận khóa (key agreement) của Diffie và Hellman năm 1976, chuyển từ nhóm số nguyên modulo $p$ sang nhóm điểm của đường cong elliptic. Miller (CRYPTO 1985) và Koblitz (1987) đề xuất việc dùng đường cong elliptic trong mật mã. Note này đi sâu vào hai đường cong: P-256 của NIST (mục 5) và Curve25519 với hàm X25519 (mục 6).
- **Để làm gì**: tạo một bí mật chung giữa hai bên chưa chia sẻ gì trước, qua một kênh mà người khác nghe được. TLS 1.3 dùng nó để tạo bí mật đầu vào cho key schedule. OpenSSL 3.0.2 mặc định xếp nhóm x25519 đầu tiên, rồi tới secp256r1, tức P-256 (mục 11).
- **Vì sao cần hiểu cơ chế**: các lỗi nguy hiểm của ECDH nằm ở những bước kiểm và quy ước byte mà bản cài dễ bỏ qua. Không kiểm khóa công khai P-256 thì lộ khóa riêng (mục 8.2). Cắt byte 0 ở đầu $Z$ của P-256 thì khoảng 1/256 số lần trao đổi khóa ra khóa khác với bên kia (mục 7). Nhân vô hướng có nhánh theo bit của khóa thì thời gian chạy lộ số bit 1 của khóa (mục 9.2). Cơ chế cũng giải thích vì sao X25519 không cần kiểm khóa công khai như P-256 (mục 8.3).

## 2. Trao đổi khóa Diffie-Hellman

Hai bên muốn có chung một khóa bí mật, nhưng chỉ nói chuyện được qua một kênh mà người khác nghe được. Diffie và Hellman giải bài toán này năm 1976 bằng lũy thừa modulo một số nguyên tố ([Diffie và Hellman 1976, mục III](https://ee.stanford.edu/~hellman/publications/24.pdf#page=6)). Hai bên thống nhất công khai một số nguyên tố $p$ và một phần tử sinh $g$. Alice chọn số bí mật $a$ và gửi $A$. Bob chọn số bí mật $b$ và gửi $B$:

$$
A = g^{a} \bmod p, \qquad B = g^{b} \bmod p, \qquad s = B^{a} \bmod p = A^{b} \bmod p = g^{ab} \bmod p
$$

Hai cách tính $s$ cho cùng kết quả, vì $(g^{b})^{a} = (g^{a})^{b} = g^{ab}$. Lệnh dưới đây tính với số nhỏ: $p = 23$, $g = 5$, $a = 6$, $b = 15$. Lệnh thứ hai đóng vai người nghe trộm, thử mọi số mũ $x$ để tìm $5^{x} \equiv 8 \pmod{23}$. Lệnh thứ ba kiểm $g = 5$ sinh ra đủ 22 số khác 0 modulo 23:

<details>
<summary>Output</summary>

```bash
python3 -c 'p, g, a, b = 23, 5, 6, 15; A, B = pow(g, a, p), pow(g, b, p); print(A, B, pow(B, a, p), pow(A, b, p))'
# -> 8 19 2 2
python3 -c 'p, g, A = 23, 5, 8; print([x for x in range(1, p) if pow(g, x, p) == A])'
# -> [6]
python3 -c 'p, g = 23, 5; print(sorted(pow(g, x, p) for x in range(1, p)) == list(range(1, p)))'
# -> True
```

</details>

Alice gửi 8, Bob gửi 19, và cả hai tính ra 2. Người nghe trộm thấy $p$, $g$, $A$ và $B$. Cách hiển nhiên để có $s$ là tìm $a$ từ $A$, tức tìm số mũ $x$ có $g^{x} \equiv A \pmod p$. Đây là bài toán logarit rời rạc (discrete logarithm problem, DLP). Với $p = 23$, thử hết 22 số mũ cho ngay $a = 6$. DH thật dùng $p$ dài hàng nghìn bit để không thử hết được.

ECDH giữ nguyên giao thức và chỉ đổi nhóm. Thay cho các số modulo $p$ với phép nhân là các điểm của một đường cong elliptic với phép cộng điểm (mục 3). Lũy thừa $g^{a}$, tức nhân $g$ với chính nó $a$ lần, thành nhân vô hướng (scalar multiplication) $aG$, tức cộng điểm $G$ với chính nó $a$ lần (mục 4). Bảng dưới đặt hai phiên bản cạnh nhau:

<div align="center">

| Thành phần | DH | ECDH |
|:---|:---|:---|
| Nhóm | Các số $1 \ldots p-1$, phép nhân modulo $p$ | Các điểm của đường cong, phép cộng điểm |
| Phần tử sinh | Số $g$ | Điểm $G$, có bậc $n$ |
| Khóa riêng | Số bí mật $a$ | Số bí mật $d_A$ trong $[1, n-1]$ |
| Khóa công khai | $A = g^{a} \bmod p$ | Điểm $Q_A = d_A G$ |
| Bí mật chung | $g^{ab} \bmod p$ | Tọa độ x của điểm $d_A d_B G$ |
| Bài toán khó | Logarit rời rạc modulo $p$ | Logarit rời rạc trên đường cong (ECDLP) |

</div>

Hình dưới cho thấy ai giữ gì. Khóa riêng không rời khỏi máy của mỗi bên. Hai khóa công khai đi trên đường truyền. Bí mật chung được tính riêng ở hai đầu, rồi đi qua KDF để thành khóa phiên:

<p align="center">
  <img src="images/ecdh_exchange.svg" alt="Trao đổi khóa ECDH: Alice giữ khóa riêng d_A và gửi Q_A = d_A G, Bob giữ d_B và gửi Q_B = d_B G; mỗi bên nhân khóa công khai nhận được với khóa riêng của mình và ra cùng điểm d_A d_B G; tọa độ x của điểm đó là Z, đi qua KDF thành khóa phiên; người nghe trộm chỉ thấy G, Q_A và Q_B">
</p>

Hai bên ra cùng một điểm vì phép cộng điểm có tính giao hoán và kết hợp, nên $d_A (d_B G) = (d_A d_B) G = d_B (d_A G)$. Lập luận này đúng với mọi nhóm giao hoán (abelian group), không riêng đường cong elliptic. Điều khác nhau giữa các nhóm là độ khó của bài toán logarit rời rạc. Ai tìm được $d_A$ từ $Q_A$ thì tính được ngay bí mật chung $d_A Q_B$. SP 800-186 viết rằng độ an toàn của một đường cong có điểm sinh bậc $n$ xấp xỉ một nửa độ dài bit của $n$, và xếp P-256 cùng Curve25519 vào mức 128 bit ([SP 800-186 mục 3.1.1, Table 1](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-186.pdf#page=17)). Mục 10 tính chi phí của Pollard rho, thuật toán đưa ra con số đó.

Khóa riêng có thể dùng lại cho nhiều lần trao đổi (khóa tĩnh, static key) hay sinh mới mỗi lần (khóa tạm thời, ephemeral key), như [ecdhe.md](../ecdhe/ecdhe.md) mục 2 so sánh. TLS 1.3 bỏ hẳn các cipher suite Diffie-Hellman tĩnh, và mọi cách trao đổi khóa dựa trên khóa công khai của nó đều có forward secrecy ([RFC 8446 mục 1.2](https://www.rfc-editor.org/rfc/rfc8446#section-1.2)). Forward secrecy nghĩa là lộ khóa dài hạn về sau không giải mã được các phiên đã ghi lại ([ecdhe.md](../ecdhe/ecdhe.md) mục 3). Note này nói về phép tính chung cho cả hai loại khóa. Mục 8.2 cho thấy vì sao khóa tĩnh làm tấn công vào bản cài lỗi dễ hơn.

Dù tĩnh hay tạm thời, khóa riêng phải là số ngẫu nhiên đều. Với P-256, SP 800-56A Rev. 3 đòi $d$ ngẫu nhiên trong $[1, n-1]$ và cho hai cách lấy nó từ bộ sinh bit ngẫu nhiên ([SP 800-56A Rev. 3 mục 5.6.1.2](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-56Ar3.pdf#page=41)). Cách thứ nhất lấy $c$ dài hơn $n$ 64 bit, rồi tính $d = (c \bmod (n - 1)) + 1$. 64 bit thừa làm độ lệch của phép modulo không đáng kể. Cách thứ hai lấy $c$ có cùng số bit với $n$, lấy lại khi $c > n - 2$, rồi tính $d = c + 1$. Với X25519, khóa riêng là 32 byte ngẫu nhiên ([RFC 7748 mục 6.1](https://www.rfc-editor.org/rfc/rfc7748#section-6.1)), và được clamp lúc dùng (mục 6.2). OpenSSL lấy 32 byte đó bằng `RAND_priv_bytes_ex` ([ecx_kmgmt.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/keymgmt/ecx_kmgmt.c#L599-L607)). Các lab trong note lấy khóa từ `std::mt19937_64` với seed cố định để output lặp lại được, nên cách đó không dùng được cho khóa thật.

## 3. Đường cong elliptic trên trường hữu hạn

Mục này định nghĩa nhóm điểm mà ECDH dùng: phương trình của đường cong (mục 3.1), phép cộng hai điểm (mục 3.2), và một đường cong đủ nhỏ để kiểm mọi thứ bằng tay (mục 3.3).

### 3.1. Phương trình Weierstrass

Trường hữu hạn $\mathbb{F}_p$, với $p$ là số nguyên tố, gồm các số $0, 1, \ldots, p-1$ với phép cộng, trừ và nhân modulo $p$. Mọi số khác 0 có nghịch đảo nhân, nên chia được: $x / y = x \cdot y^{-1}$. Nghịch đảo tính bằng thuật toán Euclid mở rộng, hay bằng định lý Fermat nhỏ: $y^{-1} = y^{p-2} \bmod p$. Thư viện dùng Euclid cho trường nhỏ ([`fp64::inv`](code/ec.hpp#L185-L200)) và Fermat cho trường 256 bit ([`fp256::inv`](code/ec.hpp#L286-L291)). Mục 5.4 tả phép nhân trên trường 256 bit của P-256.

Đường cong elliptic dạng Weierstrass ngắn (short Weierstrass) trên $\mathbb{F}_p$ là tập các nghiệm $(x, y)$ của phương trình dưới đây, cộng thêm một điểm đặc biệt $\mathcal{O}$ gọi là điểm vô cực (point at infinity) ([SP 800-186 mục 2.1.1](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-186.pdf#page=15)):

$$
E: \; y^{2} = x^{3} + ax + b, \qquad a, b \in \mathbb{F}_p, \qquad 4a^{3} + 27b^{2} \neq 0
$$

Điều kiện $4a^{3} + 27b^{2} \neq 0$ nghĩa là đa thức $x^{3} + ax + b$ không có nghiệm kép. Khi có nghiệm kép, đường cong có một điểm kỳ dị (singular point), nơi tiếp tuyến không xác định, và công thức cộng ở mục 3.2 không dùng được. Ví dụ $x^{3} - 3x + 2 = (x - 1)^{2}(x + 2)$, nên với $a = -3$ thì $b = 2$ bị loại. Lab ở mục 8.2 bỏ qua đúng giá trị này khi dò đường cong.

SP 800-186 mục 2.1.1 viết rằng tập điểm này cùng $\mathcal{O}$ tạo thành một nhóm với phép cộng theo quy tắc "dây cung và tiếp tuyến" (chord-and-tangent), trong đó $\mathcal{O}$ là phần tử đơn vị. Số điểm của nhóm, kể cả $\mathcal{O}$, ký hiệu là $\#E(\mathbb{F}_p)$. Định lý Hasse cho biết số điểm nằm gần $p + 1$ ([SEC 1 mục 2.2.1](https://www.secg.org/sec1-v2.pdf#page=12)):

$$
p + 1 - 2\sqrt{p} \le \#E(\mathbb{F}_p) \le p + 1 + 2\sqrt{p}
$$

Bậc (order) của một điểm $P$ là số nguyên dương nhỏ nhất $n$ có $nP = \mathcal{O}$, với $nP$ là $P$ cộng với chính nó $n$ lần. Theo định lý Lagrange, bậc của mọi điểm chia hết số điểm của nhóm. Đường cong dùng trong mật mã có một điểm sinh $G$ với bậc $n$ là số nguyên tố lớn, và $\#E(\mathbb{F}_p) = hn$. Số $h$ gọi là cofactor. P-256 có $h = 1$ (mục 5.1), Curve25519 có $h = 8$ (mục 6.1).

### 3.2. Phép cộng điểm

Phép cộng được định nghĩa bằng hình học trên số thực, rồi dùng nguyên công thức đại số đó trên $\mathbb{F}_p$. Hình dưới vẽ hai trường hợp trên đường cong số thực $y^{2} = x^{3} - 2x + 2$, và bên phải là các điểm của đường cong nhỏ ở mục 3.3:

<p align="center">
  <img src="images/point_addition.svg" alt="Bên trái: trên đường cong số thực y^2 = x^3 - 2x + 2, đường thẳng qua P và Q cắt đường cong ở điểm thứ ba R', lấy đối xứng qua trục hoành được P + Q. Ở giữa: tiếp tuyến tại P cắt đường cong ở điểm thứ ba, lấy đối xứng được 2P. Bên phải: 18 điểm của y^2 = x^3 + 2x + 2 trên F_17 rải rác trên lưới, với G = (5, 1), 2G = (6, 3) và 3G = (10, 6) được đánh dấu">
</p>

- **Cộng hai điểm khác nhau.** Đường thẳng qua $P$ và $Q$ cắt đường cong ở đúng một điểm thứ ba $R'$. Lấy đối xứng $R'$ qua trục hoành được $P + Q$.
- **Nhân đôi.** Khi $P = Q$, đường thẳng là tiếp tuyến tại $P$.
- **Điểm đối và điểm vô cực.** Điểm đối của $P = (x, y)$ là $-P = (x, -y)$. Đường thẳng qua $P$ và $-P$ thẳng đứng và không cắt đường cong ở điểm thứ ba. Quy ước nó đi qua $\mathcal{O}$, nên $P + (-P) = \mathcal{O}$. Cộng với $\mathcal{O}$ không đổi điểm: $P + \mathcal{O} = P$.

Công thức đại số như sau, với $P = (x_1, y_1)$, $Q = (x_2, y_2)$ và $P \neq -Q$ ([SP 800-186 phụ lục A.1.1](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-186.pdf#page=41)):

$$
\lambda = \begin{cases} (y_2 - y_1) / (x_2 - x_1) & \text{if } P \neq Q \\ (3x_1^{2} + a) / (2y_1) & \text{if } P = Q \end{cases}, \qquad x_3 = \lambda^{2} - x_1 - x_2, \qquad y_3 = \lambda (x_1 - x_3) - y_1
$$

$\lambda$ là hệ số góc của đường thẳng. Công thức của $x_3$ đến từ định lý Viète. Thay $y = \lambda (x - x_1) + y_1$ vào phương trình đường cong được một phương trình bậc ba theo $x$, có hệ số của $x^{2}$ là $-\lambda^{2}$:

$$
x^{3} - \lambda^{2} x^{2} + \ldots = 0 \quad \Rightarrow \quad x_1 + x_2 + x_3 = \lambda^{2}
$$

Ba nghiệm của phương trình là hoành độ của ba giao điểm, nên giao điểm thứ ba có $x_3 = \lambda^{2} - x_1 - x_2$. Tung độ của giao điểm đó là $\lambda (x_3 - x_1) + y_1$, và lấy đối xứng thì được $y_3$. Với tiếp tuyến, $\lambda$ lấy từ đạo hàm của phương trình: $2y \, dy = (3x^{2} + a) \, dx$.

> Hệ số $b$ không có trong công thức nào, và $a$ chỉ có trong công thức nhân đôi. Một bản cài nhận một điểm không nằm trên $E$ vẫn tính được mà không báo lỗi, và mọi kết quả nằm trên đường cong $y^{2} = x^{3} + ax + b'$ đi qua điểm đó. Mục 8.2 khai thác đúng điều này.

Thư viện cài công thức trên trong [`slope()` và `third_point()`](code/ec.hpp#L410-L432). Hai hàm [`dbl()` và `add()`](code/ec.hpp#L434-L446) xử lý thêm các trường hợp có $\mathcal{O}$ và $y = 0$. Mỗi phép cộng hay nhân đôi tốn một phép chia, tức một lần tính nghịch đảo trên trường. Mục 4.3 cho thấy nghịch đảo chiếm 99% số phép nhân và bình phương trên trường, và cách các bản cài thật tránh nó.

### 3.3. Nhóm điểm trên đường cong nhỏ

Chương trình dưới đây liệt kê mọi điểm của $y^{2} = x^{3} + 2x + 2$ trên $\mathbb{F}_{17}$, kiểm cận Hasse, tính các bội $kG$ của $G = (5, 1)$, và tính từng bước $2G$ và $3G$. Phần cuối tìm một đường cong nhỏ có cofactor 8, để xem cấu trúc của nhóm khi $h > 1$:

<details>
<summary>Code</summary>

```cpp
// The whole group of two curves small enough to check by hand.
// Curve 1: y^2 = x^3 + 2x + 2 over GF(17), G = (5, 1), 19 points, cofactor 1.
// Curve 2: found by an exhaustive search over 17 <= p <= 47 and all a, b: order
// h*q with h = 8 (else 4), q an odd prime, and a cyclic group, like the group
// of Curve25519. It keeps the largest q (first in p, a, b order on a tie), so
// that q stands well apart from h.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra toy.cpp -o toy && ./toy
#include "code/ec.hpp"

#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <vector>

using F = ec::fp64;
using P = ec::point<F>;
using C = ec::curve<F>;

static std::string str(const P& p) {
    if (p.inf) return "O";
    return "(" + std::to_string(p.x) + "," + std::to_string(p.y) + ")";
}

static std::vector<P> all_points(const C& c) {
    std::vector<P> pts{P{}};
    for (uint64_t x = 0; x < c.f.p; ++x)
        for (uint64_t y = 0; y < c.f.p; ++y)
            if (c.f.sqr(y) == ec::rhs(c, x)) pts.push_back(P{x, y, false});
    return pts;
}

static uint64_t order_of(const C& c, const P& p, uint64_t n) {
    for (uint64_t d = 1; d <= n; ++d)
        if (n % d == 0 && ec::mul(c, d, p).inf) return d;
    return 0;
}

static bool is_prime(uint64_t n) {
    if (n < 2) return false;
    for (uint64_t d = 2; d * d <= n; ++d)
        if (n % d == 0) return false;
    return true;
}

static uint64_t disc(const F& f, uint64_t a, uint64_t b) {
    uint64_t a3 = f.mul(f.sqr(a), a), b2 = f.sqr(b);
    return f.add(f.mul(4 % f.p, a3), f.mul(27 % f.p, b2));
}

static void curve1() {
    const C c = ec::toy_curve(17, 2, 2, 5, 1, 19, 1, "toy17");
    const F& f = c.f;
    std::printf("curve 1: y^2 = x^3 + 2x + 2 over GF(17), G = %s\n", str(c.G).c_str());
    std::printf("4a^3 + 27b^2 mod 17 = %lu (non-zero: non-singular)\n", disc(f, 2, 2));

    std::printf("squares mod 17:");
    std::set<uint64_t> sq;
    for (uint64_t y = 0; y < 17; ++y) sq.insert(f.sqr(y));
    for (uint64_t s : sq) std::printf(" %lu", s);
    std::printf("  (%zu values)\n", sq.size());

    std::vector<P> pts = all_points(c);
    for (uint64_t x = 0; x < 17; ++x) {
        std::printf("x = %2lu  rhs = %2lu  y:", x, ec::rhs(c, x));
        int k = 0;
        for (const P& p : pts)
            if (!p.inf && p.x == x) std::printf(" %2lu", p.y), ++k;
        if (k == 0) std::printf(" none");
        std::printf("\n");
    }

    const uint64_t n = pts.size();
    const double lo = 17 + 1 - 2 * std::sqrt(17.0), hi = 17 + 1 + 2 * std::sqrt(17.0);
    std::printf("#E = %lu affine + 1 (O) = %lu; ec::count_points = %lu\n", n - 1, n, ec::count_points(c));
    std::printf("Hasse: %.2f <= #E <= %.2f, %lu inside: %s\n", lo, hi, n,
                (lo <= n && n <= hi) ? "yes" : "no");

    std::set<std::pair<uint64_t, uint64_t>> reached;
    std::string line;
    for (uint64_t k = 1; k <= 19; ++k) {
        P q = ec::mul(c, k, c.G);
        if (!q.inf) reached.insert({q.x, q.y});
        char cell[32];
        std::snprintf(cell, sizeof cell, "%2luG = %-10s", k, str(q).c_str());
        line += cell;
        if (k % 5 == 0 || k == 19) {
            while (line.back() == ' ') line.pop_back();
            std::printf("%s\n", line.c_str());
            line.clear();
        }
    }
    std::printf("all %zu affine points reached: %s\n", n - 1,
                reached.size() == n - 1 ? "yes" : "no");

    const P& G = c.G;
    uint64_t num = f.add(f.mul(3, f.sqr(G.x)), c.a), den = f.add(G.y, G.y);
    uint64_t inv = f.inv(den), l = f.mul(num, inv);
    uint64_t x3 = f.sub(f.sqr(l), f.add(G.x, G.x));
    uint64_t y3 = f.sub(f.mul(l, f.sub(G.x, x3)), G.y);
    std::printf("2G: num 3x^2+a = %lu, den 2y = %lu, inv(den) = %lu (den*inv = %lu), lambda = %lu\n",
                num, den, inv, f.mul(den, inv), l);
    std::printf("    x3 = lambda^2 - 2x = %lu, y3 = lambda(x - x3) - y = %lu -> (%lu,%lu); "
                "ec::slope %lu, ec::dbl %s\n", x3, y3, x3, y3, ec::slope(c, G, G),
                str(ec::dbl(c, G)).c_str());

    const P G2 = ec::dbl(c, G);
    num = f.sub(G.y, G2.y);
    den = f.sub(G.x, G2.x);
    inv = f.inv(den);
    l = f.mul(num, inv);
    x3 = f.sub(f.sub(f.sqr(l), G2.x), G.x);
    y3 = f.sub(f.mul(l, f.sub(G2.x, x3)), G2.y);
    std::printf("3G = 2G + G, (x1,y1) = 2G = %s, (x2,y2) = G = %s\n", str(G2).c_str(), str(G).c_str());
    std::printf("    num y2-y1 = %lu, den x2-x1 = %lu, inv(den) = %lu (den*inv = %lu), "
                "lambda = %lu\n", num, den, inv, f.mul(den, inv), l);
    std::printf("    x3 = lambda^2 - x1 - x2 = %lu, y3 = lambda(x1 - x3) - y1 = %lu -> (%lu,%lu); "
                "ec::slope %lu, ec::add %s\n", x3, y3, x3, y3, ec::slope(c, G2, G),
                str(ec::add(c, G2, G)).c_str());

    const P mG = ec::neg(c, G);
    std::printf("-G = %s, G + (-G) = %s, 18G = %s\n", str(mG).c_str(),
                str(ec::add(c, G, mG)).c_str(), str(ec::mul(c, 18, G)).c_str());
}

struct found {
    uint64_t p = 0, a = 0, b = 0, q = 0;
};

static found search(uint64_t h) {
    found best;
    for (uint64_t p = 17; p <= 47; ++p) {
        if (!is_prime(p)) continue;
        const F f(p);
        for (uint64_t a = 0; a < p; ++a)
            for (uint64_t b = 0; b < p; ++b) {
                if (disc(f, a, b) == 0) continue;
                const C c = ec::toy_curve(p, a, b, 0, 0, 0, h, "search");
                std::vector<P> pts = all_points(c);
                const uint64_t n = pts.size(), q = n / h;
                if (n % h || q % 2 == 0 || !is_prime(q) || q <= best.q) continue;
                bool cyclic = false;
                for (const P& pt : pts) cyclic = cyclic || order_of(c, pt, n) == n;
                if (cyclic) best = {p, a, b, q};
            }
    }
    return best;
}

static void curve2() {
    uint64_t h = 8;
    found s = search(h);
    if (!s.q) s = search(h = 4);
    if (!s.q) {
        std::printf("curve 2: none found\n");
        return;
    }
    const C c = ec::toy_curve(s.p, s.a, s.b, 0, 0, 0, h, "curve2");
    std::vector<P> pts = all_points(c);
    const uint64_t n = pts.size(), q = s.q;
    std::printf("curve 2: y^2 = x^3 + %lux + %lu over GF(%lu), #E = %lu = %lu * %lu (brute force)\n",
                s.a, s.b, s.p, n, h, q);
    std::map<uint64_t, int> dist;
    for (const P& pt : pts) ++dist[order_of(c, pt, n)];
    std::printf("order:  ");
    for (auto& [d, k] : dist) std::printf(" %4lu", d);
    std::printf("\npoints: ");
    for (auto& [d, k] : dist) std::printf(" %4d", k);
    std::printf("\ncyclic (some point has order %lu): %s\n", n, dist.count(n) ? "yes" : "no");
    int small = 0;
    std::set<std::pair<uint64_t, uint64_t>> hp;
    bool in_q = true;
    for (const P& pt : pts) {
        P r = ec::mul(c, h, pt);
        if (r.inf) ++small;
        hp.insert(r.inf ? std::make_pair(s.p, s.p) : std::make_pair(r.x, r.y));
        in_q = in_q && ec::mul(c, q, r).inf;
    }
    std::printf("points with order dividing h = %lu: %d\n", h, small);
    std::printf("distinct values of %lu*P over all %lu points: %zu (= q), q*(%lu*P) = O for all: %s\n",
                h, n, hp.size(), h, in_q ? "yes" : "no");
}

int main() {
    curve1();
    curve2();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra toy.cpp -o toy && ./toy
# -> curve 1: y^2 = x^3 + 2x + 2 over GF(17), G = (5,1)
# -> 4a^3 + 27b^2 mod 17 = 4 (non-zero: non-singular)
# -> squares mod 17: 0 1 2 4 8 9 13 15 16  (9 values)
# -> x =  0  rhs =  2  y:  6 11
# -> x =  1  rhs =  5  y: none
# -> x =  2  rhs = 14  y: none
# -> x =  3  rhs =  1  y:  1 16
# -> x =  4  rhs =  6  y: none
# -> x =  5  rhs =  1  y:  1 16
# -> x =  6  rhs =  9  y:  3 14
# -> x =  7  rhs =  2  y:  6 11
# -> x =  8  rhs =  3  y: none
# -> x =  9  rhs =  1  y:  1 16
# -> x = 10  rhs =  2  y:  6 11
# -> x = 11  rhs = 12  y: none
# -> x = 12  rhs =  3  y: none
# -> x = 13  rhs = 15  y:  7 10
# -> x = 14  rhs =  3  y: none
# -> x = 15  rhs =  7  y: none
# -> x = 16  rhs = 16  y:  4 13
# -> #E = 18 affine + 1 (O) = 19; ec::count_points = 19
# -> Hasse: 9.75 <= #E <= 26.25, 19 inside: yes
# ->  1G = (5,1)      2G = (6,3)      3G = (10,6)     4G = (3,1)      5G = (9,16)
# ->  6G = (16,13)    7G = (0,6)      8G = (13,7)     9G = (7,6)     10G = (7,11)
# -> 11G = (13,10)   12G = (0,11)    13G = (16,4)    14G = (9,1)     15G = (3,16)
# -> 16G = (10,11)   17G = (6,14)    18G = (5,16)    19G = O
# -> all 18 affine points reached: yes
# -> 2G: num 3x^2+a = 9, den 2y = 2, inv(den) = 9 (den*inv = 1), lambda = 13
# ->     x3 = lambda^2 - 2x = 6, y3 = lambda(x - x3) - y = 3 -> (6,3); ec::slope 13, ec::dbl (6,3)
# -> 3G = 2G + G, (x1,y1) = 2G = (6,3), (x2,y2) = G = (5,1)
# ->     num y2-y1 = 15, den x2-x1 = 16, inv(den) = 16 (den*inv = 1), lambda = 2
# ->     x3 = lambda^2 - x1 - x2 = 10, y3 = lambda(x1 - x3) - y1 = 6 -> (10,6); ec::slope 2, ec::add (10,6)
# -> -G = (5,16), G + (-G) = O, 18G = (5,16)
# -> curve 2: y^2 = x^3 + 2x + 1 over GF(43), #E = 56 = 8 * 7 (brute force)
# -> order:      1    2    4    7    8   14   28   56
# -> points:     1    1    2    6    4    6   12   24
# -> cyclic (some point has order 56): yes
# -> points with order dividing h = 8: 8
# -> distinct values of 8*P over all 56 points: 7 (= q), q*(8*P) = O for all: yes
```

</details>

Đọc output từ trên xuống:

- **Điều kiện không kỳ dị.** $4 \cdot 2^{3} + 27 \cdot 2^{2} = 140 \equiv 4 \pmod{17}$, khác 0.
- **Số điểm.** Modulo 17 có 8 số chính phương khác 0, vì $y$ và $-y$ có cùng bình phương. Với mỗi $x$, vế phải là số chính phương khác 0 thì có hai giá trị $y$, không chính phương thì không có $y$ nào. 9 giá trị $x$ cho hai $y$, nên có 18 điểm, cộng $\mathcal{O}$ là 19. Không $x$ nào có vế phải bằng 0, vì điểm $(x, 0)$ có bậc 2 mà 2 không chia hết 19. Hàm [`count_points()`](code/ec.hpp#L568-L609) của thư viện, dùng baby-step giant-step trong khoảng Hasse, cũng ra 19.
- **Cận Hasse.** $18 \pm 2\sqrt{17}$ cho khoảng từ 9.75 tới 26.25, và 19 nằm trong đó.
- **Các bội của $G$.** $19G = \mathcal{O}$, và $1G$ tới $18G$ đi qua đủ 18 điểm, mỗi điểm một lần. 19 là số nguyên tố, nên theo Lagrange mọi điểm khác $\mathcal{O}$ có bậc 19 và đều sinh ra cả nhóm.
- **$2G$ từng bước.** Tử số là $3 \cdot 5^{2} + 2 = 77 \equiv 9$, mẫu số là $2 \cdot 1 = 2$. Nghịch đảo của 2 là 9, vì $2 \cdot 9 = 18 \equiv 1$. Vậy $\lambda = 9 \cdot 9 = 81 \equiv 13$, $x_3 = 13^{2} - 2 \cdot 5 = 159 \equiv 6$ và $y_3 = 13 \cdot (5 - 6) - 1 = -14 \equiv 3$.
- **$3G = 2G + G$.** Tử số $1 - 3 \equiv 15$, mẫu số $5 - 6 \equiv 16$. $16 \equiv -1$ là nghịch đảo của chính nó, nên $\lambda = 15 \cdot 16 = 240 \equiv 2$, và $3G = (10, 6)$.
- **Điểm đối.** $-G = (5, 16)$ vì $-1 \equiv 16$. $18G = -G$ vì $19G = \mathcal{O}$.

Đường cong thứ hai, $y^{2} = x^{3} + 2x + 1$ trên $\mathbb{F}_{43}$, có $56 = 8 \cdot 7$ điểm. Nhóm của nó là nhóm cyclic, tức có một điểm sinh ra cả nhóm, như $G$ của đường cong thứ nhất. Dòng `cyclic` của output tìm thấy một điểm bậc 56 như vậy. Trong nhóm cyclic bậc 56, mỗi ước $d$ của 56 có đúng $\varphi(d)$ điểm bậc $d$, với $\varphi(d)$ là số các số từ 1 tới $d$ nguyên tố cùng nhau với $d$ (hàm Euler). Đó là các số 1, 1, 2, 6, 4, 6, 12, 24 cho $d$ = 1, 2, 4, 7, 8, 14, 28, 56, đúng như dòng `points` của output. Có 8 điểm với bậc chia hết 8, gọi là các điểm bậc nhỏ (small-order point). Nhân mọi điểm với cofactor $h = 8$ chỉ ra 7 giá trị, đúng nhóm con bậc $q = 7$. Curve25519 có cùng cấu trúc, với $h = 8$ và $q$ là một số nguyên tố 253 bit (mục 6.1). Mục 8.3 cho thấy các điểm bậc nhỏ gây ra điều gì, và vì sao X25519 làm khóa riêng thành bội của 8.

## 4. Nhân vô hướng

Khóa công khai là $Q = dG$ với $d$ dài khoảng 256 bit. Cộng $G$ với chính nó $d - 1$ lần là không làm được. Hai thuật toán dưới đây làm việc đó trong khoảng 256 bước, mỗi bước một hay hai phép cộng điểm, bằng cách đi qua các bit của $d$ từ bit cao xuống bit thấp.

### 4.1. Double-and-add

Double-and-add đọc các bit của $k$ từ bit cao nhất. Mỗi bit nhân đôi kết quả, và bit 1 thì cộng thêm $P$:

$$
R \leftarrow \mathcal{O}; \qquad \text{for } i = t-1 \text{ down to } 0: \quad R \leftarrow 2R, \quad \text{if } k_i = 1 \text{ then } R \leftarrow R + P
$$

$t$ là số bit của $k$, và $k_i$ là bit thứ $i$. Sau bước $i$, $R = \lfloor k / 2^{i} \rfloor P$, tức $P$ nhân với phần đầu của $k$ tính tới bit $i$. Cách này giống cách đọc một số nhị phân từ trái sang phải: mỗi bit mới nhân đôi giá trị cũ rồi cộng thêm bit đó. Với $k$ có $t$ bit, trong đó $w$ bit bằng 1, thuật toán làm $t - 1$ phép nhân đôi và $w - 1$ phép cộng có tính toán thật. Ở bit cao nhất, $R$ còn là $\mathcal{O}$, nên phép nhân đôi và phép cộng ở bit đó không tốn gì. Hàm [`mul()`](code/ec.hpp#L454-L467) của thư viện cài đúng vòng lặp này.

> Phép cộng chỉ chạy khi bit bằng 1. Vì vậy số phép tính, và cả thời gian chạy, phụ thuộc vào khóa riêng. Mục 9.2 đo điều này.

### 4.2. Montgomery ladder

Montgomery ladder giữ hai điểm $R_0$ và $R_1$ sao cho luôn có $R_1 - R_0 = P$. Mỗi bit làm đúng một phép cộng và một phép nhân đôi. Hai nhánh chỉ khác nhau ở chỗ kết quả được ghi vào đâu:

$$
(R_0, R_1) \leftarrow \begin{cases} (2R_0, \; R_0 + R_1) & \text{if } k_i = 0 \\ (R_0 + R_1, \; 2R_1) & \text{if } k_i = 1 \end{cases}
$$

Cả hai nhánh giữ hiệu $R_1 - R_0 = P$. Nhánh đầu có $(R_0 + R_1) - 2R_0 = R_1 - R_0$, nhánh sau có $2R_1 - (R_0 + R_1) = R_1 - R_0$. $R_0$ đi qua đúng các giá trị của $R$ trong double-and-add. Hiệu cố định $R_1 - R_0 = P$ là điều cho phép tính phép cộng chỉ bằng tọa độ x ([Montgomery 1987, mục 10.3.1](https://doi.org/10.1090/S0025-5718-1987-0866113-7)), cách X25519 dùng ở mục 6.3. Hình dưới vẽ hai nhánh, và vết của $k = 13$ trên đường cong nhỏ của mục 3.3:

<p align="center">
  <img src="images/montgomery_ladder.svg" alt="Montgomery ladder: bit 0 cho R0 thành 2R0 và R1 thành R0 + R1, bit 1 cho R0 thành R0 + R1 và R1 thành 2R1, hiệu R1 - R0 luôn bằng P. Vết của k = 13 = 01101 qua 5 bậc: R0 lần lượt là O, G, 3G, 6G, 13G và R1 là G, 2G, 4G, 7G, 14G, với tọa độ trên đường cong y^2 = x^3 + 2x + 2 trên F_17">
</p>

Thư viện cài ladder trong [`mul_ladder()`](code/ec.hpp#L469-L484), với số bit cố định do người gọi đưa vào. Bản này đổi chỗ $R_0$ và $R_1$ bằng một lệnh `if`, và các phép cộng gặp $\mathcal{O}$ thì trả về ngay. Vì vậy nó chưa phải code thời gian hằng (mục 9.2).

Chương trình dưới đây chạy hai thuật toán trên đường cong nhỏ với $k = 13$, rồi trên P-256 với một khóa 251 bit, so với OpenSSL. Nó đếm phép tính trên trường bằng một kiểu trường bọc ngoài `fp256`, và chạy thêm một bản double-and-add trong tọa độ Jacobian để so (mục 4.3):

<details>
<summary>Code</summary>

```cpp
// Scalar multiplication: double-and-add and the Montgomery ladder traced on a
// toy curve, then their cost on P-256 counted in field operations, against
// Jacobian coordinates (EFD dbl-2001-b and madd-2007-bl). Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra scalar.cpp -o scalar -lcrypto && ./scalar
// The scalar d comes from std::mt19937_64 seed 1: never generate real keys so.

#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/obj_mac.h>

#include <cstdio>
#include <string>
#include <vector>

#include "code/ec.hpp"

struct counts {
    uint64_t addsub = 0, mul = 0, sqr = 0, inv = 0, inv_mul = 0, inv_sqr = 0;
};

// Forwards every operation to F and counts add/sub/neg, mul, sqr and inv.
// inv is Fermat a^(p-2) by left-to-right square-and-multiply through the
// counted mul/sqr, starting from a at the top bit of p - 2.
template <class F>
struct counting {
    using elem = typename F::elem;
    F base;
    mutable counts n;
    mutable bool in_inv = false;

    explicit counting(const F& f) : base(f) {}

    ec::u256 modulus() const { return base.modulus(); }
    size_t bytes() const { return base.bytes(); }
    elem zero() const { return base.zero(); }
    elem one() const { return base.one(); }
    elem from(const ec::u256& x) const { return base.from(x); }
    ec::u256 to_int(const elem& a) const { return base.to_int(a); }
    bool eq(const elem& a, const elem& b) const { return base.eq(a, b); }
    bool is_zero(const elem& a) const { return base.is_zero(a); }
    elem pow(const elem& a, const ec::u256& e) const { return base.pow(a, e); }

    elem add(const elem& a, const elem& b) const { ++n.addsub; return base.add(a, b); }
    elem sub(const elem& a, const elem& b) const { ++n.addsub; return base.sub(a, b); }
    elem neg(const elem& a) const { ++n.addsub; return base.neg(a); }
    elem mul(const elem& a, const elem& b) const {
        ++n.mul;
        n.inv_mul += in_inv;
        return base.mul(a, b);
    }
    elem sqr(const elem& a) const {
        ++n.sqr;
        n.inv_sqr += in_inv;
        return base.sqr(a);
    }
    elem inv(const elem& a) const {
        ++n.inv;
        in_inv = true;
        ec::u256 e;
        ec::sub_to(e, modulus(), ec::u256(2));
        elem r = a;
        for (int i = e.bits() - 2; i >= 0; --i) {
            r = sqr(r);
            if (e.bit(i)) r = mul(r, a);
        }
        in_inv = false;
        return r;
    }
};

using cf = counting<ec::fp256>;
using cpt = ec::point<cf>;

// Jacobian coordinates: (X, Y, Z) stands for (X/Z^2, Y/Z^3).
struct jac {
    cf::elem X, Y, Z;
    bool inf = true;
};

// EFD g1p/auto-shortw-jacobian-3, "dbl-2001-b" (a = -3), followed literally.
jac dbl_2001_b(const ec::curve<cf>& c, const jac& p) {
    if (p.inf) return p;
    const cf& f = c.f;
    cf::elem delta = f.sqr(p.Z);
    cf::elem gamma = f.sqr(p.Y);
    cf::elem beta = f.mul(p.X, gamma);
    cf::elem t = f.mul(f.sub(p.X, delta), f.add(p.X, delta));
    cf::elem alpha = f.add(f.add(t, t), t);
    cf::elem beta4 = f.add(beta, beta);
    beta4 = f.add(beta4, beta4);
    cf::elem beta8 = f.add(beta4, beta4);
    jac r;
    r.inf = false;
    r.X = f.sub(f.sqr(alpha), beta8);
    r.Z = f.sub(f.sub(f.sqr(f.add(p.Y, p.Z)), gamma), delta);
    cf::elem g8 = f.sqr(gamma);
    g8 = f.add(g8, g8);
    g8 = f.add(g8, g8);
    g8 = f.add(g8, g8);
    r.Y = f.sub(f.mul(alpha, f.sub(beta4, r.X)), g8);
    return r;
}

// EFD g1p/auto-shortw-jacobian-3, "madd-2007-bl" (Z2 = 1), followed literally.
// Assumes p != +-q, which never happens for the scalar below.
jac madd_2007_bl(const ec::curve<cf>& c, const jac& p, const cpt& q) {
    if (p.inf) return jac{q.x, q.y, c.f.one(), false};
    const cf& f = c.f;
    cf::elem Z1Z1 = f.sqr(p.Z);
    cf::elem U2 = f.mul(q.x, Z1Z1);
    cf::elem S2 = f.mul(f.mul(q.y, p.Z), Z1Z1);
    cf::elem H = f.sub(U2, p.X);
    cf::elem HH = f.sqr(H);
    cf::elem I = f.add(HH, HH);
    I = f.add(I, I);
    cf::elem J = f.mul(H, I);
    cf::elem r = f.sub(S2, p.Y);
    r = f.add(r, r);
    cf::elem V = f.mul(p.X, I);
    jac o;
    o.inf = false;
    o.X = f.sub(f.sub(f.sqr(r), J), f.add(V, V));
    cf::elem y1j = f.mul(p.Y, J);
    o.Y = f.sub(f.mul(r, f.sub(V, o.X)), f.add(y1j, y1j));
    o.Z = f.sub(f.sub(f.sqr(f.add(p.Z, H)), Z1Z1), HH);
    return o;
}

// One inversion: x = X / Z^2, y = Y / Z^3.
cpt to_affine(const ec::curve<cf>& c, const jac& p) {
    if (p.inf) return cpt{};
    const cf& f = c.f;
    cf::elem zi = f.inv(p.Z);
    cf::elem zi2 = f.sqr(zi);
    return cpt{f.mul(p.X, zi2), f.mul(p.Y, f.mul(zi2, zi)), false};
}

int popcount(const ec::u256& x) {
    int w = 0;
    for (int i = 0; i < 256; ++i) w += x.bit(i);
    return w;
}

std::string cost(const counts& a, const counts& b) {
    std::string s;
    auto term = [&](uint64_t v, const char* unit) {
        if (v) s += (s.empty() ? "" : " + ") + std::to_string(v) + unit;
    };
    term(b.inv - a.inv, "I");
    term((b.mul - b.inv_mul) - (a.mul - a.inv_mul), "M");
    term((b.sqr - b.inv_sqr) - (a.sqr - a.inv_sqr), "S");
    term(b.addsub - a.addsub, "A");
    return s;
}

std::string toy(const ec::curve<ec::fp64>& c, const ec::point<ec::fp64>& p) {
    if (p.inf) return "O";
    return "(" + std::to_string(c.f.to_int(p.x).w[0]) + ", " +
           std::to_string(c.f.to_int(p.y).w[0]) + ")";
}

void part_a() {
    auto c = ec::toy_curve(17, 2, 2, 5, 1, 19, 1);
    const ec::u256 k = 13;
    std::printf("Part A: y^2 = x^3 + 2x + 2 over GF(17), G = (5, 1), n = 19, k = 13 = 1101b\n");
    using tpt = ec::point<ec::fp64>;
    std::printf("mul (double-and-add)  i bit ops      k>>i  R = [k>>i]G\n");
    auto a = ec::mul(c, k, c.G, [&](int i, int bit, const tpt& r) {
        std::printf("%22d  %d  %-7s  %4d  %s\n", i, bit, bit ? "dbl+add" : "dbl", 13 >> i, toy(c, r).c_str());
    });
    std::printf("mul_ladder (5 bits)   i bit k>>i  R0        R1        R1 - R0 = G\n");
    auto b = ec::mul_ladder(c, k, c.G, c.n.bits(), [&](int i, int bit, const tpt& r0, const tpt& r1) {
        bool ok = ec::same(c, ec::add(c, r1, ec::neg(c, r0)), c.G);
        std::printf("%22d  %d  %4d  %-8s  %-8s  %s\n", i, bit, 13 >> i, toy(c, r0).c_str(), toy(c, r1).c_str(),
                    ok ? "yes" : "no");
    });
    std::printf("13G: mul = %s, ladder = %s, equal: %s\n", toy(c, a).c_str(), toy(c, b).c_str(),
                ec::same(c, a, b) ? "yes" : "no");
}

std::vector<uint8_t> openssl_mul(const ec::u256& d) {
    EC_GROUP* g = EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1);
    EC_POINT* q = EC_POINT_new(g);
    uint8_t db[32];
    d.to_bytes(db, 32);
    BIGNUM* bn = BN_bin2bn(db, 32, nullptr);
    std::vector<uint8_t> out(65);
    if (!EC_POINT_mul(g, q, bn, nullptr, nullptr, nullptr) ||
        EC_POINT_point2oct(g, q, POINT_CONVERSION_UNCOMPRESSED, out.data(), out.size(), nullptr) != 65)
        out.clear();
    BN_free(bn);
    EC_POINT_free(q);
    EC_GROUP_free(g);
    return out;
}

void part_b() {
    const auto base = ec::p256();
    const ec::fp256& bf = base.f;
    auto c = ec::make_curve(cf(bf), bf.to_int(base.a), bf.to_int(base.b), bf.to_int(base.G.x),
                            bf.to_int(base.G.y), base.n, base.h, base.name);

    std::mt19937_64 rng(1);
    ec::u256 d;
    for (auto& w : d.w) w = rng();
    if (!(d < c.n)) ec::sub_to(d, d, c.n);

    struct row {
        uint64_t dbl = 0, add = 0;
        counts n;
    } m, l, j;

    c.f.n = {};
    cpt prev;
    cpt q1 = ec::mul(c, d, c.G, [&](int, int bit, const cpt& r) {
        if (!prev.inf) {
            ++m.dbl;
            m.add += bit;
        }
        prev = r;
    });
    m.n = c.f.n;

    c.f.n = {};
    cpt p0, p1 = c.G;
    cpt q2 = ec::mul_ladder(c, d, c.G, 256, [&](int, int bit, const cpt& r0, const cpt& r1) {
        l.add += !p0.inf && !p1.inf;
        l.dbl += !(bit ? p1 : p0).inf;
        p0 = r0;
        p1 = r1;
    });
    l.n = c.f.n;

    c.f.n = {};
    jac r;
    for (int i = d.bits() - 1; i >= 0; --i) {
        if (!r.inf) ++j.dbl;
        r = dbl_2001_b(c, r);
        if (d.bit(i)) {
            if (!r.inf) ++j.add;
            r = madd_2007_bl(c, r, c.G);
        }
    }
    cpt q3 = to_affine(c, r);
    j.n = c.f.n;

    std::vector<uint8_t> enc = ec::encode(c, q1), ossl = openssl_mul(d);
    std::string hex = ec::to_hex(enc);
    std::printf("\nPart B: P-256, d from std::mt19937_64 seed 1, minus n if >= n\n");
    std::printf("d   = %s\n", d.hex().c_str());
    std::printf("Q.x = %s\n", hex.substr(2, 64).c_str());
    std::printf("Q.y = %s\n", hex.substr(66, 64).c_str());
    std::printf("mul = ladder = OpenSSL: %s;  Jacobian = Q: %s\n",
                ec::same(c, q1, q2) && enc == ossl ? "yes" : "no", ec::same(c, q1, q3) ? "yes" : "no");

    ec::u256 pm2;
    ec::sub_to(pm2, c.f.modulus(), ec::u256(2));
    std::printf("d: bit length %d, popcount %d;  p - 2: bit length %d, popcount %d\n", d.bits(),
                popcount(d), pm2.bits(), popcount(pm2));

    counts z0 = c.f.n;
    c.f.inv(c.G.x);
    counts one{0, c.f.n.mul - z0.mul, c.f.n.sqr - z0.sqr};
    std::printf("one inversion a^(p-2) = %s\n\n", cost(counts{}, one).c_str());

    std::printf("%-26s %12s %12s %12s\n", "", "mul", "mul_ladder", "Jacobian");
    auto line = [](const char* name, uint64_t a, uint64_t b, uint64_t cc) {
        std::printf("%-26s %12lu %12lu %12lu\n", name, (unsigned long)a, (unsigned long)b,
                    (unsigned long)cc);
    };
    line("point doublings", m.dbl, l.dbl, j.dbl);
    line("point additions", m.add, l.add, j.add);
    line("field inversions (I)", m.n.inv, l.n.inv, j.n.inv);
    line("multiplications (M)", m.n.mul, l.n.mul, j.n.mul);
    line("squarings (S)", m.n.sqr, l.n.sqr, j.n.sqr);
    line("additions/subtractions (A)", m.n.addsub, l.n.addsub, j.n.addsub);
    auto share = [](const counts& n) { return 100.0 * (n.inv_mul + n.inv_sqr) / (n.mul + n.sqr); };
    std::printf("%-26s %11.1f%% %11.1f%% %11.1f%%\n", "M+S inside inversions", share(m.n), share(l.n),
                share(j.n));

    cpt g2 = ec::dbl(c, c.G);
    jac jg{c.G.x, c.G.y, c.f.one(), false};
    counts s0 = c.f.n;
    ec::dbl(c, g2);
    counts s1 = c.f.n;
    ec::add(c, g2, c.G);
    counts s2 = c.f.n;
    jac j2 = dbl_2001_b(c, jg);
    counts s3 = c.f.n;
    madd_2007_bl(c, j2, c.G);
    counts s4 = c.f.n;
    to_affine(c, j2);
    counts s5 = c.f.n;
    std::printf("\ncounted cost of one call (I counted apart from M and S)\n");
    std::printf("  affine ec::dbl   %s\n", cost(s0, s1).c_str());
    std::printf("  affine ec::add   %s\n", cost(s1, s2).c_str());
    std::printf("  dbl-2001-b       %s\n", cost(s2, s3).c_str());
    std::printf("  madd-2007-bl     %s\n", cost(s3, s4).c_str());
    std::printf("  to affine        %s\n", cost(s4, s5).c_str());
    const uint64_t ms = m.n.mul + m.n.sqr, js = j.n.mul + j.n.sqr;
    std::printf("M: %lu / %lu = %.1fx;  M+S: %lu / %lu = %.1fx  (mul / Jacobian)\n", (unsigned long)m.n.mul,
                (unsigned long)j.n.mul, double(m.n.mul) / double(j.n.mul), (unsigned long)ms, (unsigned long)js,
                double(ms) / double(js));
}

int main() {
    part_a();
    part_b();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra scalar.cpp -o scalar -lcrypto && ./scalar
# -> Part A: y^2 = x^3 + 2x + 2 over GF(17), G = (5, 1), n = 19, k = 13 = 1101b
# -> mul (double-and-add)  i bit ops      k>>i  R = [k>>i]G
# ->                      3  1  dbl+add     1  (5, 1)
# ->                      2  1  dbl+add     3  (10, 6)
# ->                      1  0  dbl         6  (16, 13)
# ->                      0  1  dbl+add    13  (16, 4)
# -> mul_ladder (5 bits)   i bit k>>i  R0        R1        R1 - R0 = G
# ->                      4  0     0  O         (5, 1)    yes
# ->                      3  1     1  (5, 1)    (6, 3)    yes
# ->                      2  1     3  (10, 6)   (3, 1)    yes
# ->                      1  0     6  (16, 13)  (0, 6)    yes
# ->                      0  1    13  (16, 4)   (9, 1)    yes
# -> 13G: mul = (16, 4), ladder = (16, 4), equal: yes
# ->
# -> Part B: P-256, d from std::mt19937_64 seed 1, minus n if >= n
# -> d   = 0561d8057935c08e7382d1e77ae6459a22eb92502318fa4e2245bd5fbb686f68
# -> Q.x = 39d321787099b3e8f1cb2ddcd7f52f5fa5ebeb2d90bcdc8c59254c7989c52057
# -> Q.y = 59cef5d6d90a48e0eb9adb24d7c5862728ff5fd45ef0ccbea2fa4e168d9540e7
# -> mul = ladder = OpenSSL: yes;  Jacobian = Q: yes
# -> d: bit length 251, popcount 123;  p - 2: bit length 256, popcount 128
# -> one inversion a^(p-2) = 127M + 255S
# ->
# ->                                     mul   mul_ladder     Jacobian
# -> point doublings                     250          251          250
# -> point additions                     122          250          122
# -> field inversions (I)                372          501            1
# -> multiplications (M)               47988        64629         1734
# -> squarings (S)                     95482       128507         1994
# -> additions/subtractions (A)         2732         3508         5708
# -> M+S inside inversions             99.0%        99.1%        10.2%
# ->
# -> counted cost of one call (I counted apart from M and S)
# ->   affine ec::dbl   1I + 2M + 2S + 8A
# ->   affine ec::add   1I + 2M + 1S + 6A
# ->   dbl-2001-b       3M + 5S + 16A
# ->   madd-2007-bl     7M + 4S + 14A
# ->   to affine        1I + 3M + 1S
# -> M: 47988 / 1734 = 27.7x;  M+S: 143470 / 3728 = 38.5x  (mul / Jacobian)
```

</details>

Phần A cho thấy hai thuật toán đi qua cùng các bội $1G, 3G, 6G, 13G$, tức $G$ nhân với các số nhị phân 1, 11, 110 và 1101. Double-and-add chỉ nhân đôi mà không cộng ở bit $i = 1$, bit duy nhất bằng 0 của 1101. Ladder chạy đủ 5 bậc, kể cả bit 0 ở đầu, và cột cuối kiểm $R_1 - R_0 = G$ ở mọi bậc. Phần B cho thấy double-and-add, ladder và OpenSSL `EC_POINT_mul` ra cùng điểm $dG$ trên P-256.

### 4.3. Chi phí trên trường

Bảng ở cuối output đếm phép tính trên trường cho $d$ dài 251 bit, có 123 bit bằng 1. M là một phép nhân và S là một phép bình phương trên trường:

- **Số phép cộng điểm.** Double-and-add làm 250 phép nhân đôi và 122 phép cộng, đúng $t - 1$ và $w - 1$. Ladder chạy đủ 256 bậc. 5 bậc đầu ứng với 5 bit 0 ở đầu của $d$: khi đó $R_0 = \mathcal{O}$, nên cả phép nhân đôi lẫn phép cộng đều không tốn gì. Ở bậc của bit 1 cao nhất, phép cộng $R_0 + R_1$ vẫn gặp $\mathcal{O}$, nên chỉ phép nhân đôi $2R_1$ tốn. 250 bậc còn lại mỗi bậc tốn một phép cộng và một phép nhân đôi. Tổng là 251 phép nhân đôi và 250 phép cộng.
- **Nghịch đảo chiếm 99%.** Mỗi phép cộng hay nhân đôi trong tọa độ affine $(x, y)$ tốn một nghịch đảo, cộng thêm 2M + 1S hay 2M + 2S. Nghịch đảo Fermat $a^{p-2}$ đi qua 256 bit của $p - 2$, trong đó 128 bit bằng 1, nên tốn 255S + 127M. 372 lần nghịch đảo vì vậy chiếm 99% số phép nhân và bình phương của double-and-add.
- **Tọa độ Jacobian.** Điểm được viết thành $(X : Y : Z)$ với $x = X / Z^{2}$ và $y = Y / Z^{3}$. Công thức cộng và nhân đôi khi đó không cần phép chia, và chỉ cần một nghịch đảo ở cuối để đổi về $(x, y)$. Với $a = -3$, công thức nhân đôi "dbl-2001-b" tốn 3M + 5S. Phép cộng với một điểm affine, công thức "madd-2007-bl", tốn 7M + 4S ([Explicit-Formulas Database, shortw-jacobian-3](https://hyperelliptic.org/EFD/g1p/auto-shortw-jacobian-3.html)). Cả phép nhân vô hướng còn 1734M + 1994S và 1 nghịch đảo, ít hơn bản affine 27.7 lần về số phép nhân.
- **Ca đặc biệt của công thức cộng.** Công thức madd-2007-bl không xét hai điểm cùng hoành độ. Khi $R = \pm G$, giá trị $H = U_2 - X_1$ trong công thức bằng 0 ([EFD, madd-2007-bl](https://hyperelliptic.org/EFD/g1p/auto-shortw-jacobian-3.html#addition-madd-2007-bl)). Với $R = G$, kết quả là $(0 : 0 : 0)$, không phải điểm nào, trong khi đúng ra phải là $2G$. Double-and-add với $1 \le d < n$ không gặp ca này: mỗi lần cộng có $R = mG$ với $2 \le m \le n - 2$. Phép nhân có cửa sổ (window) hay phép tính $aG + bQ$ thì phải tự kiểm ca này.

P-256 chọn $a = -3$ để phép nhân đôi trong tọa độ Jacobian rẻ hơn. SP 800-186 viết rằng giá trị đó cho phép tối ưu luật nhóm khi cài bằng tọa độ projective ([SP 800-186 phụ lục C.2.1.1](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-186.pdf#page=47)). Cụ thể, tử số của $\lambda$ khi nhân đôi trong tọa độ Jacobian là $3X^{2} + aZ^{4}$, và với $a = -3$ nó bằng $3(X - Z^{2})(X + Z^{2})$. Một phép nhân thay cho hai phép bình phương $X^{2}$, $Z^{4}$ và một phép nhân với $a$. Thư viện của note giữ tọa độ affine cho dễ đọc, nên chậm hơn OpenSSL khoảng 180 lần (mục 9.1).

## 5. Đường cong P-256

P-256 là đường cong dạng Weierstrass ngắn trên một trường nguyên tố 256 bit, định nghĩa trong [SP 800-186 mục 3.2.1.3](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-186.pdf#page=21). SEC 2 gọi nó là secp256r1 ([SEC 2 mục 2.4.2](https://www.secg.org/sec2-v2.pdf#page=13)), và ghi rằng ANSI X9.62 gọi đường cong này là prime256v1 ([SEC 2 phụ lục A.2](https://www.secg.org/sec2-v2.pdf#page=33)). Các tham số trong SEC 2 trùng với SP 800-186, gồm cả $b$, $G$, $n$ và seed. TLS gọi nó là nhóm secp256r1 (mục 11).

### 5.1. Tham số

Bảng dưới liệt kê các tham số. Giá trị hex đầy đủ nằm ở output của lab ngay sau:

<div align="center">

| Tham số | Ý nghĩa | Giá trị |
|:---|:---|:---|
| $p$ | Số nguyên tố của trường | $2^{256} - 2^{224} + 2^{192} + 2^{96} - 1$ |
| $a$ | Hệ số của $x$ | $-3$, tức $p - 3$ |
| $b$ | Hệ số tự do | `5ac635d8...27d2604b` |
| $G = (G_x, G_y)$ | Điểm sinh | `6b17d1f2...d898c296`, `4fe342e2...37bf51f5` |
| $n$ | Bậc của $G$, số nguyên tố | `ffffffff00000000...fc632551` |
| $h$ | Cofactor | 1 |
| Seed | Đầu vào của SHA-1 để sinh $b$ | `c49d3608...819f7e90` |

</div>

Chương trình dưới đây kiểm từng tham số thay vì chép chúng. Nó so `ec::p256()` với tham số có sẵn trong OpenSSL và với text của SP 800-186, rồi kiểm $p$ và $n$ là số nguyên tố. Sau đó nó dùng cận Hasse để suy ra $h = 1$, phân tích số điểm của twist và tính lại $b$ từ seed. Twist là một đường cong đi cặp với $E$, định nghĩa ở nhóm 6 của output:

<details>
<summary>Code</summary>

```cpp
// Checks the P-256 domain parameters of ec::p256() instead of trusting them:
// against OpenSSL's built-in curve, against the text of SP 800-186 section
// 3.2.1.3, and against the properties the standard claims (p and n prime,
// #E = n, twist order 3*5*13*179*n1, b derived from the published seed).
// The SP 800-186 text is pdftotext -layout output of the NIST PDF.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra params.cpp -o params -lcrypto && ./params sp800-186.txt
#include <cctype>
#include <cstdio>
#include <fstream>
#include <map>
#include <regex>
#include <string>
#include <vector>

#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>

#include "code/ec.hpp"

static BN_CTX* ctx;

// A BIGNUM that frees itself.
struct Bn {
    BIGNUM* v = BN_new();
    Bn() = default;
    explicit Bn(const std::string& hex) { BN_hex2bn(&v, hex.c_str()); }
    Bn(const Bn&) = delete;
    Bn& operator=(const Bn&) = delete;
    ~Bn() { BN_free(v); }
    operator BIGNUM*() const { return v; }
};

static std::string hex(const BIGNUM* x) {
    char* s = BN_bn2hex(x);
    std::string r(s);
    OPENSSL_free(s);
    for (char& ch : r) ch = char(std::tolower((unsigned char)ch));
    while (r.size() > 1 && r[0] == '0') r.erase(0, 1);
    return r;
}

static const char* yes(bool ok) { return ok ? "yes" : "NO"; }

// Which square root r is: x itself, p - x, or neither.
static const char* which_root(const BIGNUM* r, const BIGNUM* x, const BIGNUM* p, const char* name_x,
                              const char* name_minus_x) {
    BIGNUM* minus_x = BN_new();
    BN_sub(minus_x, p, x);
    const char* out = "neither";
    if (BN_cmp(r, x) == 0) out = name_x;
    else if (BN_cmp(r, minus_x) == 0) out = name_minus_x;
    BN_free(minus_x);
    return out;
}

// Section 3.2.1.3 of SP 800-186: for each label (p, n, tr, a, b, Gx, Gy,
// Seed, c) the hex digits after the first "0x" of that entry; for h, the
// decimal value.
static std::map<std::string, std::string> read_sp800_186(const char* path) {
    std::ifstream in(path);
    std::string line, label, all;
    std::map<std::string, std::string> text;
    bool inside = false;
    const std::regex entry("^(p|h|n|tr|a|b|Gx|Gy|Seed|c):(.*)");
    std::smatch m;
    while (std::getline(in, line)) {
        if (line.rfind("3.2.1.3.", 0) == 0) inside = true;
        else if (line.rfind("3.2.1.4.", 0) == 0) break;
        if (!inside) continue;
        if (std::regex_match(line, m, entry)) {
            label = m[1];
            text[label] = m[2];
        } else if (!label.empty()) {
            text[label] += "\n" + line;
        }
    }
    std::map<std::string, std::string> out;
    const std::regex hexrun("0x([0-9a-fA-F \n]+)"), number("([0-9]+)");
    for (auto& [k, t] : text) {
        std::string digits;
        if (std::regex_search(t, m, hexrun)) {
            for (char ch : std::string(m[1])) if (std::isxdigit((unsigned char)ch)) digits += ch;
        } else if (std::regex_search(t, m, number)) {
            Bn d;
            BN_dec2bn(&d.v, std::string(m[1]).c_str());
            digits = hex(d);
        }
        out[k] = digits;
    }
    return out;
}

// floor(sqrt(x)) by Newton's method.
static void isqrt(BIGNUM* r, const BIGNUM* x) {
    Bn y;
    BN_zero(r);
    BN_set_bit(r, (BN_num_bits(x) + 1) / 2);
    for (;;) {
        BN_div(y, nullptr, x, r, ctx);
        BN_add(y, y, r);
        BN_rshift1(y, y);
        if (BN_cmp(y, r) >= 0) return;
        BN_copy(r, y);
    }
}

static void sha1(const std::vector<unsigned char>& in, BIGNUM* out) {
    unsigned char md[20];
    unsigned int len = 0;
    EVP_Digest(in.data(), in.size(), md, &len, EVP_sha1(), nullptr);
    BN_bin2bn(md, int(len), out);
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s sp800-186.txt\n", argv[0]);
        return 1;
    }
    ctx = BN_CTX_new();
    const ec::curve<ec::fp256> c = ec::p256();
    const ec::fp256& f = c.f;
    std::map<std::string, std::string> sp = read_sp800_186(argv[1]);

    // 1. ec::p256() against OpenSSL and against the SP 800-186 text.
    EC_GROUP* g = EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1);
    Bn op, oa, ob, ogx, ogy;
    EC_GROUP_get_curve(g, op, oa, ob, ctx);
    EC_POINT_get_affine_coordinates(g, EC_GROUP_get0_generator(g), ogx, ogy, ctx);
    struct Row {
        const char* name;
        ec::u256 mine;
        const BIGNUM* ossl;
    } rows[] = {
        {"p", f.p, op},
        {"a", f.to_int(c.a), oa},
        {"b", f.to_int(c.b), ob},
        {"Gx", f.to_int(c.G.x), ogx},
        {"Gy", f.to_int(c.G.y), ogy},
        {"n", c.n, EC_GROUP_get0_order(g)},
        {"h", c.h, EC_GROUP_get0_cofactor(g)},
    };
    std::printf("1. ec::p256()                                                          OpenSSL  SP 800-186\n");
    for (const Row& r : rows) {
        Bn mine(r.mine.hex()), text(sp[r.name]);
        std::printf("%-2s %s  %-7s  %s\n", r.name, r.mine.hex().c_str(), yes(BN_cmp(mine, r.ossl) == 0),
                    yes(!sp[r.name].empty() && BN_cmp(mine, text) == 0));
    }

    // 2. The shape of p.
    Bn p(f.p.hex()), a(f.to_int(c.a).hex()), b(f.to_int(c.b).hex()), n(c.n.hex());
    Bn gx(f.to_int(c.G.x).hex()), gy(f.to_int(c.G.y).hex());
    Bn form, t1;
    BN_set_bit(form, 256);
    BN_set_bit(t1, 224);
    BN_sub(form, form, t1);
    BN_zero(t1);
    BN_set_bit(t1, 192);
    BN_add(form, form, t1);
    BN_zero(t1);
    BN_set_bit(t1, 96);
    BN_add(form, form, t1);
    BN_sub_word(form, 1);
    BN_sub(t1, p, a);
    std::printf("2. p = 2^256 - 2^224 + 2^192 + 2^96 - 1: %s, p mod 4 = %lu, a = p - 3: %s\n",
                yes(BN_cmp(form, p) == 0), (unsigned long)BN_mod_word(p, 4), yes(BN_is_word(t1, 3)));
    Bn e, rhs, root;
    BN_copy(e, p);
    BN_add_word(e, 1);
    BN_rshift(e, e, 2);
    BN_mod_sqr(rhs, gx, p, ctx);
    BN_mod_add(rhs, rhs, a, p, ctx);
    BN_mod_mul(rhs, rhs, gx, p, ctx);
    BN_mod_add(rhs, rhs, b, p, ctx);
    BN_mod_exp(root, rhs, e, p, ctx);
    std::printf("   p = 3 mod 4: sqrt(x) = x^((p+1)/4); (Gx^3 + a Gx + b)^((p+1)/4) mod p = %s\n",
                which_root(root, gy, p, "Gy", "p - Gy"));

    // 3. Primality. BN_check_prime does trial division and at least 64
    // Miller-Rabin rounds for numbers up to 2048 bits (BN_generate_prime(3)).
    std::printf("3. BN_check_prime(p) = %d, BN_check_prime(n) = %d\n", BN_check_prime(p, ctx, nullptr),
                BN_check_prime(n, ctx, nullptr));

    // 4. The generator.
    ec::u256 nm1;
    ec::sub_to(nm1, c.n, ec::u256(1));
    std::printf("4. G on curve: %s, n*G = O: %s, (n-1)*G = -G: %s\n", yes(ec::on_curve(c, c.G)),
                yes(ec::mul(c, c.n, c.G).inf), yes(ec::same(c, ec::mul(c, nm1, c.G), ec::neg(c, c.G))));

    // 5. Hasse: |#E - (p + 1)| <= 2 sqrt(p). 4p is not a square, so with
    // s = floor(2 sqrt(p)) = floor(sqrt(4p)), an integer m satisfies
    // m <= 2 sqrt(p) iff m <= s, and m > 2 sqrt(p) iff m > s.
    Bn p1, t, s, four_p, hi, twice_n, gap;
    BN_copy(p1, p);
    BN_add_word(p1, 1);
    BN_sub(t, p1, n);
    BN_lshift(four_p, p, 2);
    isqrt(s, four_p);
    std::printf("5. t = p + 1 - n = %s (%d bits), = tr in SP 800-186: %s\n", hex(t).c_str(), BN_num_bits(t),
                yes(BN_cmp(t, Bn(sp["tr"])) == 0));
    std::printf("   s = floor(2 sqrt(p)) = %s (%d bits)\n", hex(s).c_str(), BN_num_bits(s));
    const bool inside = BN_ucmp(t, s) <= 0;
    std::printf("   |t| <= s, so n is in [p + 1 - s, p + 1 + s]: %s\n", yes(inside));
    BN_add(hi, p1, s);
    BN_lshift1(twice_n, n);
    BN_sub(gap, twice_n, hi);
    const bool above = !BN_is_negative(gap) && !BN_is_zero(gap);
    std::printf("   2n (%d bits) - (p + 1 + s) (%d bits) = %d-bit number > 0: %s\n", BN_num_bits(twice_n),
                BN_num_bits(hi), BN_num_bits(gap), yes(above));
    std::printf("   n is the only multiple of n in the interval, so #E = n and h = 1: %s\n", yes(inside && above));

    // 6. The quadratic twist has p + 1 + t = 2(p + 1) - n points.
    Bn tw, rest;
    BN_lshift1(tw, p1);
    BN_sub(tw, tw, n);
    BN_copy(rest, tw);
    const unsigned limit = 1000000;
    std::vector<bool> composite(limit);
    std::string factors;
    unsigned primes = 0;
    unsigned long h1 = 1;
    for (unsigned q = 2; q < limit; ++q) {
        if (composite[q]) continue;
        ++primes;
        for (unsigned long long k = (unsigned long long)q * q; k < limit; k += q) composite[k] = true;
        while (BN_mod_word(rest, q) == 0) {
            BN_div_word(rest, q);
            factors += " " + std::to_string(q);
            h1 *= q;
        }
    }
    std::printf("6. #E' = 2(p + 1) - n = %s (%d bits)\n", hex(tw).c_str(), BN_num_bits(tw));
    std::printf("   trial division by the %u primes below 10^6:%s, h1 = %lu\n", primes, factors.c_str(), h1);
    std::printf("   n1 = #E' / h1 = %s\n", hex(rest).c_str());
    std::printf("   n1: %d bits, BN_check_prime(n1) = %d\n", BN_num_bits(rest), BN_check_prime(rest, ctx, nullptr));

    // 7. SP 800-186 C.3.2 with HASH = SHA-1, hdigest = 160, l = 256:
    // v = floor((l - 1) / 160) = 1, w = l - 160 v - 1 = 95.
    // c = (rightmost 95 bits of SHA-1(s)) || SHA-1(s + 1), then b^2 c = -27.
    Bn seed(sp["Seed"]), seed1, hash0, hash1, cc, chk, inv, sq;
    std::vector<unsigned char> sbytes(20), s1bytes(20);
    BN_bn2binpad(seed, sbytes.data(), 20);
    BN_copy(seed1, seed);
    BN_add_word(seed1, 1);
    BN_mask_bits(seed1, 160);
    BN_bn2binpad(seed1, s1bytes.data(), 20);
    sha1(sbytes, hash0);
    BN_mask_bits(hash0, 95);
    sha1(s1bytes, hash1);
    BN_lshift(cc, hash0, 160);
    BN_add(cc, cc, hash1);
    std::printf("7. Seed (from SP 800-186 text) = %s\n", hex(seed).c_str());
    std::printf("   c = %s, = c in SP 800-186: %s\n", hex(cc).c_str(), yes(BN_cmp(cc, Bn(sp["c"])) == 0));
    BN_mod_sqr(chk, b, p, ctx);
    BN_mod_mul(chk, chk, cc, p, ctx);
    BN_add_word(chk, 27);
    std::printf("   b^2 c = -27 mod p: %s\n", yes(BN_cmp(chk, p) == 0));
    BN_mod_inverse(inv, cc, p, ctx);
    BN_mul_word(inv, 27);
    BN_mod_sub(inv, p, inv, p, ctx);
    BN_mod_exp(sq, inv, e, p, ctx);
    const std::string root_b = which_root(sq, b, p, "b", "p - b");
    std::printf("   (-27/c)^((p+1)/4) mod p = %s, b from seed: %s\n", root_b.c_str(), yes(root_b != "neither"));

    EC_GROUP_free(g);
    BN_CTX_free(ctx);
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-186.pdf -o sp800-186.pdf
pdftotext -layout sp800-186.pdf
g++ -std=c++17 -O2 -Wall -Wextra params.cpp -o params -lcrypto && ./params sp800-186.txt
# -> 1. ec::p256()                                                          OpenSSL  SP 800-186
# -> p  ffffffff00000001000000000000000000000000ffffffffffffffffffffffff  yes      yes
# -> a  ffffffff00000001000000000000000000000000fffffffffffffffffffffffc  yes      yes
# -> b  5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b  yes      yes
# -> Gx 6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296  yes      yes
# -> Gy 4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5  yes      yes
# -> n  ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551  yes      yes
# -> h  0000000000000000000000000000000000000000000000000000000000000001  yes      yes
# -> 2. p = 2^256 - 2^224 + 2^192 + 2^96 - 1: yes, p mod 4 = 3, a = p - 3: yes
# ->    p = 3 mod 4: sqrt(x) = x^((p+1)/4); (Gx^3 + a Gx + b)^((p+1)/4) mod p = Gy
# -> 3. BN_check_prime(p) = 1, BN_check_prime(n) = 1
# -> 4. G on curve: yes, n*G = O: yes, (n-1)*G = -G: yes
# -> 5. t = p + 1 - n = 4319055358e8617b0c46353d039cdaaf (127 bits), = tr in SP 800-186: yes
# ->    s = floor(2 sqrt(p)) = 1ffffffff00000000c000000060000000 (129 bits)
# ->    |t| <= s, so n is in [p + 1 - s, p + 1 + s]: yes
# ->    2n (257 bits) - (p + 1 + s) (256 bits) = 256-bit number > 0: yes
# ->    n is the only multiple of n in the interval, so #E = n and h = 1: yes
# -> 6. #E' = 2(p + 1) - n = ffffffff0000000100000000000000004319055458e8617b0c46353d039cdaaf (256 bits)
# ->    trial division by the 78498 primes below 10^6: 3 5 13 179, h1 = 34905
# ->    n1 = #E' / h1 = 1e0a75640070a738557cc30f68bd56eaea65c94f98411d17ac4e16ece1a47
# ->    n1: 241 bits, BN_check_prime(n1) = 1
# -> 7. Seed (from SP 800-186 text) = c49d360886e704936a6678e1139d26b7819f7e90
# ->    c = 7efba1662985be9403cb055c75d4f7e0ce8d84a9c5114abcaf3177680104fa0d, = c in SP 800-186: yes
# ->    b^2 c = -27 mod p: yes
# ->    (-27/c)^((p+1)/4) mod p = b, b from seed: yes
```

</details>

Các nhóm dòng của output:

- **Nhóm 1 và 2.** Bảy hằng số của thư viện trùng với OpenSSL và SP 800-186. $p \equiv 3 \pmod 4$, nên căn bậc hai của một số chính phương $\alpha$ là $\alpha^{(p+1)/4}$. Dòng thứ hai của nhóm 2 lấy căn của $G_x^{3} + aG_x + b$ theo cách đó và ra đúng $G_y$. Phép giải nén điểm ở mục 5.2 dùng công thức này.
- **Nhóm 3.** `BN_check_prime` chạy ít nhất 64 vòng Miller-Rabin với số không quá 2048 bit, nên xác suất báo nhầm một hợp số là nguyên tố không quá $2^{-128}$ ([BN_generate_prime(3) của OpenSSL 3.0.2](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/BN_generate_prime.pod#L135-L137)).
- **Nhóm 5, $h = 1$.** $G$ có bậc nguyên tố $n$, nên số điểm $\#E$ là một bội của $n$. $p + 1 - n$, in ra với tên `t`, dài 127 bit, còn $2\sqrt{p}$ dài 129 bit, nên $n$ nằm trong khoảng Hasse. $2n$ đã vượt cận trên $p + 1 + 2\sqrt{p}$, nên $n$ là bội duy nhất của $n$ trong khoảng đó. Vậy $\#E = n$ và $h = 1$: mọi điểm khác $\mathcal{O}$ của P-256 đều có bậc $n$.
- **Nhóm 6, twist.** Twist bậc hai (quadratic twist) của $E$ là đường cong $\delta y^{2} = x^{3} + ax + b$, với $\delta$ là một số không chính phương. Mỗi $x$ cho đúng hai điểm khi tính chung $E$ và twist. Vế phải chính phương khác 0 thì cả hai điểm nằm trên $E$, không chính phương thì cả hai nằm trên twist, còn bằng 0 thì mỗi bên một điểm. Cộng thêm điểm $\mathcal{O}$ của mỗi đường cong, $E$ và twist có tổng cộng $2p + 2$ điểm. Twist của P-256 có $2(p + 1) - n$ điểm. Số này chia hết cho $3 \cdot 5 \cdot 13 \cdot 179 = 34905$, đúng như SP 800-186 ghi, và thương $n_1$ là số nguyên tố 241 bit. Mục 8.3 dùng con số này.
- **Nhóm 7, seed.** SP 800-186 phụ lục C.3.2 sinh một số $c$ từ SHA-1 của seed, rồi đòi $b^{2} c \equiv -27 \pmod p$ ([SP 800-186 phụ lục C.3.2](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-186.pdf#page=50)). Chương trình tính lại $c$, khớp với $c$ in trong SP 800-186, rồi lấy căn để ra đúng $b$. Phép tính này chứng minh $b$ sinh ra từ seed. Nó không cho biết seed được chọn thế nào (mục 10).

### 5.2. Mã hóa điểm

Khóa công khai P-256 đi trên dây dưới dạng một chuỗi byte theo [SEC 1 mục 2.3.3](https://www.secg.org/sec1-v2.pdf#page=16). Có ba dạng:

- $\mathcal{O}$ là một byte `00`.
- Dạng không nén (uncompressed) là `04 || X || Y`, dài 65 byte.
- Dạng nén (compressed) là `02 || X` khi $y$ chẵn và `03 || X` khi $y$ lẻ, dài 33 byte.

X và Y là số nguyên big-endian, mỗi số 32 byte, có đệm byte 0 bên trái. Dạng nén bỏ Y vì bên nhận tính lại được. Phương trình $y^{2} = x^{3} + ax + b$ có hai nghiệm $\beta$ và $p - \beta$. $p$ lẻ, nên một nghiệm chẵn và một nghiệm lẻ, và byte đầu cho biết lấy nghiệm nào ([SEC 1 mục 2.3.4](https://www.secg.org/sec1-v2.pdf#page=17)). Không có căn bậc hai nghĩa là không có điểm nào với hoành độ đó, và SEC 1 trả về "invalid". Hai bảng dưới tách hai dạng của một khóa công khai thật, lấy từ vector thử đầu tiên (COUNT 0) của bộ vector NIST mà mục 5.3 giải thích và in ra. Cột cuối là các bước SEC 1 mục 2.3.4 bắt bên nhận kiểm:

<div align="center">

| Offset | Độ dài | Trường | Giá trị (COUNT 0) | Bên nhận kiểm |
|---:|---:|:---|:---|:---|
| 0 | 1 | Byte dạng | `04` | Chuỗi dài 65 byte và byte đầu là `04` |
| 1 | 32 | X, big-endian | `700c48f7...8833d287` | $0 \le x \le p - 1$ |
| 33 | 32 | Y, big-endian | `db71e509...b85fa4ac` | $0 \le y \le p - 1$ và $y^{2} = x^{3} + ax + b$ |

</div>

<div align="center">

| Offset | Độ dài | Trường | Giá trị (COUNT 0) | Bên nhận kiểm |
|---:|---:|:---|:---|:---|
| 0 | 1 | Byte dạng | `02`, vì $y$ chẵn | `02` hay `03`, giá trị khác là lỗi |
| 1 | 32 | X, big-endian | `700c48f7...8833d287` | $0 \le x \le p - 1$ và $x^{3} + ax + b$ có căn bậc hai |

</div>

TLS 1.3 chỉ dùng dạng không nén. Trường `key_exchange` của P-256 có cấu trúc `UncompressedPointRepresentation` với `legacy_form = 4` ([RFC 8446 mục 4.2.8.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.8.2)). OpenSSL 3.0.2 từ chối mọi `key_share` EC có byte đầu khác `04`, trước cả khi giải mã điểm ([t1_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L3481-L3497)).

### 5.3. Kiểm với vector CAVP

CAVP (Cryptographic Algorithm Validation Program) của NIST phát hành bộ vector cho primitive ECC CDH ở [SP 800-56A Rev. 3 mục 5.7.1.2](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-56Ar3.pdf#page=60). Primitive đó tính $P = h d_A Q_B$, báo lỗi nếu $P = \mathcal{O}$, và lấy $Z$ là tọa độ x của $P$. Khối `[P-256]` của file vector có 25 vector. Mỗi vector gồm khóa công khai $Q_{CAVS}$ của bên kiểm thử (CAVS), khóa riêng $d_{IUT}$ và khóa công khai $Q_{IUT}$ của bản cài được kiểm (implementation under test, IUT), và bí mật chung $Z_{IUT}$. Chương trình dưới đây đọc file vector, kiểm cả 25 vector bằng thư viện và bằng OpenSSL, rồi in hai dạng mã hóa của COUNT 0 cho mục 5.2:

<details>
<summary>Code</summary>

```cpp
// ECDH on P-256 against the NIST CAVP ECC CDH vectors (SP 800-56A 5.7.1.2),
// computed by ec.hpp and by OpenSSL, plus the SEC 1 point encodings of one
// public key (2.3.3 encode, 2.3.4 decode).
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra cavp.cpp -o cavp -lcrypto
//   ./cavp KAS_ECC_CDH_PrimitiveTest.txt
#include "code/ec.hpp"

#include <openssl/core_names.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/param_build.h>

#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <vector>

using bytes = std::vector<uint8_t>;
using vec = std::map<std::string, std::string>;

// The [P-256] block: one map per COUNT. The file has CRLF line ends.
static std::vector<vec> read_p256(const char* path) {
    std::ifstream in(path);
    std::vector<vec> out;
    std::string line;
    bool inside = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && line[0] == '[') {
            inside = line == "[P-256]";
            continue;
        }
        size_t eq = line.find(" = ");
        if (!inside || eq == std::string::npos) continue;
        std::string key = line.substr(0, eq), value = line.substr(eq + 3);
        if (key == "COUNT") out.emplace_back();
        out.back()[key] = value;
    }
    return out;
}

static bytes uncompressed(const std::string& x, const std::string& y) {
    return ec::from_hex("04" + x + y);
}

static std::string hex(const bytes& b, size_t from, size_t len) {
    return ec::to_hex(bytes(b.begin() + from, b.begin() + from + len));
}

// An EC key on prime256v1 from its parts: the 65-byte public key, and the
// private key when d is not empty.
static EVP_PKEY* openssl_key(const bytes& pub, const bytes& d) {
    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    BIGNUM* priv = d.empty() ? nullptr : BN_bin2bn(d.data(), int(d.size()), nullptr);
    OSSL_PARAM_BLD_push_utf8_string(bld, OSSL_PKEY_PARAM_GROUP_NAME, "prime256v1", 0);
    OSSL_PARAM_BLD_push_octet_string(bld, OSSL_PKEY_PARAM_PUB_KEY, pub.data(), pub.size());
    if (priv) OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_PRIV_KEY, priv);
    OSSL_PARAM* params = OSSL_PARAM_BLD_to_param(bld);
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
    EVP_PKEY* key = nullptr;
    if (EVP_PKEY_fromdata_init(ctx) <= 0 ||
        EVP_PKEY_fromdata(ctx, &key, priv ? EVP_PKEY_KEYPAIR : EVP_PKEY_PUBLIC_KEY, params) <= 0)
        key = nullptr;
    EVP_PKEY_CTX_free(ctx);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(bld);
    BN_free(priv);
    return key;
}

// EVP_PKEY_derive_set_peer also runs EVP_PKEY_public_check on the peer.
static bytes openssl_derive(EVP_PKEY* mine, EVP_PKEY* peer) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_pkey(nullptr, mine, nullptr);
    bytes z;
    size_t len = 0;
    if (EVP_PKEY_derive_init(ctx) > 0 && EVP_PKEY_derive_set_peer(ctx, peer) > 0 &&
        EVP_PKEY_derive(ctx, nullptr, &len) > 0) {
        z.resize(len);
        if (EVP_PKEY_derive(ctx, z.data(), &len) <= 0) z.clear();
        z.resize(len);
    }
    EVP_PKEY_CTX_free(ctx);
    return z;
}

// OpenSSL's 33-byte form of a 65-byte encoding: EC_POINT_oct2point, then
// EC_POINT_point2oct with POINT_CONVERSION_COMPRESSED.
static bytes openssl_compress(const bytes& pub) {
    EC_GROUP* g = EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1);
    EC_POINT* p = EC_POINT_new(g);
    bytes out(33);
    if (!EC_POINT_oct2point(g, p, pub.data(), pub.size(), nullptr) ||
        EC_POINT_point2oct(g, p, POINT_CONVERSION_COMPRESSED, out.data(), out.size(), nullptr) != 33)
        out.clear();
    EC_POINT_free(p);
    EC_GROUP_free(g);
    return out;
}

static void line(const char* who, const bytes& e) {
    std::printf("  %-32s %02x | %s\n", who, e[0], hex(e, 1, 32).c_str());
    if (e.size() == 65) std::printf("  %-32s    | %s\n", "", hex(e, 33, 32).c_str());
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s KAS_ECC_CDH_PrimitiveTest.txt\n", argv[0]);
        return 2;
    }
    const auto c = ec::p256();
    const std::vector<vec> vs = read_p256(argv[1]);
    int q_iut = 0, q_cavs = 0, z_lib = 0, z_ossl = 0, keys_ossl = 0;
    for (const vec& v : vs) {
        const ec::u256 d = ec::u256::from_hex(v.at("dIUT"));
        const bytes enc_iut = uncompressed(v.at("QIUTx"), v.at("QIUTy"));
        const bytes enc_cavs = uncompressed(v.at("QCAVSx"), v.at("QCAVSy"));
        const bytes z_want = ec::from_hex(v.at("ZIUT"));
        int before = q_iut + q_cavs + z_lib + z_ossl + keys_ossl;

        q_iut += ec::encode(c, ec::mul(c, d, c.G)) == enc_iut;
        ec::point<ec::fp256> peer;
        const char* err = ec::check_public_key(c, enc_cavs, &peer);
        q_cavs += err == nullptr;
        z_lib += err == nullptr && ec::ecdh(c, d, peer) == z_want;

        EVP_PKEY* mine = openssl_key(enc_iut, ec::from_hex(v.at("dIUT")));
        EVP_PKEY* other = openssl_key(enc_cavs, {});
        keys_ossl += mine && other;
        if (mine && other) {
            const bytes z = openssl_derive(mine, other);
            z_ossl += z.size() == 32 && z == z_want;
        }
        EVP_PKEY_free(mine);
        EVP_PKEY_free(other);
        if (q_iut + q_cavs + z_lib + z_ossl + keys_ossl != before + 5)
            std::printf("COUNT = %s: a check failed\n", v.at("COUNT").c_str());
    }

    const int n = int(vs.size());
    std::printf("[P-256]: %d vectors (COUNT 0-%d)\n", n, n - 1);
    std::printf("library  Q_IUT == d_IUT*G (ec::mul)                   %2d of %d\n", q_iut, n);
    std::printf("library  Q_CAVS passes ec::check_public_key (full)    %2d of %d\n", q_cavs, n);
    std::printf("library  ec::ecdh(d_IUT, Q_CAVS) == ZIUT              %2d of %d\n", z_lib, n);
    std::printf("OpenSSL  EVP_PKEY_fromdata accepts d_IUT and Q_CAVS   %2d of %d\n", keys_ossl, n);
    std::printf("OpenSSL  EVP_PKEY_derive == ZIUT, 32 bytes            %2d of %d\n", z_ossl, n);

    const vec& v = vs.at(0);
    const bytes enc_cavs = uncompressed(v.at("QCAVSx"), v.at("QCAVSy"));
    ec::point<ec::fp256> q;
    ec::check_public_key(c, enc_cavs, &q);
    std::printf("COUNT = 0\n");
    std::printf("d_IUT  %s\n", v.at("dIUT").c_str());

    const bytes lib65 = ec::encode(c, q);
    EVP_PKEY* peer = openssl_key(enc_cavs, {});
    unsigned char* buf = nullptr;
    const size_t len = EVP_PKEY_get1_encoded_public_key(peer, &buf);
    const bytes ossl65(buf, buf + len);
    OPENSSL_free(buf);
    EVP_PKEY_free(peer);
    std::printf("Q_CAVS uncompressed, %zu bytes = prefix | X | Y\n", lib65.size());
    line("ec::encode", lib65);
    line("EVP_PKEY_get1_encoded_public_key", ossl65);
    std::printf("  same: %s\n", lib65 == ossl65 ? "yes" : "no");

    const int parity = c.f.to_int(q.y).bit(0);
    const bytes lib33 = ec::encode(c, q, true);
    const bytes ossl33 = openssl_compress(enc_cavs);
    std::printf("Q_CAVS compressed, %zu bytes = prefix | X   (y mod 2 = %d)\n", lib33.size(), parity);
    line("ec::encode(compressed)", lib33);
    line("EC_POINT_point2oct(COMPRESSED)", ossl33);
    std::printf("  same: %s\n", lib33 == ossl33 ? "yes" : "no");

    ec::point<ec::fp256> back;
    const char* err = ec::check_public_key(c, lib33, &back);
    const std::string y = err ? err : c.f.to_int(back.y).hex();
    std::printf("check_public_key(compressed) -> Y = %s\n", y.c_str());
    std::printf("  same as Y in the 65 bytes: %s\n", y == v.at("QCAVSy") ? "yes" : "no");

    const bytes z = ec::ecdh(c, ec::u256::from_hex(v.at("dIUT")), q);
    std::printf("Z      %s\n", ec::to_hex(z).c_str());
    std::printf("ZIUT   %s\n", v.at("ZIUT").c_str());
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -sO https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/components/ecccdhtestvectors.zip && unzip -oq ecccdhtestvectors.zip
g++ -std=c++17 -O2 -Wall -Wextra cavp.cpp -o cavp -lcrypto && ./cavp KAS_ECC_CDH_PrimitiveTest.txt
# -> [P-256]: 25 vectors (COUNT 0-24)
# -> library  Q_IUT == d_IUT*G (ec::mul)                   25 of 25
# -> library  Q_CAVS passes ec::check_public_key (full)    25 of 25
# -> library  ec::ecdh(d_IUT, Q_CAVS) == ZIUT              25 of 25
# -> OpenSSL  EVP_PKEY_fromdata accepts d_IUT and Q_CAVS   25 of 25
# -> OpenSSL  EVP_PKEY_derive == ZIUT, 32 bytes            25 of 25
# -> COUNT = 0
# -> d_IUT  7d7dc5f71eb29ddaf80d6214632eeae03d9058af1fb6d22ed80badb62bc1a534
# -> Q_CAVS uncompressed, 65 bytes = prefix | X | Y
# ->   ec::encode                       04 | 700c48f77f56584c5cc632ca65640db91b6bacce3a4df6b42ce7cc838833d287
# ->                                       | db71e509e3fd9b060ddb20ba5c51dcc5948d46fbf640dfe0441782cab85fa4ac
# ->   EVP_PKEY_get1_encoded_public_key 04 | 700c48f77f56584c5cc632ca65640db91b6bacce3a4df6b42ce7cc838833d287
# ->                                       | db71e509e3fd9b060ddb20ba5c51dcc5948d46fbf640dfe0441782cab85fa4ac
# ->   same: yes
# -> Q_CAVS compressed, 33 bytes = prefix | X   (y mod 2 = 0)
# ->   ec::encode(compressed)           02 | 700c48f77f56584c5cc632ca65640db91b6bacce3a4df6b42ce7cc838833d287
# ->   EC_POINT_point2oct(COMPRESSED)   02 | 700c48f77f56584c5cc632ca65640db91b6bacce3a4df6b42ce7cc838833d287
# ->   same: yes
# -> check_public_key(compressed) -> Y = db71e509e3fd9b060ddb20ba5c51dcc5948d46fbf640dfe0441782cab85fa4ac
# ->   same as Y in the 65 bytes: yes
# -> Z      46fc62106420ff012e54a434fbdd2d25ccc5852060561e68040dd7778997bd7b
# -> ZIUT   46fc62106420ff012e54a434fbdd2d25ccc5852060561e68040dd7778997bd7b
```

</details>

Năm dòng kiểm đều đạt 25 trên 25:

- **$Q_{IUT} = d_{IUT} G$.** Đây là phép sinh khóa công khai, tính bằng double-and-add của thư viện.
- **$Q_{CAVS}$ qua bước kiểm khóa đầy đủ.** Hàm [`check_public_key()`](code/ec.hpp#L510-L539) giải mã theo SEC 1 mục 2.3.4 rồi kiểm theo SP 800-56A mục 5.6.2.3.3 (mục 8.1).
- **$Z$ đúng.** [`ecdh()`](code/ec.hpp#L541-L551) tính $d_{IUT} Q_{CAVS}$ bằng ladder rồi ghi tọa độ x thành 32 byte big-endian. OpenSSL `EVP_PKEY_derive` cho cùng 32 byte.

Hai dạng mã hóa của thư viện trùng từng byte với OpenSSL. Phép giải nén lấy căn bậc hai của $x^{3} - 3x + b$ và chọn nghiệm chẵn theo byte `02`, rồi ra đúng Y của dạng 65 byte.

### 5.4. Số học trên trường 256 bit

Mọi con số M và S ở mục 4.3 và 9.2 là phép nhân modulo $p$ trên trường 256 bit. Một phần tử là số nguyên 256 bit, lưu thành bốn từ 64 bit. Tích của hai phần tử dài tới 512 bit và phải được rút gọn modulo $p$. Chia một số 512 bit cho $p$ thì chậm, nên bản cài tránh phép chia theo một trong hai cách dưới đây. Mục 6.4 tả cách làm tương ứng của X25519.

**Phép nhân Montgomery.** Thư viện dùng phép nhân Montgomery (Montgomery multiplication) ([Montgomery 1985](https://doi.org/10.1090/S0025-5718-1985-0777282-X)). Thuật toán này cùng tác giả với ladder ở mục 4.2, nhưng không liên quan tới ladder. Đặt $R = 2^{256}$. Phần tử $a$ được lưu dưới dạng $\tilde{a} = aR \bmod p$, gọi là dạng Montgomery. Tích $T = \tilde{a} \tilde{b}$ được rút gọn như sau:

$$
m = T \cdot (-p^{-1}) \bmod R, \qquad U = \frac{T + mp}{R}
$$

$m$ được chọn để $T + mp$ chia hết cho $R$, nên phép chia cho $R$ chỉ là bỏ 256 bit thấp. $U$ đồng dư với $TR^{-1} = abR$ modulo $p$, tức đúng dạng Montgomery của $ab$. Vì $T < p^{2}$ và $m < R$, $U$ nhỏ hơn $2p$, nên chỉ cần trừ $p$ tối đa một lần.

Hàm [`fp256::mul`](code/ec.hpp#L244-L272) làm phép rút gọn này theo từng từ 64 bit, xen với phép nhân. Mỗi vòng cộng $\tilde{a}$ nhân với một từ của $\tilde{b}$ vào tổng $t$. Nó lấy $m_i = t_0 \cdot p' \bmod 2^{64}$, với $t_0$ là từ thấp nhất của $t$ và $p' = -p^{-1} \bmod 2^{64}$. Cộng $m_i p$ làm từ thấp nhất thành 0, và vòng lặp bỏ từ đó. Sau bốn vòng, $t$ chính là $U$. Hằng số $p'$ được tính một lần trong [constructor](code/ec.hpp#L211-L214). Hai hàm [`from()` và `to_int()`](code/ec.hpp#L228-L229) đổi vào và ra khỏi dạng Montgomery: `from(x)` nhân $x$ với $R^{2} \bmod p$ để ra $xR$, còn `to_int` nhân với 1 để ra $a$. Phép cộng và trừ giữ nguyên dạng, vì $aR + bR = (a + b)R$. OpenSSL nistz256 cũng giữ phần tử ở dạng Montgomery ([ecp_nistz256.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_nistz256.c#L118-L130)).

**Dạng của $p$.** Dạng $p = 2^{256} - 2^{224} + 2^{192} + 2^{96} - 1$ làm rẻ cả hai cách rút gọn. Với phép nhân Montgomery, mọi lũy thừa của 2 trong $p$ đều từ $2^{96}$ trở lên, trừ số hạng $-1$, nên $p \equiv -1 \pmod{2^{64}}$ và $p' = 1$. Khi đó $m_i = t_0$. Thư viện vẫn nhân với $p'$ vì nó dùng chung cho mọi $p$, còn bản cài riêng cho P-256 bỏ được phép nhân đó ở mỗi vòng. Cách thứ hai không cần dạng Montgomery, và dựa vào việc mọi số mũ trong $p$ là bội của 32. SP 800-186 gọi $p$ là số Mersenne tổng quát (generalized Mersenne number), và cho phép rút gọn chỉ gồm cộng và trừ ([SP 800-186 phụ lục G.1](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-186.pdf#page=63), [G.1.2](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-186.pdf#page=64)). Tích $A < p^{2}$ được viết thành 16 từ 32 bit. Các từ đó được ghép lại thành chín số 256 bit theo bảng của phụ lục. $A \bmod p$ là tổng của chín số đó với hệ số $1, 2, 2, 1, 1, -1, -1, -1, -1$, đưa về đoạn $[0, p - 1]$ bằng vài lần cộng hay trừ $p$. SP 800-186 viết rằng số nguyên tố của các đường cong P được chọn có dạng đặc biệt để rút gọn nhanh ([SP 800-186 phụ lục C.2.1.1](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-186.pdf#page=46)).

Chương trình dưới đây kiểm các điều trên, với BIGNUM của OpenSSL làm phép tính độc lập. Phần cuối cài phép rút gọn của phụ lục G.1.2 bằng phép cộng trừ trên các từ 32 bit, rồi so cả hai cách với `BN_mod_mul` trên 100000 tích ngẫu nhiên:

<details>
<summary>Code</summary>

```cpp
// Field arithmetic of P-256: why pinv = 1, what one() is, one Montgomery product
// recomputed with OpenSSL BIGNUM, and the SP 800-186 G.1.2 fast reduction.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra fp256.cpp -o fp256 -lcrypto && ./fp256
#include <openssl/bn.h>
#include <cstdio>
#include <map>
#include <random>
#include "code/ec.hpp"
using ec::u256;

BIGNUM* to_bn(const u256& x) {
    uint8_t b[32];
    x.to_bytes(b, 32);
    return BN_bin2bn(b, 32, nullptr);
}
u256 from_bn(const BIGNUM* x) {
    uint8_t b[32];
    BN_bn2binpad(x, b, 32);
    return u256::from_bytes(b, 32);
}
std::string head(const BIGNUM* x) {  // first 16 hex digits, lowercase
    char* h = BN_bn2hex(x);
    std::string s(h);
    OPENSSL_free(h);
    for (char& c : s) c = char(tolower(c));
    return s.substr(0, 16) + "...";
}
u256 rand_below(std::mt19937_64& g, const u256& p) {
    for (;;) {
        u256 x;
        for (auto& w : x.w) w = g();
        if (x < p) return x;
    }
}

// SP 800-186 G.1.2: the nine 256-bit terms, words listed high to low, 16 = zero word.
const int Terms[9][8] = {
    {7, 6, 5, 4, 3, 2, 1, 0},         {15, 14, 13, 12, 11, 16, 16, 16},  // T, S1
    {16, 15, 14, 13, 12, 16, 16, 16}, {15, 14, 16, 16, 16, 10, 9, 8},    // S2, S3
    {8, 13, 15, 14, 13, 11, 10, 9},   {10, 8, 16, 16, 16, 13, 12, 11},   // S4, D1
    {11, 9, 16, 16, 15, 14, 13, 12},  {12, 16, 10, 9, 8, 15, 14, 13},    // D2, D3
    {13, 16, 11, 10, 9, 16, 15, 14}};                                     // D4
const int Coef[9] = {1, 2, 2, 1, 1, -1, -1, -1, -1};
const int64_t P32[8] = {0xffffffff, 0xffffffff, 0xffffffff, 0, 0, 0, 1, 0xffffffff};

void carry(int64_t v[9]) {  // words 0..7 into [0, 2^32), signed rest into v[8]
    for (int i = 0; i < 8; ++i) {
        v[i + 1] += v[i] >> 32;  // arithmetic shift: floor division by 2^32
        v[i] &= 0xffffffff;
    }
}
bool below_p(const int64_t v[9]) {
    if (v[8] != 0) return v[8] < 0;
    for (int i = 7; i >= 0; --i)
        if (v[i] != P32[i]) return v[i] < P32[i];
    return false;
}

// A = a*b < p^2 in eight 64-bit limbs. Returns A mod p; fix = times p was added (< 0: subtracted).
u256 reduce(const uint64_t a64[8], int& fix) {
    uint64_t A[17];
    for (int i = 0; i < 16; ++i) A[i] = uint32_t(a64[i / 2] >> (32 * (i % 2)));
    A[16] = 0;
    int64_t v[9] = {};
    for (int t = 0; t < 9; ++t)
        for (int i = 0; i < 8; ++i) v[i] += Coef[t] * int64_t(A[Terms[t][7 - i]]);
    carry(v);
    fix = 0;
    while (v[8] < 0) { for (int i = 0; i < 8; ++i) v[i] += P32[i]; carry(v); ++fix; }
    while (!below_p(v)) { for (int i = 0; i < 8; ++i) v[i] -= P32[i]; carry(v); --fix; }
    u256 r;
    for (int i = 0; i < 4; ++i) r.w[i] = uint64_t(v[2 * i]) | uint64_t(v[2 * i + 1]) << 32;
    return r;
}
void mul512(const u256& a, const u256& b, uint64_t r[8]) {
    for (int i = 0; i < 8; ++i) r[i] = 0;
    for (int i = 0; i < 4; ++i) {
        ec::u128 c = 0;
        for (int j = 0; j < 4; ++j) {
            c += ec::u128(a.w[i]) * b.w[j] + r[i + j];
            r[i + j] = uint64_t(c);
            c >>= 64;
        }
        r[i + 4] = uint64_t(c);
    }
}

int main() {
    const ec::curve<ec::fp256> c = ec::p256();
    const ec::fp256& f = c.f;
    BN_CTX* ctx = BN_CTX_new();
    BIGNUM *p = to_bn(f.p), *R = BN_new(), *x = BN_new(), *y = BN_new();
    BN_set_bit(R, 256);

    // 1. p = -1 mod 2^64, so pinv = 1. The group order n is not of that form.
    std::printf("p mod 2^64 = %016llx, fp256(p).pinv = %llu, pinv = 1: %s\n",
                (unsigned long long)f.p.w[0], (unsigned long long)f.pinv,
                f.pinv == 1 ? "yes" : "no");
    std::printf("n mod 2^64 = %016llx, fp256(n).pinv = %016llx\n", (unsigned long long)c.n.w[0],
                (unsigned long long)ec::fp256(c.n).pinv);

    // 2. one() = R mod p = 2^256 - p.
    BN_sub(x, R, p);
    std::printf("one() = %s, = 2^256 - p: %s\n", f.one().hex().c_str(),
                from_bn(x) == f.one() ? "yes" : "no");

    // 3. One Montgomery product recomputed with BIGNUM.
    std::mt19937_64 g(256);
    const u256 a = rand_below(g, f.p), b = rand_below(g, f.p);
    const u256 A = f.from(a), B = f.from(b), AB = f.mul(A, B);
    BIGNUM *T = BN_new(), *m = BN_new(), *U = BN_new(), *q = BN_new();
    BIGNUM *bA = to_bn(A), *bB = to_bn(B), *ba = to_bn(a), *bb = to_bn(b);
    BN_mul(T, bA, bB, ctx);
    BN_mod_inverse(x, p, R, ctx);  // p^-1 mod R
    BN_sub(y, R, x);               // -p^-1 mod R
    BN_mod_mul(m, T, y, R, ctx);
    BN_mul(U, m, p, ctx);
    BN_add(U, U, T);  // T + m*p
    BN_nnmod(x, U, R, ctx);
    const bool exact = BN_is_zero(x);
    BN_rshift(U, U, 256);
    BN_lshift1(y, p);
    const bool small = BN_cmp(U, y) < 0;
    if (BN_cmp(U, p) >= 0) BN_sub(U, U, p);
    std::printf("A = %s  B = %s\n", head(bA).c_str(), head(bB).c_str());
    std::printf("T = A*B = %s (%d bits)  m = %s\n", head(T).c_str(), BN_num_bits(T),
                head(m).c_str());
    std::printf("(T + m*p) mod R = 0: %s, U < 2p: %s, U = mul(A, B): %s\n", exact ? "yes" : "no",
                small ? "yes" : "no", from_bn(U) == AB ? "yes" : "no");
    BN_mod_mul(q, ba, bb, p, ctx);
    std::printf("to_int(mul(A, B)) = %s = a*b mod p: %s\n", head(q).c_str(),
                from_bn(q) == f.to_int(AB) ? "yes" : "no");

    // 4 and 5. Random products: Montgomery and the fast reduction against BN_mod_mul.
    const int N = 100000;
    int ok_mont = 0, ok_fast = 0;
    std::map<int, int> fixes;
    for (int k = 0; k < N; ++k) {
        const u256 a1 = rand_below(g, f.p), b1 = rand_below(g, f.p);
        BIGNUM *x1 = to_bn(a1), *y1 = to_bn(b1);
        BN_mod_mul(q, x1, y1, p, ctx);
        const u256 ref = from_bn(q);
        ok_mont += f.to_int(f.mul(f.from(a1), f.from(b1))) == ref;
        uint64_t prod[8];
        int fix;
        mul512(a1, b1, prod);
        ok_fast += reduce(prod, fix) == ref;
        ++fixes[fix];
        BN_free(x1);
        BN_free(y1);
    }
    std::printf("Montgomery mul = BN_mod_mul: %d of %d\n", ok_mont, N);
    std::printf("fast reduction = BN_mod_mul: %d of %d\n", ok_fast, N);
    std::printf("p added (+) or subtracted (-):");
    for (auto& [k, v] : fixes) std::printf(" %+d:%d", k, v);
    std::printf("\n");
    for (BIGNUM* z : {p, R, x, y, T, m, U, q, bA, bB, ba, bb}) BN_free(z);
    BN_CTX_free(ctx);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra fp256.cpp -o fp256 -lcrypto && ./fp256
# -> p mod 2^64 = ffffffffffffffff, fp256(p).pinv = 1, pinv = 1: yes
# -> n mod 2^64 = f3b9cac2fc632551, fp256(n).pinv = ccd1c8aaee00bc4f
# -> one() = 00000000fffffffeffffffffffffffffffffffff000000000000000000000001, = 2^256 - p: yes
# -> A = 82f8e58d3bce4463...  B = 224d1b7ef53ad86c...
# -> T = A*B = 118c816b019991bf... (509 bits)  m = 46f45e8852ef8a14...
# -> (T + m*p) mod R = 0: yes, U < 2p: yes, U = mul(A, B): yes
# -> to_int(mul(A, B)) = e50fd7a48c7bc420... = a*b mod p: yes
# -> Montgomery mul = BN_mod_mul: 100000 of 100000
# -> fast reduction = BN_mod_mul: 100000 of 100000
# -> p added (+) or subtracted (-): -3:80 -2:1586 -1:9083 +0:27065 +1:39725 +2:20108 +3:2335 +4:18
```

</details>

Đọc output:

- **$p' = 1$.** $p \bmod 2^{64}$ là `ffffffffffffffff`, tức $-1$, và constructor tính ra $p' = 1$. Bậc $n$ của P-256 cũng là số nguyên tố lẻ 256 bit, nhưng $p'$ của nó là một số 64 bit không có gì đặc biệt.
- **Dạng Montgomery của 1.** `one()` là $R \bmod p$, và bằng $2^{256} - p$ vì $p < 2^{256} < 2p$. Số này xuất hiện lại ở mục 7.
- **Một phép nhân tính lại bằng BIGNUM.** `A` và `B` là $\tilde{a}$ và $\tilde{b}$ của hai số ngẫu nhiên. BIGNUM tính $T$, $m$ và $U$ theo công thức trên. $T + mp$ chia hết cho $R$, $U < 2p$, và $U$ bằng kết quả của `fp256::mul` sau khi trừ $p$ nếu cần. Đổi ra bằng `to_int` cho đúng $ab \bmod p$ của `BN_mod_mul`.
- **100000 tích ngẫu nhiên.** Cả phép nhân Montgomery lẫn phép rút gọn của phụ lục G.1.2 cho đúng như `BN_mod_mul`. Dòng cuối là phân bố số lần phải cộng (dấu `+`) hay trừ (dấu `-`) $p$ sau khi lấy tổng chín số. Nhiều nhất là trừ 3 lần hay cộng 4 lần, và không có phép chia nào.

## 6. X25519

X25519 là hàm trao đổi khóa trên Curve25519, định nghĩa trong RFC 7748. Nó khác ECDH trên P-256 ở bốn điểm. Đường cong có dạng Montgomery. Khóa công khai chỉ là tọa độ $u$, dài 32 byte. Khóa riêng được ép về một dạng cố định trước khi dùng. Mọi chuỗi 32 byte đều là khóa công khai hợp lệ.

### 6.1. Curve25519

Curve25519 là đường cong dạng Montgomery trên trường $p = 2^{255} - 19$ ([RFC 7748 mục 4.1](https://www.rfc-editor.org/rfc/rfc7748#section-4.1)):

$$
v^{2} = u^{3} + A u^{2} + u, \qquad A = 486662, \qquad p = 2^{255} - 19
$$

Nhóm có $8\ell$ điểm, với $\ell = 2^{252} + \texttt{0x14def9dea2f79cd65812631a5cf5d3ed}$ là số nguyên tố dài 253 bit. Cofactor là 8, và điểm sinh có $u = 9$. Twist của Curve25519 có $4\ell'$ điểm, với $\ell' = 2^{253} - 55484635554744707071703875581767296995$ cũng là số nguyên tố ([Bernstein 2006, mục 3](https://cr.yp.to/ecdh/curve25519-20060209.pdf#page=8)). Mục 8.3 cho thấy hai con số này là lý do X25519 không cần kiểm khóa công khai.

Đường cong Montgomery tương đương song hữu tỷ (birationally equivalent) với một đường cong Weierstrass ngắn. Phép đổi biến $x = u + A/3$, $y = v$ biến Curve25519 thành đường cong W-25519 của SP 800-186 ([SP 800-186 phụ lục B.2](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-186.pdf#page=44), [mục 3.2.1.6](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-186.pdf#page=25)):

$$
y^{2} = x^{3} + \frac{3 - A^{2}}{3} x + \frac{2A^{3} - 9A}{27}
$$

Hai dạng mô tả cùng một nhóm. Dạng Montgomery được chọn vì nó cho phép tính $kP$ chỉ bằng tọa độ $u$ (mục 6.3). Lab ở mục 6.5 dùng phép đổi biến trên để tính lại các bước của X25519 bằng thư viện Weierstrass.

### 6.2. Giải mã khóa và tọa độ u

RFC 7748 mục 5 định nghĩa hai hàm đọc đầu vào. Cả hai đọc 32 byte theo little-endian, tức byte 0 là byte thấp nhất, ngược với P-256.

Hàm decodeScalar25519 ép khóa riêng $k$ về một dạng cố định, gọi là clamp ([RFC 7748 mục 5](https://www.rfc-editor.org/rfc/rfc7748#section-5)):

- `k[0] &= 248` xóa bit 0, 1 và 2, nên $k$ là bội của 8, tức bội của cofactor.
- `k[31] &= 127` xóa bit 255.
- `k[31] |= 64` đặt bit 254.

RFC 7748 nói kết quả có dạng $2^{254} + 8m$ với $0 \le m < 2^{251}$, nhưng không nói lý do. Lý do nằm trong các lựa chọn thiết kế mà Bernstein liệt kê cho Curve25519 ([Bernstein 2006, mục 1](https://cr.yp.to/ecdh/curve25519-20060209.pdf#page=4)), mỗi lựa chọn ứng với một phần của dạng đó. Bit 254 luôn bằng 1 là lựa chọn đặt bit 1 cao nhất ở một vị trí cố định: mọi khóa có cùng độ dài bit, nên ladder chạy cùng số bước với mọi khóa. Hệ số 8 là lựa chọn nhân khóa với một lũy thừa nhỏ của 2, để tính tới cofactor của đường cong và của twist. Cofactor của đường cong là 8 và của twist là 4, nên một bội của 8 khử được cả hai. Mục 8.3 cho thấy tác dụng của hệ số 8.

Hàm decodeUCoordinate đọc tọa độ $u$ của khóa công khai. RFC 7748 mục 5 đặt hai quy tắc MUST. Thứ nhất, X25519 phải che (mask) bit cao nhất của byte cuối, tức bit 255. Thứ hai, bản cài phải nhận các giá trị không chính tắc (non-canonical) từ $2^{255} - 19$ tới $2^{255} - 1$, và xử lý chúng như đã rút gọn modulo $p$. Vì hai quy tắc này, mọi chuỗi 32 byte đều là một tọa độ $u$ hợp lệ.

### 6.3. Ladder chỉ dùng tọa độ u

RFC 7748 mục 5 cho thuật toán dưới dạng Montgomery ladder trên tọa độ $u$ viết theo dạng projective: $(x_2 : z_2)$ là $R_0$ với $u(R_0) = x_2 / z_2$, và $(x_3 : z_3)$ là $R_1$. Ban đầu $(x_2 : z_2) = (1 : 0)$ là $\mathcal{O}$, $(x_3 : z_3) = (u : 1)$ là $P$, và $x_1 = u$. Mỗi bit $k_t$, từ $t = 254$ xuống 0, làm các phép tính sau:

$$
\begin{aligned}
A &= x_2 + z_2, & AA &= A^{2}, & B &= x_2 - z_2, & BB &= B^{2}, & E &= AA - BB \\
C &= x_3 + z_3, & D &= x_3 - z_3, & DA &= D \cdot A, & CB &= C \cdot B & & \\
x_3 &= (DA + CB)^{2}, & z_3 &= x_1 (DA - CB)^{2}, & x_2 &= AA \cdot BB, & z_2 &= E \, (AA + a_{24} E) & &
\end{aligned}
$$

Trong khối này, $A$, $B$, $E$ là tên biến tạm của RFC 7748, không phải hệ số $A = 486662$ của đường cong hay đường cong $E$. Dòng cuối tính cùng lúc $2R_0$ vào $(x_2 : z_2)$ và $R_0 + R_1$ vào $(x_3 : z_3)$:

- **Nhân đôi.** $x_2 = (x_2 + z_2)^{2} (x_2 - z_2)^{2}$, và $E = AA - BB = 4 x_2 z_2$. Công thức chỉ cần $u$ của $R_0$.
- **Cộng vi phân (differential addition).** $DA + CB = 2(x_2 x_3 - z_2 z_3)$ và $DA - CB = 2(x_3 z_2 - x_2 z_3)$. Hai dòng $x_3$, $z_3$ là công thức của [Montgomery 1987](https://doi.org/10.1090/S0025-5718-1987-0866113-7), trang 261: biết $u(R_0)$, $u(R_1)$ và $u(R_1 - R_0) = x_1$ thì tính được $u(R_0 + R_1)$ mà không cần $v$. Hiệu $R_1 - R_0 = P$ cố định của ladder (mục 4.2) cho đúng đầu vào $x_1$ đó.
- **Hằng số $a_{24}$.** RFC 7748 dùng $a_{24} = (486662 - 2)/4 = 121665$. Montgomery 1987 và OpenSSL dùng $(486662 + 2)/4 = 121666$ với $BB$ thay cho $AA$. Trong OpenSSL, phép nhân với 121666 nằm ở [dòng 249 của curve25519.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/curve25519.c#L249) cho bản cơ số $2^{64}$, bản mà CPU đo dùng, và ở [dòng 741](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/curve25519.c#L741) cho bản cơ số $2^{51}$. Hai cách cho cùng kết quả, vì $AA = BB + E$:

$$
AA + 121665 \, E = BB + E + 121665 \, E = BB + 121666 \, E
$$

Nhánh $k_t = 1$ của mục 4.2 chính là nhánh $k_t = 0$ với $R_0$ và $R_1$ đổi chỗ trước và sau. Vì vậy ladder đổi chỗ hai cặp $(x_2, z_2)$ và $(x_3, z_3)$ khi bit bằng 1, tính dãy công thức trên, rồi đổi lại. Hai lần đổi liền nhau triệt tiêu nhau, nên chỉ cần đổi khi bit hiện tại khác bit trước, và biến `swap` nhớ bit trước. Phép đổi chỗ dùng hàm cswap thay cho lệnh `if`. RFC 7748 viết cswap SHOULD chạy trong thời gian hằng, không phụ thuộc đối số swap. Thư viện cài [`cswap()`](code/x25519.hpp#L155-L163) bằng mặt nạ (mask): cùng một dãy lệnh XOR cho cả hai giá trị của bit. Sau 255 bước, ladder cswap thêm một lần theo `swap`, lúc này bằng bit 0 của khóa. Khóa đã clamp có bit 0 bằng 0, nên với X25519 lần đổi cuối không đổi gì, nhưng ladder dùng cho một số nguyên bất kỳ thì cần nó. Output là $u = x_2 \cdot z_2^{p-2}$. Mỗi bước tốn 5M + 4S và một phép nhân với hằng số nhỏ $a_{24}$, với mọi giá trị của bit. Hàm [`scalarmult()`](code/x25519.hpp#L175-L207) cài thuật toán theo đúng thứ tự dòng của RFC.

### 6.4. Số học trên năm limb 51 bit

$p = 2^{255} - 19$ được chọn để phép rút gọn rẻ: $2^{255} \equiv 19 \pmod p$. Thư viện viết một phần tử thành năm limb 51 bit, lưu trong `uint64_t`:

$$
x = v_0 + v_1 2^{51} + v_2 2^{102} + v_3 2^{153} + v_4 2^{204}, \qquad 0 \le v_i < 2^{52}
$$

Tích của hai phần tử có 25 tích con $a_i b_j$, mỗi tích con thuộc vị trí $2^{51(i+j)}$. Tích con nào có $i + j \ge 5$ thì vượt $2^{255}$, và nhân với 19 để quay về vị trí $i + j - 5$. Ví dụ limb thấp nhất của tích:

$$
r_0 = a_0 b_0 + 19 \, (a_1 b_4 + a_2 b_3 + a_3 b_2 + a_4 b_1)
$$

Sau phép nhân, phần trên bit 51 của mỗi limb chuyển sang limb kế tiếp. Phần tràn của limb cao nhất quay về $v_0$ sau khi nhân 19 ([`mul()`](code/x25519.hpp#L77-L100), [`carry()`](code/x25519.hpp#L47-L59)). Phần tràn quay về này không được carry tiếp, nên một limb có thể vượt $2^{51}$ một chút: $v_0$ sau `carry()`, $v_1$ sau `mul()`. Vì vậy thư viện chỉ dựa vào cận $2^{52}$ cho mọi limb. Khi đó mỗi tích con nhỏ hơn $2^{104}$, và tổng năm số hạng kể cả hệ số 19 nhỏ hơn $2^{111}$, nên vừa trong `unsigned __int128` mà không tràn. Khi xuất ra 32 byte, [`to_bytes()`](code/x25519.hpp#L132-L151) đưa giá trị về đoạn $[0, p-1]$ duy nhất, như hàm encodeUCoordinate của RFC 7748 đòi.

OpenSSL 3.0.2 trên x86-64 có hai bản cài assembly. CPU có BMI2 và ADX thì dùng bản cơ số $2^{64}$ với lệnh MULX, ADCX và ADOX. CPU không có thì dùng bản cơ số $2^{51}$ như thư viện ([curve25519.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/curve25519.c#L696-L716)). CPU đo có cả hai cờ (mục 9.1).

### 6.5. Kiểm với RFC 7748

Chương trình dưới đây đọc file text của RFC 7748 và so thư viện với mọi vector của RFC: hai vector ở mục 5.2, chuỗi lặp 1, 1000 và 1000000 lần, và ví dụ Diffie-Hellman ở mục 6.1. Nó so cả với OpenSSL. Cuối cùng nó in vài bước của ladder, rồi tính lại chính các bước đó bằng thư viện Weierstrass trên W-25519:

<details>
<summary>Code</summary>

```cpp
// X25519 from code/x25519.hpp checked against RFC 7748 (section 5.2 vectors and iterations,
// section 6.1 Diffie-Hellman) and OpenSSL, then the ladder states recomputed on the
// isomorphic short Weierstrass curve W-25519 (SP 800-186 section 3.2.1.6, Appendix B.2).
// All expected values are read from rfc7748.txt at run time.
// Build and run:
//   curl -s https://www.rfc-editor.org/rfc/rfc7748.txt -o rfc7748.txt
//   g++ -std=c++17 -O2 -Wall -Wextra x25519_rfc.cpp -o x25519_rfc -lcrypto && taskset -c 3 ./x25519_rfc

#include <openssl/bn.h>
#include <openssl/evp.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "code/ec.hpp"
#include "code/x25519.hpp"

using x25519::bytes;

// The RFC text without its page breaks: form feeds, "[Page N]" footers and running headers.
struct rfc_text {
    std::vector<std::string> lines;
    size_t pos = 0;

    explicit rfc_text(const char* path) {
        std::ifstream in(path);
        if (!in) throw std::runtime_error("cannot open rfc7748.txt");
        std::string line;
        while (std::getline(in, line)) {
            line.erase(std::remove(line.begin(), line.end(), '\f'), line.end());
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.find("[Page ") != std::string::npos || line.rfind("RFC 7748 ", 0) == 0) continue;
            lines.push_back(line);
        }
    }

    static std::string trim(const std::string& s) {
        size_t b = s.find_first_not_of(' '), e = s.find_last_not_of(' ');
        return b == std::string::npos ? "" : s.substr(b, e - b + 1);
    }

    // Move past the next line equal to label, searching from the current position.
    void find(const std::string& label) {
        for (size_t i = pos; i < lines.size(); ++i)
            if (trim(lines[i]) == label) {
                pos = i + 1;
                return;
            }
        throw std::runtime_error("label not found: " + label);
    }

    // The value after label: all following hex/decimal lines joined, blank lines skipped.
    std::string value(const std::string& label) {
        find(label);
        std::string v;
        for (; pos < lines.size(); ++pos) {
            const std::string t = trim(lines[pos]);
            if (t.empty()) continue;
            if (t.find_first_not_of("0123456789abcdef") != std::string::npos) break;
            v += t;
        }
        return v;
    }
};

static bytes ossl_x25519(const bytes& k, const bytes& u) {
    EVP_PKEY* priv = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, k.data(), 32);
    EVP_PKEY* pub = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, u.data(), 32);
    EVP_PKEY_CTX* ctx = priv ? EVP_PKEY_CTX_new(priv, nullptr) : nullptr;
    bytes out{};
    size_t len = out.size();
    const bool ok = pub && ctx && EVP_PKEY_derive_init(ctx) > 0 && EVP_PKEY_derive_set_peer(ctx, pub) > 0 &&
                    EVP_PKEY_derive(ctx, out.data(), &len) > 0 && len == 32;
    EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(pub);
    EVP_PKEY_free(priv);
    if (!ok) throw std::runtime_error("OpenSSL X25519 derive failed");
    return out;
}

// Little-endian 32 bytes as a base-10 string, through OpenSSL BIGNUM.
static std::string dec(const bytes& b) {
    BIGNUM* bn = BN_lebin2bn(b.data(), 32, nullptr);
    char* s = BN_bn2dec(bn);
    std::string r(s);
    OPENSSL_free(s);
    BN_free(bn);
    return r;
}

static ec::u256 le_int(const bytes& b) {
    bytes be = b;
    std::reverse(be.begin(), be.end());
    return ec::u256::from_bytes(be.data(), 32);
}

static bytes le_bytes(const ec::u256& x) {
    bytes b;
    x.to_bytes(b.data(), 32);
    std::reverse(b.begin(), b.end());
    return b;
}

static std::string hex8(const bytes& b) { return x25519::to_hex(b).substr(0, 16) + "..."; }
static const char* same(bool eq) { return eq ? "same" : "differs"; }

static void vector_inputs(rfc_text& rfc, int no, bytes& k, bytes& u, bytes& out) {
    const std::string k_hex = rfc.value("Input scalar:");
    const std::string k_dec = rfc.value("Input scalar as a number (base 10):");
    const std::string u_hex = rfc.value("Input u-coordinate:");
    const std::string u_dec = rfc.value("Input u-coordinate as a number (base 10):");
    out = x25519::from_hex(rfc.value("Output u-coordinate:"));
    k = x25519::from_hex(k_hex);
    u = x25519::from_hex(u_hex);
    const bytes kc = x25519::clamp(k);
    std::printf("Vector %d (RFC 7748 5.2)\n", no);
    std::printf("  k        %s\n  clamp(k) %s\n", k_hex.c_str(), x25519::to_hex(kc).c_str());
    std::printf("  byte 0: %02x -> %02x, byte 31: %02x -> %02x\n", k[0], kc[0], k[31], kc[31]);
    std::printf("  clamp(k) base 10 %s  RFC: %s\n", dec(kc).c_str(), same(dec(kc) == k_dec));
    bytes um = u;
    um[31] &= 0x7f;
    if (um != u) {
        std::printf("  u byte 31: %02x -> %02x after masking bit 255\n", u[31], um[31]);
        std::printf("  u base 10 raw    %s  RFC: %s\n", dec(u).c_str(), same(dec(u) == u_dec));
    }
    std::printf("  u base 10 %s %s  RFC: %s\n", um != u ? "masked" : "      ", dec(um).c_str(), same(dec(um) == u_dec));
}

int main() {
    rfc_text rfc("rfc7748.txt");
    rfc.find("5.2.  Test Vectors");
    rfc.find("X25519:");
    bytes k1, u1, out1, k2, u2, out2;
    vector_inputs(rfc, 1, k1, u1, out1);
    vector_inputs(rfc, 2, k2, u2, out2);

    std::printf("Outputs X25519(k, u)\n");
    const bytes* vec[2][3] = {{&k1, &u1, &out1}, {&k2, &u2, &out2}};
    for (int i = 0; i < 2; ++i) {
        const bytes r = x25519::scalarmult(*vec[i][0], *vec[i][1]);
        std::printf("  vector %d %s  RFC: %s  OpenSSL: %s\n", i + 1, x25519::to_hex(r).c_str(),
                    same(r == *vec[i][2]), same(ossl_x25519(*vec[i][0], *vec[i][1]) == r));
    }

    const bytes start = x25519::from_hex(rfc.value("For X25519:"));
    rfc.find("X25519:");
    const bytes it1 = x25519::from_hex(rfc.value("After one iteration:"));
    const bytes it1000 = x25519::from_hex(rfc.value("After 1,000 iterations:"));
    const bytes it1m = x25519::from_hex(rfc.value("After 1,000,000 iterations:"));
    std::printf("Iterations from k = u = %s (k' = X25519(k, u), u = old k)\n", hex8(start).c_str());
    bytes k = start, u = start, ok = start, ou = start;
    for (int i = 1; i <= 1000; ++i) {
        const bytes next = x25519::scalarmult(k, u);
        u = k;
        k = next;
        const bytes onext = ossl_x25519(ok, ou);
        ou = ok;
        ok = onext;
        if (i == 1 || i == 1000)
            std::printf("  %-9s %s  RFC: %s  OpenSSL: %s\n", i == 1 ? "1" : "1,000", x25519::to_hex(k).c_str(),
                        same(k == (i == 1 ? it1 : it1000)), same(ok == k));
    }
    for (int i = 1001; i <= 1000000; ++i) {
        const bytes next = x25519::scalarmult(k, u);
        u = k;
        k = next;
    }
    std::printf("  %-9s %s  RFC: %s\n", "1,000,000", x25519::to_hex(k).c_str(), same(k == it1m));

    rfc.find("6.1.  Curve25519");
    const bytes a = x25519::from_hex(rfc.value("Alice's private key, a:"));
    const bytes ka = x25519::from_hex(rfc.value("Alice's public key, X25519(a, 9):"));
    const bytes b = x25519::from_hex(rfc.value("Bob's private key, b:"));
    const bytes kb = x25519::from_hex(rfc.value("Bob's public key, X25519(b, 9):"));
    const bytes K = x25519::from_hex(rfc.value("Their shared secret, K:"));
    const bytes my_ka = x25519::scalarmult(a, x25519::basepoint), my_kb = x25519::scalarmult(b, x25519::basepoint);
    const bytes k_alice = x25519::scalarmult(a, my_kb), k_bob = x25519::scalarmult(b, my_ka);
    std::printf("RFC 7748 6.1\n");
    std::printf("  K_A = X25519(a, 9)   %s  RFC: %s\n", x25519::to_hex(my_ka).c_str(), same(my_ka == ka));
    std::printf("  K_B = X25519(b, 9)   %s  RFC: %s\n", x25519::to_hex(my_kb).c_str(), same(my_kb == kb));
    std::printf("  X25519(a, K_B)       %s  RFC: %s\n", x25519::to_hex(k_alice).c_str(), same(k_alice == K));
    std::printf("  X25519(b, K_A)       %s  RFC: %s\n", x25519::to_hex(k_bob).c_str(), same(k_bob == K));

    std::printf("Ladder, vector 1: R0 = [k >> t]P, R1 = R0 + P, u = x / z (first 8 bytes, little-endian)\n");
    std::printf("    t  k_t  u(R0)                u(R1)\n");
    const std::vector<int> ts = {254, 253, 252, 0};
    std::map<int, std::pair<bytes, bytes>> rung;
    x25519::scalarmult(k1, u1, [&](int t, int bit, const x25519::fe& x2, const x25519::fe& z2,
                                   const x25519::fe& x3, const x25519::fe& z3) {
        if (std::find(ts.begin(), ts.end(), t) == ts.end()) return;
        rung[t] = {x25519::ratio(x2, z2), x25519::ratio(x3, z3)};
        std::printf("  %3d  %d    %s  %s\n", t, bit, hex8(rung[t].first).c_str(), hex8(rung[t].second).c_str());
    });

    // Curve25519 v^2 = u^3 + A u^2 + u  ->  y^2 = x^3 + a x + b, x = u + A/3, y = v.
    const ec::u256 p = ec::u256::from_hex("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffed");
    const ec::fp256 f(p);
    const ec::u256 A = 486662;
    const auto Af = f.from(A), A2 = f.sqr(Af), A3 = f.mul(A2, Af);
    const auto third = f.mul(Af, f.inv(f.from(3)));
    const auto wa = f.mul(f.sub(f.from(3), A2), f.inv(f.from(3)));
    const auto wb = f.mul(f.sub(f.add(A3, A3), f.mul(f.from(9), Af)), f.inv(f.from(27)));
    // W-25519 a, b, Gx, Gy, n as printed in SP 800-186 section 3.2.1.6.
    const ec::u256 sp_a = ec::u256::from_hex("2aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa984914a144");
    const ec::u256 sp_b = ec::u256::from_hex("7b425ed097b425ed097b425ed097b425ed097b425ed097b4260b5e9c7710c864");
    const ec::u256 sp_gx = ec::u256::from_hex("2aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaad245a");
    const ec::u256 sp_gy = ec::u256::from_hex("5f51e65e475f794b1fe122d388b72eb36dc2b28192839e4dd6163a5d81312c14");
    const ec::u256 n = ec::u256::from_hex("1000000000000000000000000000000014def9dea2f79cd65812631a5cf5d3ed");
    const ec::curve<ec::fp256> c = ec::make_curve(f, f.to_int(wa), f.to_int(wb), sp_gx, sp_gy, n, 8, "W-25519");
    std::printf("Weierstrass form, x = u + A/3 (SP 800-186 B.2; W-25519 in 3.2.1.6)\n");
    std::printf("  a = (3 - A^2)/3     %s  SP 800-186: %s\n", f.to_int(wa).hex().c_str(), same(f.to_int(wa) == sp_a));
    std::printf("  b = (2A^3 - 9A)/27  %s  SP 800-186: %s\n", f.to_int(wb).hex().c_str(), same(f.to_int(wb) == sp_b));
    const bool g_ok = f.to_int(f.add(f.from(9), third)) == sp_gx;
    std::printf("  u = 9 -> x = 9 + A/3 = Gx: %s, (Gx, Gy) on curve: %s\n", same(g_ok), ec::on_curve(c, c.G) ? "yes" : "no");
    bytes u2m = u2;
    u2m[31] &= 0x7f;
    ec::point<ec::fp256> tw;
    const bool v2_square = ec::sqrt_mod(f, ec::rhs(c, f.add(f.from(le_int(u2m)), third)), tw.y);
    std::printf("  vector 2 u: x^3 + a x + b is %s\n", v2_square ? "a square" : "not a square (u is on the twist)");
    ec::point<ec::fp256> P;
    P.inf = false;
    P.x = f.add(f.from(le_int(u1)), third);
    const bool v1_square = ec::sqrt_mod(f, ec::rhs(c, P.x), P.y);
    std::printf("  vector 1 u: x^3 + a x + b is %s, P = (u + A/3, y) on curve: %s\n",
                v1_square ? "a square" : "not a square", ec::on_curve(c, P) ? "yes" : "no");
    std::printf("    t  m = k >> t  x([m]P) - A/3        x([m+1]P) - A/3      same as ladder\n");
    const ec::u256 kc = le_int(x25519::clamp(k1));
    for (int t : ts) {
        const ec::u256 m = ec::shr(kc, t);
        const ec::point<ec::fp256> Q0 = ec::mul(c, m, P), Q1 = ec::add(c, Q0, P);
        const bytes w0 = le_bytes(f.to_int(f.sub(Q0.x, third))), w1 = le_bytes(f.to_int(f.sub(Q1.x, third)));
        const std::string ms = m.bits() <= 32 ? std::to_string(m.w[0]) : "clamp(k)";
        const bool eq = w0 == rung[t].first && w1 == rung[t].second;
        std::printf("  %3d  %-10s  %s  %s  %s\n", t, ms.c_str(), hex8(w0).c_str(), hex8(w1).c_str(), eq ? "yes" : "no");
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s https://www.rfc-editor.org/rfc/rfc7748.txt -o rfc7748.txt
g++ -std=c++17 -O2 -Wall -Wextra x25519_rfc.cpp -o x25519_rfc -lcrypto && taskset -c 3 ./x25519_rfc
# -> Vector 1 (RFC 7748 5.2)
# ->   k        a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4
# ->   clamp(k) a046e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449a44
# ->   byte 0: a5 -> a0, byte 31: c4 -> 44
# ->   clamp(k) base 10 31029842492115040904895560451863089656472772604678260265531221036453811406496  RFC: same
# ->   u base 10        34426434033919594451155107781188821651316167215306631574996226621102155684838  RFC: same
# -> Vector 2 (RFC 7748 5.2)
# ->   k        4b66e9d4d1b4673c5ad22691957d6af5c11b6421e0ea01d42ca4169e7918ba0d
# ->   clamp(k) 4866e9d4d1b4673c5ad22691957d6af5c11b6421e0ea01d42ca4169e7918ba4d
# ->   byte 0: 4b -> 48, byte 31: 0d -> 4d
# ->   clamp(k) base 10 35156891815674817266734212754503633747128614016119564763269015315466259359304  RFC: same
# ->   u byte 31: 93 -> 13 after masking bit 255
# ->   u base 10 raw    66779901969842027605876251890954603246052331132842480964984187926304357556709  RFC: differs
# ->   u base 10 masked 8883857351183929894090759386610649319417338800022198945255395922347792736741  RFC: same
# -> Outputs X25519(k, u)
# ->   vector 1 c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552  RFC: same  OpenSSL: same
# ->   vector 2 95cbde9476e8907d7aade45cb4b873f88b595a68799fa152e6f8f7647aac7957  RFC: same  OpenSSL: same
# -> Iterations from k = u = 0900000000000000... (k' = X25519(k, u), u = old k)
# ->   1         422c8e7a6227d7bca1350b3e2bb7279f7897b87bb6854b783c60e80311ae3079  RFC: same  OpenSSL: same
# ->   1,000     684cf59ba83309552800ef566f2f4d3c1c3887c49360e3875f2eb94d99532c51  RFC: same  OpenSSL: same
# ->   1,000,000 7c3911e0ab2586fd864497297e575e6f3bc601c0883c30df5f4dd2d24f665424  RFC: same
# -> RFC 7748 6.1
# ->   K_A = X25519(a, 9)   8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a  RFC: same
# ->   K_B = X25519(b, 9)   de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f  RFC: same
# ->   X25519(a, K_B)       4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742  RFC: same
# ->   X25519(b, K_A)       4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742  RFC: same
# -> Ladder, vector 1: R0 = [k >> t]P, R1 = R0 + P, u = x / z (first 8 bytes, little-endian)
# ->     t  k_t  u(R0)                u(R1)
# ->   254  1    e6db6867583030db...  cd1c763b15ea29cf...
# ->   253  0    cd1c763b15ea29cf...  d1b93b556f821a54...
# ->   252  0    00cea533adc5e304...  a62f46866281dd9a...
# ->     0  0    c3da55379de9c690...  43abc7901c643279...
# -> Weierstrass form, x = u + A/3 (SP 800-186 B.2; W-25519 in 3.2.1.6)
# ->   a = (3 - A^2)/3     2aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa984914a144  SP 800-186: same
# ->   b = (2A^3 - 9A)/27  7b425ed097b425ed097b425ed097b425ed097b425ed097b4260b5e9c7710c864  SP 800-186: same
# ->   u = 9 -> x = 9 + A/3 = Gx: same, (Gx, Gy) on curve: yes
# ->   vector 2 u: x^3 + a x + b is not a square (u is on the twist)
# ->   vector 1 u: x^3 + a x + b is a square, P = (u + A/3, y) on curve: yes
# ->     t  m = k >> t  x([m]P) - A/3        x([m+1]P) - A/3      same as ladder
# ->   254  1           e6db6867583030db...  cd1c763b15ea29cf...  yes
# ->   253  2           cd1c763b15ea29cf...  d1b93b556f821a54...  yes
# ->   252  4           00cea533adc5e304...  a62f46866281dd9a...  yes
# ->     0  clamp(k)    c3da55379de9c690...  43abc7901c643279...  yes
```

</details>

Đọc output theo từng nhóm:

- **Clamp.** Vector 1: byte 0 `a5` thành `a0` vì xóa ba bit thấp, byte 31 `c4` thành `44` vì xóa bit 255, còn bit 254 đã bằng 1 nên không đổi. Vector 2: `4b` thành `48`, `0d` thành `4d` vì đặt bit 254. Số thập phân mà RFC in ở dòng "Input scalar as a number (base 10)" là khóa đã clamp.
- **Che bit 255.** Byte 31 của $u$ trong vector 2 là `93`, có bit 255 bằng 1. Đọc cả 256 bit thì giá trị lớn hơn số RFC in đúng $2^{255}$. Sau khi che bit đó, byte 31 thành `13` và giá trị khớp RFC.
- **Output và chuỗi lặp.** Hai output của mục 5.2, ba giá trị lặp và cả ba giá trị của ví dụ ở mục 6.1 đều khớp RFC. OpenSSL cho cùng kết quả. Chuỗi 1000000 lần chỉ chạy bằng thư viện.
- **Các bước của ladder.** Sau bước $t$, $R_0 = \lfloor k / 2^{t} \rfloor P$. Khóa đã clamp có bit 254, 253, 252 là 1, 0, 0, nên $R_0$ lần lượt là $P$, $2P$, $4P$. Ở $t = 254$, $u(R_0)$ là chính $u$ đầu vào `e6db6867...`. Ở $t = 0$, $u(R_0)$ là output `c3da5537...`.
- **Tính lại bằng W-25519.** Hệ số $a$, $b$ tính từ $A$ khớp W-25519 của SP 800-186, và $u = 9$ ứng với $G_x$ của W-25519. $u$ của vector 1 cho một điểm trên đường cong. Hàm `ec::mul` tính $mP$ với $m = \lfloor k / 2^{t} \rfloor$, và $x - A/3$ của kết quả khớp $u(R_0)$ của ladder ở cả 4 bước. Đây là phép tính độc lập: khác dạng đường cong, khác công thức, và khác cả code số học trên trường.
- **Vector 2 nằm trên twist.** Vế phải với $u$ của vector 2 không phải số chính phương, nên không có $v$ nào. Điểm đó nằm trên twist, không nằm trên Curve25519. X25519 vẫn ra đúng output của RFC, vì ladder không bao giờ cần $v$ (mục 8.3).

## 7. Bí mật chung và KDF

Bí mật chung là một phần tử của trường, ghi thành chuỗi byte có độ dài cố định:

- **P-256.** $Z$ là tọa độ x của $d_A Q_B$, ghi thành 32 byte big-endian. RFC 8446 mục 7.4.2 viết rằng chuỗi này có độ dài cố định với mỗi trường, và các byte 0 ở đầu MUST NOT bị cắt ([RFC 8446 mục 7.4.2](https://www.rfc-editor.org/rfc/rfc8446#section-7.4.2)).
- **X25519.** $Z$ là 32 byte output của X25519, little-endian. RFC 8446 mục 7.4.2 viết rằng output này được dùng nguyên, không xử lý gì.

Hai chuỗi này không phải chuỗi 32 byte ngẫu nhiên đều. Chương trình dưới đây đếm những điểm lệch đó trên 100000 lần trao đổi khóa, rồi tìm một $Z$ của P-256 bắt đầu bằng byte `00`. Nó đưa $Z$ đó vào HKDF-Extract như TLS 1.3 làm, với salt của một handshake không có PSK lấy từ [RFC 8448 mục 3](https://www.rfc-editor.org/rfc/rfc8448#section-3):

<details>
<summary>Code</summary>

```cpp
// The shared secret is a field element written with a fixed length, not a
// uniform 32-byte string. X25519: the top bit is always 0 and byte 31 is 0
// twice as often as a random byte. P-256: only about half of the x in [0, p)
// are x-coordinates, and Z starts with a 00 byte in about 1 handshake in 256.
// Such a Z written without padding gives a different TLS 1.3 Handshake Secret.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra zbytes.cpp -o zbytes -lcrypto && ./zbytes
// Seeds 1-4 make the run repeatable; never make real keys with mt19937_64.

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/obj_mac.h>
#include <openssl/param_build.h>

#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "code/ec.hpp"
#include "code/x25519.hpp"

using ec::u256;

// 32 random bytes, read as a big-endian integer.
static u256 random_u256(std::mt19937_64& rng) {
    u256 x;
    for (auto& w : x.w) w = rng();
    return x;
}

// An OpenSSL P-256 key pair with private key d.
static EVP_PKEY* make_key(const EC_GROUP* g, const u256& d) {
    uint8_t db[32], pub[65];
    d.to_bytes(db, 32);
    BIGNUM* bn = BN_bin2bn(db, 32, nullptr);
    EC_POINT* q = EC_POINT_new(g);
    EC_POINT_mul(g, q, bn, nullptr, nullptr, nullptr);
    EC_POINT_point2oct(g, q, POINT_CONVERSION_UNCOMPRESSED, pub, sizeof pub, nullptr);
    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    OSSL_PARAM_BLD_push_utf8_string(bld, OSSL_PKEY_PARAM_GROUP_NAME, "prime256v1", 0);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_PRIV_KEY, bn);
    OSSL_PARAM_BLD_push_octet_string(bld, OSSL_PKEY_PARAM_PUB_KEY, pub, sizeof pub);
    OSSL_PARAM* params = OSSL_PARAM_BLD_to_param(bld);
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
    EVP_PKEY* key = nullptr;
    EVP_PKEY_fromdata_init(ctx);
    EVP_PKEY_fromdata(ctx, &key, EVP_PKEY_KEYPAIR, params);
    EVP_PKEY_CTX_free(ctx);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(bld);
    EC_POINT_free(q);
    BN_free(bn);
    return key;
}

// Z from EVP_PKEY_derive: A's private key with B's public key.
static std::vector<uint8_t> derive(EVP_PKEY* a, EVP_PKEY* b) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_pkey(nullptr, a, nullptr);
    size_t len = 0;
    EVP_PKEY_derive_init(ctx);
    EVP_PKEY_derive_set_peer(ctx, b);
    EVP_PKEY_derive(ctx, nullptr, &len);
    std::vector<uint8_t> z(len);
    EVP_PKEY_derive(ctx, z.data(), &len);
    z.resize(len);
    EVP_PKEY_CTX_free(ctx);
    return z;
}

// HKDF-Extract(salt, IKM) with SHA-256: the 32-byte PRK.
static std::vector<uint8_t> hkdf_extract(std::vector<uint8_t> salt, std::vector<uint8_t> ikm) {
    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "HKDF", nullptr);
    EVP_KDF_CTX* ctx = EVP_KDF_CTX_new(kdf);
    int mode = EVP_KDF_HKDF_MODE_EXTRACT_ONLY;
    char digest[] = "SHA256";
    const OSSL_PARAM params[] = {
        OSSL_PARAM_construct_int(OSSL_KDF_PARAM_MODE, &mode),
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, digest, 0),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, salt.data(), salt.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, ikm.data(), ikm.size()),
        OSSL_PARAM_construct_end(),
    };
    std::vector<uint8_t> prk(32);
    EVP_KDF_derive(ctx, prk.data(), prk.size(), params);
    EVP_KDF_CTX_free(ctx);
    EVP_KDF_free(kdf);
    return prk;
}

// A private key in [1, n).
static u256 random_scalar(std::mt19937_64& rng, const u256& n) {
    for (;;) {
        u256 d = random_u256(rng);
        if (!d.is_zero() && d < n) return d;
    }
}

int main() {
    const int count = 100000;

    // 1. X25519 shared secrets, 32 bytes little-endian.
    {
        std::mt19937_64 rng(1);
        u256 p;
        ec::sub_to(p, u256::from_hex("8000000000000000000000000000000000000000000000000000000000000000"),
                   u256(19));
        int agree = 0, top = 0, ge_p = 0, byte31_zero = 0;
        long ones = 0;
        for (int i = 0; i < count; ++i) {
            x25519::bytes a, b;
            for (auto* k : {&a, &b})
                for (int j = 0; j < 32; j += 8) {
                    const uint64_t w = rng();
                    for (int t = 0; t < 8; ++t) (*k)[j + t] = uint8_t(w >> (8 * t));
                }
            const x25519::bytes pa = x25519::scalarmult(a, x25519::basepoint);
            const x25519::bytes pb = x25519::scalarmult(b, x25519::basepoint);
            const x25519::bytes z = x25519::scalarmult(a, pb);
            agree += z == x25519::scalarmult(b, pa);
            uint8_t be[32];
            for (int j = 0; j < 32; ++j) be[j] = z[31 - j];
            const u256 v = u256::from_bytes(be, 32);
            top += v.bit(255);
            ge_p += !(v < p);
            for (int t = 0; t < 255; ++t) ones += v.bit(t);
            byte31_zero += z[31] == 0;
        }
        std::printf("X25519, %d key pairs (seed 1), Z = X25519(a, X25519(b, 9))\n", count);
        std::printf("  X25519(a, Pb) == X25519(b, Pa)   %d\n", agree);
        std::printf("  bit 255 set                      %d\n", top);
        std::printf("  value >= p = 2^255 - 19          %d\n", ge_p);
        std::printf("  1 bits among bits 0..254         %.5f of %ld bits\n", double(ones) / (255.0 * count),
                    255L * count);
        std::printf("  byte 31 == 00                    %d = 1/%.1f\n", byte31_zero,
                    double(count) / byte31_zero);
    }

    // 2. P-256: which x in [0, p) have a y.
    const ec::curve<ec::fp256> c = ec::p256();
    {
        std::mt19937_64 rng(2);
        const u256 p = c.f.modulus();
        u256 half;
        ec::sub_to(half, p, u256(1));
        half = ec::shr(half, 1);
        int square = 0;
        for (int i = 0; i < count;) {
            const u256 x = random_u256(rng);
            if (!(x < p)) continue;
            ++i;
            square += c.f.eq(c.f.pow(ec::rhs(c, c.f.from(x)), half), c.f.one());
        }
        u256 gap, form;
        ec::sub_to(gap, u256(0), p);
        form.w[3] = uint64_t(1) << 32;
        ec::sub_to(form, form, u256::from_hex("1" + std::string(48, '0')));
        ec::sub_to(form, form, u256::from_hex("1" + std::string(24, '0')));
        ec::add_to(form, form, u256(1));
        std::printf("P-256, %d random x in [0, p) (seed 2)\n", count);
        std::printf("  x^3 - 3x + b is a square mod p   %d = %.4f\n", square, double(square) / count);
        std::printf("  2^256 - p = %s\n", gap.hex().c_str());
        std::printf("            = 2^224 - 2^192 - 2^96 + 1: %s\n", gap == form ? "yes" : "no");
    }

    // 3. P-256 Z with a leading 00 byte.
    EC_GROUP* g = EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1);
    {
        std::mt19937_64 rng(3);
        int tries = 0;
        u256 da, db;
        std::vector<uint8_t> z;
        do {
            ++tries;
            da = random_scalar(rng, c.n);
            db = random_scalar(rng, c.n);
            EVP_PKEY* a = make_key(g, da);
            EVP_PKEY* b = make_key(g, db);
            z = derive(a, b);
            EVP_PKEY_free(a);
            EVP_PKEY_free(b);
        } while (z[0] != 0);
        const std::vector<uint8_t> lib = ec::ecdh(c, da, ec::mul(c, db, c.G));
        uint8_t dab[32], dbb[32];
        da.to_bytes(dab, 32);
        db.to_bytes(dbb, 32);
        BIGNUM* bna = BN_bin2bn(dab, 32, nullptr);
        BIGNUM* bnb = BN_bin2bn(dbb, 32, nullptr);
        BIGNUM* x = BN_new();
        EC_POINT* qb = EC_POINT_new(g);
        EC_POINT* s = EC_POINT_new(g);
        EC_POINT_mul(g, qb, bnb, nullptr, nullptr, nullptr);
        EC_POINT_mul(g, s, nullptr, qb, bna, nullptr);
        EC_POINT_get_affine_coordinates(g, s, x, nullptr, nullptr);
        std::printf("P-256 key pairs (seed 3) until Z[0] == 00\n");
        std::printf("  tries                            %d\n", tries);
        std::printf("  Z = %s\n", ec::to_hex(z).c_str());
        std::printf("  ec::ecdh(da, ec::mul(db, G))     %s\n", lib == z ? "same Z" : "different Z");
        std::printf("  EVP_PKEY_derive length           %zu\n", z.size());
        std::printf("  BN_num_bytes(x)                  %d\n", BN_num_bytes(x));
        // Derive-Secret(Early Secret, "derived", "") without PSK, RFC 8448 section 3.
        const std::vector<uint8_t> salt =
            ec::from_hex("6f2615a108c702c5678f54fc9dbab69716c076189c48250cebeac3576c3611ba");
        std::vector<uint8_t> unpadded(BN_num_bytes(x));
        BN_bn2bin(x, unpadded.data());
        const std::vector<uint8_t> hs_z = hkdf_extract(salt, z);
        const std::vector<uint8_t> hs_bn = hkdf_extract(salt, unpadded);
        std::printf("  HKDF-Extract with the TLS 1.3 handshake salt (RFC 8448: %s...)\n",
                    ec::to_hex({salt.begin(), salt.begin() + 4}).c_str());
        std::printf("    IKM = Z, %zu bytes                Handshake Secret %s...\n", z.size(),
                    ec::to_hex({hs_z.begin(), hs_z.begin() + 8}).c_str());
        std::printf("    IKM = BN_bn2bin(x), %zu bytes     Handshake Secret %s...\n", unpadded.size(),
                    ec::to_hex({hs_bn.begin(), hs_bn.begin() + 8}).c_str());
        std::printf("    equal: %s\n", hs_z == hs_bn ? "yes" : "no");
        EC_POINT_free(s);
        EC_POINT_free(qb);
        BN_free(x);
        BN_free(bnb);
        BN_free(bna);
    }
    {
        std::mt19937_64 rng(4);
        int zero = 0;
        for (int i = 0; i < count; ++i) {
            EVP_PKEY* a = make_key(g, random_scalar(rng, c.n));
            EVP_PKEY* b = make_key(g, random_scalar(rng, c.n));
            zero += derive(a, b)[0] == 0;
            EVP_PKEY_free(a);
            EVP_PKEY_free(b);
        }
        std::printf("P-256, %d key pairs (seed 4)\n", count);
        std::printf("  Z[0] == 00                       %d = 1/%.1f\n", zero, double(count) / zero);
    }
    EC_GROUP_free(g);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra zbytes.cpp -o zbytes -lcrypto && ./zbytes
# -> X25519, 100000 key pairs (seed 1), Z = X25519(a, X25519(b, 9))
# ->   X25519(a, Pb) == X25519(b, Pa)   100000
# ->   bit 255 set                      0
# ->   value >= p = 2^255 - 19          0
# ->   1 bits among bits 0..254         0.49997 of 25500000 bits
# ->   byte 31 == 00                    750 = 1/133.3
# -> P-256, 100000 random x in [0, p) (seed 2)
# ->   x^3 - 3x + b is a square mod p   49815 = 0.4981
# ->   2^256 - p = 00000000fffffffeffffffffffffffffffffffff000000000000000000000001
# ->             = 2^224 - 2^192 - 2^96 + 1: yes
# -> P-256 key pairs (seed 3) until Z[0] == 00
# ->   tries                            1009
# ->   Z = 00c217dc38b02467e051fc5806b06294f0cebeb56bbc604a59bd96df79d0dda3
# ->   ec::ecdh(da, ec::mul(db, G))     same Z
# ->   EVP_PKEY_derive length           32
# ->   BN_num_bytes(x)                  31
# ->   HKDF-Extract with the TLS 1.3 handshake salt (RFC 8448: 6f2615a1...)
# ->     IKM = Z, 32 bytes                Handshake Secret 8465264333ba203e...
# ->     IKM = BN_bn2bin(x), 31 bytes     Handshake Secret 52e1d5f1faf03ab4...
# ->     equal: no
# -> P-256, 100000 key pairs (seed 4)
# ->   Z[0] == 00                       431 = 1/232.0
```

</details>

Các con số:

- **Bit 255 của X25519 luôn bằng 0.** Output là giá trị chính tắc, nhỏ hơn $p < 2^{255}$. Vì vậy byte 31 chỉ nằm trong đoạn 0 tới 127, và bằng 0 với xác suất khoảng 1/128 thay vì 1/256. Kỳ vọng là $100000 / 128 \approx 781$ với độ lệch chuẩn 28, và lab đếm được 750. Các bit 0 tới 254 có tỷ lệ bit 1 là 0.49997.
- **Chỉ một nửa số $x$ là hoành độ của P-256.** P-256 có $h = 1$ và $n$ lẻ, nên không có điểm nào với $y = 0$. Mỗi $x$ hợp lệ cho đúng hai điểm, nên có $(n - 1)/2$ giá trị $x$ hợp lệ, gần đúng $p/2$. Lab đếm được 49815 trên 100000 $x$ ngẫu nhiên, trong khi kỳ vọng là 50000 với độ lệch chuẩn 158. Các chuỗi lớn hơn hoặc bằng $p$, chiếm khoảng $2^{-32}$ của mọi chuỗi 32 byte, không bao giờ là $Z$.
- **Byte 0 ở đầu.** Cặp khóa thứ 1009 cho $Z$ bắt đầu bằng `00`. OpenSSL trả về 32 byte, còn `BN_num_bytes` của tọa độ x chỉ là 31. Đưa 32 byte và 31 byte đó vào HKDF-Extract với cùng salt cho hai Handshake Secret khác nhau. Trên 100000 cặp khóa, 431 cặp có byte đầu bằng 0. Kỳ vọng là $100000 / 256 \approx 391$ với độ lệch chuẩn 20, nên 431 lệch khoảng 2 độ lệch chuẩn.

Hệ quả thứ nhất: $Z$ không dùng trực tiếp làm khóa được. SP 800-56A viết rằng bí mật chung chỉ được dùng làm đầu vào của một phương pháp dẫn xuất khóa đã được phê duyệt, và không dùng vào việc gì khác ([SP 800-56A Rev. 3 mục 5.8](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-56Ar3.pdf#page=64)). TLS 1.3 đưa $Z$ vào HKDF-Extract làm đầu vào của Handshake Secret ([key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md) mục 3). HKDF-Extract biến đầu vào không đều thành một khóa giả ngẫu nhiên có độ dài của hàm băm ([hkdf.md](../../kdf/hkdf/hkdf.md) mục 3).

Hệ quả thứ hai: bản cài phải ghi $Z$ với độ dài cố định. Bản cài nào ghi tọa độ x bằng `BN_bn2bin` mà không đệm thì ra 31 byte trong khoảng 1/256 số lần trao đổi khóa. Hai bên khi đó đưa hai chuỗi khác nhau vào HKDF-Extract, ra hai Handshake Secret khác nhau như lab cho thấy, và mọi khóa sinh từ đó cũng khác nhau. OpenSSL đệm bằng `memset` các byte đầu rồi mới gọi `BN_bn2bin`, với độ dài là số byte của trường ([ecdh_ossl.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecdh_ossl.c#L82-L130)).

## 8. Kiểm khóa công khai

Khóa công khai đến từ bên kia, tức từ một nguồn không tin được. Bên nhận nhân khóa riêng của mình với điểm đó. Nếu điểm không thuộc nhóm đã định, phép nhân có thể lộ thông tin về khóa riêng. P-256 phải kiểm từng khóa nhận được (mục 8.1, 8.2). X25519 được thiết kế để không cần kiểm, trừ một trường hợp (mục 8.3).

### 8.1. Các bước kiểm với P-256

SP 800-56A Rev. 3 định nghĩa phép kiểm đầy đủ (full public-key validation) gồm bốn bước ([SP 800-56A Rev. 3 mục 5.6.2.3.3](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-56Ar3.pdf#page=55)). Cột cuối là thứ mỗi bước chặn:

<div align="center">

| Bước | Kiểm | Chặn |
|---:|:---|:---|
| 1 | $Q \neq \mathcal{O}$ | Khóa cho bí mật chung $\mathcal{O}$, không phụ thuộc khóa riêng |
| 2 | $0 \le x_Q \le p - 1$ và $0 \le y_Q \le p - 1$ | Một điểm ghi theo hai cách, như $x$ và $x + p$ |
| 3 | $y_Q^{2} = x_Q^{3} + a x_Q + b \pmod p$ | Điểm của đường cong khác (mục 8.2) |
| 4 | $nQ = \mathcal{O}$ | Điểm nằm ngoài nhóm con bậc $n$ |

</div>

Phép kiểm từng phần (partial public-key validation) bỏ bước 4, và SP 800-56A chỉ cho dùng nó với khóa tạm thời ([SP 800-56A Rev. 3 mục 5.6.2.3.4](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-56Ar3.pdf#page=56)). Với P-256, bước 4 là thừa: $h = 1$ nên mọi điểm qua bước 2 và 3 đều có bậc $n$, như [SEC 1 mục 3.2.2.1](https://www.secg.org/sec1-v2.pdf#page=30) ghi. RFC 8446 mục 4.2.8.2 bắt hai bên MUST kiểm ba bước đầu với secp256r1, và viết rõ không cần kiểm nhóm con.

Chương trình dưới đây lấy một khóa công khai hợp lệ từ vector CAVP, tạo thêm sáu chuỗi byte sai, rồi đưa từng chuỗi qua thư viện và qua OpenSSL. Phía OpenSSL đi theo đường mà TLS 1.3 dùng: `EVP_PKEY_set1_encoded_public_key` giải mã điểm, rồi `EVP_PKEY_derive_set_peer` kiểm khóa trước khi tính bí mật chung:

<details>
<summary>Code</summary>

```cpp
// Which encodings of a P-256 public key are rejected, and by which check: in
// ec::check_public_key (SEC 1 2.3.4 + SP 800-56A Rev. 3 5.6.2.3.3) and in
// OpenSSL along the TLS 1.3 path (EVP_PKEY_set1_encoded_public_key, then
// EVP_PKEY_derive_set_peer, which runs the full public-key check).
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra validate.cpp -o validate -lcrypto && ./validate
#include "code/ec.hpp"

#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>

#include <cstdio>
#include <string>
#include <vector>

// CAVP KAS_ECC_CDH_PrimitiveTest.txt, [P-256] COUNT = 0: QCAVSx, QCAVSy (peer
// key Q), dIUT and QIUTx || QIUTy (own key pair), ZIUT (expected shared secret).
static const char* QX = "700c48f77f56584c5cc632ca65640db91b6bacce3a4df6b42ce7cc838833d287";
static const char* QY = "db71e509e3fd9b060ddb20ba5c51dcc5948d46fbf640dfe0441782cab85fa4ac";
static const char* D = "7d7dc5f71eb29ddaf80d6214632eeae03d9058af1fb6d22ed80badb62bc1a534";
static const char* QIUT = "04ead218590119e8876b29146ff89ca61770c4edbbf97d38ce385ed281d8a6b230"
                          "28af61281fd35e2fa7002523acc85a429cb06ee6648325389f59edfce1405141";
static const char* ZIUT = "46fc62106420ff012e54a434fbdd2d25ccc5852060561e68040dd7778997bd7b";

using bytes = std::vector<uint8_t>;

static bytes be32(const ec::u256& v) {
    bytes b(32);
    v.to_bytes(b.data(), 32);
    return b;
}

static bytes cat(std::initializer_list<bytes> parts) {
    bytes out;
    for (const bytes& p : parts) out.insert(out.end(), p.begin(), p.end());
    return out;
}

// An EVP_PKEY that holds only the group, as TLS 1.3 creates for a key_share.
static EVP_PKEY* p256_params_only() {
    OSSL_PARAM params[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_PKEY_PARAM_GROUP_NAME, (char*)"P-256", 0),
        OSSL_PARAM_construct_end()};
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
    EVP_PKEY* pkey = nullptr;
    EVP_PKEY_fromdata_init(ctx);
    EVP_PKEY_fromdata(ctx, &pkey, EVP_PKEY_KEY_PARAMETERS, params);
    EVP_PKEY_CTX_free(ctx);
    return pkey;
}

static EVP_PKEY* own_key() {
    BIGNUM* d = nullptr;
    BN_hex2bn(&d, D);
    const bytes pub = ec::from_hex(QIUT);
    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    OSSL_PARAM_BLD_push_utf8_string(bld, OSSL_PKEY_PARAM_GROUP_NAME, "P-256", 0);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_PRIV_KEY, d);
    OSSL_PARAM_BLD_push_octet_string(bld, OSSL_PKEY_PARAM_PUB_KEY, pub.data(), pub.size());
    OSSL_PARAM* params = OSSL_PARAM_BLD_to_param(bld);
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
    EVP_PKEY* pkey = nullptr;
    EVP_PKEY_fromdata_init(ctx);
    EVP_PKEY_fromdata(ctx, &pkey, EVP_PKEY_KEYPAIR, params);
    EVP_PKEY_CTX_free(ctx);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(bld);
    BN_free(d);
    return pkey;
}

static std::string first_reason() {
    const unsigned long e = ERR_peek_error();
    const char* r = e ? ERR_reason_error_string(e) : nullptr;
    ERR_clear_error();
    return r ? r : "-";
}

int main() {
    const ec::curve<ec::fp256> c = ec::p256();
    const ec::fp256& f = c.f;
    const bytes X = ec::from_hex(QX), Y = ec::from_hex(QY);

    // Case 5: the smallest x >= 1 such that x^3 - 3x + b has no square root.
    ec::u256 xn(1);
    ec::u256 root;
    while (ec::sqrt_mod(f, ec::rhs(c, f.from(xn)), root)) xn = ec::u256(xn.w[0] + 1);

    // Case 7: the smallest x >= 1 on y^2 = x^3 - 3x + (b + 1), y as sqrt_mod returns it.
    ec::u256 xe(1);
    while (!ec::sqrt_mod(f, f.add(ec::rhs(c, f.from(xe)), f.one()), root)) xe = ec::u256(xe.w[0] + 1);
    const ec::u256 ye = f.to_int(root);

    bytes yflip = Y;
    yflip[31] ^= 1;

    struct test {
        const char* name;
        bytes s;
        const char* step;
    };
    const std::vector<test> tests = {
        {"1 valid 04||X||Y", cat({{0x04}, X, Y}), "-"},
        {"2 Y last bit flipped", cat({{0x04}, X, yflip}), "step 3 (on curve)"},
        {"3 X = p", cat({{0x04}, be32(f.modulus()), Y}), "step 2 (range)"},
        {"4 00 (infinity)", {0x00}, "step 1 (not O)"},
        {"5 02||X, no y", cat({{0x02}, be32(xn)}), "encoding (SEC 1 2.3.4)"},
        {"6 X||Y, no 04", cat({X, Y}), "encoding (SEC 1 2.3.4)"},
        {"7 point of b' = b+1", cat({{0x04}, be32(xe), be32(ye)}), "step 3 (on curve)"},
    };

    std::printf("case 5: x = %s; case 7: x = %s, y = %s...\n", xn.hex(1).c_str(), xe.hex(1).c_str(),
                ye.hex(8).c_str());
    std::printf("%-21s %-23s %4s %4s  %-24s %s\n", "case", "ec::check_public_key", "set1", "peer",
                "OpenSSL reason", "SP 800-56A 5.6.2.3.3");

    EVP_PKEY* own = own_key();
    for (const test& t : tests) {
        ec::point<ec::fp256> P;
        const char* err = ec::check_public_key(c, t.s, &P);

        ERR_clear_error();
        EVP_PKEY* peer = p256_params_only();
        const int set1 = EVP_PKEY_set1_encoded_public_key(peer, t.s.data(), t.s.size());
        std::string peer_ret = "-";
        std::string z;
        if (set1 == 1) {
            EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_pkey(nullptr, own, nullptr);
            EVP_PKEY_derive_init(ctx);
            const int r = EVP_PKEY_derive_set_peer(ctx, peer);
            peer_ret = std::to_string(r);
            size_t len = 32;
            bytes out(len);
            if (r == 1 && EVP_PKEY_derive(ctx, out.data(), &len) == 1) z = ec::to_hex(out);
            EVP_PKEY_CTX_free(ctx);
        }
        const std::string reason = first_reason();
        EVP_PKEY_free(peer);

        std::printf("%-21s %-23s %4d %4s  %-24s %s\n", t.name, err ? err : "ok", set1, peer_ret.c_str(),
                    reason.c_str(), t.step);
        if (!z.empty())
            std::printf("  Z = %s... equals ZIUT: %s\n", z.substr(0, 16).c_str(), z == ZIUT ? "yes" : "no");
    }
    EVP_PKEY_free(own);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra validate.cpp -o validate -lcrypto && ./validate
# -> case 5: x = 01; case 7: x = 02, y = 3ba46a9fe7f0442b...
# -> case                  ec::check_public_key    set1 peer  OpenSSL reason           SP 800-56A 5.6.2.3.3
# -> 1 valid 04||X||Y      ok                         1    1  -                        -
# ->   Z = 46fc62106420ff01... equals ZIUT: yes
# -> 2 Y last bit flipped  point not on curve         0    -  point is not on curve    step 3 (on curve)
# -> 3 X = p               coordinate out of range    0    -  invalid encoding         step 2 (range)
# -> 4 00 (infinity)       point at infinity          1   -1  point at infinity        step 1 (not O)
# -> 5 02||X, no y         point not on curve         0    -  invalid compressed point encoding (SEC 1 2.3.4)
# -> 6 X||Y, no 04         bad encoding               0    -  invalid encoding         encoding (SEC 1 2.3.4)
# -> 7 point of b' = b+1   point not on curve         0    -  point is not on curve    step 3 (on curve)
```

</details>

Cột `set1` và `peer` là giá trị trả về của hai hàm OpenSSL, và `-` nghĩa là hàm không được gọi vì bước trước đã lỗi. Từng ca:

- **Ca 2 và ca 7, bước 3.** OpenSSL bắt ngay khi giải mã. `oct2point` gọi `EC_POINT_set_affine_coordinates`, và hàm này kiểm điểm nằm trên đường cong rồi báo `point is not on curve` ([ecp_oct.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_oct.c#L357-L362), [ec_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_lib.c#L873-L879)). Ca 7 là đầu vào của tấn công ở mục 8.2.
- **Ca 3, bước 2.** $x = p$ nằm ngoài khoảng. OpenSSL không có lý do lỗi riêng cho trường hợp này, và báo `invalid encoding` ([ecp_oct.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_oct.c#L336-L339)).
- **Ca 4, bước 1.** OpenSSL giải mã byte `00` thành $\mathcal{O}$ mà không báo lỗi ([ecp_oct.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_oct.c#L303-L310)), nên `set1` trả về 1. Chỉ `EVP_PKEY_derive_set_peer` chặn được nó, vì hàm này chạy `EVP_PKEY_public_check` ([exchange.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/exchange.c#L398-L406)). Bước 1 của phép kiểm trong [ec_key.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_key.c#L448-L451) báo `point at infinity`, và `derive_set_peer` trả về -1.
- **Ca 5 và ca 6, lỗi mã hóa.** Không có căn bậc hai nghĩa là không có điểm nào với hoành độ đó. OpenSSL báo `invalid compressed point` ([ecp_oct.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_oct.c#L105-L114)). Chuỗi 64 byte thiếu byte `04` thì byte đầu không phải byte dạng hợp lệ, và OpenSSL báo `invalid encoding`.

Trong TLS 1.3, ca 4, 5 và 6 không tới được bước giải mã: OpenSSL từ chối mọi `key_share` EC có byte đầu khác `04` (mục 5.2). Khi `key_share` không giải mã được, server OpenSSL gửi alert `illegal_parameter` với lý do `SSL_R_BAD_ECPOINT` ([extensions_srvr.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L666-L670)). Ca `share_p256_compressed` ở [client-hello.md](../../../network/application/tls/message/client-hello/client-hello.md) mục 4.3 gửi một khóa nén như ca 5 tới server OpenSSL và nhận đúng alert này. Ca 2 và ca 7 thì chưa được chạy qua một handshake thật. Lab ở trên chỉ gọi đúng hàm mà TLS 1.3 dùng để giải mã `key_share`, `EVP_PKEY_set1_encoded_public_key` ([t1_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L3481-L3497)), và hàm này trả về 0.

### 8.2. Tấn công invalid-curve

Mục 3.2 đã chỉ ra rằng công thức cộng và nhân đôi không dùng $b$. Tấn công invalid-curve khai thác đúng điều đó với một bản cài bỏ bước 3:

1. Kẻ tấn công chọn $b' \neq b$. Đường cong $E': y^{2} = x^{3} + ax + b'$ có số điểm $N'$ khác $\#E$, và $N'$ có thể có ước nguyên tố nhỏ $r$. Lab ở dưới dò 12 đường cong $E'$, và 8 đường cong cho ít nhất một ước nguyên tố mới không quá 1000.
2. Kẻ tấn công lấy một điểm $P'$ có bậc $r$ trên $E'$, rồi gửi nó làm khóa công khai.
3. Server không kiểm, tính $S = dP'$ bằng các công thức của mục 3.2. Mọi điểm trung gian nằm trên $E'$, nên $S = (d \bmod r) P'$, một trong $r$ giá trị $\mathcal{O}, P', 2P', \ldots, (r-1)P'$.
4. Kẻ tấn công thử $k = 1, 2, \ldots$ cho tới khi biết $S = kP'$. Khi đó $d \equiv \pm k \pmod r$. Dấu $\pm$ có vì $Z$ chỉ là tọa độ x, mà $kP'$ và $-kP'$ có cùng tọa độ x.
5. Lặp lại với các $r$ khác nhau cho tới khi tích của chúng vượt $n$. Định lý số dư Trung Hoa (Chinese remainder theorem, CRT) ghép các số dư thành $d$. Mỗi tổ hợp dấu cho một ứng viên $c$, và ứng viên đúng thỏa $cG = Q$, với $Q$ là khóa công khai của server.

Server không gửi $Z$ ra ngoài, nhưng dùng $Z$ để dẫn khóa. Các cipher suite ECDH tĩnh của TLS 1.2 trở về trước, gọi chung là TLS-ECDH, dùng một khóa riêng cố định của server cho mọi handshake ([ecdhe.md](../ecdhe/ecdhe.md) mục 2). Kẻ tấn công đoán $Z$, dẫn khóa từ giá trị đoán, và gửi thông điệp Finished. Server chấp nhận Finished nghĩa là đoán đúng. Server vì vậy đóng vai một oracle, tức một hộp đen trả lời đúng hay sai cho mỗi giá trị đoán. Mỗi câu hỏi tốn một handshake ([slide của Jager, Schwenk và Somorovsky 2015, trang 17](https://pdfs.semanticscholar.org/418c/ffbc1313eab9a4650b00161bb4b8897a2569.pdf#page=17)). Hình dưới vẽ một vòng của tấn công:

<p align="center">
  <img src="images/invalid_curve.svg" alt="Một vòng tấn công invalid-curve: kẻ tấn công chọn b', đếm số điểm N' của E', lấy một ước nguyên tố nhỏ r và một điểm P' bậc r rồi gửi P'; server không kiểm nên tính d P' trên E' vì công thức không dùng b; kẻ tấn công đoán Z = x(k P') với k = 1, 2, ... và server chấp nhận Finished khi đoán đúng, cho d = ±k mod r; lặp với nhiều r tới khi tích các r vượt n, ghép bằng CRT và kiểm ứng viên bằng cG = Q">
</p>

Biehl, Meyer và Müller mô tả tấn công này năm 2000, cho khóa công khai dạng cặp $(x, y)$, và chỉ đề xuất kiểm khóa ([Bernstein 2006, mục 3](https://cr.yp.to/ecdh/curve25519-20060209.pdf#page=8)). Năm 2015, Jager, Schwenk và Somorovsky thử tấn công trên TLS-ECDH với 8 thư viện, và 2 thư viện có lỗi ([slide, trang 21](https://pdfs.semanticscholar.org/418c/ffbc1313eab9a4650b00161bb4b8897a2569.pdf#page=21)). Với Bouncy Castle 1.50 trên secp256r1, họ cần 74 phương trình $d \equiv \pm k \pmod r$ và 3300 truy vấn tới server ([trang 22](https://pdfs.semanticscholar.org/418c/ffbc1313eab9a4650b00161bb4b8897a2569.pdf#page=22)). Số truy vấn lớn hơn số phương trình vì mỗi phương trình cần thử $k = 1, 2, \ldots$, mỗi giá trị một handshake, như ở bước 4. Với Oracle JSSE, họ cần 52 phương trình và 17000 truy vấn ([trang 24](https://pdfs.semanticscholar.org/418c/ffbc1313eab9a4650b00161bb4b8897a2569.pdf#page=24)).

Chương trình dưới đây chạy tấn công trên một đường cong đồ chơi với $p = 2^{61} - 1$ và $a = -3$ như P-256. Server có khóa tĩnh, nhân điểm nhận được bằng `ec::mul` mà không kiểm, và chỉ trả lời câu hỏi "giá trị đoán có đúng là tọa độ x của $dP'$ không". Mỗi câu hỏi tính là một handshake:

<details>
<summary>Code</summary>

```cpp
// Invalid-curve attack (Biehl, Meyer, Mueller 2000; Jager, Schwenk, Somorovsky
// 2015) on a toy curve y^2 = x^3 - 3x + b over GF(2^61 - 1). A server with a
// static ECDH key d skips public-key validation. ec::slope and ec::third_point
// never read b, so a point of y^2 = x^3 - 3x + b' is multiplied on that other
// curve, where it can have small order r. A yes/no oracle on x(d*P') then gives
// d = +-k mod r; CRT over enough r gives d. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra invalid_curve.cpp -o invalid_curve && ./invalid_curve
// Fixed seeds; never use them for real keys.

#include "code/ec.hpp"

#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

using ec::u128;
using C = ec::curve<ec::fp64>;
using P = ec::point<ec::fp64>;

static const uint64_t Prime = (uint64_t(1) << 61) - 1;
static const uint64_t A = Prime - 3;
// Largest prime r used: at most (r - 1)/2 queries per modulus, and enough
// curves have such factors that about 12 curves give the 62 bits of n.
static const uint64_t Bound = 1000;
static const uint64_t SeedServer = 2015, SeedAttacker = 2000;

static uint64_t mulmod(uint64_t a, uint64_t b, uint64_t m) { return uint64_t(u128(a) * b % m); }

static uint64_t powmod(uint64_t a, uint64_t e, uint64_t m) {
    uint64_t r = 1;
    for (a %= m; e; e >>= 1, a = mulmod(a, a, m))
        if (e & 1) r = mulmod(r, a, m);
    return r;
}

// Deterministic Miller-Rabin for n < 2^64 (first 12 primes as bases).
static bool is_prime(uint64_t n) {
    if (n < 2) return false;
    for (uint64_t q : {2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37})
        if (n % q == 0) return n == q;
    uint64_t d = n - 1;
    int s = 0;
    while (!(d & 1)) d >>= 1, ++s;
    for (uint64_t a : {2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37}) {
        uint64_t x = powmod(a, d, n);
        if (x == 1 || x == n - 1) continue;
        bool composite = true;
        for (int i = 1; i < s && composite; ++i) {
            x = mulmod(x, x, n);
            if (x == n - 1) composite = false;
        }
        if (composite) return false;
    }
    return true;
}

static C curve_b(uint64_t b) { return ec::toy_curve(Prime, A, b, 0, 0, 0, 1, "b=" + std::to_string(b)); }

// 4a^3 + 27b^2 = 0: the cubic has a double root and the curve is singular.
static bool singular(const C& c) {
    const ec::fp64& f = c.f;
    uint64_t a3 = f.mul(f.sqr(c.a), c.a), b2 = f.sqr(c.b);
    return f.add(f.mul(4, a3), f.mul(27, b2)) == 0;
}

// TLS-ECDH server with a static key. One handshake = one oracle query: the
// client sends 04||X||Y and a guess for x(S); the Finished check accepts or
// rejects it, or the handshake fails.
struct Server {
    C c;
    uint64_t d;
    P Q;
    bool validate;
    long queries = 0;

    enum Answer { Accept, Reject, Error };

    Answer handshake(const std::vector<uint8_t>& msg, uint64_t guess, std::string* why) {
        ++queries;
        P pt;
        if (validate) {
            if (const char* err = ec::check_public_key(c, msg, &pt)) {
                *why = err;
                return Error;
            }
        } else {
            pt = ec::decode_unchecked(c, msg);
        }
        P s = ec::mul(c, d, pt);
        if (s.inf) {
            *why = "shared point is O";
            return Error;
        }
        return s.x == guess ? Accept : Reject;
    }
};

struct Residue {
    uint64_t r, k;
    std::vector<uint8_t> msg;
    uint64_t guess;
};

struct Result {
    std::vector<Residue> res;
    u128 M = 1;
    int scanned = 0, singular_skipped = 0;
    long tried = 0;
    uint64_t found = 0;
};

// The attacker knows the curve (p, a, b, G, n) and Q, and talks to srv only
// through handshakes. Seeded inside, so every run is the same attack.
static Result attack(const C& c, uint64_t b, const P& Q, Server& srv, bool print) {
    std::mt19937_64 arng(SeedAttacker);
    const uint64_t n = c.n.w[0];
    Result out;
    std::map<uint64_t, bool> used;
    if (print) {
        std::string head = "primes <= " + std::to_string(Bound) + " in #E'";
        std::printf("%5s  %-26s %4s %4s %5s\n", "b'", head.c_str(), "r", "k", "bits");
    }
    for (uint64_t bp = 1; out.M <= n; ++bp) {
        if (bp == b) continue;
        C e = curve_b(bp);
        if (singular(e)) {
            ++out.singular_skipped;
            continue;
        }
        ++out.scanned;
        uint64_t np;
        try {
            np = ec::count_points(e);
        } catch (const std::exception&) {
            continue;
        }
        std::vector<uint64_t> small;
        std::string list;
        uint64_t rest = np;
        for (uint64_t q = 2; q <= Bound; ++q)
            if (rest % q == 0) {
                small.push_back(q);
                list += (list.empty() ? "" : " ") + std::to_string(q);
                while (rest % q == 0) rest /= q;
            }
        for (uint64_t r : small) {
            if (out.M > n) break;
            if (used[r]) continue;
            used[r] = true;
            // Order exactly r: strip the other primes, then multiply by r while
            // the result is not O (the r-part of E' need not be cyclic).
            uint64_t cof = np;
            while (cof % r == 0) cof /= r;
            P pr;
            do pr = ec::mul(e, cof, ec::random_point(e, arng));
            while (pr.inf);
            for (P next = ec::mul(e, r, pr); !next.inf; next = ec::mul(e, r, pr)) pr = next;
            const std::vector<uint8_t> msg = ec::encode(e, pr);
            uint64_t k = 0, guess = 0;
            const uint64_t kmax = r == 2 ? 1 : (r - 1) / 2;
            for (uint64_t j = 1; j <= kmax; ++j) {
                guess = ec::mul(e, j, pr).x;
                std::string why;
                Server::Answer ans = srv.handshake(msg, guess, &why);
                if (ans == Server::Error) break;  // d = 0 mod r
                if (ans == Server::Accept) {
                    k = j;
                    break;
                }
            }
            out.M *= r;
            out.res.push_back({r, k, msg, guess});
            if (print)
                std::printf("%5llu  %-26s %4llu %4llu %5.1f\n", (unsigned long long)bp, list.c_str(),
                            (unsigned long long)r, (unsigned long long)k, std::log2((double)out.M));
            list = "";
        }
    }

    // CRT over the sign choices: k_i or r_i - k_i. Each combination gives
    // c = +-d mod M, so test c and M - c.
    const size_t m = out.res.size();
    const u128 M = out.M;
    std::vector<u128> coef(m);
    for (size_t i = 0; i < m; ++i) {
        uint64_t r = out.res[i].r;
        u128 mi = M / r;
        uint64_t inv = powmod(uint64_t(mi % r), r - 2, r);
        coef[i] = mi * inv % M;
    }
    for (uint64_t mask = 0; mask < (uint64_t(1) << (m - 1)) && !out.found; ++mask) {
        u128 x = 0;
        for (size_t i = 0; i < m; ++i) {
            uint64_t r = out.res[i].r, k = out.res[i].k;
            uint64_t ki = (i > 0 && (mask >> (i - 1) & 1)) ? (r - k) % r : k;
            x = (x + coef[i] * ki) % M;
        }
        for (u128 cand : {x, (M - x) % M}) {
            if (cand >= n) continue;
            ++out.tried;
            if (ec::same(c, ec::mul(c, uint64_t(cand), c.G), Q)) {
                out.found = uint64_t(cand);
                break;
            }
        }
    }
    return out;
}

int main() {
    std::mt19937_64 srng(SeedServer);
    std::printf("seeds: server %llu, attacker %llu; p = 2^61 - 1 = %llu, a = p - 3\n",
                (unsigned long long)SeedServer, (unsigned long long)SeedAttacker,
                (unsigned long long)Prime);

    // Server curve: the first b with a prime number of points.
    uint64_t b = 0, n = 0;
    for (uint64_t t = 1;; ++t) {
        C e = curve_b(t);
        if (singular(e)) continue;
        uint64_t m = ec::count_points(e);
        if (is_prime(m)) {
            b = t;
            n = m;
            break;
        }
    }
    C c = curve_b(b);
    c.n = n;
    c.G = ec::random_point(c, srng);
    std::printf("server curve: b = %llu, n = #E = %llu (prime, %d bits)\n", (unsigned long long)b,
                (unsigned long long)n, ec::u256(n).bits());
    std::printf("G = (%llu, %llu), n*G = %s\n", (unsigned long long)c.G.x, (unsigned long long)c.G.y,
                ec::mul(c, n, c.G).inf ? "O" : "not O");

    uint64_t d = std::uniform_int_distribution<uint64_t>(1, n - 1)(srng);
    Server vuln{c, d, ec::mul(c, d, c.G), false};
    const P Q = vuln.Q;
    std::printf("server: d = %llu, Q = d*G = (%llu, %llu)\n", (unsigned long long)d,
                (unsigned long long)Q.x, (unsigned long long)Q.y);

    // Attack once; the table is printed as it runs.
    const Result r0 = attack(c, b, Q, vuln, true);
    const std::vector<Residue>& res = r0.res;
    std::printf("moduli m = %zu, product %.1f bits > n; sign combinations 2^%zu, candidates < n checked "
                "with c*G = Q: %ld\n", res.size(), std::log2((double)r0.M), res.size() - 1, r0.tried);
    std::printf("recovered d = %llu, equals the server's d: %s\n", (unsigned long long)r0.found,
                r0.found == d ? "yes" : "no");
    std::printf("oracle queries (handshakes) %ld, curves scanned %d (+%d singular skipped)\n",
                vuln.queries, r0.scanned, r0.singular_skipped);

    // Same attack points against a server that validates the public key.
    Server safe{c, d, Q, true};
    int accepted = 0;
    std::map<std::string, int> reasons;
    for (const Residue& x : res) {
        std::string why;
        if (safe.handshake(x.msg, x.guess, &why) == Server::Accept) ++accepted;
        else reasons[why]++;
    }
    std::printf("validating server: %d attack points sent, %d accepted", (int)res.size(), accepted);
    for (auto& kv : reasons) std::printf(", %d rejected: \"%s\"", kv.second, kv.first.c_str());
    std::printf("\n");

    double rho = 0.886 * std::sqrt((double)n);
    std::printf("Pollard rho on the server curve: 0.886 sqrt(n) = %.2e additions = 2^%.1f\n", rho,
                std::log2(rho));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra invalid_curve.cpp -o invalid_curve && ./invalid_curve
# -> seeds: server 2015, attacker 2000; p = 2^61 - 1 = 2305843009213693951, a = p - 3
# -> server curve: b = 111, n = #E = 2305843010818082053 (prime, 62 bits)
# -> G = (553924236035223940, 296170930019875582), n*G = O
# -> server: d = 188933065878506200, Q = d*G = (1762059059943906622, 1329695841482035780)
# ->    b'  primes <= 1000 in #E'         r    k  bits
# ->     1  2                             2    0   1.0
# ->     3  2 5 13 73                     5    0   3.3
# ->     3                               13    4   7.0
# ->     3                               73   21  13.2
# ->     5  2 83                         83   23  19.6
# ->     6  193                         193   51  27.2
# ->     7  2 3 5 613                     3    1  28.8
# ->     7                              613    5  38.0
# ->     9  17 113                       17    4  42.1
# ->     9                              113   32  48.9
# ->    10  2 5 7                         7    1  51.7
# ->    13  3 61 379                     61   19  57.7
# ->    13                              379   97  66.2
# -> moduli m = 13, product 66.2 bits > n; sign combinations 2^12, candidates < n checked with c*G = Q: 101
# -> recovered d = 188933065878506200, equals the server's d: yes
# -> oracle queries (handshakes) 260, curves scanned 12 (+1 singular skipped)
# -> validating server: 13 attack points sent, 0 accepted, 13 rejected: "point not on curve"
# -> Pollard rho on the server curve: 0.886 sqrt(n) = 1.35e+09 additions = 2^30.3
```

</details>

Đọc output:

- **Đường cong của server.** $b = 111$ là giá trị đầu tiên cho số điểm nguyên tố. $n$ dài 62 bit dù $p$ dài 61 bit, vì cận Hasse cho phép số điểm vượt $p + 1 = 2^{61}$ tới $2\sqrt{p}$.
- **Bảng.** Mỗi dòng là một ước nguyên tố $r$ của $N'$ mà kẻ tấn công dùng, và $k$ là số tìm được, với $d \equiv \pm k \pmod r$. Kẻ tấn công chỉ thử $k$ từ 1 tới $\lfloor r/2 \rfloor$, vì $\pm k$ phủ cả các giá trị còn lại. Cột thứ hai liệt kê mọi ước nguyên tố không quá 1000 của $N'$, ở dòng đầu của mỗi $b'$. Một đường cong cho nhiều dòng khi $N'$ có nhiều ước chưa dùng. Ước đã dùng ở đường cong trước thì bỏ qua, như 2 ở $b' = 3$. Hai dòng có $k = 0$ là lúc server báo lỗi ngay lần hỏi đầu, vì $dP' = \mathcal{O}$: $d$ chia hết cho 2 và cho 5, khớp với $d$ tận cùng bằng 00. Cột cuối là $\log_2$ của tích các $r$ tính tới dòng đó.
- **Ghép.** 13 số dư cho tích $M$ dài 66.2 bit, vượt 62 bit của $n$. Mỗi số dư có hai dấu, nhưng đổi dấu mọi số dư cùng lúc chỉ biến ứng viên $c$ thành $M - c$. Vì vậy chương trình giữ dấu của số dư đầu, duyệt $2^{12}$ tổ hợp dấu của 12 số dư còn lại, và thử cả $c$ lẫn $M - c$. Hai số dư bằng 0 cho cùng một giá trị với cả hai dấu. Chương trình kiểm 101 ứng viên nhỏ hơn $n$ bằng phép so $cG = Q$, và ứng viên thứ 101 là $d$.
- **Chi phí.** Kẻ tấn công cần 260 handshake: mỗi số dư $k \ge 1$ tốn $k$ lần hỏi, mỗi số dư bằng 0 tốn một lần hỏi bị báo lỗi. Pollard rho trên cùng nhóm cần khoảng $0.886 \sqrt{n} = 2^{30.3}$ phép cộng điểm (mục 10).
- **Server có kiểm.** Cả 13 điểm tấn công bị từ chối ở bước 3, và kẻ tấn công không nhận được câu trả lời nào.

Tấn công cần một khóa riêng được dùng lại qua nhiều handshake. Khóa tạm thời chỉ cho kẻ tấn công một câu hỏi với mỗi khóa. Dù vậy, RFC 8446 vẫn bắt kiểm khóa P-256 với cả khóa tạm thời (mục 8.1).

### 8.3. Điểm bậc nhỏ và twist của X25519

X25519 không cần ba bước kiểm của mục 8.1, vì bốn tính chất sau:

- **Mọi chuỗi 32 byte là một tọa độ $u$.** Bit 255 bị che và giá trị không chính tắc được rút gọn (mục 6.2), nên không có chuỗi nào sai định dạng.
- **Mọi $u$ thuộc Curve25519 hoặc twist của nó.** Vế phải $u^{3} + Au^{2} + u$ là số chính phương thì $u$ thuộc đường cong, không chính phương thì thuộc twist. Ladder chỉ dùng $u$, nên chạy giống nhau trên cả hai. Ladder cũng không dùng hệ số $B$ của dạng tổng quát $Bv^{2} = u^{3} + Au^{2} + u$, giống như công thức của mục 3.2 không dùng $b$. Nhưng đổi $B$ chỉ cho hai nhóm: $B$ chính phương cho lại Curve25519, vì $Bv^{2} = (\sqrt{B} \, v)^{2}$, còn $B$ không chính phương cho twist ([SafeCurves, twist](https://safecurves.cr.yp.to/twist.html)). Kẻ tấn công kiểu mục 8.2 vì vậy chỉ có hai nhóm để chọn, thay vì một đường cong mới cho mỗi $b'$.
- **Hai nhóm đều có dạng cofactor nhỏ nhân số nguyên tố lớn.** Đường cong có $8\ell$ điểm và twist có $4\ell'$ điểm, với $\ell$ và $\ell'$ là số nguyên tố khoảng 253 bit (mục 6.1). Theo Lagrange, bậc của mọi điểm chia hết $8\ell$ trên đường cong, hay $4\ell'$ trên twist. Điểm bậc nhỏ là điểm có bậc chia hết 8 trên đường cong, hay chia hết 4 trên twist.
- **Khóa đã clamp là bội của 8.** Với $k = 8m$, $kP = m(8P)$. Như ở đường cong nhỏ của mục 3.3, $8P$ luôn nằm trong nhóm con bậc nguyên tố, bậc $\ell$ hay $\ell'$, nên phần bậc nhỏ của $P$ không ảnh hưởng tới $kP$. Tấn công ở mục 8.2 học khóa riêng modulo $r$ từ một điểm có bậc nhỏ $r$. Ở đây phần bậc nhỏ bị xóa. Phần còn lại có bậc $\ell$ hay $\ell'$, nên muốn học gì từ nó, kẻ tấn công phải giải ECDLP trong nhóm 253 bit, khó như phá chính đường cong (mục 10).

Còn lại một trường hợp: điểm bậc nhỏ, tức điểm có bậc 1, 2, 4 hay 8. Với điểm như vậy, $kP = \mathcal{O}$ với mọi khóa. Trong ladder, $\mathcal{O}$ có $z = 0$, như cặp $(1 : 0)$ lúc bắt đầu (mục 6.3). Output là $x_2 \cdot z_2^{p-2}$, và $z_2 = 0$ cho $0^{p-2} = 0$, nên X25519 trả về 32 byte 0 thay vì báo lỗi. Bản cài tính nghịch đảo theo cách khác Fermat vẫn phải trả về 0 khi $z_2 = 0$, vì RFC 7748 mục 5 định nghĩa output bằng đúng phép mũ đó. Bí mật chung khi đó không phụ thuộc khóa riêng của bên trung thực. RFC 7748 mục 7 viết rằng điểm bậc nhỏ xóa mọi đóng góp từ khóa riêng của bên kia ([RFC 7748 mục 7](https://www.rfc-editor.org/rfc/rfc7748#section-7)). Mức bắt buộc của phép kiểm khác nhau giữa hai RFC:

- [RFC 7748 mục 6.1](https://www.rfc-editor.org/rfc/rfc7748#section-6.1): hai bên MAY kiểm $Z$ có toàn byte 0 không và dừng nếu có.
- [RFC 8446 mục 7.4.2](https://www.rfc-editor.org/rfc/rfc8446#section-7.4.2): bản cài TLS 1.3 MUST kiểm và dừng.

Trang [cr.yp.to/ecdh.html](https://cr.yp.to/ecdh.html) liệt kê 12 chuỗi cần loại khi giao thức cần bí mật chung phụ thuộc khóa của cả hai bên (contributory behavior). Trang đó cũng viết rằng trao đổi khóa Diffie-Hellman thông thường không cần loại chúng. Năm chuỗi đầu là 0, 1, $c_1$, $c_2$ và $p - 1$, với $c_1$, $c_2$ là tọa độ $u$ của các điểm bậc 8. Bảy chuỗi còn lại là các giá trị đó cộng thêm $p$ hay $2p$: $p$, $p + 1$, $p + c_1$, $p + c_2$, $2p - 1$, $2p$ và $2p + 1$. Chương trình dưới đây đưa cả 12 chuỗi qua thư viện và qua OpenSSL. Với các điểm cho kết quả 0, nó tìm bậc bằng mô hình W-25519 của mục 6.5. Nó cũng đếm $z_2$ ở cuối ladder cho cả 12 chuỗi. Cuối cùng nó thử một điểm trên twist, và tính số điểm của twist của cả hai đường cong:

<details>
<summary>Code</summary>

```cpp
// The 12 u values that cr.yp.to/ecdh.html lists as small-order Curve25519 public
// keys, read with the RFC 7748 rule (bit 255 masked), fed to this library's
// X25519 and to OpenSSL; the order of each point; a twist point; the group
// orders of Curve25519, its twist and the twist of P-256. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra small_order.cpp -o small_order -lcrypto && ./small_order
// The private key comes from std::mt19937_64 with seed 1: never make real keys this way.

#include <openssl/bn.h>
#include <openssl/err.h>
#include <openssl/evp.h>

#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "code/ec.hpp"
#include "code/x25519.hpp"

using ec::u256;
using F = ec::fp256;
using elem = F::elem;

static const char* C1 = "325606250916557431795983626356110631294008115727848805560023387167927233504";
static const char* C2 = "39382357235489614581723060781553021112529911719440698176882885853963445705823";

static u256 dec(const char* s) {
    BIGNUM* b = nullptr;
    BN_dec2bn(&b, s);
    char* h = BN_bn2hex(b);
    u256 r = u256::from_hex(h);
    OPENSSL_free(h);
    BN_free(b);
    return r;
}

static u256 plus(const u256& a, const u256& b) {
    u256 r;
    ec::add_to(r, a, b);
    return r;
}

static x25519::bytes le_bytes(const u256& v) {
    x25519::bytes s;
    for (int i = 0; i < 32; ++i) s[i] = uint8_t(v.w[i / 8] >> (8 * (i % 8)));
    return s;
}

// The masked value as "same" or "anchor - d" for a small d.
static std::string describe(const u256& v, const u256& m,
                            const std::vector<std::pair<std::string, u256>>& anchors) {
    if (m == v) return "same";
    for (const auto& [name, x] : anchors) {
        u256 d;
        if (!ec::sub_to(d, x, m) && d < u256(1000)) return name + " - " + std::to_string(d.w[0]);
    }
    return m.hex();
}

static std::string short_hex(const x25519::bytes& z) {
    if (x25519::all_zero(z)) return "all-zero";
    return x25519::to_hex(z).substr(0, 16) + "..";
}

// X25519 through EVP_PKEY_derive; returns "ok" or OpenSSL's reason string.
static std::string ossl_derive(const x25519::bytes& priv, const x25519::bytes& pub, x25519::bytes& out) {
    ERR_clear_error();
    EVP_PKEY* a = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, priv.data(), 32);
    EVP_PKEY* b = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, pub.data(), 32);
    EVP_PKEY_CTX* ctx = a ? EVP_PKEY_CTX_new(a, nullptr) : nullptr;
    size_t len = out.size();
    std::string r = "ok";
    if (!b || !ctx || EVP_PKEY_derive_init(ctx) <= 0 || EVP_PKEY_derive_set_peer(ctx, b) <= 0 ||
        EVP_PKEY_derive(ctx, out.data(), &len) <= 0) {
        const char* s = ERR_reason_error_string(ERR_peek_last_error());
        r = s ? s : "error";
    }
    EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(b);
    EVP_PKEY_free(a);
    return r;
}

struct small_point {
    std::string labels;
    ec::curve<F> c;  // the Weierstrass curve or its twist
    ec::point<F> P;
    bool twist;
};

int main() {
    const u256 two255 = u256::from_hex("8000000000000000000000000000000000000000000000000000000000000000");
    u256 p;
    ec::sub_to(p, two255, u256(19));
    u256 pm1, p2;
    ec::sub_to(pm1, p, u256(1));
    ec::add_to(p2, p, p);
    const u256 c1 = dec(C1), c2 = dec(C2);
    u256 p2m1;
    ec::sub_to(p2m1, p2, u256(1));
    const std::vector<std::pair<std::string, u256>> list = {
        {"0", 0}, {"1", 1}, {"c1", c1}, {"c2", c2}, {"p - 1", pm1}, {"p", p}, {"p + 1", plus(p, 1)},
        {"p + c1", plus(p, c1)}, {"p + c2", plus(p, c2)}, {"2p - 1", p2m1}, {"2p", p2}, {"2p + 1", plus(p2, 1)}};
    const std::vector<std::pair<std::string, u256>> anchors = {{"p", p}, {"c1", c1}, {"c2", c2}};

    std::mt19937_64 rng(1);
    x25519::bytes key;
    for (auto& b : key) b = uint8_t(rng());
    std::printf("p = 2^255 - 19, c1 = %s\n                c2 = %s\n", C1, C2);
    std::printf("private key (mt19937_64 seed 1) = %s\n", x25519::to_hex(key).c_str());
    std::printf("%-7s %-6s %-11s %-21s %s\n", "u", "byte31", "after mask", "X25519 (this library)",
                "OpenSSL EVP_PKEY_derive");

    const F f(p);
    const elem A = f.from(486662), three = f.from(3);
    const elem A2 = f.sqr(A), A3 = f.mul(A2, A);
    const elem a = f.mul(f.sub(three, A2), f.inv(three));
    const elem b = f.mul(f.sub(f.add(A3, A3), f.mul(f.from(9), A)), f.inv(f.from(27)));
    const elem A_3 = f.mul(A, f.inv(three));
    const auto W = ec::make_curve(f, f.to_int(a), f.to_int(b), 0, 0, 0, 8, "W25519");
    auto mont_rhs = [&](const elem& u) { return f.mul(f.add(f.mul(f.add(u, A), u), f.one()), u); };

    std::vector<std::pair<u256, std::string>> zero_residues;
    for (const auto& [label, v] : list) {
        const x25519::bytes s = le_bytes(v);
        u256 m = v;
        m.w[3] &= 0x7fffffffffffffffULL;
        const x25519::bytes z = x25519::scalarmult(key, s);
        x25519::bytes o{};
        std::string res = ossl_derive(key, s, o);
        if (res == "ok") res += o == z ? ", same bytes" : ", DIFFERENT bytes";
        std::printf("%-7s %02x     %-11s %-21s %s\n", label.c_str(), s[31], describe(v, m, anchors).c_str(),
                    short_hex(z).c_str(), res.c_str());
        if (!x25519::all_zero(z)) continue;
        const u256 r = f.to_int(f.from(m));
        bool found = false;
        for (auto& [res_u, labels] : zero_residues)
            if (res_u == r) {
                labels += ", " + label;
                found = true;
            }
        if (!found) zero_residues.push_back({r, label});
    }

    std::printf("all-zero outputs, as points of y^2 = x^3 + a x + b with x = u + A/3:\n");
    std::vector<small_point> pts;
    for (const auto& [r, labels] : zero_residues) {
        const elem u = f.from(r), x = f.add(u, A_3), d = mont_rhs(u);
        small_point sp{labels, W, {}, false};
        sp.P.inf = false;
        if (ec::sqrt_mod(f, d, sp.P.y)) {
            sp.P.x = x;
        } else {
            // d is not a square: (d x, d^2) lies on the twist Y^2 = X^3 + a d^2 X + b d^3.
            sp.twist = true;
            const elem d2 = f.sqr(d);
            sp.c = ec::make_curve(f, f.to_int(f.mul(a, d2)), f.to_int(f.mul(b, f.mul(d2, d))), 0, 0, 0, 0,
                                  "twist");
            sp.P.x = f.mul(d, x);
            sp.P.y = d2;
        }
        int order = 0;
        for (int mm : {1, 2, 4, 8})
            if (!order && ec::mul(sp.c, u256(mm), sp.P).inf) order = mm;
        std::printf("  u = %-13s on %-6s %s, order %d\n", sp.labels.c_str(), sp.twist ? "twist:" : "E:",
                    ec::on_curve(sp.c, sp.P) ? "yes" : "no", order);
        pts.push_back(sp);
    }
    const x25519::bytes kc = x25519::clamp(key);
    u256 k;
    for (int i = 0; i < 32; ++i) k.w[i / 8] |= uint64_t(kc[i]) << (8 * (i % 8));
    int killed = 0;
    for (const auto& sp : pts) killed += ec::mul(sp.c, k, sp.P).inf;
    std::printf("clamped k mod 8 = %d, k*P = O for %d of %zu points\n", int(k.w[0] % 8), killed, pts.size());
    // RFC 7748 returns x2 * z2^(p - 2); for O the ladder ends with z2 = 0, so the output is 0.
    int zero_z[2] = {0, 0}, count[2] = {0, 0};
    for (const auto& [label, v] : list) {
        x25519::bytes z2_end{};
        const x25519::bytes z = x25519::scalarmult(key, le_bytes(v),
                                                   [&](int t, int, const x25519::fe&, const x25519::fe& z2,
                                                       const x25519::fe&, const x25519::fe&) {
                                                       if (t == 0) z2_end = x25519::to_bytes(z2);
                                                   });
        const int i = x25519::all_zero(z) ? 0 : 1;
        ++count[i];
        zero_z[i] += x25519::all_zero(z2_end);
    }
    std::printf("ladder end (t = 0): z2 = 0 mod p for %d of %d all-zero outputs, for %d of %d others\n",
                zero_z[0], count[0], zero_z[1], count[1]);

    u256 tu = 2;
    elem y;
    while (ec::sqrt_mod(f, mont_rhs(f.from(tu)), y)) tu = plus(tu, 1);
    const x25519::bytes ts = le_bytes(tu);
    const x25519::bytes tz = x25519::scalarmult(key, ts);
    x25519::bytes to{};
    const std::string tres = ossl_derive(key, ts, to);
    std::printf("smallest u >= 2 with u^3 + A u^2 + u not a square: u = %llu (twist)\n",
                (unsigned long long)tu.w[0]);
    std::printf("  this library: %s\n  OpenSSL: %s, %s\n", x25519::to_hex(tz).c_str(), tres.c_str(),
                to == tz ? "same 32 bytes" : "DIFFERENT bytes");

    BN_CTX* bctx = BN_CTX_new();
    auto bn = [](const char* d) {
        BIGNUM* r = nullptr;
        BN_dec2bn(&r, d);
        return r;
    };
    auto hexbn = [](const char* h) {
        BIGNUM* r = nullptr;
        BN_hex2bn(&r, h);
        return r;
    };
    BIGNUM *bp = BN_new(), *l = BN_new(), *lt = BN_new(), *e = BN_new(), *tw = BN_new(), *t = BN_new();
    BN_set_bit(bp, 255);
    BN_sub_word(bp, 19);
    BN_set_bit(l, 252);
    BIGNUM* cl = bn("27742317777372353535851937790883648493");
    BN_add(l, l, cl);
    BN_set_bit(lt, 253);
    BIGNUM* clt = bn("55484635554744707071703875581767296995");
    BN_sub(lt, lt, clt);
    BN_mul_word(BN_copy(e, l), 8);
    BN_copy(tw, bp);
    BN_add_word(tw, 1);
    BN_lshift1(tw, tw);
    BN_sub(tw, tw, e);
    BN_mul_word(BN_copy(t, lt), 4);
    std::printf("Curve25519: #E = 8 l, l = 2^252 + 27742317777372353535851937790883648493, l prime: %s\n",
                BN_check_prime(l, bctx, nullptr) == 1 ? "yes" : "no");
    std::printf("  #twist = 2(p + 1) - 8 l = 4 l': %s, l' = 2^253 - 55484635554744707071703875581767296995, "
                "prime: %s\n",
                BN_cmp(tw, t) == 0 ? "yes" : "no", BN_check_prime(lt, bctx, nullptr) == 1 ? "yes" : "no");

    BIGNUM* q = hexbn("ffffffff00000001000000000000000000000000ffffffffffffffffffffffff");
    BIGNUM* n = hexbn("ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551");
    BIGNUM *qt = BN_new(), *n1 = BN_new();
    BN_copy(qt, q);
    BN_add_word(qt, 1);
    BN_lshift1(qt, qt);
    BN_sub(qt, qt, n);
    const unsigned long h1 = 3 * 5 * 13 * 179;
    BN_copy(n1, qt);
    const unsigned long rem = BN_div_word(n1, h1);
    std::printf("P-256: #twist = 2(p + 1) - n = %lu n1 (remainder %lu), %lu = 3 * 5 * 13 * 179, "
                "n1: %d bits, prime: %s\n",
                h1, rem, h1, BN_num_bits(n1), BN_check_prime(n1, bctx, nullptr) == 1 ? "yes" : "no");
    std::printf("small factor of the twist: Curve25519 4 = %.1f bits (clamped k mod 4 = %d), "
                "P-256 %lu = %.1f bits\n",
                std::log2(4.0), int(k.w[0] % 4), h1, std::log2(double(h1)));

    for (BIGNUM* x : {bp, l, lt, e, tw, t, cl, clt, q, n, qt, n1}) BN_free(x);
    BN_CTX_free(bctx);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra small_order.cpp -o small_order -lcrypto && ./small_order
# -> p = 2^255 - 19, c1 = 325606250916557431795983626356110631294008115727848805560023387167927233504
# ->                 c2 = 39382357235489614581723060781553021112529911719440698176882885853963445705823
# -> private key (mt19937_64 seed 1) = 684e9a8e3849b4090010001b6563dc99c1bae3e8cf67445b631a4b3118caa7b5
# -> u       byte31 after mask  X25519 (this library) OpenSSL EVP_PKEY_derive
# -> 0       00     same        all-zero              failed during derivation
# -> 1       00     same        all-zero              failed during derivation
# -> c1      00     same        all-zero              failed during derivation
# -> c2      57     same        all-zero              failed during derivation
# -> p - 1   7f     same        all-zero              failed during derivation
# -> p       7f     same        all-zero              failed during derivation
# -> p + 1   7f     same        all-zero              failed during derivation
# -> p + c1  80     c1 - 19     fac0a58fdc2a92e4..    ok, same bytes
# -> p + c2  d7     c2 - 19     484094e22511d497..    ok, same bytes
# -> 2p - 1  ff     p - 20      979dedf633c78188..    ok, same bytes
# -> 2p      ff     p - 19      6410f81095fd1412..    ok, same bytes
# -> 2p + 1  ff     p - 18      60a85d11fb4ab9f0..    ok, same bytes
# -> all-zero outputs, as points of y^2 = x^3 + a x + b with x = u + A/3:
# ->   u = 0, p          on E:     yes, order 2
# ->   u = 1, p + 1      on E:     yes, order 4
# ->   u = c1            on E:     yes, order 8
# ->   u = c2            on E:     yes, order 8
# ->   u = p - 1         on twist: yes, order 4
# -> clamped k mod 8 = 0, k*P = O for 5 of 5 points
# -> ladder end (t = 0): z2 = 0 mod p for 7 of 7 all-zero outputs, for 0 of 5 others
# -> smallest u >= 2 with u^3 + A u^2 + u not a square: u = 2 (twist)
# ->   this library: 09865d3717f3ff88682e51231c26e3c3daab26aa895f1a19e9518296aee28520
# ->   OpenSSL: ok, same 32 bytes
# -> Curve25519: #E = 8 l, l = 2^252 + 27742317777372353535851937790883648493, l prime: yes
# ->   #twist = 2(p + 1) - 8 l = 4 l': yes, l' = 2^253 - 55484635554744707071703875581767296995, prime: yes
# -> P-256: #twist = 2(p + 1) - n = 34905 n1 (remainder 0), 34905 = 3 * 5 * 13 * 179, n1: 241 bits, prime: yes
# -> small factor of the twist: Curve25519 4 = 2.0 bits (clamped k mod 4 = 0), P-256 34905 = 15.1 bits
```

</details>

Đọc output:

- **7 trên 12 chuỗi cho toàn byte 0.** Đó là các chuỗi có giá trị modulo $p$ bằng 0, 1, $c_1$, $c_2$ hay $p - 1$. OpenSSL từ chối cả 7 với lý do `failed during derivation`. Hàm `ossl_x25519` trả về 0 khi kết quả toàn byte 0 ([curve25519.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/curve25519.c#L5615-L5623)), và provider báo lỗi đó ([ecx_exch.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/exchange/ecx_exch.c#L157-L161)). Trong TLS, `ssl_derive` của OpenSSL khi đó gửi alert `internal_error` ([s3_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L4789-L4808)). Ca `share_zero_x25519` ở [client-hello.md](../../../network/application/tls/message/client-hello/client-hello.md) mục 4.3 gửi khóa toàn byte 0 tới server OpenSSL và nhận đúng alert đó.
- **5 chuỗi còn lại là điểm bình thường.** Năm chuỗi này lớn hơn $2^{255}$, và bằng một giá trị bậc nhỏ cộng $p$ hay $2p$. Nếu lấy cả 256 bit rồi rút gọn modulo $p$ thì chúng là điểm bậc nhỏ. RFC 7748 che bit 255 trước, tức trừ $2^{255} = p + 19$, nên chúng thành $c_1 - 19$, $c_2 - 19$, $p - 20$, $p - 19$, $p - 18$, và cho output khác 0.
- **Bậc của các điểm.** $u = 0$ có bậc 2. $u = 1$ có bậc 4. $c_1$, $c_2$ có bậc 8. $u = p - 1$ nằm trên twist và có bậc 4. Mọi bậc đều chia hết 8, và khóa đã clamp là bội của 8, nên $kP = \mathcal{O}$ với cả 5 điểm.
- **$z_2$ ở cuối ladder.** Dòng `ladder end` cho thấy $z_2 = 0$ với cả 7 chuỗi cho output toàn byte 0, và $z_2 \neq 0$ với 5 chuỗi còn lại. Output 0 vì vậy đến từ $0^{p-2} = 0$, không phải từ một bước kiểm riêng.
- **Điểm trên twist.** $u = 2$ đã nằm trên twist. Thư viện và OpenSSL cho cùng 32 byte và không báo lỗi gì.
- **Số điểm của twist.** Twist của Curve25519 có $4\ell'$ điểm với $\ell'$ nguyên tố. Twist của P-256 có $34905 \, n_1$ điểm. Một bản cài P-256 chỉ dùng tọa độ x mà không kiểm điểm thì tính trên twist khi nhận một x không thuộc đường cong. SafeCurves phân tích trường hợp này: kẻ tấn công gửi các điểm bậc nhỏ của twist như ở mục 8.2, và học được $d$ modulo bậc của chúng ([SafeCurves, twist](https://safecurves.cr.yp.to/twist.html)). Với P-256, đó là $d$ modulo 3, 5, 13 và 179, tổng cộng $\log_2 34905 \approx 15.1$ bit với mỗi khóa. Lab không chạy tấn công này. Với X25519, phần nhỏ của twist là 4, và khóa đã clamp luôn có $k \bmod 4 = 0$, nên không lộ bit nào.

> P-256 kiểm khóa để chặn điểm nằm ngoài nhóm. X25519 không chặn mà làm cho điểm ngoài nhóm vô hại: nhóm nào cũng có cofactor nhỏ nhân số nguyên tố lớn, clamp xóa phần bậc nhỏ, và phần còn lại khó như chính ECDLP. Chỉ còn trường hợp bí mật chung toàn byte 0, và TLS 1.3 bắt kiểm nó.

## 9. Hiệu năng và thời gian hằng

### 9.1. Chi phí của X25519 và P-256

Chương trình dưới đây đo số chu kỳ cho mỗi phép tính, theo cách ở [sha256.md](../../hash/sha/sha256/sha256.md) mục 9.1. Đó là chu kỳ của lõi, đếm bằng một chuỗi lệnh `xor` phụ thuộc nhau, không phải chu kỳ TSC. Mọi phép đo chạy trên CPU 2, một P-core, trong khi CPU 1, luồng còn lại của cùng lõi, để rảnh. Mỗi phép tính đo 5 lần, mỗi lần 10 đoạn 50 ms. Phần cuối chạy `openssl speed` 5 lần. Một op của `openssl speed` là một lần `EVP_PKEY_derive`, còn sinh khóa và kiểm khóa của bên kia nằm ngoài vòng đo ([speed.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/speed.c#L979-L991)):

<details>
<summary>Code</summary>

```cpp
// Cost of one ECDH operation in CPU cycles: X25519 and P-256 in OpenSSL
// (EVP_PKEY_derive with the context prepared once, as in openssl speed, and
// EVP_PKEY_keygen) and in code/x25519.hpp and code/ec.hpp. perf counters are
// closed to users without root, so the clock is read from a chain of dependent
// xor instructions (about one cycle each), timed right before and after every
// 50 ms slice. Each operation runs 5 times, 10 slices each. Also reports how
// busy the other hardware thread of the same core was meanwhile.
// Keys come from std::mt19937_64 with seed 1 (library) or from OpenSSL's RNG:
// test values only, never use them as real keys.
//   g++ -std=c++17 -O2 -Wall -Wextra cycles.cpp -o cycles -lcrypto
//   taskset -c 2 ./cycles
#define OPENSSL_SUPPRESS_DEPRECATED  // EC_GROUP_method_of() is deprecated in 3.0
#include "code/ec.hpp"
#include "code/x25519.hpp"
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <sched.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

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

// Cycles per operation: median, min and max of 5 runs; also microseconds per
// operation (median of the 5 runs) and the mean clock.
template <class Op>
static void measure(const char* name, Op op) {
    std::vector<double> per_op, us;
    double clock_sum = 0;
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
        clock_sum += cycles / secs;
    }
    std::sort(per_op.begin(), per_op.end());
    std::sort(us.begin(), us.end());
    std::printf("  %-34s median %8.0f cycles/op (min %8.0f, max %8.0f), %7.1f us/op, clock %.1f GHz\n", name,
                per_op[2], per_op[0], per_op[4], us[2], clock_sum / 5e9);
}

static volatile std::uint8_t sink;  // keeps the results from being optimized away

static bool cpu_flag(const std::string& flag) {
    std::ifstream f("/proc/cpuinfo");
    for (std::string line; std::getline(f, line);) {
        if (line.rfind("flags", 0) != 0) continue;
        std::istringstream in(line);
        for (std::string w; in >> w;)
            if (w == flag) return true;
        return false;
    }
    return false;
}

static EVP_PKEY_CTX* derive_ctx(EVP_PKEY* own, EVP_PKEY* peer) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new(own, nullptr);
    if (!ctx || EVP_PKEY_derive_init(ctx) <= 0 || EVP_PKEY_derive_set_peer(ctx, peer) <= 0) std::abort();
    return ctx;
}

static EVP_PKEY_CTX* keygen_ctx(const char* type, const char* group) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, type, nullptr);
    if (!ctx || EVP_PKEY_keygen_init(ctx) <= 0) std::abort();
    if (group && EVP_PKEY_CTX_set_group_name(ctx, group) <= 0) std::abort();
    return ctx;
}

int main() {
    const std::vector<int> sib = siblings();
    std::vector<std::pair<long, long>> before;
    for (int c : sib) before.push_back(ticks(c));

    // Library keys, seed 1: X25519 scalars a, b; P-256 scalars d, e in [1, n-1].
    std::mt19937_64 rng(1);
    x25519::bytes a, b;
    for (auto& x : a) x = uint8_t(rng());
    for (auto& x : b) x = uint8_t(rng());
    const x25519::bytes peer_u = x25519::scalarmult(b, x25519::basepoint);
    const ec::curve<ec::fp256> c = ec::p256();
    auto scalar = [&] {
        ec::u256 k;
        do
            for (auto& w : k.w) w = rng();
        while (k.is_zero() || !(k < c.n));
        return k;
    };
    const ec::u256 d = scalar(), e = scalar();
    const ec::point<ec::fp256> peer_q = ec::mul(c, e, c.G);
    int ones = 0;
    for (int i = 0; i < 256; ++i) ones += d.bit(i);

    // OpenSSL X25519 with the same a and peer u as the library, to check both agree.
    EVP_PKEY* xa = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, a.data(), 32);
    EVP_PKEY* xb = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, peer_u.data(), 32);
    EVP_PKEY_CTX* x_ctx = derive_ctx(xa, xb);
    // OpenSSL P-256 with two keys from its own generator.
    EVP_PKEY* pa = EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256");
    EVP_PKEY* pb = EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256");
    EVP_PKEY_CTX* p_ctx = derive_ctx(pa, pb);
    EVP_PKEY_CTX* xk_ctx = keygen_ctx("X25519", nullptr);
    EVP_PKEY_CTX* pk_ctx = keygen_ctx("EC", "P-256");

    unsigned char z[32];
    std::size_t zlen = sizeof z;
    if (EVP_PKEY_derive(x_ctx, z, &zlen) <= 0) std::abort();
    const bool agree = zlen == 32 && std::memcmp(z, x25519::scalarmult(a, peer_u).data(), 32) == 0;

    EC_GROUP* g = EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1);
    const EC_METHOD* m = EC_GROUP_method_of(g);
    std::printf("%s; CPU flags bmi2 adx: %s\n", OpenSSL_version(OPENSSL_VERSION),
                cpu_flag("bmi2") && cpu_flag("adx") ? "yes" : "no");
    std::printf("P-256 EC_METHOD is EC_GFp_mont_method: %s, EC_GFp_nistp256_method: %s\n",
                m == EC_GFp_mont_method() ? "yes" : "no", m == EC_GFp_nistp256_method() ? "yes" : "no");
    std::printf("X25519 shared secret, OpenSSL vs code/x25519.hpp: %s\n", agree ? "equal" : "DIFFERENT");
    std::printf("P-256 scalar d (seed 1): %d bits, %d of them 1\n", d.bits(), ones);

    measure("OpenSSL X25519 EVP_PKEY_derive", [&] {
        std::size_t n = sizeof z;
        EVP_PKEY_derive(x_ctx, z, &n);
    });
    measure("OpenSSL P-256  EVP_PKEY_derive", [&] {
        std::size_t n = sizeof z;
        EVP_PKEY_derive(p_ctx, z, &n);
    });
    measure("OpenSSL X25519 EVP_PKEY_keygen", [&] {
        EVP_PKEY* k = nullptr;
        EVP_PKEY_keygen(xk_ctx, &k);
        EVP_PKEY_free(k);
    });
    measure("OpenSSL P-256  EVP_PKEY_keygen", [&] {
        EVP_PKEY* k = nullptr;
        EVP_PKEY_keygen(pk_ctx, &k);
        EVP_PKEY_free(k);
    });
    measure("x25519::scalarmult (ladder)", [&] { z[0] ^= x25519::scalarmult(a, peer_u)[0]; });
    measure("ec::ecdh P-256 (affine ladder)", [&] { z[0] ^= ec::ecdh(c, d, peer_q)[0]; });
    measure("ec::mul  P-256 (double-and-add)", [&] { z[0] ^= uint8_t(ec::mul(c, d, peer_q).x.w[0]); });
    sink = z[0];

    for (std::size_t i = 0; i < sib.size(); ++i) {
        const auto after = ticks(sib[i]);
        std::printf("  sibling cpu%d busy %.1f%% meanwhile\n", sib[i],
                    100.0 * (after.first - before[i].first) / std::max(1L, after.second - before[i].second));
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra cycles.cpp -o cycles -lcrypto
taskset -c 2 openssl info -cpusettings
# -> OPENSSL_ia32cap=0x7ffaf3ffffebffff:0x99c027bc239c27eb
printf '%#x\n' $(( 0x239c27eb & 0x80100 ))
# -> 0x80100
taskset -c 2 ./cycles
# -> OpenSSL 3.0.2 15 Mar 2022; CPU flags bmi2 adx: yes
# -> P-256 EC_METHOD is EC_GFp_mont_method: no, EC_GFp_nistp256_method: no
# -> X25519 shared secret, OpenSSL vs code/x25519.hpp: equal
# -> P-256 scalar d (seed 1): 251 bits, 121 of them 1
# ->   OpenSSL X25519 EVP_PKEY_derive     median   108816 cycles/op (min   106129, max   109251),    23.0 us/op, clock 4.7 GHz
# ->   OpenSSL P-256  EVP_PKEY_derive     median   183256 cycles/op (min   182798, max   183658),    38.7 us/op, clock 4.7 GHz
# ->   OpenSSL X25519 EVP_PKEY_keygen     median   131993 cycles/op (min   131617, max   134194),    28.2 us/op, clock 4.7 GHz
# ->   OpenSSL P-256  EVP_PKEY_keygen     median    43695 cycles/op (min    43454, max    43903),     9.3 us/op, clock 4.7 GHz
# ->   x25519::scalarmult (ladder)        median   230470 cycles/op (min   229752, max   230712),    49.0 us/op, clock 4.7 GHz
# ->   ec::ecdh P-256 (affine ladder)     median 32812801 cycles/op (min 32552205, max 32930286),  7152.7 us/op, clock 4.6 GHz
# ->   ec::mul  P-256 (double-and-add)    median 24335538 cycles/op (min 24228735, max 24413812),  5355.7 us/op, clock 4.5 GHz
# ->   sibling cpu1 busy 1.1% meanwhile
export LC_ALL=C
for i in 1 2 3 4 5; do
  taskset -c 2 openssl speed -seconds 3 ecdhx25519 ecdhp256 2>/dev/null | awk '/ecdh \(/ {print $4, $6}'
done | tee speed.txt | paste -d ' ' - -
for c in X25519 nistp256; do
  grep "($c)" speed.txt | sort -k2 -n | awk -v c=$c '{v[NR] = $2} END {printf "%-8s median %.1f op/s (min %.1f, max %.1f), %.1f us/op\n", c, v[3], v[1], v[5], 1e6 / v[3]}'
done
# -> (nistp256) 25689.0 (X25519) 43299.0
# -> (nistp256) 25424.3 (X25519) 42442.7
# -> (nistp256) 25272.7 (X25519) 42198.7
# -> (nistp256) 25036.3 (X25519) 41783.7
# -> (nistp256) 25029.0 (X25519) 41680.0
# -> X25519   median 42198.7 op/s (min 41680.0, max 43299.0), 23.7 us/op
# -> nistp256 median 25272.7 op/s (min 25029.0, max 25689.0), 39.6 us/op
```

</details>

Bảng dưới tóm tắt trung vị của 5 lần đo, làm tròn tới 3 chữ số có nghĩa vì các lần đo lệch nhau tới khoảng 3%:

<div align="center">

| Phép tính | Nghìn chu kỳ | Thời gian (µs) |
|:---|---:|---:|
| OpenSSL, X25519 derive | 109 | 23.0 |
| OpenSSL, P-256 derive | 183 | 38.7 |
| OpenSSL, X25519 sinh khóa | 132 | 28.2 |
| OpenSSL, P-256 sinh khóa | 43.7 | 9.3 |
| Thư viện, `x25519::scalarmult` | 230 | 49.0 |
| Thư viện, `ec::ecdh` P-256 (ladder) | 32800 | 7150 |
| Thư viện, `ec::mul` P-256 (double-and-add) | 24300 | 5360 |

</div>

Các kết luận, mọi phép chia tính từ cột chu kỳ của bảng:

- **Trong OpenSSL, derive của P-256 tốn gấp 1.68 lần X25519** ($183 / 109$). `openssl speed` cho cùng tỷ lệ: $42198.7 / 25272.7 = 1.67$. [handshake.md](../../../network/application/tls/handshake/handshake.md) mục 6 đo cùng hai phép này trong bối cảnh một handshake.
- **Sinh khóa thì ngược lại.** OpenSSL sinh khóa P-256 nhanh gấp 3.02 lần X25519 ($132 / 43.7$). P-256 trên x86-64 dùng bản cài nistz256 ([ec_curve.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_curve.c#L2960-L2970)). Bản này nhân điểm sinh mặc định bằng một bảng các bội của $G$ tính sẵn ([ecp_nistz256.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_nistz256.c#L1015-L1023), [ecp_nistz256_table.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_nistz256_table.c#L10-L31)). Dòng thứ hai của output cho thấy nhóm P-256 không dùng `EC_GFp_mont_method` hay `EC_GFp_nistp256_method`. OpenSSL 3.0.2 không khai báo hàm nào trả về method nistz256 ([ec.h](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/ec.h#L121-L148)), nên lab chỉ loại trừ được hai method kia. Bằng chứng cho nistz256 vẫn là đoạn chọn method ở ec_curve.c. Khóa công khai X25519 thì được tính bằng một đường code khác với derive. Provider gọi `ossl_x25519_public_from_private` ([ecx_kmgmt.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/keymgmt/ecx_kmgmt.c#L599-L607)), và hàm này nhân điểm sinh trên đường cong Edwards tương đương ([curve25519.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/curve25519.c#L5626-L5649)). Code đó viết bằng C, với mỗi phần tử của trường là mười số nguyên 32 bit ([curve25519.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/curve25519.c#L771)), và không dùng bản assembly của derive. Với khóa tạm thời, mỗi bên sinh khóa một lần và derive một lần. Tổng là $109 + 132 = 241$ nghìn chu kỳ với X25519 và $183 + 43.7 \approx 227$ nghìn chu kỳ với P-256.
- **Thư viện X25519 chậm gấp khoảng 2.1 lần OpenSSL** ($230 / 109$). OpenSSL dùng bản assembly cơ số $2^{64}$ với MULX và ADX (mục 6.4). Dòng `OPENSSL_ia32cap` của output là các cờ CPU mà chính OpenSSL đọc. Số 64 bit thứ hai trên dòng đó chứa `OPENSSL_ia32cap_P[2]` ở 32 bit thấp ([info.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/info.c#L46-L51)), tức `0x239c27eb`. Bit 8 và bit 19 của từ này là BMI2 và ADX ([OPENSSL_ia32cap(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/OPENSSL_ia32cap.pod#L95-L102)). Hàm `x25519_fe64_eligible` chọn bản cơ số $2^{64}$ khi từ này AND với `0x80100` ra đúng `0x80100` ([x25519-x86_64.pl](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/asm/x25519-x86_64.pl#L492-L499)), và lệnh `printf` trong output cho thấy điều đó. Dòng `bmi2 adx: yes` của chương trình đọc hai cờ này từ `/proc/cpuinfo`.
- **Thư viện P-256 chậm gấp 179 lần OpenSSL** ($32800 / 183$). Khóa đo ở đây khác khóa của mục 4.3 dù cùng seed 1, vì chương trình rút hai khóa X25519 từ generator trước. Khóa này dài 251 bit, có 121 bit 1. Theo công thức $t - 1$ và $w - 1$ của mục 4.1, double-and-add làm 250 phép nhân đôi và 120 phép cộng. Ladder làm 251 phép nhân đôi và 250 phép cộng như ở mục 4.3, vì hai số này chỉ phụ thuộc độ dài bit. Mỗi phép tốn một nghịch đảo. Tỷ lệ $501 / 370 = 1.35$ khớp tỷ lệ đo $32800 / 24300 = 1.35$. Lab ở mục 9.2 đo một nghịch đảo tốn 63323 chu kỳ, nên 501 nghịch đảo tốn khoảng 31.7 triệu chu kỳ, tức 97% thời gian của ladder ($31.7 / 32.8$).

### 9.2. Rò rỉ qua thời gian chạy

Double-and-add chỉ cộng ở bit 1 (mục 4.1), nên thời gian chạy phụ thuộc số bit 1 của khóa, gọi là trọng số Hamming (Hamming weight) $w$. Chương trình dưới đây đo điều đó trên P-256 với các khóa dài đúng 256 bit, $w$ từ 16 tới 240, mỗi $w$ tám khóa. Nó đo cùng các khóa đó với ladder, rồi so X25519 và OpenSSL với khóa có $w$ thấp và cao. Cách đo giống mục 9.1:

<details>
<summary>Code</summary>

```cpp
// Running time against the number of 1 bits (Hamming weight w) of the private
// key: double-and-add ec::mul does one affine addition per 1 bit, the ladders
// (ec::mul_ladder, x25519::scalarmult) and OpenSSL P-256 do the same work for
// every bit. Cycles are measured as in sha256.md section 9.1: the clock is read
// from a chain of dependent xor instructions (about one cycle each), timed right
// before and after every 50 ms slice; 5 runs of 10 slices per quantity. Each
// quantity cycles through 8 keys of the same weight.
// Keys come from std::mt19937_64 with seed 1: test values only, never real keys.
//   g++ -std=c++17 -O2 -Wall -Wextra leak.cpp -o leak -lcrypto
//   taskset -c 2 ./leak
#include "code/ec.hpp"
#include "code/x25519.hpp"
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <sched.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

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

// Cycles per call of op divided by per_call: 5 runs, sorted, so [2] is the
// median, [0] the min and [4] the max.
template <class Op>
static std::vector<double> measure(Op op, double per_call = 1) {
    std::vector<double> per_op;
    for (int run = 0; run < 5; ++run) {
        double cycles = 0, ops = 0;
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
        }
        per_op.push_back(cycles / ops / per_call);
    }
    std::sort(per_op.begin(), per_op.end());
    return per_op;
}

static volatile std::uint8_t sink;  // keeps the results from being optimized away

static int weight(const ec::u256& k) {
    int ones = 0;
    for (int i = 0; i < 256; ++i) ones += k.bit(i);
    return ones;
}

// Least-squares line y = a + b x, the standard error of b, and the largest
// residual relative to y.
struct line {
    double a, b, se, worst;
};
static line fit(const std::vector<double>& x, const std::vector<double>& y) {
    const double n = x.size();
    double mx = 0, my = 0, sxy = 0, sxx = 0, ssr = 0, worst = 0;
    for (std::size_t i = 0; i < x.size(); ++i) {
        mx += x[i] / n;
        my += y[i] / n;
    }
    for (std::size_t i = 0; i < x.size(); ++i) {
        sxy += (x[i] - mx) * (y[i] - my);
        sxx += (x[i] - mx) * (x[i] - mx);
    }
    const double b = sxy / sxx, a = my - b * mx;
    for (std::size_t i = 0; i < x.size(); ++i) {
        const double r = y[i] - (a + b * x[i]);
        ssr += r * r;
        worst = std::max(worst, std::abs(r) / y[i]);
    }
    return {a, b, std::sqrt(ssr / (n - 2) / sxx), worst};
}

static EVP_PKEY* p256_key(const ec::curve<ec::fp256>& c, const ec::u256& k) {
    uint8_t kb[32];
    k.to_bytes(kb, 32);
    BIGNUM* bn = BN_bin2bn(kb, 32, nullptr);
    const std::vector<uint8_t> pub = ec::encode(c, ec::mul(c, k, c.G));
    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    OSSL_PARAM_BLD_push_utf8_string(bld, OSSL_PKEY_PARAM_GROUP_NAME, "prime256v1", 0);
    OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_PRIV_KEY, bn);
    OSSL_PARAM_BLD_push_octet_string(bld, OSSL_PKEY_PARAM_PUB_KEY, pub.data(), pub.size());
    OSSL_PARAM* params = OSSL_PARAM_BLD_to_param(bld);
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
    EVP_PKEY* key = nullptr;
    if (!params || !ctx || EVP_PKEY_fromdata_init(ctx) <= 0 ||
        EVP_PKEY_fromdata(ctx, &key, EVP_PKEY_KEYPAIR, params) <= 0)
        std::abort();
    EVP_PKEY_CTX_free(ctx);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(bld);
    BN_free(bn);
    return key;
}

int main() {
    const std::vector<int> sib = siblings();
    std::vector<std::pair<long, long>> before;
    for (int c : sib) before.push_back(ticks(c));

    std::mt19937_64 rng(1);
    const ec::curve<ec::fp256> c = ec::p256();
    // 256-bit scalar in [1, n-1]: bit 255 plus w - 1 other bits at random positions.
    auto scalar = [&](int w) {
        for (;;) {
            ec::u256 k;
            k.w[3] = uint64_t(1) << 63;
            while (weight(k) < w) {
                const int i = int(rng() % 255);
                k.w[i >> 6] |= uint64_t(1) << (i & 63);
            }
            if (k < c.n) return k;
        }
    };
    const std::vector<int> ws = {16, 64, 128, 192, 240};
    std::vector<std::vector<ec::u256>> keys;
    bool agree = true;
    for (int w : ws) {
        keys.emplace_back();
        for (int j = 0; j < 8; ++j) {
            keys.back().push_back(scalar(w));
            const ec::u256& k = keys.back().back();
            agree = agree && ec::same(c, ec::mul(c, k, c.G), ec::mul_ladder(c, k, c.G, 256));
        }
    }
    std::printf("P-256: 8 scalars per w, 256 bits, in [1, n-1]; ec::mul = ec::mul_ladder: %s\n",
                agree ? "yes" : "NO");

    // Field operations of fp256: one multiplication (sqr is mul(a, a)) and one
    // Fermat inversion a^(p-2), each in a dependency chain as inside mul().
    ec::u256 a = c.G.x;
    const auto m = measure([&] {
        for (int i = 0; i < 100; ++i) a = c.f.mul(a, c.G.y);
    }, 100);
    const auto inv = measure([&] { a = c.f.inv(a); });
    sink = uint8_t(a.w[0]);
    std::printf("fp256 cycles, 5 runs: mul M = S %.0f (%.0f-%.0f), inv I %.0f (%.0f-%.0f)\n", m[2], m[0], m[4],
                inv[2], inv[0], inv[4]);
    std::printf("  predicted: affine add 1I + 2M + 1S = %.0f, affine dbl 1I + 2M + 2S = %.0f\n",
                inv[2] + 3 * m[2], inv[2] + 4 * m[2]);

    std::printf("cycles per call, millions, 5 runs: median (min-max)\n");
    std::printf("    w  ec::mul (255 dbl + (w-1) add)  ec::mul_ladder (256 rungs)\n");
    std::vector<double> x, y_mul, y_lad;
    for (std::size_t i = 0; i < ws.size(); ++i) {
        std::size_t j = 0;
        uint8_t z = 0;
        const auto& ks = keys[i];
        const auto r1 = measure([&] { z ^= uint8_t(ec::mul(c, ks[j++ % 8], c.G).x.w[0]); });
        const auto r2 = measure([&] { z ^= uint8_t(ec::mul_ladder(c, ks[j++ % 8], c.G, 256).x.w[0]); });
        sink = z;
        std::printf("  %3d  %7.3f (%.3f-%.3f)          %7.3f (%.3f-%.3f)\n", ws[i], r1[2] / 1e6, r1[0] / 1e6,
                    r1[4] / 1e6, r2[2] / 1e6, r2[0] / 1e6, r2[4] / 1e6);
        x.push_back(ws[i]);
        y_mul.push_back(r1[2]);
        y_lad.push_back(r2[2]);
    }
    const line fm = fit(x, y_mul), fl = fit(x, y_lad);
    std::printf("least-squares fit of the medians against w, slope +- standard error:\n");
    std::printf("  ec::mul        %5.0f +- %3.0f cycles per 1 bit; at w = 0: %.3fe6 = 255 x %.0f; max residual %.2f%%\n",
                fm.b, fm.se, fm.a / 1e6, fm.a / 255, 100 * fm.worst);
    std::printf("  ec::mul_ladder %5.0f +- %3.0f cycles per 1 bit (%.2f%% of one call from w = 16 to w = 240)\n", fl.b,
                fl.se, 100 * fl.b * 224 / fl.a);

    // X25519: clamped scalars with bit 254 plus 4 other bits (weight 5), or all
    // of bits 3..254 except 4 (weight 248).
    std::vector<x25519::bytes> lo(8), hi(8);
    for (int j = 0; j < 8; ++j) {
        lo[j].fill(0);
        hi[j].fill(0xff);
        for (int set = 0; set < 4;) {
            const int t = 3 + int(rng() % 251);
            if ((lo[j][t >> 3] >> (t & 7)) & 1) continue;
            lo[j][t >> 3] |= uint8_t(1 << (t & 7));
            ++set;
        }
        for (int cleared = 0; cleared < 4;) {
            const int t = 3 + int(rng() % 251);
            if (!((hi[j][t >> 3] >> (t & 7)) & 1)) continue;
            hi[j][t >> 3] &= uint8_t(~(1 << (t & 7)));
            ++cleared;
        }
    }
    auto clamped_weight = [](const x25519::bytes& k) {
        const x25519::bytes cl = x25519::clamp(k);
        int ones = 0;
        for (uint8_t b : cl) ones += __builtin_popcount(b);
        return ones;
    };
    std::printf("x25519::scalarmult(k, 9), cycles per call, 5 runs: median (min-max)\n");
    for (auto* set : {&lo, &hi}) {
        std::size_t j = 0;
        uint8_t z = 0;
        const auto r = measure([&] { z ^= x25519::scalarmult((*set)[j++ % 8], x25519::basepoint)[0]; });
        sink = z;
        std::printf("  clamped weight %3d: %.0f (%.0f-%.0f)\n", clamped_weight((*set)[0]), r[2], r[0], r[4]);
    }

    // OpenSSL P-256: 8 private keys of weight 16 and 8 of weight 240 from the
    // same generator, set with EVP_PKEY_fromdata; one peer from OpenSSL's keygen.
    EVP_PKEY* peer = EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256");
    std::vector<uint8_t> peer_pub(65);
    std::size_t len = 0;
    if (!peer || !EVP_PKEY_get_octet_string_param(peer, OSSL_PKEY_PARAM_PUB_KEY, peer_pub.data(), 65, &len))
        std::abort();
    peer_pub.resize(len);  // OpenSSL 3.0 returns the compressed form 02/03 || X here
    ec::point<ec::fp256> q;
    if (ec::check_public_key(c, peer_pub, &q)) std::abort();
    std::printf("OpenSSL P-256 EVP_PKEY_derive, cycles per call, 5 runs: median (min-max)\n");
    bool same_z = true;
    for (int w : {16, 240}) {
        std::vector<EVP_PKEY_CTX*> ctx;
        for (int j = 0; j < 8; ++j) {
            const ec::u256 k = scalar(w);
            EVP_PKEY* own = p256_key(c, k);
            EVP_PKEY_CTX* x = EVP_PKEY_CTX_new(own, nullptr);
            if (!x || EVP_PKEY_derive_init(x) <= 0 || EVP_PKEY_derive_set_peer(x, peer) <= 0) std::abort();
            unsigned char z[32];
            std::size_t n = sizeof z;
            if (EVP_PKEY_derive(x, z, &n) <= 0) std::abort();
            same_z = same_z && n == 32 && std::memcmp(z, ec::ecdh(c, k, q).data(), 32) == 0;
            ctx.push_back(x);
            EVP_PKEY_free(own);
        }
        std::size_t j = 0;
        unsigned char z[32];
        const auto r = measure([&] {
            std::size_t n = sizeof z;
            EVP_PKEY_derive(ctx[j++ % 8], z, &n);
        });
        sink = z[0];
        std::printf("  w = %3d: %.0f (%.0f-%.0f)\n", w, r[2], r[0], r[4]);
        for (EVP_PKEY_CTX* x : ctx) EVP_PKEY_CTX_free(x);
    }
    std::printf("  shared secrets equal ec::ecdh for all 16 keys: %s\n", same_z ? "yes" : "NO");
    EVP_PKEY_free(peer);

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
g++ -std=c++17 -O2 -Wall -Wextra leak.cpp -o leak -lcrypto
taskset -c 2 ./leak
# -> P-256: 8 scalars per w, 256 bits, in [1, n-1]; ec::mul = ec::mul_ladder: yes
# -> fp256 cycles, 5 runs: mul M = S 167 (165-167), inv I 63323 (62980-63479)
# ->   predicted: affine add 1I + 2M + 1S = 63823, affine dbl 1I + 2M + 2S = 63990
# -> cycles per call, millions, 5 runs: median (min-max)
# ->     w  ec::mul (255 dbl + (w-1) add)  ec::mul_ladder (256 rungs)
# ->    16   17.776 (17.718-17.863)           33.882 (33.598-34.200)
# ->    64   21.053 (20.893-21.435)           33.690 (33.441-33.731)
# ->   128   25.228 (25.125-25.408)           33.769 (33.759-33.859)
# ->   192   29.553 (29.332-29.667)           33.868 (33.655-34.146)
# ->   240   32.669 (32.488-32.797)           33.949 (33.664-34.102)
# -> least-squares fit of the medians against w, slope +- standard error:
# ->   ec::mul        66467 +- 275 cycles per 1 bit; at w = 0: 16.748e6 = 255 x 65679; max residual 0.24%
# ->   ec::mul_ladder   567 +- 556 cycles per 1 bit (0.38% of one call from w = 16 to w = 240)
# -> x25519::scalarmult(k, 9), cycles per call, 5 runs: median (min-max)
# ->   clamped weight   5: 230943 (230082-232100)
# ->   clamped weight 248: 231238 (229983-234628)
# -> OpenSSL P-256 EVP_PKEY_derive, cycles per call, 5 runs: median (min-max)
# ->   w =  16: 186853 (185602-188004)
# ->   w = 240: 187109 (184951-188846)
# ->   shared secrets equal ec::ecdh for all 16 keys: yes
# -> sibling cpu1 busy 0.6% meanwhile
```

</details>

Kết quả:

- **Double-and-add lộ $w$.** Thời gian tăng từ 17.8 triệu chu kỳ ở $w = 16$ lên 32.7 triệu ở $w = 240$, tuyến tính theo $w$. Hệ số góc là 66467 chu kỳ cho mỗi bit 1, tức giá đo được của một phép cộng affine. Ba dòng đầu output cho giá dự đoán. Một phép nhân trên trường tốn 167 chu kỳ, và một nghịch đảo tốn 63323 chu kỳ. Một phép cộng affine gồm 1 nghịch đảo và 2M + 1S, nên tốn khoảng 63823 chu kỳ, ít hơn hệ số góc đo được khoảng 4%. Dòng `at w = 0` chia giao điểm của đường thẳng, 16.748 triệu chu kỳ, cho 255 phép nhân đôi, ra 65679 chu kỳ cho một phép nhân đôi. Số này cũng lớn hơn giá dự đoán 63990 khoảng 3%. Dự đoán chỉ tính nghịch đảo, M và S, và lab không đo riêng phần còn lại.
- **Ladder không lộ $w$.** Thời gian nằm trong khoảng 33.7 tới 33.9 triệu chu kỳ với mọi $w$. Hệ số góc 567 chu kỳ cho mỗi bit, với sai số chuẩn 556, tức bằng 0 trong sai số đo.
- **X25519 và OpenSSL không lộ $w$.** Hai khóa có trọng số 5 và 248 sau clamp chỉ chênh 0.13%, và khoảng min-max của chúng chồng lên nhau. OpenSSL P-256 với $w = 16$ và $w = 240$ chênh 0.14%.

Kẻ tấn công đo được thời gian của nhiều lần ECDH với cùng một khóa thì suy ra $w$ của khóa đó. Đo được từng bước, ví dụ qua cache hay qua nhánh của CPU, thì đọc được cả dãy phép nhân đôi và phép cộng, và dãy đó chính là các bit của khóa. Cách chống là làm mọi bit tốn cùng một dãy lệnh: ladder với phép đổi chỗ bằng mặt nạ như X25519 (mục 6.3), và số bit cố định. Ladder chung của OpenSSL cố định số bit bằng cách cộng thêm số điểm của nhóm vào khóa một hay hai lần, rồi chọn bằng `BN_consttime_swap` ([ec_mult.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_mult.c#L239-L253)). Comment ở đầu hàm đó cũng ghi rằng các bước `EC_POINT_add` và `EC_POINT_dbl` mặc định không chạy trong thời gian hằng ([ec_mult.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_mult.c#L116-L136)). P-256 trên x86-64 không đi qua ladder này mà qua `ecp_nistz256_points_mul` ([ecp_nistz256.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_nistz256.c#L1499)).

## 10. Độ an toàn

Tấn công tổng quát vào ECDLP, tức tấn công không dùng tính chất riêng nào của đường cong, là phương pháp rho của Pollard. SafeCurves viết rằng rho phá ECDLP với trung bình khoảng $0.886\sqrt{n}$ phép cộng điểm, với $n$ là bậc của điểm sinh, tức $\ell$ với Curve25519. Trang đó cũng ghi rằng số phép cộng của các tấn công hiện đại chỉ chênh trong vòng 2 lần so với phương pháp căn bậc hai của Shanks năm 1971 ([SafeCurves, rho](https://safecurves.cr.yp.to/rho.html)). Cơ chế của rho, gồm bước đi ngẫu nhiên, cách phát hiện va chạm và negation map, là một chủ đề riêng, sẽ được viết ở `security/discrete-log/pollard-rho/`. Lệnh dưới đây áp con số đó cho hai đường cong:

<details>
<summary>Output</summary>

```bash
python3 -c 'import math; n = int("ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551", 16); l = 2**252 + 0x14def9dea2f79cd65812631a5cf5d3ed; print("P-256       0.886 sqrt(n) = 2^%.1f additions" % math.log2(0.886 * math.isqrt(n))); print("Curve25519  0.886 sqrt(l) = 2^%.1f additions" % math.log2(0.886 * math.isqrt(l)))'
# -> P-256       0.886 sqrt(n) = 2^127.8 additions
# -> Curve25519  0.886 sqrt(l) = 2^125.8 additions
```

</details>

P-256 cần $2^{127.8}$ và Curve25519 cần $2^{125.8}$ phép cộng điểm, trùng với bảng của SafeCurves. Mỗi bit thêm của $n$ nhân chi phí với $\sqrt{2}$, nên số bit an toàn bằng khoảng một nửa độ dài bit của $n$, như SP 800-186 viết (mục 2). RFC 7748 ghi rằng mức an toàn của Curve25519 hơi dưới mức 128 bit chuẩn ([RFC 7748 mục 7](https://www.rfc-editor.org/rfc/rfc7748#section-7)), khớp với $2^{125.8}$ ở trên.

Máy tính lượng tử thay đổi kết luận này. Thuật toán của Shor giải bài toán logarit rời rạc trong thời gian đa thức trên một máy tính lượng tử ([Shor 1997](https://arxiv.org/abs/quant-ph/9508027)). Roetteler, Naehrig, Svore và Lauter ước lượng rằng với P-256 cần 2330 qubit logic và khoảng $1.26 \cdot 10^{11}$ cổng Toffoli ([Roetteler và cộng sự 2017, mục 1](https://arxiv.org/pdf/1706.06752v3#page=4)). RFC 7748 mục 7 viết rằng máy tính lượng tử lớn, nếu được chế tạo, sẽ phá cả curve25519 lẫn curve448. Cách TLS chuẩn bị cho điều đó, ghép ECDHE với một cơ chế hậu lượng tử, nằm ở [ecdhe.md](../ecdhe/ecdhe.md) mục 8.

Hai đường cong cũng khác nhau ở cách chọn tham số. Hệ số của P-256 sinh ra bằng cách băm một seed không được giải thích, nên SafeCurves xếp P-256 vào loại "manipulatable" ([SafeCurves, rigid](https://safecurves.cr.yp.to/rigid.html)). Mục 5.1 tính lại được $b$ từ seed, nhưng không biết seed được chọn thế nào. Curve25519 được chọn bằng một quy trình tất định, mà RFC 7748 mô tả là khách quan nhất có thể, với $A$ chọn sao cho $(A - 2)/4$ nhỏ ([RFC 7748 phụ lục A](https://www.rfc-editor.org/rfc/rfc7748#appendix-A)). SafeCurves cũng xét an toàn của twist. Tiêu chí này chỉ quan trọng với bản cài dùng tọa độ x mà không kiểm điểm (mục 8.3). P-256 vẫn đạt tiêu chí twist của SafeCurves, với chi phí tấn công $2^{120.3}$ ([SafeCurves, twist](https://safecurves.cr.yp.to/twist.html)).

## 11. ECDH trong TLS

TLS 1.3 gọi mỗi đường cong là một nhóm (group), với mã 2 byte trong extension `supported_groups` và `key_share` ([RFC 8446 mục 4.2.7](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.7)). Bảng dưới gom các quy tắc của RFC 8446 cho hai nhóm của note:

<div align="center">

| Nhóm | Mã | `key_exchange` | Bên nhận kiểm | Bí mật chung |
|:---|:---|:---|:---|:---|
| secp256r1 | `0x0017` | 65 byte `04 \|\| X \|\| Y` | MUST kiểm ba bước của mục 8.1 | 32 byte tọa độ x, giữ byte 0 ở đầu |
| x25519 | `0x001D` | 32 byte $u$, little-endian | Không kiểm điểm | 32 byte output, MUST kiểm toàn byte 0 |

</div>

Các quy tắc lấy từ [RFC 8446 mục 4.2.8.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.8.2) và [RFC 8446 mục 7.4.2](https://www.rfc-editor.org/rfc/rfc8446#section-7.4.2). Phía OpenSSL 3.0.2:

- **Thứ tự mặc định** của danh sách nhóm là x25519, secp256r1, x448, secp521r1, secp384r1 ([t1_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L195-L200)). Mã của hai nhóm nằm ở [tlsgroups.h](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/internal/tlsgroups.h#L36-L42).
- **`key_share` sai** làm OpenSSL gửi alert `illegal_parameter` (mục 8.1, ca `share_p256_compressed` ở client-hello.md mục 4.3).
- **Bí mật X25519 toàn byte 0** làm derive lỗi, và OpenSSL gửi alert `internal_error` (mục 8.3, ca `share_zero_x25519` ở client-hello.md mục 4.3).

Byte thật của hai extension trên dây nằm ở [client-hello.md](../../../network/application/tls/message/client-hello/client-hello.md) mục 4.3. Cách server chọn nhóm và HelloRetryRequest khi client chưa gửi `key_share` cho nhóm server muốn nằm ở [server-hello.md](../../../network/application/tls/message/server-hello/server-hello.md) mục 3 và 4. $Z$ đi vào HKDF-Extract để thành Handshake Secret. [key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md) mục 4 tính lại $Z$ của X25519 trong RFC 8448 rồi cả key schedule từ đó.

## 12. Sai lầm thường gặp

1. **Không kiểm khóa công khai P-256, hay chỉ kiểm độ dài.** Một điểm của đường cong khác đi qua phép nhân mà không báo lỗi, và mỗi handshake lộ thêm một phần khóa riêng (mục 8.2).
2. **Kiểm khóa X25519 như điểm P-256.** Từ chối $u \ge p$ là trái RFC 7748, vốn bắt nhận giá trị không chính tắc (mục 6.2). Điểm trên twist cũng không cần loại, vì clamp đã khử phần cofactor của twist. Phép kiểm cần cho X25519 là kiểm $Z$ toàn byte 0 (mục 8.3).
3. **Bỏ phép kiểm toàn byte 0 trong TLS 1.3.** RFC 8446 ghi MUST, dù RFC 7748 chỉ ghi MAY (mục 8.3).
4. **Dùng $Z$ trực tiếp làm khóa.** $Z$ không phải chuỗi ngẫu nhiên đều, và phải qua KDF như HKDF (mục 7).
5. **Cắt byte 0 ở đầu $Z$.** Khoảng 1/256 số lần trao đổi khóa P-256 cho $Z$ bắt đầu bằng `00`, và hai bên ra khóa khác nhau (mục 7).
6. **Nhân vô hướng có nhánh theo bit của khóa.** Thời gian chạy lộ số bit 1 của khóa, và cách đo tinh hơn lộ từng bit (mục 9.2).
7. **Nhầm thứ tự byte.** Khóa và tọa độ của X25519 là little-endian, còn của P-256 là big-endian (mục 5.2, 6.2).

## 13. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Thuộc tính | P-256 (secp256r1) | X25519 |
|:---|:---|:---|
| Đường cong | $y^{2} = x^{3} - 3x + b$ | $v^{2} = u^{3} + 486662 u^{2} + u$ |
| Trường | $p = 2^{256} - 2^{224} + 2^{192} + 2^{96} - 1$ | $p = 2^{255} - 19$ |
| Số điểm | $n$, cofactor 1 | $8\ell$, cofactor 8 |
| Khóa riêng | Số ngẫu nhiên trong $[1, n-1]$, big-endian | 32 byte ngẫu nhiên, clamp: xóa bit 0, 1, 2, 255, đặt bit 254 |
| Khóa công khai | `04 \|\| X \|\| Y`, 65 byte | $u$, 32 byte little-endian |
| Bí mật chung | Tọa độ x, 32 byte | $u$ của $kP$, 32 byte |
| Bên nhận kiểm | Không phải $\mathcal{O}$, tọa độ nhỏ hơn $p$, nằm trên đường cong | Bí mật chung khác toàn byte 0 |
| Mã nhóm TLS | `0x0017` | `0x001D` |
| OpenSSL derive, P-core | 183 nghìn chu kỳ | 109 nghìn chu kỳ |

</div>

- Cộng điểm: $\lambda = (y_2 - y_1)/(x_2 - x_1)$ hay $(3x_1^{2} + a)/(2y_1)$, $x_3 = \lambda^{2} - x_1 - x_2$, $y_3 = \lambda(x_1 - x_3) - y_1$. Không công thức nào dùng $b$.
- Nhân vô hướng: double-and-add tốn $t - 1$ nhân đôi và $w - 1$ phép cộng; ladder tốn một nhân đôi và một phép cộng mỗi bit, với $R_1 - R_0 = P$.
- Tọa độ affine tốn một nghịch đảo mỗi phép cộng, khoảng 99% số phép nhân trên trường. Bản cài thật dùng tọa độ projective, với một nghịch đảo ở cuối.
- An toàn: Pollard rho tốn $0.886\sqrt{n}$ phép cộng, khoảng $2^{128}$ với đường cong 256 bit. Máy tính lượng tử đủ lớn phá được cả hai đường cong.

## 14. Nguồn tham khảo

- W. Diffie, M. E. Hellman, *New Directions in Cryptography*, IEEE Transactions on Information Theory IT-22(6), 1976, mục III về phân phối khóa công khai. [ee.stanford.edu](https://ee.stanford.edu/~hellman/publications/24.pdf)
- V. S. Miller, *Use of Elliptic Curves in Cryptography*, CRYPTO '85, LNCS 218, 1986, tr. 417-426. [doi.org](https://doi.org/10.1007/3-540-39799-X_31)
- N. Koblitz, *Elliptic Curve Cryptosystems*, Mathematics of Computation 48, 1987, tr. 203-209. [doi.org](https://doi.org/10.1090/S0025-5718-1987-0866109-5)
- P. L. Montgomery, *Speeding the Pollard and Elliptic Curve Methods of Factorization*, Mathematics of Computation 48, 1987, mục 10.3.1 và tr. 261 về phép cộng chỉ dùng tọa độ x. [doi.org](https://doi.org/10.1090/S0025-5718-1987-0866113-7)
- P. L. Montgomery, *Modular Multiplication Without Trial Division*, Mathematics of Computation 44(170), 1985, tr. 519-521, về phép nhân Montgomery. [doi.org](https://doi.org/10.1090/S0025-5718-1985-0777282-X)
- NIST, SP 800-186, *Recommendations for Discrete Logarithm-based Cryptography: Elliptic Curve Domain Parameters*, 2023, mục 2.1.1, 3.2.1.3, 3.2.1.6, Table 1, phụ lục A.1.1, B.2, C.2.1.1, C.3.2, G.1 và G.1.2. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-186.pdf)
- NIST, SP 800-56A Rev. 3, *Recommendation for Pair-Wise Key-Establishment Schemes Using Discrete Logarithm Cryptography*, 2018, mục 5.6.1.2, 5.6.2.3.3, 5.6.2.3.4, 5.7.1.2, 5.8. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-56Ar3.pdf)
- SECG, SEC 1 v2.0, *Elliptic Curve Cryptography*, 2009, mục 2.2.1 về cận Hasse, 2.3.3 và 2.3.4 về mã hóa điểm, 3.2.2.1 về kiểm khóa công khai. [secg.org](https://www.secg.org/sec1-v2.pdf)
- SECG, SEC 2 v2.0, *Recommended Elliptic Curve Domain Parameters*, 2010, mục 2.4.2 về secp256r1. [secg.org](https://www.secg.org/sec2-v2.pdf)
- NIST CAVP, *ECC CDH Primitive Test Vectors*, 2012, file `KAS_ECC_CDH_PrimitiveTest.txt`, khối `[P-256]`. [csrc.nist.gov](https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/components/ecccdhtestvectors.zip)
- A. Langley, M. Hamburg, S. Turner, RFC 7748, *Elliptic Curves for Security*, 2016, mục 4.1, 5, 5.2, 6.1, 7 và phụ lục A. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7748)
- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018, mục 1.2, 4.2.7, 4.2.8.2, 7.4.2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- M. Thomson, RFC 8448, *Example Handshake Traces for TLS 1.3*, 2019, mục 3 về salt "tls13 derived" của Handshake Secret. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8448)
- D. J. Bernstein, *Curve25519: New Diffie-Hellman Speed Records*, PKC 2006, LNCS 3958, mục 1 về các lựa chọn thiết kế, mục 3 về twist và tấn công nhóm con nhỏ. [cr.yp.to](https://cr.yp.to/ecdh/curve25519-20060209.pdf)
- D. J. Bernstein, *Curve25519: high-speed elliptic-curve cryptography*, trang web, bản truy cập năm 2026, mục "How do I validate Curve25519 public keys?". [cr.yp.to](https://cr.yp.to/ecdh.html)
- D. J. Bernstein, T. Lange, *SafeCurves: choosing safe curves for elliptic-curve cryptography*, bản truy cập năm 2026, trang rho, twist và rigid. [safecurves.cr.yp.to](https://safecurves.cr.yp.to/)
- D. J. Bernstein, T. Lange, *Explicit-Formulas Database*, bản truy cập năm 2026, trang shortw-jacobian-3, công thức dbl-2001-b và madd-2007-bl. [hyperelliptic.org](https://hyperelliptic.org/EFD/g1p/auto-shortw-jacobian-3.html)
- I. Biehl, B. Meyer, V. Müller, *Differential Fault Attacks on Elliptic Curve Cryptosystems*, CRYPTO 2000, LNCS 1880, tr. 131-146. [doi.org](https://doi.org/10.1007/3-540-44598-6_8)
- T. Jager, J. Schwenk, J. Somorovsky, *Practical Invalid Curve Attacks on TLS-ECDH*, ESORICS 2015, LNCS 9326, tr. 407-425 [doi.org](https://doi.org/10.1007/978-3-319-24174-6_21). Số liệu trong note lấy từ slide của các tác giả, trang 17, 21, 22 và 24. [semanticscholar.org](https://pdfs.semanticscholar.org/418c/ffbc1313eab9a4650b00161bb4b8897a2569.pdf)
- P. W. Shor, *Polynomial-Time Algorithms for Prime Factorization and Discrete Logarithms on a Quantum Computer*, SIAM Journal on Computing 26(5), 1997. [arxiv.org](https://arxiv.org/abs/quant-ph/9508027)
- M. Roetteler, M. Naehrig, K. M. Svore, K. Lauter, *Quantum Resource Estimates for Computing Elliptic Curve Discrete Logarithms*, ASIACRYPT 2017, mục 1 và Bảng 2. [eprint.iacr.org](https://eprint.iacr.org/2017/598)
- OpenSSL Project, *OpenSSL 3.0.2*, 2022, mã nguồn ở tag `openssl-3.0.2`: [curve25519.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/curve25519.c), [x25519-x86_64.pl](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/asm/x25519-x86_64.pl), [ecp_oct.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_oct.c), [ec_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_lib.c), [ec_key.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_key.c), [ecdh_ossl.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecdh_ossl.c), [ec_mult.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_mult.c), [ec_curve.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ec_curve.c), [ecp_nistz256.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_nistz256.c), [ecp_nistz256_table.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/ecp_nistz256_table.c), [exchange.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/evp/exchange.c), [crypto/info.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/info.c), [ecx_exch.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/exchange/ecx_exch.c), [ecx_kmgmt.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/keymgmt/ecx_kmgmt.c), [ec.h](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/ec.h), [tlsgroups.h](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/internal/tlsgroups.h), [t1_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c), [extensions_srvr.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c), [s3_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c), [speed.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/speed.c), và man page [BN_generate_prime(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/BN_generate_prime.pod), [OPENSSL_ia32cap(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/OPENSSL_ia32cap.pod).
