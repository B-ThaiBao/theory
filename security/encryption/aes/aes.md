# AES (Advanced Encryption Standard)

> Không cần note tiền đề. Phép tính trên $\mathrm{GF}(2^8)$, nền của S-box và MixColumns, được giải thích ở mục 5.1. Mục 10 đo chu kỳ CPU theo cách ở [sha256.md](../../hash/sha/sha256/sha256.md) mục 9.1. Note này chỉ nói về AES trên một block 16 byte. Cách dùng nó để mã hóa dữ liệu dài, như chế độ CTR, nằm ở [aes-ctr.md](../aes-ctr/aes-ctr.md).
>
> Điều đáng ngạc nhiên nhất: một bản cài AES dùng bảng tra 4 KiB lộ 64 trong 128 bit khóa, chỉ qua việc dòng cache nào được đọc trong 2000 lần mã hóa. Lab ở mục 11 cho thấy điều đó, với kẻ tấn công đọc được cache của chính process mã hóa. Cũng đáng ngạc nhiên: bốn lỗi cài đặt ở mục 7.2 đều qua phép thử "mã hóa rồi giải mã lại" 10000 trên 10000 lần, dù bản mã (ciphertext) sai hết.
>
> Số đo lấy trên Ubuntu 22.04 (kernel 6.8), OpenSSL 3.0.2, g++ 11.4, Python 3.10, pdftotext 22.02 (poppler-utils) và CPU Intel Core Ultra 7 165H. CPU này là x86-64, có AES-NI (mục 10) và có hai loại lõi là P-core và E-core. Các chương trình dùng thư viện tự cài [code/aes.hpp](code/aes.hpp). Mọi chương trình lưu vào thư mục của note, cạnh `aes.md`, vì chúng include `code/aes.hpp` theo đường dẫn tương đối.

## 1. Ý chính cần nắm

> AES mã hóa từng block 16 byte. Block được xếp thành một ma trận trạng thái 4×4 byte theo cột, XOR với khóa vòng (round key) đầu tiên, rồi đi qua 10, 12 hay 14 vòng, tùy khóa dài 128, 192 hay 256 bit. Mỗi vòng có bốn phép. SubBytes thay từng byte qua một bảng 256 phần tử (S-box), và đây là phép phi tuyến duy nhất. ShiftRows xoay các hàng, MixColumns nhân từng cột với một ma trận cố định trên $\mathrm{GF}(2^8)$, AddRoundKey XOR khóa vòng vào. Vòng cuối bỏ MixColumns. Các khóa vòng sinh từ khóa bằng KeyExpansion. Cùng khóa và cùng block vào thì luôn ra cùng block, nên muốn mã hóa dữ liệu dài phải ghép AES với một chế độ hoạt động (mode of operation).

