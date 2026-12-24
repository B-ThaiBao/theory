# AES-GCM (Galois/Counter Mode)

> Đọc sau [aes.md](../aes/aes.md) và [aes-ctr.md](../aes-ctr/aes-ctr.md). GCM mã hóa dữ liệu bằng CTR, phần đã viết ở aes-ctr.md mục 9. Note này nói phần còn lại: hàm băm GHASH, cách tính tag, và cách bên nhận kiểm tag. GCM là chế độ của cipher suite bắt buộc trong TLS 1.3.
>
> Điều đáng ngạc nhiên nhất: mọi bảo đảm chống sửa dữ liệu của GCM dựa trên một block 16 byte, khóa băm (hash subkey) $H = E_K(0^{128})$. Chỉ cần hai message dùng chung một nonce là kẻ tấn công tính được $H$ mà không cần khóa. Lab ở mục 9 làm việc đó với hai bản mã dài một block. Nó tìm $H$ bằng một phép chia và một phép khai căn bậc hai trong $GF(2^{128})$. Sau đó nó tạo những tag mà OpenSSL chấp nhận, kể cả dưới một nonce chưa từng lặp.
>
> Số đo lấy trên Ubuntu 22.04 (kernel 6.8), OpenSSL 3.0.2, g++ 11.4, gdb 12.1, pdftotext 22.02 (poppler-utils), objdump 2.38 và readelf 2.38 (binutils), và CPU Intel Core Ultra 7 165H. OpenSSL là gói Ubuntu `libssl3` 3.0.2-0ubuntu1.30, còn link source trỏ tới tag upstream `openssl-3.0.2`. CPU này là x86-64, có AES-NI, PCLMULQDQ và AVX2, và có hai loại lõi là P-core và E-core. Các chương trình dùng thư viện [code/gcm.hpp](code/gcm.hpp), dựng trên [ctr.hpp](../aes-ctr/code/ctr.hpp) của note AES-CTR và [aes.hpp](../aes/code/aes.hpp) của note AES. Mọi chương trình lưu vào thư mục của note, cạnh `aes-gcm.md`. Chương trình include `code/gcm.hpp` theo đường dẫn tương đối. `gcm.hpp` include `../../aes-ctr/code/ctr.hpp`, và `ctr.hpp` include `../../aes/code/aes.hpp`, nên vị trí này là bắt buộc.

## 1. Ý chính cần nắm

> GCM = CTR + GHASH. Bản mã (ciphertext) là bản rõ (plaintext) mã hóa bằng CTR, bắt đầu từ counter block thứ hai. Counter block đầu là $J_0$ (với IV 12 byte, $J_0$ là IV nối `00000001`), dùng để che tag: $T = E_K(J_0) \oplus S$, với $S$ là GHASH của AAD, bản mã và độ dài của hai phần đó. GHASH tính giá trị của một đa thức tại điểm $H$ trong trường $GF(2^{128})$, và các block đầu vào là hệ số của đa thức. Cấu trúc đa thức này cho GCM tốc độ, vì mỗi block chỉ tốn một phép nhân. Nó cũng là điểm yếu chính: lặp nonce một lần là lộ $H$, và khi đó kẻ tấn công giả được tag cho message tùy ý.

- **Là gì**: một chế độ AEAD (Authenticated Encryption with Associated Data) cho block cipher có block 128 bit. McGrew và Viega thiết kế GCM, NIST chuẩn hóa nó trong SP 800-38D năm 2007. Một lần gọi nhận khóa, IV, AAD và bản rõ, rồi trả về bản mã dài bằng bản rõ cùng một tag $t$ bit.
- **Để làm gì**: mã hóa và xác thực record TLS. Mọi ứng dụng TLS 1.3 phải cài suite `TLS_AES_128_GCM_SHA256` ([RFC 8446 mục 9.1](https://www.rfc-editor.org/rfc/rfc8446#section-9.1)). TLS 1.2 có các suite GCM của [RFC 5288](https://www.rfc-editor.org/rfc/rfc5288#section-3).
- **Vì sao cần hiểu cơ chế**: bên gửi và bên nhận dùng chung một bản cài GHASH sai thì tag vẫn khớp, nên phép thử "mã hóa rồi giải mã lại" không bắt được lỗi. Ba ca thử rỗng trong bài của McGrew và Viega chỉ bắt được một trong bảy lỗi cài đặt ở mục 5.3, và một lỗi ở hàm tăng counter lọt qua cả 18 ca thử của bài. Cơ chế còn giải thích vì sao lặp nonce làm mất cả tính xác thực (mục 9), và vì sao OpenSSL nhận tag dài 1 byte (mục 7.2). Nó cũng giải thích vì sao GCM tốn hơn CTR 3.3 chu kỳ mỗi block trên P-core (mục 11).

## 2. AEAD

[RFC 5116](https://www.rfc-editor.org/rfc/rfc5116#section-2.1) định nghĩa giao diện chung cho các thuật toán AEAD. Phép mã hóa nhận bốn đầu vào, đều là chuỗi byte:

<div align="center">

| Đầu vào | Ký hiệu | Vai trò |
|:---|:---|:---|
| Khóa | $K$ | Bí mật, sinh ngẫu nhiên hay giả ngẫu nhiên |
| Nonce | $N$ | Khác nhau ở mỗi lần mã hóa với cùng một khóa |
| Bản rõ | $P$ | Được mã hóa và xác thực |
| Dữ liệu đi kèm (associated data) | $A$ | Chỉ được xác thực, không được mã hóa |

</div>

Đầu ra là bản mã $C$. Với GCM, $C$ là phần đã mã hóa nối với tag 16 byte, nên dài hơn bản rõ đúng 16 byte ([RFC 5116 mục 5.1](https://www.rfc-editor.org/rfc/rfc5116#section-5.1)). Phép giải mã nhận $K$, $N$, $A$, $C$, và trả về một trong hai kết quả: bản rõ $P$, hay ký hiệu FAIL báo đầu vào không xác thực ([mục 2.2](https://www.rfc-editor.org/rfc/rfc5116#section-2.2)).

AEAD bảo đảm hai điều. Kẻ tấn công không có khóa không đọc được $P$. Mọi sửa đổi trên $N$, $A$ hay $C$ làm phép giải mã trả về FAIL, với xác suất cao. Bảo đảm thứ hai có điều kiện. RFC 5116 mục 2.2 ghi: "The authenticated decrypt operation will, with high probability, return FAIL whenever the inputs N, P, and A were crafted by a nonce-respecting adversary that does not know the secret key". Điều kiện đó dựa trên yêu cầu ở [mục 2.1](https://www.rfc-editor.org/rfc/rfc5116#section-2.1): "Each nonce provided to distinct invocations of the Authenticated Encryption operation MUST be distinct, for any particular value of the key". Mục 9 cho thấy GCM mất gì khi bên gửi vi phạm yêu cầu này.

AAD là phần message bên nhận cần đọc trước khi giải mã, như header của record TLS. Header không cần giữ bí mật, nhưng kẻ tấn công không được sửa nó. TLS 1.3 đặt cả header 5 byte của record vào AAD (mục 12.1).

RFC 5116 mục 5.1 và 5.2 định nghĩa hai thuật toán AEAD dùng GCM. Hai thuật toán chỉ khác độ dài khóa:

<div align="center">

| Tham số | `AEAD_AES_128_GCM` | `AEAD_AES_256_GCM` |
|:---|:---|:---|
| `K_LEN`, độ dài khóa | 16 byte | 32 byte |
| `N_MIN` và `N_MAX`, độ dài nonce | 12 byte | 12 byte |
| `P_MAX`, bản rõ dài nhất | $2^{36} - 31$ byte | $2^{36} - 31$ byte |
| `A_MAX`, AAD dài nhất | $2^{61} - 1$ byte | $2^{61} - 1$ byte |
| `C_MAX`, bản mã dài nhất, kể cả tag | $2^{36} - 15$ byte | $2^{36} - 15$ byte |
| Độ dài tag | 16 byte | 16 byte |

</div>

`P_MAX` thừa 1 byte so với giới hạn của SP 800-38D (mục 10.1).

SP 800-38D dùng tên khác cho cùng các đại lượng. Nonce ở đó gọi là IV (initialization vector), còn $A$ gọi là AAD (additional authenticated data). Tag $T$ cũng đứng riêng, không nối vào bản mã. Từ mục 3, $C$ chỉ là phần đã mã hóa, dài bằng bản rõ, không gồm tag. Note này dùng tên của SP 800-38D khi nói về thuật toán bên trong GCM, và tên nonce khi nói về giao thức.

GCM ghép hai cơ chế. CTR giữ bí mật cho bản rõ. GHASH, một hàm băm có khóa (keyed hash), tạo tag trên AAD và bản mã. Phần CTR đã có ở [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 9. Mục 3 ghép hai phần lại.

## 3. Cấu trúc GCM

Thuật toán 4 (GCM-AE) ở [SP 800-38D mục 7.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=23) mã hóa trong sáu bước:

$$
\begin{aligned}
1.\;& H = E_K(0^{128}) \\
2.\;& J_0 = \mathit{IV} \,\|\, 0^{31} \,\|\, 1 \;\text{ if } \mathrm{len}(\mathit{IV}) = 96, \;\text{ else }\; J_0 = \mathrm{GHASH}_H(\mathit{IV} \,\|\, 0^{s+64} \,\|\, [\mathrm{len}(\mathit{IV})]_{64}) \\
3.\;& C = \mathrm{GCTR}_K(\mathrm{inc}_{32}(J_0), P) \\
4.\;& u = 128 \lceil \mathrm{len}(C)/128 \rceil - \mathrm{len}(C), \qquad v = 128 \lceil \mathrm{len}(A)/128 \rceil - \mathrm{len}(A) \\
5.\;& S = \mathrm{GHASH}_H(A \,\|\, 0^{v} \,\|\, C \,\|\, 0^{u} \,\|\, [\mathrm{len}(A)]_{64} \,\|\, [\mathrm{len}(C)]_{64}) \\
6.\;& T = \mathrm{MSB}_t(\mathrm{GCTR}_K(J_0, S))
\end{aligned}
$$

SP 800-38D viết $\mathrm{CIPH}_K$, note này viết $E_K$ cho AES với khóa $K$. $\mathrm{len}(X)$ là độ dài của $X$ tính theo bit. $0^{v}$ là chuỗi $v$ bit 0. $[x]_{64}$ là số $x$ viết thành 64 bit, byte cao trước (big-endian). $\mathrm{MSB}_t$ lấy $t$ bit đầu. $s$ là số bit 0 cần để IV tròn block. $\mathrm{GCTR}_K(\mathit{ICB}, X)$ ở [SP 800-38D mục 6.5](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=21) là CTR bắt đầu từ counter block $\mathit{ICB}$, với hàm tăng $\mathrm{inc}_{32}$ chỉ cộng 1 vào 32 bit cuối.

Ý nghĩa của từng bước:

- **Bước 1** tính khóa băm $H$ của GHASH. $H$ chỉ phụ thuộc khóa, nên bản cài tính nó một lần cho mỗi khóa.
- **Bước 2** dựng $J_0$, khối đếm khởi đầu (pre-counter block). Với IV 96 bit, $J_0$ là IV nối `00000001`. Mục 6.1 nói trường hợp IV dài khác.
- **Bước 3** mã hóa bản rõ bằng CTR từ $\mathrm{inc}_{32}(J_0)$, tức IV nối `00000002` khi IV dài 96 bit. [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 9 giải mã record thật của RFC 8448 chỉ bằng phần CTR này.
- **Bước 4 và 5** đệm AAD và bản mã bằng bit 0 cho tròn block, nối thêm một block độ dài, rồi băm cả chuỗi bằng GHASH (mục 5). GHASH nhận bản mã chứ không nhận bản rõ. Vì vậy bên nhận kiểm được tag trước khi giải mã (mục 7.1).
- **Bước 6**: $S$ dài đúng một block, nên $\mathrm{GCTR}_K(J_0, S)$ chỉ là $E_K(J_0) \oplus S$. Block $E_K(J_0)$ đóng vai một mặt nạ dùng một lần (one-time mask) che $S$. Mỗi IV cho một mặt nạ khác.

Hình dưới đây vẽ thuật toán với IV 96 bit, AAD 2 block và bản rõ 3 block. Phần trên là CTR. Phần dưới là chuỗi GHASH: mỗi block được XOR vào trạng thái, rồi trạng thái được nhân với $H$:

<p align="center">
  <img src="images/gcm_structure.svg" alt="Cấu trúc AES-GCM. IV nối 00000002, 00000003, 00000004 qua AES thành keystream, XOR với P1, P2, P3 thành C1, C2, C3. Chuỗi GHASH bắt đầu từ 0, lần lượt XOR A1, A2, C1, C2, C3 và block độ dài, sau mỗi lần XOR nhân với H bằng E_K của block 0. Kết quả S XOR E_K(J0) thành tag T, với J0 bằng IV nối 00000001">
</p>

Với một message, GCM gọi AES $n + 1$ lần, với $n$ là số block của bản rõ: $n$ lần cho dữ liệu và một lần cho $E_K(J_0)$. GHASH tốn $m$ phép nhân, với $m = \lceil \mathrm{len}(A)/128 \rceil + \lceil \mathrm{len}(C)/128 \rceil + 1$.

Mục 4 định nghĩa phép nhân $\bullet$ trong $GF(2^{128})$, và mục 5.1 định nghĩa GHASH bằng một chuỗi phép nhân với $H$. [SP 800-38D mục 6.4](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=20) ghi rằng chuỗi đó bằng tổng $X_1 \bullet H^{m} \oplus X_2 \bullet H^{m-1} \oplus \cdots \oplus X_m \bullet H$, với $X_1, \ldots, X_m$ là $m$ block đầu vào của GHASH ở bước 5. Mục 5.1 cho thấy vì sao. Ở đây chỉ dùng kết quả. Thay vào bước 6 thì tag đủ 128 bit là:

$$
T = E_K(J_0) \oplus X_1 H^{m} \oplus X_2 H^{m-1} \oplus \cdots \oplus X_m H
$$

Mỗi block của AAD và bản mã là một hệ số, còn $H$ là điểm tính giá trị của đa thức. Dạng này giải thích phép tấn công khi lặp nonce (mục 9) và cách bản cài nhanh gộp nhiều block (mục 11.2).

Khi bản rõ rỗng, GCM chỉ xác thực AAD. [SP 800-38D mục 3](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=10) gọi trường hợp này là GMAC: "If the GCM input is restricted to data that is not to be encrypted, the resulting specialization of GCM, called GMAC, is simply an authentication mode on the input data". Tag của GMAC là $\mathrm{MSB}_t(E_K(J_0) \oplus \mathrm{GHASH}_H(A \,\|\, 0^{v} \,\|\, [\mathrm{len}(A)]_{64} \,\|\, 0^{64}))$.

## 4. Phép nhân trong trường Galois

GHASH chỉ dùng hai phép trên block: XOR, và phép nhân $\bullet$ ở [SP 800-38D mục 6.3](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=19). Mục này nói phép nhân đó tính gì, và cài nó thế nào.

### 4.1. Block và đa thức

Một block 128 bit được xem là một đa thức bậc nhỏ hơn 128, có hệ số trong $GF(2) = \{0, 1\}$. Cộng hai đa thức là cộng từng hệ số theo modulo 2, tức là XOR hai block. Nhân hai block là nhân hai đa thức, rồi lấy phần dư khi chia cho đa thức rút gọn bậc 128:

$$
P(x) = x^{128} + x^{7} + x^{2} + x + 1
$$

[Bài của McGrew và Viega, mục 3](https://web.archive.org/web/20161222014410id_/http://csrc.nist.gov/groups/ST/toolkit//BCM/documents/proposedmodes/gcm/gcm-revised-spec.pdf#page=11) viết đa thức này là $f = 1 + \alpha + \alpha^2 + \alpha^7 + \alpha^{128}$. Khi chỉ giữ phần dư modulo $P(x)$, mọi bội của $P(x)$ coi như bằng 0, nên ta tính như thể $P(x) = 0$. Trong $GF(2)$ trừ cũng là cộng, nên $x^{128} = x^{7} + x^{2} + x + 1$. Quy tắc này hạ mọi $x^k$ với $k \ge 128$ xuống bậc nhỏ hơn.

Thứ tự bit là chỗ dễ sai nhất. [SP 800-38D mục 6.3](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=20) gọi quy ước của nó là “little endian”: block có các bit $b_0 b_1 \ldots b_{127}$ ứng với đa thức $b_0 + b_1 x + b_2 x^2 + \cdots + b_{127} x^{127}$. SP 800-38D gọi các bit là $x_0, \ldots, x_{127}$ và biến của đa thức là $u$. Note này dùng $b_i$ cho bit và $x$ cho biến. Bit $b_0$ là bit trái nhất của block, tức bit cao nhất (`0x80`) của byte 0. Vậy bit $i$ của block là bit có giá trị $2^{7 - (i \bmod 8)}$ trong byte $\lfloor i/8 \rfloor$, và là hệ số của $x^i$. Hình dưới đây vẽ quy ước đó:

<p align="center">
  <img src="images/bit_order.svg" alt="Block 16 byte. Trong byte 0, bit 0x80 là hệ số của x mũ 0, bit 0x40 của x mũ 1, tới bit 0x01 của x mũ 7. Trong byte 15, bit 0x80 là hệ số của x mũ 120, tới bit 0x01 của x mũ 127">
</p>

Đây không phải chỉ là đổi thứ tự byte. Trong mỗi byte, bit cao nhất ứng với số mũ nhỏ nhất. Gueron và Kounavis gọi đặc điểm này là phản chiếu bit (bit reflection), và nhấn mạnh: "this peculiarity is not merely the difference between Little Endian and Big Endian notations" ([Intel, mục Bit Reflection Peculiarity of GCM](https://www.intel.com/content/dam/develop/external/us/en/documents/clmul-wp-rev-2-02-2014-04-20.pdf#page=17)). Lab ở mục 4.2 cho thấy đọc sai thứ tự bit thì ra một hàm khác hẳn.

Hằng số $R = 11100001 \,\|\, 0^{120}$ của SP 800-38D là block `e1 00 … 00`. Theo quy ước trên, nó là đa thức $1 + x + x^2 + x^7$, tức $x^{128}$ sau khi rút gọn. SP 800-38D ghi: "The reduction modulus is the polynomial of degree 128 that corresponds to R || 1". Bảng dưới đây lấy từ Output ở mục 4.2:

<div align="center">

| Đa thức | Block (hex) |
|:---|:---|
| $1$ | `80000000 00000000 00000000 00000000` |
| $x$ | `40000000 00000000 00000000 00000000` |
| $x^{7}$ | `01000000 00000000 00000000 00000000` |
| $x^{8}$ | `00800000 00000000 00000000 00000000` |
| $x^{127}$ | `00000000 00000000 00000000 00000001` |
| $x^{128} = 1 + x + x^2 + x^7$, tức $R$ | `e1000000 00000000 00000000 00000000` |

</div>

### 4.2. Thuật toán nhân

Thuật toán 1 của [SP 800-38D mục 6.3](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=19) tính $X \bullet Y$. Gọi $b_0 b_1 \ldots b_{127}$ là các bit của $X$, theo thứ tự ở mục 4.1. Với $i$ chạy từ 0 tới 127:

$$
\begin{aligned}
& Z_0 = 0^{128}, \qquad V_0 = Y \\
& Z_{i+1} = Z_i \;\text{ if } b_i = 0, \qquad Z_{i+1} = Z_i \oplus V_i \;\text{ if } b_i = 1 \\
& V_{i+1} = V_i \gg 1 \;\text{ if } \mathrm{LSB}_1(V_i) = 0, \qquad V_{i+1} = (V_i \gg 1) \oplus R \;\text{ if } \mathrm{LSB}_1(V_i) = 1 \\
& X \bullet Y = Z_{128}
\end{aligned}
$$

$V_i \gg 1$ dịch block sang phải một bit, nên hệ số của $x^k$ chuyển thành hệ số của $x^{k+1}$. Đó chính là nhân với $x$. Bit rơi ra ở cuối, $\mathrm{LSB}_1(V_i)$, là hệ số của $x^{127}$, và sau khi nhân với $x$ nó thành hệ số của $x^{128}$. Thuật toán thay $x^{128}$ bằng $R$, nên $V_i = Y \bullet x^i$ ở mọi bước. Kết quả $Z_{128}$ là tổng các $Y \bullet x^i$ với $b_i = 1$, đúng bằng $X \bullet Y$.

`gcm::mul` trong [gcm.hpp dòng 63-77](code/gcm.hpp#L63-L77) viết đúng theo thuật toán này: `bit(x, i)` đọc bit $b_i$ của $X$, `shift_right` là phép dịch $\gg 1$ ([dòng 55-59](code/gcm.hpp#L55-L59)), và hằng số `r` là $R$ ([dòng 46](code/gcm.hpp#L46)).

Chương trình dưới đây in block của vài đơn thức, chạy từng bước $V_i$ của thuật toán 1, và tính vài tích có thể kiểm bằng tay. Sau đó nó cài phép nhân lần thứ hai theo cách khác hẳn để so với `gcm::mul`. Cách thứ hai đảo thứ tự bit để đọc block thành số nguyên 128 bit, với bit $k$ là hệ số của $x^k$. Nó nhân không nhớ (carry-less) theo kiểu nhân tay, tức là dùng XOR thay cho phép cộng, ra tích 255 bit, rồi rút gọn từ hệ số cao xuống. Cuối cùng chương trình thử thứ tự bit "tự nhiên": đọc block như một số big-endian, với bit cuối của byte 15 là $x^0$:

<details>
<summary>Code</summary>

```cpp
// GCM multiplication in GF(2^128): blocks as polynomials (bit i = x^i),
// Algorithm 1 step by step, products checked by hand, an independent
// schoolbook multiply, and the "natural" bit order that gives another function.
//   g++ -std=c++17 -O2 -Wall -Wextra gf_mul.cpp -o gf_mul && ./gf_mul

#include "code/gcm.hpp"

#include <cstdio>
#include <random>
#include <string>

using gcm::block;
using u128 = unsigned __int128;

// The block whose only coefficient set is x^k: bit k = bit 7 - k % 8 of byte k / 8.
block mono(int k) {
    block b{};
    b[k / 8] = static_cast<std::uint8_t>(0x80 >> (k % 8));
    return b;
}

std::string hex(const block& b) {
    std::string s;
    char buf[3];
    for (int i = 0; i < 16; ++i) {
        if (i > 0 && i % 4 == 0)
            s += ' ';
        std::snprintf(buf, sizeof buf, "%02x", b[i]);
        s += buf;
    }
    return s;
}

// The block as a polynomial: the exponents i with bit i = 1.
std::string poly(const block& b) {
    std::string s;
    for (int i = 0; i < 128; ++i)
        if (gcm::bit(b, i))
            s += (s.empty() ? "x^" : " + x^") + std::to_string(i);
    return s.empty() ? "0" : s;
}

block random_block(std::mt19937_64& g) {
    block b;
    for (auto& byte : b)
        byte = static_cast<std::uint8_t>(g());
    return b;
}

block xor_blocks(const block& a, const block& b) {
    block c;
    for (int i = 0; i < 16; ++i)
        c[i] = a[i] ^ b[i];
    return c;
}

// ---- Independent multiply in the conventional representation ----
// Integer bit k is the coefficient of x^k. No code from gcm.hpp is used.

u128 one_bit(int k) { return static_cast<u128>(1) << k; }

// GCM block -> integer: block bit i (bit 7 - i % 8 of byte i / 8) -> integer bit i.
u128 block_to_poly(const block& b) {
    u128 p = 0;
    for (int i = 0; i < 128; ++i)
        if ((b[i / 8] >> (7 - i % 8)) & 1)
            p |= one_bit(i);
    return p;
}

block poly_to_block(u128 p) {
    block b{};
    for (int i = 0; i < 128; ++i)
        if ((p >> i) & 1)
            b[i / 8] |= static_cast<std::uint8_t>(0x80 >> (i % 8));
    return b;
}

// Schoolbook carry-less product (degree <= 254, held in hi:lo), then reduce
// from x^254 down to x^128 with x^k = x^(k-128) * (x^7 + x^2 + x + 1).
u128 clmul_mod(u128 a, u128 b) {
    u128 lo = 0, hi = 0;
    for (int i = 0; i < 128; ++i)
        if ((b >> i) & 1) {
            lo ^= a << i;
            if (i > 0)
                hi ^= a >> (128 - i);
        }
    for (int k = 254; k >= 128; --k) {
        if (!((hi >> (k - 128)) & 1))
            continue;
        for (int e : {0, 1, 2, 7, 128}) {
            const int t = k - 128 + e;
            if (t >= 128)
                hi ^= one_bit(t - 128);
            else
                lo ^= one_bit(t);
        }
    }
    return lo;
}

block conventional_mul(const block& x, const block& y) {
    return poly_to_block(clmul_mod(block_to_poly(x), block_to_poly(y)));
}

// ---- The "natural" bit order ----
// The block as a big-endian 128-bit integer: LSB of byte 15 is x^0.
u128 load_be(const block& b) {
    u128 p = 0;
    for (int i = 0; i < 16; ++i)
        p = (p << 8) | b[i];
    return p;
}

block store_be(u128 p) {
    block b;
    for (int i = 15; i >= 0; --i) {
        b[i] = static_cast<std::uint8_t>(p);
        p >>= 8;
    }
    return b;
}

block natural_mul(const block& x, const block& y) {
    return store_be(clmul_mod(load_be(x), load_be(y)));
}

// Bit i of the block becomes bit 127 - i.
block reflect(const block& b) {
    block r{};
    for (int i = 0; i < 128; ++i)
        if ((b[i / 8] >> (7 - i % 8)) & 1)
            r[(127 - i) / 8] |= static_cast<std::uint8_t>(0x80 >> ((127 - i) % 8));
    return r;
}

int main() {
    std::mt19937_64 g(2007);

    std::printf("1. Elements as blocks (bit i = coefficient of x^i)\n");
    for (int k : {0, 1, 7, 8, 127})
        std::printf("  x^%-3d = %s\n", k, hex(mono(k)).c_str());

    std::printf("2. Algorithm 1: V_i = Y * x^i for Y = x^126\n");
    const block y = mono(126);
    block v = y;
    for (int i = 0; i <= 3; ++i) {
        const bool same = v == gcm::mul(mono(i), y);
        std::printf("  V_%d = %s  %-21s  == mul(x^%d, Y): %s\n", i, hex(v).c_str(),
                    poly(v).c_str(), i, same ? "yes" : "no");
        const bool carry = gcm::bit(v, 127);
        gcm::shift_right(v);
        if (carry)
            v = xor_blocks(v, gcm::r);
    }

    std::printf("3. Products\n");
    int ones = 0;
    for (int n = 0; n < 1000; ++n) {
        const block a = random_block(g);
        ones += gcm::mul(mono(0), a) == a;
    }
    std::printf("  1 * Y == Y for random Y: %d/1000\n", ones);
    const int pairs[][2] = {{1, 127}, {64, 64}, {2, 127}, {127, 127}};
    for (const auto& p : pairs) {
        const block z = gcm::mul(mono(p[0]), mono(p[1]));
        std::printf("  x^%d * x^%d = %s = %s\n", p[0], p[1], hex(z).c_str(), poly(z).c_str());
    }

    std::printf("4. Independent schoolbook multiply and field laws\n");
    int equal = 0;
    for (int n = 0; n < 100000; ++n) {
        const block a = random_block(g), b = random_block(g);
        equal += conventional_mul(a, b) == gcm::mul(a, b);
    }
    std::printf("  schoolbook == gcm::mul: %d/100000 random pairs\n", equal);
    int comm = 0, assoc = 0, distr = 0;
    for (int n = 0; n < 10000; ++n) {
        const block a = random_block(g), b = random_block(g), c = random_block(g);
        comm += gcm::mul(a, b) == gcm::mul(b, a);
        assoc += gcm::mul(gcm::mul(a, b), c) == gcm::mul(a, gcm::mul(b, c));
        distr += gcm::mul(a, xor_blocks(b, c)) == xor_blocks(gcm::mul(a, b), gcm::mul(a, c));
    }
    std::printf("  a*b == b*a: %d/10000, (a*b)*c == a*(b*c): %d/10000, "
                "a*(b^c) == a*b ^ a*c: %d/10000\n", comm, assoc, distr);

    std::printf("5. Natural bit order (big-endian integer, LSB of byte 15 = x^0)\n");
    const block gx = mono(1), gx127 = mono(127);
    std::printf("  a = %s  (GCM x,     natural x^126)\n", hex(gx).c_str());
    std::printf("  b = %s  (GCM x^127, natural x^0)\n", hex(gx127).c_str());
    std::printf("  natural  a*b = %s  (x^126 * x^0 = x^126)\n",
                hex(natural_mul(gx, gx127)).c_str());
    std::printf("  gcm::mul a*b = %s  (x * x^127 = x^128 reduced)\n",
                hex(gcm::mul(gx, gx127)).c_str());
    int agree = 0, reflected = 0;
    for (int n = 0; n < 100000; ++n) {
        const block a = random_block(g), b = random_block(g);
        agree += natural_mul(a, b) == gcm::mul(a, b);
        reflected += reflect(natural_mul(reflect(a), reflect(b))) == gcm::mul(a, b);
    }
    std::printf("  natural == gcm::mul: %d/100000 random pairs\n", agree);
    std::printf("  reflect(natural(reflect(a), reflect(b))) == gcm::mul(a, b): %d/100000\n",
                reflected);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra gf_mul.cpp -o gf_mul && ./gf_mul
# -> 1. Elements as blocks (bit i = coefficient of x^i)
# ->   x^0   = 80000000 00000000 00000000 00000000
# ->   x^1   = 40000000 00000000 00000000 00000000
# ->   x^7   = 01000000 00000000 00000000 00000000
# ->   x^8   = 00800000 00000000 00000000 00000000
# ->   x^127 = 00000000 00000000 00000000 00000001
# -> 2. Algorithm 1: V_i = Y * x^i for Y = x^126
# ->   V_0 = 00000000 00000000 00000000 00000002  x^126                  == mul(x^0, Y): yes
# ->   V_1 = 00000000 00000000 00000000 00000001  x^127                  == mul(x^1, Y): yes
# ->   V_2 = e1000000 00000000 00000000 00000000  x^0 + x^1 + x^2 + x^7  == mul(x^2, Y): yes
# ->   V_3 = 70800000 00000000 00000000 00000000  x^1 + x^2 + x^3 + x^8  == mul(x^3, Y): yes
# -> 3. Products
# ->   1 * Y == Y for random Y: 1000/1000
# ->   x^1 * x^127 = e1000000 00000000 00000000 00000000 = x^0 + x^1 + x^2 + x^7
# ->   x^64 * x^64 = e1000000 00000000 00000000 00000000 = x^0 + x^1 + x^2 + x^7
# ->   x^2 * x^127 = 70800000 00000000 00000000 00000000 = x^1 + x^2 + x^3 + x^8
# ->   x^127 * x^127 = e6080000 00000000 00000000 00000003 = x^0 + x^1 + x^2 + x^5 + x^6 + x^12 + x^126 + x^127
# -> 4. Independent schoolbook multiply and field laws
# ->   schoolbook == gcm::mul: 100000/100000 random pairs
# ->   a*b == b*a: 10000/10000, (a*b)*c == a*(b*c): 10000/10000, a*(b^c) == a*b ^ a*c: 10000/10000
# -> 5. Natural bit order (big-endian integer, LSB of byte 15 = x^0)
# ->   a = 40000000 00000000 00000000 00000000  (GCM x,     natural x^126)
# ->   b = 00000000 00000000 00000000 00000001  (GCM x^127, natural x^0)
# ->   natural  a*b = 40000000 00000000 00000000 00000000  (x^126 * x^0 = x^126)
# ->   gcm::mul a*b = e1000000 00000000 00000000 00000000  (x * x^127 = x^128 reduced)
# ->   natural == gcm::mul: 0/100000 random pairs
# ->   reflect(natural(reflect(a), reflect(b))) == gcm::mul(a, b): 100000/100000
```

</details>

- **Đơn thức**: $1$ là `80 00 …`, $x$ là `40 00 …`, $x^8$ là bit cao nhất của byte 1, và $x^{127}$ là bit thấp nhất của byte 15.
- **Các bước $V_i$** với $Y = x^{126}$: $V_0$ là `… 02` và $V_1$ là `… 01`. Ở bước sau, bit thấp nhất của $V_1$ bằng 1 nên rơi ra, phép dịch cho block 0, rồi XOR với $R$ cho `e1 00 …`. Đó là $x^{128}$ sau khi rút gọn. $V_3 = R \gg 1$ là `70 80 …`, tức $x + x^2 + x^3 + x^8 = x^{129}$. Bit rơi ra lần này bằng 0, nên không XOR $R$.
- **Các tích**: $x \bullet x^{127} = x^{128} = R$, và $x^{64} \bullet x^{64}$ cũng vậy. $x^2 \bullet x^{127} = x \cdot x^{128} = x + x^2 + x^3 + x^8$. Với $x^{127} \bullet x^{127} = x^{254} = x^{126} \cdot x^{128}$, khai triển cho $x^{126} + x^{127} + x^{128} + x^{133}$. Thay $x^{128} = 1 + x + x^2 + x^7$ và $x^{133} = x^5 \cdot x^{128} = x^5 + x^6 + x^7 + x^{12}$, hai số hạng $x^7$ triệt nhau. Kết quả là $1 + x + x^2 + x^5 + x^6 + x^{12} + x^{126} + x^{127}$. Byte 0 là `80` + `40` + `20` + `04` + `02` = `e6`, byte 1 là `08` ($x^{12}$), byte 15 là `03`.
- **Cài độc lập**: cách nhân thứ hai trùng `gcm::mul` trên 100000/100000 cặp ngẫu nhiên. Tính giao hoán, kết hợp và phân phối với XOR đúng trên 10000/10000 bộ ba.
- **Thứ tự bit tự nhiên** cho một hàm khác: chỉ 0/100000 cặp ngẫu nhiên cho cùng tích. Block `40 00 …` được đọc thành $x^{126}$, block `… 01` thành $1$, nên tích là $x^{126}$, tức lại là `40 00 …`. GCM cho `e1 00 …`. Dòng cuối cho thấy hai hàm chỉ khác nhau ở phép phản chiếu: đảo cả 128 bit của hai đầu vào, nhân theo thứ tự tự nhiên, rồi đảo kết quả, thì trùng `gcm::mul` trên 100000/100000 cặp. Trường vẫn là $GF(2^{128})$ với cùng $P(x)$, chỉ có bit của mỗi block bị đảo. Các bản cài dùng lệnh PCLMULQDQ tận dụng điều này (mục 11.2).

## 5. GHASH

### 5.1. Định nghĩa

Thuật toán 2 của [SP 800-38D mục 6.4](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=20) định nghĩa $\mathrm{GHASH}_H(X)$, với $X$ gồm $m$ block $X_1, \ldots, X_m$:

$$
Y_0 = 0^{128}, \qquad Y_i = (Y_{i-1} \oplus X_i) \bullet H \quad (i = 1, \ldots, m), \qquad \mathrm{GHASH}_H(X) = Y_m
$$

Đây là quy tắc Horner cho đa thức $X_1 H^{m} \oplus \cdots \oplus X_m H$ ở mục 3: mỗi block tốn một phép nhân, và trạng thái giữa hai block chỉ là một block $Y_i$. Vì $Y_i$ phụ thuộc $Y_{i-1}$, các phép nhân xếp thành một chuỗi nối tiếp. Mục 11.2 cho thấy chuỗi này quyết định tốc độ.

GHASH chỉ nhận số nguyên block. Bước 5 của thuật toán 4 dựng chuỗi đầu vào theo ba phần:

- AAD, đệm bit 0 cho tròn block,
- bản mã, đệm bit 0 cho tròn block,
- một block độ dài $[\mathrm{len}(A)]_{64} \,\|\, [\mathrm{len}(C)]_{64}$, độ dài tính theo bit.

AAD và bản mã được đệm riêng, nên ranh giới giữa hai phần luôn nằm ở ranh giới block. Block độ dài làm hai việc:

- Nó phân biệt hai đầu vào chỉ khác nhau ở các byte 0 cuối. AAD `61 62` và AAD `61 62 00` cùng được đệm thành block `61 62 00 … 00`. Chỉ block độ dài, ghi 16 bit hay 24 bit, làm hai $S$ khác nhau.
- Nó ghi chỗ AAD kết thúc. Không có nó, AAD 16 byte với bản mã rỗng cho cùng chuỗi đầu vào GHASH với AAD rỗng và bản mã là chính 16 byte đó. Kẻ tấn công khi đó đổi được message này thành message kia mà tag vẫn đúng, tức chuyển dữ liệu giữa phần chỉ được xác thực và phần được mã hóa.

Phần 6 của lab ở mục 5.2 chạy cả hai ví dụ.

Trong [gcm.hpp](code/gcm.hpp#L91-L116), `struct ghash` giữ $Y_i$ trong biến `y`. `block_in` làm một bước $Y_i = (Y_{i-1} \oplus X_i) \bullet H$, còn `update` cắt dữ liệu thành block và đệm block cuối. `update` đệm sau mỗi lần gọi, nên mỗi lần gọi phải nhận cả AAD hay cả bản mã. Bản cài nhận dữ liệu từng đoạn, như EVP, phải giữ thêm phần block chưa đủ 16 byte giữa các lần gọi (mục 7.2). `s_value` ([dòng 145-152](code/gcm.hpp#L145-L152)) dựng $S$ đúng như bước 5.

Ca thử ở mục 5.2 dùng ký hiệu của bài McGrew và Viega, khác SP 800-38D:

<div align="center">

| Đại lượng | SP 800-38D | McGrew và Viega |
|:---|:---|:---|
| Trạng thái GHASH sau block thứ $i$ | $Y_i$ | $X_i$ |
| Khối đếm khởi đầu | $J_0$ | $Y_0$ |
| Counter block của block dữ liệu thứ $i$ | $CB_i$ trong GCTR | $Y_i$ |
| Trạng thái GHASH khi băm IV dài khác 96 bit | không đặt tên | $N_i$ |
| Kết quả GHASH trên AAD và bản mã | $S$ | $\mathrm{GHASH}(H, A, C)$ |

</div>

### 5.2. Ca thử của McGrew và Viega

Phụ lục B của [bài McGrew và Viega](https://web.archive.org/web/20161222014410id_/http://csrc.nist.gov/groups/ST/toolkit//BCM/documents/proposedmodes/gcm/gcm-revised-spec.pdf#page=30) có 18 ca thử, 6 ca cho mỗi độ dài khóa. Mỗi ca in đầu vào $K$, $P$, $A$, IV, và mọi giá trị trung gian: $H$, $Y_0$, $E(K, Y_0)$, các counter block và block keystream, các trạng thái $X_i$, block độ dài, $\mathrm{GHASH}(H, A, C)$, rồi $C$ và $T$. NIST không còn phục vụ file này ở địa chỉ cũ. Link ở trên trỏ tới bản lưu của địa chỉ đó trên Wayback Machine. Lệnh trong Output tải từ csrc.nist.rip, một bản lưu khác của trang CSRC cũ.

Chương trình dưới đây đọc 18 ca thử từ văn bản do `pdftotext -layout` sinh ra. Nó tính lại mọi giá trị trung gian bằng gcm.hpp, và so từng giá trị với giá trị in trong bài. Nó in chi tiết ca 4 (AAD 20 byte, bản rõ 60 byte) và ca 6 (IV 60 byte). Phần 4 chạy bảy biến thể sai trên cả 18 ca. Phần 5 dựng một IV làm counter quấn ngay trong message, rồi so với OpenSSL. Phần 6 thử hai việc của block độ dài ở mục 5.1:

<details>
<summary>Code</summary>

```cpp
// Recomputes every value of the 18 AES-GCM test cases of McGrew and Viega,
// "The Galois/Counter Mode of Operation (GCM)", Appendix B, with gcm.hpp,
// traces GHASH for cases 4 and 6, and runs seven bugs over the 18 cases to
// see which cases would catch them. Then it builds a 16-byte IV whose J0 ends
// in ffffffff, where inc128 (bug g) differs from inc32 and from OpenSSL, and
// shows the two jobs of the length block: where A ends, and trailing zeros.
//   g++ -std=c++17 -O2 -Wall -Wextra ghash_trace.cpp -o ghash_trace -lcrypto && ./ghash_trace

#include "code/gcm.hpp"

#include <openssl/evp.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <regex>
#include <string>
#include <vector>

using block = gcm::block;
using bytes = std::vector<std::uint8_t>;

bytes unhex(const std::string& s) {
    bytes b;
    for (std::size_t i = 0; i + 1 < s.size(); i += 2)
        b.push_back(static_cast<std::uint8_t>(std::stoi(s.substr(i, 2), nullptr, 16)));
    return b;
}

std::string hex(const std::uint8_t* p, std::size_t n) {
    static const char d[] = "0123456789abcdef";
    std::string s;
    for (std::size_t i = 0; i < n; ++i) {
        s += d[p[i] >> 4];
        s += d[p[i] & 15];
    }
    return s;
}

std::string hex(const block& b) { return hex(b.data(), 16); }

// One test case: label -> hex value, continuation lines appended.
struct test_case {
    int number = 0;
    std::map<std::string, std::string> v;
    bool has(const std::string& l) const { return v.count(l) != 0; }
    // Cases without associated data print no A line at all.
    bytes get(const std::string& l) const {
        if (l == "A" && !has(l))
            return {};
        return unhex(v.at(l));
    }
};

// A case is the block of lines from "Variable Value" to the first blank line,
// so the page number and the GCM header after it are never read.
std::vector<test_case> parse(const char* path) {
    std::ifstream in(path);
    const std::regex header(R"(^\s*Variable\s+Value\s*$)");
    const std::regex case_label(R"(^Test Case (\d+)(.*)$)");
    const std::regex hex_only(R"(^\s*([0-9a-f]+)\s*$)");
    const std::regex labelled(R"(^\s*(\S.*?)\s+([0-9a-f]+)\s*$)");
    const std::regex label_only(R"(^\s*(\S.*?)\s*$)");
    std::vector<test_case> cases;
    std::string line, last;
    bool inside = false;
    while (std::getline(in, line)) {
        std::smatch m;
        if (std::regex_match(line, header)) {
            cases.emplace_back();
            inside = true;
            continue;
        }
        if (!inside)
            continue;
        if (std::regex_match(line, m, case_label)) {
            cases.back().number = std::stoi(m[1]);
            line = m[2];
            if (line.find_first_not_of(" \t") == std::string::npos)
                continue;
        }
        if (line.find_first_not_of(" \t\f") == std::string::npos) {
            if (!cases.back().v.empty())
                inside = false;
            continue;
        }
        if (std::regex_match(line, m, hex_only)) {
            cases.back().v[last] += m[1];
        } else if (std::regex_match(line, m, labelled)) {
            last = m[1];
            cases.back().v[last] = m[2];
        } else if (std::regex_match(line, m, label_only)) {
            last = m[1];
            cases.back().v[last] = "";
        }
    }
    return cases;
}

// Counts compared values for one case; remembers which labels were used.
struct checker {
    const test_case& tc;
    std::map<std::string, bool> used;
    int compared = 0, equal = 0;
    bool eq(const std::string& label, const std::uint8_t* p, std::size_t n) {
        if (!tc.has(label))
            return false;
        used[label] = true;
        ++compared;
        const bool ok = tc.v.at(label) == hex(p, n);
        equal += ok;
        return ok;
    }
    bool eq(const std::string& label, const block& b) { return eq(label, b.data(), 16); }
};

const char* ok(bool b) { return b ? "ok" : "DIFF"; }

int count_labels(const test_case& tc, char first) {
    int n = 0;
    for (const auto& [l, val] : tc.v)
        if (l.size() >= 2 && l[0] == first && l[1] >= '1' && l[1] <= '9' &&
            l.find('(') == std::string::npos)
            ++n;
    return n;
}

// "a/b": a values equal to the paper, b the larger of the two counts.
std::string ratio(int equal, int ours, int paper) {
    return std::to_string(equal) + "/" + std::to_string(ours > paper ? ours : paper);
}

// The GHASH states after each block of A and C (the paper's X_i); s gets the
// state after the length block, GHASH(H, A, C).
std::vector<block> states(const block& h, const bytes& a, const bytes& c, block& s) {
    std::vector<block> st;
    gcm::ghash g(h);
    g.on_block = [&](const block&, const block& y) { st.push_back(y); };
    g.update(a.data(), a.size());
    g.update(c.data(), c.size());
    g.block_in(gcm::lengths(a.size(), c.size()));
    s = st.back();
    st.pop_back();
    return st;
}

void part1(const std::vector<test_case>& cases, int& total_compared, int& total_equal,
           int& total_labels, int& total_inputs) {
    std::printf("Part 1: every value of Appendix B recomputed with gcm.hpp\n");
    for (std::size_t idx = 0; idx < cases.size(); ++idx) {
        const test_case& tc = cases[idx];
        checker ck{tc, {}};
        for (const char* in : {"K", "P", "A", "IV"})
            ck.used[in] = true;
        const bytes K = tc.get("K"), P = tc.get("P"), A = tc.get("A"), IV = tc.get("IV");
        const aes k(K.data(), K.size());
        std::string line;
        char head[96];
        std::snprintf(head, sizeof head, "case %2d AES-%zu P %2zu A %2zu IV %2zu:", tc.number,
                      K.size() * 8, P.size(), A.size(), IV.size());
        line = head;
        if (tc.number != static_cast<int>(idx) + 1)
            line += " LABEL OUT OF ORDER";

        const block h = gcm::hash_subkey(k);
        line += std::string(" H ") + ok(ck.eq("H", h));
        if (IV.size() != 12) {
            std::vector<block> n;
            gcm::ghash g(h);
            g.on_block = [&](const block&, const block& y) { n.push_back(y); };
            g.update(IV.data(), IV.size());
            int e = 0;
            for (std::size_t i = 0; i < n.size(); ++i)
                e += ck.eq("N" + std::to_string(i + 1), n[i]);
            line += ", N_i " + ratio(e, static_cast<int>(n.size()), count_labels(tc, 'N'));
            line += std::string(", len(IV) ") +
                    ok(ck.eq("len({})||len(IV )", gcm::lengths(0, IV.size())));
        }
        const block y0 = gcm::j0(h, IV.data(), IV.size());
        const block ey0 = k.encrypt(y0);
        line += std::string(", Y0 ") + ok(ck.eq("Y0", y0));
        line += std::string(", E(K,Y0) ") + ok(ck.eq("E(K, Y0 )", ey0));

        block y = y0;
        int ny = 0, ey = 0, eey = 0;
        for (std::size_t off = 0; off < P.size(); off += 16) {
            ++ny;
            ctr::inc32(y);
            ey += ck.eq("Y" + std::to_string(ny), y);
            eey += ck.eq("E(K, Y" + std::to_string(ny) + " )", k.encrypt(y));
        }
        line += ", Y_i " + ratio(ey, ny, count_labels(tc, 'Y'));
        int paper_ey = 0;
        for (const auto& [l, val] : tc.v)
            paper_ey += l.rfind("E(K, Y", 0) == 0 && l != "E(K, Y0 )";
        line += ", E(K,Y_i) " + ratio(eey, ny, paper_ey);

        bytes C(P.size());
        block icb = y0;
        ctr::inc32(icb);
        gcm::gctr(k, icb, P.data(), C.data(), P.size());
        block s{};
        const std::vector<block> x = states(h, A, C, s);
        int ex = 0;
        for (std::size_t i = 0; i < x.size(); ++i)
            ex += ck.eq("X" + std::to_string(i + 1), x[i]);
        line += ", X_i " + ratio(ex, static_cast<int>(x.size()), count_labels(tc, 'X'));
        line += std::string(", len ") +
                ok(ck.eq("len(A)||len(C)", gcm::lengths(A.size(), C.size())));
        line += std::string(", GHASH ") + ok(ck.eq("GHASH(H, A, C)", s));
        line += std::string(", C ") + ok(ck.eq("C", C.data(), C.size()));
        block t{};
        for (int i = 0; i < 16; ++i)
            t[i] = ey0[i] ^ s[i];
        line += std::string(", T ") + ok(ck.eq("T", t));

        bytes c2(P.size()), p2(P.size());
        std::uint8_t tag[16];
        gcm::encrypt(k, IV.data(), IV.size(), A.data(), A.size(), P.data(), P.size(), c2.data(),
                     tag);
        const bytes paper_c = tc.get("C"), paper_t = tc.get("T");
        const bool enc_ok = c2 == paper_c && hex(tag, 16) == tc.v.at("T");
        const bool dec_ok = gcm::decrypt(k, IV.data(), IV.size(), A.data(), A.size(),
                                         paper_c.data(), paper_c.size(), paper_t.data(), 16,
                                         p2.data()) &&
                            p2 == P;
        line += std::string(", encrypt/decrypt ") + ok(enc_ok && dec_ok);
        for (const auto& [l, val] : tc.v)
            if (!ck.used.count(l))
                line += " [not compared: " + l + "]";
        std::printf("%s\n", line.c_str());
        total_compared += ck.compared;
        total_equal += ck.equal;
        total_labels += static_cast<int>(tc.v.size());
        total_inputs += 3 + tc.has("A");
    }
}

std::string pad_desc(const char* what, std::size_t n) {
    if (n == 16)
        return std::string("16 ") + what;
    return std::to_string(n) + " " + what + " + " + std::to_string(16 - n) + " zero";
}

void part2(const test_case& tc) {
    const bytes K = tc.get("K"), A = tc.get("A"), C = tc.get("C");
    const aes k(K.data(), K.size());
    const block h = gcm::hash_subkey(k);
    std::printf("\nPart 2: case %d, GHASH input block -> state after it (paper X_i = state)\n",
                tc.number);
    std::vector<std::string> names, descs;
    for (std::size_t off = 0; off < A.size(); off += 16) {
        names.push_back("A" + std::to_string(off / 16 + 1));
        descs.push_back(pad_desc("A", std::min<std::size_t>(16, A.size() - off)));
    }
    for (std::size_t off = 0; off < C.size(); off += 16) {
        names.push_back("C" + std::to_string(off / 16 + 1));
        descs.push_back(pad_desc("C", std::min<std::size_t>(16, C.size() - off)));
    }
    names.push_back("L ");
    descs.push_back("len(A)||len(C)");
    std::size_t i = 0;
    gcm::ghash g(h);
    g.on_block = [&](const block& x, const block& y) {
        const bool last = i + 1 == names.size();
        const std::string label = last ? "GHASH(H, A, C)" : "X" + std::to_string(i + 1);
        std::printf("  %s %s %-14s -> %-5s %s %s\n", names[i].c_str(), hex(x).c_str(),
                    descs[i].c_str(), last ? "GHASH" : label.c_str(), hex(y).c_str(),
                    tc.v.at(label) == hex(y) ? "= paper" : "!= paper");
        ++i;
    };
    g.update(A.data(), A.size());
    g.update(C.data(), C.size());
    const block l = gcm::lengths(A.size(), C.size());
    g.block_in(l);
    std::printf("  len(A)||len(C) = %s | %s = %zu bits (%zu bytes) | %zu bits (%zu bytes)\n",
                hex(l.data(), 8).c_str(), hex(l.data() + 8, 8).c_str(), A.size() * 8, A.size(),
                C.size() * 8, C.size());
}

void part3(const test_case& tc) {
    const bytes K = tc.get("K"), IV = tc.get("IV");
    const aes k(K.data(), K.size());
    const block h = gcm::hash_subkey(k);
    const std::size_t blocks = (IV.size() + 15) / 16;
    std::printf("\nPart 3: case %d, %zu-byte IV: Y0 = GHASH(IV || 0^%zu || 0^64 || [%zu]_64)\n",
                tc.number, IV.size(), blocks * 128 - IV.size() * 8, IV.size() * 8);
    std::size_t i = 0;
    gcm::ghash g(h);
    g.on_block = [&](const block& x, const block& y) {
        const bool last = i == blocks;
        const std::string label = last ? "Y0" : "N" + std::to_string(i + 1);
        const std::string name = last ? "L " : "I" + std::to_string(i + 1);
        const std::string desc =
            last ? "0^64||[" + std::to_string(IV.size() * 8) + "]_64" : pad_desc("IV", std::min<std::size_t>(16, IV.size() - i * 16));
        std::printf("  %s %s %-14s -> %-2s %s %s\n", name.c_str(), hex(x).c_str(), desc.c_str(),
                    label.c_str(), hex(y).c_str(),
                    tc.v.at(label) == hex(y) ? "= paper" : "!= paper");
        ++i;
    };
    g.update(IV.data(), IV.size());
    g.block_in(gcm::lengths(0, IV.size()));
}

// ---- Part 4: buggy GHASH variants ----

using u128 = unsigned __int128;

u128 to_int(const block& b) {
    u128 v = 0;
    for (int i = 0; i < 16; ++i)
        v = (v << 8) | b[i];
    return v;
}

block from_int(u128 v) {
    block b{};
    for (int i = 15; i >= 0; --i, v >>= 8)
        b[i] = static_cast<std::uint8_t>(v);
    return b;
}

// Bug a: the block read as a big-endian integer, integer bit j = x^j,
// product modulo x^128 + x^7 + x^2 + x + 1 (x^128 = 0x87).
block mul_natural(const block& x, const block& y) {
    const u128 a = to_int(x), b = to_int(y);
    u128 z = 0;
    for (int i = 127; i >= 0; --i) {
        const bool top = (z >> 127) & 1;
        z <<= 1;
        if (top)
            z ^= 0x87;
        if ((b >> i) & 1)
            z ^= a;
    }
    return from_int(z);
}

struct bug {
    const char* name;
    bool natural_mul, no_len, len_bytes, no_pad, swap_len, iv12_ghash, inc128_ctr;
};

// GHASH over the parts, each padded to a block (or concatenated and padded
// once when no_pad), then the length block [l1]_64 || [l2]_64.
block ghash_v(const bug& b, const block& h, const std::vector<bytes>& parts, std::uint64_t l1,
              std::uint64_t l2) {
    std::vector<bytes> in = parts;
    if (b.no_pad) {
        bytes all;
        for (const bytes& p : parts)
            all.insert(all.end(), p.begin(), p.end());
        in = {all};
    }
    std::vector<block> xs;
    for (const bytes& p : in)
        for (std::size_t off = 0; off < p.size(); off += 16) {
            block x{};
            for (std::size_t j = 0; j < 16 && off + j < p.size(); ++j)
                x[j] = p[off + j];
            xs.push_back(x);
        }
    if (!b.no_len) {
        const std::uint64_t unit = b.len_bytes ? 1 : 8;
        std::uint64_t first = l1 * unit, second = l2 * unit;
        if (b.swap_len)
            std::swap(first, second);
        block l{};
        for (int i = 0; i < 8; ++i) {
            l[7 - i] = static_cast<std::uint8_t>(first >> (8 * i));
            l[15 - i] = static_cast<std::uint8_t>(second >> (8 * i));
        }
        xs.push_back(l);
    }
    block y{};
    for (const block& x : xs) {
        for (int j = 0; j < 16; ++j)
            y[j] ^= x[j];
        y = b.natural_mul ? mul_natural(y, h) : gcm::mul(y, h);
    }
    return y;
}

// What a buggy implementation sends: its own J0, its own C, its own S; C is
// written to c, the tag is returned.
bytes buggy_seal(const bug& b, const bytes& K, const bytes& IV, const bytes& A, const bytes& P,
                 bytes& C) {
    const aes k(K.data(), K.size());
    const block h = gcm::hash_subkey(k);
    block j{};
    if (IV.size() == 12 && !b.iv12_ghash) {
        for (int i = 0; i < 12; ++i)
            j[i] = IV[i];
        j[15] = 1;
    } else {
        j = ghash_v(b, h, {IV}, 0, IV.size());
    }
    const ctr::next_fn next = b.inc128_ctr ? ctr::inc128 : ctr::inc32;
    C.assign(P.size(), 0);
    block icb = j;
    next(icb);
    ctr::xor_stream(k, icb, P.data(), C.data(), P.size(), next);
    const block s = ghash_v(b, h, {A, C}, A.size(), C.size());
    const block e = k.encrypt(j);
    bytes t(16);
    for (int i = 0; i < 16; ++i)
        t[i] = e[i] ^ s[i];
    return t;
}

bytes buggy_tag(const bug& b, const test_case& tc) {
    bytes C;
    return buggy_seal(b, tc.get("K"), tc.get("IV"), tc.get("A"), tc.get("P"), C);
}

const bug no_bug = {"   no bug (same code, flags off)", false, false, false, false, false, false,
                    false};
const bug bug_b = {"b. length block omitted        ", false, true, false, false, false, false,
                   false};
const bug bug_e = {"e. [len(C)]_64 || [len(A)]_64  ", false, false, false, false, true, false,
                   false};
const bug bug_g = {"g. inc128 instead of inc32     ", false, false, false, false, false, false,
                   true};

void part4(const std::vector<test_case>& cases) {
    const bug bugs[] = {
        no_bug,
        {"a. natural bit order multiply  ", true, false, false, false, false, false, false},
        bug_b,
        {"c. lengths in bytes, not bits  ", false, false, true, false, false, false, false},
        {"d. no zero padding between A, C", false, false, false, true, false, false, false},
        bug_e,
        {"f. 12-byte IV through GHASH    ", false, false, false, false, false, true, false},
        bug_g,
    };
    std::printf("\nPart 4: buggy GHASH variants, cases whose T is still the paper's T\n");
    for (const bug& b : bugs) {
        int n = 0;
        std::string which;
        for (const test_case& tc : cases)
            if (buggy_tag(b, tc) == tc.get("T")) {
                ++n;
                which += " " + std::to_string(tc.number);
            }
        std::printf("  %s %2d/%zu right T%s%s%s\n", b.name, n, cases.size(),
                    n && n < static_cast<int>(cases.size()) ? " (cases" : "",
                    n < static_cast<int>(cases.size()) ? which.c_str() : "",
                    n && n < static_cast<int>(cases.size()) ? ")" : "");
    }
}

// ---- Part 5: a 16-byte IV whose J0 ends in ffffffff ----

// The field's 1 is the polynomial 1: bit 0 set, byte 0 = 0x80.
block field_one() { return block{0x80}; }

// H^-1 = H^(2^128 - 2): the exponent is 127 one bits then a zero bit.
block inverse(const block& h) {
    block r = field_one();
    for (int i = 127; i >= 0; --i) {
        r = gcm::mul(r, r);
        if (i > 0)
            r = gcm::mul(r, h);
    }
    return r;
}

block xor_block(block x, const block& y) {
    for (int i = 0; i < 16; ++i)
        x[i] ^= y[i];
    return x;
}

void openssl_seal(const bytes& K, const bytes& IV, const bytes& A, const bytes& P, bytes& C,
                  bytes& T) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    int n = 0;
    C.assign(P.size(), 0);
    T.assign(16, 0);
    EVP_EncryptInit_ex(ctx, EVP_aes_128_gcm(), nullptr, nullptr, nullptr);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, static_cast<int>(IV.size()), nullptr);
    EVP_EncryptInit_ex(ctx, nullptr, nullptr, K.data(), IV.data());
    EVP_EncryptUpdate(ctx, nullptr, &n, A.data(), static_cast<int>(A.size()));
    EVP_EncryptUpdate(ctx, C.data(), &n, P.data(), static_cast<int>(P.size()));
    EVP_EncryptFinal_ex(ctx, C.data() + n, &n);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, 16, T.data());
    EVP_CIPHER_CTX_free(ctx);
}

std::string same(const bytes& x, const bytes& y) { return x == y ? "same" : "differs"; }

void part5(const test_case& tc) {
    const bytes K = tc.get("K"), A = tc.get("A"), P = tc.get("P");
    const aes k(K.data(), K.size());
    const block h = gcm::hash_subkey(k);
    const block h_inv = inverse(h);
    const block target = {0xca, 0xfe, 0xba, 0xbe, 0xfa, 0xce, 0xdb, 0xad,
                          0xde, 0xca, 0xf8, 0x88, 0xff, 0xff, 0xff, 0xff};
    const block l = gcm::lengths(0, 16);
    const block iv_block = gcm::mul(xor_block(gcm::mul(target, h_inv), l), h_inv);
    const bytes IV(iv_block.begin(), iv_block.end());
    const block j = gcm::j0(h, IV.data(), IV.size());
    std::printf("\nPart 5: case %d K, A, P with a 16-byte IV chosen so that J0 ends in ffffffff\n",
                tc.number);
    std::printf("  H^-1 = H^(2^128 - 2)          = %s, H * H^-1 = %s\n", hex(h_inv).c_str(),
                hex(gcm::mul(h, h_inv)).c_str());
    std::printf("  target J0                     = %s, L = 0^64 || [128]_64 = %s\n",
                hex(target).c_str(), hex(l).c_str());
    std::printf("  IV = ((J0 * H^-1) ^ L) * H^-1 = %s\n", hex(iv_block).c_str());
    std::printf("  gcm::j0(H, IV, 16)            = %s %s\n", hex(j).c_str(),
                j == target ? "= target" : "!= target");
    for (const bool wide : {false, true}) {
        const ctr::next_fn next = wide ? ctr::inc128 : ctr::inc32;
        block y1 = j;
        next(y1);
        block y2 = y1;
        next(y2);
        std::printf("  %-6s Y1 %s  Y2 %s\n", wide ? "inc128" : "inc32", hex(y1).c_str(),
                    hex(y2).c_str());
    }
    bytes c_ossl, t_ossl, c_ref(P.size()), t_ref(16), c_g;
    openssl_seal(K, IV, A, P, c_ossl, t_ossl);
    gcm::encrypt(k, IV.data(), IV.size(), A.data(), A.size(), P.data(), P.size(), c_ref.data(),
                 t_ref.data());
    const bytes t_g = buggy_seal(bug_g, K, IV, A, P, c_g);
    std::printf("  OpenSSL, IV length 16  T %s\n", hex(t_ossl.data(), 16).c_str());
    std::printf("  gcm::encrypt           T %s  vs OpenSSL: C %s, T %s\n",
                hex(t_ref.data(), 16).c_str(), same(c_ref, c_ossl).c_str(),
                same(t_ref, t_ossl).c_str());
    std::printf("  bug g                  T %s  vs OpenSSL: C %s, T %s\n",
                hex(t_g.data(), 16).c_str(), same(c_g, c_ossl).c_str(),
                same(t_g, t_ossl).c_str());
}

// ---- Part 6: the two jobs of the length block ----

std::string eq_word(const block& x, const block& y) { return x == y ? "equal" : "differ"; }

void part6(const test_case& tc) {
    const bytes K = tc.get("K"), A = tc.get("A");
    const aes k(K.data(), K.size());
    const block h = gcm::hash_subkey(k);
    const bytes x(A.begin(), A.begin() + 16), none, ab = {0x61, 0x62}, ab0 = {0x61, 0x62, 0x00};
    const block ax = ghash_v(no_bug, h, {x, none}, 16, 0);
    const block cx = ghash_v(no_bug, h, {none, x}, 0, 16);
    const block ax_b = ghash_v(bug_b, h, {x, none}, 16, 0);
    const block cx_b = ghash_v(bug_b, h, {none, x}, 0, 16);
    const block ax_e = ghash_v(bug_e, h, {x, none}, 16, 0);
    const block s2 = ghash_v(no_bug, h, {ab, none}, 2, 0);
    const block s3 = ghash_v(no_bug, h, {ab0, none}, 3, 0);
    const block s2_b = ghash_v(bug_b, h, {ab, none}, 2, 0);
    const block s3_b = ghash_v(bug_b, h, {ab0, none}, 3, 0);
    std::printf("\nPart 6: the length block, H of case %d, X = A1 of case %d = %s\n", tc.number,
                tc.number, hex(x.data(), x.size()).c_str());
    std::printf("  S(A = X, C = empty) vs S(A = empty, C = X): correct %s, bug b %s\n",
                eq_word(ax, cx).c_str(), eq_word(ax_b, cx_b).c_str());
    std::printf("  S_e(A = X, C = empty) of bug e vs correct S(A = empty, C = X): %s\n",
                eq_word(ax_e, cx).c_str());
    std::printf("  S(A = 6162, C = empty) vs S(A = 616200, C = empty): correct %s, bug b %s\n",
                eq_word(s2, s3).c_str(), eq_word(s2_b, s3_b).c_str());
}

int main() {
    const std::vector<test_case> cases = parse("gcm-revised-spec.txt");
    int compared = 0, equal = 0, labels = 0, inputs = 0;
    part1(cases, compared, equal, labels, inputs);
    std::printf("%zu cases, %d labelled values: %d inputs (K P A IV), %d compared, %d equal\n",
                cases.size(), labels, inputs, compared, equal);
    part2(cases.at(3));
    part3(cases.at(5));
    part4(cases);
    part5(cases.at(3));
    part6(cases.at(3));
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://csrc.nist.rip/groups/ST/toolkit/BCM/documents/proposedmodes/gcm/gcm-revised-spec.pdf
pdftotext -layout gcm-revised-spec.pdf
g++ -std=c++17 -O2 -Wall -Wextra ghash_trace.cpp -o ghash_trace -lcrypto && ./ghash_trace
# -> Part 1: every value of Appendix B recomputed with gcm.hpp
# -> case  1 AES-128 P  0 A  0 IV 12: H ok, Y0 ok, E(K,Y0) ok, Y_i 0/0, E(K,Y_i) 0/0, X_i 0/0, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> case  2 AES-128 P 16 A  0 IV 12: H ok, Y0 ok, E(K,Y0) ok, Y_i 1/1, E(K,Y_i) 1/1, X_i 1/1, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> case  3 AES-128 P 64 A  0 IV 12: H ok, Y0 ok, E(K,Y0) ok, Y_i 4/4, E(K,Y_i) 4/4, X_i 4/4, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> case  4 AES-128 P 60 A 20 IV 12: H ok, Y0 ok, E(K,Y0) ok, Y_i 4/4, E(K,Y_i) 4/4, X_i 6/6, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> case  5 AES-128 P 60 A 20 IV  8: H ok, N_i 1/1, len(IV) ok, Y0 ok, E(K,Y0) ok, Y_i 4/4, E(K,Y_i) 4/4, X_i 6/6, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> case  6 AES-128 P 60 A 20 IV 60: H ok, N_i 4/4, len(IV) ok, Y0 ok, E(K,Y0) ok, Y_i 4/4, E(K,Y_i) 4/4, X_i 6/6, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> case  7 AES-192 P  0 A  0 IV 12: H ok, Y0 ok, E(K,Y0) ok, Y_i 0/0, E(K,Y_i) 0/0, X_i 0/0, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> case  8 AES-192 P 16 A  0 IV 12: H ok, Y0 ok, E(K,Y0) ok, Y_i 1/1, E(K,Y_i) 1/1, X_i 1/1, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> case  9 AES-192 P 64 A  0 IV 12: H ok, Y0 ok, E(K,Y0) ok, Y_i 4/4, E(K,Y_i) 4/4, X_i 4/4, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> case 10 AES-192 P 60 A 20 IV 12: H ok, Y0 ok, E(K,Y0) ok, Y_i 4/4, E(K,Y_i) 4/4, X_i 6/6, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> case 11 AES-192 P 60 A 20 IV  8: H ok, N_i 1/1, len(IV) ok, Y0 ok, E(K,Y0) ok, Y_i 4/4, E(K,Y_i) 4/4, X_i 6/6, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> case 12 AES-192 P 60 A 20 IV 60: H ok, N_i 4/4, len(IV) ok, Y0 ok, E(K,Y0) ok, Y_i 4/4, E(K,Y_i) 4/4, X_i 6/6, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> case 13 AES-256 P  0 A  0 IV 12: H ok, Y0 ok, E(K,Y0) ok, Y_i 0/0, E(K,Y_i) 0/0, X_i 0/0, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> case 14 AES-256 P 16 A  0 IV 12: H ok, Y0 ok, E(K,Y0) ok, Y_i 1/1, E(K,Y_i) 1/1, X_i 1/1, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> case 15 AES-256 P 64 A  0 IV 12: H ok, Y0 ok, E(K,Y0) ok, Y_i 4/4, E(K,Y_i) 4/4, X_i 4/4, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> case 16 AES-256 P 60 A 20 IV 12: H ok, Y0 ok, E(K,Y0) ok, Y_i 4/4, E(K,Y_i) 4/4, X_i 6/6, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> case 17 AES-256 P 60 A 20 IV  8: H ok, N_i 1/1, len(IV) ok, Y0 ok, E(K,Y0) ok, Y_i 4/4, E(K,Y_i) 4/4, X_i 6/6, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> case 18 AES-256 P 60 A 20 IV 60: H ok, N_i 4/4, len(IV) ok, Y0 ok, E(K,Y0) ok, Y_i 4/4, E(K,Y_i) 4/4, X_i 6/6, len ok, GHASH ok, C ok, T ok, encrypt/decrypt ok
# -> 18 cases, 381 labelled values: 63 inputs (K P A IV), 318 compared, 318 equal
# ->
# -> Part 2: case 4, GHASH input block -> state after it (paper X_i = state)
# ->   A1 feedfacedeadbeeffeedfacedeadbeef 16 A           -> X1    ed56aaf8a72d67049fdb9228edba1322 = paper
# ->   A2 abaddad2000000000000000000000000 4 A + 12 zero  -> X2    cd47221ccef0554ee4bb044c88150352 = paper
# ->   C1 42831ec2217774244b7221b784d0d49c 16 C           -> X3    54f5e1b2b5a8f9525c23924751a3ca51 = paper
# ->   C2 e3aa212f2c02a4e035c17e2329aca12e 16 C           -> X4    324f585c6ffc1359ab371565d6c45f93 = paper
# ->   C3 21d514b25466931c7d8f6a5aac84aa05 16 C           -> X5    ca7dd446af4aa70cc3c0cd5abba6aa1c = paper
# ->   C4 1ba30b396a0aac973d58e09100000000 12 C + 4 zero  -> X6    1590df9b2eb6768289e57d56274c8570 = paper
# ->   L  00000000000000a000000000000001e0 len(A)||len(C) -> GHASH 698e57f70e6ecc7fd9463b7260a9ae5f = paper
# ->   len(A)||len(C) = 00000000000000a0 | 00000000000001e0 = 160 bits (20 bytes) | 480 bits (60 bytes)
# ->
# -> Part 3: case 6, 60-byte IV: Y0 = GHASH(IV || 0^32 || 0^64 || [480]_64)
# ->   I1 9313225df88406e555909c5aff5269aa 16 IV          -> N1 004d6599d7fb1634756e1e299d81630f = paper
# ->   I2 6a7a9538534f7da1e4c303d2a318a728 16 IV          -> N2 88ffe8a3c8033df4b54d732f7f88408e = paper
# ->   I3 c3c0c95156809539fcf0e2429a6b5254 16 IV          -> N3 24e694cfab657beabba8055aad495e23 = paper
# ->   I4 16aedbf5a0de6a57a637b39b00000000 12 IV + 4 zero -> N4 d8349a5eda24943c8fbb2ef5168b20cb = paper
# ->   L  000000000000000000000000000001e0 0^64||[480]_64 -> Y0 3bab75780a31c059f83d2a44752f9864 = paper
# ->
# -> Part 4: buggy GHASH variants, cases whose T is still the paper's T
# ->      no bug (same code, flags off) 18/18 right T
# ->   a. natural bit order multiply    3/18 right T (cases 1 7 13)
# ->   b. length block omitted          3/18 right T (cases 1 7 13)
# ->   c. lengths in bytes, not bits    3/18 right T (cases 1 7 13)
# ->   d. no zero padding between A, C  9/18 right T (cases 1 2 3 7 8 9 13 14 15)
# ->   e. [len(C)]_64 || [len(A)]_64    3/18 right T (cases 1 7 13)
# ->   f. 12-byte IV through GHASH      6/18 right T (cases 5 6 11 12 17 18)
# ->   g. inc128 instead of inc32      18/18 right T
# ->
# -> Part 5: case 4 K, A, P with a 16-byte IV chosen so that J0 ends in ffffffff
# ->   H^-1 = H^(2^128 - 2)          = bb428e36c99057e3da44706faa650fab, H * H^-1 = 80000000000000000000000000000000
# ->   target J0                     = cafebabefacedbaddecaf888ffffffff, L = 0^64 || [128]_64 = 00000000000000000000000000000080
# ->   IV = ((J0 * H^-1) ^ L) * H^-1 = 4384f2e1345fa9cc9d0989c25d707885
# ->   gcm::j0(H, IV, 16)            = cafebabefacedbaddecaf888ffffffff = target
# ->   inc32  Y1 cafebabefacedbaddecaf88800000000  Y2 cafebabefacedbaddecaf88800000001
# ->   inc128 Y1 cafebabefacedbaddecaf88900000000  Y2 cafebabefacedbaddecaf88900000001
# ->   OpenSSL, IV length 16  T eb8962520b475086162ffc2056e9f57b
# ->   gcm::encrypt           T eb8962520b475086162ffc2056e9f57b  vs OpenSSL: C same, T same
# ->   bug g                  T 352ad8926617fba59c33b4634ee35244  vs OpenSSL: C differs, T differs
# ->
# -> Part 6: the length block, H of case 4, X = A1 of case 4 = feedfacedeadbeeffeedfacedeadbeef
# ->   S(A = X, C = empty) vs S(A = empty, C = X): correct differ, bug b equal
# ->   S_e(A = X, C = empty) of bug e vs correct S(A = empty, C = X): equal
# ->   S(A = 6162, C = empty) vs S(A = 616200, C = empty): correct differ, bug b equal
```

</details>

- **Phần 1**: bài có 381 giá trị có nhãn. 63 giá trị là đầu vào ($K$, $P$, IV ở 18 ca và $A$ ở 9 ca), 318 giá trị còn lại được so, và cả 318 đều trùng. Số trạng thái $X_i$ bằng số block AAD cộng số block bản mã: 0, 1, 4 hay 6. Trạng thái sau block độ dài được bài in với nhãn $\mathrm{GHASH}(H, A, C)$. Các $N_i$ chỉ có ở ca IV khác 12 byte: 1 trạng thái với IV 8 byte, 4 trạng thái với IV 60 byte.
- **Phần 2, ca 4**: AAD 20 byte thành 2 block. Block thứ hai chứa 4 byte AAD rồi 12 byte 0, tức $v = 2 \cdot 128 - 160 = 96$ bit đệm. Bản mã 60 byte thành 4 block, block cuối chứa 12 byte rồi 4 byte 0. Block độ dài `00000000000000a0 00000000000001e0` ghi `a0` = 160 bit = 20 byte và `1e0` = 480 bit = 60 byte.
- **Phần 3, ca 6**: IV 60 byte là 480 bit. Bước 2 đệm $s = 4 \cdot 128 - 480 = 32$ bit 0, nên block IV thứ tư chứa 12 byte IV và 4 byte 0. Tiếp theo là 64 bit 0 và $[480]_{64}$, tức block `00 … 01e0`. Trạng thái sau block đó là $Y_0$ = `3bab7578…9864`, trùng bài.
- **Phần 6**: $H$ là khóa băm của ca 4, $X$ là block AAD đầu của ca 4. GHASH đúng cho hai $S$ khác nhau khi $X$ là AAD và khi $X$ là bản mã, còn lỗi b (bỏ block độ dài) cho hai $S$ bằng nhau. Lỗi e (đảo hai độ dài) tính $S$ của ($A = X$, $C$ rỗng) bằng đúng $S$ của ($A$ rỗng, $C = X$) theo GHASH đúng, tức nó đổi vai AAD và bản mã. Với AAD `61 62` và `61 62 00`, GHASH đúng cho hai $S$ khác nhau, còn lỗi b cho cùng $S$.

### 5.3. Lỗi cài đặt

Phần 4 của Output ở mục 5.2 chạy bảy biến thể sai. Lỗi a-e nằm ở cách tính $S$, lỗi f ở cách dựng $J_0$, và lỗi g ở hàm tăng counter. Mỗi biến thể tính $C$ và $T$ như bên gửi. Bảng dưới đây ghi số ca vẫn cho đúng $T$ của bài:

<div align="center">

| Lỗi | Ca vẫn đúng $T$ | Vì sao còn đúng |
|:---|:---|:---|
| a. Nhân theo thứ tự bit tự nhiên | 3/18 (ca 1, 7, 13) | Block GHASH duy nhất toàn bit 0 |
| b. Bỏ block độ dài | 3/18 (ca 1, 7, 13) | Như trên |
| c. Độ dài tính theo byte | 3/18 (ca 1, 7, 13) | Như trên |
| d. Không đệm giữa AAD và bản mã | 9/18 (ca 1-3, 7-9, 13-15) | AAD rỗng |
| e. Đảo hai độ dài | 3/18 (ca 1, 7, 13) | Như dòng a |
| f. IV 12 byte cũng đi qua GHASH | 6/18 (ca 5, 6, 11, 12, 17, 18) | IV vốn khác 12 byte |
| g. `inc128` thay cho `inc32` | 18/18 | Counter không quấn ở ca nào |

</div>

Ca 1, 7 và 13 có AAD rỗng, bản rõ rỗng và IV 12 byte. Đầu vào GHASH chỉ có một block, block độ dài, và block đó toàn bit 0. $(0 \oplus 0) \bullet H = 0$ với mọi phép nhân. Bỏ block đó thì trạng thái vẫn là 0. Độ dài 0 tính theo byte hay theo bit đều là 0, và đảo hai số 0 không đổi gì. Vậy $S = 0$ và $T = E_K(J_0)$ ở cả bốn lỗi a, b, c, e. Ba ca này chỉ kiểm AES và $J_0$, không kiểm GHASH.

Khi AAD dài bội của 16 byte, kể cả khi rỗng, AAD không cần đệm, nên nối AAD với bản mã trước hay sau khi đệm đều cho cùng chuỗi. Lỗi d vì vậy chỉ lộ khi độ dài AAD không chia hết cho 16. Trong 18 ca, chỉ 9 ca có AAD 20 byte bắt được nó. Ca 1, 7 và 13 có AAD rỗng, nên cũng bỏ lọt lỗi d. Lỗi f lọt ở 6 ca có IV 8 byte hay 60 byte, vì các ca đó vốn đi qua GHASH. Gộp lại, trong bảy lỗi, ba ca rỗng chỉ bắt được lỗi f.

Lỗi g lọt qua cả 18 ca. `inc128` chỉ khác `inc32` khi 32 bit cuối của counter quấn từ `ffffffff` về 0 ([aes-ctr.md](../aes-ctr/aes-ctr.md) mục 4.2). Với IV 12 byte, counter của dữ liệu bắt đầu từ 2, và một message không bao giờ làm nó quấn (mục 10.1). Với IV dài khác, $J_0$ là đầu ra của GHASH, nên 32 bit cuối của nó có thể là bất kỳ giá trị nào. Với $J_0$ ngẫu nhiên, một message $n$ block làm counter quấn với xác suất khoảng $n / 2^{32}$, nên bộ vector chuẩn, với bản rõ vài block, hầu như không gặp trường hợp này.

Phần 5 của lab dựng trường hợp đó với khóa, AAD và bản rõ của ca 4. Với IV 16 byte, $J_0 = ((\mathit{IV} \bullet H) \oplus L) \bullet H$, với $L = [0]_{64} \,\|\, [128]_{64}$. Bên có khóa giải ngược được $\mathit{IV} = ((J_0 \bullet H^{-1}) \oplus L) \bullet H^{-1}$ cho $J_0$ mong muốn, ở đây là `cafebabefacedbaddecaf888ffffffff`. Nghịch đảo $H^{-1} = H^{2^{128} - 2}$, công thức mà mục 9 giải thích, và `gcm::j0` trên IV đó trả về đúng $J_0$ này. Counter block đầu của dữ liệu là `…888 00000000` với `inc32`, nhưng `…889 00000000` với `inc128`, nên mọi block keystream đều khác. OpenSSL cho cùng $C$ và $T$ với gcm.hpp, còn bản có lỗi g cho $C$ và $T$ khác.

> Bản cài sai vẫn tự khớp với chính nó. Bên nhận dùng cùng hàm sai thì tính ra đúng tag sai đó, nên phép thử "mã hóa rồi giải mã lại" luôn qua. Chỉ vector chuẩn hay một bản cài khác bắt được lỗi.

Bộ vector phải có AAD và bản mã khác rỗng, với độ dài không chia hết cho 16 byte, và có cả IV 12 byte lẫn IV dài khác, như ca 4, 5 và 6. Lỗi ở hàm tăng counter còn cần một IV dựng riêng như phần 5.

## 6. Tính tag

### 6.1. Khối J0

$J_0$ có hai vai trò: $E_K(J_0)$ là mặt nạ che $S$ thành tag, và $\mathrm{inc}_{32}(J_0)$ là counter block đầu tiên của dữ liệu. Bước 2 của thuật toán 4 dựng $J_0$ theo độ dài IV:

$$
J_0 = \begin{cases} \mathit{IV} \,\|\, 0^{31} \,\|\, 1 & \mathrm{len}(\mathit{IV}) = 96 \\ \mathrm{GHASH}_H(\mathit{IV} \,\|\, 0^{s+64} \,\|\, [\mathrm{len}(\mathit{IV})]_{64}) & \text{otherwise} \end{cases}
\qquad s = 128 \lceil \mathrm{len}(\mathit{IV})/128 \rceil - \mathrm{len}(\mathit{IV})
$$

Với IV 96 bit, $J_0$ không cần tính gì. Với IV dài khác, $J_0$ là GHASH của IV đã đệm cho tròn block, nối thêm một block gồm 64 bit 0 và độ dài IV. Phần 3 của lab ở mục 5.2 in từng bước đó với IV 60 byte.

[SP 800-38D mục 5.2.1.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=16) khuyên chỉ hỗ trợ IV 96 bit: "For IVs, it is recommended that implementations restrict support to the length of 96 bits, to promote interoperability, efficiency, and simplicity of design". RFC 5116 cố định nonce 12 byte (bảng ở mục 2). McGrew và Viega còn đòi: "If an IV with a length other than 96 bits is used with a particular key, then that key must be used with a tag length of 128 bits" ([mục 2.1](https://web.archive.org/web/20161222014410id_/http://csrc.nist.gov/groups/ST/toolkit//BCM/documents/proposedmodes/gcm/gcm-revised-spec.pdf#page=6)). Với IV dài khác 96 bit, số lần mã hóa của một khóa còn bị giới hạn ở $2^{32}$ (mục 10.2). Khi đó cả 128 bit của $J_0$, kể cả 32 bit cuối dùng làm counter, do GHASH quyết định chứ không do người chọn IV. Hai IV khác nhau vì vậy có thể cho hai dãy counter chồng lên nhau, như ở [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 5.2, và counter có thể quấn ngay trong một message ngắn (lỗi g ở mục 5.3).

OpenSSL làm đúng hai nhánh này trong `CRYPTO_gcm128_setiv`. IV 12 byte đi nhánh ở [gcm128.c dòng 829-835](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/gcm128.c#L829-L835), IV dài khác được băm bằng GHASH ở [dòng 836-874](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/gcm128.c#L836-L874). Lab ở mục 7.1 (phần 4) cho thấy EVP nhận IV 1, 12, 16 và 128 byte, với tag trùng gcm.hpp, và từ chối IV 0, 129 và 1024 byte. Source chặn đúng hai biên đó: provider từ chối độ dài 0 và độ dài lớn hơn bộ đệm `iv` ([ciphercommon_gcm.c dòng 252](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_gcm.c#L252)), và bộ đệm này dài `GCM_IV_MAX_SIZE` = 128 byte ([ciphercommon_gcm.h dòng 17](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/include/prov/ciphercommon_gcm.h#L17) và [dòng 71](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/include/prov/ciphercommon_gcm.h#L71)). SP 800-38D cho IV dài tới $2^{64} - 1$ bit, nhưng cũng cho phép bản cài hẹp hơn: "An implementation may further restrict the bit lengths of these inputs".

### 6.2. Tag và độ dài tag

$S$ dài đúng một block, nên bước 6 chỉ là $T = \mathrm{MSB}_t(E_K(J_0) \oplus S)$. Theo mục 3, $S$ là tổng các $X_i H^{m+1-i}$, tuyến tính theo từng block của AAD và bản mã. Nếu bên gửi đưa thẳng $S$ ra làm tag, mỗi tag cho kẻ tấn công một phương trình theo $H$. Mặt nạ $E_K(J_0)$ che phương trình đó, với điều kiện mỗi mặt nạ chỉ dùng một lần. Mục 9 cho thấy chuyện gì xảy ra khi mặt nạ lặp.

[SP 800-38D mục 5.2.1.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=17) giới hạn độ dài tag $t$: "In general, t may be any one of the following five values: 128, 120, 112, 104, or 96. For certain applications, t may be 64 or 32". Đoạn tiếp theo đòi: "A single, fixed value for t from among the supported choices shall be associated with each key". Tag $t$ bit là $t$ bit đầu của tag 128 bit, nên bên gửi chỉ việc cắt bớt. Phần 1 của lab ở mục 7.1 kiểm điều này với OpenSSL và gcm.hpp cho bảy độ dài.

Với GCM, xác suất giả được một tag $t$ bit có thể lớn hơn $2^{-t}$, và tăng theo độ dài message. [SP 800-38D phụ lục B](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=34) ghi rằng một tag $t$ bit chọn ngẫu nhiên đúng với xác suất $1/2^t$. Phụ lục viết tiếp: "With GCM, however, an adversary can choose tags that increase this probability, proportional to the total length of the ciphertext and AAD". Với $n$ là số block đầu vào GHASH, phép giả có mục tiêu (targeted forgery) thành công với xác suất khoảng $n/2^t$. Mỗi lần thành công còn làm lộ thêm thông tin về $H$.

Cơ chế của phép giả này nằm ở [bài của Ferguson năm 2005](https://csrc.nist.gov/csrc/media/projects/block-cipher-techniques/documents/bcm/comments/cwc-gcm/ferguson2.pdf#page=5), mục 3 tới 5:

- Kẻ tấn công lấy một message hợp lệ, rồi XOR một hiệu $\Delta_i$ vào block đầu vào GHASH có hệ số $H^i$ trong tổng ở mục 3. IV không đổi nên mặt nạ $E_K(J_0)$ không đổi, và tag đổi đúng $\sum_i \Delta_i \bullet H^i$. Ferguson viết hiệu là $E_i$. Note này viết $\Delta_i$ để khỏi lẫn với $E_K$.
- Ferguson chỉ chọn hiệu khác 0 ở các vị trí $i = 2^j$, và đặt $D_j = \Delta_{2^j}$. $GF(2^{128})$ có đặc số (characteristic) 2, tức $1 \oplus 1 = 0$, nên $(A \oplus B)^2 = A^2 \oplus B^2$: hai số hạng chéo $A B$ và $B A$ triệt nhau. Vì vậy phép bình phương là một hàm tuyến tính trên 128 bit, và $H^{2^j}$, tức $H$ bình phương $j$ lần, cũng tuyến tính theo các bit của $H$. Nhân với hằng số $D_j$ cũng tuyến tính, và tổng các hàm tuyến tính vẫn tuyến tính. Thay đổi của tag vì vậy viết được thành $M \cdot H$, với $H$ là vector 128 bit và $M$ là một ma trận bit $128 \times 128$. Mỗi phần tử của $M$ là một tổ hợp tuyến tính của các bit của các $D_j$. Ferguson gọi ma trận này là $A_D$.
- Hàng $r$ của $M$ bằng 0 thì bit $r$ của tag không đổi, với mọi $H$, tức với mọi khóa. Mỗi hàng bằng 0 là 128 phương trình tuyến tính theo các bit của các $D_j$, và mỗi $D_j$ cho 128 biến. Với $n$ hệ số $D_j$, kẻ tấn công triệt được $n - 1$ hàng. Với tag 32 bit và một message $2^{17}$ block (2 MiB), Ferguson dùng 17 hệ số, triệt 16 hàng đầu, nên 16 bit đầu của tag không đổi. Mỗi lần thử vì vậy thành công với xác suất $2^{-16}$ chứ không phải $2^{-32}$ ([trang 7](https://csrc.nist.gov/csrc/media/projects/block-cipher-techniques/documents/bcm/comments/cwc-gcm/ferguson2.pdf#page=7)).
- Một lần thành công cho biết 16 bit còn lại của thay đổi cũng bằng 0. Đó là 16 phương trình tuyến tính theo các bit của $H$, nên $H$ chỉ còn 112 bit chưa biết. Một hàng khi đó chỉ cần 112 phương trình, nên cùng $17 \cdot 128$ biến triệt được 19 hàng, và lần thử sau thành công với xác suất $2^{-13}$ ([mục 5, trang 7](https://csrc.nist.gov/csrc/media/projects/block-cipher-techniques/documents/bcm/comments/cwc-gcm/ferguson2.pdf#page=7)). Lặp lại tới khi biết cả $H$.

Chương trình dưới đây làm phép giả này ở quy mô nhỏ, giữ nguyên 8 bit đầu của tag thay vì 16. Message có AAD rỗng và bản rõ 511 block, nên block có hệ số $H^{2^j}$ là $C_{513 - 2^j}$, với $j = 1, \ldots, 9$. Chín hệ số $D_j$ cho 1152 biến, và 8 hàng của $M$ cho 1024 phương trình. Chương trình gọi thay đổi của tag là $E(H) = \sum_j D_j \bullet H^{2^j}$, như Ferguson. Nó giải hệ bằng khử Gauss trên $GF(2)$, kiểm nghiệm bằng `gcm::mul`, rồi thử với OpenSSL trên 1000 khóa ngẫu nhiên:

<details>
<summary>Code</summary>

```cpp
// Ferguson's 2005 forgery on short GCM tags, scaled down from 16 to 8 bits:
// differences D_j XORed into the ciphertext blocks whose GHASH coefficient is
// H^(2^j), j = 1..9, chosen by Gaussian elimination over GF(2) so that byte 0
// of the tag change E(H) = sum_j D_j * H^(2^j) is 0 for every H. Checked with
// gcm::mul for random H and with OpenSSL EVP aes-128-gcm for random keys, then
// used to forge a 2-byte tag in at most 256 tries instead of 65536.
//   g++ -std=c++17 -O2 -Wall -Wextra ferguson.cpp -o ferguson -lcrypto && ./ferguson

#include "code/gcm.hpp"

#include <openssl/evp.h>

#include <algorithm>
#include <bitset>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

using bytes = std::vector<std::uint8_t>;

constexpr int blocks = 511;          // C_1..C_511, then the length block L
constexpr int n_d = 9;               // D_1..D_9
constexpr int forced_bits = 8;       // tag bits 0..7 = byte 0
constexpr int rows = forced_bits * 128;
constexpr int cols = n_d * 128;

// C_i has coefficient H^(blocks + 2 - i), so H^(2^j) multiplies C_(blocks + 2 - 2^j).
static int block_of(int j) { return blocks + 2 - (1 << j); }

static gcm::block unit(int c) {
    gcm::block b{};
    b[c / 8] = static_cast<std::uint8_t>(0x80 >> (c % 8));
    return b;
}

// V * x, as Algorithm 1 steps V_i to V_(i+1).
static void times_x(gcm::block& v) {
    const bool carry = gcm::bit(v, 127);
    gcm::shift_right(v);
    if (carry)
        for (int i = 0; i < 16; ++i)
            v[i] ^= gcm::r[i];
}

static gcm::block random_block(std::mt19937_64& g) {
    gcm::block b;
    for (auto& x : b)
        x = static_cast<std::uint8_t>(g());
    return b;
}

// E(H) = sum_j D_j * H^(2^j).
static gcm::block error_value(const gcm::block (&d)[n_d + 1], gcm::block h) {
    gcm::block e{};
    for (int j = 1; j <= n_d; ++j) {
        h = gcm::mul(h, h);
        const gcm::block t = gcm::mul(d[j], h);
        for (int i = 0; i < 16; ++i)
            e[i] ^= t[i];
    }
    return e;
}

struct evp_ctx {
    EVP_CIPHER_CTX* p = EVP_CIPHER_CTX_new();
    ~evp_ctx() { EVP_CIPHER_CTX_free(p); }
};

static void evp_encrypt(const std::uint8_t* key, const bytes& iv, const bytes& p, bytes& c,
                        std::uint8_t* tag) {
    evp_ctx x;
    int n = 0;
    c.assign(p.size(), 0);
    EVP_EncryptInit_ex(x.p, EVP_aes_128_gcm(), nullptr, key, iv.data());
    EVP_EncryptUpdate(x.p, c.data(), &n, p.data(), static_cast<int>(p.size()));
    EVP_EncryptFinal_ex(x.p, c.data() + c.size(), &n);
    EVP_CIPHER_CTX_ctrl(x.p, EVP_CTRL_AEAD_GET_TAG, 16, tag);
}

// EVP_DecryptUpdate writes the plaintext before any tag is set or checked.
static bytes evp_decrypt_unchecked(const std::uint8_t* key, const bytes& iv, const bytes& c) {
    evp_ctx x;
    int n = 0;
    bytes p(c.size());
    EVP_DecryptInit_ex(x.p, EVP_aes_128_gcm(), nullptr, key, iv.data());
    EVP_DecryptUpdate(x.p, p.data(), &n, c.data(), static_cast<int>(c.size()));
    return p;
}

// A receiver that accepts a t_len-byte tag; true when EVP_DecryptFinal_ex returns 1.
static bool evp_receive(const std::uint8_t* key, const bytes& iv, const bytes& c,
                        const std::uint8_t* tag, int t_len) {
    evp_ctx x;
    int n = 0;
    bytes p(c.size() + 16);
    EVP_DecryptInit_ex(x.p, EVP_aes_128_gcm(), nullptr, key, iv.data());
    EVP_DecryptUpdate(x.p, p.data(), &n, c.data(), static_cast<int>(c.size()));
    if (EVP_CIPHER_CTX_ctrl(x.p, EVP_CTRL_AEAD_SET_TAG, t_len,
                            const_cast<std::uint8_t*>(tag)) != 1)
        return false;
    return EVP_DecryptFinal_ex(x.p, p.data() + c.size(), &n) == 1;
}

int main() {
    std::printf("[1] AAD empty, P = C = %d blocks (%d bytes), GHASH input C_1..C_%d, L\n",
                blocks, blocks * 16, blocks);
    std::printf("C_i has coefficient H^(%d - i); H^(2^j), j = 1..%d, multiplies:", blocks + 2,
                n_d);
    for (int j = 1; j <= n_d; ++j)
        std::printf(" C_%d", block_of(j));
    std::printf("\n");

    // Equation (r, c): bit r of sum_j D_j * S_j(e_c) = 0, with S_j(v) = v^(2^j).
    // Its entry for bit k of D_j is bit r of e_k * S_j(e_c) = x^k * S_j(e_c).
    std::vector<std::bitset<cols>> m(rows);
    for (int c = 0; c < 128; ++c) {
        gcm::block s = unit(c);
        for (int j = 1; j <= n_d; ++j) {
            s = gcm::mul(s, s);
            gcm::block v = s;
            for (int k = 0; k < 128; ++k) {
                for (int r = 0; r < forced_bits; ++r)
                    if (gcm::bit(v, r))
                        m[r * 128 + c].set((j - 1) * 128 + k);
                times_x(v);
            }
        }
    }

    // Gaussian elimination to reduced row echelon form.
    std::vector<int> pivot_col;
    int rank = 0;
    for (int col = 0; col < cols && rank < rows; ++col) {
        int p = rank;
        while (p < rows && !m[p][col])
            ++p;
        if (p == rows)
            continue;
        std::swap(m[p], m[rank]);
        for (int i = 0; i < rows; ++i)
            if (i != rank && m[i][col])
                m[i] ^= m[rank];
        pivot_col.push_back(col);
        ++rank;
    }
    std::vector<bool> is_pivot(cols, false);
    for (int col : pivot_col)
        is_pivot[col] = true;
    int free_first = 0;
    while (is_pivot[free_first])
        ++free_first;

    std::printf("\n[2] %d equations (bits 0..%d of E(H) for every H) in %d unknowns"
                " (bits of D_1..D_%d)\n",
                rows, forced_bits - 1, cols, n_d);
    std::printf("rank %d, solution space dimension %d - %d = %d\n", rank, cols, rank,
                cols - rank);

    // The first free unknown = 1, the other free unknowns = 0.
    std::bitset<cols> sol;
    sol.set(free_first);
    for (int i = 0; i < rank; ++i)
        if (m[i][free_first])
            sol.set(pivot_col[i]);
    gcm::block d[n_d + 1] = {};
    int nonzero = 0;
    for (int j = 1; j <= n_d; ++j) {
        for (int k = 0; k < 128; ++k)
            if (sol[(j - 1) * 128 + k])
                d[j][k / 8] |= static_cast<std::uint8_t>(0x80 >> (k % 8));
        if (d[j] != gcm::block{})
            ++nonzero;
    }
    const long low_pivots = std::count_if(pivot_col.begin(), pivot_col.end(),
                                          [](int col) { return col < (n_d - 1) * 128; });
    std::printf("pivot unknowns in D_1..D_%d: %ld of %d bits\n", n_d - 1, low_pivots,
                (n_d - 1) * 128);
    std::printf("first free unknown: D_%d bit %d, set to 1 (other free unknowns 0);"
                " nonzero D_j: %d/%d\n",
                free_first / 128 + 1, free_first % 128, nonzero, n_d);

    std::mt19937_64 rng_h(2005);
    const int h_count = 10000;
    int byte0_zero = 0, e_nonzero = 0;
    for (int n = 0; n < h_count; ++n) {
        const gcm::block e = error_value(d, random_block(rng_h));
        if (e[0] == 0)
            ++byte0_zero;
        if (e != gcm::block{})
            ++e_nonzero;
    }
    std::printf("\n[3] gcm::mul, %d random H (mt19937_64 seed 2005)\n", h_count);
    std::printf("byte 0 of E(H) = 0: %d/%d   E(H) != 0: %d/%d\n", byte0_zero, h_count,
                e_nonzero, h_count);

    std::mt19937_64 rng(2026);
    const int keys = 1000;
    int same_c = 0, same_t0 = 0, same_t = 0, forged = 0, g_is_t1 = 0;
    long tries_sum = 0, tries_max = 0;
    for (int run = 0; run < keys; ++run) {
        std::uint8_t key[16], t[16], t2[16];
        bytes iv(12), p(blocks * 16), c, c2;
        for (auto& b : key)
            b = static_cast<std::uint8_t>(rng());
        for (auto& b : iv)
            b = static_cast<std::uint8_t>(rng());
        for (auto& b : p)
            b = static_cast<std::uint8_t>(rng());
        evp_encrypt(key, iv, p, c, t);

        bytes cf = c;
        for (int j = 1; j <= n_d; ++j)
            for (int i = 0; i < 16; ++i)
                cf[(block_of(j) - 1) * 16 + i] ^= d[j][i];
        evp_encrypt(key, iv, evp_decrypt_unchecked(key, iv, cf), c2, t2);
        same_c += c2 == cf;
        same_t0 += t2[0] == t[0];
        same_t += std::equal(t, t + 16, t2);

        for (int g = 0; g < 256; ++g) {
            const std::uint8_t tag[2] = {t[0], static_cast<std::uint8_t>(g)};
            if (evp_receive(key, iv, cf, tag, 2)) {
                ++forged;
                g_is_t1 += g == t2[1];
                tries_sum += g + 1;
                tries_max = std::max<long>(tries_max, g + 1);
                break;
            }
        }
    }
    std::printf("\n[4] OpenSSL aes-128-gcm, %d random keys, IVs, P (mt19937_64 seed 2026),"
                " 16-byte tag T\n", keys);
    std::printf("C' = C with D_j XORed into C_(%d - 2^j); T' = tag of C' from OpenSSL\n",
                blocks + 2);
    std::printf("encrypting the decrypted C' gives C' back: %d/%d\n", same_c, keys);
    std::printf("T'[0] == T[0]: %d/%d   T' == T: %d/%d\n", same_t0, keys, same_t, keys);

    std::printf("\n[5] receiver accepts a 2-byte tag; attacker sends C', T[0] || g,"
                " g = 0, 1, ..., 255\n");
    std::printf("forged: %d/%d keys, accepted g == T'[1]: %d/%d\n", forged, keys, g_is_t1,
                keys);
    std::printf("tries until accepted: mean %.1f, max %ld (expected mean (1 + 256) / 2"
                " = %.1f)\n",
                static_cast<double>(tries_sum) / keys, tries_max, (1 + 256) / 2.0);
    std::printf("2-byte tag without the trick: expected mean (1 + 65536) / 2 = %.1f tries\n",
                (1 + 65536) / 2.0);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra ferguson.cpp -o ferguson -lcrypto && ./ferguson
# -> [1] AAD empty, P = C = 511 blocks (8176 bytes), GHASH input C_1..C_511, L
# -> C_i has coefficient H^(513 - i); H^(2^j), j = 1..9, multiplies: C_511 C_509 C_505 C_497 C_481 C_449 C_385 C_257 C_1
# ->
# -> [2] 1024 equations (bits 0..7 of E(H) for every H) in 1152 unknowns (bits of D_1..D_9)
# -> rank 1024, solution space dimension 1152 - 1024 = 128
# -> pivot unknowns in D_1..D_8: 1024 of 1024 bits
# -> first free unknown: D_9 bit 0, set to 1 (other free unknowns 0); nonzero D_j: 9/9
# ->
# -> [3] gcm::mul, 10000 random H (mt19937_64 seed 2005)
# -> byte 0 of E(H) = 0: 10000/10000   E(H) != 0: 10000/10000
# ->
# -> [4] OpenSSL aes-128-gcm, 1000 random keys, IVs, P (mt19937_64 seed 2026), 16-byte tag T
# -> C' = C with D_j XORed into C_(513 - 2^j); T' = tag of C' from OpenSSL
# -> encrypting the decrypted C' gives C' back: 1000/1000
# -> T'[0] == T[0]: 1000/1000   T' == T: 0/1000
# ->
# -> [5] receiver accepts a 2-byte tag; attacker sends C', T[0] || g, g = 0, 1, ..., 255
# -> forged: 1000/1000 keys, accepted g == T'[1]: 1000/1000
# -> tries until accepted: mean 127.4, max 256 (expected mean (1 + 256) / 2 = 128.5)
# -> 2-byte tag without the trick: expected mean (1 + 65536) / 2 = 32768.5 tries
```

</details>

- **Phần 2**: hệ có hạng 1024, nên tập nghiệm có chiều 128. Mọi biến trụ (pivot) nằm ở $D_1, \ldots, D_8$, nên $D_9$ chọn tự do, và mỗi lựa chọn của $D_9$ quyết định đúng một bộ $D_1, \ldots, D_8$. Chương trình đặt $D_9 = 1$, tức bit 0 bằng 1 và mọi bit khác bằng 0, và cả chín $D_j$ đều khác 0.
- **Phần 3**: với 10000 giá trị $H$ ngẫu nhiên, byte đầu của $E(H)$ luôn bằng 0, còn $E(H)$ không lần nào bằng 0.
- **Phần 4**: tag thật của bản mã đã sửa lấy từ OpenSSL. Chương trình giải mã $C'$ bằng `EVP_DecryptUpdate`, hàm trả bản rõ trước khi kiểm tag (mục 7.2), rồi mã hóa lại bản rõ đó với cùng khóa và IV. Với cả 1000 khóa, tag mới giữ nguyên byte đầu của tag cũ, và không lần nào trùng cả 16 byte của tag cũ.
- **Phần 5**: bên nhận chấp nhận tag 2 byte. Byte đầu đã biết, nên kẻ tấn công chỉ phải đoán byte thứ hai. Phép giả thành công với cả 1000 khóa, trung bình sau 127.4 lần thử, nhiều nhất 256 lần. Không có cách này, tag 2 byte cần trung bình 32768.5 lần thử.

Ferguson kết luận: "If other considerations dictate the use of GCM, use it only with a 128-bit tag" ([trang 9](https://csrc.nist.gov/csrc/media/projects/block-cipher-techniques/documents/bcm/comments/cwc-gcm/ferguson2.pdf#page=9)).

> Mỗi khóa chỉ được có một $t$. Nếu một khóa nhận cả tag ngắn, kẻ tấn công lấy dần $H$ qua tag ngắn, rồi giả được cả tag dài.

[SP 800-38D phụ lục C](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=37) vẫn cho dùng tag 32 và 64 bit, kèm hai bảng giới hạn. Mỗi hàng giới hạn tổng độ dài bản mã và AAD trong một packet, và số lần gọi phép giải mã với một khóa:

<div align="center">

| Tag 32 bit: bản mã + AAD mỗi packet (byte) | Số lần giải mã tối đa | Tag 64 bit: bản mã + AAD mỗi packet (byte) | Số lần giải mã tối đa |
|---:|---:|---:|---:|
| $2^{5}$ | $2^{22}$ | $2^{15}$ | $2^{32}$ |
| $2^{6}$ | $2^{20}$ | $2^{17}$ | $2^{29}$ |
| $2^{7}$ | $2^{18}$ | $2^{19}$ | $2^{26}$ |
| $2^{8}$ | $2^{15}$ | $2^{21}$ | $2^{23}$ |
| $2^{9}$ | $2^{13}$ | $2^{23}$ | $2^{20}$ |
| $2^{10}$ | $2^{11}$ | $2^{25}$ | $2^{17}$ |

</div>

Packet càng dài thì khóa càng phải đổi sớm. Điều này khớp với xác suất giả $n/2^t$ ở trên. Năm 2024, NIST thông báo sẽ sửa SP 800-38D để "remove support for authentication tags whose lengths are less than 96 bits" ([thông báo của NIST](https://csrc.nist.gov/News/2024/nist-to-revise-sp-80038d-gcm-and-gmac-modes)). Tới tháng 11/2026, [trang của SP 800-38D](https://csrc.nist.gov/pubs/sp/800/38/d/final) chỉ có ghi chú kế hoạch sửa đổi (planning note) đề ngày 6/3/2024, chưa có bản nháp. TLS chỉ dùng tag 16 byte ([RFC 5116 mục 5.1](https://www.rfc-editor.org/rfc/rfc5116#section-5.1)).

## 7. Kiểm tag

### 7.1. Thứ tự của bên nhận

Thuật toán 5 (GCM-AD) ở [SP 800-38D mục 7.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=25) giải mã trong tám bước:

1. Nếu độ dài của IV, $A$ hay $C$ không được hỗ trợ, hay $\mathrm{len}(T) \ne t$, trả về FAIL.
2. Tính $H = E_K(0^{128})$.
3. Dựng $J_0$ như bước 2 của thuật toán 4.
4. Tính $P = \mathrm{GCTR}_K(\mathrm{inc}_{32}(J_0), C)$.
5. Tính $u$ và $v$ như bước 4 của thuật toán 4.
6. Tính $S = \mathrm{GHASH}_H(A \,\|\, 0^{v} \,\|\, C \,\|\, 0^{u} \,\|\, [\mathrm{len}(A)]_{64} \,\|\, [\mathrm{len}(C)]_{64})$.
7. Tính $T' = \mathrm{MSB}_t(\mathrm{GCTR}_K(J_0, S))$.
8. Nếu $T = T'$ thì trả về $P$, nếu không thì trả về FAIL.

Bước 6 tính $S$ trên bản mã, giống hệt bên gửi. Vì vậy bên nhận kiểm được tag trước khi giải mã, và SP 800-38D cho phép đổi thứ tự đó: "Equivalent sets of steps that produce the correct output are permitted. In particular, the verification of the tag may precede the computation of the plaintext". SP 800-38D không ghi rõ việc cấm đưa bản rõ ra trước khi kiểm tag. Quy tắc nằm ở định nghĩa đầu ra của phép giải mã ([SP 800-38D mục 5.2.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=17)): đầu ra là bản rõ $P$, hay mã lỗi FAIL. Bên gọi chỉ nhận $P$ khi tag đúng.

Bước 1 dùng $t$ gắn với khóa, không dùng độ dài của tag trong message. Mục 7.2 cho thấy chuyện gì xảy ra khi bên nhận làm ngược lại.

Bước 8 phải so trong thời gian không phụ thuộc vị trí byte khác đầu tiên, vì lý do ở [hmac.md](../../hash/hmac/hmac.md) mục 7. `CRYPTO_gcm128_finish` của OpenSSL so bằng `CRYPTO_memcmp` ([gcm128.c dòng 1832-1833](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/gcm128.c#L1832-L1833)). `gcm::tags_equal` ([gcm.hpp dòng 161-166](code/gcm.hpp#L161-L166)) OR mọi hiệu XOR lại rồi kiểm một lần ở cuối. `gcm::decrypt` ([dòng 199-215](code/gcm.hpp#L199-L215)) kiểm tag trước, và chỉ ghi bản rõ khi tag đúng.

Chương trình dưới đây dùng một message cố định: khóa `00 01 … 0f`, IV `cafebabefacedbaddecaf888`, AAD là 5 byte trông như header của record TLS, và bản rõ 29 byte. Phần 1 in các giá trị của bước 5-6 ở thuật toán 4, rồi các tag cắt ngắn. Phần 2 sửa từng đầu vào một chỗ, rồi giải mã bằng cả gcm.hpp lẫn OpenSSL EVP. Phần 3 xem bên nhận còn giữ gì sau khi tag sai. Phần 4 thử các tham số của EVP. Phần 5 giả tag dài 1 byte. Phần 6 chia AAD và dữ liệu ra nhiều lần gọi:

<details>
<summary>Code</summary>

```cpp
// GCM tag T = MSB_t(E_K(J0) ^ S) and its check (SP 800-38D Algorithms 4, 5),
// computed with gcm.hpp and compared with OpenSSL EVP aes-128-gcm: what each
// change does to the check, what EVP leaves in the output after a failure,
// which tag and IV lengths EVP accepts, a forgery with a 1-byte tag, and
// AAD and data split over several calls (what a streaming GHASH must keep).
//   g++ -std=c++17 -O2 -Wall -Wextra tag_check.cpp -o tag_check -lcrypto && ./tag_check

#include "code/gcm.hpp"

#include <openssl/err.h>
#include <openssl/evp.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

using bytes = std::vector<std::uint8_t>;

static std::string hex(const std::uint8_t* p, std::size_t n) {
    static const char digits[] = "0123456789abcdef";
    std::string s;
    for (std::size_t i = 0; i < n; ++i) {
        s += digits[p[i] >> 4];
        s += digits[p[i] & 15];
    }
    return s;
}
static std::string hex(const bytes& b) { return hex(b.data(), b.size()); }
static std::string hex(const gcm::block& b) { return hex(b.data(), b.size()); }

static std::string text(const bytes& b) { return std::string(b.begin(), b.end()); }

struct evp_ctx {
    EVP_CIPHER_CTX* p = EVP_CIPHER_CTX_new();
    ~evp_ctx() { EVP_CIPHER_CTX_free(p); }
};

// Starts an EVP aes-128-gcm context; returns the EVP_CTRL_AEAD_SET_IVLEN result.
static int evp_start(evp_ctx& x, bool enc, const std::uint8_t* key, const bytes& iv) {
    EVP_CipherInit_ex(x.p, EVP_aes_128_gcm(), nullptr, nullptr, nullptr, enc);
    const int r = EVP_CIPHER_CTX_ctrl(x.p, EVP_CTRL_AEAD_SET_IVLEN,
                                      static_cast<int>(iv.size()), nullptr);
    if (r == 1)
        EVP_CipherInit_ex(x.p, nullptr, nullptr, key, iv.data(), enc);
    return r;
}

static void evp_feed(evp_ctx& x, const bytes& a, const bytes& in, std::uint8_t* out) {
    int n = 0;
    if (!a.empty())
        EVP_CipherUpdate(x.p, nullptr, &n, a.data(), static_cast<int>(a.size()));
    if (!in.empty())
        EVP_CipherUpdate(x.p, out, &n, in.data(), static_cast<int>(in.size()));
}

// Feeds in as two calls, bytes [0, cut) and [cut, size); cut = 0 is one call.
// out = nullptr makes both calls AAD.
static void evp_feed_split(evp_ctx& x, const bytes& in, std::size_t cut, std::uint8_t* out) {
    int n = 0;
    if (cut > 0)
        EVP_CipherUpdate(x.p, out, &n, in.data(), static_cast<int>(cut));
    EVP_CipherUpdate(x.p, out ? out + cut : nullptr, &n, in.data() + cut,
                     static_cast<int>(in.size() - cut));
}

// Encrypts with the AAD split at a_cut and the plaintext split at p_cut.
static void evp_encrypt_split(const std::uint8_t* key, const bytes& iv, const bytes& a,
                              std::size_t a_cut, const bytes& p, std::size_t p_cut,
                              bytes& c, std::uint8_t* tag) {
    evp_ctx x;
    c.assign(p.size(), 0);
    evp_start(x, true, key, iv);
    evp_feed_split(x, a, a_cut, nullptr);
    evp_feed_split(x, p, p_cut, c.data());
    int n = 0;
    EVP_EncryptFinal_ex(x.p, c.data() + c.size(), &n);
    EVP_CIPHER_CTX_ctrl(x.p, EVP_CTRL_AEAD_GET_TAG, 16, tag);
}

// Encrypts and asks for a t_len-byte tag; returns the GET_TAG result.
static int evp_encrypt(const std::uint8_t* key, const bytes& iv, const bytes& a,
                       const bytes& p, bytes& c, std::uint8_t* tag, int t_len) {
    evp_ctx x;
    c.assign(p.size(), 0);
    evp_start(x, true, key, iv);
    evp_feed(x, a, p, c.data());
    int n = 0;
    EVP_EncryptFinal_ex(x.p, c.data() + c.size(), &n);
    return EVP_CIPHER_CTX_ctrl(x.p, EVP_CTRL_AEAD_GET_TAG, t_len, tag);
}

struct evp_result {
    int set_tag = 0;
    int final = 0;
};

// The usual EVP order: AAD, ciphertext (plaintext goes to out), set tag, final.
// t_len < 0 skips EVP_CTRL_AEAD_SET_TAG.
static evp_result evp_decrypt(const std::uint8_t* key, const bytes& iv, const bytes& a,
                              const bytes& c, const std::uint8_t* tag, int t_len,
                              std::uint8_t* out) {
    evp_ctx x;
    evp_result r;
    evp_start(x, false, key, iv);
    evp_feed(x, a, c, out);
    if (t_len >= 0) {
        r.set_tag = EVP_CIPHER_CTX_ctrl(x.p, EVP_CTRL_AEAD_SET_TAG, t_len,
                                        const_cast<std::uint8_t*>(tag));
        if (r.set_tag != 1)
            return r;
    }
    int n = 0;
    r.final = EVP_DecryptFinal_ex(x.p, out + c.size(), &n);
    return r;
}

// Part 5 receivers get C and the t_len tag bytes that arrived. The broken one
// lets the message choose the tag length; the strict one fixes t = 16.
static bool receive_broken(const std::uint8_t* key, const bytes& iv, const bytes& a,
                           const bytes& c, const std::uint8_t* tag, int t_len) {
    bytes out(c.size() + 16);
    return evp_decrypt(key, iv, a, c, tag, t_len, out.data()).final == 1;
}

static bool receive_strict(const std::uint8_t* key, const bytes& iv, const bytes& a,
                           const bytes& c, const std::uint8_t* tag, int t_len) {
    return t_len == 16 && receive_broken(key, iv, a, c, tag, t_len);
}

static std::string list(const std::vector<int>& v) {
    std::string s;
    for (int x : v)
        s += (s.empty() ? "" : " ") + std::to_string(x);
    return s.empty() ? "none" : s;
}

int main() {
    std::uint8_t key[16];
    for (int i = 0; i < 16; ++i)
        key[i] = static_cast<std::uint8_t>(i);
    const bytes iv = {0xca, 0xfe, 0xba, 0xbe, 0xfa, 0xce, 0xdb, 0xad, 0xde, 0xca, 0xf8, 0x88};
    const bytes a = {0x17, 0x03, 0x03, 0x00, 0x2d};
    const std::string msg = "amount=100&to=bob&note=hello!";
    const bytes p(msg.begin(), msg.end());
    const std::size_t digit = msg.find("100");
    const aes k(key, 16);

    std::printf("key %s  IV %s\n", hex(key, 16).c_str(), hex(iv).c_str());
    std::printf("A (%zu bytes) %s  P (%zu bytes) \"%s\"\n", a.size(), hex(a).c_str(),
                p.size(), msg.c_str());

    // Part 1: the tag from the building blocks of Algorithm 4.
    bytes c(p.size());
    std::uint8_t tag[17] = {};
    gcm::encrypt(k, iv.data(), iv.size(), a.data(), a.size(), p.data(), p.size(), c.data(),
                 tag);
    const gcm::block h = gcm::hash_subkey(k);
    const gcm::block j = gcm::j0(h, iv.data(), iv.size());
    const gcm::block ekj = k.encrypt(j);
    const gcm::block s = gcm::s_value(h, a.data(), a.size(), c.data(), c.size());
    gcm::block full{};
    for (int i = 0; i < 16; ++i)
        full[i] = ekj[i] ^ s[i];
    bytes c_evp;
    std::uint8_t tag_evp[16];
    evp_encrypt(key, iv, a, p, c_evp, tag_evp, 16);
    std::printf("\n[1] tag = E_K(J0) ^ S\n");
    std::printf("C        = %s\n", hex(c).c_str());
    std::printf("H        = %s\n", hex(h).c_str());
    std::printf("J0       = %s\n", hex(j).c_str());
    std::printf("E_K(J0)  = %s\n", hex(ekj).c_str());
    std::printf("S        = %s\n", hex(s).c_str());
    std::printf("E_K(J0)^S= %s\n", hex(full).c_str());
    std::printf("gcm::encrypt tag: %s, OpenSSL C and GET_TAG 16: %s\n",
                gcm::tags_equal(tag, full.data(), 16) ? "equal" : "DIFFERENT",
                gcm::tags_equal(tag_evp, full.data(), 16) && c_evp == c ? "equal" : "DIFFERENT");
    for (int t : {16, 15, 14, 13, 12, 8, 4}) {
        std::uint8_t t_evp[16], t_ref[16];
        bytes c2(p.size());
        evp_encrypt(key, iv, a, p, c_evp, t_evp, t);
        gcm::encrypt(k, iv.data(), iv.size(), a.data(), a.size(), p.data(), p.size(),
                     c2.data(), t_ref, t);
        const bool ok = gcm::tags_equal(t_evp, full.data(), t) &&
                        gcm::tags_equal(t_ref, full.data(), t);
        std::printf("t = %2d  %-32s  OpenSSL and gcm::encrypt = first %d bytes: %s\n", t,
                    hex(full.data(), t).c_str(), t, ok ? "yes" : "NO");
    }

    // Part 2: each change, checked by gcm::decrypt and by EVP.
    std::printf("\n[2] change                      gcm::decrypt  EVP_DecryptFinal_ex\n");
    struct variant {
        const char* name;
        bytes iv, a, c, t;
    };
    const bytes t16(tag, tag + 16);
    std::vector<variant> vs(7, variant{"", iv, a, c, t16});
    vs[0].name = "unchanged";
    vs[1].name = "C: one bit flipped ('1'->'9')";
    vs[1].c[digit] ^= 0x08;
    vs[2].name = "A: one bit flipped";
    vs[2].a[4] ^= 0x01;
    vs[3].name = "T: one bit flipped";
    vs[3].t[15] ^= 0x01;
    vs[4].name = "IV: one bit flipped";
    vs[4].iv[11] ^= 0x01;
    vs[5].name = "C: last byte removed";
    vs[5].c.pop_back();
    vs[6].name = "A: empty instead of 5 bytes";
    vs[6].a.clear();
    for (const variant& v : vs) {
        bytes out(v.c.size() + 16);
        const bool ok = gcm::decrypt(k, v.iv.data(), v.iv.size(), v.a.data(), v.a.size(),
                                     v.c.data(), v.c.size(), v.t.data(), 16, out.data());
        const evp_result r = evp_decrypt(key, v.iv, v.a, v.c, v.t.data(), 16, out.data());
        std::printf("    %-30s %-13s %d\n", v.name, ok ? "P" : "FAIL", r.final);
    }

    // Part 3: the output buffers after the failed check of the flipped C.
    bytes out_evp(c.size() + 16, '.');
    bytes out_ref(c.size(), '.');
    const evp_result r3 = evp_decrypt(key, iv, a, vs[1].c, tag, 16, out_evp.data());
    out_evp.resize(c.size());
    const bool ok3 = gcm::decrypt(k, iv.data(), iv.size(), a.data(), a.size(), vs[1].c.data(),
                                  vs[1].c.size(), tag, 16, out_ref.data());
    std::printf("\n[3] after the flipped C fails (output buffers filled with '.')\n");
    std::printf("EVP_DecryptUpdate wrote \"%s\", then EVP_DecryptFinal_ex = %d\n",
                text(out_evp).c_str(), r3.final);
    std::printf("gcm::decrypt = %s, buffer \"%s\"\n", ok3 ? "P" : "FAIL", text(out_ref).c_str());

    // Part 4: OpenSSL parameter checks.
    std::printf("\n[4] OpenSSL parameter checks (L in bytes)\n");
    std::vector<int> set_ok, final_ok, allowed, get_ok;
    for (int len = 0; len <= 17; ++len) {
        bytes out(c.size() + 16);
        const evp_result r = evp_decrypt(key, iv, a, c, tag, len, out.data());
        if (r.set_tag == 1)
            set_ok.push_back(len);
        if (r.set_tag == 1 && r.final == 1)
            final_ok.push_back(len);
        if (gcm::tag_len_allowed(len))
            allowed.push_back(len);
    }
    std::printf("decrypt SET_TAG L=0..17 accepted: %s\n", list(set_ok).c_str());
    std::printf("  of those, Final_ex = 1 with the first L tag bytes: %s\n",
                list(final_ok).c_str());
    std::printf("  gcm::tag_len_allowed (SP 800-38D 5.2.1.2): %s\n", list(allowed).c_str());
    {
        evp_ctx x;
        bytes c4(p.size());
        evp_start(x, true, key, iv);
        evp_feed(x, a, p, c4.data());
        std::uint8_t early[16];
        const int before = EVP_CIPHER_CTX_ctrl(x.p, EVP_CTRL_AEAD_GET_TAG, 16, early);
        int n = 0;
        EVP_EncryptFinal_ex(x.p, c4.data() + c4.size(), &n);
        for (int len = 0; len <= 17; ++len) {
            std::uint8_t t[17] = {};
            if (EVP_CIPHER_CTX_ctrl(x.p, EVP_CTRL_AEAD_GET_TAG, len, t) == 1 &&
                gcm::tags_equal(t, full.data(), len))
                get_ok.push_back(len);
        }
        std::printf("encrypt GET_TAG L=0..17 accepted (= first L bytes): %s\n",
                    list(get_ok).c_str());
        std::printf("encrypt GET_TAG 16 before EVP_EncryptFinal_ex: %d\n", before);
    }
    {
        bytes out(c.size() + 16);
        const evp_result r = evp_decrypt(key, iv, a, c, nullptr, -1, out.data());
        std::printf("decrypt with no SET_TAG: EVP_DecryptFinal_ex = %d\n", r.final);
    }
    std::string iv_line;
    for (int n : {0, 1, 12, 16, 128, 129, 1024}) {
        bytes iv_n(n);
        for (int i = 0; i < n; ++i)
            iv_n[i] = iv[i % 12];
        bytes c_n;
        std::uint8_t t_n[16];
        evp_ctx probe;
        const int r = evp_start(probe, true, key, iv_n);
        iv_line += " " + std::to_string(n) + ":";
        if (r != 1) {
            iv_line += "refused";
            continue;
        }
        evp_encrypt(key, iv_n, a, p, c_n, t_n, 16);
        bytes c_ref(p.size());
        std::uint8_t t_ref[16];
        gcm::encrypt(k, iv_n.data(), iv_n.size(), a.data(), a.size(), p.data(), p.size(),
                     c_ref.data(), t_ref);
        iv_line += gcm::tags_equal(t_n, t_ref, 16) && c_n == c_ref ? "same" : "DIFF";
    }
    std::printf("SET_IVLEN n, tag vs gcm:%s\n", iv_line.c_str());

    // Part 5: the receiver takes the tag length from the message.
    std::mt19937_64 rng(38);
    const int keys = 1000;
    long forged = 0, tries_sum = 0, tries_max = 0, keys_one_value = 0;
    std::uint8_t key0[16], tag0[16], forged0 = 0;
    bytes iv0, c0;
    for (int run = 0; run < keys; ++run) {
        std::uint8_t kr[16], tr[16];
        bytes ivr(12), cr;
        for (auto& b : kr)
            b = static_cast<std::uint8_t>(rng());
        for (auto& b : ivr)
            b = static_cast<std::uint8_t>(rng());
        evp_encrypt(kr, ivr, a, p, cr, tr, 16);
        cr[digit] ^= '1' ^ '9';
        int hits = 0, first = 0;
        for (int v = 0; v < 256; ++v) {
            const std::uint8_t guess = static_cast<std::uint8_t>(v);
            if (receive_broken(kr, ivr, a, cr, &guess, 1) && ++hits == 1)
                first = v + 1;
        }
        if (hits >= 1) {
            ++forged;
            tries_sum += first;
            tries_max = std::max<long>(tries_max, first);
        }
        if (hits == 1)
            ++keys_one_value;
        if (run == 0) {
            std::copy(kr, kr + 16, key0);
            std::copy(tr, tr + 16, tag0);
            iv0 = ivr;
            c0 = cr;
            forged0 = static_cast<std::uint8_t>(first - 1);
        }
    }
    bytes p0(c0.size() + 16);
    evp_decrypt(key0, iv0, a, c0, &forged0, 1, p0.data());
    p0.resize(c0.size());
    std::printf("\n[5] C changed '100'->'900', attacker sends 1 tag byte, tries 0..255\n");
    std::printf("L = tag bytes received: forged %ld/%d keys, one accepted byte"
                " value for %ld keys\n", forged, keys, keys_one_value);
    std::printf("  tries until accepted: mean %.1f, max %ld\n",
                static_cast<double>(tries_sum) / keys, tries_max);
    std::printf("  key 1: tag byte %02x accepted, plaintext \"%s\"\n", forged0,
                text(p0).c_str());
    const aes k0(key0, 16);
    int strict_evp = 0, strict_ref = 0;
    for (int v = 0; v < 256; ++v) {
        const std::uint8_t guess = static_cast<std::uint8_t>(v);
        if (receive_strict(key0, iv0, a, c0, &guess, 1))
            ++strict_evp;
        std::uint8_t t[16];
        std::copy(tag0, tag0 + 16, t);
        t[0] = guess;
        bytes out(c0.size());
        if (gcm::decrypt(k0, iv0.data(), 12, a.data(), a.size(), c0.data(), c0.size(), t, 16,
                         out.data()))
            ++strict_ref;
    }
    std::printf("receiver requires L == 16: %d/256 one-byte tags accepted (key 1)\n",
                strict_evp);
    std::printf("gcm::decrypt t = 16, byte 0 = guess, bytes 1..15 from the real tag:"
                " %d/256 accepted\n", strict_ref);

    // Part 6: the part 1 message, with the AAD or the data split over two calls.
    std::printf("\n[6] part 1 message, input split over two calls\n");
    for (const auto& cut : {std::pair<std::size_t, std::size_t>{3, 0}, {0, 10}}) {
        bytes c6;
        std::uint8_t t6[16];
        evp_encrypt_split(key, iv, a, cut.first, p, cut.second, c6, t6);
        const char* what = cut.first > 0 ? "AAD 3+2 bytes, data 29" : "AAD 5 bytes, data 10+19";
        std::printf("EVP %-24s: C and tag = part 1: %s\n", what,
                    c6 == c && gcm::tags_equal(t6, full.data(), 16) ? "yes" : "no");
    }
    gcm::ghash g6(h);
    g6.update(a.data(), 3);
    g6.update(a.data() + 3, 2);
    g6.update(c.data(), c.size());
    g6.block_in(gcm::lengths(a.size(), c.size()));
    std::printf("gcm::ghash A as 3+2 bytes: S = %s = part 1 S: %s\n", hex(g6.y).c_str(),
                g6.y == s ? "yes" : "no");
    for (bool enc : {true, false}) {
        evp_ctx x;
        bytes out(p.size());
        evp_start(x, enc, key, iv);
        evp_feed(x, a, enc ? p : c, out.data());
        int n = 0;
        const int r = EVP_CipherUpdate(x.p, nullptr, &n, a.data(), 1);
        std::printf("EVP_%sUpdate of 1 more AAD byte after the data: %d\n",
                    enc ? "Encrypt" : "Decrypt", r);
    }
    ERR_clear_error();
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra tag_check.cpp -o tag_check -lcrypto && ./tag_check
# -> key 000102030405060708090a0b0c0d0e0f  IV cafebabefacedbaddecaf888
# -> A (5 bytes) 170303002d  P (29 bytes) "amount=100&to=bob&note=hello!"
# ->
# -> [1] tag = E_K(J0) ^ S
# -> C        = e814a8c3eb83bc309a20effc32c7c288e42d564b2f8e8dcd54857a1457
# -> H        = c6a13b37878f5b826f4f8162a1c8d879
# -> J0       = cafebabefacedbaddecaf88800000001
# -> E_K(J0)  = a945054aec8b8f4e4bdfe17f0557f09a
# -> S        = c432746add3b150382fa9485c57f0ab0
# -> E_K(J0)^S= 6d77712031b09a4dc92575fac028fa2a
# -> gcm::encrypt tag: equal, OpenSSL C and GET_TAG 16: equal
# -> t = 16  6d77712031b09a4dc92575fac028fa2a  OpenSSL and gcm::encrypt = first 16 bytes: yes
# -> t = 15  6d77712031b09a4dc92575fac028fa    OpenSSL and gcm::encrypt = first 15 bytes: yes
# -> t = 14  6d77712031b09a4dc92575fac028      OpenSSL and gcm::encrypt = first 14 bytes: yes
# -> t = 13  6d77712031b09a4dc92575fac0        OpenSSL and gcm::encrypt = first 13 bytes: yes
# -> t = 12  6d77712031b09a4dc92575fa          OpenSSL and gcm::encrypt = first 12 bytes: yes
# -> t =  8  6d77712031b09a4d                  OpenSSL and gcm::encrypt = first 8 bytes: yes
# -> t =  4  6d777120                          OpenSSL and gcm::encrypt = first 4 bytes: yes
# ->
# -> [2] change                      gcm::decrypt  EVP_DecryptFinal_ex
# ->     unchanged                      P             1
# ->     C: one bit flipped ('1'->'9')  FAIL          0
# ->     A: one bit flipped             FAIL          0
# ->     T: one bit flipped             FAIL          0
# ->     IV: one bit flipped            FAIL          0
# ->     C: last byte removed           FAIL          0
# ->     A: empty instead of 5 bytes    FAIL          0
# ->
# -> [3] after the flipped C fails (output buffers filled with '.')
# -> EVP_DecryptUpdate wrote "amount=900&to=bob&note=hello!", then EVP_DecryptFinal_ex = 0
# -> gcm::decrypt = FAIL, buffer "............................."
# ->
# -> [4] OpenSSL parameter checks (L in bytes)
# -> decrypt SET_TAG L=0..17 accepted: 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16
# ->   of those, Final_ex = 1 with the first L tag bytes: 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16
# ->   gcm::tag_len_allowed (SP 800-38D 5.2.1.2): 4 8 12 13 14 15 16
# -> encrypt GET_TAG L=0..17 accepted (= first L bytes): 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16
# -> encrypt GET_TAG 16 before EVP_EncryptFinal_ex: 0
# -> decrypt with no SET_TAG: EVP_DecryptFinal_ex = 0
# -> SET_IVLEN n, tag vs gcm: 0:refused 1:same 12:same 16:same 128:same 129:refused 1024:refused
# ->
# -> [5] C changed '100'->'900', attacker sends 1 tag byte, tries 0..255
# -> L = tag bytes received: forged 1000/1000 keys, one accepted byte value for 1000 keys
# ->   tries until accepted: mean 126.7, max 256
# ->   key 1: tag byte 72 accepted, plaintext "amount=900&to=bob&note=hello!"
# -> receiver requires L == 16: 0/256 one-byte tags accepted (key 1)
# -> gcm::decrypt t = 16, byte 0 = guess, bytes 1..15 from the real tag: 0/256 accepted
# ->
# -> [6] part 1 message, input split over two calls
# -> EVP AAD 3+2 bytes, data 29  : C and tag = part 1: yes
# -> EVP AAD 5 bytes, data 10+19 : C and tag = part 1: yes
# -> gcm::ghash A as 3+2 bytes: S = 2326eb666738b0d7e4d786a7ad305a5b = part 1 S: no
# -> EVP_EncryptUpdate of 1 more AAD byte after the data: 0
# -> EVP_DecryptUpdate of 1 more AAD byte after the data: 0
```

</details>

- **Phần 1**: $S$ tính trên 4 block: AAD 5 byte thành 1 block, bản mã 29 byte thành 2 block, và block độ dài $[40]_{64} \,\|\, [232]_{64}$. $E_K(J_0) \oplus S$ = `6d777120…fa2a` là tag của cả `gcm::encrypt` lẫn OpenSSL. Tag $t$ byte của cả hai đều là $t$ byte đầu của tag đó.
- **Phần 2**: mọi thay đổi đều bị từ chối. Đổi IV thì $J_0$ đổi, nên cả mặt nạ lẫn keystream đều đổi. Bỏ byte cuối bản mã thì block cuối và $[\mathrm{len}(C)]_{64}$ đều đổi. AAD rỗng thì mất một block đầu vào GHASH và $[\mathrm{len}(A)]_{64}$ thành 0.

### 7.2. Giao diện EVP của OpenSSL

EVP là giao diện dạng luồng (streaming). `EVP_DecryptUpdate` trả bản rõ ngay khi dữ liệu tới, còn tag chỉ được kiểm ở `EVP_DecryptFinal_ex`. Phần 3 của Output cho thấy hệ quả: sau khi bản mã bị lật một bit, buffer đã chứa `amount=900&…` trước khi `EVP_DecryptFinal_ex` trả về 0. Bit `0x08` bị lật đổi `1` thành `9`. Hàm update của provider ghi bản rõ ra ngay ([ciphercommon_gcm.c dòng 416-419](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_gcm.c#L416-L419)), và chỉ kiểm tag ở nhánh final ([dòng 421-428](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_gcm.c#L421-L428)). Man page [EVP_EncryptInit(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/EVP_EncryptInit.pod#L1273-L1276) đặt trách nhiệm cho bên gọi: "If it does not indicate success, the authentication operation has failed and any output data MUST NOT be used as it is corrupted". `gcm::decrypt` thì không ghi gì vào buffer khi tag sai. [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 6 cho thấy cùng hiện tượng với EVP.

Vì dữ liệu tới từng đoạn, bản cài dạng luồng phải giữ thêm trạng thái ngoài $Y_i$: các byte của block AAD hay block dữ liệu chưa đủ 16 byte. `GCM128_CONTEXT` của OpenSSL đếm các byte đó trong `ares` (AAD) và `mres` (dữ liệu) ([modes.h dòng 132](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/crypto/modes.h#L132)). `CRYPTO_gcm128_aad` XOR phần AAD lẻ vào trạng thái mà chưa nhân với $H$, và lần gọi sau nối tiếp vào đúng block đó ([gcm128.c dòng 905-964](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/gcm128.c#L905-L964)). Chuỗi đầu vào GHASH đặt toàn bộ AAD trước bản mã, nên AAD tới sau dữ liệu bị từ chối. `CRYPTO_gcm128_aad` trả về -2 khi đã có dữ liệu ([dòng 919-920](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/gcm128.c#L919-L920)), và provider đổi lỗi đó thành giá trị 0 của `EVP_EncryptUpdate` hay `EVP_DecryptUpdate` ([ciphercommon_gcm_hw.c dòng 20-24](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_gcm_hw.c#L20-L24), [ciphercommon_gcm.c dòng 411-420](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_gcm.c#L411-L420)).

Phần 6 của Output cho thấy các điều trên. AAD chia thành 3 và 2 byte, hay dữ liệu chia thành 10 và 19 byte, vẫn cho đúng bản mã và tag của phần 1. Thêm 1 byte AAD sau dữ liệu thì cả `EVP_EncryptUpdate` lẫn `EVP_DecryptUpdate` trả về 0. `gcm::ghash::update` thì đệm sau mỗi lần gọi, nên AAD chia thành 3 và 2 byte cho một $S$ khác, vì GHASH nhận hai block AAD thay cho một.

Phần 4 cho thấy EVP để bên gọi tự quyết độ dài tag:

- Khi giải mã, `EVP_CTRL_AEAD_SET_TAG` nhận mọi độ dài từ 1 tới 16 byte, và với tiền tố đúng thì `EVP_DecryptFinal_ex` trả về 1. SP 800-38D chỉ cho 4, 8 và 12-16 byte. Provider chỉ từ chối độ dài 0 và độ dài lớn hơn 16 ([ciphercommon_gcm.c dòng 232-243](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_gcm.c#L232-L243)), và man page ghi "taglen must be between 1 and 16 inclusive" ([EVP_EncryptInit.pod dòng 1301-1306](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/EVP_EncryptInit.pod#L1301-L1306)).
- Khi mã hóa, `EVP_CTRL_AEAD_GET_TAG` cũng nhận 1 tới 16 byte. Gọi nó trước `EVP_EncryptFinal_ex` thì nhận 0, vì tag chưa được tính.
- Giải mã mà không đặt tag thì `EVP_DecryptFinal_ex` trả về 0: "The tag must be set before actually decrypting data" ([dòng 421-424](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_gcm.c#L421-L424)).
- IV dài 0 byte hay trên 128 byte bị từ chối ([dòng 245-256](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_gcm.c#L245-L256)).

Phần 5 giả lập một bên nhận sai: nó đặt độ dài tag bằng số byte tag nhận được. Kẻ tấn công đổi `100` thành `900` bằng cách lật một bit bản mã, gửi đúng 1 byte tag, và thử lần lượt 256 giá trị. Byte tag đúng là byte đầu của $E_K(J_0) \oplus S'$, với $S'$ là GHASH của bản mã đã sửa. Kẻ tấn công không biết $E_K(J_0)$, nên với hắn byte này phân bố đều, và mỗi lần thử đúng với xác suất 1/256. Lab giả thành công với 1000/1000 khóa. Số lần thử trung bình là 126.7, gần kỳ vọng $(1 + 256)/2 = 128.5$, và nhiều nhất là 256. Bên nhận đòi đúng 16 byte, theo bước 1 của thuật toán 5, thì từ chối cả 256 lần thử.

> Với EVP, bên nhận phải tự kiểm độ dài tag bằng $t$ của giao thức trước khi gọi `EVP_CTRL_AEAD_SET_TAG`, và chỉ dùng bản rõ sau khi `EVP_DecryptFinal_ex` trả về 1.

Với CCM, OpenSSL báo kết quả kiểm tag ở chỗ khác: `EVP_DecryptUpdate` mang dữ liệu trả về kết quả đó, còn `EVP_DecryptFinal_ex` trả về 1 cả khi tag sai ([aes-ccm.md](../aes-ccm/aes-ccm.md) mục 6.2).

## 8. Kiểm với vector chuẩn

CAVP (Cryptographic Algorithm Validation Program) của NIST phát hành bộ vector GCM trong file `gcmtestvectors.zip`. File `gcmEncryptExtIV*.rsp` cho khóa, IV, bản rõ và AAD, và bản cài phải ra đúng bản mã và tag. "ExtIV" nghĩa là IV do bên ngoài đưa vào, không do bản cài tự sinh ([GCMVS mục 6.2.1](https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/mac/gcmvs.pdf#page=8)). File `gcmDecrypt*.rsp` thử phía giải mã. [GCMVS mục 6.2.2](https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/mac/gcmvs.pdf#page=9) mô tả cách sinh: "the GCMVS will modify one variable value to introduce an error. Errors will be introduced in either the ciphertext (CT) or the Tag. Approximately half of the cases will be correct". Vector sai có dòng `FAIL` thay cho dòng `PT = …`.

Bộ vector có sáu file: ba file mã hóa và ba file giải mã, mỗi loại một file cho khóa 128, 192 và 256 bit. Mỗi file có 525 nhóm tham số: 3 độ dài IV (8, 96 và 1024 bit), 5 độ dài bản rõ, 5 độ dài AAD và 7 độ dài tag. Mỗi nhóm có 15 vector, nên mỗi file có 7875 vector. Chương trình dưới đây chạy cả sáu file qua gcm.hpp và qua OpenSSL EVP, đếm theo file, theo độ dài IV và theo độ dài tag. Sau đó nó so gcm.hpp với OpenSSL trên 10000 đầu vào ngẫu nhiên:

<details>
<summary>Code</summary>

```cpp
// Runs gcm.hpp and OpenSSL on every vector of the NIST CAVP GCM response files
// (gcmEncryptExtIV and gcmDecrypt, keys of 128/192/256 bits), including the
// decryption vectors marked FAIL, then compares gcm.hpp with OpenSSL on
// random inputs beyond the vectors.
//   g++ -std=c++17 -O2 -Wall -Wextra cavp.cpp -o cavp -lcrypto && ./cavp

#include "code/gcm.hpp"

#include <openssl/evp.h>

#include <cstdio>
#include <fstream>
#include <random>
#include <string>
#include <vector>

using bytes = std::vector<std::uint8_t>;

// One vector with the section header it sits under (lengths in bits).
struct vec {
    int keylen = 0, ivlen = 0, ptlen = 0, aadlen = 0, taglen = 0;
    bytes key, iv, pt, aad, ct, tag;
    bool has_pt = false, fail = false;
};

bytes unhex(const std::string& s) {
    bytes out;
    for (std::size_t i = 0; i + 1 < s.size(); i += 2)
        out.push_back(static_cast<std::uint8_t>(std::stoi(s.substr(i, 2), nullptr, 16)));
    return out;
}

// Reads "[Name = n]" headers and "Name = hex" fields; FAIL alone on a line
// marks a decryption vector whose tag must not verify.
std::vector<vec> parse(const std::string& path, int& sections) {
    std::ifstream in(path);
    std::vector<vec> out;
    vec head;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line == "FAIL") {
            out.back().fail = true;
            continue;
        }
        const std::size_t eq = line.find(" = ");
        if (eq == std::string::npos)
            continue;
        if (line[0] == '[') {
            const std::string name = line.substr(1, eq - 1);
            const int n = std::stoi(line.substr(eq + 3));
            if (name == "Keylen") head.keylen = n;
            if (name == "IVlen") head.ivlen = n;
            if (name == "PTlen") head.ptlen = n;
            if (name == "AADlen") head.aadlen = n;
            if (name == "Taglen") {
                head.taglen = n;
                ++sections;
            }
            continue;
        }
        const std::string name = line.substr(0, eq);
        const bytes value = unhex(line.substr(eq + 3));
        if (name == "Count") {
            out.push_back(head);
            continue;
        }
        vec& v = out.back();
        if (name == "Key") v.key = value;
        if (name == "IV") v.iv = value;
        if (name == "AAD") v.aad = value;
        if (name == "CT") v.ct = value;
        if (name == "Tag") v.tag = value;
        if (name == "PT") {
            v.pt = value;
            v.has_pt = true;
        }
    }
    return out;
}

bool lengths_ok(const vec& v) {
    const auto bits = [](const bytes& b) { return static_cast<int>(b.size() * 8); };
    const bool pt_ok = v.fail ? !v.has_pt : v.has_pt && bits(v.pt) == v.ptlen;
    return pt_ok && bits(v.key) == v.keylen && bits(v.iv) == v.ivlen &&
           bits(v.aad) == v.aadlen && bits(v.ct) == v.ptlen && bits(v.tag) == v.taglen;
}

const EVP_CIPHER* cipher(std::size_t key_bytes) {
    if (key_bytes == 16)
        return EVP_aes_128_gcm();
    if (key_bytes == 24)
        return EVP_aes_192_gcm();
    return EVP_aes_256_gcm();
}

// OpenSSL GCM encryption: C and the first t_len bytes of the tag.
void ossl_encrypt(const bytes& key, const bytes& iv, const bytes& a, const bytes& p,
                  bytes& c, bytes& tag, std::size_t t_len) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    int n = 0;
    c.assign(p.size(), 0);
    tag.assign(t_len, 0);
    EVP_EncryptInit_ex(ctx, cipher(key.size()), nullptr, nullptr, nullptr);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, static_cast<int>(iv.size()), nullptr);
    EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), iv.data());
    EVP_EncryptUpdate(ctx, nullptr, &n, a.data(), static_cast<int>(a.size()));
    EVP_EncryptUpdate(ctx, c.data(), &n, p.data(), static_cast<int>(p.size()));
    EVP_EncryptFinal_ex(ctx, c.data() + p.size(), &n);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, static_cast<int>(t_len), tag.data());
    EVP_CIPHER_CTX_free(ctx);
}

// OpenSSL GCM decryption: true when the t_len-byte tag verifies.
bool ossl_decrypt(const bytes& key, const bytes& iv, const bytes& a, const bytes& c,
                  const bytes& tag, bytes& p) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    int n = 0;
    p.assign(c.size(), 0);
    bytes t = tag;
    EVP_DecryptInit_ex(ctx, cipher(key.size()), nullptr, nullptr, nullptr);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, static_cast<int>(iv.size()), nullptr);
    EVP_DecryptInit_ex(ctx, nullptr, nullptr, key.data(), iv.data());
    EVP_DecryptUpdate(ctx, nullptr, &n, a.data(), static_cast<int>(a.size()));
    EVP_DecryptUpdate(ctx, p.data(), &n, c.data(), static_cast<int>(c.size()));
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, static_cast<int>(t.size()), t.data());
    const bool ok = EVP_DecryptFinal_ex(ctx, p.data() + c.size(), &n) > 0;
    EVP_CIPHER_CTX_free(ctx);
    return ok;
}

void hpp_encrypt(const bytes& key, const bytes& iv, const bytes& a, const bytes& p,
                 bytes& c, bytes& tag, std::size_t t_len) {
    const aes k(key.data(), key.size());
    c.assign(p.size(), 0);
    tag.assign(t_len, 0);
    gcm::encrypt(k, iv.data(), iv.size(), a.data(), a.size(), p.data(), p.size(), c.data(),
                 tag.data(), t_len);
}

bool hpp_decrypt(const bytes& key, const bytes& iv, const bytes& a, const bytes& c,
                 const bytes& tag, bytes& p) {
    const aes k(key.data(), key.size());
    p.assign(c.size(), 0);
    return gcm::decrypt(k, iv.data(), iv.size(), a.data(), a.size(), c.data(), c.size(),
                        tag.data(), tag.size(), p.data());
}

int main() {
    const char* enc_files[] = {"gcmEncryptExtIV128.rsp", "gcmEncryptExtIV192.rsp",
                               "gcmEncryptExtIV256.rsp"};
    const char* dec_files[] = {"gcmDecrypt128.rsp", "gcmDecrypt192.rsp", "gcmDecrypt256.rsp"};
    int total = 0, total_sections = 0, total_len_ok = 0, total_hpp = 0, total_ossl = 0;

    std::printf("encrypt files: C and T (Taglen/8 bytes) equal to the file\n");
    std::printf("  file                    sections  vectors  lengths ok    gcm.hpp    OpenSSL\n");
    const int iv_bits[] = {8, 96, 1024};
    const int tag_bits[] = {32, 64, 96, 104, 112, 120, 128};
    int iv_n[3] = {}, iv_hpp[3] = {}, iv_ossl[3] = {};
    int tag_n[7] = {}, tag_hpp[7] = {}, tag_ossl[7] = {};
    for (const char* f : enc_files) {
        int sections = 0, len_ok = 0, hpp = 0, ossl = 0;
        const std::vector<vec> vs = parse(f, sections);
        for (const vec& v : vs) {
            len_ok += lengths_ok(v);
            const std::size_t t_len = v.taglen / 8;
            bytes c, tag;
            hpp_encrypt(v.key, v.iv, v.aad, v.pt, c, tag, t_len);
            const bool h = c == v.ct && tag == v.tag;
            ossl_encrypt(v.key, v.iv, v.aad, v.pt, c, tag, t_len);
            const bool o = c == v.ct && tag == v.tag;
            hpp += h;
            ossl += o;
            for (int i = 0; i < 3; ++i)
                if (v.ivlen == iv_bits[i]) {
                    ++iv_n[i];
                    iv_hpp[i] += h;
                    iv_ossl[i] += o;
                }
            for (int i = 0; i < 7; ++i)
                if (v.taglen == tag_bits[i]) {
                    ++tag_n[i];
                    tag_hpp[i] += h;
                    tag_ossl[i] += o;
                }
        }
        const int n = static_cast<int>(vs.size());
        std::printf("  %-22s %9d %8d  %5d/%-5d %5d/%-5d %4d/%d\n", f, sections, n, len_ok, n,
                    hpp, n, ossl, n);
        total += n;
        total_sections += sections;
        total_len_ok += len_ok;
        total_hpp += hpp;
        total_ossl += ossl;
    }
    const char* j0_rule[] = {"J0 = GHASH(IV || 0^(s+64) || [len(IV)]_64)",
                             "J0 = IV || 0^31 || 1",
                             "J0 = GHASH(IV || 0^(s+64) || [len(IV)]_64)"};
    std::printf("  by IV length, 3 files\n");
    for (int i = 0; i < 3; ++i)
        std::printf("    IV %4d bits  %-42s %5d/%-5d %4d/%d\n", iv_bits[i], j0_rule[i],
                    iv_hpp[i], iv_n[i], iv_ossl[i], iv_n[i]);
    std::printf("  by tag length, 3 files: Taglen  ");
    for (int i = 0; i < 7; ++i)
        std::printf("%5d", tag_bits[i]);
    std::printf("\n    vectors                       ");
    for (int i = 0; i < 7; ++i)
        std::printf("%5d", tag_n[i]);
    std::printf("\n    gcm.hpp equal                 ");
    for (int i = 0; i < 7; ++i)
        std::printf("%5d", tag_hpp[i]);
    std::printf("\n    OpenSSL equal                 ");
    for (int i = 0; i < 7; ++i)
        std::printf("%5d", tag_ossl[i]);
    std::printf("\n");

    std::printf("decrypt files: FAIL rejected, the others accepted with PT equal\n");
    std::printf("  file                    sections  vectors  lengths ok  "
                "FAIL rejected  valid ok   OpenSSL\n");
    for (const char* f : dec_files) {
        int sections = 0, len_ok = 0, nfail = 0, rejected = 0, accepted = 0, ossl = 0;
        const std::vector<vec> vs = parse(f, sections);
        for (const vec& v : vs) {
            len_ok += lengths_ok(v);
            nfail += v.fail;
            bytes p;
            const bool h = hpp_decrypt(v.key, v.iv, v.aad, v.ct, v.tag, p);
            if (v.fail)
                rejected += !h;
            else
                accepted += h && p == v.pt;
            const bool o = ossl_decrypt(v.key, v.iv, v.aad, v.ct, v.tag, p);
            ossl += v.fail ? !o : o && p == v.pt;
        }
        const int n = static_cast<int>(vs.size());
        const int nvalid = n - nfail;
        std::printf("  %-22s %9d %8d  %5d/%-5d %7d/%-5d %4d/%-5d %4d/%d\n", f, sections, n,
                    len_ok, n, rejected, nfail, accepted, nvalid, ossl, n);
        total += n;
        total_sections += sections;
        total_len_ok += len_ok;
        total_hpp += rejected + accepted;
        total_ossl += ossl;
    }

    std::mt19937_64 rng(20261117);
    const auto uni = [&rng](int lo, int hi) {
        return std::uniform_int_distribution<int>(lo, hi)(rng);
    };
    const int cases = 10000;
    int iv12 = 0, enc_eq = 0, dec_ok = 0;
    for (int i = 0; i < cases; ++i) {
        const int key_sizes[] = {16, 24, 32};
        bytes key(key_sizes[uni(0, 2)]);
        bytes iv(i % 2 == 0 ? 12 : uni(1, 128));
        bytes a(uni(0, 100));
        bytes p(uni(0, 1000));
        for (bytes* b : {&key, &iv, &a, &p})
            for (auto& x : *b)
                x = static_cast<std::uint8_t>(uni(0, 255));
        iv12 += iv.size() == 12;
        bytes c1, t1, c2, t2, back;
        hpp_encrypt(key, iv, a, p, c1, t1, 16);
        ossl_encrypt(key, iv, a, p, c2, t2, 16);
        enc_eq += c1 == c2 && t1 == t2;
        dec_ok += hpp_decrypt(key, iv, a, c2, t2, back) && back == p;
    }
    std::printf("random: %d cases, seed 20261117, key 16/24/32 bytes, A 0-100, P 0-1000 bytes\n",
                cases);
    std::printf("  IV of 12 bytes in %d cases, of other lengths 1-128 bytes in %d\n", iv12,
                cases - iv12);
    std::printf("  gcm::encrypt == OpenSSL (C and 16-byte tag)        %5d/%d\n", enc_eq, cases);
    std::printf("  gcm::decrypt accepts OpenSSL's C and tag, P back   %5d/%d\n", dec_ok, cases);
    std::printf("total: %d vectors, lengths ok %d/%d, gcm.hpp %d/%d, OpenSSL %d/%d\n", total,
                total_len_ok, total, total_hpp, total, total_ossl, total);
    std::printf("       %d random cases, encrypt equal %d/%d, decrypt ok %d/%d\n", cases,
                enc_eq, cases, dec_ok, cases);
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/mac/gcmtestvectors.zip
unzip -q gcmtestvectors.zip
g++ -std=c++17 -O2 -Wall -Wextra cavp.cpp -o cavp -lcrypto && ./cavp
# -> encrypt files: C and T (Taglen/8 bytes) equal to the file
# ->   file                    sections  vectors  lengths ok    gcm.hpp    OpenSSL
# ->   gcmEncryptExtIV128.rsp       525     7875   7875/7875   7875/7875  7875/7875
# ->   gcmEncryptExtIV192.rsp       525     7875   7875/7875   7875/7875  7875/7875
# ->   gcmEncryptExtIV256.rsp       525     7875   7875/7875   7875/7875  7875/7875
# ->   by IV length, 3 files
# ->     IV    8 bits  J0 = GHASH(IV || 0^(s+64) || [len(IV)]_64)  7875/7875  7875/7875
# ->     IV   96 bits  J0 = IV || 0^31 || 1                        7875/7875  7875/7875
# ->     IV 1024 bits  J0 = GHASH(IV || 0^(s+64) || [len(IV)]_64)  7875/7875  7875/7875
# ->   by tag length, 3 files: Taglen     32   64   96  104  112  120  128
# ->     vectors                        3375 3375 3375 3375 3375 3375 3375
# ->     gcm.hpp equal                  3375 3375 3375 3375 3375 3375 3375
# ->     OpenSSL equal                  3375 3375 3375 3375 3375 3375 3375
# -> decrypt files: FAIL rejected, the others accepted with PT equal
# ->   file                    sections  vectors  lengths ok  FAIL rejected  valid ok   OpenSSL
# ->   gcmDecrypt128.rsp            525     7875   7875/7875     4011/4011  3864/3864  7875/7875
# ->   gcmDecrypt192.rsp            525     7875   7875/7875     3978/3978  3897/3897  7875/7875
# ->   gcmDecrypt256.rsp            525     7875   7875/7875     3919/3919  3956/3956  7875/7875
# -> random: 10000 cases, seed 20261117, key 16/24/32 bytes, A 0-100, P 0-1000 bytes
# ->   IV of 12 bytes in 5036 cases, of other lengths 1-128 bytes in 4964
# ->   gcm::encrypt == OpenSSL (C and 16-byte tag)        10000/10000
# ->   gcm::decrypt accepts OpenSSL's C and tag, P back   10000/10000
# -> total: 47250 vectors, lengths ok 47250/47250, gcm.hpp 47250/47250, OpenSSL 47250/47250
# ->        10000 random cases, encrypt equal 10000/10000, decrypt ok 10000/10000
```

</details>

- **File mã hóa**: 7875/7875 vector trùng ở mỗi file, với cả gcm.hpp lẫn OpenSSL. Theo độ dài IV, mỗi độ dài có 7875 vector qua ba file. Vector IV 8 bit và 1024 bit dựng $J_0$ bằng GHASH. Theo độ dài tag, mỗi độ dài có 3375 vector, kể cả tag 32 và 64 bit.
- **File giải mã**: số vector FAIL là 4011, 3978 và 3919, khoảng nửa mỗi file như GCMVS ghi. gcm.hpp từ chối mọi vector FAIL và giải mã đúng mọi vector còn lại. OpenSSL cũng cho đúng kết quả trên 7875/7875 vector mỗi file.
- **Ngẫu nhiên**: vector CAVP ngắn. Header của các nhóm trong sáu file chỉ có năm độ dài bản rõ và năm độ dài AAD, dài nhất là 408 bit (51 byte) và 720 bit (90 byte), như lệnh dưới đây in ra. Phần ngẫu nhiên thử bản rõ tới 1000 byte, và gcm.hpp trùng OpenSSL ở 10000/10000 ca. 5036 ca có IV 12 byte, nhiều hơn một nửa vì nửa còn lại chọn ngẫu nhiên độ dài 1-128 byte và có lúc trúng 12.

<details>
<summary>Output</summary>

```bash
grep -h -o '^\[\(PTlen\|AADlen\) = [0-9]*\]' gcm*.rsp | sort -u -V
# -> [AADlen = 0]
# -> [AADlen = 128]
# -> [AADlen = 160]
# -> [AADlen = 384]
# -> [AADlen = 720]
# -> [PTlen = 0]
# -> [PTlen = 104]
# -> [PTlen = 128]
# -> [PTlen = 256]
# -> [PTlen = 408]
```

</details>

## 9. Dùng lại nonce

[SP 800-38D mục 8](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=26) ghi: "if even one IV is ever repeated, then the implementation may be vulnerable to the forgery attacks that are described in Ref [5] and summarized in Appendix A. In practice, this requirement is almost as important as the secrecy of the key". [RFC 5116 mục 5.1.1](https://www.rfc-editor.org/rfc/rfc5116#section-5.1.1) nói rõ hậu quả: "the attacker will be able to recover the internal hash key used to provide data integrity. Knowledge of this key makes subsequent forgeries trivial". Phần lộ XOR của hai bản rõ đã có ở [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 5. Mục này nói phần mất tính xác thực.

Xét hai message dùng chung nonce, tức chung IV của SP 800-38D, nên chung $J_0$ và chung mặt nạ $E_K(J_0)$. Cả hai có cùng AAD dài một block và bản mã dài một block. Đầu vào GHASH là ba block $A$, $C_i$, $L$, với $L$ là block độ dài, giống nhau ở hai message. Theo công thức ở mục 3:

$$
T_i = E_K(J_0) \oplus A H^{3} \oplus C_i H^{2} \oplus L H
$$

XOR hai tag thì $E_K(J_0)$, $A H^3$ và $L H$ triệt nhau:

$$
T_1 \oplus T_2 = (C_1 \oplus C_2) \bullet H^{2}
\qquad \Longrightarrow \qquad
H^{2} = (T_1 \oplus T_2) \bullet (C_1 \oplus C_2)^{-1}, \qquad H = (H^{2})^{2^{127}}
$$

Kẻ tấn công biết $C_1$, $C_2$, $T_1$, $T_2$, nên tính được vế phải. Hai phép tính cần thêm đều là lũy thừa:

- **Nghịch đảo**: mọi phần tử khác 0 của $GF(2^{128})$ có nghịch đảo. $2^{128} - 1$ phần tử khác 0 cùng phép nhân tạo thành một nhóm, gọi là nhóm nhân (multiplicative group). Theo định lý Lagrange, mọi $a \ne 0$ thỏa $a^{2^{128} - 1} = 1$. Nhân hai vế với $a^{-1}$ cho $a^{-1} = a^{2^{128} - 2}$. Ở đây $a = C_1 \oplus C_2$. Hai message dùng chung keystream, nên $C_1 \oplus C_2 = P_1 \oplus P_2$, khác 0 khi hai bản rõ khác nhau.
- **Căn bậc hai**: nhân hai vế của $a^{2^{128} - 1} = 1$ với $a$ cho $a^{2^{128}} = a$, đúng với mọi $a$, kể cả 0. Đặt $r = y^{2^{127}}$ thì $r^2 = y^{2^{128}} = y$, nên $r$ là một căn bậc hai của $y$. Trường có đặc số 2, nên $(r \oplus s)^2 = r^2 \oplus s^2$ (mục 6.2). Vì vậy $r^2 = s^2$ kéo theo $(r \oplus s)^2 = 0$, tức $r = s$: căn bậc hai là duy nhất.

Cả hai tính bằng bình phương và nhân liên tiếp (square-and-multiply) với `gcm::mul`, mỗi phép khoảng 128 lần bình phương. Có $H$ rồi, kẻ tấn công tính được mặt nạ $E_K(J_0) = T_1 \oplus \mathrm{GHASH}_H(A, C_1)$. Với $H$ và mặt nạ, hắn tính tag cho bất kỳ AAD và bản mã nào dưới nonce đó. Với một nonce khác mà hắn thấy được một message $(A_3, C_3, T_3)$, mặt nạ là $T_3 \oplus \mathrm{GHASH}_H(A_3, C_3)$, nên hắn cũng giả được dưới nonce đó.

> Lặp nonce một lần là lộ $H$. Từ đó kẻ tấn công giả được tag dưới mọi nonce mà hắn thấy được một message.

Chương trình dưới đây cho bên gửi mã hóa bằng AES-128-GCM của OpenSSL, với một khóa ngẫu nhiên mà phần tấn công không dùng. Hai message một block dùng chung nonce và AAD. Phần tấn công tìm $H$, rồi đưa ba message giả cho OpenSSL giải mã bằng khóa thật. Message thứ nhất đổi số tiền dưới nonce bị lặp, với AAD mới. Message thứ hai là một bản mã 3 block tùy ý. Message thứ ba đổi số tiền dưới một nonce mới chỉ dùng một lần. Dòng nào có nhãn `[check with key]` thì dùng khóa, chỉ để kiểm kết quả. Phần 5 làm cùng các bước với hai nonce khác nhau. Phần 6 tìm $H$ từ các message nhiều block, khác độ dài, dưới cùng nonce (giải thích ở sau Output):

<details>
<summary>Code</summary>

```cpp
// Nonce reuse in AES-GCM: from two messages under one nonce the attacker
// recovers the hash subkey H without the key, then forges tags that OpenSSL
// accepts, under the repeated nonce and under a fresh nonce he saw once.
// The same steps on two messages under different nonces give a wrong H.
// Part 6 takes messages of different lengths under the repeated nonce: H is
// a root of a polynomial f over GF(2^128), found with gcd(f, X^(2^128) + X).
//   g++ -std=c++17 -O2 -Wall -Wextra nonce_reuse.cpp -o nonce_reuse -lcrypto && ./nonce_reuse
//
// The math (+ is XOR, * is gcm::mul). With A one block and C one block the
// GHASH input blocks are A, C, L (L = [len(A)]_64 || [len(C)]_64), so
//   S = ((A * H) + C) * H + L) * H = A*H^3 + C*H^2 + L*H,  T = E_K(J0) + S.
// Same N gives the same J0, so the same mask E_K(J0); same A and the same
// lengths give the same A*H^3 and L*H. Adding the two tags leaves
//   T1 + T2 = (C1 + C2) * H^2,  so  H^2 = (T1 + T2) * (C1 + C2)^(-1).
// The multiplicative group has 2^128 - 1 elements, so a^(2^128 - 1) = 1 and
// a^(-1) = a^(2^128 - 2). Squaring is a bijection of GF(2^128) and
// x^(2^128) = x, so the unique square root of y is y^(2^127):
//   H = (H^2)^(2^127).
// Then E_K(J0) = T1 + S1 with S1 = GHASH_H(A, C1, L1), and any (A', C') under
// N gets the tag E_K(J0) + GHASH_H(A', C', L').
//
// In general S = X_1*H^m + X_2*H^(m-1) + ... + X_m*H for the m GHASH input
// blocks X_i (A padded, C padded, L). Two messages under N give
//   T1 + T2 = S1(H) + S2(H),
// so H is a root of f(X) = S1(X) + S2(X) + (T1 + T2), of degree at most
// max(m1, m2). X^(2^128) + X is the product of (X + a) over all a in
// GF(2^128), so g = gcd(f, X^(2^128) + X) keeps each root of f in the field
// once: the candidates for H. A third message under N gives f13, and
// gcd(g, f13) drops the candidates that are not roots of f13.

#include "code/gcm.hpp"

#include <openssl/evp.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <utility>
#include <vector>

using gcm::block;
using u128 = unsigned __int128;
using bytes = std::vector<std::uint8_t>;

std::string hex(const std::uint8_t* p, std::size_t n) {
    std::string s;
    char buf[3];
    for (std::size_t i = 0; i < n; ++i) {
        std::snprintf(buf, sizeof buf, "%02x", p[i]);
        s += buf;
    }
    return s;
}
std::string hex(const block& b) { return hex(b.data(), 16); }

block to_block(const bytes& v) {
    block b{};
    std::memcpy(b.data(), v.data(), 16);
    return b;
}

block add(const block& a, const block& b) {
    block c;
    for (int i = 0; i < 16; ++i)
        c[i] = a[i] ^ b[i];
    return c;
}

// a^e by square-and-multiply, most significant exponent bit first.
// The field's 1 is the polynomial 1: bit 0 set, byte 0 = 0x80.
block power(const block& a, u128 e) {
    block r{};
    r[0] = 0x80;
    for (int i = 127; i >= 0; --i) {
        r = gcm::mul(r, r);
        if ((e >> i) & 1)
            r = gcm::mul(r, a);
    }
    return r;
}

block inverse(const block& a) { return power(a, ~u128{0} - 1); }    // a^(2^128 - 2)
block square_root(const block& a) { return power(a, u128{1} << 127); }  // a^(2^127)

bytes text(const char* s) { return bytes(s, s + std::strlen(s)); }

// ---- The victim: OpenSSL EVP aes-128-gcm, 12-byte nonce, 16-byte tag ----

struct sealed {
    bytes c;
    block t;
};

sealed seal(const bytes& key, const bytes& n, const bytes& a, const bytes& p) {
    sealed out{bytes(p.size()), {}};
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    int len = 0;
    EVP_EncryptInit_ex(ctx, EVP_aes_128_gcm(), nullptr, key.data(), n.data());
    EVP_EncryptUpdate(ctx, nullptr, &len, a.data(), static_cast<int>(a.size()));
    EVP_EncryptUpdate(ctx, out.c.data(), &len, p.data(), static_cast<int>(p.size()));
    EVP_EncryptFinal_ex(ctx, out.c.data() + len, &len);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16, out.t.data());
    EVP_CIPHER_CTX_free(ctx);
    return out;
}

// Returns EVP_DecryptFinal_ex's value: 1 when the tag verifies.
int open(const bytes& key, const bytes& n, const bytes& a, const bytes& c, const block& t,
         bytes& p) {
    p.assign(c.size(), 0);
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    int len = 0;
    block tag = t;
    EVP_DecryptInit_ex(ctx, EVP_aes_128_gcm(), nullptr, key.data(), n.data());
    EVP_DecryptUpdate(ctx, nullptr, &len, a.data(), static_cast<int>(a.size()));
    EVP_DecryptUpdate(ctx, p.data(), &len, c.data(), static_cast<int>(c.size()));
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16, tag.data());
    const int ok = EVP_DecryptFinal_ex(ctx, p.data() + len, &len);
    EVP_CIPHER_CTX_free(ctx);
    return ok;
}

// ---- The attacker: only N, A, C, T, the message format and gcm.hpp ----

block s_of(const block& h, const bytes& a, const bytes& c) {
    return gcm::s_value(h, a.data(), a.size(), c.data(), c.size());
}

// (T1 + T2) * (C1 + C2)^(-1): H^2 when both messages used the same N and A.
block h_squared(const sealed& m1, const sealed& m2) {
    return gcm::mul(add(m1.t, m2.t), inverse(add(to_block(m1.c), to_block(m2.c))));
}

// CTR malleability: C + (old + new) at the amount's offset decrypts to new.
bytes set_amount(bytes c, const char* old_amount, const char* new_amount) {
    for (int i = 0; i < 3; ++i)
        c[7 + i] ^= static_cast<std::uint8_t>(old_amount[i] ^ new_amount[i]);
    return c;
}

// ---- Part 6: polynomials over GF(2^128), coefficient i at index i ----

using poly = std::vector<block>;

block field_one() {
    block b{};
    b[0] = 0x80;
    return b;
}

// Drops zero leading coefficients, so the degree is size() - 1.
poly trim(poly p) {
    while (!p.empty() && p.back() == block{})
        p.pop_back();
    return p;
}

poly monic(poly p) {
    const block inv = inverse(p.back());
    for (auto& x : p)
        x = gcm::mul(x, inv);
    return p;
}

// a mod m for a monic m: cancel the top coefficient c of a with c * X^k * m.
poly mod(poly a, const poly& m) {
    a = trim(a);
    while (a.size() >= m.size()) {
        const block c = a.back();
        const std::size_t k = a.size() - m.size();
        for (std::size_t i = 0; i < m.size(); ++i)
            a[k + i] = add(a[k + i], gcm::mul(c, m[i]));
        a = trim(a);
    }
    return a;
}

poly gcd(poly a, poly b) {
    b = trim(b);
    while (!b.empty()) {
        a = mod(a, monic(b));
        std::swap(a, b);
    }
    return monic(a);
}

block eval(const poly& p, const block& x) {
    block y{};
    for (std::size_t i = p.size(); i-- > 0;)
        y = add(gcm::mul(y, x), p[i]);
    return y;
}

// S(X) of one message: X_i, as gcm::ghash feeds it, is the coefficient of
// X^(m+1-i); the constant term is 0.
poly ghash_poly(const bytes& a, const bytes& c) {
    std::vector<block> xs;
    gcm::ghash g(block{});
    g.on_block = [&](const block& x, const block&) { xs.push_back(x); };
    g.update(a.data(), a.size());
    g.update(c.data(), c.size());
    g.block_in(gcm::lengths(a.size(), c.size()));
    poly p(xs.size() + 1);
    for (std::size_t i = 0; i < xs.size(); ++i)
        p[xs.size() - i] = xs[i];
    return p;
}

// f(X) = S1(X) + S2(X) + (T1 + T2): the masks E_K(J0) cancel, f(H) = 0.
poly pair_poly(const bytes& a1, const sealed& m1, const bytes& a2, const sealed& m2) {
    poly f = ghash_poly(a1, m1.c);
    const poly f2 = ghash_poly(a2, m2.c);
    f.resize(std::max(f.size(), f2.size()));
    for (std::size_t i = 0; i < f2.size(); ++i)
        f[i] = add(f[i], f2[i]);
    f[0] = add(f[0], add(m1.t, m2.t));
    return trim(f);
}

// g = gcd(f, R + X) with R = X^(2^128) mod f, by 128 squarings modulo f:
// in characteristic 2, (sum a_i X^i)^2 = sum a_i^2 X^(2i).
poly field_roots(const poly& f) {
    const poly fm = monic(f);
    poly r = mod({block{}, field_one()}, fm);
    for (int s = 0; s < 128; ++s) {
        poly sq(2 * r.size());
        for (std::size_t i = 0; i < r.size(); ++i)
            sq[2 * i] = gcm::mul(r[i], r[i]);
        r = mod(sq, fm);
    }
    r.resize(std::max<std::size_t>(r.size(), 2));
    r[1] = add(r[1], field_one());
    return gcd(f, r);
}

int main() {
    std::mt19937_64 rng(2026);
    auto random_bytes = [&](std::size_t n) {
        bytes v(n);
        for (auto& b : v)
            b = static_cast<std::uint8_t>(rng());
        return v;
    };
    const bytes key = random_bytes(16);
    const bytes n = random_bytes(12);
    const bytes a = text("type=payment;v=1");
    const aes k(key.data(), key.size());
    const block true_h = gcm::hash_subkey(k);

    std::printf("Part 1: two messages under one nonce (key: 16 bytes from mt19937_64(2026))\n");
    const sealed m1 = seal(key, n, a, text("amount=100&to=ed"));
    const sealed m2 = seal(key, n, a, text("amount=250&to=jo"));
    std::printf("N  = %s, A = \"%.16s\" (16 bytes)\n", hex(n.data(), 12).c_str(),
                reinterpret_cast<const char*>(a.data()));
    std::printf("C1 = %s  T1 = %s\n", hex(m1.c.data(), 16).c_str(), hex(m1.t).c_str());
    std::printf("C2 = %s  T2 = %s\n", hex(m2.c.data(), 16).c_str(), hex(m2.t).c_str());
    std::printf("both messages: same N, same A, len(C) = 16 bytes\n");
    const block h2 = h_squared(m1, m2);
    const block h = square_root(h2);
    std::printf("H^2 = (T1 + T2) * (C1 + C2)^(-1) = %s\n", hex(h2).c_str());
    std::printf("H   = (H^2)^(2^127)              = %s\n", hex(h).c_str());
    std::printf("H * H == H^2: %s\n", gcm::mul(h, h) == h2 ? "yes" : "no");
    std::printf("[check with key] H == E_K(0^128): %s\n", h == true_h ? "yes" : "no");

    std::printf("Part 2: the mask E_K(J0) of nonce N\n");
    const block mask = add(m1.t, s_of(h, a, m1.c));
    std::printf("T1 + S1 = %s\n", hex(mask).c_str());
    const block mask2 = add(m2.t, s_of(h, a, m2.c));
    std::printf("T2 + S2 = %s, equal: %s\n", hex(mask2).c_str(), mask2 == mask ? "yes" : "no");
    const block j0 = gcm::j0(true_h, n.data(), 12);
    std::printf("[check with key] E_K(J0) == T1 + S1: %s\n", k.encrypt(j0) == mask ? "yes" : "no");

    std::printf("Part 3: forgeries under the repeated nonce N\n");
    bytes p;
    const bytes c1f = set_amount(m1.c, "100", "999");
    const bytes af = text("type=refund;v=1;prio=high");
    const block t1f = add(mask, s_of(h, af, c1f));
    std::printf("C1' = C1 + (\"100\" + \"999\" at offset 7) = %s\n", hex(c1f.data(), 16).c_str());
    std::printf("A'  = \"%s\" (%zu bytes), T' = %s\n", "type=refund;v=1;prio=high", af.size(),
                hex(t1f).c_str());
    int ok = open(key, n, af, c1f, t1f, p);
    std::printf("OpenSSL EVP_DecryptFinal_ex = %d, victim reads \"%.16s\"\n", ok,
                reinterpret_cast<const char*>(p.data()));
    bytes c3b(48);
    for (std::size_t i = 0; i < c3b.size(); ++i)
        c3b[i] = static_cast<std::uint8_t>(i);
    const block t3b = add(mask, s_of(h, af, c3b));
    std::printf("C'' = 000102...2f (48 bytes, 3 blocks), T'' = %s\n", hex(t3b).c_str());
    ok = open(key, n, af, c3b, t3b, p);
    std::printf("OpenSSL EVP_DecryptFinal_ex = %d, plaintext = %s...\n", ok,
                hex(p.data(), 12).c_str());

    std::printf("Part 4: forgery under a fresh nonce N3, used once\n");
    const bytes n3 = random_bytes(12);
    const sealed m3 = seal(key, n3, a, text("amount=040&to=al"));
    std::printf("N3 = %s, C3 = %s\n", hex(n3.data(), 12).c_str(), hex(m3.c.data(), 16).c_str());
    std::printf("T3 = %s\n", hex(m3.t).c_str());
    const block mask3 = add(m3.t, s_of(h, a, m3.c));
    std::printf("E_K(J0_3) = T3 + GHASH_H(A, C3, L) = %s\n", hex(mask3).c_str());
    const bytes c3f = set_amount(m3.c, "040", "999");
    const block t3f = add(mask3, s_of(h, a, c3f));
    std::printf("C3' = C3 + (\"040\" + \"999\" at offset 7), T3' = %s\n", hex(t3f).c_str());
    ok = open(key, n3, a, c3f, t3f, p);
    std::printf("OpenSSL EVP_DecryptFinal_ex = %d, victim reads \"%.16s\"\n", ok,
                reinterpret_cast<const char*>(p.data()));

    std::printf("Part 5: the same steps on two messages under different nonces\n");
    const bytes na = random_bytes(12);
    const bytes nb = random_bytes(12);
    const sealed ma = seal(key, na, a, text("amount=100&to=ed"));
    const sealed mb = seal(key, nb, a, text("amount=250&to=jo"));
    std::printf("Na = %s, Nb = %s\n", hex(na.data(), 12).c_str(), hex(nb.data(), 12).c_str());
    const block hx = square_root(h_squared(ma, mb));
    std::printf("\"H\" = ((Ta + Tb) * (Ca + Cb)^(-1))^(2^127) = %s\n", hex(hx).c_str());
    std::printf("[check with key] \"H\" == E_K(0^128): %s\n", hx == true_h ? "yes" : "no");
    const bytes caf = set_amount(ma.c, "100", "999");
    const block taf = add(add(ma.t, s_of(hx, a, ma.c)), s_of(hx, a, caf));
    ok = open(key, na, a, caf, taf, p);
    std::printf("Ca' = Ca + (\"100\" + \"999\"), T = %s\n", hex(taf).c_str());
    std::printf("OpenSSL EVP_DecryptFinal_ex = %d (%s)\n", ok, ok == 1 ? "accepted" : "rejected");

    std::printf("Part 6: nonce N again, messages of different lengths\n");
    const bytes a61 = text("type=payroll;v=1");
    const bytes a62 = text("seq=7");
    const sealed m61 = seal(key, n, a61, text("amount=1200&from=ed&to=jo&memo=rent-2026"));
    const sealed m62 = seal(key, n, a62, text("amount=075&to=al&memo=y"));
    std::printf("m1: A = \"type=payroll;v=1\" (16 bytes), len(C) = %zu bytes, T1 = %s\n",
                m61.c.size(), hex(m61.t).c_str());
    std::printf("m2: A = \"seq=7\" (5 bytes), len(C) = %zu bytes, T2 = %s\n", m62.c.size(),
                hex(m62.t).c_str());
    std::printf("GHASH input blocks A + C + L: m1 1 + 3 + 1 = %zu, m2 1 + 2 + 1 = %zu\n",
                ghash_poly(a61, m61.c).size() - 1, ghash_poly(a62, m62.c).size() - 1);
    const poly f = pair_poly(a61, m61, a62, m62);
    std::printf("f(X) = S1(X) + S2(X) + (T1 + T2): deg f = %zu\n", f.size() - 1);
    std::printf("[check with key] f(H) = 0: %s\n", eval(f, true_h) == block{} ? "yes" : "no");
    const poly g = field_roots(f);
    std::printf("g = gcd(f, X^(2^128) + X): deg g = %zu (candidates for H)\n", g.size() - 1);
    std::printf("[check with key] g(H) = 0: %s\n", eval(g, true_h) == block{} ? "yes" : "no");
    const sealed m63 = seal(key, n, a, text("amount=310&to=bo"));
    const poly f13 = pair_poly(a61, m61, a, m63);
    const poly g13 = gcd(g, f13);
    std::printf("m3: A = \"type=payment;v=1\", len(C) = 16 bytes: deg f13 = %zu, "
                "deg gcd(g, f13) = %zu\n", f13.size() - 1, g13.size() - 1);
    const block h6 = g13[0];
    std::printf("gcd(g, f13) = X + a0, H = a0 = %s\n", hex(h6).c_str());
    std::printf("[check with key] H == E_K(0^128): %s\n", h6 == true_h ? "yes" : "no");
    const block mask6 = add(m61.t, s_of(h6, a61, m61.c));
    std::printf("E_K(J0) = T1 + GHASH_H(m1) = %s, equal to part 2: %s\n", hex(mask6).c_str(),
                mask6 == mask ? "yes" : "no");
    const bytes c62f = set_amount(m62.c, "075", "975");
    const block t62f = add(mask6, s_of(h6, a62, c62f));
    std::printf("C2' = C2 + (\"075\" + \"975\" at offset 7), T2' = %s\n", hex(t62f).c_str());
    ok = open(key, n, a62, c62f, t62f, p);
    std::printf("OpenSSL EVP_DecryptFinal_ex = %d, victim reads \"%.23s\"\n", ok,
                reinterpret_cast<const char*>(p.data()));

    // Random key, nonce and messages: AAD 0-32 bytes, plaintext 1-48 bytes.
    const int trials = 500;
    std::vector<int> count(7);  // deg g <= deg f <= 2 + 3 + 1 blocks
    int unique = 0;
    auto random_message = [&](const bytes& tk, const bytes& tn, bytes& ta) {
        ta = random_bytes(rng() % 33);
        return seal(tk, tn, ta, random_bytes(1 + rng() % 48));
    };
    auto same = [](const bytes& a1, const sealed& x1, const bytes& a2, const sealed& x2) {
        return a1 == a2 && x1.c == x2.c;
    };
    for (int done = 0; done < trials;) {
        const bytes tk = random_bytes(16);
        const bytes tn = random_bytes(12);
        const block th = aes(tk.data(), 16).encrypt(block{});
        bytes ta1, ta2, ta3;
        const sealed x1 = random_message(tk, tn, ta1);
        const sealed x2 = random_message(tk, tn, ta2);
        const sealed x3 = random_message(tk, tn, ta3);
        if (same(ta1, x1, ta2, x2) || same(ta1, x1, ta3, x3) || same(ta2, x2, ta3, x3))
            continue;
        ++done;
        const poly tg = field_roots(pair_poly(ta1, x1, ta2, x2));
        ++count[tg.size() - 1];
        const poly t13 = gcd(tg, pair_poly(ta1, x1, ta3, x3));
        if (t13.size() == 2 && t13[0] == th)
            ++unique;
    }
    std::printf("%d trials (random key, nonce, AAD 0-32 bytes, plaintext 1-48 bytes)\n", trials);
    std::printf("candidates from one pair:");
    for (std::size_t d = 1; d < count.size(); ++d)
        if (count[d] > 0)
            std::printf(" %zu: %d", d, count[d]);
    std::printf("\n");
    std::printf("[check with key] gcd with a third message = X + H: %d/%d\n", unique, trials);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra nonce_reuse.cpp -o nonce_reuse -lcrypto && ./nonce_reuse
# -> Part 1: two messages under one nonce (key: 16 bytes from mt19937_64(2026))
# -> N  = bb665bcc83cc7fd93d1c3ab1, A = "type=payment;v=1" (16 bytes)
# -> C1 = 7438ba705dd27cb7a9b94d7980868c8c  T1 = 807ea2a7c1f51309510557dbb99fbe68
# -> C2 = 7438ba705dd27cb4acb94d7980868387  T2 = 0ae94fecf48b789254c82851076e9852
# -> both messages: same N, same A, len(C) = 16 bytes
# -> H^2 = (T1 + T2) * (C1 + C2)^(-1) = e2d4feff2af37243177b0e757f8cb85e
# -> H   = (H^2)^(2^127)              = 8aadac5d5dd0e2862b9c9e0873471046
# -> H * H == H^2: yes
# -> [check with key] H == E_K(0^128): yes
# -> Part 2: the mask E_K(J0) of nonce N
# -> T1 + S1 = 6d7b47290f7637aa5340712b531f0c0b
# -> T2 + S2 = 6d7b47290f7637aa5340712b531f0c0b, equal: yes
# -> [check with key] E_K(J0) == T1 + S1: yes
# -> Part 3: forgeries under the repeated nonce N
# -> C1' = C1 + ("100" + "999" at offset 7) = 7438ba705dd27cbfa0b04d7980868c8c
# -> A'  = "type=refund;v=1;prio=high" (25 bytes), T' = a9ddfc7e947649fa18be6ebeb3f3a438
# -> OpenSSL EVP_DecryptFinal_ex = 1, victim reads "amount=999&to=ed"
# -> C'' = 000102...2f (48 bytes, 3 blocks), T'' = 3770dd1e21b511b262326059cef3f30a
# -> OpenSSL EVP_DecryptFinal_ex = 1, plaintext = 1554d70637a3478191806106...
# -> Part 4: forgery under a fresh nonce N3, used once
# -> N3 = b03f8b8f188ed6b3c561b162, C3 = 4764967da7d6a96547538262eca978a9
# -> T3 = 21e23e0e99f78189d758439357e6d122
# -> E_K(J0_3) = T3 + GHASH_H(A, C3, L) = 99df603f476226876d85bde35186320b
# -> C3' = C3 + ("040" + "999" at offset 7), T3' = 011075209b59df06e658409c4a96a116
# -> OpenSSL EVP_DecryptFinal_ex = 1, victim reads "amount=999&to=al"
# -> Part 5: the same steps on two messages under different nonces
# -> Na = 835de5f53371dbc0ac45debf, Nb = f4a7d7b11dd9f3165639c1ef
# -> "H" = ((Ta + Tb) * (Ca + Cb)^(-1))^(2^127) = 15cf37d83b76dcf0f81477cbefc83921
# -> [check with key] "H" == E_K(0^128): no
# -> Ca' = Ca + ("100" + "999"), T = d13a7a331d69f0386955dcb8480a0c5d
# -> OpenSSL EVP_DecryptFinal_ex = 0 (rejected)
# -> Part 6: nonce N again, messages of different lengths
# -> m1: A = "type=payroll;v=1" (16 bytes), len(C) = 40 bytes, T1 = 0571a02cec3a2fb3ad0c60cb411448cc
# -> m2: A = "seq=7" (5 bytes), len(C) = 23 bytes, T2 = 1da4159e390a1d86ae5bbf7c74dad890
# -> GHASH input blocks A + C + L: m1 1 + 3 + 1 = 5, m2 1 + 2 + 1 = 4
# -> f(X) = S1(X) + S2(X) + (T1 + T2): deg f = 5
# -> [check with key] f(H) = 0: yes
# -> g = gcd(f, X^(2^128) + X): deg g = 3 (candidates for H)
# -> [check with key] g(H) = 0: yes
# -> m3: A = "type=payment;v=1", len(C) = 16 bytes: deg f13 = 5, deg gcd(g, f13) = 1
# -> gcd(g, f13) = X + a0, H = a0 = 8aadac5d5dd0e2862b9c9e0873471046
# -> [check with key] H == E_K(0^128): yes
# -> E_K(J0) = T1 + GHASH_H(m1) = 6d7b47290f7637aa5340712b531f0c0b, equal to part 2: yes
# -> C2' = C2 + ("075" + "975" at offset 7), T2' = 3620b06caaa10f3364e8d80ba6700d7b
# -> OpenSSL EVP_DecryptFinal_ex = 1, victim reads "amount=975&to=al&memo=y"
# -> 500 trials (random key, nonce, AAD 0-32 bytes, plaintext 1-48 bytes)
# -> candidates from one pair: 1: 185 2: 178 3: 91 4: 35 5: 9 6: 2
# -> [check with key] gcd with a third message = X + H: 500/500
```

</details>

- **Phần 1**: hai bản rõ `amount=100&to=ed` và `amount=250&to=jo` khác nhau ở byte 7, 8, 14 và 15, và $C_1$, $C_2$ khác nhau đúng ở bốn byte đó, vì hai message dùng chung keystream. $H$ tìm được thỏa $H \bullet H = H^2$, và trùng $E_K(0^{128})$ tính bằng khóa.
- **Phần 2**: mặt nạ tính từ hai message trùng nhau, và trùng $E_K(J_0)$ tính bằng khóa.
- **Phần 3**: $C_1' = C_1 \oplus$ (`100` XOR `999`) ở offset 7, theo tính dễ uốn (malleability) của CTR ở [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 6. Với AAD mới 25 byte, OpenSSL vẫn nhận, và nạn nhân đọc ra `amount=999&to=ed`. Bản mã 48 byte `00 01 … 2f` cũng được nhận, chỉ giải ra dữ liệu rác. Block độ dài không chặn được phép giả: có $H$ thì kẻ tấn công tính lại tag cho AAD và bản mã có độ dài bất kỳ.
- **Phần 4**: nonce $N_3$ chỉ dùng một lần, nhưng $H$ đã lộ, nên một message của $N_3$ đủ để giả message khác dưới $N_3$.
- **Phần 5**: với hai nonce khác nhau, hai mặt nạ không triệt nhau, nên "$H$" tính ra sai, và tag giả bị từ chối.

Ở phần 1-5, hai message cùng AAD và cùng độ dài, nên mọi block trừ block bản mã triệt nhau, và chỉ còn $(C_1 \oplus C_2) X^2 \oplus (T_1 \oplus T_2)$, với nghiệm là căn bậc hai duy nhất. Với message nhiều block hay khác độ dài, các block không triệt nhau nữa. Gọi $X^{(k)}_i$ là block đầu vào GHASH có hệ số $H^i$ trong message $k$, bằng 0 khi message đó không có hệ số $H^i$. Mặt nạ vẫn triệt nhau, nên $H$ là một nghiệm của đa thức

$$
f(X) = \sum_i \big(X^{(1)}_i \oplus X^{(2)}_i\big) X^{i} \oplus (T_1 \oplus T_2)
$$

Bậc của $f$ tối đa bằng số block đầu vào GHASH của message dài hơn. [Joux (2006), mục 3](https://csrc.nist.gov/csrc/media/projects/block-cipher-techniques/documents/bcm/comments/800-38-series-drafts/gcm/joux_comments.pdf#page=5) tìm nghiệm bằng cách phân tích đa thức. Phần 6 của lab không phân tích $f$, mà chỉ giữ lại phần của $f$ có nghiệm trong $GF(2^{128})$. Đa thức $X^{2^{128}} \oplus X$ bằng tích của mọi $X \oplus a$ với $a$ chạy khắp $GF(2^{128})$, vì $a^{2^{128}} = a$ với mọi $a$. Vì vậy $g = \gcd(f, X^{2^{128}} \oplus X)$ có đúng các nghiệm khác nhau của $f$ trong trường, mỗi nghiệm một lần. Lab tính $X^{2^{128}} \bmod f$ bằng 128 lần bình phương modulo $f$, rồi tính $g$ bằng thuật toán Euclid. Mỗi nghiệm của $g$ là một ứng viên cho $H$. Một message thứ ba dưới cùng nonce cho đa thức $f_{13}$, và $\gcd(g, f_{13})$ chỉ giữ các ứng viên chung:

- **Phần 6, ví dụ**: hai message có 5 và 4 block đầu vào GHASH, nên $f$ có bậc 5, và $g$ có bậc 3, tức ba ứng viên. Message thứ ba để lại $\gcd(g, f_{13}) = X \oplus H$, và $H$ này trùng $E_K(0^{128})$. Mặt nạ tính lại từ $H$ trùng phần 2, và OpenSSL nhận một message giả dưới nonce đó. Nội dung ba message được chọn để ví dụ có nhiều hơn một ứng viên.
- **Phần 6, thống kê**: chương trình thử 500 cặp message ngẫu nhiên, với AAD 0-32 byte và bản rõ 1-48 byte. Số ứng viên từ một cặp là 1 ở 185 cặp, 2 ở 178 cặp, 3 ở 91, 4 ở 35, 5 ở 9 và 6 ở 2. Message thứ ba để lại đúng $H$ ở cả 500 lần. [Böck và cộng sự (2016), mục 3.2](https://files.usenix.org/s3fs-public/cdn/woot16-paper-bock.pdf#page=4) ghi cùng nhận xét: "Although the list of candidates may be as long as the degree of the polynomial, in practice it is usually relatively short".

Lỗi này đã xảy ra ngoài thực tế. Böck và cộng sự (2016) quét Internet và tìm thấy "184 HTTPS servers repeating nonces, which fully breaks the authenticity of the connections". Họ làm thử phép chèn nội dung trông hợp lệ vào phiên HTTPS của các server đó ([phần tóm tắt](https://files.usenix.org/s3fs-public/cdn/woot16-paper-bock.pdf#page=1)). Mục 12.2 cho thấy vì sao TLS 1.2 để lọt lỗi này, còn TLS 1.3 thì không.

CCM chịu lặp nonce theo cách khác. Lặp nonce với CCM cũng làm lộ XOR của hai bản rõ. Nhưng với CCM, $T_1 \oplus T_2$ là XOR của hai đầu ra AES, không phải một đa thức theo một khóa băm, nên không có $H$ để tìm lại ([aes-ccm.md](../aes-ccm/aes-ccm.md) mục 8.4).

Khi không bảo đảm được nonce không lặp, có thể dùng một AEAD chịu được lặp nonce (nonce-misuse-resistant) như AES-GCM-SIV. [RFC 8452 mục 1](https://www.rfc-editor.org/rfc/rfc8452#section-1) ghi: "encrypting two messages with the same nonce only discloses whether the messages were equal or not".

## 10. Giới hạn của một khóa

### 10.1. Độ dài một message

[SP 800-38D mục 5.2.1.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=16) giới hạn độ dài đầu vào, tính theo bit: $\mathrm{len}(P) \le 2^{39} - 256$, $\mathrm{len}(A) \le 2^{64} - 1$ và $1 \le \mathrm{len}(\mathit{IV}) \le 2^{64} - 1$. Cả ba phải là bội của 8, tức là chuỗi byte.

Giới hạn của bản rõ đến từ bộ đếm 32 bit. $2^{39} - 256$ bit là $2^{32} - 2$ block. Với IV 96 bit, dữ liệu dùng các giá trị counter từ 2 tới $2^{32} - 1$, nên counter không bao giờ quay về 1, giá trị của $J_0$. Nếu đếm tiếp, $\mathrm{inc}_{32}$ quấn từ $2^{32} - 1$ về 0, rồi tới 1. Khi đó keystream dùng lại mặt nạ $E_K(J_0)$ của tag, rồi tới keystream của chính block dữ liệu đầu. [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 8.1 và 8.3 đã đếm các giá trị counter này.

`P_MAX` của RFC 5116 là $2^{36} - 31$ byte, thừa 1 byte so với SP 800-38D. Erratum 5219 của RFC 5116, đang ở trạng thái Reported, đề nghị sửa thành $2^{36} - 32$ ([rfc-editor.org](https://www.rfc-editor.org/errata/eid5219)). Lệnh dưới đây tính các con số của mục này:

<details>
<summary>Output</summary>

```bash
python3 -c '
from math import exp, log2, expm1
p = 2**39 - 256
print("len(P) <= 2^39 - 256 bits = %d bytes = 2^36 - %d = %d blocks = 2^32 - %d" % (p // 8, 2**36 - p // 8, p // 128, 2**32 - p // 128))
print("RFC 5116 P_MAX 2^36 - 31 = %d bytes: %d byte(s) over SP 800-38D" % (2**36 - 31, 2**36 - 31 - p // 8))
a = 2**64 - 1
print("len(A) <= 2^64 - 1 bits: %d whole bytes = 2^61 - %d" % (a // 8, 2**61 - a // 8))
for n, qs in ((96, (28, 32, 33)), (64, (28, 33))):
    for e in qs:
        q = 2**e
        pr = -expm1(-q * (q - 1) / 2**(n + 1))
        print("q = 2^%d random %d-bit nonces: P(some pair equal) = %.3g = 2^%.2f" % (e, n, pr, log2(pr)))
'
# -> len(P) <= 2^39 - 256 bits = 68719476704 bytes = 2^36 - 32 = 4294967294 blocks = 2^32 - 2
# -> RFC 5116 P_MAX 2^36 - 31 = 68719476705 bytes: 1 byte(s) over SP 800-38D
# -> len(A) <= 2^64 - 1 bits: 2305843009213693951 whole bytes = 2^61 - 1
# -> q = 2^28 random 96-bit nonces: P(some pair equal) = 4.55e-13 = 2^-41.00
# -> q = 2^32 random 96-bit nonces: P(some pair equal) = 1.16e-10 = 2^-33.00
# -> q = 2^33 random 96-bit nonces: P(some pair equal) = 4.66e-10 = 2^-31.00
# -> q = 2^28 random 64-bit nonces: P(some pair equal) = 0.00195 = 2^-9.00
# -> q = 2^33 random 64-bit nonces: P(some pair equal) = 0.865 = 2^-0.21
```

</details>

Dòng thứ ba giải thích `A_MAX` của RFC 5116: $2^{64} - 1$ bit chứa trọn $2^{61} - 1$ byte. Bốn dòng cuối dùng cho mục 10.2.

OpenSSL kiểm giới hạn $2^{36} - 32$ byte trên tổng số byte dữ liệu của message, gồm cả các lần gọi trước. Cả bốn hàm mã hóa và giải mã của gcm128.c có cùng phép kiểm, như `CRYPTO_gcm128_encrypt_ctr32` ([gcm128.c dòng 1458-1460](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/gcm128.c#L1458-L1460)) và `CRYPTO_gcm128_decrypt_ctr32` ([dòng 1619-1621](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/gcm128.c#L1619-L1621)), hai hàm provider gọi khi có AES-NI. Provider đổi giá trị -1 của chúng thành 0 ([cipher_aes_gcm_hw.c dòng 83-85](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_gcm_hw.c#L83-L85) và [dòng 112-114](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_gcm_hw.c#L112-L114)). gcm.hpp kiểm cùng giới hạn (`max_p_bytes`, [dòng 50](code/gcm.hpp#L50)) trước khi đọc dữ liệu ([dòng 186-187](code/gcm.hpp#L186-L187) và [dòng 203-204](code/gcm.hpp#L203-L204)). Chương trình dưới đây đưa vào EVP đúng $2^{36} - 32$ byte, từng đoạn 1 MiB, rồi thêm 1 byte, cho cả mã hóa lẫn giải mã. Nó xử lý hai lần 64 GiB, mất khoảng 20 giây:

<details>
<summary>Code</summary>

```cpp
// The plaintext length limit of GCM, 2^39 - 256 bits = 2^36 - 32 bytes
// (SP 800-38D 5.2.1.1), run to its edge: OpenSSL EVP aes-128-gcm accepts
// exactly 2^36 - 32 bytes in one message and refuses the next byte, for
// encryption and for decryption; gcm.hpp refuses max_p_bytes + 1.
// Processes 2 x 64 GiB, about 20 s.
//   g++ -std=c++17 -O2 -Wall -Wextra length_limit.cpp -o length_limit -lcrypto && ./length_limit
#include "code/gcm.hpp"

#include <openssl/err.h>
#include <openssl/evp.h>

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <vector>

constexpr std::uint64_t limit = (std::uint64_t{1} << 36) - 32;
constexpr int mib = 1 << 20;
constexpr int full_calls = 65535;  // 65535 MiB + (1 MiB - 32) = 2^36 - 32

const std::uint8_t key[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                              0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};
const std::uint8_t iv[12] = {0xca, 0xfe, 0xba, 0xbe, 0xfa, 0xce,
                             0xdb, 0xad, 0xde, 0xca, 0xf8, 0x88};

struct result {
    int calls_ok = 0;
    std::uint64_t total = 0;
    int extra_ret = -1;
    const char* reason = "";
};

int update(EVP_CIPHER_CTX* ctx, bool enc, std::uint8_t* out, int* outl,
           const std::uint8_t* in, int inl) {
    if (enc)
        return EVP_EncryptUpdate(ctx, out, outl, in, inl);
    return EVP_DecryptUpdate(ctx, out, outl, in, inl);
}

// One message, no AAD: 65536 Update calls that together give 2^36 - 32
// bytes, then one more call with 1 byte. total adds up the outl values.
result run(bool enc) {
    std::vector<std::uint8_t> in(mib, 0), out(mib);
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    EVP_CipherInit_ex(ctx, EVP_aes_128_gcm(), nullptr, key, iv, enc ? 1 : 0);
    if (!enc) {
        std::uint8_t tag[16] = {};
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, 16, tag);
    }
    result r;
    for (int i = 0; i <= full_calls; ++i) {
        const int n = i < full_calls ? mib : mib - 32;
        int outl = 0;
        if (update(ctx, enc, out.data(), &outl, in.data(), n) == 1)
            ++r.calls_ok;
        r.total += static_cast<std::uint64_t>(outl);
    }
    ERR_clear_error();
    int outl = 0;
    r.extra_ret = update(ctx, enc, out.data(), &outl, in.data(), 1);
    r.reason = ERR_reason_error_string(ERR_peek_last_error());
    ERR_clear_error();
    EVP_CIPHER_CTX_free(ctx);
    return r;
}

void print(const char* side, const char* fn, const result& r) {
    std::printf("%s: %d/%d %s calls returned 1, total %llu bytes %s 2^36 - 32\n", side,
                r.calls_ok, full_calls + 1, fn, static_cast<unsigned long long>(r.total),
                r.total == limit ? "=" : "!=");
    std::printf("%s: %s with 1 more byte returned %d (%s)\n", side, fn, r.extra_ret,
                r.reason ? r.reason : "no error queued");
}

int main() {
    std::printf("limit: 2^39 - 256 bits = 2^36 - 32 bytes = %llu\n",
                static_cast<unsigned long long>(limit));
    std::printf("EVP aes-128-gcm, no AAD, input %d x 1 MiB + 1 x (1 MiB - 32) bytes\n",
                full_calls);
    print("encrypt", "EVP_EncryptUpdate", run(true));
    print("decrypt", "EVP_DecryptUpdate", run(false));

    // Both length checks come before gcm.hpp reads any byte of p or c
    // (gcm.hpp lines 186-187 and 203-204), so 16-byte buffers are safe here.
    const aes k(key, 16);
    std::uint8_t p[16] = {}, c[16] = {}, tag[16] = {};
    std::printf("gcm::max_p_bytes = %llu %s 2^36 - 32\n",
                static_cast<unsigned long long>(gcm::max_p_bytes),
                gcm::max_p_bytes == limit ? "=" : "!=");
    try {
        gcm::encrypt(k, iv, 12, nullptr, 0, p, gcm::max_p_bytes + 1, c, tag);
        std::printf("gcm::encrypt, p_len = max_p_bytes + 1: returned\n");
    } catch (const std::invalid_argument& e) {
        std::printf("gcm::encrypt, p_len = max_p_bytes + 1: std::invalid_argument \"%s\"\n",
                    e.what());
    }
    const bool ok = gcm::decrypt(k, iv, 12, nullptr, 0, c, gcm::max_p_bytes + 1, tag, 16, p);
    std::printf("gcm::decrypt, c_len = max_p_bytes + 1: returned %s\n", ok ? "true" : "false");
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra length_limit.cpp -o length_limit -lcrypto && ./length_limit
# -> limit: 2^39 - 256 bits = 2^36 - 32 bytes = 68719476704
# -> EVP aes-128-gcm, no AAD, input 65535 x 1 MiB + 1 x (1 MiB - 32) bytes
# -> encrypt: 65536/65536 EVP_EncryptUpdate calls returned 1, total 68719476704 bytes = 2^36 - 32
# -> encrypt: EVP_EncryptUpdate with 1 more byte returned 0 (cipher operation failed)
# -> decrypt: 65536/65536 EVP_DecryptUpdate calls returned 1, total 68719476704 bytes = 2^36 - 32
# -> decrypt: EVP_DecryptUpdate with 1 more byte returned 0 (cipher operation failed)
# -> gcm::max_p_bytes = 68719476704 = 2^36 - 32
# -> gcm::encrypt, p_len = max_p_bytes + 1: std::invalid_argument "gcm: plaintext longer than 2^39 - 256 bits"
# -> gcm::decrypt, c_len = max_p_bytes + 1: returned false
```

</details>

- **EVP**: cả 65536 lần gọi đều trả về 1, và tổng số byte EVP nhận đúng bằng $2^{36} - 32$. Byte tiếp theo làm `EVP_EncryptUpdate` và `EVP_DecryptUpdate` trả về 0, với lỗi `cipher operation failed`.
- **gcm.hpp**: `gcm::encrypt` ném `std::invalid_argument` khi bản rõ dài $2^{36} - 31$ byte, và `gcm::decrypt` trả về FAIL khi bản mã dài như vậy. Hai phép kiểm chạy trước khi đọc byte dữ liệu nào, nên chương trình chỉ cần buffer 16 byte.

### 10.2. Số lần mã hóa với một khóa

[SP 800-38D mục 8](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=26) đặt yêu cầu duy nhất của IV (uniqueness requirement): xác suất để phép mã hóa được gọi với cùng IV và cùng khóa trên hai bộ dữ liệu khác nhau không được vượt $2^{-32}$. [Mục 8.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=28) cho hai cách dựng IV:

- **Cách xác định (deterministic construction)**: IV gồm một trường cố định (fixed field) định danh thiết bị hay ngữ cảnh, và một trường đếm (invocation field) tăng sau mỗi lần mã hóa. Với IV 96 bit, chuẩn gợi ý 32 bit cố định và 64 bit đếm.
- **Cách dựa trên bộ sinh số ngẫu nhiên (RBG-based construction)**: IV chứa một trường ngẫu nhiên dài ít nhất 96 bit.

[Mục 8.3](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=29) giới hạn tổng số lần mã hóa với một khóa ở $2^{32}$. Giới hạn này áp cho mọi bản cài, trừ bản chỉ dùng IV 96 bit dựng theo cách xác định: "unless an implementation only uses 96-bit IVs that are generated by the deterministic construction". Phép tính ở mục 10.1 cho thấy giới hạn này giữ được yêu cầu $2^{-32}$ khi IV ngẫu nhiên dài 96 bit. Với $q$ IV ngẫu nhiên 96 bit, xác suất có hai IV trùng nhau là khoảng $q(q-1)/2^{97}$. Tại $q = 2^{32}$, xác suất đó là $2^{-33}$, còn dưới $2^{-32}$. Tại $q = 2^{33}$ nó đã là $2^{-31}$, vượt yêu cầu.

IV 96 bit dựng theo cách xác định không bị giới hạn này, chỉ bị giới hạn bởi số giá trị của trường đếm. TLS 1.3 dựng nonce bằng iv XOR số thứ tự record (mục 12.1). NIST thông báo năm 2024 rằng bản sửa của SP 800-38D sẽ "clarify that the construction of initialization vectors (IVs) for GCM in the Transport Layer Security (TLS) 1.3 protocol is approved" ([thông báo của NIST](https://csrc.nist.gov/News/2024/nist-to-revise-sp-80038d-gcm-and-gmac-modes)).

Hai dòng cuối của phép tính áp cho nonce ngẫu nhiên 64 bit, như phần explicit của TLS 1.2 (mục 12.2). Sau $2^{28}$ record, xác suất trùng là 0.2%, và sau $2^{33}$ record là 86.5%. Hai số này khớp với [Böck và cộng sự, mục 3.4](https://files.usenix.org/s3fs-public/cdn/woot16-paper-bock.pdf#page=4): "around 0,2 %" và "more than 80 %".

### 10.3. Lượng dữ liệu

Độ an toàn của GCM giảm dần theo lượng dữ liệu một khóa xử lý. [SP 800-38D phụ lục B](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=35) khuyên giới hạn tổng số block bản rõ và AAD của một khóa, và coi $2^{64}$ block là "a reasonable limit for most applications". TLS 1.3 chặt hơn nhiều: khoảng $2^{24.5}$ record đầy cho một khóa AES-GCM ([RFC 8446 mục 5.5](https://www.rfc-editor.org/rfc/rfc8446#section-5.5)). [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 8.3 tính lại con số đó từ giới hạn birthday của CTR và giới hạn của phép giả tag.

## 11. Hiệu năng

### 11.1. Cách đo

Số đo tính bằng chu kỳ CPU cho mỗi block 16 byte, theo cách ở [sha256.md](../../hash/sha/sha256/sha256.md) mục 9.1 và chương trình đo ở [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 7.1. Máy đo đặt `kernel.perf_event_paranoid` bằng 4, và với giá trị này `perf` từ chối đọc bộ đếm phần cứng cho user thường (đầu Output). Vì vậy chương trình tự đếm chu kỳ bằng một chuỗi lệnh `xor` phụ thuộc nhau, chạy ngay trước và ngay sau mỗi đoạn đo 50 ms. Chương trình chạy trên CPU 2, một luồng của P-core. CPU 1 là luồng còn lại của cùng lõi, nên chương trình đọc `/proc/stat` và in mức bận của CPU 1. Mỗi số là trung vị của 5 lần chạy, mỗi lần 4 đoạn 50 ms, kèm min và max của 5 lần. Một lần chạy bị bỏ và đo lại khi CPU 1 bận quá 5%, hay khi chương trình được dưới 95% thời gian CPU.

Chương trình có năm phần:

1. Đo bốn bản GHASH tự viết, mỗi bản được kiểm bằng `gcm::ghash` trước khi đo.
2. Đo độ trễ và thông lượng của lệnh `pclmulqdq`.
3. Đo OpenSSL dưới bốn giá trị của biến môi trường `OPENSSL_ia32cap`: AES-128-CTR, AES-128-GCM, và GHASH riêng, tức GMAC (mục 3) trên 16 KiB AAD không kèm bản rõ.
4. Đọc con trỏ hàm GHASH trong context của OpenSSL, để biết bản cài nào thật sự chạy.
5. Tính các con số suy ra.

libcrypto đọc `OPENSSL_ia32cap` một lần khi nạp ([cpuid.c dòng 106-156](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/cpuid.c#L106-L156)), nên chương trình tự chạy lại chính nó qua `/proc/self/exe` cho mỗi giá trị. Dạng `~mask` xóa các bit trong mask khỏi vector tính năng. Theo [OPENSSL_ia32cap(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/OPENSSL_ia32cap.pod#L43-L58), bit 33 là PCLMULQDQ, bit 54 là MOVBE, bit 57 là AES-NI và bit 60 là AVX. Biến có hai phần cách nhau bởi `:`. Phần sau `:` áp cho word mở rộng của vector, lấy từ CPUID với EAX = 7, chứa các bit như AVX2, VAES và VPCLMULQDQ ([OPENSSL_ia32cap(3) dòng 86-87](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/OPENSSL_ia32cap.pod#L86-L87) và [dòng 113-122](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/OPENSSL_ia32cap.pod#L113-L122)). `:~0` không xóa bit nào của word đó. Thiếu phần `:` thì OpenSSL đặt word mở rộng về 0, tức tắt luôn các đường AVX2, VAES và VPCLMULQDQ ([cpuid.c dòng 106-145](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/cpuid.c#L106-L145)). Phần 4 tìm biên của hàm trong `libcrypto.so.3` bằng `readelf`, rồi đếm lệnh bằng `objdump`:

<details>
<summary>Code</summary>

```cpp
// What GHASH costs and why: four hand-written GHASH loops (bit by bit, 4-bit
// tables, PCLMULQDQ one block at a time, PCLMULQDQ with 4-block aggregated
// reduction), PCLMULQDQ latency and throughput, then OpenSSL under four
// OPENSSL_ia32cap masks: which GHASH code it picked and what CTR, GCM and
// GHASH alone cost, in CPU cycles per 16-byte block.
//   g++ -std=c++17 -O2 -Wall -Wextra -mpclmul -msse4.1 gcm_speed.cpp -o gcm_speed -lcrypto && taskset -c 2 ./gcm_speed
//
// Cycles come from a chain of dependent xor instructions (about one cycle
// each) timed right before and after every 50 ms slice. Each line is the
// median of 5 runs of 4 slices, with the min and max run. A run is discarded
// and repeated when the other hardware thread of the same core was more than
// 5% busy, or when this program got less than 95% of its own CPU.
// OPENSSL_ia32cap is read once when libcrypto loads, so the OpenSSL part
// re-executes this program once per mask (argument "openssl"). To name the
// GHASH code OpenSSL picked, it reads the gmult/ghash pointers of a GCM128
// context and runs readelf (function bounds from .eh_frame) and objdump on
// libcrypto.so.3, which is stripped of internal symbols.
#define OPENSSL_SUPPRESS_DEPRECATED  // AES_set_encrypt_key, AES_encrypt
#include "code/gcm.hpp"
#include <dlfcn.h>
#include <immintrin.h>
#include <openssl/aes.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/modes.h>
#include <sched.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using u64 = std::uint64_t;
using clk = std::chrono::steady_clock;
static double since(clk::time_point t0) { return std::chrono::duration<double>(clk::now() - t0).count(); }

// ---------------------------------------------------------------- timing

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

struct conditions {
    double busy_max = 0, ghz_sum = 0;
    int discarded = 0, kept = 0;
};
static conditions cond;

struct timing {
    double med, lo, hi;
};

// Cycles per unit of pass(), which does `units` units of work per call.
// reset() runs before each run, outside the timed slices.
template <class Pass, class Reset>
static timing measure(Pass pass, double units, Reset reset) {
    static const std::vector<int> sib = siblings();
    std::vector<double> per_unit;
    while (per_unit.size() < 5) {
        reset();
        std::vector<std::pair<long, long>> before;
        for (int c : sib) before.push_back(ticks(c));
        const double cpu0 = thread_secs();
        const auto w0 = clk::now();
        double cycles = 0, passes = 0, secs = 0;
        for (int slice = 0; slice < 4; ++slice) {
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
            ++cond.discarded;
            sleep(2);
            continue;
        }
        cond.busy_max = std::max(cond.busy_max, busy);
        cond.ghz_sum += cycles / secs / 1e9;
        ++cond.kept;
        per_unit.push_back(cycles / (passes * units));
    }
    std::sort(per_unit.begin(), per_unit.end());
    return {per_unit[2], per_unit[0], per_unit[4]};
}
template <class Pass>
static timing measure(Pass pass, double units) {
    return measure(pass, units, [] {});
}

// Decimals that print x with 3 significant digits.
static int digits(double x) { return std::max(0, 2 - static_cast<int>(std::floor(std::log10(std::fabs(x) + 1e-9)))); }

static std::string show(const timing& t, const char* unit) {
    char s[128];
    const int d = digits(t.med);
    std::snprintf(s, sizeof s, "%.*f %s (min %.*f, max %.*f)", d, t.med, unit, d, t.lo, d, t.hi);
    return s;
}

static volatile std::uint8_t sink;

// ---------------------------------------------------------------- 1b: 4-bit tables

struct u128 {
    u64 hi, lo;
};

// rem_4bit[r]: the reduction of the 4 bits r shifted out by Z >> 4, placed
// at the top of Z.hi (gcm128.c PACK: value << 48 on a 64-bit size_t).
static const u64 rem_4bit[16] = {
    0x0000ull << 48, 0x1C20ull << 48, 0x3840ull << 48, 0x2460ull << 48,
    0x7080ull << 48, 0x6CA0ull << 48, 0x48C0ull << 48, 0x54E0ull << 48,
    0xE100ull << 48, 0xFD20ull << 48, 0xD940ull << 48, 0xC560ull << 48,
    0x9180ull << 48, 0x8DA0ull << 48, 0xA9C0ull << 48, 0xB5E0ull << 48};

// gcm_init_4bit: t[n] = H * n for each 4-bit n, n = 8 being the polynomial 1.
// h0, h1 are the two halves of H read big-endian (OpenSSL's "host order").
static void init_4bit(u128 t[16], u64 h0, u64 h1) {
    u128 v{h0, h1};
    t[0] = {0, 0};
    for (int i = 8; i > 0; i >>= 1) {  // t[8] = H, t[4] = H x, t[2] = H x^2, t[1] = H x^3
        t[i] = v;
        const u64 r = 0xe100000000000000ull & (0 - (v.lo & 1));  // REDUCE1BIT
        v.lo = (v.hi << 63) | (v.lo >> 1);
        v.hi = (v.hi >> 1) ^ r;
    }
    for (int i = 2; i < 16; i <<= 1)
        for (int j = 1; j < i; ++j)
            t[i + j] = {t[i].hi ^ t[j].hi, t[i].lo ^ t[j].lo};
}

// gcm_gmult_4bit: Xi = Xi * H, one nibble at a time from the last byte's low
// nibble (highest powers of x) to the first byte's high nibble (Horner).
static void gmult_4bit(std::uint8_t xi[16], const u128 t[16]) {
    std::size_t nlo = xi[15], nhi = nlo >> 4;
    nlo &= 0xf;
    u128 z = t[nlo];
    for (int cnt = 15;;) {
        std::size_t rem = z.lo & 0xf;
        z.lo = (z.hi << 60) | (z.lo >> 4);
        z.hi = (z.hi >> 4) ^ rem_4bit[rem] ^ t[nhi].hi;
        z.lo ^= t[nhi].lo;
        if (--cnt < 0) break;
        nlo = xi[cnt];
        nhi = nlo >> 4;
        nlo &= 0xf;
        rem = z.lo & 0xf;
        z.lo = (z.hi << 60) | (z.lo >> 4);
        z.hi = (z.hi >> 4) ^ rem_4bit[rem] ^ t[nlo].hi;
        z.lo ^= t[nlo].lo;
    }
    const u64 hi = __builtin_bswap64(z.hi), lo = __builtin_bswap64(z.lo);
    std::memcpy(xi, &hi, 8);
    std::memcpy(xi + 8, &lo, 8);
}

// ---------------------------------------------------------------- 1c, 1d: PCLMULQDQ

// Bit-reflection method of Gueron and Kounavis (Intel white paper "Intel
// Carry-Less Multiplication Instruction and its Usage for Computing the GCM
// Mode", Algorithm 5 and Figure 5): blocks are byte-reversed, which makes
// GCM bit i the integer bit 127 - i (bit-reflected). The carry-less product
// of two reflected operands is the reflected product shifted right by one
// bit, so the 256-bit product is shifted left by one, then reduced modulo
// x^128 + x^7 + x^2 + x + 1 in reflected form. OpenSSL instead pre-shifts H
// once ("<<1 twist" in gcm_init_clmul); this program shifts every product.
static __m128i rev_mask() { return _mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15); }
static __m128i load_rev(const std::uint8_t* p) {
    return _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)), rev_mask());
}

// An unreduced 256-bit product: lo + mid * 2^64 + hi * 2^128.
struct wide {
    __m128i lo = _mm_setzero_si128(), mid = _mm_setzero_si128(), hi = _mm_setzero_si128();
};

// w += a * b with 4 PCLMULQDQ (schoolbook 64 x 64 products).
static inline void mul_acc(wide& w, __m128i a, __m128i b) {
    w.lo = _mm_xor_si128(w.lo, _mm_clmulepi64_si128(a, b, 0x00));
    w.mid = _mm_xor_si128(w.mid, _mm_xor_si128(_mm_clmulepi64_si128(a, b, 0x10), _mm_clmulepi64_si128(a, b, 0x01)));
    w.hi = _mm_xor_si128(w.hi, _mm_clmulepi64_si128(a, b, 0x11));
}

// Shift left by one bit, then reduce: Figure 5 of the white paper.
static inline __m128i reduce(const wide& w) {
    __m128i lo = _mm_xor_si128(w.lo, _mm_slli_si128(w.mid, 8));
    __m128i hi = _mm_xor_si128(w.hi, _mm_srli_si128(w.mid, 8));
    __m128i lc = _mm_srli_epi32(lo, 31), hc = _mm_srli_epi32(hi, 31);
    const __m128i over = _mm_srli_si128(lc, 12);
    lo = _mm_or_si128(_mm_slli_epi32(lo, 1), _mm_slli_si128(lc, 4));
    hi = _mm_or_si128(_mm_or_si128(_mm_slli_epi32(hi, 1), _mm_slli_si128(hc, 4)), over);
    __m128i a = _mm_xor_si128(_mm_xor_si128(_mm_slli_epi32(lo, 31), _mm_slli_epi32(lo, 30)), _mm_slli_epi32(lo, 25));
    const __m128i d = _mm_srli_si128(a, 4);
    lo = _mm_xor_si128(lo, _mm_slli_si128(a, 12));
    __m128i e = _mm_xor_si128(_mm_xor_si128(_mm_srli_epi32(lo, 1), _mm_srli_epi32(lo, 2)), _mm_srli_epi32(lo, 7));
    lo = _mm_xor_si128(lo, _mm_xor_si128(e, d));
    return _mm_xor_si128(hi, lo);
}

static __m128i gfmul(__m128i a, __m128i b) {
    wide w;
    mul_acc(w, a, b);
    return reduce(w);
}

// Y_i = (Y_(i-1) ^ X_i) * H: one multiply and one reduction per block.
static __m128i ghash_clmul_serial(__m128i h, const std::uint8_t* p, std::size_t blocks) {
    __m128i y = _mm_setzero_si128();
    for (std::size_t i = 0; i < blocks; ++i) {
        wide w;
        mul_acc(w, _mm_xor_si128(y, load_rev(p + 16 * i)), h);
        y = reduce(w);
    }
    return y;
}

// Y_(i+4) = (Y_i ^ X_(i+1)) H^4 ^ X_(i+2) H^3 ^ X_(i+3) H^2 ^ X_(i+4) H:
// 16 PCLMULQDQ and one reduction per 4 blocks.
static __m128i ghash_clmul_4x(const __m128i hp[4], const std::uint8_t* p, std::size_t blocks) {
    __m128i y = _mm_setzero_si128();
    for (std::size_t i = 0; i < blocks; i += 4) {
        wide w;
        mul_acc(w, _mm_xor_si128(y, load_rev(p + 16 * i)), hp[3]);
        mul_acc(w, load_rev(p + 16 * i + 16), hp[2]);
        mul_acc(w, load_rev(p + 16 * i + 32), hp[1]);
        mul_acc(w, load_rev(p + 16 * i + 48), hp[0]);
        y = reduce(w);
    }
    return y;
}

static gcm::block store_rev(__m128i y) {
    gcm::block b;
    _mm_storeu_si128(reinterpret_cast<__m128i*>(b.data()), _mm_shuffle_epi8(y, rev_mask()));
    return b;
}

// ---------------------------------------------------------------- 2: PCLMULQDQ itself

// Each pclmulqdq reads the result of the one before it.
static void pclmul_dependent(long iters) {
    __m128i x = _mm_set_epi64x(0x0123456789abcdef, 0x0fedcba987654321);
    asm volatile("1:\n\t.rept 8\n\tpclmulqdq $0x00, %1, %1\n\t.endr\n\tdec %0\n\tjnz 1b" : "+r"(iters), "+x"(x));
}

// Eight registers, eight chains: a pclmulqdq waits only for the one 8 earlier.
// "+&x" (early clobber) keeps GCC from giving h and a chain one register
// because they start with the same value.
static void pclmul_independent(long iters) {
    const __m128i h = _mm_set_epi64x(0x0123456789abcdef, 0x0fedcba987654321);
    __m128i a = h, b = h, c = h, d = h, e = h, f = h, g = h, k = h;
    asm volatile(
        "1:\n\t.rept 2\n\t"
        "pclmulqdq $0x00, %[h], %[a]\n\tpclmulqdq $0x00, %[h], %[b]\n\t"
        "pclmulqdq $0x00, %[h], %[c]\n\tpclmulqdq $0x00, %[h], %[d]\n\t"
        "pclmulqdq $0x00, %[h], %[e]\n\tpclmulqdq $0x00, %[h], %[f]\n\t"
        "pclmulqdq $0x00, %[h], %[g]\n\tpclmulqdq $0x00, %[h], %[k]\n\t"
        ".endr\n\tdec %[n]\n\tjnz 1b"
        : [n] "+r"(iters), [a] "+&x"(a), [b] "+&x"(b), [c] "+&x"(c), [d] "+&x"(d), [e] "+&x"(e), [f] "+&x"(f),
          [g] "+&x"(g), [k] "+&x"(k)
        : [h] "x"(h));
}

// The other instructions of the reduction, each on the previous result.
static void pxor_dependent(long iters) {
    __m128i x = _mm_set_epi64x(1, 2);
    const __m128i y = _mm_set_epi64x(3, 4);
    asm volatile("1:\n\t.rept 8\n\tpxor %2, %1\n\t.endr\n\tdec %0\n\tjnz 1b" : "+r"(iters), "+x"(x) : "x"(y));
}
static void pslld_dependent(long iters) {
    __m128i x = _mm_set_epi64x(1, 2);
    asm volatile("1:\n\t.rept 8\n\tpslld $1, %1\n\t.endr\n\tdec %0\n\tjnz 1b" : "+r"(iters), "+x"(x));
}
static void pslldq_dependent(long iters) {
    __m128i x = _mm_set_epi64x(1, 2);
    asm volatile("1:\n\t.rept 8\n\tpslldq $4, %1\n\t.endr\n\tdec %0\n\tjnz 1b" : "+r"(iters), "+x"(x));
}

// ---------------------------------------------------------------- shared data

static const std::size_t buf_bytes = 16384, buf_blocks = buf_bytes / 16;

struct data {
    std::uint8_t key[16], iv[16];
    std::vector<std::uint8_t> msg = std::vector<std::uint8_t>(buf_bytes);
    data() {
        std::mt19937 rng(20261117);
        for (auto& b : key) b = static_cast<std::uint8_t>(rng());
        for (auto& b : iv) b = static_cast<std::uint8_t>(rng());
        for (auto& b : msg) b = static_cast<std::uint8_t>(rng());
    }
};

static gcm::block ref_ghash(const gcm::block& h, const std::uint8_t* p, std::size_t blocks) {
    gcm::ghash g(h);
    g.update(p, 16 * blocks);
    return g.y;
}

static const char* yes(bool b) { return b ? "yes" : "no"; }

// ---------------------------------------------------------------- 4: which code OpenSSL picked

// struct gcm128_context of include/crypto/modes.h (3.0.2, TABLE_BITS 4).
struct gcm128_view {
    union {
        u64 u[2];
        std::uint8_t c[16];
    } yi, eki, ek0, len, xi, h;
    u128 htable[16];
    void (*gmult)(u64 xi[2], const u128 htable[16]);
    void (*ghash)(u64 xi[2], const u128 htable[16], const std::uint8_t* inp, std::size_t len);
    unsigned int mres, ares;
    block128_f block;
    void* key;
};

static std::string lib_path;
static std::vector<std::pair<unsigned long, unsigned long>> fdes;  // [start, end) of each function, sorted

static std::vector<std::string> lines_of(const std::string& cmd) {
    std::vector<std::string> out;
    FILE* f = popen(cmd.c_str(), "r");
    if (!f) return out;
    char buf[512];
    while (std::fgets(buf, sizeof buf, f)) out.emplace_back(buf);
    pclose(f);
    return out;
}

// The function (.eh_frame FDE) that contains off, or {0, 0}.
static std::pair<unsigned long, unsigned long> fde_of(unsigned long off) {
    auto it = std::upper_bound(fdes.begin(), fdes.end(), std::make_pair(off, ~0ul));
    if (it == fdes.begin() || off >= (--it)->second) return {0, 0};
    return *it;
}

// Instruction counts that tell the GHASH codes apart. objdump spells
// pclmulqdq by its immediate (pclmullqlqdq, pclmulhqhqdq, ...).
struct mix {
    int insns = 0, vpclmul = 0, pclmul = 0, movzw = 0, shifts = 0, vaesenc = 0, movbe = 0;
    std::string last;
    unsigned long jump = 0;
    void add(const std::string& m, const std::string& arg) {
        const auto starts = [&](const char* p) { return m.rfind(p, 0) == 0; };
        ++insns;
        vpclmul += starts("vpclmul");
        pclmul += starts("pclmul");
        movzw += starts("movzw");
        shifts += starts("shr") || starts("shl") || starts("psrl") || starts("psll") || starts("vpsrl") ||
                  starts("vpsll");
        vaesenc += starts("vaesenc");
        movbe += starts("movbe");
        last = m;
        if (m == "jmp") jump = std::strtoul(arg.c_str(), nullptr, 16);
    }
};

// Calls f(address, mnemonic, first operand) for each instruction objdump
// prints between start and end (the whole library when end is 0).
template <class F>
static void each_insn(unsigned long start, unsigned long end, F f) {
    char range[96] = "";
    if (end) std::snprintf(range, sizeof range, "--start-address=0x%lx --stop-address=0x%lx ", start, end);
    FILE* p = popen(("objdump -d --no-show-raw-insn " + std::string(range) + lib_path).c_str(), "r");
    if (!p) return;
    char buf[512];
    while (std::fgets(buf, sizeof buf, p)) {
        const char* tab = std::strstr(buf, ":\t");
        if (!tab) continue;
        std::istringstream in(tab + 2);
        std::string m, arg;
        in >> m >> arg;
        if (m == "notrack" || m == "bnd") in >> m >> arg;
        f(std::strtoul(buf, nullptr, 16), m, arg);
    }
    pclose(p);
}

static const char* family_names[] = {"4-bit table code (gcm_*_4bit)", "PCLMULQDQ code (gcm_*_clmul)",
                                     "AVX code (gcm_*_avx)"};

struct found {
    std::string text;
    int family = 0, loop_clmul = 0;
};

// The function at p, from p to the end of its FDE; a stub of at most two
// instructions that ends in jmp is followed to the jump target. Its main
// loop is the backward conditional jump whose body has the most
// (v)pclmulqdq, then the most instructions.
static found identify(const void* p, const char* what) {
    found r;
    Dl_info info{};
    if (!dladdr(p, &info)) return {std::string(what) + ": not in a shared object"};
    unsigned long off = reinterpret_cast<unsigned long>(p) - reinterpret_cast<unsigned long>(info.dli_fbase);
    char s[512];
    int n = std::snprintf(s, sizeof s, "%s = libcrypto.so.3+0x%lx", what, off);
    for (;;) {
        const auto f = fde_of(off);
        struct insn {
            unsigned long at;
            std::string m, arg;
        };
        std::vector<insn> code;
        mix c;
        each_insn(off, f.second, [&](unsigned long a, const std::string& m, const std::string& arg) {
            code.push_back({a, m, arg});
            c.add(m, arg);
        });
        if (c.insns <= 2 && c.last == "jmp") {
            n += std::snprintf(s + n, sizeof s - n, ", %d insns ending in jmp 0x%lx", c.insns, c.jump);
            off = c.jump;
            continue;
        }
        r.family = c.vpclmul ? 2 : c.pclmul ? 1 : 0;
        n += std::snprintf(s + n, sizeof s - n, " (0x%lx-0x%lx): %d insns, %d vpclmulqdq, %d pclmulqdq, %d movzw, %d shifts -> %s",
                           off, f.second, c.insns, c.vpclmul, c.pclmul, c.movzw, c.shifts, family_names[r.family]);
        mix best;
        unsigned long lo = 0, hi = 0;
        for (const insn& j : code) {
            if (j.m[0] != 'j' || j.m == "jmp") continue;
            const unsigned long to = std::strtoul(j.arg.c_str(), nullptr, 16);
            if (to < off || to >= j.at) continue;
            mix body;
            for (const insn& i : code)
                if (i.at >= to && i.at <= j.at) body.add(i.m, i.arg);
            const int k = body.vpclmul + body.pclmul, kb = best.vpclmul + best.pclmul;
            if (k > kb || (k == kb && body.insns > best.insns)) {
                best = body;
                lo = to;
                hi = j.at;
            }
        }
        r.loop_clmul = best.vpclmul + best.pclmul;
        if (best.insns)
            std::snprintf(s + n, sizeof s - n, "; main loop 0x%lx-0x%lx: %d insns, %d (v)pclmulqdq", lo, hi, best.insns,
                          r.loop_clmul);
        r.text = s;
        return r;
    }
}

static int openssl_child(const char* label) {
    const char* cap = std::getenv("OPENSSL_ia32cap");
    const std::string tag = std::string("[") + label + "]";
    const data d;
    const aes k(d.key, 16);
    const gcm::block h = gcm::hash_subkey(k);
    const gcm::block ref = ref_ghash(h, d.msg.data(), buf_blocks);

    // Part 4: a GCM128 context, its function pointers and what they point to.
    AES_KEY ak;
    AES_set_encrypt_key(d.key, 128, &ak);
    GCM128_CONTEXT* ctx = CRYPTO_gcm128_new(&ak, reinterpret_cast<block128_f>(AES_encrypt));
    const gcm128_view* v = reinterpret_cast<const gcm128_view*>(ctx);
    u64 h0 = 0, h1 = 0;
    for (int i = 0; i < 8; ++i) {
        h0 = h0 << 8 | h[i];
        h1 = h1 << 8 | h[8 + i];
    }
    const bool layout = v->h.u[0] == h0 && v->h.u[1] == h1 &&
                        v->block == reinterpret_cast<block128_f>(AES_encrypt) && v->key == &ak;
    u64 xi[2] = {0, 0};
    v->ghash(xi, v->htable, d.msg.data(), buf_bytes);
    const bool via_ptr = std::memcmp(xi, ref.data(), 16) == 0;

    Dl_info info{};
    dladdr(reinterpret_cast<const void*>(v->ghash), &info);
    lib_path = info.dli_fname;
    for (const std::string& l : lines_of("readelf --debug-dump=frames " + lib_path + " 2>/dev/null")) {
        unsigned long a, b;
        const std::size_t pc = l.find("pc=");
        if (pc != std::string::npos && std::sscanf(l.c_str() + pc, "pc=%lx..%lx", &a, &b) == 2) fdes.push_back({a, b});
    }
    std::sort(fdes.begin(), fdes.end());
    const found g1 = identify(reinterpret_cast<const void*>(v->ghash), "ghash");
    const found g2 = identify(reinterpret_cast<const void*>(v->gmult), "gmult");
    const int ghash_family = g1.family;
    CRYPTO_gcm128_release(ctx);

    // Part 3: EVP, after checking ciphertext and tags against gcm.hpp.
    std::vector<std::uint8_t> out(buf_bytes), want(buf_bytes);
    std::uint8_t tag_evp[16], tag_ref[16], tag_aad[16], tag_aad_ref[16];
    int len = 0;
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    EVP_EncryptInit_ex(c, EVP_aes_128_gcm(), nullptr, d.key, d.iv);
    EVP_EncryptUpdate(c, out.data(), &len, d.msg.data(), static_cast<int>(buf_bytes));
    EVP_EncryptFinal_ex(c, nullptr, &len);
    EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_GET_TAG, 16, tag_evp);
    gcm::encrypt(k, d.iv, 12, nullptr, 0, d.msg.data(), buf_bytes, want.data(), tag_ref);
    EVP_EncryptInit_ex(c, nullptr, nullptr, nullptr, d.iv);
    EVP_EncryptUpdate(c, nullptr, &len, d.msg.data(), static_cast<int>(buf_bytes));
    EVP_EncryptFinal_ex(c, nullptr, &len);
    EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_GET_TAG, 16, tag_aad);
    gcm::encrypt(k, d.iv, 12, d.msg.data(), buf_bytes, nullptr, 0, nullptr, tag_aad_ref);
    const bool evp_ok = out == want && !std::memcmp(tag_evp, tag_ref, 16) && !std::memcmp(tag_aad, tag_aad_ref, 16);
    std::printf("%s OPENSSL_ia32cap=%s; checks: context H = E_K(0^128), block, key in place: %s; "
                "ghash pointer over 16 KiB = gcm::ghash: %s; EVP ciphertext+tag, AAD-only tag = gcm::encrypt: %s\n",
                tag.c_str(), cap ? cap : "(unset)", yes(layout), yes(via_ptr), yes(evp_ok));
    static const int per_iter[] = {1, 4, 8};  // blocks per main loop iteration, from the source
    std::printf("%s %s, %d block%s per iteration\n", tag.c_str(), g1.text.c_str(), per_iter[ghash_family],
                ghash_family ? "s" : "");
    std::printf("%s %s\n", tag.c_str(), g2.text.c_str());

    // The stitched AES-NI CTR + GHASH code is called only when ghash is the
    // AVX code: find the functions that have both vaesenc and vpclmulqdq.
    if (ghash_family == 2) {
        std::vector<mix> per(fdes.size());
        each_insn(0, 0, [&](unsigned long a, const std::string& m, const std::string& arg) {
            if (m.rfind("vaesenc", 0) && m.rfind("vpclmul", 0) && m.rfind("movbe", 0)) return;
            const auto f = fde_of(a);
            if (f.second) per[std::lower_bound(fdes.begin(), fdes.end(), f) - fdes.begin()].add(m, arg);
        });
        for (std::size_t i = 0; i < fdes.size(); ++i)
            if (per[i].vaesenc && per[i].vpclmul)
                std::printf("%s stitched AES-NI CTR + GHASH = libcrypto.so.3 0x%lx-0x%lx: %d vaesenc, %d vpclmulqdq, "
                            "%d movbe; 6 blocks per loop iteration\n",
                            tag.c_str(), fdes[i].first, fdes[i].second, per[i].vaesenc, per[i].vpclmul, per[i].movbe);
    }

    EVP_CIPHER_CTX* cc = EVP_CIPHER_CTX_new();
    EVP_EncryptInit_ex(cc, EVP_aes_128_ctr(), nullptr, d.key, d.iv);
    const auto ctr = measure([&] {
        if (!EVP_EncryptUpdate(cc, out.data(), &len, d.msg.data(), static_cast<int>(buf_bytes))) std::exit(1);
    }, buf_blocks);
    const auto gcm_enc = measure(
        [&] {
            if (!EVP_EncryptUpdate(c, out.data(), &len, d.msg.data(), static_cast<int>(buf_bytes))) std::exit(1);
        },
        buf_blocks, [&] { EVP_EncryptInit_ex(c, nullptr, nullptr, nullptr, d.iv); });
    EVP_EncryptInit_ex(c, nullptr, nullptr, nullptr, d.iv);
    const auto aad = measure([&] {
        if (!EVP_EncryptUpdate(c, nullptr, &len, d.msg.data(), static_cast<int>(buf_bytes))) std::exit(1);
    }, buf_blocks);
    EVP_CIPHER_CTX_free(cc);
    EVP_CIPHER_CTX_free(c);
    std::printf("%s aes-128-ctr encrypt: %s\n", tag.c_str(), show(ctr, "cycles/block").c_str());
    std::printf("%s aes-128-gcm encrypt: %s\n", tag.c_str(), show(gcm_enc, "cycles/block").c_str());
    std::printf("%s aes-128-gcm 16 KiB AAD only (GHASH): %s\n", tag.c_str(), show(aad, "cycles/block").c_str());
    std::printf("@ %f %f %f %f %f %d %d %d %d\n", ctr.med, gcm_enc.med, aad.med, cond.busy_max, cond.ghz_sum,
                cond.discarded, cond.kept, per_iter[ghash_family], g1.loop_clmul);
    return 0;
}

// ---------------------------------------------------------------- main

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "openssl") == 0) return openssl_child(argv[2]);

    std::printf("%s, pinned to cpu %d; each line: median of 5 runs x 4 slices of 50 ms (min, max run)\n",
                OpenSSL_version(OPENSSL_VERSION), sched_getcpu());
    const data d;
    const gcm::block h = gcm::hash_subkey(aes(d.key, 16));
    const std::uint8_t* p = d.msg.data();

    // 1a: SP 800-38D Algorithm 1 for every block.
    const std::size_t a_blocks = 64;
    const auto ghash_bitwise = [&] {
        gcm::block y{};
        for (std::size_t i = 0; i < a_blocks; ++i) {
            for (int j = 0; j < 16; ++j) y[j] ^= p[16 * i + j];
            y = gcm::mul(y, h);
        }
        return y;
    };
    const bool a_ok = ghash_bitwise() == ref_ghash(h, p, a_blocks);
    const auto a_t = measure([&] { sink = ghash_bitwise()[0]; }, a_blocks);
    std::printf("1a gcm::mul bit by bit, 64 blocks: check vs gcm::ghash equal: %s; %s\n", yes(a_ok),
                show(a_t, "cycles/block").c_str());

    // 1b: Shoup's 4-bit tables as in gcm128.c.
    const gcm::block ref = ref_ghash(h, p, buf_blocks);
    u128 t[16];
    u64 h0 = 0, h1 = 0;
    for (int i = 0; i < 8; ++i) {
        h0 = h0 << 8 | h[i];
        h1 = h1 << 8 | h[8 + i];
    }
    init_4bit(t, h0, h1);
    const auto ghash_4bit = [&] {
        gcm::block y{};
        for (std::size_t i = 0; i < buf_blocks; ++i) {
            for (int j = 0; j < 16; ++j) y[j] ^= p[16 * i + j];
            gmult_4bit(y.data(), t);
        }
        return y;
    };
    const bool b_ok = ghash_4bit() == ref;
    const auto b_t = measure([&] { sink = ghash_4bit()[0]; }, buf_blocks);
    std::printf("1b 4-bit tables (256-byte Htable + rem_4bit), 1024 blocks: check equal: %s; %s\n", yes(b_ok),
                show(b_t, "cycles/block").c_str());

    // 1c, 1d: PCLMULQDQ.
    __m128i hp[4];
    hp[0] = load_rev(h.data());
    for (int i = 1; i < 4; ++i) hp[i] = gfmul(hp[i - 1], hp[0]);
    const bool c_ok = store_rev(ghash_clmul_serial(hp[0], p, buf_blocks)) == ref;
    const auto c_t = measure([&] { sink = _mm_extract_epi8(ghash_clmul_serial(hp[0], p, buf_blocks), 0); }, buf_blocks);
    std::printf("1c PCLMULQDQ, 4 pclmulqdq + 1 reduction per block, 1024 blocks: check equal: %s; %s\n", yes(c_ok),
                show(c_t, "cycles/block").c_str());
    const bool d_ok = store_rev(ghash_clmul_4x(hp, p, buf_blocks)) == ref;
    const auto d_t = measure([&] { sink = _mm_extract_epi8(ghash_clmul_4x(hp, p, buf_blocks), 0); }, buf_blocks);
    std::printf("1d PCLMULQDQ, H^4..H aggregated, 16 pclmulqdq + 1 reduction per 4 blocks: check equal: %s; %s\n",
                yes(d_ok), show(d_t, "cycles/block").c_str());

    // 2: PCLMULQDQ latency and throughput.
    const long iters = 100000;
    const auto lat = measure([&] { pclmul_dependent(iters); }, 8.0 * iters);
    const auto thr = measure([&] { pclmul_independent(iters); }, 16.0 * iters);
    std::printf("2  pclmulqdq, each on the previous result (latency): %s\n", show(lat, "cycles/insn").c_str());
    std::printf("2  pclmulqdq, 8 independent chains (throughput): %s\n", show(thr, "cycles/insn").c_str());
    const auto x_lat = measure([&] { pxor_dependent(iters); }, 8.0 * iters);
    const auto sl_lat = measure([&] { pslld_dependent(iters); }, 8.0 * iters);
    const auto sb_lat = measure([&] { pslldq_dependent(iters); }, 8.0 * iters);
    std::printf("2  pxor, pslld, pslldq, each on the previous result (latency): %.2f, %.2f, %.2f cycles/insn (medians)\n",
                x_lat.med, sl_lat.med, sb_lat.med);

    // 3, 4: OpenSSL once per OPENSSL_ia32cap setting, in a fresh process.
    struct setting {
        const char* label;
        const char* cap;
    };
    const setting settings[] = {{"all on", nullptr},
                                {"AVX off", "~0x1000000000000000:~0"},
                                {"PCLMULQDQ off", "~0x200000000:~0"},
                                {"AES-NI+PCLMULQDQ off", "~0x200000200000000:~0"}};
    double ctr[4], enc[4], aad[4];
    int bpi[4], clmul_per_iter[4];
    for (int s = 0; s < 4; ++s) {
        std::fflush(stdout);
        int fd[2];
        if (pipe(fd) != 0) return 1;
        const pid_t pid = fork();
        if (pid == 0) {
            dup2(fd[1], 1);
            close(fd[0]);
            close(fd[1]);
            if (settings[s].cap)
                setenv("OPENSSL_ia32cap", settings[s].cap, 1);
            else
                unsetenv("OPENSSL_ia32cap");
            execl("/proc/self/exe", "gcm_speed", "openssl", settings[s].label, static_cast<char*>(nullptr));
            _exit(127);
        }
        close(fd[1]);
        FILE* f = fdopen(fd[0], "r");
        char line[1024];
        while (std::fgets(line, sizeof line, f)) {
            conditions c;
            if (std::sscanf(line, "@ %lf %lf %lf %lf %lf %d %d %d %d", &ctr[s], &enc[s], &aad[s], &c.busy_max,
                            &c.ghz_sum, &c.discarded, &c.kept, &bpi[s], &clmul_per_iter[s]) == 9) {
                cond.busy_max = std::max(cond.busy_max, c.busy_max);
                cond.ghz_sum += c.ghz_sum;
                cond.discarded += c.discarded;
                cond.kept += c.kept;
            } else {
                std::fputs(line, stdout);
            }
        }
        std::fclose(f);
        int status = 0;
        waitpid(pid, &status, 0);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return 1;
    }

    // 5: derived numbers.
    std::printf("summary: GCM - CTR per block:");
    for (int s = 0; s < 4; ++s) std::printf(" %s %.1f%s", settings[s].label, enc[s] - ctr[s], s < 3 ? "," : "\n");
    std::printf("summary: GCM - (CTR + GHASH alone) per block:");
    for (int s = 0; s < 4; ++s)
        std::printf(" %s %.1f%s", settings[s].label, enc[s] - ctr[s] - aad[s], s < 3 ? "," : "\n");
    std::printf("summary: cycles per GHASH loop iteration (one reduction each): 1c %.1f (1 block, 4 pclmulqdq), "
                "1d %.1f (4 blocks, 16), OpenSSL PCLMULQDQ %.1f (%d blocks, %d), AVX %.1f (%d blocks, %d)\n",
                c_t.med, 4 * d_t.med, bpi[1] * aad[1], bpi[1], clmul_per_iter[1], bpi[0] * aad[0], bpi[0],
                clmul_per_iter[0]);
    std::printf("summary: ratios 1a/1b %.0f, 1b/1c %.1f, 1c/1d %.2f; OpenSSL GHASH 4-bit/PCLMULQDQ %.1f, "
                "PCLMULQDQ/AVX %.2f\n",
                a_t.med / b_t.med, b_t.med / c_t.med, c_t.med / d_t.med, aad[2] / aad[1], aad[1] / aad[0]);
    std::printf("conditions: other thread(s) of the core:");
    for (int c : siblings()) std::printf(" cpu%d", c);
    std::printf(", busy max %.1f%% in kept runs; %d runs kept, %d discarded; clock %.1f GHz on average\n",
                cond.busy_max, cond.kept, cond.discarded, cond.ghz_sum / cond.kept);
}
```

</details>

<details>
<summary>Output</summary>

```bash
grep -m1 'model name' /proc/cpuinfo
# -> model name	: Intel(R) Core(TM) Ultra 7 165H
dpkg-query -W libssl3
# -> libssl3:amd64	3.0.2-0ubuntu1.30
cat /proc/sys/kernel/perf_event_paranoid
# -> 4
perf stat -e cycles true 2>&1 | head -2
# -> Error:
# -> Access to performance monitoring and observability operations is limited.
g++ -std=c++17 -O2 -Wall -Wextra -mpclmul -msse4.1 gcm_speed.cpp -o gcm_speed -lcrypto && taskset -c 2 ./gcm_speed
# -> OpenSSL 3.0.2 15 Mar 2022, pinned to cpu 2; each line: median of 5 runs x 4 slices of 50 ms (min, max run)
# -> 1a gcm::mul bit by bit, 64 blocks: check vs gcm::ghash equal: yes; 16401 cycles/block (min 15815, max 16611)
# -> 1b 4-bit tables (256-byte Htable + rem_4bit), 1024 blocks: check equal: yes; 226 cycles/block (min 224, max 228)
# -> 1c PCLMULQDQ, 4 pclmulqdq + 1 reduction per block, 1024 blocks: check equal: yes; 27.6 cycles/block (min 27.4, max 27.7)
# -> 1d PCLMULQDQ, H^4..H aggregated, 16 pclmulqdq + 1 reduction per 4 blocks: check equal: yes; 9.08 cycles/block (min 8.97, max 9.13)
# -> 2  pclmulqdq, each on the previous result (latency): 2.97 cycles/insn (min 2.94, max 2.98)
# -> 2  pclmulqdq, 8 independent chains (throughput): 1.00 cycles/insn (min 1.00, max 1.00)
# -> 2  pxor, pslld, pslldq, each on the previous result (latency): 1.00, 1.00, 1.01 cycles/insn (medians)
# -> [all on] OPENSSL_ia32cap=(unset); checks: context H = E_K(0^128), block, key in place: yes; ghash pointer over 16 KiB = gcm::ghash: yes; EVP ciphertext+tag, AAD-only tag = gcm::encrypt: yes
# -> [all on] ghash = libcrypto.so.3+0x2ebb60 (0x2ebb60-0x2ec21a): 335 insns, 70 vpclmulqdq, 0 pclmulqdq, 0 movzw, 7 shifts -> AVX code (gcm_*_avx); main loop 0x2ebd60-0x2ebf78: 106 insns, 26 (v)pclmulqdq, 8 blocks per iteration
# -> [all on] gmult = libcrypto.so.3+0x2ebb40, 2 insns ending in jmp 0x2eb284 (0x2eb284-0x2eb33e): 41 insns, 0 vpclmulqdq, 3 pclmulqdq, 0 movzw, 10 shifts -> PCLMULQDQ code (gcm_*_clmul)
# -> [all on] stitched AES-NI CTR + GHASH = libcrypto.so.3 0x2e99c0-0x2e9f3c: 84 vaesenc, 26 vpclmulqdq, 12 movbe; 6 blocks per loop iteration
# -> [all on] aes-128-ctr encrypt: 6.23 cycles/block (min 6.19, max 6.31)
# -> [all on] aes-128-gcm encrypt: 9.53 cycles/block (min 9.37, max 9.61)
# -> [all on] aes-128-gcm 16 KiB AAD only (GHASH): 4.07 cycles/block (min 4.04, max 4.10)
# -> [AVX off] OPENSSL_ia32cap=~0x1000000000000000:~0; checks: context H = E_K(0^128), block, key in place: yes; ghash pointer over 16 KiB = gcm::ghash: yes; EVP ciphertext+tag, AAD-only tag = gcm::encrypt: yes
# -> [AVX off] ghash = libcrypto.so.3+0x2eb340 (0x2eb340-0x2eb986): 321 insns, 0 vpclmulqdq, 39 pclmulqdq, 0 movzw, 48 shifts -> PCLMULQDQ code (gcm_*_clmul); main loop 0x2eb480-0x2eb5fe: 73 insns, 12 (v)pclmulqdq, 4 blocks per iteration
# -> [AVX off] gmult = libcrypto.so.3+0x2eb280 (0x2eb280-0x2eb33e): 42 insns, 0 vpclmulqdq, 3 pclmulqdq, 0 movzw, 10 shifts -> PCLMULQDQ code (gcm_*_clmul)
# -> [AVX off] aes-128-ctr encrypt: 6.27 cycles/block (min 6.18, max 6.29)
# -> [AVX off] aes-128-gcm encrypt: 13.8 cycles/block (min 13.8, max 13.9)
# -> [AVX off] aes-128-gcm 16 KiB AAD only (GHASH): 7.50 cycles/block (min 7.48, max 7.56)
# -> [PCLMULQDQ off] OPENSSL_ia32cap=~0x200000000:~0; checks: context H = E_K(0^128), block, key in place: yes; ghash pointer over 16 KiB = gcm::ghash: yes; EVP ciphertext+tag, AAD-only tag = gcm::encrypt: yes
# -> [PCLMULQDQ off] ghash = libcrypto.so.3+0x2ea820 (0x2ea820-0x2eb020): 558 insns, 0 vpclmulqdq, 0 pclmulqdq, 16 movzw, 161 shifts -> 4-bit table code (gcm_*_4bit); main loop 0x2eab10-0x2eafee: 335 insns, 0 (v)pclmulqdq, 1 block per iteration
# -> [PCLMULQDQ off] gmult = libcrypto.so.3+0x2ea700 (0x2ea700-0x2ea81a): 78 insns, 0 vpclmulqdq, 0 pclmulqdq, 0 movzw, 14 shifts -> 4-bit table code (gcm_*_4bit)
# -> [PCLMULQDQ off] aes-128-ctr encrypt: 6.28 cycles/block (min 6.13, max 6.36)
# -> [PCLMULQDQ off] aes-128-gcm encrypt: 114 cycles/block (min 113, max 115)
# -> [PCLMULQDQ off] aes-128-gcm 16 KiB AAD only (GHASH): 108 cycles/block (min 108, max 109)
# -> [AES-NI+PCLMULQDQ off] OPENSSL_ia32cap=~0x200000200000000:~0; checks: context H = E_K(0^128), block, key in place: yes; ghash pointer over 16 KiB = gcm::ghash: yes; EVP ciphertext+tag, AAD-only tag = gcm::encrypt: yes
# -> [AES-NI+PCLMULQDQ off] ghash = libcrypto.so.3+0x2ea820 (0x2ea820-0x2eb020): 558 insns, 0 vpclmulqdq, 0 pclmulqdq, 16 movzw, 161 shifts -> 4-bit table code (gcm_*_4bit); main loop 0x2eab10-0x2eafee: 335 insns, 0 (v)pclmulqdq, 1 block per iteration
# -> [AES-NI+PCLMULQDQ off] gmult = libcrypto.so.3+0x2ea700 (0x2ea700-0x2ea81a): 78 insns, 0 vpclmulqdq, 0 pclmulqdq, 0 movzw, 14 shifts -> 4-bit table code (gcm_*_4bit)
# -> [AES-NI+PCLMULQDQ off] aes-128-ctr encrypt: 100 cycles/block (min 98, max 100)
# -> [AES-NI+PCLMULQDQ off] aes-128-gcm encrypt: 210 cycles/block (min 209, max 212)
# -> [AES-NI+PCLMULQDQ off] aes-128-gcm 16 KiB AAD only (GHASH): 108 cycles/block (min 108, max 109)
# -> summary: GCM - CTR per block: all on 3.3, AVX off 7.6, PCLMULQDQ off 107.7, AES-NI+PCLMULQDQ off 110.0
# -> summary: GCM - (CTR + GHASH alone) per block: all on -0.8, AVX off 0.1, PCLMULQDQ off -0.8, AES-NI+PCLMULQDQ off 1.5
# -> summary: cycles per GHASH loop iteration (one reduction each): 1c 27.6 (1 block, 4 pclmulqdq), 1d 36.3 (4 blocks, 16), OpenSSL PCLMULQDQ 30.0 (4 blocks, 12), AVX 32.5 (8 blocks, 26)
# -> summary: ratios 1a/1b 73, 1b/1c 8.2, 1c/1d 3.04; OpenSSL GHASH 4-bit/PCLMULQDQ 14.5, PCLMULQDQ/AVX 1.84
# -> conditions: other thread(s) of the core: cpu1, busy max 4.5% in kept runs; 105 runs kept, 2 discarded; clock 4.6 GHz on average
```

</details>

Dòng cuối ghi điều kiện đo: 105 lần chạy được giữ và 2 lần bị bỏ, CPU 1 bận nhiều nhất 4.5% trong các lần được giữ, và xung nhịp trung bình 4.6 GHz. Mọi số ở mục này chỉ đúng cho P-core của CPU đo, AES-128, và buffer 16 KiB.

### 11.2. GHASH tự viết

Bốn bản cài ở phần 1 tính cùng một hàm, nhưng khác nhau ở chuỗi phụ thuộc giữa hai block liên tiếp:

<div align="center">

| Bản cài | Chu kỳ mỗi block | Việc trên chuỗi phụ thuộc mỗi block |
|:---|---:|:---|
| 1a. `gcm::mul`, từng bit | khoảng 16000 | 128 vòng, mỗi vòng rẽ nhánh theo một bit |
| 1b. Bảng 4 bit (Shoup) | 226 | 32 lần tra bảng nối tiếp |
| 1c. PCLMULQDQ, rút gọn mỗi block | 27.6 | Nhân 128 bit, rồi rút gọn |
| 1d. PCLMULQDQ, gộp 4 block | 9.08 | Một lần rút gọn cho 4 block |

</div>

**1a** là thuật toán 1 viết thẳng, có 128 vòng, mỗi vòng một phép XOR và một phép dịch 16 byte. Bản này chỉ để học, và con số chỉ có nghĩa ở bậc $10^4$ chu kỳ.

**1b** dùng bảng tính trước của Shoup, cách mà phần mềm dùng trước khi có lệnh nhân không nhớ. [McGrew và Viega mục 4.1](https://web.archive.org/web/20161222014410id_/http://csrc.nist.gov/groups/ST/toolkit//BCM/documents/proposedmodes/gcm/gcm-revised-spec.pdf#page=14) so các cách dùng bảng. Cách đơn giản dùng 16 bảng 8 bit, tốn 65536 byte cho mỗi khóa. Bản 4 bit của Shoup chỉ tốn 256 byte cho mỗi khóa, cộng 64 byte dùng chung. Bản C của OpenSSL làm theo cách này ([gcm128.c dòng 221-365](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/gcm128.c#L221-L365)). `gcm_init_4bit` dựng bảng `Htable` 16 phần tử, chứa $H$ nhân với mỗi giá trị 4 bit. `gcm_gmult_4bit` dịch kết quả 4 bit mỗi bước, sửa 4 bit rơi ra bằng bảng `rem_4bit`, rồi XOR một phần tử của `Htable`. Một block có 32 nhóm 4 bit, và mỗi bước cần kết quả của bước trước, nên 32 lần tra bảng nối tiếp nhau. Bản 1b viết lại đúng cách này. Trên x86-64, `rem_4bit` và `gcm_gmult_4bit` bằng C không được biên dịch. Chúng nằm trong `# ifndef GHASH_ASM` ([dòng 292-300](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/gcm128.c#L292-L300) và [dòng 542-551](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/gcm128.c#L542-L551)), và bản build định nghĩa `GHASH_ASM` cho x86-64 ([build.info dòng 3-8](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/build.info#L3-L8)). OpenSSL chạy bản assembly ở mục 11.3.

**1c** dùng lệnh `pclmulqdq`. Lệnh này nhân không nhớ hai nửa 64 bit, ra tích 128 bit. Bit 0 và bit 4 của byte imm8 chọn nửa nào của mỗi toán hạng ([Intel SDM tập 2B, bảng 4-14](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=251)). CPU hỗ trợ lệnh khi `CPUID.01H:ECX.PCLMULQDQ[bit 1] = 1` ([SDM tập 1, mục 12.13.4](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=320)). Viết mỗi block thành hai nửa 64 bit, $a = a_1 x^{64} \oplus a_0$ và $b = b_1 x^{64} \oplus b_0$. Tích $a b = a_1 b_1 x^{128} \oplus (a_1 b_0 \oplus a_0 b_1) x^{64} \oplus a_0 b_0$ có bốn tích con, mỗi tích một lệnh `pclmulqdq`. Bản 1c dùng đúng 4 lệnh, ra tích 255 bit, rồi rút gọn modulo $P(x)$ bằng các lệnh dịch và XOR. Cách Karatsuba chỉ cần 3 lệnh, vì $a_1 b_0 \oplus a_0 b_1 = (a_1 \oplus a_0)(b_1 \oplus b_0) \oplus a_1 b_1 \oplus a_0 b_0$. OpenSSL dùng cách này ([ghash-x86_64.pl dòng 465-496](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/asm/ghash-x86_64.pl#L465-L496)).

Thứ tự bit phản chiếu của GCM (mục 4.1) không cần đảo từng bit. Trong block GCM, bit cao nhất của byte 0 là $x^0$. Đảo thứ tự 16 byte rồi đọc block thành số 128 bit thì $x^0$ nằm ở bit 127 và $x^{127}$ ở bit 0, tức đúng dạng phản chiếu của đa thức. Tích không nhớ của hai đa thức bậc tối đa 127 chỉ dài 255 bit, nên tích của hai số phản chiếu bằng phản chiếu 256 bit của tích, dịch phải 1 bit. Gueron và Kounavis viết đẳng thức này là $\mathrm{reflected}(A) \cdot \mathrm{reflected}(B) = \mathrm{reflected}(A \cdot B) \gg 1$, với $\cdot$ là phép nhân không nhớ chưa rút gọn ([Intel, mục Avoiding Bit Reflecting](https://www.intel.com/content/dam/develop/external/us/en/documents/clmul-wp-rev-2-02-2014-04-20.pdf#page=20)). Vì vậy bản 1c chỉ đảo thứ tự byte của block, nhân, dịch kết quả sang trái 1 bit để bù, rồi rút gọn. OpenSSL không dịch từng tích, mà dịch $H$ một lần khi đặt khóa ("<<1 twist", [ghash-x86_64.pl dòng 549-558](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/asm/ghash-x86_64.pl#L549-L558)).

Phần 2 đo `pclmulqdq` trên P-core: độ trễ 2.97 chu kỳ, thông lượng 1 lệnh mỗi chu kỳ. `pxor`, `pslld` và `pslldq` có độ trễ 1 chu kỳ. Bản 1c bị giới hạn bởi độ trễ: block sau phải chờ phép rút gọn của block trước. Chuỗi của mỗi block đi qua phép XOR với block mới, bốn lệnh `pclmulqdq` phát lần lượt mỗi chu kỳ một lệnh, rồi một dãy lệnh dịch và XOR nối tiếp của phép rút gọn. Lab chỉ đo tổng 27.6 chu kỳ của cả chuỗi, không đo riêng từng đoạn.

**1d** phá chuỗi bằng cách gộp rút gọn (aggregated reduction). Khai triển bốn bước Horner liên tiếp cho:

$$
Y_{i+4} = (Y_i \oplus X_{i+1}) \bullet H^{4} \oplus X_{i+2} \bullet H^{3} \oplus X_{i+3} \bullet H^{2} \oplus X_{i+4} \bullet H
$$

$H^2$, $H^3$ và $H^4$ tính một lần cho mỗi khóa. Bốn tích chưa rút gọn được XOR với nhau, rồi chỉ rút gọn một lần. Chỉ tích đầu phụ thuộc $Y_i$, ba tích còn lại chạy chồng lên nhau. Gueron và Kounavis viết: "the gain is that reduction is required only once in a few blocks" ([Intel, mục Aggregated Reduction Method](https://www.intel.com/content/dam/develop/external/us/en/documents/clmul-wp-rev-2-02-2014-04-20.pdf#page=24)). Hình dưới đây cho thấy cách Horner có bốn lần rút gọn nối tiếp trên chuỗi $Y$, còn cách gộp chỉ có một phép nhân và một lần rút gọn trên chuỗi cho mỗi 4 block:

<p align="center">
  <img src="images/ghash_aggregation.svg" alt="Trên: chuỗi Y_i qua bốn lần XOR với X, nhân với H và rút gọn, mỗi lần chờ lần trước. Dưới: Y_i XOR X_{i+1} nhân H mũ 4, X_{i+2} nhân H mũ 3, X_{i+3} nhân H mũ 2, X_{i+4} nhân H, bốn tích XOR lại rồi rút gọn một lần thành Y_{i+4}">
</p>

Bản 1d tốn 36.3 chu kỳ cho 4 block, tức 9.08 chu kỳ mỗi block, nhanh hơn 1c 3.04 lần. 16 lệnh `pclmulqdq` cho 4 block, với thông lượng 1 lệnh mỗi chu kỳ, đặt sàn 16 chu kỳ. Phần còn lại là chuỗi đi qua $Y$ và các lệnh không phải phép nhân, như dịch, XOR và đảo byte.

### 11.3. Bản cài của OpenSSL

OpenSSL chọn bản GHASH theo vector tính năng ([gcm128.c dòng 736-766](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/gcm128.c#L736-L766)). Có PCLMULQDQ thì dùng `gcm_*_avx` khi có cả AVX và MOVBE, nếu không thì dùng `gcm_*_clmul`. Không có PCLMULQDQ thì dùng `gcm_*_4bit`. Phần 4 của Output đọc con trỏ `ghash` trong context và xác nhận lựa chọn đó:

<div align="center">

| `OPENSSL_ia32cap` | Bản GHASH | Dấu hiệu trong mã máy | Block mỗi vòng lặp |
|:---|:---|:---|---:|
| Không đặt | AVX | 70 lệnh `vpclmulqdq` | 8 |
| Tắt AVX | CLMUL | 39 lệnh `pclmulqdq` | 4 |
| Tắt PCLMULQDQ | 4 bit | Không có lệnh nhân không nhớ, 16 lệnh `movzw` | 1 |
| Tắt AES-NI và PCLMULQDQ | 4 bit | Như dòng trên | 1 |

</div>

Số block mỗi vòng khớp với source: vòng `.Loop8x_avx` xử lý 8 block ([ghash-x86_64.pl dòng 1319-1433](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/asm/ghash-x86_64.pl#L1319-L1433)), `.Lmod4_loop` 4 block ([dòng 768-847](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/asm/ghash-x86_64.pl#L768-L847)), và `.Louter_loop` của bản 4 bit 1 block ([dòng 349-428](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/asm/ghash-x86_64.pl#L349-L428)). Bản 4 bit bằng assembly không làm 32 bước 4 bit như bản 1b. `gcm_ghash_4bit` dựng thêm trên stack bảng `Hshr4`, chứa các phần tử của `Htable` dịch phải 4 bit ([dòng 311-347](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/asm/ghash-x86_64.pl#L311-L347)). Mỗi bước của `.Louter_loop` xử lý một byte. Nó dịch kết quả 8 bit, rồi XOR một phần tử `Htable` chọn theo 4 bit thấp và một phần tử `Hshr4` chọn theo 4 bit cao ([dòng 349-428](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/asm/ghash-x86_64.pl#L349-L428)). 8 bit rơi ra được sửa bằng bảng `.Lrem_8bit` gồm 256 phần tử 16 bit ([dòng 1622-1661](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/asm/ghash-x86_64.pl#L1622-L1661)). Một block vì vậy chỉ có khoảng 16 bước nối tiếp thay vì 32. Mỗi bước đọc `.Lrem_8bit` bằng một lệnh `movzw`, và lab đếm được 16 lệnh như vậy.

Khi bản GHASH là `gcm_ghash_avx` và CTR dùng AES-NI, provider dùng một hàm ghép (stitched) AES và GHASH ([aes_platform.h dòng 228-229](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/crypto/aes_platform.h#L228-L229), [cipher_aes_gcm_hw.c dòng 62-70](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_gcm_hw.c#L62-L70)). Hàm `_aesni_ctr32_ghash_6x` mã hóa 6 counter block và băm 6 block bản mã trong cùng một vòng ([aesni-gcm-x86_64.pl dòng 92-404](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/asm/aesni-gcm-x86_64.pl#L92-L404)). Lab tìm thấy hàm này trong `libcrypto.so.3` với 84 lệnh `vaesenc`, 26 lệnh `vpclmulqdq` và 12 lệnh `movbe`. Chương trình dưới đây mã hóa 16 KiB bằng một lần gọi `EVP_EncryptUpdate`. gdb chạy nó và đếm số lần dừng ở năm chỗ: đầu `EVP_EncryptUpdate`, đầu `aesni_gcm_encrypt`, đầu hàm ghép, đầu vòng 6 block `.Loop6x` của hàm ghép, và lệnh `ret` của `aesni_gcm_encrypt`. Ở lệnh `ret`, thanh ghi `rax` giữ số byte hàm đã xử lý. Breakpoint ở `EVP_EncryptUpdate` cho thấy các breakpoint đã được đặt. Offset của các hàm lấy từ `objdump -d`, và chỉ đúng cho bản dựng của gói `libssl3` 3.0.2-0ubuntu1.30:

<details>
<summary>Code</summary>

```cpp
// Encrypts 16 KiB with EVP aes-128-gcm in one EVP_EncryptUpdate call, so that
// gdb can count how often OpenSSL's stitched AES-NI CTR + GHASH function
// _aesni_ctr32_ghash_6x and its 6-block loop run (see the Output block). The
// program prints the start of the tag, so each run is visible, and checks
// ciphertext and tag against gcm::encrypt.
//   g++ -std=c++17 -O2 -Wall -Wextra stitched.cpp -o stitched -lcrypto && ./stitched

#include "code/gcm.hpp"
#include <openssl/evp.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

int main() {
    const std::size_t n = 16384;
    std::uint8_t key[16], iv[12];
    for (int i = 0; i < 16; ++i)
        key[i] = static_cast<std::uint8_t>(i);
    for (int i = 0; i < 12; ++i)
        iv[i] = static_cast<std::uint8_t>(0xa0 + i);
    std::vector<std::uint8_t> p(n), c(n), c_ref(n);
    for (std::size_t i = 0; i < n; ++i)
        p[i] = static_cast<std::uint8_t>(i * 7 + 1);

    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    std::uint8_t tag[16], tag_ref[16];
    int len = 0, fin = 0;
    bool ok = ctx && EVP_EncryptInit_ex(ctx, EVP_aes_128_gcm(), nullptr, key, iv) == 1 &&
              EVP_EncryptUpdate(ctx, c.data(), &len, p.data(), static_cast<int>(n)) == 1 &&
              EVP_EncryptFinal_ex(ctx, c.data() + len, &fin) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16, tag) == 1;
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) {
        std::printf("EVP aes-128-gcm failed\n");
        return 1;
    }

    aes k(key, 16);
    gcm::encrypt(k, iv, 12, nullptr, 0, p.data(), n, c_ref.data(), tag_ref);
    const bool same = static_cast<std::size_t>(len + fin) == n &&
                      std::memcmp(c.data(), c_ref.data(), n) == 0 &&
                      std::memcmp(tag, tag_ref, 16) == 0;

    std::printf("EVP aes-128-gcm, %zu bytes in one EVP_EncryptUpdate: tag starts ", n);
    for (int i = 0; i < 8; ++i)
        std::printf("%02x", tag[i]);
    std::printf("; ciphertext and tag = gcm::encrypt: %s\n", same ? "yes" : "NO");
    return same ? 0 : 1;
}
```

</details>

<details>
<summary>Output</summary>

```bash
cat > stitched.gdb <<'EOF'
# Offsets in libcrypto.so.3 of Ubuntu libssl3 3.0.2-0ubuntu1.30 (objdump -d).
set debuginfod enabled off
python
import gdb, os

class Count(gdb.Breakpoint):
    def stop(self):
        self.hits += 1
        if self.ret:
            self.rax.append(str(int(gdb.parse_and_eval("$rax"))))
        return False

points = [(0x190100, "EVP_EncryptUpdate entry", False),
          (0x2ea200, "aesni_gcm_encrypt entry", False),
          (0x2e99c0, "_aesni_ctr32_ghash_6x entry", False),
          (0x2e9a00, ".Loop6x head", False),
          (0x2ea633, "aesni_gcm_encrypt ret", True)]
bps = []

def on_load(event):
    name = os.path.realpath(event.new_objfile.filename)
    if bps or os.path.basename(name) != "libcrypto.so.3":
        return
    maps = [f.split() for f in open(f"/proc/{gdb.selected_inferior().pid}/maps")]
    base = next(int(f[0].split("-")[0], 16) for f in maps
                if os.path.realpath(f[-1]) == name and int(f[2], 16) == 0)
    for off, label, ret in points:
        bp = Count(f"*{base + off:#x}", internal=True)
        bp.off, bp.label, bp.ret, bp.hits, bp.rax = off, label, ret, 0, []
        bps.append(bp)

gdb.events.new_objfile.connect(on_load)
gdb.execute("run")
for bp in bps:
    rax = f", rax (bytes done) {' '.join(bp.rax) or '-'}" if bp.ret else ""
    print(f"gdb: libcrypto.so.3+{bp.off:#x} {bp.label}: hits {bp.hits}{rax}")
end
EOF
g++ -std=c++17 -O2 -Wall -Wextra stitched.cpp -o stitched -lcrypto && ./stitched
# -> EVP aes-128-gcm, 16384 bytes in one EVP_EncryptUpdate: tag starts de4639f186094d4f; ciphertext and tag = gcm::encrypt: yes
gdb -batch -q -x stitched.gdb ./stitched 2>&1 | grep -E '^(EVP|gdb:) '
# -> EVP aes-128-gcm, 16384 bytes in one EVP_EncryptUpdate: tag starts de4639f186094d4f; ciphertext and tag = gcm::encrypt: yes
# -> gdb: libcrypto.so.3+0x190100 EVP_EncryptUpdate entry: hits 1
# -> gdb: libcrypto.so.3+0x2ea200 aesni_gcm_encrypt entry: hits 1
# -> gdb: libcrypto.so.3+0x2e99c0 _aesni_ctr32_ghash_6x entry: hits 1
# -> gdb: libcrypto.so.3+0x2e9a00 .Loop6x head: hits 168
# -> gdb: libcrypto.so.3+0x2ea633 aesni_gcm_encrypt ret: hits 1, rax (bytes done) 16320
OPENSSL_ia32cap='~0x1000000000000000:~0' gdb -batch -q -x stitched.gdb ./stitched 2>&1 | grep -E '^(EVP|gdb:) '
# -> EVP aes-128-gcm, 16384 bytes in one EVP_EncryptUpdate: tag starts de4639f186094d4f; ciphertext and tag = gcm::encrypt: yes
# -> gdb: libcrypto.so.3+0x190100 EVP_EncryptUpdate entry: hits 1
# -> gdb: libcrypto.so.3+0x2ea200 aesni_gcm_encrypt entry: hits 0
# -> gdb: libcrypto.so.3+0x2e99c0 _aesni_ctr32_ghash_6x entry: hits 0
# -> gdb: libcrypto.so.3+0x2e9a00 .Loop6x head: hits 0
# -> gdb: libcrypto.so.3+0x2ea633 aesni_gcm_encrypt ret: hits 0, rax (bytes done) -
```

</details>

- **Mặc định**: `aesni_gcm_encrypt` và hàm ghép chạy 1 lần, và vòng `.Loop6x` chạy 168 vòng. `aesni_gcm_encrypt` báo đã xử lý 16320 byte, tức $(2 + 168) \cdot 96$: hai nhóm 6 block do `_aesni_ctr32_6x` mã hóa trước khi vào hàm ghép ([aesni-gcm-x86_64.pl dòng 702-726](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/asm/aesni-gcm-x86_64.pl#L702-L726)), và 168 vòng, mỗi vòng 6 block. 64 byte còn lại đi qua `CRYPTO_gcm128_encrypt_ctr32` ([cipher_aes_gcm_hw.c dòng 70-85](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_gcm_hw.c#L70-L85)).
- **Tắt AVX**: ba breakpoint trong mã ghép không dừng lần nào, còn `EVP_EncryptUpdate` vẫn dừng 1 lần. Bản mã và tag giống hệt ở hai thiết lập.

Phần 3 cho các số đo sau, tính bằng chu kỳ mỗi block:

<div align="center">

| `OPENSSL_ia32cap` | AES-128-CTR | AES-128-GCM | GHASH riêng | GCM trừ CTR | GCM trừ (CTR + GHASH) |
|:---|---:|---:|---:|---:|---:|
| Không đặt | 6.23 | 9.53 | 4.07 | 3.3 | -0.8 |
| Tắt AVX | 6.27 | 13.8 | 7.50 | 7.6 | 0.1 |
| Tắt PCLMULQDQ | 6.28 | 114 | 108 | 108 | -1 |
| Tắt AES-NI và PCLMULQDQ | 100 | 210 | 108 | 110 | 2 |

</div>

Hai cột cuối lấy từ hai dòng `summary` của Output, tính trên trung vị chưa làm tròn. Ở hai hàng cuối, GCM dao động tới 2-3 chu kỳ giữa các lần chạy (min-max 113-115 và 209-212), nên hiệu được làm tròn tới đơn vị.

- **Mặc định**, GCM tốn hơn CTR 3.3 chu kỳ mỗi block. [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 7.1 đo được 3.1 trong một lần chạy khác. GHASH riêng tốn 4.07, nhưng GCM tốn ít hơn CTR cộng GHASH riêng khoảng 0.8 chu kỳ. Khoảng chênh này lớn hơn dao động giữa các lần chạy: GCM chậm nhất là 9.61, còn CTR và GHASH riêng nhanh nhất là 6.19 và 4.04. Lab gdb ở trên cho thấy hàm ghép chạy ở thiết lập này. AES và GHASH chạy chồng lên nhau trong hàm ghép giải thích được khoảng chênh, nhưng lab không đo trực tiếp phần chạy chồng đó.
- **Ba thiết lập còn lại** không dùng hàm ghép: điều kiện trong source đòi `gcm_ghash_avx`, và lab gdb thấy hàm ghép không chạy khi tắt AVX. GCM tốn gần đúng CTR cộng GHASH riêng, lệch -1 tới 2 chu kỳ, cỡ dao động giữa các lần chạy. `CRYPTO_gcm128_encrypt_ctr32` mã hóa từng đoạn 3 KiB bằng CTR rồi mới băm đoạn đó (`GHASH_CHUNK`, [gcm128.c dòng 557](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/gcm128.c#L557)).
- **Bản 4 bit bằng assembly** tốn 108 chu kỳ mỗi block, gấp 14.5 lần bản CLMUL. Con số này chưa tới một nửa 226 chu kỳ của bản 1b, khớp với số bước nối tiếp giảm từ 32 xuống khoảng 16. Bản CLMUL tốn gấp 1.84 lần bản AVX.

Dòng tóm tắt thứ ba của Output tính chi phí cho mỗi vòng lặp, và mỗi vòng có đúng một lần rút gọn. Bảng dưới đây đặt chi phí đó cạnh số lệnh nhân trong vòng, lấy từ Output:

<div align="center">

| Bản cài | Block mỗi vòng | Lệnh nhân mỗi vòng | Chu kỳ mỗi vòng | Chu kỳ mỗi block |
|:---|---:|---:|---:|---:|
| 1c, tự viết | 1 | 4 | 27.6 | 27.6 |
| 1d, tự viết | 4 | 16 | 36.3 | 9.08 |
| CLMUL, OpenSSL | 4 | 12 | 30.0 | 7.50 |
| AVX, OpenSSL | 8 | 26 | 32.5 | 4.07 |

</div>

OpenSSL dùng Karatsuba, 3 lệnh cho mỗi tích. Vòng 4 block của bản CLMUL vì vậy có 12 lệnh nhân, và nó rút gọn bằng lệnh dịch và XOR ([dòng 768-847](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/asm/ghash-x86_64.pl#L768-L847)). Vòng 8 block của bản AVX có 24 lệnh cho 8 tích và 2 lệnh cho phép rút gọn ([dòng 1319-1433](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/asm/ghash-x86_64.pl#L1319-L1433)).

Mỗi vòng bị chặn dưới bởi hai thứ. Thứ nhất là chuỗi phụ thuộc đi qua $Y$: phép nhân với block mới phải chờ phép rút gọn của vòng trước. Thứ hai là số lệnh nhân, vì P-core chỉ phát 1 lệnh `pclmulqdq` mỗi chu kỳ (phần 2), nên một vòng có $k$ lệnh nhân tốn ít nhất $k$ chu kỳ. Trên P-core của CPU đo, cả bốn vòng tốn 27.6-36.3 chu kỳ, dù chúng xử lý 1, 4 hay 8 block. Ba vòng đầu còn xa sàn thông lượng của chúng (4, 16 và 12 chu kỳ). Điều này gợi ý rằng chuỗi đi qua $Y$ quyết định chi phí của các vòng đó. Gộp nhiều block hơn vào mỗi lần rút gọn vì vậy làm chi phí mỗi block giảm mạnh: 1d rẻ hơn 1c 3.04 lần. Vòng AVX tốn 32.5 chu kỳ, gần sàn 26 chu kỳ của 26 lệnh nhân, nên gộp thêm block không còn lợi nhiều. Comment đầu file ghash-x86_64.pl nói cả hai giới hạn ([dòng 50-66](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/asm/ghash-x86_64.pl#L50-L66)): "Critical path consists of 3 independent pclmulqdq instructions, Karatsuba post-processing and reduction". Comment viết tiếp: "As issue rate for pclmulqdq is limited, it makes lesser sense to aggregate more multiplications than it takes to perform remaining non-multiplication operations". Lab không tách được khoảng chênh giữa vòng 1d (36.3 chu kỳ) và vòng CLMUL của OpenSSL (30.0 chu kỳ), vì hai vòng khác nhau cả ở số lệnh nhân lẫn ở cách rút gọn.

## 12. GCM trong TLS

### 12.1. TLS 1.3

[RFC 8446 mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2) dùng AEAD với AAD là header của record:

$$
\texttt{additional\_data} = \texttt{opaque\_type} \,\|\, \texttt{legacy\_record\_version} \,\|\, \texttt{length}
$$

Ba trường này là 5 byte đầu của `TLSCiphertext`. `length` là độ dài phần mã hóa, gồm cả tag. Nonce 12 byte là `client_write_iv` hay `server_write_iv` XOR số thứ tự record 64 bit, đệm 0 bên trái ([mục 5.3](https://www.rfc-editor.org/rfc/rfc8446#section-5.3)). Tag 16 byte nằm ở cuối record. Giải mã lỗi thì bên nhận "MUST terminate the connection with a "bad_record_mac" alert". [record.md](../../../network/application/tls/record/record.md) mục 3 giải mã record của một phiên TLS 1.3 thật, và [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 9 giải mã record của RFC 8448 chỉ bằng phần CTR.

Chương trình dưới đây tính lại tag của hai record server trong [RFC 8448 mục 3](https://www.rfc-editor.org/rfc/rfc8448#section-3), suite `TLS_AES_128_GCM_SHA256`, chỉ bằng gcm.hpp. Mọi đầu vào được đọc từ văn bản RFC theo nhãn, kèm số dòng. Phần cuối thử bốn đầu vào sai mà một bản cài TLS có thể dùng nhầm:

<details>
<summary>Code</summary>

```cpp
// The 16-byte tag at the end of a TLS 1.3 record (RFC 8448 section 3,
// TLS_AES_128_GCM_SHA256) is T = E_K(J0) XOR GHASH_H(A, C), computed here from
// scratch: A is the 5-byte record header, C the encrypted part, and the nonce
// is iv XOR the 64-bit sequence number. Wrong nonce or wrong A give another tag.
//   g++ -std=c++17 -O2 -Wall -Wextra tls13_gcm.cpp -o tls13_gcm && ./tls13_gcm

#include "code/gcm.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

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
    std::printf("  %-16s %3zu octets, rfc8448.txt line %zu\n", label.c_str(), v.size(), at + 1);
    return v;
}

std::string hex(const std::uint8_t* p, std::size_t n) { return aes::to_hex(p, n); }
std::string hex(const bytes& b) { return hex(b.data(), b.size()); }

// RFC 8446 section 5.3: the sequence number, big-endian and padded on the
// left to 12 bytes, XOR iv.
bytes nonce_of(const bytes& iv, std::uint64_t seq) {
    bytes n = iv;
    for (int i = 0; i < 8; ++i)
        n[11 - i] ^= static_cast<std::uint8_t>(seq >> (8 * i));
    return n;
}

// T = E_K(J0) XOR GHASH_H(A || 0^v || C || 0^u || [len(A)]_64 || [len(C)]_64).
// blocks receives the number of GHASH input blocks, s the value S.
gcm::block tag_of(const bytes& key, const bytes& nonce, const bytes& a, const std::uint8_t* c,
                  std::size_t c_len, std::size_t* blocks = nullptr, gcm::block* s = nullptr) {
    const aes k(key.data(), key.size());
    const gcm::block h = gcm::hash_subkey(k);
    const gcm::block j = gcm::j0(h, nonce.data(), nonce.size());
    std::size_t count = 0;
    gcm::ghash g(h);
    g.on_block = [&count](const gcm::block&, const gcm::block&) { ++count; };
    g.update(a.data(), a.size());
    g.update(c, c_len);
    g.block_in(gcm::lengths(a.size(), c_len));
    const gcm::block ekj = k.encrypt(j);
    gcm::block t{};
    for (int i = 0; i < 16; ++i)
        t[i] = ekj[i] ^ g.y[i];
    if (blocks)
        *blocks = count;
    if (s)
        *s = g.y;
    return t;
}

const char* same(const std::uint8_t* a, const std::uint8_t* b) {
    return std::equal(a, a + 16, b) ? "equal" : "different";
}

int main() {
    std::ifstream f("rfc8448.txt");
    for (std::string l; std::getline(f, l);)
        lines.push_back(l);
    std::printf("inputs (first occurrence after each label in rfc8448.txt section 3)\n");
    const std::size_t hs = find("{server}  derive write traffic keys for handshake data", 0);
    const bytes hs_key = value("key expanded", hs), hs_iv = value("iv expanded", hs);
    const std::size_t r0 = find("{server}  send handshake record", hs);
    const bytes hs_payload = value("payload", r0), rec = value("complete record", r0);
    const std::size_t ap = find("{server}  derive write traffic keys for application data", 0);
    const bytes ap_key = value("key expanded", ap), ap_iv = value("iv expanded", ap);
    const std::size_t r2 = find("{server}  send application_data record", ap);
    const bytes ad_rec = value("complete record", r2);

    const std::size_t len = rec[3] << 8 | rec[4], c_len = len - 16;
    const bytes a(rec.begin(), rec.begin() + 5);
    const std::uint8_t* c = &rec[5];
    const std::uint8_t* wire = &rec[rec.size() - 16];
    std::printf("server handshake record (handshake key), sequence number 0\n"
                "  header (A) %s: type %02x, version %02x%02x, length %02x%02x = %zu\n"
                "  record %zu = 5 + %zu; C = %zu bytes, then 16 tag bytes\n",
                hex(a).c_str(), a[0], a[1], a[2], a[3], a[4], len, rec.size(), len, c_len);
    const bytes nonce = nonce_of(hs_iv, 0);
    const aes k(hs_key.data(), hs_key.size());
    const gcm::block h = gcm::hash_subkey(k);
    const gcm::block j = gcm::j0(h, nonce.data(), nonce.size());
    std::printf("  nonce = iv XOR seq    %s\n  H = E_K(0^128)        %s\n"
                "  J0 = nonce||00000001  %s\n  E_K(J0)               %s\n",
                hex(nonce).c_str(), aes::to_hex(h).c_str(), aes::to_hex(j).c_str(),
                aes::to_hex(k.encrypt(j)).c_str());
    std::size_t blocks = 0;
    gcm::block s{};
    const gcm::block t = tag_of(hs_key, nonce, a, c, c_len, &blocks, &s);
    std::printf("  GHASH input blocks, total %zu:\n"
                "    A %zu bytes -> 1 block (%zu bytes + %zu zero bytes)\n"
                "    C %zu bytes -> %zu full blocks + 1 block (%zu bytes + %zu zero bytes)\n"
                "    1 length block %s: len(A) %zu bits, len(C) %zu bits\n",
                blocks, a.size(), a.size(), 16 - a.size(), c_len, c_len / 16, c_len % 16,
                16 - c_len % 16, aes::to_hex(gcm::lengths(a.size(), c_len)).c_str(),
                a.size() * 8, c_len * 8);
    std::printf("  S = GHASH_H(...)      %s\n  T = E_K(J0) XOR S     %s\n"
                "  tag on the wire       %s\n  T vs wire tag: %s\n",
                aes::to_hex(s).c_str(), aes::to_hex(t).c_str(), hex(wire, 16).c_str(),
                same(t.data(), wire));
    bytes p(c_len);
    const bool ok = gcm::decrypt(k, nonce.data(), 12, a.data(), 5, c, c_len, wire, 16, p.data());
    bytes expected = hs_payload;
    expected.push_back(0x16);
    std::printf("  gcm::decrypt(whole record): %s; plaintext %zu bytes == payload (%zu) || 16: "
                "%s\n", ok ? "accepted" : "FAIL", p.size(), hs_payload.size(),
                p == expected ? "yes" : "no");

    const std::size_t ad_len = ad_rec[3] << 8 | ad_rec[4];
    const bytes ad_a(ad_rec.begin(), ad_rec.begin() + 5), ad_nonce = nonce_of(ap_iv, 1);
    const std::uint8_t* ad_wire = &ad_rec[ad_rec.size() - 16];
    gcm::block ad_s{};
    const gcm::block ad_t = tag_of(ap_key, ad_nonce, ad_a, &ad_rec[5], ad_len - 16, &blocks, &ad_s);
    std::printf("server application_data record (application key), sequence number 1\n"
                "  header (A) %s, record %zu = 5 + %zu, C = %zu bytes, %zu GHASH blocks\n"
                "  nonce = iv XOR seq    %s\n  S                     %s\n"
                "  T = E_K(J0) XOR S     %s\n  tag on the wire       %s\n  T vs wire tag: %s\n",
                hex(ad_a).c_str(), ad_rec.size(), ad_len, ad_len - 16, blocks,
                hex(ad_nonce).c_str(), aes::to_hex(ad_s).c_str(), aes::to_hex(ad_t).c_str(),
                hex(ad_wire, 16).c_str(), same(ad_t.data(), ad_wire));

    std::printf("wrong inputs, server handshake record (wire tag %s)\n", hex(wire, 16).c_str());
    auto wrong = [&](const std::string& what, const bytes& n, const bytes& aad) {
        const gcm::block w = tag_of(hs_key, n, aad, c, c_len);
        std::printf("  %-44s T %s %s\n", what.c_str(), aes::to_hex(w).c_str(),
                    same(w.data(), wire));
    };
    wrong("nonce " + hex(nonce_of(hs_iv, 1)) + " (seq 1)", nonce_of(hs_iv, 1), a);
    bytes a_plain = a;
    a_plain[3] = static_cast<std::uint8_t>(c_len >> 8);
    a_plain[4] = static_cast<std::uint8_t>(c_len);
    wrong("A " + hex(a_plain) + " (length " + std::to_string(c_len) + ", inner plaintext)",
          nonce, a_plain);
    wrong("A empty", nonce, bytes{});
    bytes a12(8, 0);
    a12.insert(a12.end(), a_plain.begin(), a_plain.end());
    wrong("A " + hex(a12) + " (TLS 1.2 style)", nonce, a12);
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://www.rfc-editor.org/rfc/rfc8448.txt
g++ -std=c++17 -O2 -Wall -Wextra tls13_gcm.cpp -o tls13_gcm && ./tls13_gcm
# -> inputs (first occurrence after each label in rfc8448.txt section 3)
# ->   key expanded      16 octets, rfc8448.txt line 367
# ->   iv expanded       12 octets, rfc8448.txt line 372
# ->   payload          657 octets, rfc8448.txt line 457
# ->   complete record  679 octets, rfc8448.txt line 490
# ->   key expanded      16 octets, rfc8448.txt line 592
# ->   iv expanded       12 octets, rfc8448.txt line 597
# ->   complete record   72 octets, rfc8448.txt line 831
# -> server handshake record (handshake key), sequence number 0
# ->   header (A) 17030302a2: type 17, version 0303, length 02a2 = 674
# ->   record 679 = 5 + 674; C = 658 bytes, then 16 tag bytes
# ->   nonce = iv XOR seq    5d313eb2671276ee13000b30
# ->   H = E_K(0^128)        259b60d93eae95816853feb0e1a6936a
# ->   J0 = nonce||00000001  5d313eb2671276ee13000b3000000001
# ->   E_K(J0)               af42a6271e04d9b8cf9b167325e0435f
# ->   GHASH input blocks, total 44:
# ->     A 5 bytes -> 1 block (5 bytes + 11 zero bytes)
# ->     C 658 bytes -> 41 full blocks + 1 block (2 bytes + 14 zero bytes)
# ->     1 length block 00000000000000280000000000001490: len(A) 40 bits, len(C) 5264 bits
# ->   S = GHASH_H(...)      1040f5d94f71673141ee18af76d74e74
# ->   T = E_K(J0) XOR S     bf0253fe5175be898e750edc53370d2b
# ->   tag on the wire       bf0253fe5175be898e750edc53370d2b
# ->   T vs wire tag: equal
# ->   gcm::decrypt(whole record): accepted; plaintext 658 bytes == payload (657) || 16: yes
# -> server application_data record (application key), sequence number 1
# ->   header (A) 1703030043, record 72 = 5 + 67, C = 51 bytes, 6 GHASH blocks
# ->   nonce = iv XOR seq    cf782b88dd83549aadf1e985
# ->   S                     0e15b2ae0e59332ea1d340653b4cafdb
# ->   T = E_K(J0) XOR S     1c0047c2abf332540dd032e167c2955d
# ->   tag on the wire       1c0047c2abf332540dd032e167c2955d
# ->   T vs wire tag: equal
# -> wrong inputs, server handshake record (wire tag bf0253fe5175be898e750edc53370d2b)
# ->   nonce 5d313eb2671276ee13000b31 (seq 1)       T e1b5f806d6ed12a985c5995f349ea8f2 different
# ->   A 1703030292 (length 658, inner plaintext)   T 8f116e99d781ba6d3a80152c1e56f98d different
# ->   A empty                                      T 3d41c45fd54a349a934b6cf57425c296 different
# ->   A 00000000000000001703030292 (TLS 1.2 style) T 7fed1457fed563e681b6649edad74e72 different
```

</details>

- **Header** `17 03 03 02 a2`: loại `17` (application_data), phiên bản `0303`, độ dài 674. Record dài 679 = 5 + 674 byte, và bản mã dài 674 - 16 = 658 byte.
- **Nonce** bằng iv, vì số thứ tự là 0. $J_0$ là nonce nối `00000001`.
- **Đầu vào GHASH** có 44 block: 1 block AAD, 42 block bản mã (41 block đầy và 1 block chứa 2 byte), và 1 block độ dài. Block độ dài ghi 40 bit cho 5 byte AAD và 5264 bit cho 658 byte bản mã.
- **Tag** $E_K(J_0) \oplus S$ trùng 16 byte cuối của record. `gcm::decrypt` nhận record, và bản rõ là 657 byte `payload` của RFC cộng byte `16`, loại nội dung handshake.
- **Record application_data** có số thứ tự 1, nên nonce chỉ khác iv ở byte cuối: `e984` thành `e985`. Bản mã 51 byte cho 6 block GHASH: 1 + 4 + 1.
- **Đầu vào sai**: số thứ tự 1 thay vì 0, độ dài trong AAD là 658 (độ dài bản rõ bên trong, như TLS 1.2), AAD rỗng, và AAD 13 byte kiểu TLS 1.2. Cả bốn cho tag khác, và bên nhận sẽ gửi alert `bad_record_mac`.

### 12.2. TLS 1.2

TLS 1.2 gửi một phần nonce trong mỗi record. [RFC 5288 mục 3](https://www.rfc-editor.org/rfc/rfc5288#section-3) định nghĩa nonce 12 byte gồm hai phần:

<div align="center">

| Phần | Độ dài | Nguồn | Có trên dây |
|:---|---:|:---|:---|
| `salt` | 4 byte | `client_write_IV` hay `server_write_IV` của key block | Không |
| `nonce_explicit` | 8 byte | Bên gửi chọn | Có, ở đầu mỗi record |

</div>

RFC 5288 chỉ đòi: "Each value of the nonce_explicit MUST be distinct for each distinct invocation of the GCM encrypt function for any fixed key". Nó để bên gửi tự chọn cách: "The nonce_explicit MAY be the 64-bit sequence number". AAD theo [RFC 5246 mục 6.2.3.3](https://www.rfc-editor.org/rfc/rfc5246#section-6.2.3.3) dài 13 byte: "additional_data = seq_num + TLSCompressed.type + TLSCompressed.version + TLSCompressed.length". `TLSCompressed.length` là độ dài bản rõ, không phải độ dài record như TLS 1.3. Key block sinh bằng PRF của TLS 1.2 với nhãn `"key expansion"` ([RFC 5246 mục 6.3](https://www.rfc-editor.org/rfc/rfc5246#section-6.3)). Suite GCM không có khóa MAC, và mỗi IV trong key block chỉ dài 4 byte.

RFC 5246 và RFC 5288 không kèm trace mẫu như RFC 8448 của TLS 1.3, nên chương trình dưới đây tự tạo một phiên. Client và server của libssl chạy trong cùng một process, nối nhau bằng memory BIO, nên chương trình thấy mọi byte trên dây. Suite là `TLS_PSK_WITH_AES_128_GCM_SHA256`, mã `00 a8` ([RFC 5487 mục 2](https://www.rfc-editor.org/rfc/rfc5487#section-2)). Suite PSK dùng khóa chia sẻ trước, nên không cần certificate. Chương trình lấy master secret mà OpenSSL báo ra, tự tính key block bằng PRF, rồi giải mã và kiểm tag từng record của client bằng gcm.hpp. Khóa, random và nonce đổi sau mỗi lần chạy, nên Output chỉ là một lần chạy:

<details>
<summary>Code</summary>

```cpp
// A TLS 1.2 AES-128-GCM record (RFC 5288, RFC 5246 6.2.3.3) taken apart: an OpenSSL
// client and server talk through memory BIOs, the program keeps the client's bytes,
// derives the key block from the master secret and decrypts every encrypted client
// record with gcm.hpp: nonce = client_write_IV || explicit nonce, 13-byte AAD.
//   g++ -std=c++17 -O2 -Wall -Wextra tls12_gcm.cpp -o tls12_gcm -lssl -lcrypto && ./tls12_gcm

#include "code/gcm.hpp"

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/ssl.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using bytes = std::vector<std::uint8_t>;

static const char* const identity = "client1";
static const std::uint8_t psk_key[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                                         0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};

std::string hex(const std::uint8_t* p, std::size_t n) {
    std::string s;
    char buf[3];
    for (std::size_t i = 0; i < n; ++i) {
        std::snprintf(buf, sizeof buf, "%02x", p[i]);
        s += buf;
    }
    return s;
}

// The client's PSK callback (RFC 4279): it names its identity and returns the key.
unsigned int client_psk(SSL*, const char*, char* id, unsigned int max_id, unsigned char* psk,
                        unsigned int max_psk) {
    if (std::strlen(identity) + 1 > max_id || sizeof psk_key > max_psk)
        return 0;
    std::strcpy(id, identity);
    std::memcpy(psk, psk_key, sizeof psk_key);
    return sizeof psk_key;
}

// The server's PSK callback: it looks up the key for the identity the client sent.
unsigned int server_psk(SSL*, const char* id, unsigned char* psk, unsigned int max_psk) {
    if (std::strcmp(id, identity) != 0 || sizeof psk_key > max_psk)
        return 0;
    std::memcpy(psk, psk_key, sizeof psk_key);
    return sizeof psk_key;
}

SSL_CTX* make_ctx(bool server) {
    SSL_CTX* ctx = SSL_CTX_new(server ? TLS_server_method() : TLS_client_method());
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_max_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_security_level(ctx, 2);
    SSL_CTX_set_cipher_list(ctx, "PSK-AES128-GCM-SHA256");
    if (server)
        SSL_CTX_set_psk_server_callback(ctx, server_psk);
    else
        SSL_CTX_set_psk_client_callback(ctx, client_psk);
    return ctx;
}

// Moves everything one side wrote into the other side's read BIO; returns the bytes moved.
bytes shuttle(BIO* from, BIO* to) {
    bytes out;
    std::uint8_t buf[4096];
    int n;
    while ((n = BIO_read(from, buf, sizeof buf)) > 0) {
        out.insert(out.end(), buf, buf + n);
        BIO_write(to, buf, n);
    }
    return out;
}

// P_SHA256(secret, seed) of RFC 5246 section 5, truncated to n bytes.
bytes p_sha256(const bytes& secret, const bytes& seed, std::size_t n) {
    bytes out;
    std::uint8_t a[32], h[32];
    unsigned int len = 0;
    HMAC(EVP_sha256(), secret.data(), int(secret.size()), seed.data(), seed.size(), a, &len);
    while (out.size() < n) {
        bytes in(a, a + 32);
        in.insert(in.end(), seed.begin(), seed.end());
        HMAC(EVP_sha256(), secret.data(), int(secret.size()), in.data(), in.size(), h, &len);
        out.insert(out.end(), h, h + 32);
        HMAC(EVP_sha256(), secret.data(), int(secret.size()), a, 32, a, &len);
    }
    out.resize(n);
    return out;
}

struct record {
    std::uint8_t type;
    std::uint16_t version;
    bytes body;
};

std::uint64_t be64(const std::uint8_t* p) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i)
        v = v << 8 | p[i];
    return v;
}

void put_be64(std::uint8_t* p, std::uint64_t v) {
    for (int i = 7; i >= 0; --i, v >>= 8)
        p[i] = std::uint8_t(v);
}

// AAD of RFC 5246 6.2.3.3: seq_num || type || version || length.
bytes make_aad(std::uint64_t seq, const record& r, std::size_t length) {
    bytes a(13);
    put_be64(a.data(), seq);
    a[8] = r.type;
    a[9] = std::uint8_t(r.version >> 8);
    a[10] = std::uint8_t(r.version);
    a[11] = std::uint8_t(length >> 8);
    a[12] = std::uint8_t(length);
    return a;
}

bool open_record(const aes& k, const bytes& salt, std::uint64_t seq, const record& r,
          std::size_t aad_length, bytes& p) {
    const std::size_t clen = r.body.size() - 8 - 16;
    std::uint8_t nonce[12];
    std::memcpy(nonce, salt.data(), 4);
    std::memcpy(nonce + 4, r.body.data(), 8);
    const bytes a = make_aad(seq, r, aad_length);
    p.assign(clen, 0);
    return gcm::decrypt(k, nonce, 12, a.data(), a.size(), r.body.data() + 8, clen,
                        r.body.data() + 8 + clen, 16, p.data());
}

int main() {
    SSL_CTX* cctx = make_ctx(false);
    SSL_CTX* sctx = make_ctx(true);
    SSL* c = SSL_new(cctx);
    SSL* s = SSL_new(sctx);
    BIO *c_in = BIO_new(BIO_s_mem()), *c_out = BIO_new(BIO_s_mem());
    BIO *s_in = BIO_new(BIO_s_mem()), *s_out = BIO_new(BIO_s_mem());
    SSL_set_bio(c, c_in, c_out);
    SSL_set_bio(s, s_in, s_out);
    SSL_set_connect_state(c);
    SSL_set_accept_state(s);

    bytes wire;  // every byte the client sent
    for (int round = 0; round < 10 && !(SSL_is_init_finished(c) && SSL_is_init_finished(s));
         ++round) {
        SSL_do_handshake(c);
        bytes w = shuttle(c_out, s_in);
        wire.insert(wire.end(), w.begin(), w.end());
        SSL_do_handshake(s);
        shuttle(s_out, c_in);
    }
    const char* msg[2] = {"GET /index.html HTTP/1.1\r\n", "Host: example.com\r\n"};
    for (const char* m : msg) {
        SSL_write(c, m, int(std::strlen(m)));
        bytes w = shuttle(c_out, s_in);
        wire.insert(wire.end(), w.begin(), w.end());
    }
    std::string got;
    char rbuf[256];
    int n;
    while ((n = SSL_read(s, rbuf, sizeof rbuf)) > 0)
        got.append(rbuf, std::size_t(n));

    std::printf("TLS 1.2 %s (0x%04x), security level %d, extended master secret %s\n",
                SSL_get_cipher_name(c),
                unsigned(SSL_CIPHER_get_protocol_id(SSL_get_current_cipher(c))),
                SSL_get_security_level(c),
                SSL_get_extms_support(c) == 1 ? "on" : "off");
    std::printf("server SSL_read got %zu bytes, equal to the two messages: %s\n", got.size(),
                got == std::string(msg[0]) + msg[1] ? "yes" : "no");

    // Part 1: split the client's bytes into records.
    std::vector<record> enc;
    std::printf("Client records (type, version, length; hex, hex, decimal):\n");
    bool after_ccs = false;
    for (std::size_t i = 0; i + 5 <= wire.size();) {
        record r{wire[i], std::uint16_t(wire[i + 1] << 8 | wire[i + 2]), {}};
        const std::size_t len = std::size_t(wire[i + 3] << 8 | wire[i + 4]);
        r.body.assign(wire.begin() + long(i) + 5, wire.begin() + long(i + 5 + len));
        std::printf("  %02x %04x %3zu", r.type, r.version, len);
        if (after_ccs) {
            std::printf("  explicit nonce %s, ciphertext %zu, tag %s\n",
                        hex(r.body.data(), 8).c_str(), len - 24,
                        hex(r.body.data() + len - 16, 16).c_str());
            enc.push_back(r);
        } else {
            const char* what = "ChangeCipherSpec";
            if (r.type == 22)
                what = r.body[0] == 1 ? "ClientHello" : "ClientKeyExchange";
            std::printf("  %s\n", what);
        }
        after_ccs = after_ccs || r.type == 20;
        i += 5 + len;
    }
    const record& app = enc[1];
    const std::size_t app_c = app.body.size() - 24;
    std::printf("Record seq 1, header | explicit nonce | ciphertext | tag:\n");
    std::printf("  %02x %04x %04zx | %s |\n  %s |\n  %s\n", app.type, app.version, app.body.size(),
                hex(app.body.data(), 8).c_str(), hex(app.body.data() + 8, app_c).c_str(),
                hex(app.body.data() + 8 + app_c, 16).c_str());

    // Part 2: key block = PRF(master_secret, "key expansion", server_random || client_random).
    bytes ms(48), cr(32), sr(32);
    ms.resize(SSL_SESSION_get_master_key(SSL_get_session(c), ms.data(), ms.size()));
    SSL_get_client_random(c, cr.data(), cr.size());
    SSL_get_server_random(c, sr.data(), sr.size());
    const char* label = "key expansion";
    bytes seed(label, label + std::strlen(label));
    seed.insert(seed.end(), sr.begin(), sr.end());
    seed.insert(seed.end(), cr.begin(), cr.end());
    const bytes kb = p_sha256(ms, seed, 2 * 16 + 2 * 4);
    std::printf("master secret %zu bytes, key block %zu bytes (no MAC keys):\n", ms.size(),
                kb.size());
    std::printf("  client_write_key %s\n  server_write_key %s\n",
                hex(kb.data(), 16).c_str(), hex(kb.data() + 16, 16).c_str());
    std::printf("  client_write_IV  %s\n  server_write_IV  %s\n",
                hex(kb.data() + 32, 4).c_str(), hex(kb.data() + 36, 4).c_str());
    const aes k(kb.data(), 16);
    const bytes salt(kb.begin() + 32, kb.begin() + 36);

    // Part 3: decrypt each record; the length in the AAD is the plaintext length.
    const bytes a1 = make_aad(1, app, app_c);
    std::printf("AAD seq 1: seq %s | type %s | version %s | length %s (= %zu - 8 - 16)\n",
                hex(a1.data(), 8).c_str(), hex(a1.data() + 8, 1).c_str(),
                hex(a1.data() + 9, 2).c_str(), hex(a1.data() + 11, 2).c_str(), app.body.size());
    for (std::size_t seq = 0; seq < enc.size(); ++seq) {
        bytes p;
        const bool ok = open_record(k, salt, seq, enc[seq], enc[seq].body.size() - 24, p);
        std::printf("  seq %zu: nonce %s|%s, %s: ", seq, hex(salt.data(), 4).c_str(),
                    hex(enc[seq].body.data(), 8).c_str(), ok ? "tag ok" : "FAIL");
        if (enc[seq].type == 22) {
            std::uint8_t fin[64];
            const std::size_t fl = SSL_get_finished(c, fin, sizeof fin);
            std::printf("Finished\n    msg_type %02x, length %u, verify_data %s, "
                        "= SSL_get_finished: %s\n", p[0],
                        unsigned(p[1] << 16 | p[2] << 8 | p[3]), hex(p.data() + 4, 12).c_str(),
                        fl == 12 && std::memcmp(fin, p.data() + 4, 12) == 0 ? "yes" : "no");
        } else {
            std::string t(p.begin(), p.end());
            if (t.size() >= 2)
                t.replace(t.size() - 2, 2, "\\r\\n");
            std::printf("\"%s\"\n", t.c_str());
        }
    }

    // Part 4: explicit nonce values.
    std::printf("Explicit nonces:\n");
    for (std::size_t seq = 0; seq < enc.size(); ++seq) {
        const std::uint64_t v = be64(enc[seq].body.data());
        std::printf("  seq %zu  %016llx", seq, (unsigned long long)v);
        if (seq > 0)
            std::printf("  minus previous = %llu",
                        (unsigned long long)(v - be64(enc[seq - 1].body.data())));
        std::printf("  equal to seq: %s\n", v == seq ? "yes" : "no");
    }

    // Part 5: wrong AAD.
    bytes p;
    std::printf("Wrong AAD on seq 1:\n");
    std::printf("  length = TLSCiphertext length %zu instead of %zu: %s\n", app.body.size(),
                app_c, open_record(k, salt, 1, app, app.body.size(), p) ? "accepted" : "rejected");
    std::printf("  seq_num = 2 instead of 1:                       %s\n",
                open_record(k, salt, 2, app, app_c, p) ? "accepted" : "rejected");

    SSL_free(c);
    SSL_free(s);
    SSL_CTX_free(cctx);
    SSL_CTX_free(sctx);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra tls12_gcm.cpp -o tls12_gcm -lssl -lcrypto && ./tls12_gcm
# -> TLS 1.2 PSK-AES128-GCM-SHA256 (0x00a8), security level 2, extended master secret on
# -> server SSL_read got 45 bytes, equal to the two messages: yes
# -> Client records (type, version, length; hex, hex, decimal):
# ->   16 0301 107  ClientHello
# ->   16 0303  13  ClientKeyExchange
# ->   14 0303   1  ChangeCipherSpec
# ->   16 0303  40  explicit nonce 6e4322ba2b44abbd, ciphertext 16, tag 7e0bf832abc9b12e60575aa7e2a81ae1
# ->   17 0303  50  explicit nonce 6e4322ba2b44abbe, ciphertext 26, tag c1d51a7461eb54a0578bd94f9869113a
# ->   17 0303  43  explicit nonce 6e4322ba2b44abbf, ciphertext 19, tag 3c1ec1ae6f7435085456562a7ebbb3ec
# -> Record seq 1, header | explicit nonce | ciphertext | tag:
# ->   17 0303 0032 | 6e4322ba2b44abbe |
# ->   b168d9abf1f552d0768a0eef3f7d14baf457c05d781e1658ae05 |
# ->   c1d51a7461eb54a0578bd94f9869113a
# -> master secret 48 bytes, key block 40 bytes (no MAC keys):
# ->   client_write_key 1e3c30b909a2caff8a969ea8818d6782
# ->   server_write_key 838ef3a45b06d4dcf30c739fd04724c1
# ->   client_write_IV  1b7efb98
# ->   server_write_IV  313dcb98
# -> AAD seq 1: seq 0000000000000001 | type 17 | version 0303 | length 001a (= 50 - 8 - 16)
# ->   seq 0: nonce 1b7efb98|6e4322ba2b44abbd, tag ok: Finished
# ->     msg_type 14, length 12, verify_data 91235d659ef556d8fe7b1663, = SSL_get_finished: yes
# ->   seq 1: nonce 1b7efb98|6e4322ba2b44abbe, tag ok: "GET /index.html HTTP/1.1\r\n"
# ->   seq 2: nonce 1b7efb98|6e4322ba2b44abbf, tag ok: "Host: example.com\r\n"
# -> Explicit nonces:
# ->   seq 0  6e4322ba2b44abbd  equal to seq: no
# ->   seq 1  6e4322ba2b44abbe  minus previous = 1  equal to seq: no
# ->   seq 2  6e4322ba2b44abbf  minus previous = 1  equal to seq: no
# -> Wrong AAD on seq 1:
# ->   length = TLSCiphertext length 50 instead of 26: rejected
# ->   seq_num = 2 instead of 1:                       rejected
```

</details>

- **Record**: sau ChangeCipherSpec, client gửi ba record mã hóa: Finished (loại `16`) và hai record dữ liệu (loại `17`). Mỗi độ dài bằng 8 byte nonce explicit cộng bản mã cộng 16 byte tag: 40 = 8 + 16 + 16, 50 = 8 + 26 + 16, 43 = 8 + 19 + 16.
- **Key block** dài 40 byte = 16 + 16 + 4 + 4: hai khóa, rồi hai IV 4 byte, không có khóa MAC.
- **AAD** của record số 1 là `0000000000000001 | 17 | 0303 | 001a`. `001a` = 26 = 50 - 8 - 16 là độ dài bản rõ.
- **Giải mã**: cả ba tag đều đúng. Finished giải ra `14`, độ dài 12, rồi 12 byte `verify_data`, trùng giá trị `SSL_get_finished` trả về. Hai record dữ liệu giải ra đúng hai dòng chữ client đã gửi.
- **Nonce explicit** tăng 1 sau mỗi record, nhưng không bằng số thứ tự 0, 1, 2. OpenSSL chép salt rồi lấy 8 byte ngẫu nhiên làm giá trị đầu, chỉ ở phía mã hóa ([ciphercommon_gcm.c dòng 484-488](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_gcm.c#L484-L488)). Với mỗi record, `getivgen` chép 8 byte hiện tại vào record rồi tăng chúng lên 1 ([dòng 103-118](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_gcm.c#L103-L118)). [Böck và cộng sự, mục 7.2](https://files.usenix.org/s3fs-public/cdn/woot16-paper-bock.pdf#page=8) ghi cùng cách làm ở OpenSSL 1.0.2g.
- **AAD sai**: độ dài là độ dài record (50) thay cho độ dài bản rõ (26), hay số thứ tự sai, đều bị từ chối.

Việc để bên gửi tự chọn nonce explicit là nguồn của các lỗi Böck và cộng sự tìm thấy. Trong 184 server lặp nonce, "23 devices simply always used zero", và 84 thiết bị dùng một giá trị ngẫu nhiên cho record đầu rồi toàn giá trị 0 ([mục 5](https://files.usenix.org/s3fs-public/cdn/woot16-paper-bock.pdf#page=5)). TLS 1.3 bỏ hẳn lựa chọn này: nonce là iv XOR số thứ tự, không có trên dây, và hai bên cùng tự đếm.

## 13. Sai lầm thường gặp

1. **Dùng lại nonce với cùng khóa.** Một lần lặp làm lộ $H$, rồi kẻ tấn công giả được tag cho mọi message dưới mọi nonce hắn thấy (mục 9). Dùng nonce xác định như TLS 1.3, hay AES-GCM-SIV khi không bảo đảm được nonce không lặp.
2. **Lấy độ dài tag từ message.** EVP nhận tag dài 1 tới 16 byte. Với tag 1 byte, kẻ tấn công giả được trong tối đa 256 lần thử (mục 7.2). Cố định $t$ theo giao thức, và kiểm độ dài tag trước khi đặt nó.
3. **Dùng bản rõ trước khi `EVP_DecryptFinal_ex` trả về 1.** Lúc đó buffer đã chứa bản rõ bị sửa (mục 7.2).
4. **Chỉ thử bằng ca rỗng hay ca không có AAD.** Ba ca rỗng của McGrew và Viega bỏ lọt cả năm lỗi GHASH ở mục 5.3, và cả 18 ca bỏ lọt lỗi `inc128`. Thử cả AAD và bản mã có độ dài lẻ, cả IV 12 byte lẫn IV dài khác, và một IV làm counter quấn.
5. **Đọc block theo thứ tự bit tự nhiên.** Kết quả là một hàm khác hẳn: 0/100000 tích trùng (mục 4.2). Bit cao nhất của byte 0 là hệ số của $x^0$.
6. **Nối AAD với bản mã rồi mới đệm, hay quên block độ dài.** Chỉ ca có AAD dài lẻ bắt được lỗi đệm (mục 5.3). Thiếu block độ dài thì hai AAD chỉ khác nhau ở byte 0 cuối cho cùng $S$ (mục 5.1).
7. **IV ngẫu nhiên với quá nhiều message.** SP 800-38D giới hạn IV ngẫu nhiên ở $2^{32}$ lần mã hóa cho mỗi khóa. Tới $2^{33}$ lần, xác suất trùng IV đã là $2^{-31}$, vượt yêu cầu $2^{-32}$ (mục 10.2).
8. **Sai AAD của TLS.** TLS 1.3 dùng header 5 byte, với độ dài gồm cả tag. TLS 1.2 dùng 13 byte, với độ dài bản rõ (mục 12). Lẫn hai cách là tag sai.
9. **Dùng tag 32 hay 64 bit mà không theo phụ lục C.** Message càng dài thì tag ngắn càng mất nhiều bit an toàn, và mỗi lần giả thành công làm lộ thêm $H$ (mục 6.2).
10. **Chia AAD ra nhiều lần gọi, hay đưa AAD sau dữ liệu.** Bản cài dạng luồng phải giữ phần block chưa đủ 16 byte giữa các lần gọi, và chỉ đệm khi chuyển sang dữ liệu. EVP làm đúng việc đó, và trả về 0 khi AAD tới sau dữ liệu (mục 7.2).

## 14. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Thành phần | Giá trị |
|:---|:---|
| Khóa băm | $H = E_K(0^{128})$, tính một lần cho mỗi khóa |
| $J_0$ với IV 96 bit | IV nối `00000001`; dữ liệu bắt đầu từ IV nối `00000002` |
| $J_0$ với IV khác | $\mathrm{GHASH}_H(\mathit{IV} \,\|\, 0^{s+64} \,\|\, [\mathrm{len}(\mathit{IV})]_{64})$ |
| Đầu vào GHASH | AAD đệm 0, bản mã đệm 0, rồi $[\mathrm{len}(A)]_{64} \,\|\, [\mathrm{len}(C)]_{64}$ tính theo bit |
| GHASH | $Y_i = (Y_{i-1} \oplus X_i) \bullet H$, tức $X_1 H^m \oplus \cdots \oplus X_m H$ |
| Tag | $T = \mathrm{MSB}_t(E_K(J_0) \oplus S)$; TLS dùng $t = 128$ |
| GMAC | GCM với bản rõ rỗng: tag chỉ trên AAD |
| Phép nhân | Modulo $x^{128} + x^7 + x^2 + x + 1$; bit `0x80` của byte 0 là $x^0$; $R$ là `e1 00 … 00` |
| Giải mã | Tính $S$ trên bản mã, so tag trong thời gian hằng, chỉ trả bản rõ khi tag đúng |
| Một message | Bản rõ tối đa $2^{39} - 256$ bit, tức $2^{32} - 2$ block |
| IV ngẫu nhiên | Tối đa $2^{32}$ lần mã hóa cho mỗi khóa |
| Lặp nonce, message một block | $T_1 \oplus T_2 = (C_1 \oplus C_2) \bullet H^2$: lộ $H$, giả được tag |
| Lặp nonce, message bất kỳ | $H$ là nghiệm của $f$; $\gcd(f, X^{2^{128}} \oplus X)$ cho vài ứng viên, message thứ ba để lại $H$ |
| TLS 1.3 | Nonce = iv XOR số thứ tự; AAD là header 5 byte |
| TLS 1.2 | Nonce = salt 4 byte + explicit 8 byte trong record; AAD 13 byte với độ dài bản rõ |
| Tốc độ, P-core | OpenSSL AES-128: GCM 9.53, CTR 6.23, GHASH riêng 4.07 chu kỳ mỗi block |

</div>

- GCM là CTR cộng một đa thức tính tại $H$, che bằng mặt nạ $E_K(J_0)$. Mọi tính chất của nó suy ra từ đó: kiểm được tag trước khi giải mã, nhanh nhờ nhân không nhớ và gộp rút gọn, và sụp khi mặt nạ lặp.
- Thứ tự bit, cách đệm, block độ dài và $J_0$ phải khớp tới từng bit. Ca thử rỗng không kiểm được các phần đó.
- Khi dùng: nonce không bao giờ lặp, tag 16 byte cố định, và không dùng bản rõ trước khi kiểm xong tag.

## 15. Nguồn tham khảo

- M. Dworkin, NIST SP 800-38D, *Recommendation for Block Cipher Modes of Operation: Galois/Counter Mode (GCM) and GMAC*, 2007, mục 3, 5.2.1.1, 5.2.1.2, 5.2.2, 6.3, 6.4, 6.5, 7.1, 7.2, 8, 8.2, 8.3, phụ lục A, B, C. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf)
- NIST, *NIST to Revise Special Publication 800-38D*, 2024, toàn văn thông báo. [csrc.nist.gov](https://csrc.nist.gov/News/2024/nist-to-revise-sp-80038d-gcm-and-gmac-modes)
- NIST, *SP 800-38D*, trang công bố trên CSRC, 2024, ghi chú kế hoạch sửa đổi ngày 6/3/2024, xem ngày 17/11/2026. [csrc.nist.gov](https://csrc.nist.gov/pubs/sp/800/38/d/final)
- D. McGrew, J. Viega, *The Galois/Counter Mode of Operation (GCM)*, bản sửa 2005, mục 2.1, 2.3, 2.5, 3, 4.1, phụ lục B. [web.archive.org, bản lưu của csrc.nist.gov](https://web.archive.org/web/20161222014410/http://csrc.nist.gov/groups/ST/toolkit//BCM/documents/proposedmodes/gcm/gcm-revised-spec.pdf)
- N. Ferguson, *Authentication weaknesses in GCM*, góp ý gửi NIST, 2005, mục 3, 4, 5 và phần khuyến nghị. [csrc.nist.gov](https://csrc.nist.gov/csrc/media/projects/block-cipher-techniques/documents/bcm/comments/cwc-gcm/ferguson2.pdf)
- A. Joux, *Authentication Failures in NIST version of GCM*, góp ý gửi NIST, 2006, mục 3. [csrc.nist.gov](https://csrc.nist.gov/csrc/media/projects/block-cipher-techniques/documents/bcm/comments/800-38-series-drafts/gcm/joux_comments.pdf)
- H. Böck, A. Zauner, S. Devlin, J. Somorovsky, P. Jovanovic, *Nonce-Disrespecting Adversaries: Practical Forgery Attacks on GCM in TLS*, USENIX WOOT 2016, phần tóm tắt, mục 3.2, 3.4, 5, 7.2. [usenix.org](https://files.usenix.org/s3fs-public/cdn/woot16-paper-bock.pdf)
- D. McGrew, RFC 5116, *An Interface and Algorithms for Authenticated Encryption*, 2008, mục 2.1, 2.2, 5.1, 5.1.1, 5.2, và erratum 5219. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5116)
- S. Gueron, A. Langley, Y. Lindell, RFC 8452, *AES-GCM-SIV: Nonce Misuse-Resistant Authenticated Encryption*, 2019, mục 1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8452)
- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018, mục 5.2, 5.3, 5.5, 9.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- M. Thomson, RFC 8448, *Example Handshake Traces for TLS 1.3*, 2019, mục 3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8448)
- J. Salowey, A. Choudhury, D. McGrew, RFC 5288, *AES Galois Counter Mode (GCM) Cipher Suites for TLS*, 2008, mục 3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5288)
- T. Dierks, E. Rescorla, RFC 5246, *The Transport Layer Security (TLS) Protocol Version 1.2*, 2008, mục 5, 6.2.3.3, 6.3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5246)
- M. Badra, RFC 5487, *Pre-Shared Key Cipher Suites for TLS with SHA-256/384 and AES Galois Counter Mode*, 2009, mục 2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5487)
- NIST CAVP, *GCM Test Vectors* (`gcmtestvectors.zip`) và *The Galois/Counter Mode (GCM) and GMAC Validation System (GCMVS)*, cập nhật 2016, mục 6.2.1, 6.2.2. [csrc.nist.gov](https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/mac/gcmvs.pdf)
- S. Gueron, M. E. Kounavis, *Intel Carry-Less Multiplication Instruction and its Usage for Computing the GCM Mode*, Intel, rev 2.02, 2014, các mục Bit Reflection Peculiarity of GCM, Avoiding Bit Reflecting, Aggregated Reduction Method. [intel.com](https://www.intel.com/content/dam/develop/external/us/en/documents/clmul-wp-rev-2-02-2014-04-20.pdf)
- Intel, *Intel 64 and IA-32 Architectures Software Developer's Manual*, bản 093, tháng 9/2026, tập 2B (lệnh PCLMULQDQ, bảng 4-14) và tập 1 (mục 12.13.4). [tập 2B](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf), [tập 1](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf)
- OpenSSL Project, *OpenSSL 3.0.2*, 2022, tag `openssl-3.0.2`: [crypto/modes/gcm128.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/gcm128.c) (chọn bản cài, bảng 4 bit, `CRYPTO_gcm128_setiv`, `CRYPTO_gcm128_aad`, kiểm độ dài bản rõ, `CRYPTO_gcm128_finish`), [crypto/modes/build.info](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/build.info), [include/crypto/modes.h](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/crypto/modes.h), [crypto/modes/asm/ghash-x86_64.pl](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/asm/ghash-x86_64.pl), [crypto/modes/asm/aesni-gcm-x86_64.pl](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/asm/aesni-gcm-x86_64.pl), [providers/implementations/ciphers/ciphercommon_gcm.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_gcm.c), [ciphercommon_gcm_hw.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_gcm_hw.c), [cipher_aes_gcm_hw.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_gcm_hw.c), [providers/implementations/include/prov/ciphercommon_gcm.h](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/include/prov/ciphercommon_gcm.h), [include/crypto/aes_platform.h](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/crypto/aes_platform.h), [crypto/cpuid.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/cpuid.c), [EVP_EncryptInit(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/EVP_EncryptInit.pod), [OPENSSL_ia32cap(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/OPENSSL_ia32cap.pod).