- **Là gì**: block cipher do NIST chuẩn hóa trong FIPS 197 năm 2001, cập nhật năm 2023 mà không đổi thuật toán. Đó là thuật toán Rijndael của Joan Daemen và Vincent Rijmen, giới hạn ở block 128 bit (mục 2). Tấn công biclique năm 2011 vào AES-128 đủ 10 vòng cần khoảng $2^{126.1}$ phép tính, so với $2^{128}$ của vét cạn (brute force), và chỉ là kết quả lý thuyết (mục 12).
- **Để làm gì**: mã hóa dữ liệu bằng khóa đối xứng. Mọi ứng dụng TLS 1.3 phải cài cipher suite `TLS_AES_128_GCM_SHA256`, trừ khi một application profile quy định khác ([RFC 8446 mục 9.1](https://www.rfc-editor.org/rfc/rfc8446#section-9.1)). Suite đó dùng AES-128 trong chế độ GCM (mục 13).
- **Vì sao cần hiểu cơ chế**: để tự cài và tự kiểm được AES. Lỗi cài đặt chỉ lộ ra khi so từng bước với FIPS 197 và bộ vector của NIST (mục 7, mục 9). Cơ chế cũng giải thích vì sao bản cài bằng bảng tra 4 KiB (T-table) lộ khóa qua cache (mục 11), và tốc độ của AES-NI (mục 10.2). Trên P-core của CPU đo, mã hóa 8 block độc lập, đan lệnh của chúng vào nhau, tốn 5.3 chu kỳ mỗi block. Mã hóa các block nối tiếp, block sau chờ block trước, tốn 34.2 chu kỳ mỗi block.

## 2. Block cipher

Block cipher là một họ hoán vị (permutation) có khóa. Với mỗi khóa $K$, hàm mã hóa $E_K$ biến một block $n$ bit thành một block $n$ bit, và hai block vào khác nhau luôn cho hai block ra khác nhau. Hàm giải mã $D_K$ là hàm ngược của $E_K$. AES có $n = 128$, tức block 16 byte, và khóa dài 128, 192 hay 256 bit ([FIPS 197 mục 1](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=9)):

$$
E_K : \{0,1\}^{128} \to \{0,1\}^{128}, \qquad D_K(E_K(P)) = P \quad \text{for every block } P
$$

$E_K$ là hàm tất định (deterministic): cùng khóa và cùng block vào thì luôn cho cùng block ra. Mã hóa dữ liệu dài bằng cách áp $E_K$ lên từng block 16 byte một cách riêng rẽ là chế độ ECB (Electronic Codebook). [SP 800-38A mục 6.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=16) nêu đúng hệ quả: dưới cùng một khóa, một block bản rõ (plaintext) luôn ra cùng một block bản mã. Lab dưới đây lấy khóa và block bản rõ đầu tiên của ví dụ ECB-AES128 ở [SP 800-38A phụ lục F.1.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=31), ghép block đó hai lần, rồi mã hóa bằng `openssl enc`:

<details>
<summary>Output</summary>

```bash
printf '6bc1bee22e409f96e93d7e117393172a6bc1bee22e409f96e93d7e117393172a' | xxd -r -p > two.bin
wc -c < two.bin
# -> 32
xxd -p -c 16 two.bin
# -> 6bc1bee22e409f96e93d7e117393172a
# -> 6bc1bee22e409f96e93d7e117393172a
openssl enc -aes-128-ecb -nopad -K 2b7e151628aed2a6abf7158809cf4f3c -in two.bin | xxd -p -c 16
# -> 3ad77bb40d7a3660a89ecaf32466ef97
# -> 3ad77bb40d7a3660a89ecaf32466ef97
```

</details>

Hai block bản mã giống hệt nhau, và đều bằng `3ad77bb4...` mà phụ lục F.1.1 ghi cho block đó. Người chỉ thấy bản mã vẫn biết hai block bản rõ bằng nhau. Cờ `-nopad` tắt padding, vì 32 byte đã đủ hai block. Các chế độ như CBC, CTR hay GCM tránh điều này bằng cách trộn vào mỗi block một giá trị khác nhau: CBC dùng block bản mã trước đó, CTR và GCM dùng một counter. [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 2 chạy lại lab này với CTR. Note này chỉ nói về $E_K$ và $D_K$ trên một block.

AES là thuật toán Rijndael, được NIST chọn ngày 2/10/2000 sau một cuộc thi công khai có 15 ứng viên ([Nechvatal và cộng sự 2001, mục 1](https://nvlpubs.nist.gov/nistpubs/jres/106/3/j63nec.pdf#page=5), [trang lưu trữ AES của NIST](https://csrc.nist.gov/projects/cryptographic-standards-and-guidelines/archived-crypto-projects/aes-development)). FIPS 197 ra ngày 26/11/2001. Bản cập nhật ngày 9/5/2023 không đổi gì về kỹ thuật, chỉ sửa cách trình bày ([FIPS 197 bản 2001, trang thông báo của NIST](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197.pdf#page=1)). Rijndael hỗ trợ thêm các cỡ block và cỡ khóa khác, nhưng FIPS 197 chỉ lấy block 128 bit ([FIPS 197 mục 1](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=9)). Note trích bản 2023, trừ các chỗ chỉ bản 2001 còn giữ, như các bảng giá trị sau từng bước ở mục 7.1.

## 3. Cấu trúc tổng thể

Ba biến thể của AES chỉ khác nhau ở độ dài khóa. Độ dài khóa quyết định số vòng $N_r$ và số khóa vòng. Bảng dưới lấy từ [FIPS 197 Table 3](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=19). Một word là 4 byte, $N_k$ là số word của khóa, và block luôn dài 4 word:

<div align="center">

| Biến thể | Khóa (bit) | $N_k$ (word) | $N_r$ (vòng) | Số khóa vòng | Số word khóa vòng |
|:---|---:|---:|---:|---:|---:|
| AES-128 | 128 | 4 | 10 | 11 | 44 |
| AES-192 | 192 | 6 | 12 | 13 | 52 |
| AES-256 | 256 | 8 | 14 | 15 | 60 |

</div>

Mỗi khóa vòng dài bằng một block, tức 4 word. Cần một khóa vòng trước vòng 1 và một khóa vòng cho mỗi vòng, nên có $N_r + 1$ khóa vòng và $4(N_r + 1)$ word ([FIPS 197 mục 5.2](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=25)). Phép mã hóa, `Cipher()` trong [FIPS 197 mục 5.1](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=20), viết gọn như sau. $s$ là trạng thái (mục 4), $w[i]$ là word thứ $i$ của các khóa vòng, và $r$ là số thứ tự vòng:

$$
\begin{aligned}
s &\leftarrow \mathrm{AddRoundKey}(\mathit{in},\ w[0 \ldots 3]) \\
s &\leftarrow \mathrm{AddRoundKey}(\mathrm{MixColumns}(\mathrm{ShiftRows}(\mathrm{SubBytes}(s))),\ w[4r \ldots 4r+3]), \quad r = 1, \ldots, N_r - 1 \\
\mathit{out} &\leftarrow \mathrm{AddRoundKey}(\mathrm{ShiftRows}(\mathrm{SubBytes}(s)),\ w[4N_r \ldots 4N_r+3])
\end{aligned}
$$

Hình dưới vẽ cấu trúc đó. Khóa đi qua KeyExpansion (mục 6) một lần để sinh mọi khóa vòng, rồi mỗi AddRoundKey dùng một khóa vòng:

<p align="center">
  <img src="images/aes_structure.svg" alt="Cấu trúc AES: bản rõ 16 byte XOR với khóa vòng 0, qua N_r - 1 vòng đầy đủ gồm SubBytes, ShiftRows, MixColumns và AddRoundKey, rồi qua vòng cuối không có MixColumns để ra bản mã. Bên phải, KeyExpansion biến khóa 16, 24 hay 32 byte thành N_r + 1 khóa vòng">
</p>

Vòng cuối không có MixColumns. Đề xuất Rijndael giải thích rằng bỏ nó để phép mã hóa và phép giải mã có cấu trúc giống nhau hơn, và việc bỏ không làm tăng hay giảm độ an toàn ([Daemen và Rijmen 1999, mục 3](https://csrc.nist.gov/csrc/media/projects/cryptographic-standards-and-guidelines/documents/aes-development/rijndael-ammended.pdf#page=10)). Mục 8 cho thấy cấu trúc giống nhau đó: phép giải mã tương đương (equivalent inverse cipher) chạy các bước theo đúng thứ tự của phép mã hóa. Hàm `encrypt()` trong [code/aes.hpp](code/aes.hpp#L166-L187) viết theo đúng công thức trên, và gọi callback `on_step` sau mỗi bước để các lab đọc trạng thái.

## 4. Trạng thái

AES làm việc trên trạng thái (state), một ma trận 4×4 byte. 16 byte vào được xếp theo cột: byte 0 tới 3 thành cột 0, byte 4 tới 7 thành cột 1, và cứ thế. Khi xong, trạng thái được đọc ra theo đúng thứ tự đó ([FIPS 197 mục 3.4](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=14)):

$$
s_{r,c} = \mathit{in}_{r+4c}, \qquad \mathit{out}_{r+4c} = s_{r,c}, \qquad 0 \le r < 4,\ 0 \le c < 4
$$

$r$ là số hàng và $c$ là số cột. Bảng dưới xếp block vào `3243f6a8 885a308d 313198a2 e0370734` của ví dụ ở [FIPS 197 phụ lục B](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=42). Mỗi ô ghi chỉ số byte trong block rồi tới giá trị của byte đó. Lab ở mục 5.6 in lại đúng ma trận này:

<div align="center">

| Hàng | Cột 0 | Cột 1 | Cột 2 | Cột 3 |
|:---|:---|:---|:---|:---|
| $r = 0$ | `in[0]` = `32` | `in[4]` = `88` | `in[8]` = `31` | `in[12]` = `e0` |
| $r = 1$ | `in[1]` = `43` | `in[5]` = `5a` | `in[9]` = `31` | `in[13]` = `37` |
| $r = 2$ | `in[2]` = `f6` | `in[6]` = `30` | `in[10]` = `98` | `in[14]` = `07` |
| $r = 3$ | `in[3]` = `a8` | `in[7]` = `8d` | `in[11]` = `a2` | `in[15]` = `34` |

</div>

Mỗi cột ứng với một word, đọc từ hàng 0 xuống hàng 3. Cột 0 ở trên là word `3243f6a8`. Khóa vòng cũng gồm 4 word, và AddRoundKey XOR word thứ $c$ của khóa vòng vào cột $c$ (mục 5.5). Nhờ vậy byte thứ $i$ của khóa vòng gặp đúng byte thứ $i$ của trạng thái.

[code/aes.hpp](code/aes.hpp#L11-L12) giữ trạng thái ngay trong 16 byte của block theo thứ tự này: byte ở hàng $r$, cột $c$ nằm ở chỉ số $r + 4c$. Vì vậy chuỗi hex của trạng thái mà thư viện in ra có cùng thứ tự với các dòng FIPS 197 in ở phụ lục C (mục 7.1). Bản cài nào xếp trạng thái theo hàng thì trace lệch ngay từ dòng đầu tiên (mục 7.2).

## 5. Bốn phép của một vòng

Một vòng đầy đủ gồm SubBytes, ShiftRows, MixColumns và AddRoundKey, theo thứ tự đó. Hình dưới vẽ vòng 1 của ví dụ ở FIPS 197 phụ lục B với byte thật, mỗi ma trận là trạng thái sau một phép. Cột 0 được tô màu để theo dõi ví dụ của mục 5.4 và 5.5:

<p align="center">
  <img src="images/aes_round.svg" alt="Vòng 1 của ví dụ FIPS 197 phụ lục B: trạng thái đầu vòng qua SubBytes, ShiftRows, MixColumns, rồi XOR với khóa vòng 1 để thành trạng thái đầu vòng 2; cột 0 đi từ d4 bf 5d 30 sau ShiftRows thành 04 66 81 e5 sau MixColumns, rồi a4 9c 7f f2 sau AddRoundKey">
</p>

Mục 5.1 nói về phép tính trên byte mà SubBytes và MixColumns dùng. Các mục 5.2 tới 5.5 nói từng phép. Mục 5.6 chạy cả vòng trên ví dụ của hình, và mục 5.7 đo xem một thay đổi nhỏ lan ra cả block sau bao nhiêu vòng.

### 5.1. Phép tính trên byte

AES coi mỗi byte $b = b_7 b_6 \ldots b_0$ là một đa thức bậc nhỏ hơn 8 với hệ số 0 hoặc 1 ([FIPS 197 mục 4](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=16)):

$$
b_7 x^7 + b_6 x^6 + b_5 x^5 + b_4 x^4 + b_3 x^3 + b_2 x^2 + b_1 x + b_0
$$

Byte `57`, tức `01010111`, là $x^6 + x^4 + x^2 + x + 1$. FIPS 197 viết byte trong ngoặc nhọn, như {57}. Cộng hai đa thức là cộng từng hệ số modulo 2, tức XOR hai byte. Tích của hai đa thức có thể tới bậc 14, nên phép nhân, ký hiệu $\bullet$, lấy tích modulo một đa thức bậc 8 không phân tích được (irreducible) ([FIPS 197 mục 4.2](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=16)):

$$
m(x) = x^8 + x^4 + x^3 + x + 1
$$

Viết thành 9 bit, $m(x)$ là `11b`. Nhân với $x$, tức với {02}, là dịch trái một bit. Nếu bit 7 ban đầu bằng 1 thì tích có số hạng $x^8$, và trừ đi $m(x)$ nghĩa là XOR thêm `1b` vào 8 bit thấp. Phép này tên là xtime ([FIPS 197 mục 4.2, công thức 4.5](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=17)):

$$
\mathrm{xtime}(b) =
\begin{cases}
\{b_6 b_5 b_4 b_3 b_2 b_1 b_0 0\} & \text{if } b_7 = 0 \\
\{b_6 b_5 b_4 b_3 b_2 b_1 b_0 0\} \oplus \{00011011\} & \text{if } b_7 = 1
\end{cases}
$$

Nhân với một byte bất kỳ thì tách byte đó thành tổng các lũy thừa của $x$. Ví dụ của FIPS 197 (công thức 4.6 và 4.7): xtime lặp từ {57} cho {ae}, {47}, {8e}, {07}, tức {57} nhân với {02}, {04}, {08}, {10}. Vì {13} = {01} ⊕ {02} ⊕ {10}, nên {57} • {13} = {57} ⊕ {ae} ⊕ {07} = {fe}. Hàm `mul()` trong [code/aes.hpp](code/aes.hpp#L247-L255) làm đúng như vậy: duyệt từng bit của số nhân, và nhân đôi số bị nhân bằng xtime sau mỗi bit.

Mọi byte khác {00} có nghịch đảo nhân (multiplicative inverse) $b^{-1}$, tức byte duy nhất có $b \bullet b^{-1} = \{01\}$. FIPS 197 cho công thức $b^{-1} = b^{254}$ ([mục 4.4](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=18)). Lý do: 255 byte khác {00} tạo thành một nhóm với phép nhân. Trong một nhóm hữu hạn có $N$ phần tử, mọi phần tử $g$ đều có $g^N$ bằng phần tử đơn vị (hệ quả của định lý Lagrange). Ở đây $N = 255$ và phần tử đơn vị là {01}, nên $b^{255} = \{01\}$, tức $b \bullet b^{254} = \{01\}$. Mục 5.2 dùng nghịch đảo này để dựng S-box. Lab ở đó tính lại mọi ví dụ của mục này, và dựng cả S-box bằng $b^{254}$ mà vẫn trùng bảng của FIPS.

### 5.2. SubBytes

SubBytes thay từng byte $b$ của trạng thái bằng $S(b)$, với $S$ là S-box. $S$ gồm hai bước ([FIPS 197 mục 5.1.1](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=21)):

1. Lấy nghịch đảo nhân $\tilde{b} = b^{-1}$. Riêng {00} được giữ nguyên là {00}.
2. Áp phép biến đổi affine lên các bit của $\tilde{b}$, với hằng số $c$ = {63} = `01100011` và chỉ số bit lấy modulo 8:

$$
b'_i = \tilde{b}_i \oplus \tilde{b}_{(i+4) \bmod 8} \oplus \tilde{b}_{(i+5) \bmod 8} \oplus \tilde{b}_{(i+6) \bmod 8} \oplus \tilde{b}_{(i+7) \bmod 8} \oplus c_i, \qquad 0 \le i < 8
$$

Kết quả cho cả 256 byte được in sẵn thành bảng 16×16 ([FIPS 197 Table 4](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=22)). Ví dụ của FIPS: $S$({53}) = {ed}, ô ở hàng 5, cột 3. InvSubBytes dùng bảng ngược, [Table 6](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=31). Bản cài thường chép sẵn bảng, như `aes::sbox` và `aes::inv_sbox` trong [code/aes.hpp](code/aes.hpp#L63-L100).

Chương trình dưới đây kiểm các ví dụ của mục 5.1, tính $S$({53}) từng bit, rồi dựng lại cả S-box từ định nghĩa mà không đọc `aes::sbox`. Nó đọc Table 4 và Table 6 từ file text của FIPS 197 để so. Cuối cùng nó đo ba tính chất của S-box, và đo lại trên hai biến thể chỉ giữ một trong hai bước, để thấy mỗi bước đóng góp gì:

- **Điểm bất động** (fixed point) là byte $a$ có $S(a) = a$. **Điểm bất động đối** (opposite fixed point) là byte $a$ có $S(a) = a \oplus \{ff\}$.
- **Bảng phân bố hiệu** (difference distribution table, DDT): $\mathrm{DDT}[a][b]$ là số byte $x$ có $S(x) \oplus S(x \oplus a) = b$, với $a \ne 0$. Chia cho 256 là xác suất để một hiệu $a$ ở đầu vào thành hiệu $b$ ở đầu ra. Thám mã vi sai (differential cryptanalysis) dựa vào các xác suất này.
- **Bảng xấp xỉ tuyến tính** (linear approximation table, LAT): $\mathrm{LAT}[a][b]$ là số byte $x$ có parity của $a \wedge x$ bằng parity của $b \wedge S(x)$, trừ đi 128, với $a, b \ne 0$. Giá trị $2\,\mathrm{LAT}[a][b]/256$ là độ tương quan (correlation) giữa hai tổ hợp bit đó. Thám mã tuyến tính (linear cryptanalysis) dựa vào các độ tương quan này.

<details>
<summary>Code</summary>

```cpp
// GF(2^8) arithmetic of FIPS 197 step by step, the S-box rebuilt from its
// definition and checked against the FIPS 197 tables, and the differential and
// linear properties of the S-box and of its two halves. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra sbox.cpp -o sbox && ./sbox NIST.FIPS.197-upd1.txt
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "code/aes.hpp"

using table = std::array<std::uint8_t, 256>;

static int bit(unsigned v, int i) { return (v >> i) & 1; }

// Carry-less product of two polynomials over GF(2), no reduction.
static unsigned clmul(unsigned a, unsigned b) {
    unsigned p = 0;
    for (int i = 0; i < 8; ++i)
        if (bit(b, i))
            p ^= a << i;
    return p;
}

// a^e, 0 < e < 256, by left-to-right square-and-multiply. trace gets the
// exponent and the value after each bit of e, from the top set bit down.
static std::uint8_t power(std::uint8_t a, unsigned e, std::string* trace) {
    int i = 7;
    while (!bit(e, i))
        --i;
    std::uint8_t r = a;
    for (unsigned k = 1;; --i) {
        if (trace)
            *trace += " ^" + std::to_string(k) + "={" + aes::to_hex(&r, 1) + "}";
        if (i == 0)
            return r;
        r = aes::mul(r, r);
        k *= 2;
        if (bit(e, i - 1)) {
            r = aes::mul(r, a);
            ++k;
        }
    }
}

static std::uint8_t inverse(std::uint8_t b) { return power(b, 254, nullptr); }

// b'_i = b_i ^ b_(i+4) ^ b_(i+5) ^ b_(i+6) ^ b_(i+7) ^ c_i, indices mod 8.
static std::uint8_t affine(std::uint8_t b, std::uint8_t c) {
    std::uint8_t out = 0;
    for (int i = 0; i < 8; ++i)
        out |= (bit(b, i) ^ bit(b, (i + 4) % 8) ^ bit(b, (i + 5) % 8) ^ bit(b, (i + 6) % 8) ^
                bit(b, (i + 7) % 8) ^ bit(c, i)) << i;
    return out;
}

// The 16 rows "<x> <16 hex bytes>" after the line holding caption. pdftotext
// puts the axis label "x" in front of one of the rows.
static table read_table(const char* path, const std::string& caption) {
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line) && line.find(caption) == std::string::npos) {
    }
    table t{};
    int row = 0;
    while (row < 16 && std::getline(in, line)) {
        std::istringstream ss(line);
        std::vector<std::string> w;
        for (std::string s; ss >> s;)
            w.push_back(s);
        if (!w.empty() && w[0] == "x")
            w.erase(w.begin());
        if (w.size() != 17 || w[0] != std::string(1, "0123456789abcdef"[row]))
            continue;
        for (int col = 0; col < 16; ++col)
            t[16 * row + col] = static_cast<std::uint8_t>(std::stoul(w[col + 1], nullptr, 16));
        ++row;
    }
    if (row != 16)
        throw std::runtime_error("table not found: " + caption);
    return t;
}

static int equal(const table& a, const table& b) {
    int n = 0;
    for (int x = 0; x < 256; ++x)
        n += a[x] == b[x];
    return n;
}

// num/256 as a power of 2.
static int log2_over_256(int num) { return static_cast<int>(std::log2(num / 256.0)); }

static void properties(const char* name, const table& s) {
    std::string fixed, opposite;
    char buf[8];
    for (int x = 0; x < 256; ++x) {
        std::snprintf(buf, sizeof buf, " {%02x}", x);
        if (s[x] == x)
            fixed += buf;
        if (s[x] == (x ^ 0xff))
            opposite += buf;
    }
    std::printf("%s: fixed points:%s; opposite fixed points:%s\n", name,
                fixed.empty() ? " none" : fixed.c_str(), opposite.empty() ? " none" : opposite.c_str());

    int ddt_max = 0;
    std::map<int, int> first;
    bool same = true;
    for (int a = 1; a < 256; ++a) {
        std::array<int, 256> row{};
        for (int x = 0; x < 256; ++x)
            ++row[s[x] ^ s[x ^ a]];
        std::map<int, int> count;
        for (int v : row) {
            ++count[v];
            ddt_max = std::max(ddt_max, v);
        }
        if (a == 1)
            first = count;
        same = same && count == first;
    }
    std::string profile;
    for (const auto& [value, n] : first)
        profile += " " + std::to_string(n) + " x " + std::to_string(value) + ",";
    profile.pop_back();
    std::printf("  DDT max %d, probability %d/256 = 2^%d; %s:%s\n", ddt_max, ddt_max, log2_over_256(ddt_max),
                same ? "every row a != 0" : "row a = 1 (rows differ)", profile.c_str());

    int lat_max = 0;
    for (int a = 1; a < 256; ++a)
        for (int b = 1; b < 256; ++b) {
            int n = 0;
            for (int x = 0; x < 256; ++x)
                n += __builtin_parity(a & x) == __builtin_parity(b & s[x]);
            lat_max = std::max(lat_max, std::abs(n - 128));
        }
    std::printf("  max |LAT| %d, max |correlation| 2*%d/256 = 2^%d\n", lat_max, lat_max,
                log2_over_256(2 * lat_max));
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s NIST.FIPS.197-upd1.txt\n", argv[0]);
        return 1;
    }

    std::uint8_t p[5] = {0x57};
    for (int k = 1; k < 5; ++k)
        p[k] = aes::xtime(p[k - 1]);
    std::printf("xtime: {57}*{02} = {%02x}, {57}*{04} = {%02x}, {57}*{08} = {%02x}, {57}*{10} = {%02x}\n",
                p[1], p[2], p[3], p[4]);
    std::printf("{57}*{13} = {57} ^ {%02x} ^ {%02x} = {%02x}\n", p[1], p[4], p[0] ^ p[1] ^ p[4]);

    unsigned r = clmul(0x57, 0x83);
    std::string poly;
    for (int i = 15; i >= 0; --i)
        if (bit(r, i))
            poly += i == 0 ? "+1" : "+x^" + std::to_string(i);
    std::printf("{57}*{83} carry-less = {%04x} = %s\n", r, poly.c_str() + 1);
    std::printf("reduce mod {11b}:");
    for (int i = 15; i >= 8; --i)
        if (bit(r, i)) {
            r ^= 0x11bu << (i - 8);
            std::printf(" ^ {11b}<<%d -> {%04x}", i - 8, r);
        }
    std::printf("; aes::mul(0x57, 0x83) = {%02x}\n", aes::mul(0x57, 0x83));

    std::string trace;
    const std::uint8_t inv = power(0x53, 254, &trace);
    std::printf("{53}^254 by square-and-multiply:%s\n", trace.c_str());
    std::printf("{53}^-1 = {%02x}; {53}*{%02x} = {%02x}\n", inv, inv, aes::mul(0x53, inv));

    for (int i = 0; i < 8; ++i) {
        const int j[5] = {i, (i + 4) % 8, (i + 5) % 8, (i + 6) % 8, (i + 7) % 8};
        std::printf("b'%d = b%d^b%d^b%d^b%d^b%d^c%d = %d^%d^%d^%d^%d^%d = %d\n", i, j[0], j[1], j[2], j[3],
                    j[4], i, bit(inv, j[0]), bit(inv, j[1]), bit(inv, j[2]), bit(inv, j[3]), bit(inv, j[4]),
                    bit(0x63, i), bit(affine(inv, 0x63), i));
    }
    std::printf("A({%02x}) ^ {63} = {%02x}; aes::sbox[0x53] = {%02x}\n", inv, affine(inv, 0x63),
                aes::sbox[0x53]);

    table built, built_inv, inv_only, affine_only;
    for (int x = 0; x < 256; ++x) {
        inv_only[x] = x == 0 ? 0 : inverse(x);
        built[x] = affine(inv_only[x], 0x63);
        built_inv[built[x]] = x;
        affine_only[x] = affine(x, 0x63);
    }
    const table fips = read_table(argv[1], "Table 4. SB");
    const table fips_inv = read_table(argv[1], "Table 6. I NV SB");
    std::printf("S-box from definition vs FIPS 197 Table 4: %d of 256 equal\n", equal(built, fips));
    std::printf("S-box from definition vs aes::sbox: %d of 256 equal\n", equal(built, aes::sbox));
    std::printf("inverse of that S-box vs FIPS 197 Table 6: %d of 256 equal\n", equal(built_inv, fips_inv));
    std::printf("inverse of that S-box vs aes::inv_sbox: %d of 256 equal\n", equal(built_inv, aes::inv_sbox));
    int round_trip = 0;
    for (int x = 0; x < 256; ++x)
        round_trip += aes::inv_sbox[aes::sbox[x]] == x;
    std::printf("aes::inv_sbox[aes::sbox[x]] == x: %d of 256\n", round_trip);

    properties("AES S-box", built);
    properties("inverse only, x -> x^-1", inv_only);
    properties("affine only, x -> A(x) ^ {63}", affine_only);
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf
pdftotext -layout NIST.FIPS.197-upd1.pdf
g++ -std=c++17 -O2 -Wall -Wextra sbox.cpp -o sbox && ./sbox NIST.FIPS.197-upd1.txt
# -> xtime: {57}*{02} = {ae}, {57}*{04} = {47}, {57}*{08} = {8e}, {57}*{10} = {07}
# -> {57}*{13} = {57} ^ {ae} ^ {07} = {fe}
# -> {57}*{83} carry-less = {2b79} = x^13+x^11+x^9+x^8+x^6+x^5+x^4+x^3+1
# -> reduce mod {11b}: ^ {11b}<<5 -> {0819} ^ {11b}<<3 -> {00c1}; aes::mul(0x57, 0x83) = {c1}
# -> {53}^254 by square-and-multiply: ^1={53} ^3={c3} ^7={9e} ^15={4a} ^31={8b} ^63={42} ^127={8c} ^254={ca}
# -> {53}^-1 = {ca}; {53}*{ca} = {01}
# -> b'0 = b0^b4^b5^b6^b7^c0 = 0^0^0^1^1^1 = 1
# -> b'1 = b1^b5^b6^b7^b0^c1 = 1^0^1^1^0^1 = 0
# -> b'2 = b2^b6^b7^b0^b1^c2 = 0^1^1^0^1^0 = 1
# -> b'3 = b3^b7^b0^b1^b2^c3 = 1^1^0^1^0^0 = 1
# -> b'4 = b4^b0^b1^b2^b3^c4 = 0^0^1^0^1^0 = 0
# -> b'5 = b5^b1^b2^b3^b4^c5 = 0^1^0^1^0^1 = 1
# -> b'6 = b6^b2^b3^b4^b5^c6 = 1^0^1^0^0^1 = 1
# -> b'7 = b7^b3^b4^b5^b6^c7 = 1^1^0^0^1^0 = 1
# -> A({ca}) ^ {63} = {ed}; aes::sbox[0x53] = {ed}
# -> S-box from definition vs FIPS 197 Table 4: 256 of 256 equal
# -> S-box from definition vs aes::sbox: 256 of 256 equal
# -> inverse of that S-box vs FIPS 197 Table 6: 256 of 256 equal
# -> inverse of that S-box vs aes::inv_sbox: 256 of 256 equal
# -> aes::inv_sbox[aes::sbox[x]] == x: 256 of 256
# -> AES S-box: fixed points: none; opposite fixed points: none
# ->   DDT max 4, probability 4/256 = 2^-6; every row a != 0: 129 x 0, 126 x 2, 1 x 4
# ->   max |LAT| 16, max |correlation| 2*16/256 = 2^-3
# -> inverse only, x -> x^-1: fixed points: {00} {01}; opposite fixed points: {7e} {81}
# ->   DDT max 4, probability 4/256 = 2^-6; every row a != 0: 129 x 0, 126 x 2, 1 x 4
# ->   max |LAT| 16, max |correlation| 2*16/256 = 2^-3
# -> affine only, x -> A(x) ^ {63}: fixed points: none; opposite fixed points: none
# ->   DDT max 256, probability 256/256 = 2^0; every row a != 0: 255 x 0, 1 x 256
# ->   max |LAT| 128, max |correlation| 2*128/256 = 2^0
```

</details>

- **Dòng 1-2** là chuỗi xtime và ví dụ {57} • {13} = {fe} của FIPS 197, công thức 4.6 và 4.7.
- **Dòng 3-4** là ví dụ {57} • {83} = {c1} của [FIPS 197 bản 2001, mục 4.2](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197.pdf#page=16). Nhân như hai đa thức mà chưa rút gọn được {2b79}, có bậc 13. Rút gọn là XOR {11b} đã dịch trái để xóa dần bit cao: dịch 5 bit xóa bit 13, dịch 3 bit xóa bit 11, còn lại {c1}. `aes::mul` ra cùng kết quả bằng xtime.
- **Dòng 5-6**: 254 viết nhị phân là `11111110`. Square-and-multiply duyệt từ bit cao: mỗi bước bình phương, rồi nhân thêm {53} nếu bit đó là 1, nên số mũ đi qua 1, 3, 7, ..., 127, 254. Kết quả {ca} thỏa {53} • {ca} = {01}.
- **Dòng 7-15**: phép affine trên {ca} = `11001010` cho các bit $b'_7 \ldots b'_0$ = `11101101`, tức {ed}, trùng ví dụ của FIPS và trùng `aes::sbox[0x53]`.
- **Dòng 16-20**: cả 256 giá trị dựng từ định nghĩa trùng Table 4, và bảng ngược trùng Table 6. Bảng chép sẵn trong thư viện cũng trùng cả hai.
- **Dòng 21-23** là các tính chất mà [đề xuất Rijndael, mục 7.2](https://csrc.nist.gov/csrc/media/projects/cryptographic-standards-and-guidelines/documents/aes-development/rijndael-ammended.pdf#page=28) đặt ra cho S-box. Không có điểm bất động hay điểm bất động đối. Phần tử lớn nhất của DDT là 4, nên một hiệu ở đầu vào thành một hiệu cho trước ở đầu ra với xác suất tối đa $4/256 = 2^{-6}$. `129 x 0, 126 x 2, 1 x 4` nghĩa là mỗi hàng $a \ne 0$ có 129 phần tử bằng 0, 126 phần tử bằng 2 và một phần tử bằng 4. Vậy mỗi hiệu đầu vào chỉ cho 126 + 1 = 127 hiệu đầu ra: 126 hiệu với xác suất $2/256$ và một hiệu với xác suất $4/256$. Độ tương quan lớn nhất là $2^{-3}$.
- **Dòng 24-26**: chỉ lấy nghịch đảo thì DDT và LAT vẫn như S-box thật, nên tính phi tuyến đến hoàn toàn từ phép nghịch đảo. Nhưng {00} và {01} là điểm bất động, vì {01} là nghịch đảo của chính nó. {7e} và {81} là điểm bất động đối, vì {7e}$^{-1}$ = {81} = {7e} ⊕ {ff}.
- **Dòng 27-29**: chỉ lấy phép affine thì $S$ là hàm affine, nên $S(x) \oplus S(x \oplus a)$ luôn bằng cùng một byte với mọi $x$. Mỗi hàng của DDT có một phần tử 256: hiệu đi qua với xác suất 1, và S-box không còn tác dụng gì.

Đề xuất Rijndael nêu hai lý do cho bước affine ([mục 7.2](https://csrc.nist.gov/csrc/media/projects/cryptographic-standards-and-guidelines/documents/aes-development/rijndael-ammended.pdf#page=28)). Phép nghịch đảo đứng một mình có biểu diễn đại số quá đơn giản, mở đường cho tấn công nội suy (interpolation attack), nên được ghép thêm một phép affine khả nghịch. Hằng số {63} được chọn để S-box không có điểm bất động và điểm bất động đối, đúng như dòng 21 và dòng 24 cho thấy.

### 5.3. ShiftRows

ShiftRows xoay hàng $r$ sang trái $r$ byte, còn hàng 0 giữ nguyên ([FIPS 197 mục 5.1.2](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=22)):

$$
s'_{r,c} = s_{r,(c+r) \bmod 4}, \qquad 0 \le r < 4,\ 0 \le c < 4
$$

Ở vòng 1 của phụ lục B, hàng 1 sau SubBytes là `27 bf b4 41` và sau ShiftRows là `bf b4 41 27` (lab ở mục 5.6). InvShiftRows xoay sang phải ([FIPS 197 mục 5.3.1](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=30)). Xoay 2 byte sang trái hay sang phải cho cùng kết quả, nên lỗi xoay ngược chiều không làm sai hàng 2 (mục 7.2).

ShiftRows đưa bốn byte của một cột sang bốn cột khác nhau. Nhờ vậy MixColumns ở vòng sau trộn những byte vốn thuộc bốn cột khác nhau. Ba phép còn lại đều làm việc trên từng byte hay từng cột. Không có ShiftRows, mỗi cột sẽ đi qua mọi vòng mà không bao giờ gặp cột khác, và AES chỉ còn là bốn phép mã hóa 32 bit riêng rẽ.

### 5.4. MixColumns

MixColumns nhân mỗi cột, coi như vector 4 byte, với một ma trận cố định. Phép cộng là XOR, phép nhân là phép $\bullet$ ở mục 5.1 ([FIPS 197 mục 5.1.3](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=23)):

$$
\begin{bmatrix} s'_{0,c} \\ s'_{1,c} \\ s'_{2,c} \\ s'_{3,c} \end{bmatrix} =
\begin{bmatrix} 02 & 03 & 01 & 01 \\ 01 & 02 & 03 & 01 \\ 01 & 01 & 02 & 03 \\ 03 & 01 & 01 & 02 \end{bmatrix}
\begin{bmatrix} s_{0,c} \\ s_{1,c} \\ s_{2,c} \\ s_{3,c} \end{bmatrix}
$$

Mỗi hàng của ma trận là hàng trên xoay phải một ô. Nhân với {01} là giữ nguyên, với {02} là một lần xtime, với {03} là xtime rồi XOR với chính byte đó. Vì vậy MixColumns chỉ cần XOR và xtime. Ví dụ, cột 0 sau ShiftRows ở vòng 1 của phụ lục B là `d4 bf 5d 30`, và byte đầu của cột kết quả là:

$$
\{02\} \bullet \texttt{d4} \oplus \{03\} \bullet \texttt{bf} \oplus \texttt{5d} \oplus \texttt{30} = \texttt{b3} \oplus \texttt{da} \oplus \texttt{5d} \oplus \texttt{30} = \texttt{04}
$$

Lab ở mục 5.6 tính đủ bốn byte của cột này. InvMixColumns dùng ma trận ngược, hàng đầu là `0e 0b 0d 09` ([FIPS 197 mục 5.3.3](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=32)). Nhân với {0e} = {08} ⊕ {04} ⊕ {02} cần ba lần xtime, còn nhân với {02} hay {03} chỉ cần một lần.

Các hệ số của ma trận được chọn để MixColumns có branch number bằng 5 ([Daemen và Rijmen 1999, mục 7.3.1](https://csrc.nist.gov/csrc/media/projects/cryptographic-standards-and-guidelines/documents/aes-development/rijndael-ammended.pdf#page=29)). Nghĩa là với mọi cột vào khác 0, số byte khác 0 của cột vào cộng số byte khác 0 của cột ra luôn ít nhất là 5. MixColumns tuyến tính theo XOR, nên tính chất này áp dụng cho hiệu giữa hai trạng thái. Hai trạng thái khác nhau ở một byte thì sau MixColumns khác nhau ở cả 4 byte của cột đó. Lab ở mục 5.7 kiểm branch number bằng cách thử mọi cột.

### 5.5. AddRoundKey

AddRoundKey XOR word $w[4r + c]$ của khóa vòng $r$ vào cột $c$ ([FIPS 197 mục 5.1.4](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=24)). Đây là phép duy nhất dùng khóa. XOR là phép ngược của chính nó, nên chiều giải mã dùng lại đúng phép này. Ở vòng 1 của phụ lục B, cột 0 sau MixColumns là `046681e5` và word $w[4]$ là `a0fafe17`. XOR của hai word là `a49c7ff2`, cột 0 của trạng thái đầu vòng 2.

### 5.6. Một vòng đầy đủ

Chương trình dưới đây chạy ví dụ ở FIPS 197 phụ lục B: khóa `2b7e1516 28aed2a6 abf71588 09cf4f3c` và block vào `3243f6a8 885a308d 313198a2 e0370734`. Nó in block vào dưới dạng trạng thái, rồi in vòng 1 như hình ở phụ lục B: sáu ma trận nằm cạnh nhau, mỗi dòng là một hàng của cả sáu. Sau đó nó tính từng số hạng của MixColumns trên cột 0, và AddRoundKey trên cột đó.

<details>
<summary>Code</summary>

```cpp
// Round 1 of the FIPS 197 Appendix B example: the state layout, the four
// steps of the round, MixColumns of column 0 term by term, and AddRoundKey
// of column 0. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra round1.cpp -o round1 && ./round1
#include "code/aes.hpp"

#include <cstdio>
#include <map>
#include <string>

int main() {
    const auto key = aes::from_hex("2b7e151628aed2a6abf7158809cf4f3c");
    const auto in = aes::from_hex("3243f6a8885a308d313198a2e0370734");
    aes a(key.data(), key.size());

    std::map<std::string, aes::block> r1;  // round 1 steps, plus "next" = start of round 2
    a.on_step = [&](int round, const char* name, const aes::block& s) {
        if (round == 1)
            r1[name] = s;
        if (round == 2 && std::string(name) == "start")
            r1["next"] = s;
    };
    const aes::block out = a.encrypt(aes::load(in.data()));

    std::printf("input  %s\n", aes::to_hex(in.data(), in.size()).c_str());
    std::printf("state s[r][c] = in[r + 4c]:\n");
    for (int r = 0; r < 4; ++r)
        std::printf("  r=%d  %02x %02x %02x %02x\n", r, in[r], in[r + 4], in[r + 8], in[r + 12]);

    const char* cols[] = {"start", "s_box", "s_row", "m_col", "k_sch", "next"};
    std::printf("round 1  start       | s_box       | s_row       | m_col       | k_sch       | start r2\n");
    for (int r = 0; r < 4; ++r) {
        std::printf("  r=%d   ", r);
        for (int i = 0; i < 6; ++i) {
            const aes::block& s = r1[cols[i]];
            std::printf("%s%02x %02x %02x %02x", i ? " | " : " ", s[r], s[r + 4], s[r + 8], s[r + 12]);
        }
        std::printf("\n");
    }
    std::printf("output %s\n", aes::to_hex(out).c_str());

    const aes::block& sr = r1["s_row"];
    const std::uint8_t row0[4] = {0x02, 0x03, 0x01, 0x01};
    std::printf("MixColumns, column 0 = %02x %02x %02x %02x:\n", sr[0], sr[1], sr[2], sr[3]);
    for (int r = 0; r < 4; ++r) {
        std::uint8_t sum = 0;
        std::printf("  r=%d ", r);
        for (int j = 0; j < 4; ++j) {
            const std::uint8_t m = row0[(j - r + 4) % 4];
            const std::uint8_t p = aes::mul(m, sr[j]);
            sum ^= p;
            std::printf("%s{%02x}*%02x = %02x", j ? " ^ " : " ", m, sr[j], p);
        }
        std::printf("  ->  %02x\n", sum);
    }

    const aes::block& mc = r1["m_col"];
    const aes::block& nx = r1["next"];
    std::printf("AddRoundKey, column 0: %02x%02x%02x%02x ^ w[4] %08x = %02x%02x%02x%02x\n",
                mc[0], mc[1], mc[2], mc[3], a.w()[4], nx[0], nx[1], nx[2], nx[3]);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra round1.cpp -o round1 && ./round1
# -> input  3243f6a8885a308d313198a2e0370734
# -> state s[r][c] = in[r + 4c]:
# ->   r=0  32 88 31 e0
# ->   r=1  43 5a 31 37
# ->   r=2  f6 30 98 07
# ->   r=3  a8 8d a2 34
# -> round 1  start       | s_box       | s_row       | m_col       | k_sch       | start r2
# ->   r=0    19 a0 9a e9 | d4 e0 b8 1e | d4 e0 b8 1e | 04 e0 48 28 | a0 88 23 2a | a4 68 6b 02
# ->   r=1    3d f4 c6 f8 | 27 bf b4 41 | bf b4 41 27 | 66 cb f8 06 | fa 54 a3 6c | 9c 9f 5b 6a
# ->   r=2    e3 e2 8d 48 | 11 98 5d 52 | 5d 52 11 98 | 81 19 d3 26 | fe 2c 39 76 | 7f 35 ea 50
# ->   r=3    be 2b 2a 08 | ae f1 e5 30 | 30 ae f1 e5 | e5 9a 7a 4c | 17 b1 39 05 | f2 2b 43 49
# -> output 3925841d02dc09fbdc118597196a0b32
# -> MixColumns, column 0 = d4 bf 5d 30:
# ->   r=0  {02}*d4 = b3 ^ {03}*bf = da ^ {01}*5d = 5d ^ {01}*30 = 30  ->  04
# ->   r=1  {01}*d4 = d4 ^ {02}*bf = 65 ^ {03}*5d = e7 ^ {01}*30 = 30  ->  66
# ->   r=2  {01}*d4 = d4 ^ {01}*bf = bf ^ {02}*5d = ba ^ {03}*30 = 50  ->  81
# ->   r=3  {03}*d4 = 67 ^ {01}*bf = bf ^ {01}*5d = 5d ^ {02}*30 = 60  ->  e5
# -> AddRoundKey, column 0: 046681e5 ^ w[4] a0fafe17 = a49c7ff2
```

</details>

- **Trạng thái của block vào** trùng bảng ở mục 4: hàng 0 là `32 88 31 e0`.
- **Ma trận `start`** là block vào XOR khóa vòng 0, tức chính khóa: byte đầu là `32` ⊕ `2b` = `19`. Ma trận `s_box` thay từng byte qua S-box, như $S$(`19`) = `d4`. Ma trận `s_row` giữ hàng 0, xoay hàng 1, 2, 3 sang trái 1, 2, 3 byte.
- **Ma trận `m_col`** có cột 0 là `04 66 81 e5`. Bốn dòng `MixColumns` bên dưới tính từng byte của cột đó, mỗi dòng ứng với một hàng của ma trận ở mục 5.4. Ví dụ ở hàng 1, {02} • `bf` = `65`: dịch `bf` sang trái một bit được `17e`, giữ 8 bit thấp là `7e`. Bit 7 của `bf` bằng 1, nên XOR thêm `1b`: `7e` ⊕ `1b` = `65`.
- **Ma trận `k_sch`** là khóa vòng 1, gồm word $w[4]$ tới $w[7]$ đọc theo cột: `a0fafe17`, `88542cb1`, `23a33939`, `2a6c7605`. Mục 6 sinh lại các word này.
- **Ma trận `start r2`** là `m_col` XOR `k_sch`, và dòng cuối tính cột 0 của nó. Mọi giá trị đều trùng hình ở phụ lục B. Dòng `output` là bản mã sau đủ 10 vòng, `3925841d...`, trùng block ra của phụ lục B.

### 5.7. Khuếch tán qua các vòng

ShiftRows và MixColumns cùng làm một thay đổi nhỏ lan ra cả block. Tính chất này gọi là khuếch tán (diffusion). Chương trình dưới đây kiểm ba điều:

1. Nó thử mọi cột có 1, 2 hay 3 byte khác 0 để tìm branch number của MixColumns. Cột có đủ 4 byte khác 0 thì tổng đã ít nhất là 5, nên không cần thử.
2. Nó lật bit 0 của byte 0 trong block vào của phụ lục B, giữ nguyên khóa, rồi in những byte trạng thái khác nhau sau từng phép của ba vòng đầu. Nhãn `ark` là trạng thái sau AddRoundKey.
3. Với 10000 cặp khóa và block ngẫu nhiên, nó lật một bit ngẫu nhiên của block vào, rồi đếm số bit trạng thái khác nhau ở cuối mỗi vòng. Để so sánh, nó đếm số bit khác nhau giữa 10000 cặp block ngẫu nhiên độc lập, tính hai mô hình cho hiệu sau vòng 2, và kiểm dạng của hiệu sau vòng 2 và vòng 3.

<details>
<summary>Code</summary>

```cpp
// Diffusion in AES-128: the branch number of MixColumns by brute force, how a
// one-bit input difference spreads over the state bytes in rounds 1..3, how
// many state bits differ after each round over random keys and inputs, the
// shape of the difference after rounds 2 and 3, and two random references.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra diffusion.cpp -o diffusion && ./diffusion
#include "code/aes.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <random>
#include <string>
#include <utility>

using states = std::map<std::pair<int, std::string>, aes::block>;

// Encrypts in and records every state the cipher reports.
static states trace(const aes& a0, const aes::block& in) {
    aes a = a0;
    states st;
    a.on_step = [&](int round, const char* name, const aes::block& s) { st[{round, name}] = s; };
    a.encrypt(in);
    return st;
}

// State after the AddRoundKey of round r: start of round r + 1, or the output.
static const aes::block& after_round(const states& st, int r) {
    return r < 10 ? st.at({r + 1, "start"}) : st.at({10, "output"});
}

static void branch_number() {
    long tried[4] = {}, min_out[4] = {9, 9, 9, 9};
    for (int mask = 1; mask < 15; ++mask) {
        int pos[4], w = 0;
        for (int j = 0; j < 4; ++j)
            if (mask >> j & 1)
                pos[w++] = j;
        int v[4] = {1, 1, 1, 1};
        for (;;) {
            aes::block b{};
            for (int i = 0; i < w; ++i)
                b[pos[i]] = static_cast<std::uint8_t>(v[i]);
            aes::mix_columns(b);
            const long out = std::count_if(b.begin(), b.begin() + 4, [](std::uint8_t x) { return x != 0; });
            ++tried[w];
            min_out[w] = std::min(min_out[w], out);
            int i = 0;
            while (i < w && ++v[i] == 256)
                v[i++] = 1;
            if (i == w)
                break;
        }
    }
    std::printf("MixColumns, one column: input weight, inputs tried, min output weight, min total\n");
    for (int w = 1; w <= 3; ++w)
        std::printf("  w=%d  %9ld  %ld  %ld\n", w, tried[w], min_out[w], w + min_out[w]);
    long branch = 5;
    for (int w = 1; w <= 3; ++w)
        branch = std::min(branch, w + min_out[w]);
    std::printf("branch number = %ld (a weight-4 input has total weight >= 5)\n", branch);
}

static void byte_masks() {
    const auto key = aes::from_hex("2b7e151628aed2a6abf7158809cf4f3c");
    const aes a(key.data(), key.size());
    aes::block p = aes::load(aes::from_hex("3243f6a8885a308d313198a2e0370734").data());
    const states s1 = trace(a, p);
    p[0] ^= 0x01;
    const states s2 = trace(a, p);

    std::printf("\nState bytes that differ after flipping bit 0 of input byte 0 (x = differs):\n");
    for (int round = 1; round <= 3; ++round) {
        const aes::block x[4][2] = {{s1.at({round, "s_box"}), s2.at({round, "s_box"})},
                                    {s1.at({round, "s_row"}), s2.at({round, "s_row"})},
                                    {s1.at({round, "m_col"}), s2.at({round, "m_col"})},
                                    {after_round(s1, round), after_round(s2, round)}};
        int count[4] = {};
        for (int k = 0; k < 4; ++k)
            for (int i = 0; i < 16; ++i)
                count[k] += x[k][0][i] != x[k][1][i];
        std::printf("round %d  s_box %2d   s_row %2d   m_col %2d   ark %2d\n", round, count[0], count[1],
                    count[2], count[3]);
        for (int r = 0; r < 4; ++r) {
            std::printf("  r=%d", r);
            for (int k = 0; k < 4; ++k) {
                std::printf("%s", k ? "       " : "    ");
                for (int c = 0; c < 4; ++c)
                    std::printf("%c", x[k][0][r + 4 * c] != x[k][1][r + 4 * c] ? 'x' : '.');
            }
            std::printf("\n");
        }
    }
}

// Row r of the MixColumns matrix is 02 03 01 01 rotated r places to the
// right, so the entry in row r, column j is m[(j - r) mod 4].
static const std::uint8_t mix_row0[4] = {0x02, 0x03, 0x01, 0x01};

// True if column c of the difference x ^ y equals d * (column j of the
// MixColumns matrix) for some d != 0 and some j. Row (j + 2) mod 4 of
// column j holds 01, so that byte of the difference is d.
static bool is_mix_column_multiple(const aes::block& x, const aes::block& y, int c) {
    for (int j = 0; j < 4; ++j) {
        const std::uint8_t d = x[4 * c + (j + 2) % 4] ^ y[4 * c + (j + 2) % 4];
        bool all = d != 0;
        for (int r = 0; r < 4; ++r)
            all = all && (x[4 * c + r] ^ y[4 * c + r]) == aes::mul(mix_row0[(j - r + 4) % 4], d);
        if (all)
            return true;
    }
    return false;
}

static void avalanche() {
    const int trials = 10000;
    std::mt19937_64 rng(1);
    long sum[11] = {}, lo[11], hi[11] = {};
    double sumsq[11] = {};
    long cols2 = 0, cols3 = 0;
    std::fill(lo, lo + 11, 128);
    for (int t = 0; t < trials; ++t) {
        std::uint8_t key[16];
        aes::block p;
        for (std::uint8_t& b : key)
            b = static_cast<std::uint8_t>(rng());
        for (std::uint8_t& b : p)
            b = static_cast<std::uint8_t>(rng());
        const aes a(key, 16);
        const states s1 = trace(a, p);
        const int bit = static_cast<int>(rng() % 128);
        p[bit / 8] ^= static_cast<std::uint8_t>(1u << (bit % 8));
        const states s2 = trace(a, p);
        for (int r = 1; r <= 10; ++r) {
            long d = 0;
            for (int i = 0; i < 16; ++i)
                d += __builtin_popcount(after_round(s1, r)[i] ^ after_round(s2, r)[i]);
            sum[r] += d;
            sumsq[r] += double(d) * d;
            lo[r] = std::min(lo[r], d);
            hi[r] = std::max(hi[r], d);
        }
        for (int c = 0; c < 4; ++c) {
            cols2 += is_mix_column_multiple(after_round(s1, 2), after_round(s2, 2), c);
            cols3 += is_mix_column_multiple(after_round(s1, 3), after_round(s2, 3), c);
        }
    }
    std::printf("\nState bits (of 128) that differ after round r, %d random keys and inputs,\n", trials);
    std::printf("one random input bit flipped: average, std, min, max\n");
    for (int r = 1; r <= 10; ++r) {
        const double mean = double(sum[r]) / trials;
        std::printf("  r=%2d  %6.2f  %5.2f  %3ld  %3ld\n", r, mean,
                    std::sqrt(sumsq[r] / trials - mean * mean), lo[r], hi[r]);
    }

    std::mt19937_64 ctl(2);
    long csum = 0, clo = 128, chi = 0;
    double csq = 0;
    for (int t = 0; t < trials; ++t) {
        long d = 0;
        for (int i = 0; i < 2; ++i)
            d += __builtin_popcountll(ctl() ^ ctl());
        csum += d;
        csq += double(d) * d;
        clo = std::min(clo, d);
        chi = std::max(chi, d);
    }
    const double cmean = double(csum) / trials;
    std::printf("Control, %d pairs of independent random 16-byte blocks:\n", trials);
    std::printf("  ctl   %6.2f  %5.2f  %3ld  %3ld\n", cmean, std::sqrt(csq / trials - cmean * cmean), clo,
                chi);

    // A column after round 2 is d * (column j), bytes {02}d d d {03}d in some
    // order: f(d) differing bits. Model: 16 bytes, or 4 such columns, with
    // every d uniform over the 255 nonzero values.
    double hw = 0, hw2 = 0, f = 0, f2 = 0;
    int flo = 32, fhi = 0;
    for (int d = 1; d < 256; ++d) {
        const int h = __builtin_popcount(d);
        const int fd = 2 * h + __builtin_popcount(aes::mul(0x02, d)) + __builtin_popcount(aes::mul(0x03, d));
        hw += h;
        hw2 += h * h;
        f += fd;
        f2 += fd * fd;
        flo = std::min(flo, fd);
        fhi = std::max(fhi, fd);
    }
    std::printf("Model, 16 independent nonzero byte differences: average 16 * %.0f / 255 = %.2f, std %.2f\n", hw,
                16 * hw / 255, std::sqrt(16 * (hw2 / 255 - hw * hw / 255 / 255)));
    std::printf("Model, 4 independent columns d * (column j), d != 0: average %.2f, std %.2f, min %d, max %d\n",
                4 * f / 255, std::sqrt(4 * (f2 / 255 - f * f / 255 / 255)), 4 * flo, 4 * fhi);
    std::printf("Columns of the difference equal to d * (column j of the MixColumns matrix), d != 0:\n");
    std::printf("  after round 2: %ld of %d\n", cols2, 4 * trials);
    std::printf("  after round 3: %ld of %d\n", cols3, 4 * trials);
}

int main() {
    branch_number();
    byte_masks();
    avalanche();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra diffusion.cpp -o diffusion && ./diffusion
# -> MixColumns, one column: input weight, inputs tried, min output weight, min total
# ->   w=1       1020  4  5
# ->   w=2     390150  3  5
# ->   w=3   66325500  2  5
# -> branch number = 5 (a weight-4 input has total weight >= 5)
# ->
# -> State bytes that differ after flipping bit 0 of input byte 0 (x = differs):
# -> round 1  s_box  1   s_row  1   m_col  4   ark  4
# ->   r=0    x...       x...       x...       x...
# ->   r=1    ....       ....       x...       x...
# ->   r=2    ....       ....       x...       x...
# ->   r=3    ....       ....       x...       x...
# -> round 2  s_box  4   s_row  4   m_col 16   ark 16
# ->   r=0    x...       x...       xxxx       xxxx
# ->   r=1    x...       ...x       xxxx       xxxx
# ->   r=2    x...       ..x.       xxxx       xxxx
# ->   r=3    x...       .x..       xxxx       xxxx
# -> round 3  s_box 16   s_row 16   m_col 16   ark 16
# ->   r=0    xxxx       xxxx       xxxx       xxxx
# ->   r=1    xxxx       xxxx       xxxx       xxxx
# ->   r=2    xxxx       xxxx       xxxx       xxxx
# ->   r=3    xxxx       xxxx       xxxx       xxxx
# ->
# -> State bits (of 128) that differ after round r, 10000 random keys and inputs,
# -> one random input bit flipped: average, std, min, max
# ->   r= 1   16.21   3.93    5   24
# ->   r= 2   64.31   8.09   27   88
# ->   r= 3   64.05   5.64   45   86
# ->   r= 4   64.00   5.67   40   84
# ->   r= 5   64.01   5.68   42   83
# ->   r= 6   63.94   5.67   43   83
# ->   r= 7   63.90   5.74   41   86
# ->   r= 8   64.00   5.59   44   84
# ->   r= 9   63.93   5.62   38   84
# ->   r=10   64.00   5.71   40   85
# -> Control, 10000 pairs of independent random 16-byte blocks:
# ->   ctl    64.04   5.63   45   83
# -> Model, 16 independent nonzero byte differences: average 16 * 1024 / 255 = 64.25, std 5.58
# -> Model, 4 independent columns d * (column j), d != 0: average 64.25, std 8.14, min 20, max 96
# -> Columns of the difference equal to d * (column j of the MixColumns matrix), d != 0:
# ->   after round 2: 40000 of 40000
# ->   after round 3: 0 of 40000
```

</details>

- **Branch number**: số cột thử là $\binom{4}{w} \cdot 255^{w}$ với $w$ là số byte khác 0, tức 1020, 390150 và 66325500. Số byte khác 0 nhỏ nhất ở cột ra là 4, 3 và 2, nên tổng nhỏ nhất luôn là 5, đúng như đề xuất Rijndael.
- **Vòng 1**: SubBytes giữ hiệu ở byte 0, và ShiftRows không dời hàng 0. MixColumns đưa hiệu ra cả cột 0: 1 byte vào và 4 byte ra, tổng 5 đúng bằng branch number.
- **Vòng 2**: ShiftRows chuyển 4 byte khác nhau sang 4 cột khác nhau, theo đường chéo. MixColumns của từng cột lại đưa hiệu ra cả cột, nên sau vòng 2 cả 16 byte đều khác.
- **Theo bit**: sau vòng 1, hiệu chỉ nằm trong một cột 32 bit, nên trung bình 16.21 bit khác và nhiều nhất 24. Từ vòng 3, trung bình nằm trong khoảng 63.90 tới 64.05 bit, và độ lệch chuẩn từ 5.59 tới 5.74. Hai block ngẫu nhiên độc lập ở dòng `ctl` cho 64.04 và 5.63. Vậy từ vòng 3, các số đo này không phân biệt được hiệu với hiệu của hai block ngẫu nhiên.
- **Hiệu sau vòng 2 còn cấu trúc.** ShiftRows của vòng 2 đưa 4 byte khác nhau của một cột sang 4 cột, mỗi cột một byte. MixColumns biến byte $d$ đó thành $d$ nhân một cột của ma trận ở mục 5.4, tức các byte {02} • $d$, $d$, $d$, {03} • $d$ theo một thứ tự xoay. Ba dòng cuối của output thấy dạng này ở cả 40000 cột sau vòng 2, còn sau vòng 3 thì không cột nào có dạng đó.
- **Hai dòng `Model`** giải thích các số của vòng 2. Mọi byte của hiệu đều khác 0, và trung bình một byte khác 0 có 1024 / 255 bit 1. Vì vậy trung bình là 16 × 1024 / 255 = 64.25 bit, gần 64.31 đo được. Nhưng 16 byte chỉ phụ thuộc 4 byte $d$, nên số bit khác dao động mạnh hơn. Mô hình 4 cột độc lập cho độ lệch chuẩn 8.14, gần 8.09 đo được, còn 16 byte độc lập chỉ cho 5.58. Mỗi cột có từ 5 tới 24 bit khác, nên mô hình 4 cột cho khoảng 20 tới 96 bit, chứa khoảng 27 tới 88 đo được. Đó là lý do min 27 và max 88 của vòng 2 nằm ngoài khoảng của các vòng sau.

Vậy sau 2 vòng, đổi một bit vào đã làm đổi cả 16 byte trạng thái và trung bình khoảng một nửa số bit. Hiệu lúc đó vẫn mang dạng của MixColumns, và từ vòng 3 mới giống hiệu của hai block ngẫu nhiên. Mục 12 dùng branch number để giải thích vì sao AES chống được thám mã vi sai và tuyến tính.

## 6. Mở rộng khóa

KeyExpansion biến $N_k$ word của khóa thành $4(N_r + 1)$ word $w[0], w[1], \ldots$, bốn word cho mỗi khóa vòng ([FIPS 197 mục 5.2, Algorithm 2](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=26)). $N_k$ word đầu chính là khóa. Mỗi word sau, $w[i]$, là $w[i - N_k]$ XOR với một giá trị $\mathit{temp}$ tính từ $w[i-1]$:

$$
\begin{aligned}
\mathit{temp} &=
\begin{cases}
\mathrm{SubWord}(\mathrm{RotWord}(w[i-1])) \oplus \mathrm{Rcon}[i/N_k] & \text{if } i \bmod N_k = 0 \\
\mathrm{SubWord}(w[i-1]) & \text{if } N_k = 8 \text{ and } i \bmod 8 = 4 \\
w[i-1] & \text{otherwise}
\end{cases} \\
w[i] &= w[i - N_k] \oplus \mathit{temp}, \qquad N_k \le i < 4(N_r + 1)
\end{aligned}
$$

- **RotWord** xoay word sang trái một byte: [$a_0, a_1, a_2, a_3$] thành [$a_1, a_2, a_3, a_0$].
- **SubWord** thay từng byte của word qua S-box.
- **Rcon[j]** là word [$x^{j-1}$, {00}, {00}, {00}], với $x^{j-1}$ tính trên $\mathrm{GF}(2^8)$, tức xtime lặp $j - 1$ lần từ {01} (mục 5.1). Byte đầu của Rcon[1] tới Rcon[10] là `01 02 04 08 10 20 40 80 1b 36` ([FIPS 197 Table 5](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=25)). AES-128 dùng cả 10 giá trị, AES-192 dùng 8 giá trị đầu và AES-256 dùng 7.

Điều kiện của dòng thứ hai trong FIPS 197 là $N_k > 6$, và chỉ AES-256 có $N_k > 6$. Hình dưới vẽ hai khóa vòng đầu của AES-128 với khóa ở [FIPS 197 phụ lục A.1](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=37). Chỉ word đầu của mỗi khóa vòng, ở đây là $w[4]$, đi qua RotWord, SubWord và Rcon. Ba word sau chỉ là XOR:

<p align="center">
  <img src="images/aes_key_expansion.svg" alt="Mở rộng khóa AES-128 với khóa của FIPS 197 phụ lục A.1: w[3] = 09cf4f3c qua RotWord thành cf4f3c09, qua SubWord thành 8a84eb01, XOR Rcon[1] thành 8b84eb01, rồi XOR w[0] = 2b7e1516 thành w[4] = a0fafe17; w[5], w[6], w[7] là XOR của word ngay trước với word đứng trước bốn vị trí">
</p>

FIPS 197 phụ lục A in từng bước này cho cả ba độ dài khóa, mỗi hàng một word $w[i]$ với các cột `temp`, sau RotWord, sau SubWord, Rcon, sau XOR với Rcon, $w[i - N_k]$ và $w[i]$. Callback `on_key_word` của thư viện báo đúng các cột đó ([code/aes.hpp](code/aes.hpp#L48-L61)). Chương trình dưới đây đọc ba bảng từ file text của FIPS 197 và so từng ô. Nó in vài hàng, tính lại Rcon bằng xtime, rồi đi ngược key schedule: chỉ từ $N_k$ word cuối, nó tính lại khóa.

<details>
<summary>Code</summary>

```cpp
// KeyExpansion against FIPS 197 Appendix A: every row of A.1, A.2, A.3 in
// every column, Rcon from repeated xtime, and the schedule run backwards from
// its last words to the cipher key. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra keyexp.cpp -o keyexp && ./keyexp NIST.FIPS.197-upd1.txt
#include "code/aes.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>

// Columns of the Appendix A tables after i: temp, After RotWord(),
// After SubWord(), Rcon[i/Nk], After XOR with Rcon, w[i-Nk], w[i].
using columns = std::array<std::string, 7>;

struct table {
    std::vector<std::uint8_t> key;
    std::map<int, columns> rows;
};

static std::string hex32(std::uint32_t x) {
    char s[9];
    std::snprintf(s, sizeof s, "%08x", x);
    return s;
}

static bool is_hex(const std::string& t, std::size_t len) {
    return t.size() == len && t.find_first_not_of("0123456789abcdef") == std::string::npos;
}

static columns to_columns(const aes::key_row& r) {
    columns c;
    c[0] = hex32(r.temp);
    if (r.rot) {
        c[1] = hex32(r.after_rot_word);
        c[3] = hex32(r.rcon);
        c[4] = hex32(r.after_xor_rcon);
    }
    if (r.sub)
        c[2] = hex32(r.after_sub_word);
    c[5] = hex32(r.w_i_nk);
    c[6] = hex32(r.w);
    return c;
}

// A table row has 4 tokens (i temp w[i-Nk] w[i]), 5 (SubWord only, AES-256)
// or 8 (all columns).
static std::map<int, table> parse(std::istream& in) {
    std::map<int, table> tables;
    int section = 0;
    for (std::string line; std::getline(in, line);) {
        std::istringstream ss(line);
        std::vector<std::string> t;
        for (std::string w; ss >> w;)
            t.push_back(w);
        if (t.empty())
            continue;
        if (t[0] == "Appendix")
            section = 0;
        if (t.size() > 1 && t[1] == "Expansion" && (t[0] == "A.1" || t[0] == "A.2" || t[0] == "A.3"))
            section = t[0][2] - '0';
        if (section == 0)
            continue;
        table& tb = tables[section];
        if (line.find("Key =") != std::string::npos) {
            tb.key = aes::from_hex(line.substr(line.find('=') + 1));
            continue;
        }
        bool bytes = true;
        for (const std::string& w : t)
            bytes = bytes && is_hex(w, 2);
        if (bytes && !tb.key.empty() && tb.rows.empty()) {
            const std::vector<std::uint8_t> more = aes::from_hex(line);
            tb.key.insert(tb.key.end(), more.begin(), more.end());
            continue;
        }
        if ((t.size() != 4 && t.size() != 5 && t.size() != 8) ||
            t[0].find_first_not_of("0123456789") != std::string::npos)
            continue;
        bool words = true;
        for (std::size_t k = 1; k < t.size(); ++k)
            words = words && is_hex(t[k], 8);
        if (!words)
            continue;
        columns c;
        c[0] = t[1];
        c[5] = t[t.size() - 2];
        c[6] = t[t.size() - 1];
        if (t.size() == 5)
            c[2] = t[2];
        if (t.size() == 8)
            for (int k = 1; k <= 4; ++k)
                c[k] = t[k + 1];
        tb.rows[std::stoi(t[0])] = c;
    }
    return tables;
}

static void print_row(const char* name, int i, const columns& c) {
    std::printf("%s %3d", name, i);
    for (std::size_t k = 0; k < c.size(); ++k)
        std::printf(k + 1 < c.size() ? "  %-8s" : "  %s\n", c[k].empty() ? "-" : c[k].c_str());
}

// The temp of step i as a function of w[i-1] (Algorithm 2 of FIPS 197).
static std::uint32_t step_f(int i, int nk, std::uint32_t x) {
    if (i % nk == 0)
        return aes::sub_word(aes::rot_word(x)) ^ aes::rcon[i / nk];
    if (nk > 6 && i % nk == 4)
        return aes::sub_word(x);
    return x;
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s NIST.FIPS.197-upd1.txt\n", argv[0]);
        return 2;
    }
    std::ifstream in(argv[1]);
    std::map<int, table> tables = parse(in);
    const char* names[] = {"", "A.1", "A.2", "A.3"};
    std::map<int, std::map<int, columns>> lib;

    for (int s = 1; s <= 3; ++s) {
        const table& tb = tables[s];
        aes a;
        a.on_key_word = [&](const aes::key_row& r) { lib[s][r.i] = to_columns(r); };
        a.set_key(tb.key.data(), tb.key.size());
        int equal = 0;
        for (const auto& [i, c] : lib[s])
            equal += tb.rows.count(i) && tb.rows.at(i) == c;
        std::printf("%s AES-%zu: %d of %zu rows equal in every column (key %s...)\n", names[s],
                    tb.key.size() * 8, equal, lib[s].size(), aes::to_hex(tb.key.data(), 4).c_str());
    }

    std::printf("key    i  temp      RotWord   SubWord   Rcon      XOR Rcon  w[i-Nk]   w[i]\n");
    for (int i = 4; i <= 7; ++i)
        print_row("A.1", i, lib[1][i]);
    print_row("A.3", 12, lib[3][12]);
    print_row("A.2", 6, lib[2][6]);

    std::printf("Rcon[1..10] by xtime from 01:");
    char note[64] = "";
    bool same = true;
    std::uint8_t b = 0x01;
    for (int j = 1; j <= 10; ++j) {
        std::printf(" %02x", b);
        same = same && aes::rcon[j] == std::uint32_t(b) << 24;
        if (b & 0x80) {
            std::printf(" (reduce)");
            std::snprintf(note, sizeof note, "  %02x * x = %03x has 9 bits; %03x ^ 11b = %02x", b, b << 1,
                          b << 1, (b << 1) ^ 0x11b);
        }
        b = aes::xtime(b);
    }
    std::printf("\n%s\nequal to aes::rcon[1..10]: %s\n", note, same ? "yes" : "no");

    for (int s = 1; s <= 3; ++s) {
        const table& tb = tables[s];
        const int nk = static_cast<int>(tb.key.size() / 4);
        const int total = 4 * (nk + 7);
        std::vector<std::uint32_t> w(total);
        for (int i = total - nk; i < total; ++i)
            w[i] = std::stoul(tb.rows.at(i)[6], nullptr, 16);
        for (int i = total - 1; i >= nk; --i)
            w[i - nk] = w[i] ^ step_f(i, nk, w[i - 1]);
        std::string key;
        for (int i = 0; i < nk; ++i)
            key += hex32(w[i]);
        std::printf("%s from w[%d..%d]: %s %s\n", names[s], total - nk, total - 1, key.c_str(),
                    key == aes::to_hex(tb.key.data(), tb.key.size()) ? "= key" : "!= key");
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf
pdftotext -layout NIST.FIPS.197-upd1.pdf
g++ -std=c++17 -O2 -Wall -Wextra keyexp.cpp -o keyexp && ./keyexp NIST.FIPS.197-upd1.txt
# -> A.1 AES-128: 40 of 40 rows equal in every column (key 2b7e1516...)
# -> A.2 AES-192: 46 of 46 rows equal in every column (key 8e73b0f7...)
# -> A.3 AES-256: 52 of 52 rows equal in every column (key 603deb10...)
# -> key    i  temp      RotWord   SubWord   Rcon      XOR Rcon  w[i-Nk]   w[i]
# -> A.1   4  09cf4f3c  cf4f3c09  8a84eb01  01000000  8b84eb01  2b7e1516  a0fafe17
# -> A.1   5  a0fafe17  -         -         -         -         28aed2a6  88542cb1
# -> A.1   6  88542cb1  -         -         -         -         abf71588  23a33939
# -> A.1   7  23a33939  -         -         -         -         09cf4f3c  2a6c7605
# -> A.3  12  2067fcde  -         b785b01d  -         -         1f352c07  a8b09c1a
# -> A.2   6  522c6b7b  2c6b7b52  717f2100  01000000  707f2100  8e73b0f7  fe0c91f7
# -> Rcon[1..10] by xtime from 01: 01 02 04 08 10 20 40 80 (reduce) 1b 36
# ->   80 * x = 100 has 9 bits; 100 ^ 11b = 1b
# -> equal to aes::rcon[1..10]: yes
# -> A.1 from w[40..43]: 2b7e151628aed2a6abf7158809cf4f3c = key
# -> A.2 from w[46..51]: 8e73b0f7da0e6452c810f32b809079e562f8ead2522c6b7b = key
# -> A.3 from w[52..59]: 603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4 = key
```

</details>

- **Ba dòng đầu**: mọi hàng của ba bảng trùng thư viện ở mọi cột, kể cả các ô để trống. Số hàng là số word sau khóa: 44 - 4 = 40, 52 - 6 = 46 và 60 - 8 = 52.
- **Hàng 4 của A.1** đi qua đủ ba bước. `09cf4f3c` xoay thành `cf4f3c09`, qua S-box thành `8a84eb01`, XOR Rcon[1] thành `8b84eb01`, rồi XOR $w[0]$ = `2b7e1516` thành $w[4]$ = `a0fafe17`. Hàng 5 tới 7 chỉ có XOR. Đây là các word của khóa vòng 1 ở mục 5.6.
- **Hàng 12 của A.3** là bước SubWord thêm của AES-256: $12 \bmod 8 = 4$, nên `2067fcde` qua S-box mà không xoay và không XOR Rcon.
- **Hàng 6 của A.2**: với AES-192, bước RotWord đến ở $i = 6, 12, 18, \ldots$, còn khóa vòng bắt đầu ở $i = 4, 8, 12, \ldots$. Vì vậy RotWord chỉ rơi vào đầu một khóa vòng khi $i$ chia hết cho 12, tức một nửa số lần. Nửa còn lại rơi vào word thứ ba của một khóa vòng, như $w[6]$ của khóa vòng 1.
- **Rcon**: nhân đôi `80` cho `100`, có 9 bit, nên phải XOR `11b` để còn `1b`. Đó là lần rút gọn duy nhất trong 10 giá trị.
- **Ba dòng cuối**: từ $w[i]$ và $w[i-1]$ tính được $w[i - N_k] = w[i] \oplus \mathit{temp}$, nên đi ngược được tới khóa. Với AES-128, $N_k = 4$ word cuối chính là khóa vòng 10. Với AES-192 cần 6 word $w[46 \ldots 51]$, tức khóa vòng 12 và hai word của khóa vòng 11. Với AES-256 cần 8 word, tức hai khóa vòng cuối.

Hệ quả: với AES-128, biết một khóa vòng bất kỳ là biết khóa, vì từ 4 word liên tiếp đi xuôi hay đi ngược đều được. Một tấn công chỉ cần khôi phục khóa vòng đầu hay khóa vòng cuối là có cả khóa.

## 7. Đối chiếu với FIPS 197

### 7.1. Trace của phụ lục C

FIPS 197 bản 2001, phụ lục C, in trạng thái sau từng bước cho ba ví dụ cùng block vào `00112233...eeff`: C.1 với AES-128, C.2 với AES-192 và C.3 với AES-256 ([FIPS 197 bản 2001, phụ lục C](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197.pdf#page=40)). Mỗi dòng có dạng `round[ r].nhãn giá trị`. Nhãn `input` và `output` là block vào và block ra. `start` là trạng thái đầu vòng. `s_box`, `s_row` và `m_col` là trạng thái sau SubBytes, ShiftRows và MixColumns. `k_sch` là khóa vòng của vòng đó. Mỗi ví dụ có ba phần: phép mã hóa, phép giải mã, và phép giải mã tương đương, tức phép giải mã viết lại để các bước đi theo thứ tự của phép mã hóa (mục 8). Hai phần giải mã dùng nhãn có tiền tố `i`, như `iinput`, `istart`, `is_box` và `ioutput`. Bản 2023 bỏ các bảng này và chỉ trỏ tới trang ví dụ trên website của NIST ([FIPS 197 phụ lục C](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=44)).

Callback `on_step` của thư viện dùng đúng các nhãn đó ([code/aes.hpp](code/aes.hpp#L16-L23)). Chương trình dưới đây đọc mọi dòng `round[...]` từ file text của FIPS 197 bản 2001, chạy `encrypt()`, `decrypt()` và `decrypt_equivalent()`, rồi so từng dòng theo cặp vòng và nhãn.

<details>
<summary>Code</summary>

```cpp
// Compares every round[r].label line of FIPS 197 (2001) Appendix C with the
// steps that aes.hpp reports through on_step, for the cipher, the inverse
// cipher and the equivalent inverse cipher of C.1, C.2 and C.3.
//   g++ -std=c++17 -O2 -Wall -Wextra trace.cpp -o trace && ./trace NIST.FIPS.197.txt

#include "code/aes.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>

struct line {
    int round;
    std::string label, hex;
};

struct example {
    std::string name;
    std::vector<std::uint8_t> plain, key;
    std::vector<line> lines[3];  // cipher, inverse cipher, equivalent inverse cipher
};

static bool starts(const std::string& s, const char* prefix) { return s.rfind(prefix, 0) == 0; }

static std::vector<example> parse(const char* path) {
    std::vector<example> out;
    std::ifstream in(path);
    std::string s;
    int section = -1;
    while (std::getline(in, s)) {
        if (!s.empty() && s[0] == '\f')
            s.erase(0, 1);
        std::istringstream words(s);
        std::string a, b;
        words >> a >> b;
        if (starts(s, "C.")) {
            out.push_back({a + " " + b, {}, {}, {}});
            section = -1;
        } else if (out.empty()) {
            continue;
        } else if (a == "PLAINTEXT:") {
            out.back().plain = aes::from_hex(b);
        } else if (a == "KEY:") {
            out.back().key = aes::from_hex(b);
        } else if (starts(s, "CIPHER (ENCRYPT):")) {
            section = 0;
        } else if (starts(s, "INVERSE CIPHER (DECRYPT):")) {
            section = 1;
        } else if (starts(s, "EQUIVALENT INVERSE CIPHER (DECRYPT):")) {
            section = 2;
        } else if (starts(s, "round[") && section >= 0) {
            int round;
            char label[16], hex[33];
            if (std::sscanf(s.c_str(), "round[%d].%15s %32s", &round, label, hex) == 3)
                out.back().lines[section].push_back({round, label, hex});
        }
    }
    return out;
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: trace NIST.FIPS.197.txt\n";
        return 1;
    }
    const char* names[3] = {"cipher", "inverse cipher", "equivalent inverse cipher"};
    std::vector<line> shown;
    int total = 0, total_equal = 0;
    for (const example& e : parse(argv[1])) {
        aes a(e.key.data(), e.key.size());
        const aes::block p = aes::load(e.plain.data());
        const aes::block c = a.encrypt(p);
        for (int f = 0; f < 3; ++f) {
            std::vector<line> got;
            a.on_step = [&](int r, const char* name, const aes::block& s) {
                got.push_back({r, name, aes::to_hex(s)});
            };
            if (f == 0)
                a.encrypt(p);
            else if (f == 1)
                a.decrypt(c);
            else
                a.decrypt_equivalent(c);
            a.on_step = nullptr;
            std::map<std::pair<int, std::string>, std::string> by_label;
            for (const line& l : got)
                by_label[{l.round, l.label}] = l.hex;
            int equal = 0;
            for (const line& l : e.lines[f]) {
                auto it = by_label.find({l.round, l.label});
                equal += it != by_label.end() && it->second == l.hex;
            }
            std::printf("%s %s: %d of %zu lines equal (aes.hpp reported %zu steps)\n", e.name.c_str(),
                        names[f], equal, e.lines[f].size(), got.size());
            total += static_cast<int>(e.lines[f].size());
            total_equal += equal;
            if (e.name == "C.1 AES-128" && f == 0)
                shown = got;
        }
    }
    std::printf("all: %d of %d lines equal\n\nC.1 cipher, rounds 0, 1 and 10 from aes.hpp:\n", total_equal, total);
    for (const line& l : shown)
        if (l.round == 0 || l.round == 1 || l.round == 10)
            std::printf("round[%2d].%-9s%s\n", l.round, l.label.c_str(), l.hex.c_str());
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197.pdf
pdftotext -layout NIST.FIPS.197.pdf
g++ -std=c++17 -O2 -Wall -Wextra trace.cpp -o trace && ./trace NIST.FIPS.197.txt
# -> C.1 AES-128 cipher: 52 of 52 lines equal (aes.hpp reported 52 steps)
# -> C.1 AES-128 inverse cipher: 52 of 52 lines equal (aes.hpp reported 52 steps)
# -> C.1 AES-128 equivalent inverse cipher: 52 of 52 lines equal (aes.hpp reported 52 steps)
# -> C.2 AES-192 cipher: 62 of 62 lines equal (aes.hpp reported 62 steps)
# -> C.2 AES-192 inverse cipher: 62 of 62 lines equal (aes.hpp reported 62 steps)
# -> C.2 AES-192 equivalent inverse cipher: 62 of 62 lines equal (aes.hpp reported 62 steps)
# -> C.3 AES-256 cipher: 72 of 72 lines equal (aes.hpp reported 72 steps)
# -> C.3 AES-256 inverse cipher: 72 of 72 lines equal (aes.hpp reported 72 steps)
# -> C.3 AES-256 equivalent inverse cipher: 72 of 72 lines equal (aes.hpp reported 72 steps)
# -> all: 558 of 558 lines equal
# ->
# -> C.1 cipher, rounds 0, 1 and 10 from aes.hpp:
# -> round[ 0].input    00112233445566778899aabbccddeeff
# -> round[ 0].k_sch    000102030405060708090a0b0c0d0e0f
# -> round[ 1].start    00102030405060708090a0b0c0d0e0f0
# -> round[ 1].s_box    63cab7040953d051cd60e0e7ba70e18c
# -> round[ 1].s_row    6353e08c0960e104cd70b751bacad0e7
# -> round[ 1].m_col    5f72641557f5bc92f7be3b291db9f91a
# -> round[ 1].k_sch    d6aa74fdd2af72fadaa678f1d6ab76fe
# -> round[10].start    bd6e7c3df2b5779e0b61216e8b10b689
# -> round[10].s_box    7a9f102789d5f50b2beffd9f3dca4ea7
# -> round[10].s_row    7ad5fda789ef4e272bca100b3d9ff59f
# -> round[10].k_sch    13111d7fe3944a17f307a78b4d2b30c5
# -> round[10].output   69c4e0d86a7b0430d8cdb78070b4c55a
```

</details>

- **Số dòng mỗi phần là $5N_r + 2$**: 2 dòng ở vòng 0 (`input`, `k_sch`), 5 dòng ở mỗi vòng 1 tới $N_r - 1$, 4 dòng ở vòng cuối vì không có `m_col`, và 1 dòng `output`. Với $N_r$ = 10, 12, 14 được 52, 62, 72 dòng. Mỗi ví dụ có ba phần, nên tổng là $3 \times (52 + 62 + 72) = 558$ dòng.
- **Hai hàm giải mã** nhận bản mã do chính thư viện tạo ra. Dòng `iinput` của chúng trùng FIPS nên bản mã đúng, và dòng `ioutput` trùng FIPS nên block vào được trả lại đúng.
- **Các dòng in ra** cho thấy vòng 1 có đủ năm dòng, còn vòng 10 không có `m_col`. Dòng `round[ 1].start` là block vào XOR khóa: `00112233...` ⊕ `00010203...` = `00102030...`.

### 7.2. Dò lỗi bằng trace

Một cách thử dễ nghĩ tới cho bản tự cài là mã hóa rồi giải mã lại, và kiểm block có quay về không. Chương trình dưới đây cho thấy phép thử đó không bắt được bốn lỗi cài đặt. Nó dựng AES-128 từ các phép tĩnh của thư viện, cài từng lỗi vào cả chiều mã hóa lẫn chiều giải mã tương ứng, rồi so trace với phần mã hóa của phụ lục C.1:

- `mixcolumns-last`: thêm MixColumns vào vòng cuối, và chiều giải mã thêm InvMixColumns vào vòng đầu.
- `row-major`: xếp trạng thái theo hàng, $s_{r,c} = \mathit{in}_{4r+c}$, và đọc ra cũng theo hàng.
- `rcon-unreduced`: sinh Rcon bằng cách nhân đôi mà quên rút gọn. Rcon[9] và Rcon[10] thành {00}, vì 8 bit thấp của `100` và `200` đều là 0.
- `shiftrows-right`: xoay hàng sang phải thay vì sang trái.

Với mỗi lỗi, chương trình in dòng trace đầu tiên khác FIPS, số dòng khác trong 52 dòng, bản mã của C.1, và kết quả của phép mã hóa rồi giải mã trên 10000 cặp khóa và block ngẫu nhiên. Dòng `equal to aes.hpp` đếm số bản mã trùng bản mã của thư viện trên cùng 10000 cặp đó.

<details>
<summary>Code</summary>

```cpp
// Four classic AES-128 implementation bugs, each with a matching buggy
// inverse: the round trip still passes, while the trace against FIPS 197 C.1
// shows the first step that went wrong.
//   g++ -std=c++17 -O2 -Wall -Wextra bugs.cpp -o bugs && ./bugs NIST.FIPS.197.txt

#include "code/aes.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <sstream>

enum bug { none, mixcolumns_last, row_major, rcon_unreduced, shiftrows_right };
const char* bug_name[] = {"none (control)", "mixcolumns-last", "row-major", "rcon-unreduced", "shiftrows-right"};

using block = aes::block;
using trace = std::map<std::pair<int, std::string>, std::string>;

struct line {
    int round;
    std::string label, hex;
};

// KeyExpansion() for Nk = 4. rcon-unreduced doubles Rcon in 8 bits without
// reducing by x^8 + x^4 + x^3 + x + 1, so 0x80 doubles to 0x00.
static std::vector<std::uint32_t> expand(const std::uint8_t* key, bug b) {
    std::uint32_t rc[11];
    std::uint8_t x = 1;
    for (int j = 1; j <= 10; ++j) {
        rc[j] = std::uint32_t(x) << 24;
        x = b == rcon_unreduced ? static_cast<std::uint8_t>(x << 1) : aes::xtime(x);
    }
    std::vector<std::uint32_t> w(44);
    for (int i = 0; i < 4; ++i)
        w[i] = std::uint32_t(key[4 * i]) << 24 | std::uint32_t(key[4 * i + 1]) << 16 |
               std::uint32_t(key[4 * i + 2]) << 8 | key[4 * i + 3];
    for (int i = 4; i < 44; ++i) {
        std::uint32_t t = w[i - 1];
        if (i % 4 == 0)
            t = aes::sub_word(aes::rot_word(t)) ^ rc[i / 4];
        w[i] = w[i - 4] ^ t;
    }
    return w;
}

// The block holds s[r][c] at index r + 4c, as in aes.hpp. row-major fills it
// with s[r][c] = in[4r + c] and writes out[4r + c] = s[r][c].
static block load(const std::uint8_t* in, bug b) {
    block s;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            s[r + 4 * c] = b == row_major ? in[4 * r + c] : in[r + 4 * c];
    return s;
}

static void store(const block& s, std::uint8_t* out, bug b) {
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            (b == row_major ? out[4 * r + c] : out[r + 4 * c]) = s[r + 4 * c];
}

// Cipher(). The trace prints the state in the FIPS order, s[r][c] at index r + 4c.
static void encrypt(const std::vector<std::uint32_t>& w, bug b, const std::uint8_t* in, std::uint8_t* out,
                    trace* t) {
    auto step = [&](int r, const char* name, const block& v) {
        if (t)
            (*t)[{r, name}] = aes::to_hex(v);
    };
    block s = load(in, b);
    step(0, "input", s);
    aes::add_round_key(s, &w[0]);
    step(0, "k_sch", aes::to_block(&w[0]));
    for (int round = 1; round <= 10; ++round) {
        step(round, "start", s);
        aes::sub_bytes(s);
        step(round, "s_box", s);
        if (b == shiftrows_right)
            aes::inv_shift_rows(s);
        else
            aes::shift_rows(s);
        step(round, "s_row", s);
        if (round < 10 || b == mixcolumns_last) {
            aes::mix_columns(s);
            step(round, "m_col", s);
        }
        aes::add_round_key(s, &w[4 * round]);
        step(round, "k_sch", aes::to_block(&w[4 * round]));
    }
    step(10, "output", s);
    store(s, out, b);
}

// InvCipher() with the inverse of each bug.
static void decrypt(const std::vector<std::uint32_t>& w, bug b, const std::uint8_t* in, std::uint8_t* out) {
    block s = load(in, b);
    aes::add_round_key(s, &w[40]);
    for (int round = 10; round >= 1; --round) {
        if (round < 10 || b == mixcolumns_last)
            aes::inv_mix_columns(s);
        if (b == shiftrows_right)
            aes::shift_rows(s);
        else
            aes::inv_shift_rows(s);
        aes::inv_sub_bytes(s);
        aes::add_round_key(s, &w[4 * (round - 1)]);
    }
    store(s, out, b);
}

// PLAINTEXT, KEY and the CIPHER (ENCRYPT) lines of C.1.
static void parse_c1(const char* path, std::vector<std::uint8_t>& plain, std::vector<std::uint8_t>& key,
                     std::vector<line>& lines) {
    std::ifstream in(path);
    std::string s;
    bool c1 = false, cipher = false;
    while (std::getline(in, s)) {
        if (!s.empty() && s[0] == '\f')
            s.erase(0, 1);
        std::istringstream words(s);
        std::string a, b;
        words >> a >> b;
        int round;
        char label[16], hex[33];
        if (s.rfind("C.", 0) == 0)
            c1 = a == "C.1";
        else if (!c1)
            continue;
        else if (a == "PLAINTEXT:")
            plain = aes::from_hex(b);
        else if (a == "KEY:")
            key = aes::from_hex(b);
        else if (s.rfind("CIPHER (ENCRYPT):", 0) == 0)
            cipher = true;
        else if (s.rfind("INVERSE CIPHER (DECRYPT):", 0) == 0)
            cipher = false;
        else if (cipher && std::sscanf(s.c_str(), "round[%d].%15s %32s", &round, label, hex) == 3)
            lines.push_back({round, label, hex});
    }
}

static void random_bytes(std::mt19937_64& rng, std::uint8_t* p) {
    for (int i = 0; i < 16; ++i)
        p[i] = static_cast<std::uint8_t>(rng());
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: bugs NIST.FIPS.197.txt\n";
        return 1;
    }
    std::vector<std::uint8_t> plain, key;
    std::vector<line> fips;
    parse_c1(argv[1], plain, key, fips);
    if (fips.empty()) {
        std::cerr << "no C.1 cipher lines in " << argv[1] << "\n";
        return 1;
    }
    const int trials = 10000;

    for (bug b : {none, mixcolumns_last, row_major, rcon_unreduced, shiftrows_right}) {
        trace t;
        std::uint8_t c[16];
        encrypt(expand(key.data(), b), b, plain.data(), c, &t);
        const line* first = nullptr;
        int differ = 0;
        for (const line& l : fips)
            if (t.at({l.round, l.label}) != l.hex) {
                ++differ;
                if (!first)
                    first = &l;
            }
        std::printf("%s\n", bug_name[b]);
        if (first) {
            const std::string& got = t.at({first->round, first->label});
            int bytes = 0;
            for (int i = 0; i < 32; i += 2)
                bytes += got.compare(i, 2, first->hex, i, 2) != 0;
            std::printf("  first differing line   round[%2d].%s, %d of 16 bytes differ\n", first->round,
                        first->label.c_str(), bytes);
            std::printf("    FIPS 197             %s\n    buggy cipher         %s\n", first->hex.c_str(),
                        got.c_str());
        } else {
            std::printf("  first differing line   none\n");
        }
        std::printf("  differing lines        %d of %zu\n", differ, fips.size());
        std::printf("  C.1 ciphertext         %s\n", aes::to_hex(c, 16).c_str());

        std::mt19937_64 rng(2026);
        int back = 0, same = 0;
        for (int i = 0; i < trials; ++i) {
            std::uint8_t k[16], p[16], x[16], y[16];
            random_bytes(rng, k);
            random_bytes(rng, p);
            const std::vector<std::uint32_t> w = expand(k, b);
            encrypt(w, b, p, x, nullptr);
            decrypt(w, b, x, y);
            back += std::equal(p, p + 16, y);
            same += aes(k, 16).encrypt(aes::load(p)) == aes::load(x);
        }
        std::printf("  round trip             %d of %d blocks come back\n", back, trials);
        std::printf("  equal to aes.hpp       %d of %d ciphertexts\n\n", same, trials);
    }

    std::mt19937_64 rng(2026);
    int back = 0;
    for (int i = 0; i < trials; ++i) {
        std::uint8_t k[16], p[16];
        random_bytes(rng, k);
        random_bytes(rng, p);
        const aes a(k, 16);
        back += a.decrypt(a.encrypt(aes::load(p))) == aes::load(p);
    }
    std::printf("aes.hpp encrypt/decrypt round trip: %d of %d blocks come back\n", back, trials);
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197.pdf
pdftotext -layout NIST.FIPS.197.pdf
g++ -std=c++17 -O2 -Wall -Wextra bugs.cpp -o bugs && ./bugs NIST.FIPS.197.txt
# -> none (control)
# ->   first differing line   none
# ->   differing lines        0 of 52
# ->   C.1 ciphertext         69c4e0d86a7b0430d8cdb78070b4c55a
# ->   round trip             10000 of 10000 blocks come back
# ->   equal to aes.hpp       10000 of 10000 ciphertexts
# ->
# -> mixcolumns-last
# ->   first differing line   round[10].output, 16 of 16 bytes differ
# ->     FIPS 197             69c4e0d86a7b0430d8cdb78070b4c55a
# ->     buggy cipher         d961a18ca92dd978fb987b3ae7a8d9cd
# ->   differing lines        1 of 52
# ->   C.1 ciphertext         d961a18ca92dd978fb987b3ae7a8d9cd
# ->   round trip             10000 of 10000 blocks come back
# ->   equal to aes.hpp       0 of 10000 ciphertexts
# ->
# -> row-major
# ->   first differing line   round[ 0].input, 12 of 16 bytes differ
# ->     FIPS 197             00112233445566778899aabbccddeeff
# ->     buggy cipher         004488cc115599dd2266aaee3377bbff
# ->   differing lines        41 of 52
# ->   C.1 ciphertext         26da9a97b22fba5e8105169160de8626
# ->   round trip             10000 of 10000 blocks come back
# ->   equal to aes.hpp       0 of 10000 ciphertexts
# ->
# -> rcon-unreduced
# ->   first differing line   round[ 9].k_sch, 4 of 16 bytes differ
# ->     FIPS 197             549932d1f08557681093ed9cbe2c974e
# ->     buggy cipher         4f9932d1eb8557680b93ed9ca52c974e
# ->   differing lines        6 of 52
# ->   C.1 ciphertext         1ac4e070cb7b049814cdb7281bb4c5f2
# ->   round trip             10000 of 10000 blocks come back
# ->   equal to aes.hpp       0 of 10000 ciphertexts
# ->
# -> shiftrows-right
# ->   first differing line   round[ 1].s_row, 8 of 16 bytes differ
# ->     FIPS 197             6353e08c0960e104cd70b751bacad0e7
# ->     buggy cipher         6370e05109cae1e7cd53b78cba60d004
# ->   differing lines        38 of 52
# ->   C.1 ciphertext         2e5fb921e1b4a720fcb27c01cda16648
# ->   round trip             10000 of 10000 blocks come back
# ->   equal to aes.hpp       0 of 10000 ciphertexts
# ->
# -> aes.hpp encrypt/decrypt round trip: 10000 of 10000 blocks come back
```

</details>

- **`none`** là bản dựng chưa cài lỗi. Nó khớp cả 52 dòng và trùng thư viện ở cả 10000 bản mã, nên mọi khác biệt bên dưới chỉ do lỗi gây ra.
- **`mixcolumns-last`** chỉ lệch ở dòng cuối cùng, `round[10].output`, vì mọi bước trước đó đều đúng. Trace không có dòng `m_col` nào ở vòng 10 để so.
- **`row-major`** lệch ngay ở dòng `input`. Trace in trạng thái theo quy ước của FIPS, $\mathit{out}_{r+4c} = s_{r,c}$, nên block vào xếp theo hàng hiện ra dưới dạng chuyển vị `004488cc...`. Bốn byte trên đường chéo, như byte 0 và byte 5, nằm đúng chỗ, nên 12 trong 16 byte khác. 11 dòng `k_sch` không đổi vì khóa vòng không phụ thuộc cách xếp trạng thái, nên còn 41 dòng khác.
- **`rcon-unreduced`** khớp mọi dòng tới hết `round[ 9].m_col`, tức 46 trong 52 dòng. Dòng đầu tiên lệch là khóa vòng 9: byte đầu của mỗi word khác đúng `1b`, ví dụ `54` ⊕ `4f` = `1b`. Lỗi này chỉ lộ ra khi so tới vòng 9.
- **`shiftrows-right`** lệch ở `round[ 1].s_row` với 8 byte khác, của hàng 1 và hàng 3. Hàng 2 vẫn đúng vì xoay 2 byte theo chiều nào cũng như nhau.
- **Cả bốn lỗi** đều qua phép mã hóa rồi giải mã 10000 trên 10000 lần, nhưng không bản mã nào trùng AES thật. Phép thử đó chỉ cho biết chiều giải mã là hàm ngược của chiều mã hóa, không cho biết chiều mã hóa có phải là AES hay không.

Trace còn chỉ ra bước sai. Dòng lệch đầu tiên cho biết bước nào, ở vòng nào, và số byte lệch gợi ý loại lỗi: 4 byte ở 4 cột của một khóa vòng là lỗi key schedule, 8 byte của hai hàng là lỗi ShiftRows.

## 8. Giải mã

Phép giải mã `InvCipher()` chạy các phép ngược theo thứ tự ngược, với khóa vòng từ cuối lên đầu ([FIPS 197 mục 5.3, Algorithm 3](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=30)):

$$
\begin{aligned}
s &\leftarrow \mathrm{AddRoundKey}(\mathit{in},\ w[4N_r \ldots 4N_r+3]) \\
s &\leftarrow \mathrm{InvMixColumns}(\mathrm{AddRoundKey}(\mathrm{InvSubBytes}(\mathrm{InvShiftRows}(s)),\ w[4r \ldots 4r+3])), \quad r = N_r - 1, \ldots, 1 \\
\mathit{out} &\leftarrow \mathrm{AddRoundKey}(\mathrm{InvSubBytes}(\mathrm{InvShiftRows}(s)),\ w[0 \ldots 3])
\end{aligned}
$$

Trong mỗi vòng, AddRoundKey đứng trước InvMixColumns, ngược với vị trí của nó trong vòng mã hóa. Hai tính chất cho phép đưa thứ tự các phép về giống phép mã hóa ([FIPS 197 bản 2001, mục 5.3.5](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197.pdf#page=28)):

1. SubBytes và ShiftRows giao hoán (commute), vì SubBytes thay từng byte mà không quan tâm vị trí, còn ShiftRows chỉ dời chỗ byte. Hai phép ngược của chúng cũng vậy.
2. InvMixColumns tuyến tính theo XOR, với $s$ là trạng thái và $k$ là khóa vòng:

$$
\mathrm{InvMixColumns}(s \oplus k) = \mathrm{InvMixColumns}(s) \oplus \mathrm{InvMixColumns}(k)
$$

Vì vậy AddRoundKey rồi InvMixColumns cho cùng kết quả với InvMixColumns rồi AddRoundKey bằng khóa vòng đã qua InvMixColumns. Phép giải mã tương đương (equivalent inverse cipher), `EqInvCipher()` ([FIPS 197 mục 5.3.5](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=32)), dùng các khóa vòng $dw$ như vậy: khóa vòng 1 tới $N_r - 1$ đi qua InvMixColumns, khóa vòng 0 và $N_r$ giữ nguyên. Mỗi vòng của nó là InvSubBytes, InvShiftRows, InvMixColumns rồi AddRoundKey, cùng thứ tự với vòng mã hóa. `set_key()` tính sẵn $dw$ ([code/aes.hpp](code/aes.hpp#L149-L156)), và `decrypt_equivalent()` dùng nó. Lab ở mục 7.1 cho thấy cả `decrypt()` và `decrypt_equivalent()` khớp mọi dòng của hai phần giải mã ở phụ lục C. Lệnh AESDEC của AES-NI cũng làm theo phép giải mã tương đương (mục 10.1).

Nhiều chế độ hoạt động không cần chiều giải mã của AES. Ở CFB, OFB và CTR, phía giải mã cũng gọi hàm mã hóa $E_K$ ([SP 800-38A mục 6.3 tới 6.5](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=18)), còn ECB và CBC thì giải mã bằng $D_K$ ([SP 800-38A mục 6.1 và 6.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=16)). GCM và CCM, hai chế độ AES của TLS 1.3, không dùng hàm giải mã của block cipher ([SP 800-38D mục 5.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=15), [SP 800-38C mục 5.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=13)). Vì vậy một bản cài chỉ phục vụ TLS 1.3 chỉ cần `encrypt()`.

$D_K$ không có cách nào báo khóa sai hay bản mã bị sửa: với mọi khóa và mọi block vào, nó đều trả về một block 16 byte. Chương trình dưới đây giải mã bản mã của ví dụ C.1 ba lần: bằng khóa đúng, bằng khóa đã lật bit 0 của byte 0, và bằng khóa đúng trên bản mã đã lật bit 0 của byte 0. Nó làm lại ba phép đó bằng `EVP_aes_128_ecb()` của OpenSSL, lặp hai trường hợp lỗi trên 10000 cặp khóa và block ngẫu nhiên, rồi tạo đối tượng `aes` với khóa 20 byte:

<details>
<summary>Code</summary>

```cpp
// AES decryption cannot detect a wrong key or a changed ciphertext: it always
// returns some block. Decrypts the FIPS 197 C.1 example with the right key, a
// key with one bit flipped and a ciphertext with one bit flipped, in aes.hpp
// and in OpenSSL EVP, then repeats the two errors over random keys and blocks.
// Only a wrong key length is rejected. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra wrongkey.cpp -o wrongkey -lcrypto && ./wrongkey
#include "code/aes.hpp"

#include <openssl/evp.h>

#include <algorithm>
#include <cstdio>
#include <random>
#include <stdexcept>

static int bits_differ(const aes::block& a, const aes::block& b) {
    int n = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        n += __builtin_popcount(a[i] ^ b[i]);
    return n;
}

struct evp_result {
    int init, update, final, outl, finl;
    aes::block out;
};

// One block through AES-128-ECB of OpenSSL with padding off.
static evp_result evp_decrypt(const std::uint8_t* key, const aes::block& c) {
    evp_result r{};
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    r.init = EVP_DecryptInit_ex(ctx, EVP_aes_128_ecb(), nullptr, key, nullptr);
    EVP_CIPHER_CTX_set_padding(ctx, 0);
    r.update = EVP_DecryptUpdate(ctx, r.out.data(), &r.outl, c.data(), 16);
    r.final = EVP_DecryptFinal_ex(ctx, r.out.data() + r.outl, &r.finl);
    EVP_CIPHER_CTX_free(ctx);
    return r;
}

int main() {
    const auto key = aes::from_hex("000102030405060708090a0b0c0d0e0f");
    const aes::block c = aes::load(aes::from_hex("69c4e0d86a7b0430d8cdb78070b4c55a").data());
    const aes::block p = aes::load(aes::from_hex("00112233445566778899aabbccddeeff").data());

    struct test {
        const char* name;
        std::vector<std::uint8_t> key;
        aes::block c;
    } tests[3] = {{"right key", key, c}, {"key bit flipped", key, c}, {"ciphertext bit flipped", key, c}};
    tests[1].key[0] ^= 0x01;
    tests[2].c[0] ^= 0x01;

    std::printf("FIPS 197 C.1, bit 0 of byte 0 flipped: aes.hpp decrypt(), "
                "bits that differ from the plaintext\n");
    aes::block mine[3];
    for (int t = 0; t < 3; ++t) {
        mine[t] = aes(tests[t].key.data(), 16).decrypt(tests[t].c);
        std::printf("  %-22s  %s  %3d\n", tests[t].name, aes::to_hex(mine[t]).c_str(),
                    bits_differ(mine[t], p));
    }
    std::printf("OpenSSL EVP_aes_128_ecb(), padding off: "
                "return values of Init, Update (outl), Final (outl)\n");
    for (int t = 0; t < 3; ++t) {
        const evp_result r = evp_decrypt(tests[t].key.data(), tests[t].c);
        std::printf("  %-22s  %d  %d (%d)  %d (%d)  same output as aes.hpp: %s\n", tests[t].name, r.init,
                    r.update, r.outl, r.final, r.finl, r.out == mine[t] ? "yes" : "no");
    }

    const int trials = 10000;
    std::mt19937_64 rng(1);
    long sum[2] = {}, lo[2] = {128, 128}, hi[2] = {}, evp_errors[2] = {}, evp_same[2] = {};
    for (int t = 0; t < trials; ++t) {
        std::uint8_t k[16];
        aes::block q;
        for (std::uint8_t& b : k)
            b = static_cast<std::uint8_t>(rng());
        for (std::uint8_t& b : q)
            b = static_cast<std::uint8_t>(rng());
        const aes::block ct = aes(k, 16).encrypt(q);
        for (int e = 0; e < 2; ++e) {
            std::uint8_t k2[16];
            std::copy(k, k + 16, k2);
            aes::block c2 = ct;
            const int bit = static_cast<int>(rng() % 128);
            const std::uint8_t mask = static_cast<std::uint8_t>(1u << (bit % 8));
            if (e == 0)
                k2[bit / 8] ^= mask;
            else
                c2[bit / 8] ^= mask;
            const aes::block out = aes(k2, 16).decrypt(c2);
            const long d = bits_differ(out, q);
            sum[e] += d;
            lo[e] = std::min(lo[e], d);
            hi[e] = std::max(hi[e], d);
            const evp_result r = evp_decrypt(k2, c2);
            evp_errors[e] += r.init != 1 || r.update != 1 || r.final != 1;
            evp_same[e] += r.out == out;
        }
    }
    std::printf("\n%d random keys and blocks, one random bit flipped: "
                "bits that differ from the plaintext\n", trials);
    const char* names[2] = {"wrong key", "ciphertext bit flipped"};
    for (int e = 0; e < 2; ++e)
        std::printf("  %-22s  average %5.2f  min %3ld  max %3ld  EVP errors %ld  EVP same as aes.hpp %ld\n",
                    names[e], double(sum[e]) / trials, lo[e], hi[e], evp_errors[e], evp_same[e]);

    const auto key20 = aes::from_hex("000102030405060708090a0b0c0d0e0f10111213");
    std::printf("\naes(key, 20): ");
    try {
        aes a(key20.data(), key20.size());
        std::printf("no exception\n");
    } catch (const std::invalid_argument& e) {
        std::printf("std::invalid_argument: %s\n", e.what());
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra wrongkey.cpp -o wrongkey -lcrypto && ./wrongkey
# -> FIPS 197 C.1, bit 0 of byte 0 flipped: aes.hpp decrypt(), bits that differ from the plaintext
# ->   right key               00112233445566778899aabbccddeeff    0
# ->   key bit flipped         512f5d6dd87b706f9e17d81cfe4585b5   63
# ->   ciphertext bit flipped  9c3494928ebae01ca65f7b90c2e1781d   65
# -> OpenSSL EVP_aes_128_ecb(), padding off: return values of Init, Update (outl), Final (outl)
# ->   right key               1  1 (16)  1 (0)  same output as aes.hpp: yes
# ->   key bit flipped         1  1 (16)  1 (0)  same output as aes.hpp: yes
# ->   ciphertext bit flipped  1  1 (16)  1 (0)  same output as aes.hpp: yes
# ->
# -> 10000 random keys and blocks, one random bit flipped: bits that differ from the plaintext
# ->   wrong key               average 63.99  min  45  max  86  EVP errors 0  EVP same as aes.hpp 10000
# ->   ciphertext bit flipped  average 64.00  min  44  max  85  EVP errors 0  EVP same as aes.hpp 10000
# ->
# -> aes(key, 20): std::invalid_argument: AES key must be 16, 24 or 32 bytes
```

</details>

- **Dòng 1-4**: khóa đúng trả lại bản rõ. Khóa lệch một bit, hay bản mã lệch một bit, đều cho một block khác bản rõ ở 63 và 65 trong 128 bit.
- **Dòng 5-8**: OpenSSL cũng không báo lỗi. Cả ba hàm trả 1, tức thành công, trong cả ba trường hợp. `EVP_DecryptUpdate` ghi 16 byte, `EVP_DecryptFinal_ex` ghi 0 byte, và output trùng `aes.hpp`.
- **Dòng 10-12**: trên 10000 cặp ngẫu nhiên, khóa sai một bit và bản mã sai một bit cho trung bình 63.99 và 64.00 bit khác, như hai block ngẫu nhiên ở mục 5.7. OpenSSL không báo lỗi lần nào.
- **Dòng cuối**: bước kiểm duy nhất của thư viện là độ dài khóa. `set_key()` ném `std::invalid_argument` khi khóa không dài 16, 24 hay 32 byte ([code/aes.hpp](code/aes.hpp#L117-L119)).

AES chỉ giữ bí mật dữ liệu, không phát hiện được khóa sai hay bản mã bị sửa. Muốn phát hiện thì phải thêm phần xác thực, như HMAC ([hmac.md](../../hash/hmac/hmac.md)) hay một chế độ AEAD như GCM (mục 13).

## 9. Kiểm với vector chuẩn

Phụ lục C của FIPS 197 chỉ có ba ví dụ. Chương trình kiểm định thuật toán của NIST (CAVP) có thêm bộ vector cho AES, mô tả trong AESAVS ([AESAVS mục 6.2](https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/aes/AESAVS.pdf#page=5)). Có bốn loại vector biết trước kết quả (known answer test, KAT). Cột cuối của bảng đếm số vector mã hóa trong các file `.rsp` của chế độ ECB:

<div align="center">

| Loại | Khóa | Block vào | Số vector (AES-128 / 192 / 256) |
|:---|:---|:---|:---|
| GFSbox | 0 | Thay đổi | 7 / 6 / 5 |
| KeySbox | Thay đổi | 0 | 21 / 24 / 16 |
| VarTxt | 0 | Thêm dần bit 1 từ trái: `80...`, `c0...`, `e0...` | 128 / 128 / 128 |
| VarKey | Thêm dần bit 1 từ trái | 0 | 128 / 192 / 256 |

</div>

Mẫu khóa và block vào lấy từ [phụ lục B tới E của AESAVS](https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/aes/AESAVS.pdf#page=16). VarKey có đúng một vector cho mỗi độ dài từ 1 bit 1 tới toàn bit 1, nên số vector bằng độ dài khóa.

Phép thử Monte Carlo (Monte Carlo test, MCT) bắt bản cài chạy chuỗi dài ([AESAVS mục 6.4.1](https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/aes/AESAVS.pdf#page=7)). Nó có 100 vòng ngoài. Mỗi vòng ngoài mã hóa 1000 lần liên tiếp, bản mã của lần trước làm block vào của lần sau. Sau mỗi vòng ngoài, khóa mới là khóa cũ XOR với các bit cuối của chuỗi bản mã. Với khóa 128 bit là bản mã cuối. Với khóa 192 bit là 64 bit cuối của bản mã áp chót nối với bản mã cuối. Với khóa 256 bit là hai bản mã cuối nối nhau. Block vào của vòng ngoài sau là bản mã cuối, và file `.rsp` ghi khóa, block vào và bản mã của cả 100 vòng ngoài.

Chương trình dưới đây chạy mọi vector KAT và MCT của chế độ ECB với cả ba hàm của thư viện, rồi so với OpenSSL trên 100000 cặp khóa và block ngẫu nhiên cho mỗi độ dài khóa. Cuối cùng nó thử một lỗi mà ví dụ C.1 không bắt được: một ô S-box sai. Nó ghi lại những ô S-box mà C.1 tra tới, rồi lật bit 0 của ô có chỉ số nhỏ nhất mà C.1 không tra tới. Sau đó nó chạy lại C.1, các vector KAT mã hóa của AES-128 và phép so với OpenSSL.

<details>
<summary>Code</summary>

```cpp
// Checks aes.hpp against the NIST CAVP ECB known-answer and Monte Carlo files
// and against OpenSSL, then shows that one wrong S-box entry passes the
// FIPS 197 C.1 example but fails the KAT files and random comparisons.
//   g++ -std=c++17 -O2 -Wall -Wextra kat.cpp -o kat -lcrypto && ./kat
#include "code/aes.hpp"

#include <openssl/evp.h>

#include <cstdio>
#include <fstream>
#include <random>

struct vec {
    bool dec;
    std::string key, pt, ct;
};

// Every COUNT of a CAVP .rsp file, with the section it belongs to.
std::vector<vec> read_rsp(const std::string& name) {
    std::ifstream in(name);
    if (!in)
        throw std::runtime_error("cannot open " + name);
    std::vector<vec> v;
    bool dec = false;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line == "[ENCRYPT]" || line == "[DECRYPT]")
            dec = line == "[DECRYPT]";
        const std::size_t eq = line.find(" = ");
        if (eq == std::string::npos)
            continue;
        const std::string field = line.substr(0, eq), value = line.substr(eq + 3);
        if (field == "COUNT")
            v.push_back({dec, "", "", ""});
        else if (field == "KEY")
            v.back().key = value;
        else if (field == "PLAINTEXT")
            v.back().pt = value;
        else if (field == "CIPHERTEXT")
            v.back().ct = value;
    }
    return v;
}

aes::block blk(const std::string& hex) { return aes::load(aes::from_hex(hex).data()); }

aes::block enc(const aes& a, const aes::block& b) { return a.encrypt(b); }
aes::block dec(const aes& a, const aes::block& b) { return a.decrypt(b); }
aes::block eqdec(const aes& a, const aes::block& b) { return a.decrypt_equivalent(b); }

// AESAVS 6.4.1 for one section; decryption swaps the roles of PT and CT.
// Returns how many COUNTs match in KEY, input and output.
int monte_carlo(const std::vector<vec>& recs, aes::block (*cipher)(const aes&, const aes::block&),
                long& ops) {
    const bool d = recs.front().dec;
    std::vector<std::uint8_t> key = aes::from_hex(recs.front().key);
    aes::block in = blk(d ? recs.front().ct : recs.front().pt), prev{}, out{};
    int match = 0;
    for (const vec& r : recs) {
        const aes a(key.data(), key.size());
        const bool start_ok = aes::to_hex(key.data(), key.size()) == r.key &&
                              aes::to_hex(in) == (d ? r.ct : r.pt);
        for (int j = 0; j < 1000; ++j, ++ops) {
            prev = out;
            out = cipher(a, in);
            in = out;
        }
        match += start_ok && aes::to_hex(out) == (d ? r.pt : r.ct);
        // Key[i+1] = Key[i] xor the last keylen bits of CT[998] || CT[999].
        std::uint8_t tail[32];
        std::copy(prev.begin(), prev.end(), tail);
        std::copy(out.begin(), out.end(), tail + 16);
        for (std::size_t k = 0; k < key.size(); ++k)
            key[k] ^= tail[32 - key.size() + k];
    }
    return match;
}

aes::block evp(const EVP_CIPHER* c, int encrypt, const std::uint8_t* key, const aes::block& in) {
    static EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    aes::block out{};
    int len = 0;
    EVP_CipherInit_ex(ctx, c, nullptr, key, nullptr, encrypt);
    EVP_CIPHER_CTX_set_padding(ctx, 0);
    EVP_CipherUpdate(ctx, out.data(), &len, in.data(), 16);
    return out;
}

void fill(std::mt19937_64& g, std::uint8_t* p, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i)
        p[i] = static_cast<std::uint8_t>(g());
}

using table = std::array<std::uint8_t, 256>;

// AES-128 Cipher() from the library steps with S-box sb in SubBytes and
// SubWord; sets used[x] for every entry x looked up.
aes::block encrypt128(const table& sb, const std::uint8_t* key, aes::block s,
                      std::array<bool, 256>& used) {
    auto sub = [&](std::uint32_t x) -> std::uint32_t {
        used[x] = true;
        return sb[x];
    };
    std::uint32_t w[44];
    for (int i = 0; i < 4; ++i)
        w[i] = std::uint32_t(key[4 * i]) << 24 | std::uint32_t(key[4 * i + 1]) << 16 |
               std::uint32_t(key[4 * i + 2]) << 8 | key[4 * i + 3];
    for (int i = 4; i < 44; ++i) {
        std::uint32_t t = w[i - 1];
        if (i % 4 == 0) {
            t = aes::rot_word(t);
            t = sub(t >> 24) << 24 | sub(t >> 16 & 0xff) << 16 | sub(t >> 8 & 0xff) << 8 | sub(t & 0xff);
            t ^= aes::rcon[i / 4];
        }
        w[i] = w[i - 4] ^ t;
    }
    aes::add_round_key(s, &w[0]);
    for (int round = 1; round <= 10; ++round) {
        for (std::uint8_t& b : s)
            b = static_cast<std::uint8_t>(sub(b));
        aes::shift_rows(s);
        if (round < 10)
            aes::mix_columns(s);
        aes::add_round_key(s, &w[4 * round]);
    }
    return s;
}

int main() {
    // 1. Known-answer files.
    std::vector<vec> kat128;
    for (const char* type : {"GFSbox", "KeySbox", "VarTxt", "VarKey"})
        for (int bits : {128, 192, 256}) {
            const std::string name = "ECB" + std::string(type) + std::to_string(bits) + ".rsp";
            int n_enc = 0, n_dec = 0, ok_enc = 0, ok_dec = 0, ok_eq = 0;
            for (const vec& v : read_rsp(name)) {
                const std::vector<std::uint8_t> key = aes::from_hex(v.key);
                const aes a(key.data(), key.size());
                if (v.dec) {
                    ++n_dec;
                    ok_dec += aes::to_hex(a.decrypt(blk(v.ct))) == v.pt;
                    ok_eq += aes::to_hex(a.decrypt_equivalent(blk(v.ct))) == v.pt;
                } else {
                    ++n_enc;
                    ok_enc += aes::to_hex(a.encrypt(blk(v.pt))) == v.ct;
                    if (bits == 128)
                        kat128.push_back(v);
                }
            }
            std::printf("%-18s encrypt %3d/%-3d  decrypt %3d/%-3d  decrypt_equivalent %3d/%d\n",
                        name.c_str(), ok_enc, n_enc, ok_dec, n_dec, ok_eq, n_dec);
        }

    // 2. Monte Carlo files.
    for (int bits : {128, 192, 256}) {
        const std::string name = "ECBMCT" + std::to_string(bits) + ".rsp";
        std::vector<vec> e, d;
        for (const vec& v : read_rsp(name))
            (v.dec ? d : e).push_back(v);
        long ops = 0;
        const int ok_enc = monte_carlo(e, enc, ops);
        const int ok_dec = monte_carlo(d, dec, ops);
        const int ok_eq = monte_carlo(d, eqdec, ops);
        std::printf("%-18s encrypt %3d/%zu  decrypt %3d/%zu  decrypt_equivalent %3d/%zu  block ops %ld\n",
                    name.c_str(), ok_enc, e.size(), ok_dec, d.size(), ok_eq, d.size(), ops);
    }

    // 3. Random comparisons with OpenSSL.
    const int pairs = 100000;
    const std::uint64_t seed = 197;
    std::mt19937_64 g(seed);
    const std::pair<std::size_t, const EVP_CIPHER*> ciphers[] = {
        {16, EVP_aes_128_ecb()}, {24, EVP_aes_192_ecb()}, {32, EVP_aes_256_ecb()}};
    for (const auto& [len, cipher] : ciphers) {
        int ok_enc = 0, ok_dec = 0, ok_eq = 0;
        for (int i = 0; i < pairs; ++i) {
            std::uint8_t key[32];
            aes::block b;
            fill(g, key, len);
            fill(g, b.data(), 16);
            const aes a(key, len);
            ok_enc += a.encrypt(b) == evp(cipher, 1, key, b);
            const aes::block p = evp(cipher, 0, key, b);
            ok_dec += a.decrypt(b) == p;
            ok_eq += a.decrypt_equivalent(b) == p;
        }
        std::printf("AES-%zu vs OpenSSL  encrypt %d/%d  decrypt %d/%d  decrypt_equivalent %d/%d\n",
                    8 * len, ok_enc, pairs, ok_dec, pairs, ok_eq, pairs);
    }

    // 4. One wrong S-box entry that FIPS 197 C.1 never looks up.
    table right;
    std::copy(aes::sbox.begin(), aes::sbox.end(), right.begin());
    const std::vector<std::uint8_t> c1_key = aes::from_hex("000102030405060708090a0b0c0d0e0f");
    const aes::block c1_pt = blk("00112233445566778899aabbccddeeff");
    const std::string c1_ct = "69c4e0d86a7b0430d8cdb78070b4c55a";
    std::array<bool, 256> c1_used{};
    encrypt128(right, c1_key.data(), c1_pt, c1_used);
    int x = 0;
    while (c1_used[x])
        ++x;
    table wrong = right;
    wrong[x] ^= 0x01;
    std::array<bool, 256> scratch{};
    const std::string c1_wrong = aes::to_hex(encrypt128(wrong, c1_key.data(), c1_pt, scratch));
    std::printf("C.1 looks up %ld of 256 S-box entries\n",
                static_cast<long>(std::count(c1_used.begin(), c1_used.end(), true)));
    std::printf("wrong S-box: S[%02x] = %02x instead of %02x\n", x, wrong[x], right[x]);
    std::printf("C.1 with wrong S-box: %s (%s)\n", c1_wrong.c_str(),
                c1_wrong == c1_ct ? "matches FIPS 197" : "differs from FIPS 197");

    int kat_fail_right = 0, kat_fail_wrong = 0;
    for (const vec& v : kat128) {
        const std::vector<std::uint8_t> key = aes::from_hex(v.key);
        kat_fail_right += aes::to_hex(encrypt128(right, key.data(), blk(v.pt), scratch)) != v.ct;
        kat_fail_wrong += aes::to_hex(encrypt128(wrong, key.data(), blk(v.pt), scratch)) != v.ct;
    }
    std::printf("AES-128 KAT encrypt vectors failing: right S-box %d/%zu, wrong S-box %d/%zu\n",
                kat_fail_right, kat128.size(), kat_fail_wrong, kat128.size());

    std::mt19937_64 g128(seed);
    int rnd_fail_right = 0, rnd_fail_wrong = 0;
    long distinct = 0;
    for (int i = 0; i < pairs; ++i) {
        std::uint8_t key[16];
        aes::block b;
        fill(g128, key, 16);
        fill(g128, b.data(), 16);
        const aes::block ref = evp(EVP_aes_128_ecb(), 1, key, b);
        std::array<bool, 256> used{};
        rnd_fail_right += encrypt128(right, key, b, used) != ref;
        rnd_fail_wrong += encrypt128(wrong, key, b, scratch) != ref;
        distinct += std::count(used.begin(), used.end(), true);
    }
    std::printf("random AES-128 vs OpenSSL failing: right S-box %d/%d, wrong S-box %d/%d\n",
                rnd_fail_right, pairs, rnd_fail_wrong, pairs);
    std::printf("distinct S-box entries per encryption (160 SubBytes + 40 SubWord lookups): "
                "average %.2f\n", static_cast<double>(distinct) / pairs);
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/aes/KAT_AES.zip
curl -s -O https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/aes/aesmct.zip
unzip -q KAT_AES.zip
unzip -q aesmct.zip
head -n 13 ECBGFSbox128.rsp | tr -d '\r'
# -> # CAVS 11.1
# -> # Config info for aes_values
# -> # AESVS GFSbox test data for ECB
# -> # State : Encrypt and Decrypt
# -> # Key Length : 128
# -> # Generated on Fri Apr 22 15:11:26 2011
# ->
# -> [ENCRYPT]
# ->
# -> COUNT = 0
# -> KEY = 00000000000000000000000000000000
# -> PLAINTEXT = f34481ec3cc627bacd5dc3fb08f273e6
# -> CIPHERTEXT = 0336763e966d92595a567cc9ce537f5e
grep -n '^\[' ECBGFSbox128.rsp | tr -d '\r'
# -> 8:[ENCRYPT]
# -> 45:[DECRYPT]
sed -n '45,50p' ECBGFSbox128.rsp | tr -d '\r'
# -> [DECRYPT]
# ->
# -> COUNT = 0
# -> KEY = 00000000000000000000000000000000
# -> CIPHERTEXT = 0336763e966d92595a567cc9ce537f5e
# -> PLAINTEXT = f34481ec3cc627bacd5dc3fb08f273e6
g++ -std=c++17 -O2 -Wall -Wextra kat.cpp -o kat -lcrypto && ./kat
# -> ECBGFSbox128.rsp   encrypt   7/7    decrypt   7/7    decrypt_equivalent   7/7
# -> ECBGFSbox192.rsp   encrypt   6/6    decrypt   6/6    decrypt_equivalent   6/6
# -> ECBGFSbox256.rsp   encrypt   5/5    decrypt   5/5    decrypt_equivalent   5/5
# -> ECBKeySbox128.rsp  encrypt  21/21   decrypt  21/21   decrypt_equivalent  21/21
# -> ECBKeySbox192.rsp  encrypt  24/24   decrypt  24/24   decrypt_equivalent  24/24
# -> ECBKeySbox256.rsp  encrypt  16/16   decrypt  16/16   decrypt_equivalent  16/16
# -> ECBVarTxt128.rsp   encrypt 128/128  decrypt 128/128  decrypt_equivalent 128/128
# -> ECBVarTxt192.rsp   encrypt 128/128  decrypt 128/128  decrypt_equivalent 128/128
# -> ECBVarTxt256.rsp   encrypt 128/128  decrypt 128/128  decrypt_equivalent 128/128
# -> ECBVarKey128.rsp   encrypt 128/128  decrypt 128/128  decrypt_equivalent 128/128
# -> ECBVarKey192.rsp   encrypt 192/192  decrypt 192/192  decrypt_equivalent 192/192
# -> ECBVarKey256.rsp   encrypt 256/256  decrypt 256/256  decrypt_equivalent 256/256
# -> ECBMCT128.rsp      encrypt 100/100  decrypt 100/100  decrypt_equivalent 100/100  block ops 300000
# -> ECBMCT192.rsp      encrypt 100/100  decrypt 100/100  decrypt_equivalent 100/100  block ops 300000
# -> ECBMCT256.rsp      encrypt 100/100  decrypt 100/100  decrypt_equivalent 100/100  block ops 300000
# -> AES-128 vs OpenSSL  encrypt 100000/100000  decrypt 100000/100000  decrypt_equivalent 100000/100000
# -> AES-192 vs OpenSSL  encrypt 100000/100000  decrypt 100000/100000  decrypt_equivalent 100000/100000
# -> AES-256 vs OpenSSL  encrypt 100000/100000  decrypt 100000/100000  decrypt_equivalent 100000/100000
# -> C.1 looks up 142 of 256 S-box entries
# -> wrong S-box: S[01] = 7d instead of 7c
# -> C.1 with wrong S-box: 69c4e0d86a7b0430d8cdb78070b4c55a (matches FIPS 197)
# -> AES-128 KAT encrypt vectors failing: right S-box 0/284, wrong S-box 194/284
# -> random AES-128 vs OpenSSL failing: right S-box 0/100000, wrong S-box 54255/100000
# -> distinct S-box entries per encryption (160 SubBytes + 40 SubWord lookups): average 138.98
```

</details>

- **Định dạng `.rsp`**: mỗi file mở đầu bằng vài dòng chú thích `#`, rồi tới phần `[ENCRYPT]` và phần `[DECRYPT]`. Mỗi vector là một nhóm dòng `COUNT`, `KEY` và hai block. Phần `[DECRYPT]` ghi `CIPHERTEXT` trước `PLAINTEXT`. Ở file này, vector 0 của phần `[DECRYPT]` chính là vector 0 của phần `[ENCRYPT]` đảo chiều. Các dòng kết thúc bằng CR LF, nên lệnh in bỏ ký tự `\r`.
- **12 file KAT** đều khớp, ở cả chiều mã hóa lẫn hai hàm giải mã: tổng cộng $18 + 61 + 384 + 576 = 1039$ vector mỗi chiều, là tổng bốn hàng của bảng ở đầu mục.
- **MCT** khớp cả 100 vòng ngoài ở mỗi file. `block ops 300000` là 100 vòng ngoài nhân 1000 lần mã hóa, nhân ba hàm của thư viện.
- **So với OpenSSL** qua `EVP_aes_*_ecb` không padding: cả $3 \times 3 \times 100000 = 900000$ phép so đều khớp, với 3 độ dài khóa và 3 hàm của thư viện.
- **Ô S-box sai**: C.1 chỉ tra 142 trong 256 ô. Ô {01} không nằm trong số đó, nên $S$({01}) = `7d` thay vì `7c` vẫn cho bản mã đúng của C.1. Các vector KAT bắt được lỗi này ở 194 trong $7 + 21 + 128 + 128 = 284$ vector mã hóa của AES-128, và phép so ngẫu nhiên bắt được ở 54255 trong 100000 block.

Mỗi lần mã hóa AES-128 tra S-box 200 lần: 160 lần trong SubBytes (10 vòng × 16 byte) và 40 lần trong SubWord (10 word × 4 byte). Nếu 200 lần tra là ngẫu nhiên và độc lập, xác suất để một ô cho trước được tra ít nhất một lần là $1 - (255/256)^{200}$:

<details>
<summary>Output</summary>

```bash
python3 -c 'p = 1 - (255/256)**200; print(round(p, 4), round(100000 * p), round(256 * p, 2))'
# -> 0.5429 54287 138.97
```

</details>

Mô hình đó dự đoán 54287 block lỗi và 138.97 ô mỗi lần mã hóa, gần với 54255 và 138.98 đo được. Một vector chỉ kiểm được những ô S-box nó tra tới. Phép so trên nhiều block ngẫu nhiên phủ được cả 256 ô, nên các vector chuẩn cần đi kèm phép so đó.

## 10. AES-NI và hiệu năng

AES-NI là nhóm lệnh x86 làm trọn một vòng AES trong một lệnh. CPU báo có AES-NI qua bit 25 của thanh ghi ECX khi gọi CPUID leaf 01H ([Intel SDM tập 1, Table 21-9](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=449)). Trên P-core của CPU đo, OpenSSL 3.0.2 mã hóa AES-128 ở chế độ ECB với 0.336 chu kỳ mỗi byte nhờ AES-NI, còn bản `AES_encrypt` tra S-box 256 byte cần 20.7 chu kỳ mỗi byte (mục 10.3).

### 10.1. Lệnh AES-NI

Bảng dưới lấy từ white paper AES-NI của Intel, Figure 9 và 10 ([trang 16](https://www.intel.com/content/dam/doc/white-paper/advanced-encryption-standard-new-instructions-set-paper.pdf#page=16)), Figure 17 ([trang 18](https://www.intel.com/content/dam/doc/white-paper/advanced-encryption-standard-new-instructions-set-paper.pdf#page=18)) và Figure 20 ([trang 20](https://www.intel.com/content/dam/doc/white-paper/advanced-encryption-standard-new-instructions-set-paper.pdf#page=20)), và từ [Intel SDM tập 2A, trang 3-46 và 3-58](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=164). Thanh ghi XMM dài 128 bit, giữ trạng thái hoặc một khóa vòng:

<div align="center">

| Lệnh | Việc làm | Phần ứng với FIPS 197 |
|:---|:---|:---|
| `AESENC xmm1, xmm2` | ShiftRows, SubBytes, MixColumns, rồi XOR khóa vòng trong `xmm2` | Vòng 1 tới $N_r - 1$ |
| `AESENCLAST xmm1, xmm2` | ShiftRows, SubBytes, rồi XOR khóa vòng | Vòng cuối |
| `AESDEC xmm1, xmm2` | InvShiftRows, InvSubBytes, InvMixColumns, rồi XOR khóa vòng | Một vòng của phép giải mã tương đương |
| `AESDECLAST xmm1, xmm2` | InvShiftRows, InvSubBytes, rồi XOR khóa vòng | Vòng cuối của phép giải mã tương đương |
| `AESIMC xmm1, xmm2` | InvMixColumns | Đổi khóa vòng thành $dw$ (mục 8) |
| `AESKEYGENASSIST xmm1, xmm2, imm8` | SubWord, RotWord và XOR hằng số `imm8` trên dword 1 và dword 3 | Một bước của KeyExpansion |

</div>

Ba điểm cần biết khi dùng các lệnh này:

- **Thứ tự byte.** XMM giữ 16 byte theo đúng thứ tự trong bộ nhớ, nên `_mm_loadu_si128` nạp block thành trạng thái mà không cần đổi chỗ byte nào. Một dword của XMM là 4 byte đọc theo little-endian, còn word của FIPS đọc theo big-endian. Vì vậy word $w[3]$ = `09cf4f3c` là dword `0x3c4fcf09`.
- **Thứ tự phép.** Intel làm ShiftRows trước SubBytes, ngược với FIPS. Hai phép này giao hoán (mục 8), nên kết quả như nhau.
- **Giải mã.** AESDEC làm theo phép giải mã tương đương. Khóa vòng 1 tới $N_r - 1$ phải qua AESIMC trước ([white paper, trang 20](https://www.intel.com/content/dam/doc/white-paper/advanced-encryption-standard-new-instructions-set-paper.pdf#page=20)).

AESKEYGENASSIST nhận 4 dword $X_3, X_2, X_1, X_0$ của nguồn và trả về 4 dword, dword cao nhất viết trước ([Intel SDM tập 2A, trang 3-58](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=176)):

$$
[\ \mathrm{RotWord}(\mathrm{SubWord}(X_3)) \oplus \mathit{RCON},\ \ \mathrm{SubWord}(X_3),\ \ \mathrm{RotWord}(\mathrm{SubWord}(X_1)) \oplus \mathit{RCON},\ \ \mathrm{SubWord}(X_1)\ ]
$$

$\mathit{RCON}$ là `imm8` mở rộng thành 32 bit. RotWord của Intel xoay dword sang phải 8 bit ([white paper, trang 13](https://www.intel.com/content/dam/doc/white-paper/advanced-encryption-standard-new-instructions-set-paper.pdf#page=13)). Trên dword little-endian, phép đó đưa byte đầu tiên trong bộ nhớ về cuối, đúng như RotWord của FIPS trên word big-endian. Intel viết SubWord trước RotWord, ngược với mục 6. SubWord thay từng byte độc lập, còn RotWord chỉ dời chỗ byte, nên hai phép giao hoán, như SubBytes và ShiftRows ở mục 8. Với AES-128, $X_3$ là word cuối của khóa vòng trước, và dword 3, dword cao nhất của kết quả, chính là $\mathit{temp}$ ở mục 6.

Code mẫu của white paper chọn dword theo độ dài khóa. AES-256 ([Figure 26, trang 27](https://www.intel.com/content/dam/doc/white-paper/advanced-encryption-standard-new-instructions-set-paper.pdf#page=27)) dùng dword 3 với `imm8` là byte Rcon cho bước có RotWord. Cho bước SubWord thêm khi $i \bmod 8 = 4$, nó dùng dword 2, tức $\mathrm{SubWord}(X_3)$ không xoay, với `imm8 = 0`. AES-192 ([Figure 25, trang 26](https://www.intel.com/content/dam/doc/white-paper/advanced-encryption-standard-new-instructions-set-paper.pdf#page=26)) đặt hai word cuối của khóa vòng trước vào dword 0 và 1 của nguồn, nên dùng dword 1.

Chương trình dưới đây chạy các lệnh AES-NI qua intrinsic của GCC và so với thư viện ở từng bước. Nó sinh khóa vòng của cả ba độ dài khóa bằng AESKEYGENASSIST theo code mẫu của white paper, rồi mã hóa ví dụ C.1 bằng AESENC từng vòng. Nó kiểm một lệnh AESENC bằng các phép của thư viện, giải mã bằng AESDEC với khóa đã qua AESIMC, rồi so trên 100000 block ngẫu nhiên cho mỗi độ dài khóa.

<details>
<summary>Code</summary>

```cpp
// AES-NI instructions compute exactly the FIPS 197 steps of aes.hpp: key
// expansion with AESKEYGENASSIST for all key sizes, one AESENC per round,
// AESIMC on the round keys of the equivalent inverse cipher, and whole blocks
// for all key sizes.
//   g++ -std=c++17 -O2 -Wall -Wextra -maes aesni.cpp -o aesni && ./aesni
#include <cpuid.h>
#include <immintrin.h>
#include <wmmintrin.h>

#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "code/aes.hpp"

using block = aes::block;

static __m128i load(const block& b) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(b.data())); }

static block store(__m128i x) {
    block b;
    _mm_storeu_si128(reinterpret_cast<__m128i*>(b.data()), x);
    return b;
}

static block words(const std::vector<std::uint32_t>& w, int r) { return aes::to_block(&w[4 * r]); }

// AES_128_ASSIST of the white paper, Figure 24: dword j of the next round key
// is dwords 0..j of the previous one XORed together, XOR dword 3 of the
// AESKEYGENASSIST result.
static __m128i expand(__m128i temp1, __m128i temp2) {
    temp2 = _mm_shuffle_epi32(temp2, 0xff);
    __m128i temp3 = _mm_slli_si128(temp1, 0x4);
    temp1 = _mm_xor_si128(temp1, temp3);
    temp3 = _mm_slli_si128(temp3, 0x4);
    temp1 = _mm_xor_si128(temp1, temp3);
    temp3 = _mm_slli_si128(temp3, 0x4);
    temp1 = _mm_xor_si128(temp1, temp3);
    return _mm_xor_si128(temp1, temp2);
}

// KEY_192_ASSIST of the white paper, Figure 25. temp3 holds w[i-2], w[i-1]
// in dwords 0, 1, so temp2 = AESKEYGENASSIST(temp3) is shuffled with 0x55:
// dword 1, RotWord(SubWord(w[i-1])) XOR Rcon. temp1 becomes the next four
// words, the low two dwords of temp3 the two after them.
static void key_192_assist(__m128i* temp1, __m128i* temp2, __m128i* temp3) {
    __m128i temp4;
    *temp2 = _mm_shuffle_epi32(*temp2, 0x55);
    temp4 = _mm_slli_si128(*temp1, 0x4);
    *temp1 = _mm_xor_si128(*temp1, temp4);
    temp4 = _mm_slli_si128(temp4, 0x4);
    *temp1 = _mm_xor_si128(*temp1, temp4);
    temp4 = _mm_slli_si128(temp4, 0x4);
    *temp1 = _mm_xor_si128(*temp1, temp4);
    *temp1 = _mm_xor_si128(*temp1, *temp2);
    *temp2 = _mm_shuffle_epi32(*temp1, 0xff);
    temp4 = _mm_slli_si128(*temp3, 0x4);
    *temp3 = _mm_xor_si128(*temp3, temp4);
    *temp3 = _mm_xor_si128(*temp3, *temp2);
}

// AES_192_Key_Expansion of Figure 25. It loads 16 bytes at userkey + 16, so
// userkey must have 32 readable bytes; the last 8 do not change the result.
static void aes_192_key_expansion(const unsigned char* userkey, __m128i* key_schedule) {
    __m128i temp1, temp2, temp3;
    temp1 = _mm_loadu_si128((__m128i*)userkey);
    temp3 = _mm_loadu_si128((__m128i*)(userkey + 16));
    key_schedule[0] = temp1;
    key_schedule[1] = temp3;
    temp2 = _mm_aeskeygenassist_si128(temp3, 0x1);
    key_192_assist(&temp1, &temp2, &temp3);
    key_schedule[1] = (__m128i)_mm_shuffle_pd((__m128d)key_schedule[1], (__m128d)temp1, 0);
    key_schedule[2] = (__m128i)_mm_shuffle_pd((__m128d)temp1, (__m128d)temp3, 1);
    temp2 = _mm_aeskeygenassist_si128(temp3, 0x2);
    key_192_assist(&temp1, &temp2, &temp3);
    key_schedule[3] = temp1;
    key_schedule[4] = temp3;
    temp2 = _mm_aeskeygenassist_si128(temp3, 0x4);
    key_192_assist(&temp1, &temp2, &temp3);
    key_schedule[4] = (__m128i)_mm_shuffle_pd((__m128d)key_schedule[4], (__m128d)temp1, 0);
    key_schedule[5] = (__m128i)_mm_shuffle_pd((__m128d)temp1, (__m128d)temp3, 1);
    temp2 = _mm_aeskeygenassist_si128(temp3, 0x8);
    key_192_assist(&temp1, &temp2, &temp3);
    key_schedule[6] = temp1;
    key_schedule[7] = temp3;
    temp2 = _mm_aeskeygenassist_si128(temp3, 0x10);
    key_192_assist(&temp1, &temp2, &temp3);
    key_schedule[7] = (__m128i)_mm_shuffle_pd((__m128d)key_schedule[7], (__m128d)temp1, 0);
    key_schedule[8] = (__m128i)_mm_shuffle_pd((__m128d)temp1, (__m128d)temp3, 1);
    temp2 = _mm_aeskeygenassist_si128(temp3, 0x20);
    key_192_assist(&temp1, &temp2, &temp3);
    key_schedule[9] = temp1;
    key_schedule[10] = temp3;
    temp2 = _mm_aeskeygenassist_si128(temp3, 0x40);
    key_192_assist(&temp1, &temp2, &temp3);
    key_schedule[10] = (__m128i)_mm_shuffle_pd((__m128d)key_schedule[10], (__m128d)temp1, 0);
    key_schedule[11] = (__m128i)_mm_shuffle_pd((__m128d)temp1, (__m128d)temp3, 1);
    temp2 = _mm_aeskeygenassist_si128(temp3, 0x80);
    key_192_assist(&temp1, &temp2, &temp3);
    key_schedule[12] = temp1;
}

// KEY_256_ASSIST_1 of Figure 26: temp2 = AESKEYGENASSIST(w[i-4..i-1], Rcon)
// shuffled with 0xff, dword 3, RotWord(SubWord(w[i-1])) XOR Rcon, as for
// AES-128. Makes w[i..i+3] for i mod 8 = 0.
static void key_256_assist_1(__m128i* temp1, __m128i* temp2) {
    __m128i temp4;
    *temp2 = _mm_shuffle_epi32(*temp2, 0xff);
    temp4 = _mm_slli_si128(*temp1, 0x4);
    *temp1 = _mm_xor_si128(*temp1, temp4);
    temp4 = _mm_slli_si128(temp4, 0x4);
    *temp1 = _mm_xor_si128(*temp1, temp4);
    temp4 = _mm_slli_si128(temp4, 0x4);
    *temp1 = _mm_xor_si128(*temp1, temp4);
    *temp1 = _mm_xor_si128(*temp1, *temp2);
}

// KEY_256_ASSIST_2 of Figure 26: AESKEYGENASSIST(w[i-4..i-1], 0x0) shuffled
// with 0xaa, dword 2, SubWord(w[i-1]) without RotWord and Rcon. Makes
// w[i..i+3] for i mod 8 = 4.
static void key_256_assist_2(__m128i* temp1, __m128i* temp3) {
    __m128i temp2, temp4;
    temp4 = _mm_aeskeygenassist_si128(*temp1, 0x0);
    temp2 = _mm_shuffle_epi32(temp4, 0xaa);
    temp4 = _mm_slli_si128(*temp3, 0x4);
    *temp3 = _mm_xor_si128(*temp3, temp4);
    temp4 = _mm_slli_si128(temp4, 0x4);
    *temp3 = _mm_xor_si128(*temp3, temp4);
    temp4 = _mm_slli_si128(temp4, 0x4);
    *temp3 = _mm_xor_si128(*temp3, temp4);
    *temp3 = _mm_xor_si128(*temp3, temp2);
}

// AES_256_Key_Expansion of Figure 26.
static void aes_256_key_expansion(const unsigned char* userkey, __m128i* key_schedule) {
    __m128i temp1, temp2, temp3;
    temp1 = _mm_loadu_si128((__m128i*)userkey);
    temp3 = _mm_loadu_si128((__m128i*)(userkey + 16));
    key_schedule[0] = temp1;
    key_schedule[1] = temp3;
    temp2 = _mm_aeskeygenassist_si128(temp3, 0x01);
    key_256_assist_1(&temp1, &temp2);
    key_schedule[2] = temp1;
    key_256_assist_2(&temp1, &temp3);
    key_schedule[3] = temp3;
    temp2 = _mm_aeskeygenassist_si128(temp3, 0x02);
    key_256_assist_1(&temp1, &temp2);
    key_schedule[4] = temp1;
    key_256_assist_2(&temp1, &temp3);
    key_schedule[5] = temp3;
    temp2 = _mm_aeskeygenassist_si128(temp3, 0x04);
    key_256_assist_1(&temp1, &temp2);
    key_schedule[6] = temp1;
    key_256_assist_2(&temp1, &temp3);
    key_schedule[7] = temp3;
    temp2 = _mm_aeskeygenassist_si128(temp3, 0x08);
    key_256_assist_1(&temp1, &temp2);
    key_schedule[8] = temp1;
    key_256_assist_2(&temp1, &temp3);
    key_schedule[9] = temp3;
    temp2 = _mm_aeskeygenassist_si128(temp3, 0x10);
    key_256_assist_1(&temp1, &temp2);
    key_schedule[10] = temp1;
    key_256_assist_2(&temp1, &temp3);
    key_schedule[11] = temp3;
    temp2 = _mm_aeskeygenassist_si128(temp3, 0x20);
    key_256_assist_1(&temp1, &temp2);
    key_schedule[12] = temp1;
    key_256_assist_2(&temp1, &temp3);
    key_schedule[13] = temp3;
    temp2 = _mm_aeskeygenassist_si128(temp3, 0x40);
    key_256_assist_1(&temp1, &temp2);
    key_schedule[14] = temp1;
}

static std::string groups(const block& b) {
    std::string s;
    for (int g = 0; g < 4; ++g)
        s += aes::to_hex(&b[4 * g], 4) + (g < 3 ? " " : "");
    return s;
}

static std::string dwords(__m128i x) {
    std::uint32_t d[4];
    std::memcpy(d, &x, 16);
    char buf[40];
    std::snprintf(buf, sizeof buf, "%08x %08x %08x %08x", d[3], d[2], d[1], d[0]);
    return buf;
}

static block random_block(std::mt19937& rng) {
    block b;
    for (auto& x : b)
        x = static_cast<std::uint8_t>(rng());
    return b;
}

int main() {
    unsigned a = 0, b = 0, c = 0, d = 0;
    __get_cpuid(1, &a, &b, &c, &d);
    std::printf("CPUID.01H:ECX bit 25 (AESNI) = %u, bit 9 (SSSE3) = %u\n", (c >> 25) & 1, (c >> 9) & 1);

    // 2. AES-128 key expansion, FIPS 197 C.1 key.
    const auto key = aes::from_hex("000102030405060708090a0b0c0d0e0f");
    aes lib(key.data(), 16);
    __m128i rk[11];
    rk[0] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(key.data()));
    rk[1] = expand(rk[0], _mm_aeskeygenassist_si128(rk[0], 0x01));
    rk[2] = expand(rk[1], _mm_aeskeygenassist_si128(rk[1], 0x02));
    rk[3] = expand(rk[2], _mm_aeskeygenassist_si128(rk[2], 0x04));
    rk[4] = expand(rk[3], _mm_aeskeygenassist_si128(rk[3], 0x08));
    rk[5] = expand(rk[4], _mm_aeskeygenassist_si128(rk[4], 0x10));
    rk[6] = expand(rk[5], _mm_aeskeygenassist_si128(rk[5], 0x20));
    rk[7] = expand(rk[6], _mm_aeskeygenassist_si128(rk[6], 0x40));
    rk[8] = expand(rk[7], _mm_aeskeygenassist_si128(rk[7], 0x80));
    rk[9] = expand(rk[8], _mm_aeskeygenassist_si128(rk[8], 0x1b));
    rk[10] = expand(rk[9], _mm_aeskeygenassist_si128(rk[9], 0x36));
    int equal = 0;
    for (int r = 0; r <= 10; ++r)
        equal += store(rk[r]) == lib.round_key(r);
    std::printf("C.1 key: %d of 11 round keys from AESKEYGENASSIST equal round_key(r)\n", equal);

    // AES-192 and AES-256 key expansion, FIPS 197 C.2 and C.3 keys. The
    // buffer has 32 bytes because Figure 25 reads 16 bytes at offset 16.
    const auto key32 = aes::from_hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const aes lib192(key32.data(), 24), lib256(key32.data(), 32);
    __m128i rk192[13], rk256[15];
    aes_192_key_expansion(key32.data(), rk192);
    aes_256_key_expansion(key32.data(), rk256);
    equal = 0;
    for (int r = 0; r <= 12; ++r)
        equal += store(rk192[r]) == lib192.round_key(r);
    std::printf("C.2 key: %d of 13 round keys from AESKEYGENASSIST equal round_key(r)\n", equal);
    equal = 0;
    for (int r = 0; r <= 14; ++r)
        equal += store(rk256[r]) == lib256.round_key(r);
    std::printf("C.3 key: %d of 15 round keys from AESKEYGENASSIST equal round_key(r)\n", equal);

    // AESKEYGENASSIST on round key 0 of the FIPS 197 A.1 key.
    const auto key_a1 = aes::from_hex("2b7e151628aed2a6abf7158809cf4f3c");
    aes::key_row row4{};
    aes lib_a1;
    lib_a1.on_key_word = [&](const aes::key_row& r) { if (r.i == 4) row4 = r; };
    lib_a1.set_key(key_a1.data(), 16);
    const __m128i k0 = load(lib_a1.round_key(0));
    const __m128i ka = _mm_aeskeygenassist_si128(k0, 0x01);
    const block kb = store(ka);
    const std::uint32_t w3 = lib_a1.w()[3];
    const std::uint32_t expect_words[4] = {0, 0, aes::sub_word(w3), row4.after_xor_rcon};
    const block expect = aes::to_block(expect_words);
    std::printf("A.1 round key 0, dwords 3..0: %s\n", dwords(k0).c_str());
    std::printf("AESKEYGENASSIST(imm8=0x01), dwords 3..0: %s\n", dwords(ka).c_str());
    std::printf("  same 16 bytes in memory order: %s\n", groups(kb).c_str());
    std::printf("  bytes 8..11  = SubWord(w[3] = %08x) = %08x: %s\n", w3, aes::sub_word(w3),
                std::equal(&kb[8], &kb[12], &expect[8]) ? "yes" : "no");
    std::printf("  bytes 12..15 = A.1 i=4 after SubWord %08x XOR Rcon = %08x: %s\n", row4.after_sub_word,
                row4.after_xor_rcon, std::equal(&kb[12], &kb[16], &expect[12]) ? "yes" : "no");

    // 3. Encrypt the C.1 plaintext; start[r] is the state at the start of round r.
    block start[11];
    lib.on_step = [&](int r, const char* name, const block& s) { if (!std::strcmp(name, "start")) start[r] = s; };
    const block plain = aes::load(aes::from_hex("00112233445566778899aabbccddeeff").data());
    const block cipher = lib.encrypt(plain);
    const block fips_cipher = aes::load(aes::from_hex("69c4e0d86a7b0430d8cdb78070b4c55a").data());
    lib.on_step = nullptr;
    __m128i s = _mm_xor_si128(load(plain), rk[0]);
    equal = 0;
    for (int r = 1; r <= 9; ++r) {
        s = _mm_aesenc_si128(s, rk[r]);
        equal += store(s) == start[r + 1];
        if (r == 1)
            std::printf("C.1 state after first AESENC: %s\n", aes::to_hex(store(s)).c_str());
    }
    s = _mm_aesenclast_si128(s, rk[10]);
    std::printf("  %d of 9 AESENC results equal start of the next round\n", equal);
    std::printf("  AESENCLAST result: %s, equal to C.1 output and encrypt(): %s\n", aes::to_hex(store(s)).c_str(),
                store(s) == fips_cipher && store(s) == cipher ? "yes" : "no");

    // 4. One AESENC / AESENCLAST against the aes.hpp steps in Intel's order.
    std::mt19937 rng(197);
    const int n = 100000;
    int enc_equal = 0, last_equal = 0;
    for (int i = 0; i < n; ++i) {
        const block x = random_block(rng), k = random_block(rng);
        std::uint32_t kw[4];
        for (int j = 0; j < 4; ++j)
            kw[j] = std::uint32_t(k[4 * j]) << 24 | k[4 * j + 1] << 16 | k[4 * j + 2] << 8 | k[4 * j + 3];
        block y = x;
        aes::shift_rows(y);
        aes::sub_bytes(y);
        block z = y;
        aes::mix_columns(y);
        aes::add_round_key(y, kw);
        aes::add_round_key(z, kw);
        enc_equal += store(_mm_aesenc_si128(load(x), load(k))) == y;
        last_equal += store(_mm_aesenclast_si128(load(x), load(k))) == z;
    }
    std::printf("Random state and key: AESENC = shift_rows, sub_bytes, mix_columns, add_round_key: %d of %d\n",
                enc_equal, n);
    std::printf("  AESENCLAST = the same without mix_columns: %d of %d\n", last_equal, n);

    // 5. Decrypt C.1 with the equivalent inverse cipher; istart[r] from decrypt_equivalent().
    block istart[11];
    lib.on_step = [&](int r, const char* name, const block& t) { if (!std::strcmp(name, "istart")) istart[r] = t; };
    const block back = lib.decrypt_equivalent(cipher);
    lib.on_step = nullptr;
    __m128i dk[11];
    dk[0] = rk[0];
    dk[10] = rk[10];
    equal = 0;
    for (int r = 1; r <= 9; ++r) {
        dk[r] = _mm_aesimc_si128(rk[r]);
        equal += store(dk[r]) == words(lib.dw(), r);
    }
    std::printf("C.1 decrypt: AESIMC(round key r) equals dw() round r: %d of 9 (r = 1..9)\n", equal);
    s = _mm_xor_si128(load(cipher), dk[10]);
    equal = 0;
    for (int r = 1; r <= 9; ++r) {
        s = _mm_aesdec_si128(s, dk[10 - r]);
        equal += store(s) == istart[r + 1];
        if (r == 1)
            std::printf("  state after first AESDEC: %s\n", aes::to_hex(store(s)).c_str());
    }
    s = _mm_aesdeclast_si128(s, dk[0]);
    std::printf("  %d of 9 AESDEC results equal istart of the next round\n", equal);
    std::printf("  AESDECLAST result: %s, equal to C.1 plaintext and decrypt_equivalent(): %s\n",
                aes::to_hex(store(s)).c_str(), store(s) == plain && store(s) == back ? "yes" : "no");

    // 6. Whole blocks, every key size, round keys taken from aes.hpp.
    for (int len : {16, 24, 32}) {
        int enc_ok = 0, dec_ok = 0;
        for (int i = 0; i < n; ++i) {
            std::uint8_t kbytes[32];
            for (auto& x : kbytes)
                x = static_cast<std::uint8_t>(rng());
            const aes k(kbytes, len);
            const int nr = k.rounds();
            const block p = random_block(rng);
            __m128i e = _mm_xor_si128(load(p), load(k.round_key(0)));
            for (int r = 1; r < nr; ++r)
                e = _mm_aesenc_si128(e, load(k.round_key(r)));
            e = _mm_aesenclast_si128(e, load(k.round_key(nr)));
            enc_ok += store(e) == k.encrypt(p);
            __m128i t = _mm_xor_si128(e, load(words(k.dw(), nr)));
            for (int r = nr - 1; r >= 1; --r)
                t = _mm_aesdec_si128(t, load(words(k.dw(), r)));
            t = _mm_aesdeclast_si128(t, load(words(k.dw(), 0)));
            dec_ok += store(t) == k.decrypt(store(e));
        }
        std::printf("AES-%d, %d random keys and blocks: encrypt equal %d, decrypt equal %d\n", len * 8, n, enc_ok,
                    dec_ok);
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -maes aesni.cpp -o aesni && ./aesni
# -> CPUID.01H:ECX bit 25 (AESNI) = 1, bit 9 (SSSE3) = 1
# -> C.1 key: 11 of 11 round keys from AESKEYGENASSIST equal round_key(r)
# -> C.2 key: 13 of 13 round keys from AESKEYGENASSIST equal round_key(r)
# -> C.3 key: 15 of 15 round keys from AESKEYGENASSIST equal round_key(r)
# -> A.1 round key 0, dwords 3..0: 3c4fcf09 8815f7ab a6d2ae28 16157e2b
# -> AESKEYGENASSIST(imm8=0x01), dwords 3..0: 01eb848b eb848a01 3424b5e5 24b5e434
# ->   same 16 bytes in memory order: 34e4b524 e5b52434 018a84eb 8b84eb01
# ->   bytes 8..11  = SubWord(w[3] = 09cf4f3c) = 018a84eb: yes
# ->   bytes 12..15 = A.1 i=4 after SubWord 8a84eb01 XOR Rcon = 8b84eb01: yes
# -> C.1 state after first AESENC: 89d810e8855ace682d1843d8cb128fe4
# ->   9 of 9 AESENC results equal start of the next round
# ->   AESENCLAST result: 69c4e0d86a7b0430d8cdb78070b4c55a, equal to C.1 output and encrypt(): yes
# -> Random state and key: AESENC = shift_rows, sub_bytes, mix_columns, add_round_key: 100000 of 100000
# ->   AESENCLAST = the same without mix_columns: 100000 of 100000
# -> C.1 decrypt: AESIMC(round key r) equals dw() round r: 9 of 9 (r = 1..9)
# ->   state after first AESDEC: 54d990a16ba09ab596bbf40ea111702f
# ->   9 of 9 AESDEC results equal istart of the next round
# ->   AESDECLAST result: 00112233445566778899aabbccddeeff, equal to C.1 plaintext and decrypt_equivalent(): yes
# -> AES-128, 100000 random keys and blocks: encrypt equal 100000, decrypt equal 100000
# -> AES-192, 100000 random keys and blocks: encrypt equal 100000, decrypt equal 100000
# -> AES-256, 100000 random keys and blocks: encrypt equal 100000, decrypt equal 100000
```

</details>

- **Dòng 1**: CPU có AES-NI (bit 25) và SSSE3 (bit 9). Mục 10.3 cần bit SSSE3 vì bản cài vpaes của OpenSSL dùng nó.
- **Dòng 2-4**: khóa vòng sinh bằng AESKEYGENASSIST trùng khóa vòng của thư viện ở cả ba độ dài khóa, tức 11, 13 và 15 khóa vòng.
- **Dòng 5-9** dùng khóa của phụ lục A.1. Dòng 5 in khóa vòng 0 theo dword, dword cao nhất trước: $X_3$ = `3c4fcf09` là $w[3]$ = `09cf4f3c` đọc theo little-endian. Viết lại 16 byte kết quả theo thứ tự bộ nhớ, byte 8 tới 11 là $\mathrm{SubWord}(w[3])$ = `018a84eb`. Byte 12 tới 15 là `8b84eb01`, đúng giá trị sau XOR Rcon ở hàng 4 của bảng A.1 (mục 6).
- **Dòng 10-12**: trạng thái sau AESENC đầu tiên, `89d810e8...`, là dòng `round[ 2].start` của C.1. Kết quả của AESENC thứ $r$ trùng trạng thái đầu vòng $r + 1$ ở cả 9 lệnh, và AESENCLAST cho đúng bản mã của C.1.
- **Dòng 13-14**: trên 100000 trạng thái và khóa ngẫu nhiên, một AESENC bằng ShiftRows, SubBytes, MixColumns rồi AddRoundKey của thư viện, và AESENCLAST bằng các phép đó trừ MixColumns.
- **Dòng 15-18**: AESIMC của khóa vòng 1 tới 9 trùng $dw$ của thư viện. Trạng thái sau AESDEC đầu tiên, `54d990a1...`, là dòng `round[ 2].istart` của phần giải mã tương đương trong C.1.
- **Ba dòng cuối**: với cả ba độ dài khóa, AES-NI dùng khóa vòng của thư viện cho cùng bản mã và cùng bản rõ với thư viện trên 100000 block.

### 10.2. Độ trễ và thông lượng

Độ trễ (latency) của một lệnh là số chu kỳ lệnh sau phải chờ khi cần kết quả của nó. Thông lượng (throughput) là số lệnh CPU bắt đầu được mỗi chu kỳ khi các lệnh không phụ thuộc nhau. Mã hóa một block là chuỗi 10 lệnh AES nối tiếp nhau, nên chỉ có độ trễ quyết định tốc độ. Mã hóa nhiều block độc lập thì CPU xen các chuỗi vào nhau, và thông lượng quyết định tốc độ.

Chương trình dưới đây đo cả hai theo cách ở [sha256.md](../../hash/sha/sha256/sha256.md) mục 9.1 và 9.4. Trên máy đo, `perf_event_paranoid` bằng 4, nên user không có quyền root không đọc được bộ đếm chu kỳ của `perf` (sha256.md mục 9.1). Vì vậy chương trình đổi thời gian ra chu kỳ bằng một chuỗi lệnh `xor` phụ thuộc nhau, chạy ngay trước và ngay sau mỗi phép đo. Bullet đầu tiên sau Output cho thấy mỗi lệnh `xor` tốn một chu kỳ, sai số dưới 1%. Mỗi số là trung vị của 9 lần đo, kèm min và max. Chương trình chạy trên CPU 2, một luồng của P-core, rồi trên CPU 12, một E-core. Trên P-core, nó in mức bận của CPU 1, luồng còn lại của cùng core, trong suốt lần chạy. Chương trình làm bốn việc:

1. Với $k$ từ 1 tới 12 chuỗi lệnh AESENC độc lập chạy xen nhau, nó đo số chu kỳ trung bình mỗi lệnh. $k = 1$ cho độ trễ. Tăng $k$ tới khi số chu kỳ mỗi lệnh không giảm nữa thì được nghịch đảo của thông lượng. Nó đo thêm AESENCLAST, AESDEC, và một chuỗi AESENC có thêm 3 lệnh AESENC không phụ thuộc chuỗi ở mỗi bước.
2. Nó mã hóa AES-128 bằng intrinsic theo hai cách. Cách serial XOR mỗi block bản rõ với bản mã của block trước rồi mới mã hóa, như CBC, nên block sau phải chờ block trước. Cách 8 block xen kẽ mã hóa 8 block độc lập cùng lúc, từng vòng một, như ECB hay CTR. Kết quả được so với thư viện trước khi đo.
3. Để tách chi phí của cách serial, nó đo bản serial đã unroll vòng lặp qua các vòng. Nó cũng đo ba chuỗi lệnh viết bằng asm trên một thanh ghi: chuỗi phụ thuộc của đúng một block serial, chuỗi đó bỏ hai lệnh `pxor`, và chuỗi các cặp `aesenc`, `pxor`.
4. Cuối cùng nó in tốc độ của chuỗi `xor` qua mọi lần đo.

<details>
<summary>Code</summary>

```cpp
// Latency and throughput of AESENC, AESENCLAST and AESDEC in core cycles, and
// the cost of whole AES-128 blocks. Each measurement is timed against a chain
// of dependent xor instructions (about one cycle each) run right before and
// after it, so a change of clock speed cancels out. k chains: each loop
// iteration applies the instruction 24 times (25 for k = 5), in turn to k
// registers, so k independent dependency chains run side by side. Like
// OpenSSL's AES-NI code, the round key is loaded into a register (xmm0) before
// each group of k instructions. Blocks: a 16 KiB buffer is encrypted with
// AES-128 either serially (CBC: each block's input needs the previous block's
// output) or 8 independent blocks at a time, interleaved round by round (ECB).
// The serial cost is then split up with asm chains on one register. Median of
// 9 measurements. A dec/jnz loop, which cannot run faster than one iteration
// per cycle, checks the reference; the xor rate of all reference runs bounds
// it from the other side. Also reports how busy the other hardware thread of
// the same core was during the whole run.
//   g++ -std=c++17 -O2 -Wall -Wextra -maes aesenc.cpp -o aesenc && taskset -c 2 ./aesenc
#include "code/aes.hpp"
#include <sched.h>
#include <wmmintrin.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using clk = std::chrono::steady_clock;
static double since(clk::time_point t0) { return std::chrono::duration<double>(clk::now() - t0).count(); }
const long iters = 12000000;  // 8 xor or 8 dec/jnz per iteration
static std::vector<double> xor_rate;  // xor instructions per second, every reference run

static double xor_chain() {
    long c = iters, x = 1, y = 3;
    const auto t0 = clk::now();
    asm volatile("1:\n\t.rept 8\n\txor %2, %1\n\t.endr\n\tdec %0\n\tjnz 1b" : "+r"(c), "+r"(x) : "r"(y));
    const double t = since(t0);
    xor_rate.push_back(8 * iters / t);
    return t;
}

static double dec_loop() {
    long c = 8 * iters;
    const auto t0 = clk::now();
    asm volatile("1: dec %0\n\tjnz 1b" : "+r"(c));
    return since(t0);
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

alignas(16) static std::uint8_t key_mem[16];

#define XMM "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12"

// 8 * iters / (REPS * K) iterations of REPS groups of K instructions: as many
// instructions as the xor chain has xors. REPS * K is 24, except for k = 5,
// which uses 25 (8 * iters is a multiple of 25, so the count stays exact).
#define AES_LOOP(INSN, REGS, REPS, K)                                                                     \
    [] {                                                                                                  \
        long c = 8 * iters / (REPS * K);                                                                  \
        const auto t0 = clk::now();                                                                       \
        asm volatile("1:\n\t.rept " #REPS "\n\tmovdqa (%1), %%xmm0\n\t.irp r," REGS "\n\t" INSN           \
                     " %%xmm0, %%xmm\\r\n\t.endr\n\t.endr\n\tdec %0\n\tjnz 1b"                            \
                     : "+r"(c) : "r"(key_mem) : XMM);                                                     \
        return since(t0);                                                                                 \
    }

struct test { const char* name; int k; double (*run)(); };
const test tests[] = {
    {"AESENC", 1, AES_LOOP("aesenc", "1", 24, 1)},
    {"AESENC", 2, AES_LOOP("aesenc", "1,2", 12, 2)},
    {"AESENC", 3, AES_LOOP("aesenc", "1,2,3", 8, 3)},
    {"AESENC", 4, AES_LOOP("aesenc", "1,2,3,4", 6, 4)},
    {"AESENC", 5, AES_LOOP("aesenc", "1,2,3,4,5", 5, 5)},
    {"AESENC", 6, AES_LOOP("aesenc", "1,2,3,4,5,6", 4, 6)},
    {"AESENC", 8, AES_LOOP("aesenc", "1,2,3,4,5,6,7,8", 3, 8)},
    {"AESENC", 12, AES_LOOP("aesenc", "1,2,3,4,5,6,7,8,9,10,11,12", 2, 12)},
    {"AESENCLAST", 1, AES_LOOP("aesenclast", "1", 24, 1)},
    {"AESENCLAST", 8, AES_LOOP("aesenclast", "1,2,3,4,5,6,7,8", 3, 8)},
    {"AESDEC", 1, AES_LOOP("aesdec", "1", 24, 1)},
    {"AESDEC", 8, AES_LOOP("aesdec", "1,2,3,4,5,6,7,8", 3, 8)},
};

// One chain on xmm1 plus 3 AESENC per step that do not depend on it: the VEX
// form vaesenc writes xmm2 from xmm0 alone. 4 AES instructions per step, the
// same load as k = 4, but only one dependency chain. 8 * iters steps.
static double one_chain_plus_3() {
    long c = 8 * iters / 24;
    const auto t0 = clk::now();
    asm volatile("1:\n\t.rept 24\n\tmovdqa (%1), %%xmm0\n\taesenc %%xmm0, %%xmm1\n\t.rept 3\n\t"
                 "vaesenc %%xmm0, %%xmm0, %%xmm2\n\t.endr\n\t.endr\n\tdec %0\n\tjnz 1b"
                 : "+r"(c) : "r"(key_mem) : XMM);
    return since(t0);
}

// Chains on xmm1 alone, the key reloaded into xmm0 before every instruction as
// in AES_LOOP. N units (blocks or pairs) per loop iteration, 8 * iters / 24
// iterations; dec/jnz is not on the chain.
#define CHAIN(BODY, N)                                                                                    \
    [] {                                                                                                  \
        long c = 8 * iters / 24;                                                                          \
        const auto t0 = clk::now();                                                                       \
        asm volatile("1:\n\t.rept " #N "\n\t" BODY "\n\t.endr\n\tdec %0\n\tjnz 1b"                        \
                     : "+r"(c) : "r"(key_mem) : XMM);                                                     \
        return since(t0);                                                                                 \
    }
#define KEY(INSN) "movdqa (%1), %%xmm0\n\t" INSN " %%xmm0, %%xmm1\n\t"

struct chain { const char* name; const char* unit; int n; double (*run)(); };
const chain chains[] = {
    {"pxor, pxor, 9 aesenc, aesenclast", "block", 2,
     CHAIN(KEY("pxor") KEY("pxor") ".rept 9\n\t" KEY("aesenc") ".endr\n\t" KEY("aesenclast"), 2)},
    {"9 aesenc, aesenclast", "block", 2, CHAIN(".rept 9\n\t" KEY("aesenc") ".endr\n\t" KEY("aesenclast"), 2)},
    {"aesenc, pxor", "pair", 12, CHAIN(KEY("aesenc") KEY("pxor"), 12)},
};

static __m128i rk[11];  // AES-128 round keys, bytes in FIPS 197 order
static volatile std::uint8_t sink;  // keeps the encryption from being optimized away

static __m128i load(const std::uint8_t* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); }
static void store(std::uint8_t* p, __m128i x) { _mm_storeu_si128(reinterpret_cast<__m128i*>(p), x); }

static void cbc(std::uint8_t* buf, std::size_t n) {
    __m128i x = _mm_setzero_si128();
    for (std::size_t i = 0; i < n; i += 16) {
        x = _mm_xor_si128(_mm_xor_si128(x, load(buf + i)), rk[0]);
        for (int r = 1; r < 10; ++r) x = _mm_aesenc_si128(x, rk[r]);
        x = _mm_aesenclast_si128(x, rk[10]);
        store(buf + i, x);
    }
}

// cbc() with the round loop unrolled: no add/cmp/jne between the rounds.
static void cbc_unrolled(std::uint8_t* buf, std::size_t n) {
    __m128i x = _mm_setzero_si128();
    for (std::size_t i = 0; i < n; i += 16) {
        x = _mm_xor_si128(_mm_xor_si128(x, load(buf + i)), rk[0]);
#pragma GCC unroll 9
        for (int r = 1; r < 10; ++r) x = _mm_aesenc_si128(x, rk[r]);
        x = _mm_aesenclast_si128(x, rk[10]);
        store(buf + i, x);
    }
}

// Fully unrolled, so the 8 blocks stay in registers like in OpenSSL.
static void ecb8(std::uint8_t* buf, std::size_t n) {
    for (std::size_t i = 0; i < n; i += 128) {
        __m128i x[8];
#pragma GCC unroll 8
        for (int j = 0; j < 8; ++j) x[j] = _mm_xor_si128(load(buf + i + 16 * j), rk[0]);
#pragma GCC unroll 9
        for (int r = 1; r < 10; ++r)
#pragma GCC unroll 8
            for (int j = 0; j < 8; ++j) x[j] = _mm_aesenc_si128(x[j], rk[r]);
#pragma GCC unroll 8
        for (int j = 0; j < 8; ++j) store(buf + i + 16 * j, _mm_aesenclast_si128(x[j], rk[10]));
    }
}

int main() {
    const std::vector<int> sib = siblings();
    std::vector<std::pair<long, long>> before;
    for (int c : sib) before.push_back(ticks(c));

    xor_chain();  // warm-up: the core is still leaving its idle clock, not counted
    xor_rate.clear();
    std::vector<double> d;
    for (int i = 0; i < 9; ++i) {
        const double x0 = xor_chain();
        const double t = dec_loop();
        d.push_back(t / ((x0 + xor_chain()) / 2));
    }
    std::sort(d.begin(), d.end());
    std::printf("check: one dec/jnz iteration = %.2f xor (expected 1)\n", d[4]);
    for (const test& tc : tests) {
        std::vector<double> v;
        for (int i = 0; i < 9; ++i) {
            const double x0 = xor_chain();
            const double t = tc.run();
            v.push_back(t / ((x0 + xor_chain()) / 2));
        }
        std::sort(v.begin(), v.end());
        std::printf("%-10s k=%2d: %.2f cycles/instruction (median of 9, min %.2f, max %.2f)\n", tc.name, tc.k, v[4],
                    v[0], v[8]);
    }
    {
        std::vector<double> v;
        for (int i = 0; i < 9; ++i) {
            const double x0 = xor_chain();
            const double t = one_chain_plus_3();
            v.push_back(t / ((x0 + xor_chain()) / 2));
        }
        std::sort(v.begin(), v.end());
        std::printf("AESENC     k= 1 plus 3 independent AESENC per step: %.2f cycles/step (median of 9, min %.2f, max %.2f)\n",
                    v[4], v[0], v[8]);
    }

    std::uint8_t key[16];
    for (int i = 0; i < 16; ++i) key[i] = static_cast<std::uint8_t>(i);
    const aes a(key, 16);
    for (int r = 0; r <= 10; ++r) rk[r] = load(a.round_key(r).data());
    std::vector<std::uint8_t> buf(16384), ref(16384);
    for (std::size_t i = 0; i < buf.size(); ++i) buf[i] = static_cast<std::uint8_t>(i * 7);
    for (std::size_t i = 0; i < buf.size(); i += 16) a.encrypt(buf.data() + i, ref.data() + i);
    ecb8(buf.data(), buf.size());
    std::printf("check: ECB output equals aes.hpp encrypt() for all 1024 blocks: %s\n", buf == ref ? "yes" : "no");

    const std::size_t blocks = buf.size() / 16;
    const struct { const char* name; void (*run)(std::uint8_t*, std::size_t); int passes; } modes[] = {
        {"serial (CBC):", cbc, 3000}, {"serial, unrolled:", cbc_unrolled, 3000}, {"8 interleaved:", ecb8, 15000}};
    for (const auto& m : modes) {
        std::vector<double> v;
        for (int i = 0; i < 9; ++i) {
            const double x0 = xor_chain();
            const auto t0 = clk::now();
            for (int p = 0; p < m.passes; ++p) m.run(buf.data(), buf.size());
            const double t = since(t0);
            v.push_back(t / ((x0 + xor_chain()) / 2) * 8 * iters / (m.passes * blocks));
        }
        std::sort(v.begin(), v.end());
        std::printf("%-17s %.1f cycles/block = %.2f cycles/byte (median of 9, min %.1f, max %.1f cycles/block)\n", m.name,
                    v[4], v[4] / 16, v[0], v[8]);
    }
    for (const chain& ch : chains) {
        std::vector<double> v;
        for (int i = 0; i < 9; ++i) {
            const double x0 = xor_chain();
            const double t = ch.run();
            v.push_back(t / ((x0 + xor_chain()) / 2) * 24 / ch.n);
        }
        std::sort(v.begin(), v.end());
        std::printf("chain %s: %.1f cycles/%s (median of 9, min %.1f, max %.1f)\n", ch.name, v[4], ch.unit, v[0], v[8]);
    }
    sink = buf[0];

    std::sort(xor_rate.begin(), xor_rate.end());
    std::printf("xor reference, all %zu runs: %.2f G xor/s (median, min %.2f, max %.2f)\n", xor_rate.size(),
                xor_rate[xor_rate.size() / 2] / 1e9, xor_rate.front() / 1e9, xor_rate.back() / 1e9);
    for (std::size_t i = 0; i < sib.size(); ++i) {
        const auto after = ticks(sib[i]);
        std::printf("cpu%d busy %.1f%% during the run\n", sib[i],
                    100.0 * (after.first - before[i].first) / std::max(1L, after.second - before[i].second));
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -maes aesenc.cpp -o aesenc
cat /sys/devices/system/cpu/cpu2/cpufreq/cpuinfo_max_freq /sys/devices/system/cpu/cpu12/cpufreq/cpuinfo_max_freq
# -> 5000000
# -> 3800000
taskset -c 2 ./aesenc
# -> check: one dec/jnz iteration = 1.01 xor (expected 1)
# -> AESENC     k= 1: 2.95 cycles/instruction (median of 9, min 2.94, max 2.98)
# -> AESENC     k= 2: 1.51 cycles/instruction (median of 9, min 1.50, max 1.53)
# -> AESENC     k= 3: 1.02 cycles/instruction (median of 9, min 1.02, max 1.05)
# -> AESENC     k= 4: 0.79 cycles/instruction (median of 9, min 0.77, max 0.80)
# -> AESENC     k= 5: 0.67 cycles/instruction (median of 9, min 0.67, max 0.68)
# -> AESENC     k= 6: 0.53 cycles/instruction (median of 9, min 0.51, max 0.57)
# -> AESENC     k= 8: 0.52 cycles/instruction (median of 9, min 0.51, max 0.54)
# -> AESENC     k=12: 0.52 cycles/instruction (median of 9, min 0.51, max 0.54)
# -> AESENCLAST k= 1: 2.97 cycles/instruction (median of 9, min 2.93, max 2.98)
# -> AESENCLAST k= 8: 0.52 cycles/instruction (median of 9, min 0.51, max 0.54)
# -> AESDEC     k= 1: 2.97 cycles/instruction (median of 9, min 2.96, max 2.99)
# -> AESDEC     k= 8: 0.52 cycles/instruction (median of 9, min 0.50, max 0.54)
# -> AESENC     k= 1 plus 3 independent AESENC per step: 3.04 cycles/step (median of 9, min 3.01, max 3.09)
# -> check: ECB output equals aes.hpp encrypt() for all 1024 blocks: yes
# -> serial (CBC):     34.2 cycles/block = 2.14 cycles/byte (median of 9, min 33.8, max 34.4 cycles/block)
# -> serial, unrolled: 33.8 cycles/block = 2.11 cycles/byte (median of 9, min 33.1, max 34.5 cycles/block)
# -> 8 interleaved:    5.3 cycles/block = 0.33 cycles/byte (median of 9, min 5.1, max 5.4 cycles/block)
# -> chain pxor, pxor, 9 aesenc, aesenclast: 33.8 cycles/block (median of 9, min 33.3, max 34.0)
# -> chain 9 aesenc, aesenclast: 29.6 cycles/block (median of 9, min 29.1, max 29.7)
# -> chain aesenc, pxor: 6.0 cycles/pair (median of 9, min 5.8, max 6.0)
# -> xor reference, all 360 runs: 4.83 G xor/s (median, min 4.54, max 4.97)
# -> cpu1 busy 0.5% during the run
taskset -c 12 ./aesenc
# -> check: one dec/jnz iteration = 1.00 xor (expected 1)
# -> AESENC     k= 1: 2.99 cycles/instruction (median of 9, min 2.98, max 3.27)
# -> AESENC     k= 2: 1.50 cycles/instruction (median of 9, min 1.33, max 1.72)
# -> AESENC     k= 3: 1.00 cycles/instruction (median of 9, min 0.99, max 1.11)
# -> AESENC     k= 4: 0.95 cycles/instruction (median of 9, min 0.94, max 1.12)
# -> AESENC     k= 5: 0.81 cycles/instruction (median of 9, min 0.68, max 0.82)
# -> AESENC     k= 6: 0.61 cycles/instruction (median of 9, min 0.60, max 0.63)
# -> AESENC     k= 8: 0.54 cycles/instruction (median of 9, min 0.53, max 0.62)
# -> AESENC     k=12: 0.51 cycles/instruction (median of 9, min 0.50, max 0.59)
# -> AESENCLAST k= 1: 3.00 cycles/instruction (median of 9, min 2.71, max 3.31)
# -> AESENCLAST k= 8: 0.55 cycles/instruction (median of 9, min 0.53, max 0.63)
# -> AESDEC     k= 1: 3.00 cycles/instruction (median of 9, min 2.97, max 3.36)
# -> AESDEC     k= 8: 0.54 cycles/instruction (median of 9, min 0.50, max 0.55)
# -> AESENC     k= 1 plus 3 independent AESENC per step: 3.00 cycles/step (median of 9, min 2.63, max 3.04)
# -> check: ECB output equals aes.hpp encrypt() for all 1024 blocks: yes
# -> serial (CBC):     32.9 cycles/block = 2.05 cycles/byte (median of 9, min 32.7, max 36.8 cycles/block)
# -> serial, unrolled: 32.8 cycles/block = 2.05 cycles/byte (median of 9, min 28.8, max 33.7 cycles/block)
# -> 8 interleaved:    5.6 cycles/block = 0.35 cycles/byte (median of 9, min 4.8, max 6.8 cycles/block)
# -> chain pxor, pxor, 9 aesenc, aesenclast: 33.1 cycles/block (median of 9, min 32.8, max 36.6)
# -> chain 9 aesenc, aesenclast: 30.0 cycles/block (median of 9, min 25.7, max 31.9)
# -> chain aesenc, pxor: 5.0 cycles/pair (median of 9, min 4.5, max 5.0)
# -> xor reference, all 360 runs: 3.76 G xor/s (median, min 2.67, max 3.79)
```

</details>

- **Thước đo**: mỗi `dec` cần kết quả của `dec` trước, nên vòng `dec/jnz` không nhanh hơn một lần lặp mỗi chu kỳ. Dòng kiểm đầu tiên ra 1.01 trên P-core và 1.00 trên E-core, nên một lệnh `xor` tốn ít nhất $1 / 1.01 = 0.99$ chu kỳ. Cận trên đến từ xung nhịp. Trên P-core, chuỗi `xor` chạy nhanh nhất 4.97 tỉ lệnh mỗi giây (dòng `xor reference`), còn CPU 2 chạy tối đa 5.0 GHz (`cpuinfo_max_freq`). Vậy một lệnh `xor` tốn nhiều nhất $5.0 / 4.97 = 1.006$ chu kỳ. Trên E-core, cận trên là $3.8 / 3.79 = 1.003$ chu kỳ. Trong lúc đo trên P-core, CPU 1 bận 0.5%.
- **Độ trễ là 3 chu kỳ** trên cả P-core và E-core: AESENC với $k = 1$ tốn 2.95 và 2.99 chu kỳ. AESENCLAST và AESDEC cũng vậy.
- **Thông lượng là hai lệnh mỗi chu kỳ**: từ $k = 8$, mỗi lệnh chỉ còn khoảng 0.5 chu kỳ. Cần ít nhất $3 / 0.5 = 6$ chuỗi độc lập để CPU không phải chờ. Trên P-core, chi phí mỗi lệnh gần $\max(3/k,\ 0.5)$: $k$ = 2, 3, 4, 6 cho 1.51, 1.02, 0.79, 0.53, so với 1.5, 1, 0.75, 0.5 của công thức. Riêng $k = 5$ tốn 0.67 thay vì 0.6.
- **E-core lệch khỏi công thức** ở $k$ = 4, 5, 6: 0.95, 0.81 và 0.61 chu kỳ mỗi lệnh, so với 0.75, 0.6 và 0.5. Tải của đơn vị AES không phải nguyên nhân. Dòng `k= 1 plus 3 independent` chạy 4 lệnh AES mỗi bước, cùng tải như $k = 4$, nhưng chuỗi phụ thuộc duy nhất của nó vẫn tốn 3.00 chu kỳ mỗi bước. Lab không tách được nguyên nhân còn lại của độ lệch này, cũng như của $k = 5$ trên P-core, vì không đọc được bộ đếm phần cứng.
- **Serial**: 34.2 chu kỳ mỗi block trên P-core, tức 2.14 chu kỳ mỗi byte. Chuỗi phụ thuộc của một block có 10 lệnh AES và 2 lệnh `pxor`, với khóa vòng 0 và với block trước. Bản đã unroll và chuỗi asm của đúng một block đều tốn 33.8 chu kỳ, nên vòng lặp, lệnh nạp và lệnh ghi gần như không thêm gì. Riêng 10 lệnh AES tốn 29.6 chu kỳ, bằng 10 lần độ trễ. Trừ thêm 2 chu kỳ của hai lệnh `pxor`, còn dư $33.8 - 29.6 - 2 = 2.2$ chu kỳ. Một cặp `aesenc`, `pxor` phụ thuộc nhau cũng dư $6.0 - 3 - 1 = 2.0$ chu kỳ. Vậy phần dư nằm ở chỗ kết quả đi từ lệnh AES sang `pxor` rồi quay về lệnh AES, và mỗi block có đúng một lần như vậy. Trên E-core, hai phần dư là $33.1 - 30.0 - 2 = 1.1$ và $5.0 - 3 - 1 = 1.0$ chu kỳ. Lab không tách được chiều chuyển nào tốn thêm.
- **8 block xen kẽ**: 5.3 chu kỳ mỗi block trên P-core. 8 block cần 80 lệnh AES, và ở hai lệnh mỗi chu kỳ thì tốn ít nhất 40 chu kỳ, tức 5 chu kỳ mỗi block. Phần còn lại là nạp, ghi block và XOR khóa vòng 0.

Cách xen kẽ nhanh hơn cách serial $34.2 / 5.3 = 6.5$ lần trên P-core và $32.9 / 5.6 = 5.9$ lần trên E-core (lệnh tính ở mục 10.3). Tỉ lệ đó gần với độ trễ chia nghịch đảo thông lượng, $3 / 0.5 = 6$. Đây là lý do CTR và GCM mã hóa nhanh hơn CBC khi có AES-NI. Mỗi block của CTR mã hóa một counter riêng, không chờ block nào, còn CBC mã hóa block sau bằng $E_K(P_j \oplus C_{j-1})$ ([SP 800-38A mục 6.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf#page=17)). [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 7 đo trên chính hai chế độ đó.

### 10.3. Các bản cài của OpenSSL

OpenSSL 3.0.2 có ba bản cài AES cho x86-64 và chọn một bản khi chạy. Macro `AESNI_CAPABLE` kiểm bit 57 của `OPENSSL_ia32cap`, tức bit 25 của ECX ở CPUID leaf 01H. Macro `VPAES_CAPABLE` kiểm bit 41, tức bit 9 của ECX, bit SSSE3 ([aes_platform.h dòng 145-147](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/crypto/aes_platform.h#L145-L147), [OPENSSL_ia32cap(3)](https://www.openssl.org/docs/man3.0/man3/OPENSSL_ia32cap.html)). Với chế độ ECB, thứ tự chọn như sau ([cipher_aes_hw_aesni.inc dòng 82-84](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_hw_aesni.inc#L82-L84), [cipher_aes_hw.c dòng 90-109](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_hw.c#L90-L109)):

1. **AES-NI** nếu có bit 57. Hàm `aesni_ecb_encrypt` mã hóa 8 block mỗi lần lặp trong vòng `.Lecb_enc_loop8` ([aesni-x86_64.pl dòng 618-682](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aesni-x86_64.pl#L618-L682)).
2. **vpaes** nếu có bit 41. Đây là bản cài bằng lệnh vector SSSE3 của Mike Hamburg, mà tác giả mô tả là chạy trong thời gian hằng (constant-time) ([vpaes-x86_64.pl dòng 11-14](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/vpaes-x86_64.pl#L11-L14)).
3. **`AES_encrypt`** trong các trường hợp còn lại. Trên x86-64, hàm này gọi `_x86_64_AES_encrypt_compact`, bản assembly tra một S-box 256 byte ([aes-x86_64.pl dòng 599-659](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aes-x86_64.pl#L599-L659)).

Biến môi trường `OPENSSL_ia32cap` xóa bớt bit để ép OpenSSL dùng bản cài sau. Cú pháp ở [sha256.md](../../hash/sha/sha256/sha256.md) mục 9.5: một phần bắt đầu bằng `~` là mặt nạ các bit cần xóa, phần trước dấu `:` là bit 0-63, phần sau là bit 64-127, và `~0` giữ nguyên bit 64-127. Chương trình dưới đây đo chu kỳ mỗi byte của `EVP_EncryptUpdate` với AES-ECB, không padding, trên buffer 16 KiB. Nó dùng cách đo ở sha256.md mục 9.2: 5 lần chạy, mỗi lần 10 đoạn 50 ms, rồi in trung vị và min-max. Nó cũng in mức bận của CPU 1, luồng còn lại của cùng P-core với CPU 2, và đo `aes::encrypt` của thư viện từng block một.

<details>
<summary>Code</summary>

```cpp
// AES-ECB encryption speed in CPU cycles, for OpenSSL EVP and for
// code/aes.hpp. perf counters are closed to users without root, so the clock
// is read from a chain of dependent xor instructions (about one cycle each),
// timed right before and after every 50 ms slice. Each slice encrypts a 16384
// byte buffer again and again: one EVP_EncryptUpdate() call per pass for
// OpenSSL (key set once, padding off), 1024 encrypt() calls for aes.hpp. 5 runs
// of 10 slices; prints the median and min-max of the runs. Also reports how
// busy the other hardware thread of the same core was meanwhile.
//   g++ -std=c++17 -O2 -Wall -Wextra speed.cpp -o speed -lcrypto
//   taskset -c 2 ./speed openssl 128
#include "code/aes.hpp"
#include <openssl/evp.h>
#include <sched.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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

// Decimals that print x with 3 significant digits.
static int digits(double x) { return std::max(0, 2 - static_cast<int>(std::floor(std::log10(x)))); }

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const bool own = std::strcmp(argv[1], "own") == 0;
    const int bits = std::atoi(argv[2]);
    const std::vector<int> sib = siblings();
    std::vector<std::pair<long, long>> before;
    for (int c : sib) before.push_back(ticks(c));

    std::uint8_t key[32];
    for (int i = 0; i < 32; ++i) key[i] = static_cast<std::uint8_t>(i);
    std::vector<std::uint8_t> in(16384, 0x61), out(16384);
    const aes a(key, bits / 8);
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    const std::string name = "aes-" + std::to_string(bits) + "-ecb";
    EVP_EncryptInit_ex(ctx, EVP_get_cipherbyname(name.c_str()), nullptr, key, nullptr);
    EVP_CIPHER_CTX_set_padding(ctx, 0);

    std::vector<double> per_byte;
    double clock_sum = 0;
    for (int run = 0; run < 5; ++run) {
        double cycles = 0, passes = 0, secs = 0;
        for (int slice = 0; slice < 10; ++slice) {
            const double f0 = hz();
            const auto t0 = clk::now();
            double s = 0;
            do {
                if (own) {
                    for (std::size_t i = 0; i < in.size(); i += 16) a.encrypt(in.data() + i, out.data() + i);
                } else {
                    int len = 0;
                    EVP_EncryptUpdate(ctx, out.data(), &len, in.data(), static_cast<int>(in.size()));
                }
                passes += 1;
                s = since(t0);
            } while (s < 0.05);
            cycles += s * (f0 + hz()) / 2;
            secs += s;
        }
        per_byte.push_back(cycles / (passes * in.size()));
        clock_sum += cycles / secs;
    }
    EVP_CIPHER_CTX_free(ctx);
    std::sort(per_byte.begin(), per_byte.end());

    const char* cap = std::getenv("OPENSSL_ia32cap");
    const int d = digits(per_byte[2]);
    std::printf("%s AES-%d, ia32cap=%s: %.*f cycles/byte (min %.*f, max %.*f), %.*f cycles/block, %.1f GHz",
                own ? "aes.hpp" : "OpenSSL", bits, cap ? cap : "(unset)", d, per_byte[2], d, per_byte[0], d,
                per_byte[4], digits(16 * per_byte[2]), 16 * per_byte[2], clock_sum / 5e9);
    for (std::size_t i = 0; i < sib.size(); ++i) {
        const auto after = ticks(sib[i]);
        std::printf(", cpu%d busy %.1f%%", sib[i],
                    100.0 * (after.first - before[i].first) / std::max(1L, after.second - before[i].second));
    }
    std::printf("\n");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra speed.cpp -o speed -lcrypto
printf '0x%x 0x%x\n' $(( 1 << 57 )) $(( 1 << 57 | 1 << 41 ))
# -> 0x200000000000000 0x200020000000000
taskset -c 2 openssl info -cpusettings
# -> OPENSSL_ia32cap=0x7ffaf3ffffebffff:0x99c027bc239c27eb
OPENSSL_ia32cap="~0x200000000000000:~0" taskset -c 2 openssl info -cpusettings
# -> OPENSSL_ia32cap=0x7dfaf3ffffebffff:0x99c027bc239c27eb env:~0x200000000000000:~0
OPENSSL_ia32cap="~0x200020000000000:~0" taskset -c 2 openssl info -cpusettings
# -> OPENSSL_ia32cap=0x7dfaf1ffffebffff:0x99c027bc239c27eb env:~0x200020000000000:~0
for v in 0x7ffaf3ffffebffff 0x7dfaf3ffffebffff 0x7dfaf1ffffebffff; do echo "$v: bit 41 = $(( (v >> 41) & 1 )), bit 57 = $(( (v >> 57) & 1 ))"; done
# -> 0x7ffaf3ffffebffff: bit 41 = 1, bit 57 = 1
# -> 0x7dfaf3ffffebffff: bit 41 = 1, bit 57 = 0
# -> 0x7dfaf1ffffebffff: bit 41 = 0, bit 57 = 0
for cpu in 2 12; do
  for bits in 128 192 256; do env -u OPENSSL_ia32cap taskset -c $cpu ./speed openssl $bits; done
  OPENSSL_ia32cap="~0x200000000000000:~0" taskset -c $cpu ./speed openssl 128
  OPENSSL_ia32cap="~0x200020000000000:~0" taskset -c $cpu ./speed openssl 128
  env -u OPENSSL_ia32cap taskset -c $cpu ./speed own 128
done
# -> OpenSSL AES-128, ia32cap=(unset): 0.336 cycles/byte (min 0.335, max 0.337), 5.37 cycles/block, 4.7 GHz, cpu1 busy 1.1%
# -> OpenSSL AES-192, ia32cap=(unset): 0.400 cycles/byte (min 0.393, max 0.402), 6.40 cycles/block, 4.7 GHz, cpu1 busy 0.7%
# -> OpenSSL AES-256, ia32cap=(unset): 0.464 cycles/byte (min 0.462, max 0.471), 7.42 cycles/block, 4.7 GHz, cpu1 busy 1.1%
# -> OpenSSL AES-128, ia32cap=~0x200000000000000:~0: 9.43 cycles/byte (min 9.39, max 9.46), 151 cycles/block, 4.7 GHz, cpu1 busy 0.0%
# -> OpenSSL AES-128, ia32cap=~0x200020000000000:~0: 20.7 cycles/byte (min 20.6, max 21.0), 331 cycles/block, 4.7 GHz, cpu1 busy 0.0%
# -> aes.hpp AES-128, ia32cap=(unset): 765 cycles/byte (min 762, max 769), 12244 cycles/block, 4.7 GHz, cpu1 busy 0.0%
# -> OpenSSL AES-128, ia32cap=(unset): 0.351 cycles/byte (min 0.347, max 0.354), 5.62 cycles/block, 3.7 GHz
# -> OpenSSL AES-192, ia32cap=(unset): 0.429 cycles/byte (min 0.421, max 0.435), 6.86 cycles/block, 3.7 GHz
# -> OpenSSL AES-256, ia32cap=(unset): 0.509 cycles/byte (min 0.506, max 0.513), 8.15 cycles/block, 3.7 GHz
# -> OpenSSL AES-128, ia32cap=~0x200000000000000:~0: 9.03 cycles/byte (min 8.99, max 9.11), 144 cycles/block, 3.7 GHz
# -> OpenSSL AES-128, ia32cap=~0x200020000000000:~0: 21.0 cycles/byte (min 20.9, max 21.2), 336 cycles/block, 3.7 GHz
# -> aes.hpp AES-128, ia32cap=(unset): 981 cycles/byte (min 952, max 991), 15695 cycles/block, 3.7 GHz
```

</details>

Ba dòng `openssl info -cpusettings` cho thấy mặt nạ chỉ đổi đúng bit cần đổi. `~0x200000000000000:~0` đổi `7ffa` thành `7dfa`, tức xóa bit 57. `~0x200020000000000:~0` đổi thêm `f3ff` thành `f1ff`, tức xóa bit 41. Phần sau dấu `:` giữ nguyên. Các tỉ lệ dưới đây tính từ trung vị của hai lab ở mục 10.2 và 10.3:

<details>
<summary>Output</summary>

```bash
python3 -c '
for core, a128, a192, a256, vp, tab, own, ser, ilv in [
        ("P-core", 0.336, 0.400, 0.464, 9.43, 20.7, 765, 34.2, 5.3),
        ("E-core", 0.351, 0.429, 0.509, 9.03, 21.0, 981, 32.9, 5.6)]:
    print("%s: AES-192/128 %.2f, AES-256/128 %.2f, vpaes %.0fx, table %.0fx, aes.hpp %.0fx, serial/8-way %.1f"
          % (core, a192 / a128, a256 / a128, vp / a128, tab / a128, round(own / a128, -1), ser / ilv))
'
# -> P-core: AES-192/128 1.19, AES-256/128 1.38, vpaes 28x, table 62x, aes.hpp 2280x, serial/8-way 6.5
# -> E-core: AES-192/128 1.22, AES-256/128 1.45, vpaes 26x, table 60x, aes.hpp 2790x, serial/8-way 5.9
```

</details>

Gom lại theo bản cài:

<div align="center">

| Bản cài | P-core (cycles/byte) | E-core (cycles/byte) | Chậm hơn AES-NI AES-128, P-core |
|:---|---:|---:|---:|
| AES-NI, AES-128 | 0.336 | 0.351 | 1 |
| AES-NI, AES-192 | 0.400 | 0.429 | 1.19 |
| AES-NI, AES-256 | 0.464 | 0.509 | 1.38 |
| vpaes, AES-128 | 9.43 | 9.03 | 28 |
| `AES_encrypt`, S-box 256 byte, AES-128 | 20.7 | 21.0 | 62 |
| `code/aes.hpp`, AES-128 | 765 | 981 | 2280 |

</div>

- **AES-NI của OpenSSL bị giới hạn bởi thông lượng.** 5.37 chu kỳ mỗi block trên P-core gần bằng 5.3 chu kỳ của cách 8 block xen kẽ ở mục 10.2, vì `aesni_ecb_encrypt` cũng xen 8 block. Tính theo chu kỳ, E-core chỉ tốn hơn P-core khoảng 5% (5.62 so với 5.37 chu kỳ mỗi block). Tính theo thời gian, E-core chậm hơn chủ yếu vì xung nhịp thấp hơn: 3.7 GHz so với 4.7 GHz.
- **Chi phí tăng theo số vòng.** AES-256 tốn 1.38 lần AES-128 trên P-core, và 1.45 lần trên E-core, quanh tỉ lệ số vòng 14/10 = 1.4. AES-192 tốn 1.19 và 1.22 lần, quanh 12/10 = 1.2.
- **Không có AES-NI**, vpaes chậm hơn 28 lần, còn bản `AES_encrypt` chậm hơn 62 lần. Mục 11 giải thích vì sao bản cài tra bảng có thể lộ khóa qua cache. Bản T-table 4 KiB lộ nửa khóa trong lab ở mục 11.2, còn `AES_encrypt` chỉ tra S-box 256 byte để giảm rò rỉ đó (mục 11.3).
- **`code/aes.hpp`** chậm hơn khoảng 2280 lần. Nó nhân trên $\mathrm{GF}(2^8)$ bằng vòng lặp từng bit (mục 5.1), chỉ để dạy và để kiểm, không để dùng thật.

## 11. Bảng tra và tấn công qua cache

### 11.1. T-table

Trên CPU 32 bit, có thể gộp SubBytes, ShiftRows và MixColumns của một vòng thành 4 bảng tra $T_0, \ldots, T_3$, mỗi bảng 256 word 4 byte, tổng cộng 4 KiB ([Daemen và Rijmen 1999, mục 5.2.1](https://csrc.nist.gov/csrc/media/projects/cryptographic-standards-and-guidelines/documents/aes-development/rijndael-ammended.pdf#page=20)). Cột $c$ của trạng thái sau vòng $r$ là XOR của bốn phần tử bảng với một word khóa vòng, chỉ số cột lấy modulo 4:

$$
\begin{aligned}
e_c &= T_0[s_{0,c}] \oplus T_1[s_{1,c+1}] \oplus T_2[s_{2,c+2}] \oplus T_3[s_{3,c+3}] \oplus w[4r + c] \\
T_0[x] &= [\ \{02\} \bullet S(x),\ \ S(x),\ \ S(x),\ \ \{03\} \bullet S(x)\ ]
\end{aligned}
$$

$T_1$, $T_2$ và $T_3$ là $T_0$ xoay phải 1, 2 và 3 byte. Chỉ số $s_{1,c+1}$ là ShiftRows: byte ở hàng 1 đến từ cột $c + 1$. $T_0[x]$ là cột 0 của ma trận MixColumns nhân với $S(x)$. Mỗi cột mỗi vòng chỉ tốn 4 lần tra bảng và 4 phép XOR. Vòng cuối không có MixColumns, nên đề xuất Rijndael tra S-box thay cho các bảng $T$. Bản C của OpenSSL định nghĩa các bảng `Te0` tới `Te3` đúng như vậy ([aes_core.c dòng 692-706](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/aes_core.c#L692-L706)). Ở vòng cuối, nó tra lại các bảng đó rồi dùng mặt nạ chỉ giữ byte $S(x)$ ([dòng 1586-1595](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/aes_core.c#L1586-L1595)). Bản C này chỉ được biên dịch khi không có `AES_ASM`, còn bản build x86-64 dùng các bản assembly ở mục 10.3 ([build.info dòng 3-13](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/build.info#L3-L13)).

### 11.2. Rò rỉ ở vòng 1

Ở vòng 1, chỉ số tra bảng là byte của block vào XOR byte của khóa: $x_i = p_i \oplus k_i$ ([Osvik, Shamir và Tromer 2005, mục 3.2](https://www.cs.tau.ac.il/~tromer/papers/cache.pdf#page=6)). Một dòng cache 64 byte chứa 16 phần tử 4 byte. Vì vậy dòng cache được đọc cho biết 4 bit cao của $x_i$, và ai biết $p_i$ thì suy ra 4 bit cao của $k_i$. Bài báo gọi số phần tử mỗi dòng cache là $\delta$, và viết: áp phép thử cho từng byte khóa thì xác định được $\log_2(256/\delta) = 4$ bit cao của mọi byte khóa khi $\delta = 16$, tức nửa khóa.

Chương trình dưới đây dựng $T_0$ tới $T_3$ từ `aes::sbox` và `aes::mul`, cài AES-128 bằng chúng, rồi tự tấn công chính nó bằng Flush+Reload trong cùng một process. Mỗi lần thử gồm ba bước:

1. Đẩy 64 dòng cache của bốn bảng ra khỏi cache bằng lệnh `clflush`.
2. Mã hóa một block bản rõ ngẫu nhiên, đã biết, với khóa bí mật.
3. Đọc lại từng dòng theo thứ tự xáo trộn, đo thời gian đọc bằng `rdtscp`. Dòng đọc nhanh là dòng đã được nạp vào cache trong lúc mã hóa.

Thời gian đo bằng tick của bộ đếm mà `rdtscp` đọc, không phải chu kỳ lõi, vì lab chỉ cần phân biệt nhanh với chậm. Với byte khóa $j$ và mỗi giá trị $h$ của 4 bit cao, điểm của $h$ là số lần thử mà dòng $(p_j \gg 4) \oplus h$ của bảng ứng với byte $j$ không nằm trong cache. Nếu $h$ đúng là 4 bit cao của $k_j$, dòng đó luôn được đọc ở vòng 1, nên điểm gần 0. Phép thử lặp 2000 lần cho mỗi khóa, với 5 khóa bí mật khác nhau. Sau đó chương trình lặp lại bước 1 và bước 3 mà không mã hóa gì, để đo nhiễu của chính phép đo. Cuối cùng nó làm phép thử tương tự trên `aes::sbox` của thư viện.

<details>
<summary>Code</summary>

```cpp
// T-table AES-128 (four 1 KiB tables, as in OpenSSL aes_core.c) and a
// Flush+Reload first-round attack on it inside one process: the cache line
// of table T(j) touched in round 1 reveals the high nibble of key byte j.
// A baseline repeats flush and reload with no encryption in between. Then
// the same probe on the 256-byte S-box of code/aes.hpp. x86-64 only.
//   g++ -std=c++17 -O2 -Wall -Wextra ttable.cpp -o ttable && taskset -c 2 ./ttable
#include "code/aes.hpp"

#include <x86intrin.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

alignas(128) static std::uint32_t Te[4][256];  // Te[0..3] = Te0..Te3; lines 2i, 2i+1 share a 128 B block
static volatile std::uint8_t sink;  // every output byte goes here, so no lookup is dead code

static void keep(const aes::block& c) {
    std::uint8_t x = sink;
    for (std::uint8_t b : c)
        x ^= b;
    sink = x;
}

static std::uint32_t rotr8(std::uint32_t x, int n) { return n ? x >> (8 * n) | x << (32 - 8 * n) : x; }

static void build_tables() {
    for (int x = 0; x < 256; ++x) {
        const std::uint8_t s = aes::sbox[x];
        const std::uint32_t w = std::uint32_t(aes::mul(2, s)) << 24 | s << 16 | s << 8 | aes::mul(3, s);
        for (int t = 0; t < 4; ++t)
            Te[t][x] = rotr8(w, t);  // Te0[x] = S[x].[02, 01, 01, 03], each next table rotated
    }
}

// AES-128 with the round loop of aes_core.c; look(table, round, index) reads Te.
template <class Look>
aes::block encrypt_tt(const std::uint32_t* rk, const aes::block& in, Look look) {
    std::uint32_t s[4], t[4];
    for (int c = 0; c < 4; ++c)
        s[c] = (std::uint32_t(in[4 * c]) << 24 | in[4 * c + 1] << 16 | in[4 * c + 2] << 8 | in[4 * c + 3]) ^ rk[c];
    for (int r = 1; r <= 9; ++r) {
        for (int c = 0; c < 4; ++c)
            t[c] = look(0, r, s[c] >> 24) ^ look(1, r, (s[(c + 1) % 4] >> 16) & 0xff) ^
                   look(2, r, (s[(c + 2) % 4] >> 8) & 0xff) ^ look(3, r, s[(c + 3) % 4] & 0xff) ^ rk[4 * r + c];
        std::copy(t, t + 4, s);
    }
    aes::block out;
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row)
            out[4 * c + row] = aes::sbox[(s[(c + row) % 4] >> (24 - 8 * row)) & 0xff] ^ (rk[40 + c] >> (24 - 8 * row));
    return out;
}

static std::uint32_t read_te(int t, int, std::uint32_t i) { return Te[t][i]; }

// Time of one load in TSC ticks.
static std::uint64_t reload(const void* p) {
    unsigned aux;
    _mm_mfence();
    const std::uint64_t t0 = __rdtscp(&aux);
    _mm_lfence();
    (void)*static_cast<const volatile std::uint8_t*>(p);
    const std::uint64_t t1 = __rdtscp(&aux);
    _mm_lfence();
    return t1 - t0;
}

static const std::uint8_t* te_line(int l) { return reinterpret_cast<const std::uint8_t*>(&Te[l / 16][16 * (l % 16)]); }

static aes::block random_block(std::mt19937_64& rng) {
    aes::block b;
    for (auto& x : b)
        x = static_cast<std::uint8_t>(rng());
    return b;
}

int main() {
    std::mt19937_64 rng(1);
    build_tables();
    std::printf("Te0[0x53] = %08x  (S[53]=ed: 02*ed=%02x ed ed 03*ed=%02x)\n", Te[0][0x53], aes::mul(2, 0xed),
                aes::mul(3, 0xed));
    const struct { int t, x; std::uint32_t v; } lit[] = {  // aes_core.c L707, L727, L773, L902, L968
        {0, 0x00, 0xc66363a5}, {0, 0x53, 0xc1eded2c}, {1, 0x00, 0xa5c66363}, {2, 0xff, 0x163a2c16}, {3, 0xff, 0x16163a2c}};
    int lit_ok = 0;
    for (const auto& e : lit)
        lit_ok += Te[e.t][e.x] == e.v;
    std::printf("entries equal to the aes_core.c literals: %d of 5\n", lit_ok);

    int same = 0;
    for (int i = 0; i < 100000; ++i) {
        const aes::block k = random_block(rng), p = random_block(rng);
        const aes a(k.data(), 16);
        same += encrypt_tt(a.w().data(), p, read_te) == a.encrypt(p);
    }
    std::printf("T-table vs aes::encrypt, 100000 random keys and blocks: %d equal, %d differ\n", same, 100000 - same);

    int table_of[16];  // table read by key byte j in round 1: p[j] = j, key 0, so the index is j
    aes::block pj;
    for (int j = 0; j < 16; ++j)
        pj[j] = static_cast<std::uint8_t>(j);
    const aes zero(aes::block{}.data(), 16);
    encrypt_tt(zero.w().data(), pj, [&](int t, int r, std::uint32_t i) {
        if (r == 1)
            table_of[i] = t;
        return Te[t][i];
    });
    std::printf("round-1 table of key byte j:");
    for (int t = 0; t < 4; ++t) {
        std::printf(" Te%d:", t);
        for (int j = 0; j < 16; ++j)
            if (table_of[j] == t)
                std::printf(" %d", j);
    }
    std::printf("\n");

    const int samples = 20000;
    std::vector<std::uint64_t> hit(samples), miss(samples);
    for (int i = 0; i < samples; ++i) {
        const std::uint8_t* q = te_line(i % 64);
        (void)*reinterpret_cast<const volatile std::uint8_t*>(q);
        hit[i] = reload(q);
        _mm_clflush(q);
        _mm_mfence();
        miss[i] = reload(q);
    }
    std::sort(hit.begin(), hit.end());
    std::sort(miss.begin(), miss.end());
    const std::uint64_t thr = (hit[samples / 2] + miss[samples / 2]) / 2;
    std::printf("reload, %d samples each (TSC ticks): cached median %lu min-max %lu-%lu, flushed median %lu min-max %lu-%lu\n",
                samples, hit[samples / 2], hit[0], hit.back(), miss[samples / 2], miss[0], miss.back());
    const long hit_slow = hit.end() - std::lower_bound(hit.begin(), hit.end(), thr);
    const long miss_fast = std::lower_bound(miss.begin(), miss.end(), thr) - miss.begin();
    std::printf("threshold %lu ticks: cached loads at or above it %ld, flushed loads below it %ld\n", thr, hit_slow, miss_fast);

    const int runs = 5, trials = 2000;
    std::printf("Te: address mod 128 = %lu\n", reinterpret_cast<std::uintptr_t>(Te) % 128);
    std::printf("attack: %d runs x %d trials, one random secret key per run\n", runs, trials);
    std::vector<int> correct_per_run;
    int max_true = 0, min_wrong = trials;
    long touched = 0, cached_n = 0, wrong = 0, wrong_untouched = 0, wrong_uncached = 0;
    long false_hit[2] = {0, 0}, untouched_n[2] = {0, 0};  // [buddy line of the same 128 B pair touched]
    for (int run = 1; run <= runs; ++run) {
        const aes::block key = random_block(rng);
        const aes a(key.data(), 16);
        int score[16][16] = {};
        for (int n = 0; n < trials; ++n) {
            const aes::block p = random_block(rng);
            int order[64];
            for (int l = 0; l < 64; ++l)
                order[l] = l;
            std::shuffle(order, order + 64, rng);
            for (int l = 0; l < 64; ++l)
                _mm_clflush(te_line(l));
            _mm_mfence();
            const aes::block c = encrypt_tt(a.w().data(), p, read_te);
            bool cached[64], seen[64] = {};
            for (int l : order)
                cached[l] = reload(te_line(l)) < thr;
            keep(c);
            encrypt_tt(a.w().data(), p, [&](int t, int, std::uint32_t i) {
                seen[16 * t + i / 16] = true;
                return Te[t][i];
            });
            for (int l = 0; l < 64; ++l) {
                touched += seen[l];
                cached_n += cached[l];
                if (!seen[l]) {
                    untouched_n[seen[l ^ 1]]++;
                    false_hit[seen[l ^ 1]] += cached[l];
                }
            }
            for (int j = 0; j < 16; ++j)
                for (int h = 0; h < 16; ++h) {
                    const int l = 16 * table_of[j] + ((p[j] >> 4) ^ h);
                    score[j][h] += !cached[l];
                    if (h != key[j] >> 4) {
                        wrong++;
                        wrong_untouched += !seen[l];
                        wrong_uncached += !cached[l];
                    }
                }
        }
        int correct = 0;
        char got[17] = {}, want[17] = {};
        for (int j = 0; j < 16; ++j) {
            const int best = static_cast<int>(std::min_element(score[j], score[j] + 16) - score[j]);
            correct += best == key[j] >> 4;
            for (int h = 0; h < 16; ++h)
                if (h == key[j] >> 4)
                    max_true = std::max(max_true, score[j][h]);
                else
                    min_wrong = std::min(min_wrong, score[j][h]);
            got[j] = "0123456789abcdef"[best];
            want[j] = "0123456789abcdef"[key[j] >> 4];
        }
        correct_per_run.push_back(correct);
        if (run == 1) {
            std::printf("run 1, key byte 0 (high nibble %x), score(h) = trials with line (p0>>4)^h of Te0 not cached:\n",
                        key[0] >> 4);
            for (int h = 0; h < 16; ++h)
                std::printf("  %x:%d", h, score[0][h]);
            std::printf("\n");
        }
        std::printf("run %d high nibbles, bytes 0..15: recovered %s true %s -> %d of 16 correct\n", run, got, want, correct);
    }
    std::sort(correct_per_run.begin(), correct_per_run.end());
    std::printf("correct nibbles over %d runs: median %d, min-max %d-%d\n", runs, correct_per_run[runs / 2],
                correct_per_run.front(), correct_per_run.back());
    std::printf("all 80 key bytes: true nibble score at most %d, wrong nibble score at least %d\n", max_true, min_wrong);
    const double enc = double(runs) * trials * 4;
    std::printf("lines of one table per encryption: touched %.2f (16*(1-(15/16)^36) = %.2f), read as cached %.2f\n",
                touched / enc, 16 * (1 - std::pow(15.0 / 16, 36)), cached_n / enc);
    std::printf("wrong-candidate line not touched %.3f, not cached %.3f, (15/16)^35 = %.3f\n",
                double(wrong_untouched) / wrong, double(wrong_uncached) / wrong, std::pow(15.0 / 16, 35));
    std::printf("untouched line read as cached: %ld of %ld if its 128 B buddy was touched, %ld of %ld if not\n",
                false_hit[1], untouched_n[1], false_hit[0], untouched_n[0]);

    // Baseline: the same flush, mfence and shuffled reload with no encryption in
    // between, with its own random generator so the attack's inputs stay fixed.
    // [buddy line l ^ 1 reloaded before line l]
    std::mt19937_64 rng0(2);
    long base_hit[2] = {0, 0}, base_n[2] = {0, 0};
    for (int n = 0; n < trials; ++n) {
        int order[64], pos[64];
        for (int l = 0; l < 64; ++l)
            order[l] = l;
        std::shuffle(order, order + 64, rng0);
        for (int i = 0; i < 64; ++i)
            pos[order[i]] = i;
        for (int l = 0; l < 64; ++l)
            _mm_clflush(te_line(l));
        _mm_mfence();
        bool cached[64];
        for (int l : order)
            cached[l] = reload(te_line(l)) < thr;
        for (int l = 0; l < 64; ++l) {
            base_n[pos[l ^ 1] < pos[l]]++;
            base_hit[pos[l ^ 1] < pos[l]] += cached[l];
        }
    }
    std::printf("no encryption, %d x 64 reloads, read as cached: %ld of %ld if the buddy was reloaded first, %ld of %ld if not\n",
                trials, base_hit[1], base_n[1], base_hit[0], base_n[0]);

    const auto base = reinterpret_cast<std::uintptr_t>(aes::sbox.data());
    const auto* line0 = reinterpret_cast<const std::uint8_t*>(base / 64 * 64);
    const int lines = static_cast<int>((base + 255) / 64 - base / 64 + 1);
    std::printf("aes::sbox: address mod 64 = %lu, 256 bytes in %d cache lines\n", base % 64, lines);
    const aes a(random_block(rng).data(), 16);
    std::vector<int> sbox_cached(lines);
    for (int n = 0; n < trials; ++n) {
        const aes::block p = random_block(rng);
        int order[8];
        for (int l = 0; l < lines; ++l)
            order[l] = l;
        std::shuffle(order, order + lines, rng);
        for (int l = 0; l < lines; ++l)
            _mm_clflush(line0 + 64 * l);
        _mm_mfence();
        const aes::block c = a.encrypt(p);
        for (int i = 0; i < lines; ++i)
            sbox_cached[order[i]] += reload(line0 + 64 * order[i]) < thr;
        keep(c);
    }
    std::printf("aes::encrypt, %d trials, times each S-box line was cached after one encryption:", trials);
    for (int l = 0; l < lines; ++l)
        std::printf(" %d", sbox_cached[l]);
    std::printf("\n");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra ttable.cpp -o ttable && taskset -c 2 ./ttable
# -> Te0[0x53] = c1eded2c  (S[53]=ed: 02*ed=c1 ed ed 03*ed=2c)
# -> entries equal to the aes_core.c literals: 5 of 5
# -> T-table vs aes::encrypt, 100000 random keys and blocks: 100000 equal, 0 differ
# -> round-1 table of key byte j: Te0: 0 4 8 12 Te1: 1 5 9 13 Te2: 2 6 10 14 Te3: 3 7 11 15
# -> reload, 20000 samples each (TSC ticks): cached median 32 min-max 28-536, flushed median 392 min-max 322-24426
# -> threshold 212 ticks: cached loads at or above it 5, flushed loads below it 0
# -> Te: address mod 128 = 0
# -> attack: 5 runs x 2000 trials, one random secret key per run
# -> run 1, key byte 0 (high nibble f), score(h) = trials with line (p0>>4)^h of Te0 not cached:
# ->   0:207  1:219  2:186  3:211  4:194  5:195  6:233  7:218  8:204  9:219  a:226  b:227  c:211  d:204  e:191  f:0
# -> run 1 high nibbles, bytes 0..15: recovered f44387296d0b602c true f44387296d0b602c -> 16 of 16 correct
# -> run 2 high nibbles, bytes 0..15: recovered 37470cdc6109b611 true 37470cdc6109b611 -> 16 of 16 correct
# -> run 3 high nibbles, bytes 0..15: recovered e313e10210d0ad36 true e313e10210d0ad36 -> 16 of 16 correct
# -> run 4 high nibbles, bytes 0..15: recovered efbd233d462842eb true efbd233d462842eb -> 16 of 16 correct
# -> run 5 high nibbles, bytes 0..15: recovered 292eb97239dcfbc7 true 292eb97239dcfbc7 -> 16 of 16 correct
# -> correct nibbles over 5 runs: median 16, min-max 16-16
# -> all 80 key bytes: true nibble score at most 2, wrong nibble score at least 159
# -> lines of one table per encryption: touched 14.44 (16*(1-(15/16)^36) = 14.43), read as cached 14.47
# -> wrong-candidate line not touched 0.104, not cached 0.102, (15/16)^35 = 0.104
# -> untouched line read as cached: 1265 of 57255 if its 128 B buddy was touched, 91 of 5190 if not
# -> no encryption, 2000 x 64 reloads, read as cached: 904 of 64000 if the buddy was reloaded first, 470 of 64000 if not
# -> aes::sbox: address mod 64 = 0, 256 bytes in 4 cache lines
# -> aes::encrypt, 2000 trials, times each S-box line was cached after one encryption: 2000 2000 2000 2000
```

</details>

- **Dòng 1-3**: $T_0$[`53`] = `c1eded2c`, vì $S$(`53`) = `ed`, {02} • `ed` = `c1` và {03} • `ed` = `2c`. Năm phần tử được kiểm trùng các hằng số viết sẵn trong `aes_core.c`, và AES dùng bảng trùng thư viện trên 100000 block.
- **Dòng 4**: ở vòng 1, byte khóa $j$ được tra trong bảng $T_{j \bmod 4}$, vì byte $j$ nằm ở hàng $j \bmod 4$.
- **Dòng 5-6**: đọc một dòng có trong cache tốn trung vị 32 tick, đọc một dòng đã bị đẩy ra tốn trung vị 392 tick. Ngưỡng 212 tick nằm giữa hai trung vị. Trên 20000 lần đọc mỗi loại, chỉ 5 lần đọc dòng có trong cache vượt ngưỡng.
- **Dòng 9-10**: với byte khóa 0 của lần chạy 1, giá trị đúng `f` có điểm 0, còn 15 giá trị sai có điểm từ 186 tới 233 trên 2000 lần thử.
- **Dòng 11-17**: cả 5 lần chạy đều tìm đúng 16 trên 16 nhóm 4 bit cao, tức 64 trong 128 bit khóa. Trên cả 80 byte khóa, giá trị đúng có điểm nhiều nhất là 2 và giá trị sai có điểm ít nhất là 159.
- **Dòng 18-19** giải thích điểm của giá trị sai. Mỗi bảng được tra 4 lần mỗi vòng trong 9 vòng đầu, tức 36 lần mỗi block. Một trong 36 lần đó là lần tra của chính byte $j$ ở vòng 1, luôn rơi vào dòng của giá trị đúng. Dòng của một giá trị sai chỉ có thể được đọc bởi 35 lần tra còn lại, và thoát cả 35 lần với xác suất $(15/16)^{35} = 0.104$. Nhân với 2000 lần thử được khoảng 208, khớp khoảng 186 tới 233 ở dòng 10. Số dòng được đọc mỗi block là $16(1 - (15/16)^{36}) = 14.43$, khớp 14.44 đếm được.
- **Dòng 7 và 20** kiểm bộ nạp trước (prefetcher). Khi một dòng được đọc, CPU có thể nạp kèm dòng còn lại của cùng khối 128 byte. Bảng bắt đầu ở địa chỉ chia hết cho 128 (dòng 7), nên dòng cùng khối với dòng $l$ là dòng $l \oplus 1$. Với byte khóa $j$, giá trị $h$ ứng với dòng $(p_j \gg 4) \oplus h$, nên dòng cùng khối của nó ứng với $h \oplus 1$, giá trị chỉ khác $h$ ở bit thấp nhất. Nếu dòng cùng khối thường bị nạp kèm, giá trị sai chỉ khác giá trị đúng ở bit thấp nhất cũng có điểm gần 0, và phép thử sẽ nhầm ở bit đó. Dòng 20 cho thấy điều đó không xảy ra. Một dòng không được tra bị đọc thấy trong cache ở 1265 / 57255 = 2.2% số lần khi dòng cùng khối được tra, và ở 91 / 5190 = 1.8% số lần khi dòng đó không được tra.
- **Dòng 21** lặp lại phép flush và reload mà không mã hóa gì. Các dòng vẫn bị đọc thấy trong cache ở 904 / 64000 = 1.4% số lần nếu dòng cùng khối được reload trước, và 470 / 64000 = 0.7% nếu không. Tính chung là (904 + 470) / 128000 = 1.1%, khoảng một nửa của (1265 + 91) / (57255 + 5190) = 2.2% ở dòng 20. Vậy khoảng một nửa số lần đọc nhầm có cả khi không mã hóa. Lab không tách được nguồn của phần còn lại.
- **Hai dòng cuối**: `aes::sbox` bắt đầu ở địa chỉ chia hết cho 64, nên 256 byte của nó nằm trong đúng 4 dòng cache. Cả 4 dòng đều được đọc trong mọi lần mã hóa, nên phép thử theo từng dòng cache không học được gì. Điều đó không làm thư viện chạy trong thời gian hằng: `mul()` lặp theo từng bit của byte trạng thái ([code/aes.hpp](code/aes.hpp#L247-L255)), nên thời gian chạy vẫn phụ thuộc dữ liệu bí mật.

Lab này là trường hợp lý tưởng cho kẻ tấn công: kẻ tấn công và nạn nhân là cùng một thread, và bảng bị tấn công là bảng của chính lab, không phải của libcrypto.

### 11.3. Tấn công thật và cách chống

Tấn công qua cache vào AES đã chạy được trên hệ thống thật:

- **Bernstein 2005** khôi phục trọn khóa AES từ thời gian phản hồi của một server trên máy khác, với bản rõ đã biết ([Bernstein 2005, tóm tắt](https://cr.yp.to/antiforgery/cachetiming-20050414.pdf#page=1)). Server dùng bản cài AES của OpenSSL 0.9.7a trên Pentium III. Trước hết, kẻ tấn công đo thời gian trên một máy cùng cấu hình với khóa đã biết, toàn số 0 ([mục 5](https://cr.yp.to/antiforgery/cachetiming-20050414.pdf#page=5)). Sau đó server thật nhận $2^{25}$ gói tin ngẫu nhiên 800 byte, trong khoảng 160 phút ([mục 6](https://cr.yp.to/antiforgery/cachetiming-20050414.pdf#page=9)). Thêm $2^{25}$ gói 600 byte và $2^{27}$ gói 400 byte giúp thu hẹp các giá trị có thể của nhiều byte khóa ([trang 10](https://cr.yp.to/antiforgery/cachetiming-20050414.pdf#page=10)).
- **Osvik, Shamir và Tromer** lấy trọn khóa AES của dm-crypt trên Linux chỉ sau 800 lần ghi vào phân vùng mã hóa, tức 65 ms đo và 3 giây phân tích ([Osvik, Shamir và Tromer 2005, mục 1](https://www.cs.tau.ac.il/~tromer/papers/cache.pdf#page=2)). Họ đo bằng hai kỹ thuật là Evict+Time và Prime+Probe ([mục 3.4 và 3.5](https://www.cs.tau.ac.il/~tromer/papers/cache.pdf#page=9)).

Bản FIPS 197 năm 2023 gọi chung các rò rỉ này là kênh kề (side channel): bản cài có thể lộ thông tin phụ thuộc khóa qua những thứ như thời gian tính toán ([mục 6.4](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=34)). Mục đó cũng nói tấn công cache-timing có thể ảnh hưởng tới bản cài AES bằng phần mềm trên nền tảng có cache. Ba cách chống, theo thứ tự OpenSSL ưu tiên ở mục 10.3:

- **AES-NI.** Theo Intel, các lệnh AES chạy trong thời gian không phụ thuộc dữ liệu và không dùng bảng tra trong bộ nhớ ([white paper, trang 23](https://www.intel.com/content/dam/doc/white-paper/advanced-encryption-standard-new-instructions-set-paper.pdf#page=23)).
- **vpaes.** Bản cài của Hamburg tính S-box bằng phép nghịch đảo trên $\mathrm{GF}(2^8)$ viết thành mở rộng bậc 2 của $\mathrm{GF}(2^4)$, nên chỉ cần các bảng 16 phần tử. Lệnh `pshufb` của SSSE3 làm 16 lần tra cùng lúc trong một bảng 16 phần tử, với 16 chỉ số lấy từ một thanh ghi XMM. Vì vậy bản cài không có nhánh hay lần đọc bộ nhớ nào phụ thuộc dữ liệu hay khóa ([Hamburg 2009, tóm tắt](https://shiftleft.org/papers/vector_aes/vector_aes.pdf#page=1), [mục 2.2](https://shiftleft.org/papers/vector_aes/vector_aes.pdf#page=3), [mục 2.4](https://shiftleft.org/papers/vector_aes/vector_aes.pdf#page=4)). Đổi lại, riêng phép nghịch đảo đã cần 7 lần tra bằng `pshufb` và 6 lệnh XOR ([mục 3.5](https://shiftleft.org/papers/vector_aes/vector_aes.pdf#page=7)), trong khi AESENC làm cả vòng bằng một lệnh. Điều này phù hợp với việc vpaes chậm hơn AES-NI 28 lần ở mục 10.3.
- **Bảng nhỏ và nạp trước.** Bản `AES_encrypt` x86-64 của OpenSSL chỉ tra S-box 256 byte (mục 10.3). Bản x86-64 này lấy nhiều kỹ thuật từ bản x86 32 bit ([aes-x86_64.pl dòng 19-24](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aes-x86_64.pl#L19-L24)). Chú thích trong bản 32 bit giải thích rằng cách giảm nhẹ tự nhiên là giảm số dòng cache của S-box và nạp trước mọi dòng, để thời gian đều hơn ([aes-586.pl dòng 101-103](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aes-586.pl#L101-L103) và [dòng 148-152](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aes-586.pl#L148-L152)).

## 12. Độ an toàn

Khi rà soát FIPS 197 năm 2023, NIST giữ nguyên thuật toán, dựa trên các ý kiến công khai và các phân tích an toàn tổng hợp trong NIST IR 8319 ([FIPS 197 phụ lục D](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf#page=45)). Các tấn công vào AES đủ vòng thường được nhắc tới đều cần từ $2^{99.5}$ phép tính trở lên:

<div align="center">

| Tấn công | Mục tiêu | Chi phí | Nguồn |
|:---|:---|:---|:---|
| Biclique, khôi phục khóa | AES-128 đủ 10 vòng | $2^{126.1}$ phép tính | [Bogdanov, Khovratovich, Rechberger, ASIACRYPT 2011](https://link.springer.com/content/pdf/10.1007/978-3-642-25385-0_19.pdf) |
| Biclique, khôi phục khóa | AES-192 đủ 12 vòng | $2^{189.7}$ | Cùng bài |
| Biclique, khôi phục khóa | AES-256 đủ 14 vòng | $2^{254.4}$ | Cùng bài |
| Related-key, khôi phục khóa | AES-256 | $2^{99.5}$ thời gian và dữ liệu | [Biryukov, Khovratovich, ASIACRYPT 2009](https://link.springer.com/content/pdf/10.1007/978-3-642-10366-7_1.pdf) |

</div>

- **Biclique** chỉ giảm số mũ của vét cạn từ 128 xuống 126.1 với AES-128, tức nhanh hơn $2^{1.9}$ lần, và từ 256 xuống 254.4 với AES-256. Tóm tắt của chính bài báo ghi rằng kết quả không đe dọa việc dùng AES trong thực tế.
- **Related-key** giả định kẻ tấn công biết hoặc chọn quan hệ giữa nhiều khóa bí mật, và được dùng hàm mã hóa, giải mã với mọi khóa đó ([Biryukov, Khovratovich 2009, mục 4.1](https://link.springer.com/content/pdf/10.1007/978-3-642-10366-7_1.pdf#page=5)). TLS 1.3 sinh mỗi khóa bằng HKDF từ các secret của handshake ([key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md) mục 3). Suy ra kẻ tấn công không chọn được quan hệ giữa các khóa, nên mô hình này không áp dụng trực tiếp cho TLS 1.3.

Chỉ 4 vòng đã đủ để xác suất và độ tương quan của mọi vết xuống dưới ngưỡng chống thám mã vi sai và thám mã tuyến tính, còn AES-128 có 10 vòng. Lý do nằm ở các con số đã đo ở mục 5. Mỗi S-box cho một hiệu đi qua với xác suất tối đa $2^{-6}$, và có độ tương quan tối đa $2^{-3}$ (mục 5.2). Một vết (trail) là dãy hiệu của trạng thái ở đầu từng vòng, hay dãy mặt nạ (mask) với thám mã tuyến tính. Một S-box là hoạt động (active) trong vết nếu hiệu ở đầu vào của nó khác 0. Đề xuất Rijndael dựng cận dưới của số S-box hoạt động từ branch number 5 của MixColumns (mục 5.4), qua hai bước ([Daemen và Rijmen 1999, mục 8.2.4](https://csrc.nist.gov/csrc/media/projects/cryptographic-standards-and-guidelines/documents/aes-development/rijndael-ammended.pdf#page=33)):

1. **Định lý 1** (Theorem 1, [trang 35](https://csrc.nist.gov/csrc/media/projects/cryptographic-standards-and-guidelines/documents/aes-development/rijndael-ammended.pdf#page=35)): qua 2 vòng, nếu đầu vào vòng thứ hai có $Q$ cột hoạt động thì vết có ít nhất $5Q$ S-box hoạt động. Lý do là mỗi cột hoạt động có số byte khác 0 ở đầu vào và đầu ra của MixColumns cộng lại ít nhất 5. Lab ở mục 5.7 thấy đúng trường hợp $Q = 1$: 1 byte hoạt động ở vòng 1 và 4 byte ở vòng 2.
2. **Bổ đề 1** (Lemma 1, [trang 36](https://csrc.nist.gov/csrc/media/projects/cryptographic-standards-and-guidelines/documents/aes-development/rijndael-ammended.pdf#page=36)): ShiftRows đưa các byte của một cột sang các cột khác nhau. Vì vậy qua 2 vòng, số cột hoạt động ở đầu vào cộng số cột hoạt động ở đầu ra ít nhất là 5.

Áp Định lý 1 cho vòng 1-2 và cho vòng 3-4, rồi Bổ đề 1 cho số cột hoạt động ở đầu vòng 2 và ở đầu vòng 4. Mọi vết qua 4 vòng vì vậy có ít nhất $5 \times 5 = 25$ S-box hoạt động ([Theorem 2](https://csrc.nist.gov/csrc/media/projects/cryptographic-standards-and-guidelines/documents/aes-development/rijndael-ammended.pdf#page=37)). Mỗi S-box hoạt động nhân xác suất của vết với tối đa $2^{-6}$, nên ([mục 8.2.3](https://csrc.nist.gov/csrc/media/projects/cryptographic-standards-and-guidelines/documents/aes-development/rijndael-ammended.pdf#page=33)):

$$
p_{\text{4 rounds}} \le (2^{-6})^{25} = 2^{-150}, \qquad c_{\text{4 rounds}} \le (2^{-3})^{25} = 2^{-75}
$$

$p$ là xác suất của một vết vi sai và $c$ là độ tương quan của một vết tuyến tính. Cả hai cận không phụ thuộc khóa vòng. Đề xuất Rijndael đặt điều kiện cần để chống thám mã vi sai: không vết nào có xác suất lớn hơn $2^{1-n}$, với $n$ là độ dài block ([mục 8.2.1](https://csrc.nist.gov/csrc/media/projects/cryptographic-standards-and-guidelines/documents/aes-development/rijndael-ammended.pdf#page=32)). Với $n = 128$, ngưỡng đó là $2^{-127}$, cao hơn cận $2^{-150}$ của mọi vết 4 vòng. Ngưỡng tương ứng của thám mã tuyến tính là độ tương quan $2^{-n/2} = 2^{-64}$ ([mục 8.2.2](https://csrc.nist.gov/csrc/media/projects/cryptographic-standards-and-guidelines/documents/aes-development/rijndael-ammended.pdf#page=32)), cũng cao hơn cận $2^{-75}$.

Máy tính lượng tử chỉ thu hẹp biên an toàn (security margin). Thuật toán Grover tìm một phần tử trong $N$ phần tử với khoảng $\sqrt{N}$ bước ([Grover 1996](https://arxiv.org/abs/quant-ph/9605043)), nên tìm khóa $k$ bit cần khoảng $2^{k/2}$ lần chạy AES. NIST dùng chính việc tìm khóa AES làm mốc cho các mức an toàn hậu lượng tử (post-quantum): mức 1, 3 và 5 là khó ít nhất bằng tìm khóa AES-128, AES-192 và AES-256 ([NIST 2016, mục 4.A.5](https://csrc.nist.gov/CSRC/media/Projects/Post-Quantum-Cryptography/documents/call-for-proposals-final-dec-2016.pdf#page=16)).

Block 128 bit giới hạn lượng dữ liệu nên mã hóa với một khóa trong một chế độ hoạt động. Lý do là nghịch lý ngày sinh (birthday paradox). $E_K$ là hoán vị nên không bao giờ cho hai block ra trùng nhau, còn một dãy block ngẫu nhiên thật bắt đầu có block trùng nhau khi số block tiến gần $2^{64}$. Ví dụ, RFC 8446 cho mã hóa tới khoảng $2^{24.5}$ record đầy với AES-GCM trên một kết nối, "while keeping a safety margin of approximately 2^-57" ([RFC 8446 mục 5.5](https://www.rfc-editor.org/rfc/rfc8446#section-5.5)). [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 8 tính các giới hạn này. Rủi ro thật của AES nằm ở cách cài và cách dùng: bản cài lộ khóa qua cache (mục 11), dùng ECB (mục 2), hay dùng lại nonce trong CTR và GCM ([aes-ctr.md](../aes-ctr/aes-ctr.md) mục 5).

## 13. AES trong TLS

TLS 1.3 chỉ giữ lại các thuật toán mã hóa đối xứng loại AEAD (Authenticated Encryption with Associated Data) ([RFC 8446 mục 1.2](https://www.rfc-editor.org/rfc/rfc8446#section-1.2)). Ngoài việc giữ bí mật dữ liệu, AEAD cho bên nhận kiểm tính toàn vẹn và tính xác thực của dữ liệu đó, cùng một phần dữ liệu đi kèm không mã hóa (associated data) ([RFC 5116 mục 1](https://www.rfc-editor.org/rfc/rfc5116#section-1)). AES một mình không làm được việc này (mục 8). Bốn trong năm suite của [RFC 8446 phụ lục B.4](https://www.rfc-editor.org/rfc/rfc8446#appendix-B.4) dùng AES. Độ dài khóa lấy từ thuật toán AEAD tương ứng: [RFC 5116 mục 5.1 tới 5.3](https://www.rfc-editor.org/rfc/rfc5116#section-5.1) cho GCM và CCM, [RFC 6655 mục 6.1](https://www.rfc-editor.org/rfc/rfc6655#section-6.1) cho CCM_8, thuật toán giống CCM nhưng tag chỉ dài 8 byte:

<div align="center">

| Cipher suite | Mã | Block cipher | Chế độ | Khóa (byte) |
|:---|:---|:---|:---|---:|
| `TLS_AES_128_GCM_SHA256` | `13 01` | AES-128 | GCM | 16 |
| `TLS_AES_256_GCM_SHA384` | `13 02` | AES-256 | GCM | 32 |
| `TLS_AES_128_CCM_SHA256` | `13 04` | AES-128 | CCM | 16 |
| `TLS_AES_128_CCM_8_SHA256` | `13 05` | AES-128 | CCM | 16 |

</div>

Mọi ứng dụng TLS 1.3 phải cài `TLS_AES_128_GCM_SHA256`, và nên cài `TLS_AES_256_GCM_SHA384` cùng `TLS_CHACHA20_POLY1305_SHA256`, trừ khi một application profile quy định khác ([RFC 8446 mục 9.1](https://www.rfc-editor.org/rfc/rfc8446#section-9.1)). Khóa AES của mỗi chiều sinh từ traffic secret của chiều đó bằng `HKDF-Expand-Label(Secret, "key", "", key_length)` ([RFC 8446 mục 7.3](https://www.rfc-editor.org/rfc/rfc8446#section-7.3)). [key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md) mục 4 tính lại khóa đó từ vector của RFC 8448. [record.md](../../../network/application/tls/record/record.md) mục 3 dùng nó để giải mã record thật.

GCM và CCM chỉ dùng chiều mã hóa của AES (mục 8). GCM tính khóa băm $H = E_K(0^{128})$ ([SP 800-38D mục 7.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=23)), và mã hóa dữ liệu bằng cách XOR từng block với $E_K$ của một counter block ([SP 800-38D mục 6.5](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf#page=21)). Vì vậy cả mã hóa lẫn giải mã record TLS 1.3 chỉ gọi $E_K$. Các counter block độc lập với nhau, nên AES-NI xen được 8 block như ở mục 10.2. [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 9 nói về chế độ CTR bên trong GCM. Ở chế độ ECB, AES-256 tốn 1.38 lần AES-128 trên P-core, gần tỉ lệ số vòng 14/10 (mục 10.3). Nếu GCM cũng xen 8 block như ECB, phần AES của suite `13 02` sẽ tốn khoảng chừng đó so với suite `13 01`. Note chưa đo điều này trên chính GCM.

TLS 1.2 dùng AES theo hai cách. Suite bắt buộc của RFC 5246 là `TLS_RSA_WITH_AES_128_CBC_SHA` ([RFC 5246 mục 9](https://www.rfc-editor.org/rfc/rfc5246#section-9)): AES-CBC kèm HMAC-SHA1, MAC rồi mới mã hóa. Cách ghép đó mở đường cho tấn công Lucky Thirteen ([hmac.md](../../hash/hmac/hmac.md) mục 9.3). Cách thứ hai là các suite AES-GCM ([RFC 5288 mục 3](https://www.rfc-editor.org/rfc/rfc5288#section-3)).

## 14. Sai lầm thường gặp

1. **Mã hóa dữ liệu dài bằng AES từng block một (ECB).** Block bản rõ giống nhau cho block bản mã giống nhau (mục 2). Dùng một chế độ AEAD như AES-GCM.
2. **Coi giải mã không báo lỗi là khóa đúng và dữ liệu nguyên vẹn.** $D_K$ trả về 16 byte với mọi khóa và mọi bản mã. Khóa sai hay một bit bản mã bị sửa chỉ cho ra một block khác hẳn (mục 8). Muốn phát hiện sửa đổi thì dùng AEAD.
3. **Kiểm bản tự cài bằng cách mã hóa rồi giải mã lại.** Cả bốn lỗi ở mục 7.2 đều qua phép thử này 10000 trên 10000 lần. So trace với FIPS 197 phụ lục C (mục 7.1), chạy KAT và MCT của NIST, rồi so với OpenSSL trên nhiều block ngẫu nhiên (mục 9).
4. **Chỉ kiểm bằng một vector.** Ví dụ C.1 chỉ tra 142 trong 256 ô S-box, nên một ô sai vẫn cho đúng bản mã của C.1 (mục 9).
5. **Xếp trạng thái theo hàng.** FIPS xếp 16 byte vào theo cột, $s_{r,c} = \mathit{in}_{r+4c}$ (mục 4). Xếp theo hàng làm trace lệch ngay từ dòng `input` (mục 7.2).
6. **Dùng bản cài T-table khi tiến trình khác có thể đo cache.** Lab ở mục 11.2 lấy được 64 bit khóa sau 2000 lần mã hóa. Dùng AES-NI, hoặc một bản cài thời gian hằng như vpaes.
7. **Đặt `OPENSSL_ia32cap=""` để giữ mặc định.** Chuỗi rỗng xóa mọi bit tính năng ([sha256.md](../../hash/sha/sha256/sha256.md) mục 9.5), kể cả bit 57 và bit 41. OpenSSL khi đó bỏ cả AES-NI lẫn vpaes và dùng `AES_encrypt`, chậm hơn 62 lần (mục 10.3). Muốn mặc định thì bỏ hẳn biến (`env -u OPENSSL_ia32cap`).

## 15. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Thành phần | Giá trị |
|:---|:---|
| Block, trạng thái | 16 byte, ma trận 4×4 xếp theo cột: $s_{r,c} = \mathit{in}_{r+4c}$ |
| Khóa, số vòng | 128, 192, 256 bit; 10, 12, 14 vòng; 11, 13, 15 khóa vòng |
| Một vòng | SubBytes, ShiftRows, MixColumns, AddRoundKey; vòng cuối bỏ MixColumns |
| GF(2⁸) | Modulo $x^8 + x^4 + x^3 + x + 1$ (`11b`); xtime là dịch trái, rồi XOR `1b` nếu bit 7 bằng 1 |
| S-box | $S(b) = A(b^{-1}) \oplus$ `63`, với $A$ là phép affine; $S$(`53`) = `ed` |
| ShiftRows | Hàng $r$ xoay trái $r$ byte |
| MixColumns | Hàng đầu `02 03 01 01`, nghịch đảo `0e 0b 0d 09`; branch number 5 |
| KeyExpansion | $w[i] = w[i - N_k] \oplus \mathit{temp}$; RotWord, SubWord, Rcon `01 02 04 08 10 20 40 80 1b 36` |
| Giải mã tương đương | Thứ tự phép như mã hóa, khóa vòng 1 tới $N_r - 1$ qua InvMixColumns |
| Kiểm bản cài | Trace FIPS 197 (2001) phụ lục C, KAT và MCT của CAVP, so với OpenSSL |
| AES-NI, CPU đo | AESENC: độ trễ 3 chu kỳ, 2 lệnh mỗi chu kỳ; OpenSSL ECB AES-128 0.336 cycles/byte trên P-core |
| Tấn công | Biclique $2^{126.1}$ với AES-128, chỉ là lý thuyết; rủi ro thật là kênh kề và dùng sai |
| TLS 1.3 | `13 01` AES-128-GCM (bắt buộc), `13 02` AES-256-GCM, `13 04` và `13 05` AES-128-CCM |

</div>

- AES là một hoán vị trên block 16 byte. Mã hóa dữ liệu dài cần một chế độ, và TLS 1.3 chỉ dùng chiều mã hóa của AES bên trong GCM hay CCM.
- Tính phi tuyến đến từ phép nghịch đảo trong S-box. Phép affine bỏ cấu trúc đại số và điểm bất động. ShiftRows và MixColumns làm thay đổi một byte lan ra cả block sau 2 vòng.
- Tự cài thì so từng bước với FIPS 197, chạy bộ vector của NIST, so với OpenSSL. Chạy thật thì dùng AES-NI qua OpenSSL.

## 16. Nguồn tham khảo

- NIST, FIPS 197-upd1, *Advanced Encryption Standard (AES)*, công bố 2001, cập nhật 2023, mục 1, 3.4, 4.2, 4.4, 5.1 tới 5.3, 6.4, Table 3 tới 6, phụ lục A, B, C, D. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197-upd1.pdf)
- NIST, FIPS 197, *Advanced Encryption Standard (AES)*, 2001, trang thông báo thu hồi năm 2023, mục 4.2 (ví dụ {57} • {83}), 5.3.5 (lý do của phép giải mã tương đương), phụ lục C (trạng thái sau từng bước). [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.197.pdf)
- J. Daemen, V. Rijmen, *AES Proposal: Rijndael*, bản 2, 1999, mục 3 (vòng cuối), 5.2.1 (T-table), 7.2 (S-box), 7.3.1 (branch number), 8.2.1 tới 8.2.4 (cận wide trail: Theorem 1, Lemma 1, Theorem 2). [csrc.nist.gov](https://csrc.nist.gov/csrc/media/projects/cryptographic-standards-and-guidelines/documents/aes-development/rijndael-ammended.pdf)
- J. Nechvatal và cộng sự, *Report on the Development of the Advanced Encryption Standard (AES)*, Journal of Research of NIST 106(3), 2001, mục 1 (lịch sử cuộc thi). [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/jres/106/3/j63nec.pdf)
- NIST, *AES Development*, trang lưu trữ, ngày 2/10/2000 chọn Rijndael. [csrc.nist.gov](https://csrc.nist.gov/projects/cryptographic-standards-and-guidelines/archived-crypto-projects/aes-development)
- L. E. Bassham III, *The Advanced Encryption Standard Algorithm Validation Suite (AESAVS)*, NIST, 2002, mục 6.2 (KAT), 6.4.1 (MCT cho ECB), phụ lục B tới E. [csrc.nist.gov](https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/aes/AESAVS.pdf)
- NIST CAVP, *AES Known Answer Test Vectors* (KAT_AES.zip) và *AES Monte Carlo Test Vectors* (aesmct.zip), file sinh năm 2011. [csrc.nist.gov](https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/aes/KAT_AES.zip)
- M. Dworkin, NIST SP 800-38A, *Recommendation for Block Cipher Modes of Operation: Methods and Techniques*, 2001, mục 6.1 tới 6.5, phụ lục F.1.1. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38a.pdf)
- M. Dworkin, NIST SP 800-38D, *Recommendation for Block Cipher Modes of Operation: Galois/Counter Mode (GCM) and GMAC*, 2007, mục 5.1, 6.5, 7.1. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38d.pdf)
- M. Dworkin, NIST SP 800-38C, *Recommendation for Block Cipher Modes of Operation: The CCM Mode for Authentication and Confidentiality*, 2004, sửa 2007, mục 5.1. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf)
- S. Gueron, Intel, *Intel Advanced Encryption Standard (AES) New Instructions Set*, white paper 323641-001, bản 3.0, 2010, trang 13, 16, 18, 20 (RotWord, các lệnh), 23 (kênh kề), 26 tới 28 (mở rộng khóa AES-192, AES-256). [intel.com](https://www.intel.com/content/dam/doc/white-paper/advanced-encryption-standard-new-instructions-set-paper.pdf)
- Intel, *Intel 64 and IA-32 Architectures Software Developer's Manual, Volume 2A*, bản 093, 2026, trang 3-46 (AESENC) và 3-58 (AESKEYGENASSIST). [cdrdv2-public.intel.com](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf)
- Intel, *Intel 64 and IA-32 Architectures Software Developer's Manual, Volume 1*, bản 093, 2026, Table 21-9 (CPUID leaf 01H, thanh ghi ECX). [cdrdv2-public.intel.com](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf)
- D. J. Bernstein, *Cache-timing attacks on AES*, 2005, tóm tắt, mục 1, 5 và 6. [cr.yp.to](https://cr.yp.to/antiforgery/cachetiming-20050414.pdf)
- D. A. Osvik, A. Shamir, E. Tromer, *Cache Attacks and Countermeasures: the Case of AES*, CT-RSA 2006, bản mở rộng sửa ngày 20/11/2005, mục 1, 3.2, 3.4, 3.5. [cs.tau.ac.il](https://www.cs.tau.ac.il/~tromer/papers/cache.pdf)
- M. Hamburg, *Accelerating AES with Vector Permute Instructions*, CHES 2009, tóm tắt, mục 2.2, 2.4 và 3.5. [shiftleft.org](https://shiftleft.org/papers/vector_aes/vector_aes.pdf)
- A. Bogdanov, D. Khovratovich, C. Rechberger, *Biclique Cryptanalysis of the Full AES*, ASIACRYPT 2011, tóm tắt. [link.springer.com](https://link.springer.com/content/pdf/10.1007/978-3-642-25385-0_19.pdf)
- A. Biryukov, D. Khovratovich, *Related-key Cryptanalysis of the Full AES-192 and AES-256*, ASIACRYPT 2009, tóm tắt, mục 4.1 (mô hình related-key). [link.springer.com](https://link.springer.com/content/pdf/10.1007/978-3-642-10366-7_1.pdf)
- L. K. Grover, *A fast quantum mechanical algorithm for database search*, 1996, tóm tắt. [arxiv.org](https://arxiv.org/abs/quant-ph/9605043)
- NIST, *Submission Requirements and Evaluation Criteria for the Post-Quantum Cryptography Standardization Process*, 2016, mục 4.A.5 (các mức an toàn). [csrc.nist.gov](https://csrc.nist.gov/CSRC/media/Projects/Post-Quantum-Cryptography/documents/call-for-proposals-final-dec-2016.pdf)
- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018, mục 1.2 (chỉ còn AEAD), 5.5 (giới hạn khóa), 7.3 (traffic key), 9.1 (thành phần bắt buộc), phụ lục B.4 (cipher suite). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- D. McGrew, RFC 5116, *An Interface and Algorithms for Authenticated Encryption*, 2008, mục 1 (định nghĩa AEAD), 5.1 tới 5.3 (độ dài khóa của AES-GCM và AES-CCM). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5116)
- D. McGrew, D. Bailey, RFC 6655, *AES-CCM Cipher Suites for Transport Layer Security (TLS)*, 2012, mục 6.1 (AEAD_AES_128_CCM_8). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6655)
- T. Dierks, E. Rescorla, RFC 5246, *The Transport Layer Security (TLS) Protocol Version 1.2*, 2008, mục 9 (cipher suite bắt buộc). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5246)
- J. Salowey, A. Choudhury, D. McGrew, RFC 5288, *AES Galois Counter Mode (GCM) Cipher Suites for TLS*, 2008, mục 3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5288)
- OpenSSL 3.0.2, [include/crypto/aes_platform.h](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/crypto/aes_platform.h) (bit 57 và bit 41), [providers/implementations/ciphers/cipher_aes_hw.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_hw.c) và [cipher_aes_hw_aesni.inc](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_hw_aesni.inc) (chọn bản cài), [crypto/aes/asm/aesni-x86_64.pl](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aesni-x86_64.pl), [crypto/aes/asm/vpaes-x86_64.pl](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/vpaes-x86_64.pl), [crypto/aes/asm/aes-x86_64.pl](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aes-x86_64.pl), [crypto/aes/asm/aes-586.pl](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aes-586.pl), [crypto/aes/aes_core.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/aes_core.c), [crypto/aes/build.info](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/build.info), [OPENSSL_ia32cap(3)](https://www.openssl.org/docs/man3.0/man3/OPENSSL_ia32cap.html).
