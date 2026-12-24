# AES-CCM (Counter with CBC-MAC)

> Đọc sau [aes.md](../aes/aes.md), [aes-ctr.md](../aes-ctr/aes-ctr.md) và mục 2 của [aes-gcm.md](../aes-gcm/aes-gcm.md). CCM mã hóa bằng CTR, phần đã viết ở aes-ctr.md. Tag của CCM là CBC-MAC: mã hóa CBC với IV bằng 0, rồi chỉ giữ block cuối. Note này nói cách CCM xếp dữ liệu thành block, cách tính và kiểm tag, và cách dùng CCM đúng trong OpenSSL và TLS.
>
> Điều đáng ngạc nhiên nhất: CBC-MAC thô (raw CBC-MAC), tức CBC-MAC không kèm độ dài message, bị làm giả tag (forgery) chỉ sau khi kẻ tấn công xin được tag của một message. Nếu $T$ là tag của message một block $M$, thì $T$ cũng là tag của message hai block $M \,\|\, (M \oplus T)$, với mọi khóa. Lab ở mục 4.2 giả thành công 1000/1000 lần. CCM chặn được phép giả này nhờ một chi tiết: block đầu tiên $B_0$ chứa độ dài payload. Hai message dài khác nhau vì vậy có hai chuỗi CBC-MAC khác nhau ngay từ block đầu.
>
> Số đo lấy trên Ubuntu 22.04 (kernel 6.8), OpenSSL 3.0.2, g++ 11.4, pdftotext 22.02 (poppler-utils) và CPU Intel Core Ultra 7 165H. CPU này là x86-64, có AES-NI, và có hai loại lõi là P-core và E-core. Các chương trình dùng thư viện [code/ccm.hpp](code/ccm.hpp). Thư viện này dựng trên [gcm.hpp](../aes-gcm/code/gcm.hpp) của note AES-GCM (chỉ dùng hàm so tag), [ctr.hpp](../aes-ctr/code/ctr.hpp) của note AES-CTR và [aes.hpp](../aes/code/aes.hpp) của note AES. Mọi chương trình lưu vào thư mục của note, cạnh `aes-ccm.md`. Chương trình include `code/ccm.hpp` theo đường dẫn tương đối. `ccm.hpp` include `../../aes-gcm/code/gcm.hpp`, và hai thư viện kia include tiếp theo cùng cách, nên vị trí này là bắt buộc.

## 1. Ý chính cần nắm

> CCM = CTR + CBC-MAC trên cùng một khóa. Tag $T$ là CBC-MAC của chuỗi block $B_0 B_1 \ldots B_r$. $B_0$ chứa nonce và độ dài payload, các block sau chứa độ dài AAD, AAD và payload. Payload được mã hóa bằng CTR từ counter block $\mathit{Ctr}_1$, còn $T$ được che bằng $S_0 = E_K(\mathit{Ctr}_0)$. Vì MAC tính trên bản rõ, bên nhận phải giải mã hết rồi mới biết message có thật hay không. Vì $B_0$ chứa độ dài, bên gửi phải biết độ dài trước khi tính block đầu tiên.

- **Là gì**: một chế độ AEAD (Authenticated Encryption with Associated Data) cho block cipher có block 128 bit. Whiting, Housley và Ferguson thiết kế CCM để thay chế độ OCB, vướng bằng sáng chế, trong bản nháp IEEE 802.11i ([Rogaway 2011, mục 11.1](https://web.cs.ucdavis.edu/~rogaway/papers/modes.pdf#page=123)). CCM được chuẩn hóa trong [RFC 3610](https://www.rfc-editor.org/rfc/rfc3610) năm 2003 và trong NIST SP 800-38C năm 2004. Một lần gọi nhận khóa $K$, nonce $N$ dài 7-13 byte, AAD $A$ và payload $P$ (bản rõ cần mã hóa). Kết quả là $P$ đã mã hóa, nối với tag đã che dài $t$ byte, với $t$ chẵn từ 4 tới 16.
- **Để làm gì**: TLS 1.3 có hai cipher suite CCM, `TLS_AES_128_CCM_SHA256` và `TLS_AES_128_CCM_8_SHA256` ([RFC 8446 phụ lục B.4](https://www.rfc-editor.org/rfc/rfc8446#appendix-B.4)). Không suite nào trong hai suite này là bắt buộc ([RFC 8446 mục 9.1](https://www.rfc-editor.org/rfc/rfc8446#section-9.1)), và OpenSSL 3.0.2 không bật sẵn chúng (mục 10.1). IPsec ESP cũng dùng CCM ([RFC 4309](https://www.rfc-editor.org/rfc/rfc4309)).
- **Vì sao cần hiểu cơ chế**: mỗi block payload tốn hai lần AES, và một trong hai lần nằm trên chuỗi phụ thuộc của CBC-MAC. Điều này giải thích vì sao CCM tốn 33.8 chu kỳ mỗi block trên P-core, gấp 3.42 lần GCM (mục 9). Cơ chế cũng giải thích giao diện EVP của OpenSSL. Tag được kiểm ở `EVP_DecryptUpdate`, còn `EVP_DecryptFinal_ex` của CCM luôn trả về 1, nên code kiểm tag theo kiểu GCM nhận mọi tag giả (mục 6.2). Nó còn giải thích vì sao một bản cài (implementation) qua hết 2880 ca của bộ vector CAVP (Cryptographic Algorithm Validation Program) của NIST vẫn sai khi AAD dài từ 65280 byte (mục 7.2).

## 2. Cấu trúc CCM

CCM dùng giao diện AEAD của [RFC 5116](https://www.rfc-editor.org/rfc/rfc5116#section-2.1), đã viết ở [aes-gcm.md](../aes-gcm/aes-gcm.md) mục 2. Phép mã hóa nhận khóa $K$, nonce $N$, payload $P$ và AAD $A$, rồi trả về bản mã kèm tag. Phép giải mã trả về $P$, hay FAIL khi đầu vào không xác thực. [RFC 5116 mục 5.3](https://www.rfc-editor.org/rfc/rfc5116#section-5.3) và [mục 5.4](https://www.rfc-editor.org/rfc/rfc5116#section-5.4) định nghĩa hai thuật toán dùng CCM:

<div align="center">

| Tham số | `AEAD_AES_128_CCM` | `AEAD_AES_256_CCM` |
|:---|:---|:---|
| `K_LEN`, độ dài khóa | 16 byte | 32 byte |
| `N_MIN` và `N_MAX`, độ dài nonce | 12 byte | 12 byte |
| Độ dài tag $t$ | 16 byte | 16 byte |
| `P_MAX`, payload dài nhất | $2^{24} - 1$ byte | $2^{24} - 1$ byte |
| `A_MAX`, AAD dài nhất | $2^{64} - 1$ byte | $2^{64} - 1$ byte |
| `C_MAX`, bản mã dài nhất, kể cả tag | $2^{24} + 15$ byte | $2^{24} + 15$ byte |

</div>

[RFC 6655 mục 6.1](https://www.rfc-editor.org/rfc/rfc6655#section-6.1) thêm `AEAD_AES_128_CCM_8`, giống `AEAD_AES_128_CCM` nhưng tag chỉ dài 8 byte. TLS 1.3 dùng biến thể này trong suite `TLS_AES_128_CCM_8_SHA256` (mục 10.1).

Hai tài liệu gốc dùng hai bộ tên. [SP 800-38C](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=18) gọi số byte của nonce, AAD, payload và tag là $n$, $a$, $p$ và $t$. Nó gọi số byte của trường độ dài là $q$. [RFC 3610 mục 2](https://www.rfc-editor.org/rfc/rfc3610#section-2) gọi $t$ là $M$ và $q$ là $L$. SP 800-38C chỉ đặt tên $T$ cho MAC bên trong, còn RFC 3610 gọi MAC đã che là $U$. Note dùng tên của SP 800-38C, cộng thêm tên $U$.

Quá trình mã hóa (generation-encryption) ở [SP 800-38C mục 6.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=15) có tám bước:

$$
\begin{aligned}
1.\;& B_0, B_1, \ldots, B_r = \mathrm{format}(N, A, P) \\
2.\;& Y_0 = E_K(B_0) \\
3.\;& Y_i = E_K(B_i \oplus Y_{i-1}), \quad i = 1, \ldots, r \\
4.\;& T = \mathrm{MSB}_{8t}(Y_r) \\
5.\;& \mathit{Ctr}_0, \mathit{Ctr}_1, \ldots, \mathit{Ctr}_m, \quad m = \lceil p/16 \rceil \\
6.\;& S_j = E_K(\mathit{Ctr}_j), \quad j = 0, 1, \ldots, m \\
7.\;& S = S_1 \,\|\, S_2 \,\|\, \cdots \,\|\, S_m \\
8.\;& C = \big(P \oplus \mathrm{MSB}_{8p}(S)\big) \,\|\, \big(T \oplus \mathrm{MSB}_{8t}(S_0)\big)
\end{aligned}
$$

SP 800-38C viết $\mathrm{CIPH}_K$, note này viết $E_K$ cho AES với khóa $K$. SP 800-38C tính độ dài theo bit, $\mathit{Tlen} = 8t$ và $\mathit{Plen} = 8p$. $\mathrm{MSB}_s$ lấy $s$ bit đầu, $\|$ là phép nối, và $\lceil x \rceil$ là số nguyên nhỏ nhất không nhỏ hơn $x$. Ý nghĩa của từng bước:

- **Bước 1** gọi hàm định dạng (formatting function). Hàm này xếp nonce, các độ dài, AAD và payload thành các block 16 byte (mục 3).
- **Bước 2-4** là CBC-MAC trên các block đó: CBC với IV bằng 0, chỉ giữ block cuối $Y_r$ (mục 4). Đầu vào là payload chưa mã hóa.
- **Bước 5-7** sinh keystream của CTR. Counter block $\mathit{Ctr}_j$ gồm một byte cờ, nonce và chỉ số $j$ (mục 3.5).
- **Bước 8** XOR payload với keystream bắt đầu từ $S_1$, rồi nối thêm $T$ đã che bằng $S_0$ (mục 5). SP 800-38C gọi cả output này là $C$. Ngoài công thức ở đây và ở mục 6.1, note gọi phần payload đã mã hóa là $C$ và tag đã che là $U$, nên output là $C \,\|\, U$.

Hình dưới đây vẽ thuật toán với nonce 12 byte, AAD một block và payload hai block. Hàng trên là chuỗi CBC-MAC trên bản rõ. Hàng dưới là CTR, trong đó $S_0$ chỉ dùng để che tag:

<p align="center">
  <img src="images/ccm_structure.svg" alt="Cấu trúc AES-CCM. B0, B1 chứa AAD, B2 và B3 chứa payload đi qua chuỗi CBC-MAC: E_K của B0 cho Y0, mỗi block sau được XOR với Y trước rồi qua E_K, Y3 cắt còn t byte thành T. Ctr1 và Ctr2 qua E_K thành S1, S2, XOR với P1, P2 thành C1, C2. Ctr0 qua E_K thành S0, XOR với T thành U">
</p>

Một message tốn $(r + 1) + (m + 1)$ lần gọi AES: $r + 1$ lần cho CBC-MAC và $m + 1$ lần cho CTR. Với AAD chiếm $u$ block (tính cả phần mã hóa độ dài), $r = u + m$. GCM chỉ cần $m + 1$ lần AES, vì phần xác thực của GCM dùng phép nhân trong $GF(2^{128})$ ([aes-gcm.md](../aes-gcm/aes-gcm.md) mục 3).

Cấu trúc này có ba hệ quả, mỗi hệ quả có mục riêng:

- **MAC tính trên bản rõ.** Bên nhận không kiểm được tag trước khi giải mã, khác với GCM (mục 6.1).
- **Độ dài nằm ở đầu chuỗi.** $B_0$ chứa độ dài payload, và block AAD đầu tiên chứa độ dài AAD. Bên gửi phải biết cả hai độ dài trước khi bắt đầu. Rogaway và Wagner viết: "CCM fails to be on-line in both the plaintext and the associated data" ([A Critique of CCM, mục 3.1](https://web.cs.ucdavis.edu/~rogaway/papers/ccm.pdf#page=4)). Cùng mục đó định nghĩa on-line là xử lý được dữ liệu khi nó đến dần, với bộ nhớ cố định, không cần biết trước khi nào dữ liệu hết. [RFC 3610 mục 6](https://www.rfc-editor.org/rfc/rfc3610#section-6) chấp nhận điều này vì "in almost all environments, message or packet lengths are known in advance".
- **Một khóa cho hai việc.** CTR và CBC-MAC dùng chung khóa $K$ ([SP 800-38C mục 5.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=13)). SP 800-38C đòi $B_0$ khác mọi counter block dùng với khóa đó, và mục 3.5 chỉ ra cách định dạng bảo đảm điều này.

## 3. Định dạng đầu vào

SP 800-38C không cố định cách xếp block. [Mục 5.4](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=14) chỉ đòi hàm định dạng có ba tính chất:

1. $B_0$ xác định duy nhất nonce $N$.
2. Chuỗi block xác định duy nhất $P$ và $A$. Hơn nữa, với hai bộ $(N, P, A)$ và $(N, P', A')$ khác nhau, luôn có một chỉ số $i \le \min(r, r')$ mà $B_i \ne B'_i$. Nói cách khác, chuỗi block của bộ này không bao giờ là tiền tố của chuỗi block của bộ kia.
3. $B_0$ khác mọi counter block dùng với khóa đó.

Phụ lục A của SP 800-38C cho một hàm định dạng và một hàm sinh counter block thỏa ba tính chất trên. RFC 3610 dùng đúng cách mã hóa này. Các mục con dưới đây đi qua từng phần.

### 3.1. Tham số n, q và t

[Phụ lục A.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=18) đặt các điều kiện sau, với mọi độ dài tính theo byte:

$$
t \in \{4, 6, 8, \ldots, 16\}, \qquad q \in \{2, 3, \ldots, 8\}, \qquad n \in \{7, 8, \ldots, 13\}, \qquad n + q = 15, \qquad p < 2^{8q}, \qquad a < 2^{64}
$$

Điều kiện $n + q = 15$ là một sự đánh đổi. Nonce dài thêm 1 byte thì trường độ dài ngắn đi 1 byte, và payload dài nhất giảm $2^8$ lần. Đổi lại, số nonce khác nhau, $2^{8n}$, tăng $2^8$ lần. RFC 5116 chọn $n = 12$, $q = 3$ và $t = 16$ cho `AEAD_AES_128_CCM`. Các vector của RFC 3610 dùng $n = 13$, $q = 2$. Mục 8.1 có bảng cho đủ bảy giá trị của $n$, và chạy OpenSSL ở hai phía của các giới hạn $n$, $t$ và $p$.

### 3.2. Block B0

$B_0$ gồm một byte cờ, nonce và độ dài payload ([SP 800-38C phụ lục A.2.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=19)). SP 800-38C viết $[x]_s$ cho số $x$ viết thành $s$ bit, byte cao trước. Cột cuối là $B_0$ của ví dụ 1 ở phụ lục C, với $n = 7$, $q = 8$, $t = 4$ và $p = 4$; lab ở cuối mục 3 kiểm lại giá trị này:

<div align="center">

| Offset | Độ dài | Trường | Nội dung | Ví dụ 1 của SP 800-38C |
|---:|---:|:---|:---|:---|
| 0 | 1 byte | Flags | Bit 7 là Reserved = 0, bit 6 là Adata, bit 5-3 là $[(t-2)/2]_3$, bit 2-0 là $[q-1]_3$ | `4f` |
| 1 | $n = 15 - q$ byte | $N$ | Nonce | `10111213141516` |
| $16 - q$ | $q$ byte | $Q$ | $[p]_{8q}$, độ dài payload | `0000000000000004` |

</div>

Bit Adata bằng 1 khi $a > 0$. Trường $(t-2)/2$ nhận giá trị từ 1 tới 7, vì $t$ chẵn từ 4 tới 16. SP 800-38C ghi rõ giá trị `000` "does not correspond to a permitted value of t or q". RFC 3610 viết cùng byte cờ thành công thức $\mathit{Flags} = 64 \cdot \mathit{Adata} + 8 M' + L'$, với $M' = (M-2)/2$ và $L' = L - 1$ ([RFC 3610 mục 2.2](https://www.rfc-editor.org/rfc/rfc3610#section-2.2)). Lab ở cuối mục đọc lại các tham số từ byte cờ $f$ của $B_0$ mẫu ở phụ lục A.2.1 theo công thức sau:

$$
\mathit{Adata} = (f \gg 6) \mathbin{\&} 1, \qquad t = 2\,\big((f \gg 3) \mathbin{\&} 7\big) + 2, \qquad q = (f \mathbin{\&} 7) + 1, \qquad n = 15 - q
$$

$B_0$ không đi trên dây. Bên nhận tự dựng $B_0$ từ nonce, độ dài tag đã cố định cho khóa, và độ dài payload suy ra từ độ dài bản mã. Một byte sai ở bất kỳ trường nào cũng làm $Y_0$ khác, và tag tính lại không khớp tag nhận được (mục 6.1).

### 3.3. Block của AAD

Khi $a = 0$, bit Adata bằng 0 và không có block AAD nào. Khi $a > 0$, CCM ghép phần mã hóa của $a$, rồi $A$, rồi thêm byte 0 cho tròn block ([SP 800-38C phụ lục A.2.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=19)). Các block này là $B_1, \ldots, B_u$. Phần mã hóa của $a$ dài 2, 6 hay 10 byte:

$$
\mathrm{enc}(a) = \begin{cases} [a]_{16} & 0 < a < 2^{16} - 2^{8} \\ \texttt{0xff} \,\|\, \texttt{0xfe} \,\|\, [a]_{32} & 2^{16} - 2^{8} \le a < 2^{32} \\ \texttt{0xff} \,\|\, \texttt{0xff} \,\|\, [a]_{64} & 2^{32} \le a < 2^{64} \end{cases}
$$

Ngưỡng $2^{16} - 2^{8} = 65280$, tức `0xff00`, giữ cho dạng 2 byte không bao giờ bắt đầu bằng `0xff`. Nhờ vậy hai byte đầu đủ để phân biệt ba dạng. Các tổ hợp còn lại, như `0x0000` hay `0xff00`, được để dành (reserved). RFC 3610 ghi cùng quy tắc thành bảng ở [mục 2.2](https://www.rfc-editor.org/rfc/rfc3610#section-2.2).

### 3.4. Block của payload

Sau các block AAD là $P$ thêm byte 0 cho tròn block, thành $B_{u+1}, \ldots, B_r$ với $r = u + \lceil p/16 \rceil$ ([SP 800-38C phụ lục A.2.3](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=20)). Payload rỗng thì không có block nào. Khác GCM, CCM không có block độ dài ở cuối, vì mọi độ dài đã nằm ở đầu chuỗi.

### 3.5. Counter block

Counter block $\mathit{Ctr}_i$ dùng cùng nonce, nhưng byte cờ chỉ còn $q - 1$ ([SP 800-38C phụ lục A.3](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=20)):

<div align="center">

| Offset | Độ dài | Trường | Nội dung | $\mathit{Ctr}_1$ của ví dụ 1 |
|---:|---:|:---|:---|:---|
| 0 | 1 byte | Flags | Bit 7-6 là Reserved = 0, bit 5-3 là `000`, bit 2-0 là $[q-1]_3$ | `07` |
| 1 | $n$ byte | $N$ | Nonce | `10111213141516` |
| $16 - q$ | $q$ byte | $[i]_{8q}$ | Chỉ số counter $i = 0, 1, 2, \ldots$ | `0000000000000001` |

</div>

SP 800-38C ghi lý do của ba bit 0: "Bits 3, 4, and 5 shall also be set to 0, to ensure that all the counter blocks are distinct from B0". Ở $B_0$, ba bit này là $(t-2)/2$, luôn khác `000`. Vì vậy byte cờ của $B_0$ không bao giờ bằng byte cờ của một counter block, dù cùng khóa và cùng nonce. Đây là tính chất 3 ở đầu mục. Nhờ nó, $Y_0 = E_K(B_0)$, giá trị mở đầu chuỗi CBC-MAC, không bao giờ trùng một block keystream $S_i$. Nếu $Y_0$ trùng $S_i$, người biết $P_i$ sẽ đọc được $Y_0 = S_i = C_i \oplus P_i$, một giá trị bên trong của CBC-MAC. [RFC 3610 mục 2.3](https://www.rfc-editor.org/rfc/rfc3610#section-2.3) ghi cùng lý do cho các block mà RFC gọi là $A_i$. [Mục 4](https://www.rfc-editor.org/rfc/rfc3610#section-4) của RFC giải thích vì sao vậy là đủ để CTR và CBC-MAC dùng chung khóa: "All the A blocks are different, and they are different from the B_0 block. If the block cipher behaves like a random permutation, then the outputs are independent of each other".

Hình dưới đây đặt hai bố cục cạnh nhau với nonce 12 byte, tag 16 byte và AAD khác rỗng. Ô đỏ là ba bit phân biệt hai loại block:

<p align="center">
  <img src="images/b0_ctr_layout.svg" alt="Bố cục 16 byte của B0 và Ctr_i với nonce 12 byte. B0 gồm byte cờ 7a, nonce 12 byte và Q 3 byte. Ctr_i gồm byte cờ 02, cùng nonce và chỉ số i 3 byte. Cờ 7a là 0 1 111 010: Reserved, Adata, (t-2)/2 = 7, q-1 = 2. Cờ 02 là 00 000 010: hai bit Reserved, 000, q-1 = 2">
</p>

Chương trình dưới đây tải SP 800-38C và đọc bốn ví dụ ở phụ lục C. Nó dựng lại mọi block $B_i$ và $\mathit{Ctr}_i$ tài liệu in ra, rồi so từng block. Nó giải mã $B_0$ của ví dụ 1 và $B_0$ mẫu ở phụ lục A.2.1. Cuối cùng nó liệt kê mọi byte cờ có thể có của hai loại block, và in phần mã hóa của $a$ quanh các ngưỡng:

<details>
<summary>Code</summary>

```cpp
// Shows that ccm::format and ccm::counter reproduce the blocks B and Ctr_i of
// SP 800-38C Appendix C, and decodes the B0 flags octet by hand. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra format.cpp -o format && ./format

#include "code/ccm.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <string>
#include <vector>

using ccm::block;
using ccm::bytes;

std::vector<std::string> lines;  // the pdftotext output, lines[0] is line 1
std::size_t skipped = 0;         // indented lines without hex groups

// One printed field: its source line and its hex values, split at "...".
struct field {
    std::size_t line = 0;
    std::vector<bytes> parts;
    bytes all() const {
        bytes r;
        for (const bytes& p : parts)
            r.insert(r.end(), p.begin(), p.end());
        return r;
    }
};

bool is_hex_group(const std::string& s) {
    if (s.empty() || s.size() > 8 || s.size() % 2)
        return false;
    for (char c : s)
        if (!std::isxdigit(static_cast<unsigned char>(c)) || std::isupper(static_cast<unsigned char>(c)))
            return false;
    return true;
}

std::vector<std::string> words(const std::string& s) {
    std::vector<std::string> w;
    std::string cur;
    for (char c : s) {
        if (c == ' ' || c == '\t' || c == '\f') {
            if (!cur.empty())
                w.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty())
        w.push_back(cur);
    return w;
}

// Takes the leading hex groups of a line (at most 4). Margin text in a
// non-ASCII font, to the right of the groups, is never a hex group.
bool take_hex(const std::vector<std::string>& w, std::size_t from, bytes& out) {
    std::size_t k = from;
    for (; k < w.size() && k < from + 4 && is_hex_group(w[k]); ++k) {
        bytes b = aes::from_hex(w[k]);
        out.insert(out.end(), b.begin(), b.end());
    }
    return k > from;
}

// Fields of one example: "X: groups" then indented lines with more groups,
// "..." for a gap; indented lines without groups (margin text) are skipped;
// a blank line or a new label ends the field.
std::map<std::string, field> parse_example(std::size_t from, std::size_t to) {
    std::map<std::string, field> f;
    const std::regex label(R"(^\f?([A-Za-z]+[0-9]?):\s)");
    for (std::size_t i = from; i < to; ++i) {
        std::smatch m;
        if (!std::regex_search(lines[i], m, label))
            continue;
        field& x = f[m[1]];
        x.line = i + 1;
        x.parts.emplace_back();
        take_hex(words(lines[i]), 1, x.parts.back());
        for (std::size_t j = i + 1; j < to; ++j) {
            const std::string& s = lines[j];
            const std::vector<std::string> w = words(s);
            if (w.empty() || (s[0] != ' ' && s[0] != '\f'))
                break;
            if (w[0] == "...")
                x.parts.emplace_back();
            else if (!take_hex(w, 0, x.parts.back()))
                ++skipped;
        }
    }
    return f;
}

std::string hex(const std::uint8_t* p, std::size_t n) { return aes::to_hex(p, n); }

int main() {
    std::ifstream in("nistspecialpublication800-38c.txt");
    for (std::string s; std::getline(in, s);)
        lines.push_back(s);

    // Appendix C: the heading line without TOC dots, then C.1 .. C.4.
    std::size_t app_c = 0, app_d = lines.size();
    std::vector<std::size_t> ex;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::string s = lines[i][0] == '\f' ? lines[i].substr(1) : lines[i];
        if (s == "Appendix C: Example Vectors")
            app_c = i;
        else if (app_c && s.rfind("Appendix D:", 0) == 0)
            app_d = i;
        else if (app_c && std::regex_search(s, std::regex(R"(^C\.[1-4]\s+Example [1-4]$)")))
            ex.push_back(i);
    }
    ex.push_back(app_d);
    std::printf("Appendix C at line %zu, examples at lines %zu %zu %zu %zu\n", app_c + 1,
                ex[0] + 1, ex[1] + 1, ex[2] + 1, ex[3] + 1);

    std::vector<block> ex1_b;
    bytes ex1_n;
    for (int e = 0; e < 4; ++e) {
        auto f = parse_example(ex[e], ex[e + 1]);
        std::smatch tm;
        std::regex_search(lines[ex[e] + 2], tm, std::regex(R"(Tlen\s*=\s*(\d+))"));
        const std::size_t t_len = std::stoul(tm[1]) / 8;
        bytes n = f["N"].all(), a = f["A"].parts[0], p = f["P"].all();
        if (e == 3)  // the 256 printed octets repeated to 524288 bits
            for (bytes once = a; a.size() < 65536;)
                a.insert(a.end(), once.begin(), once.end());
        const std::vector<block> b =
            ccm::format(n.data(), n.size(), a.data(), a.size(), p.data(), p.size(), t_len);

        // Printed B: one part, or a first part and a last part around "...".
        const std::vector<bytes>& bp = f["B"].parts;
        std::size_t shown = 0, equal = 0;
        for (std::size_t k = 0; k < bp.size(); ++k) {
            const std::size_t nb = bp[k].size() / 16;
            const std::size_t first = k == 0 ? 0 : b.size() - nb;
            for (std::size_t j = 0; j < nb; ++j, ++shown)
                equal += std::equal(b[first + j].begin(), b[first + j].end(), &bp[k][16 * j]);
        }
        std::size_t c_shown = 0, c_equal = 0;
        for (int i = 0; i < 3; ++i) {
            const std::string name = "Ctr" + std::to_string(i);
            if (!f.count(name))
                continue;
            const block c = ccm::counter(n.data(), n.size(), i);
            ++c_shown;
            c_equal += std::equal(c.begin(), c.end(), f[name].all().begin());
        }
        std::printf("ex%d B line %zu: n=%zu a=%zu p=%zu t=%zu, r+1 = %zu blocks; B %zu printed",
                    e + 1, f["B"].line, n.size(), a.size(), p.size(), t_len, b.size(), shown);
        if (bp.size() > 1)
            std::printf(" (%zu first + %zu last)", bp[0].size() / 16, bp[1].size() / 16);
        std::printf(", %zu equal; Ctr %zu printed, %zu equal\n", equal, c_shown, c_equal);
        if (e == 3) {
            std::printf("ex4: A printed %zu octets, repeated %zu times; %zu margin lines skipped\n",
                        f["A"].parts[0].size(), a.size() / f["A"].parts[0].size(), skipped);
            std::printf("ex4 B1 = %s | %s ...: [a] = ff fe [65536]_32, then A\n",
                        hex(b[1].data(), 6).c_str(), hex(b[1].data() + 6, 10).c_str());
        }
        if (e == 0) {
            ex1_b = b;
            ex1_n = n;
        }
    }

    // Example 1 annotated: n = 7, q = 8, a = 8, p = 4.
    const block& b0 = ex1_b[0];
    const int fl = b0[0];
    std::printf("Example 1:\n");
    std::printf("  B0   = %s | %s | %s   flags | N | Q=[p]_64\n", hex(&b0[0], 1).c_str(),
                hex(&b0[1], 7).c_str(), hex(&b0[8], 8).c_str());
    std::printf("  flags %02x = %d %d %d%d%d %d%d%d: Reserved %d, Adata %d, [(t-2)/2]_3 = %d, "
                "[q-1]_3 = %d\n", fl, fl >> 7, fl >> 6 & 1, fl >> 5 & 1, fl >> 4 & 1, fl >> 3 & 1,
                fl >> 2 & 1, fl >> 1 & 1, fl & 1, fl >> 7, fl >> 6 & 1, fl >> 3 & 7, fl & 7);
    std::printf("         -> t = %d, q = %d, n = 15 - q = %d, p = %d\n", 2 * (fl >> 3 & 7) + 2,
                (fl & 7) + 1, 15 - ((fl & 7) + 1), b0[15]);
    std::printf("  B1   = %s | %s | %s   [a]_16 | A | 6 zero octets\n", hex(&ex1_b[1][0], 2).c_str(),
                hex(&ex1_b[1][2], 8).c_str(), hex(&ex1_b[1][10], 6).c_str());
    std::printf("  B2   = %s | %s   P | 12 zero octets\n", hex(&ex1_b[2][0], 4).c_str(),
                hex(&ex1_b[2][4], 12).c_str());
    for (int i = 0; i < 2; ++i) {
        const block c = ccm::counter(ex1_n.data(), 7, i);
        std::printf("  Ctr%d = %s | %s | %s   flags | N | [%d]_64\n", i, hex(&c[0], 1).c_str(),
                    hex(&c[1], 7).c_str(), hex(&c[8], 8).c_str(), i);
    }

    // A.2.1 worked example: B0 in binary on the two lines after "if B0 is".
    std::size_t w = 0;
    while (lines[w].find("For example, if B0 is") == std::string::npos)
        ++w;
    std::size_t bl = w + 1;
    while (lines[bl].find("01101110") == std::string::npos)
        ++bl;
    std::string text;
    for (std::size_t i = bl; i < bl + 12; ++i)
        text += lines[i] + "\n";
    block x{};
    const std::regex bits("[01]{8}");
    auto it = std::sregex_iterator(text.begin(), text.end(), bits);
    for (int k = 0; k < 16; ++k, ++it)
        x[k] = static_cast<std::uint8_t>(std::stoi(it->str(), nullptr, 2));
    const int xf = x[0], q = (xf & 7) + 1, t = 2 * (xf >> 3 & 7) + 2, n = 15 - q;
    std::uint64_t p = 0;
    for (int k = 16 - q; k < 16; ++k)
        p = p << 8 | x[k];
    std::printf("A.2.1 B0 (line %zu) = %s\n", bl + 1, aes::to_hex(x).c_str());
    std::printf("  flags %02x: Adata %d, t = %d, q = %d, n = %d, N = %s, p = %llu\n", xf,
                xf >> 6 & 1, t, q, n, hex(&x[1], n).c_str(), static_cast<unsigned long long>(p));
    std::smatch m;
    const std::regex said(R"(MAC will consist of (\d+) octets[\s\S]*length of Q is (\d+)[\s\S]*)"
                          R"(payload will consist of ([\d,]+) octets[\s\S]*)"
                          R"(length of N is (\d+)[\s\S]*N=([01\s]+)\.)");
    std::regex_search(text, m, said);
    std::string pd = m[3];
    pd.erase(std::remove(pd.begin(), pd.end(), ','), pd.end());
    bytes nd;
    const std::string nbits = m[5];
    for (auto j = std::sregex_iterator(nbits.begin(), nbits.end(), bits); j != std::sregex_iterator(); ++j)
        nd.push_back(static_cast<std::uint8_t>(std::stoi(j->str(), nullptr, 2)));
    const int same = (std::stoi(m[1]) == t) + (std::stoi(m[2]) == q) + (std::stoull(pd) == p) +
                     (std::stoi(m[4]) == n) + (nd == bytes(&x[1], &x[1] + n));
    std::printf("  text says t = %s, q = %s, p = %s, n = %s, N = %s: %d of 5 equal\n",
                m[1].str().c_str(), m[2].str().c_str(), m[3].str().c_str(), m[4].str().c_str(),
                hex(nd.data(), nd.size()).c_str(), same);

    // Domain separation: every B0 flags octet against every Ctr flags octet.
    const std::uint8_t nonce[13] = {};
    std::set<int> fb, fc;
    int f35_min = 7, f35_max = 0;
    for (int adata = 0; adata <= 1; ++adata)
        for (int tt = 4; tt <= 16; tt += 2)
            for (int qq = 2; qq <= 8; ++qq) {
                const int v = ccm::b0(nonce, 15 - qq, adata, 0, tt)[0];
                fb.insert(v);
                f35_min = std::min(f35_min, v >> 3 & 7);
                f35_max = std::max(f35_max, v >> 3 & 7);
            }
    int c35 = 0;
    for (int qq = 2; qq <= 8; ++qq) {
        const int v = ccm::counter(nonce, 15 - qq, 0)[0];
        fc.insert(v);
        c35 |= v >> 3 & 7;
    }
    std::size_t both = 0;
    for (int v : fc)
        both += fb.count(v);
    std::printf("Domain separation:\n");
    std::printf("  B0 flags : %zu distinct (2 Adata x 7 t x 7 q), bits 3-5 from %d to %d\n",
                fb.size(), f35_min, f35_max);
    std::printf("  Ctr flags: %zu distinct (%02x..%02x), bits 3-5 always %d\n", fc.size(), *fc.begin(),
                *fc.rbegin(), c35);
    std::printf("  common values: %zu\n", both);

    // A.2.2: the 2, 6 or 10 octets encoding a.
    std::printf("a_encoding (A.2.2, thresholds 2^16-2^8 = 65280 and 2^32):\n");
    const std::uint64_t as[] = {1, 65279, 65280, 65536, 0xffffffffULL, 0x100000000ULL};
    for (std::uint64_t a : as) {
        const bytes e = ccm::a_encoding(a);
        std::printf("  a = %-10llu -> %-20s (%zu octets)\n", static_cast<unsigned long long>(a),
                    hex(e.data(), e.size()).c_str(), e.size());
    }
    std::size_t al = 0;
    while (lines[al].find("For example, if a=2") == std::string::npos)
        ++al;
    const std::string atext = lines[al] + " " + lines[al + 1];
    bytes ad;
    const std::string after = atext.substr(atext.find("encoding of a is"));
    for (auto j = std::sregex_iterator(after.begin(), after.end(), bits); j != std::sregex_iterator(); ++j)
        ad.push_back(static_cast<std::uint8_t>(std::stoi(j->str(), nullptr, 2)));
    std::printf("  a = 2^16 printed at line %zu: %s, %s\n", al + 1, hex(ad.data(), ad.size()).c_str(),
                ad == ccm::a_encoding(65536) ? "equal" : "DIFFERENT");
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf
pdftotext -layout nistspecialpublication800-38c.pdf 2>/dev/null
g++ -std=c++17 -O2 -Wall -Wextra format.cpp -o format && ./format
# -> Appendix C at line 981, examples at lines 993 1016 1045 1082
# -> ex1 B line 1002: n=7 a=8 p=4 t=4, r+1 = 3 blocks; B 3 printed, 3 equal; Ctr 2 printed, 2 equal
# -> ex2 B line 1029: n=8 a=16 p=16 t=6, r+1 = 4 blocks; B 4 printed, 4 equal; Ctr 2 printed, 2 equal
# -> ex3 B line 1056: n=12 a=20 p=24 t=8, r+1 = 5 blocks; B 5 printed, 5 equal; Ctr 3 printed, 3 equal
# -> ex4 B line 1113: n=13 a=65536 p=32 t=14, r+1 = 4100 blocks; B 9 printed (4 first + 5 last), 9 equal; Ctr 3 printed, 3 equal
# -> ex4: A printed 256 octets, repeated 256 times; 4 margin lines skipped
# -> ex4 B1 = fffe00010000 | 00010203040506070809 ...: [a] = ff fe [65536]_32, then A
# -> Example 1:
# ->   B0   = 4f | 10111213141516 | 0000000000000004   flags | N | Q=[p]_64
# ->   flags 4f = 0 1 001 111: Reserved 0, Adata 1, [(t-2)/2]_3 = 1, [q-1]_3 = 7
# ->          -> t = 4, q = 8, n = 15 - q = 7, p = 4
# ->   B1   = 0008 | 0001020304050607 | 000000000000   [a]_16 | A | 6 zero octets
# ->   B2   = 20212223 | 000000000000000000000000   P | 12 zero octets
# ->   Ctr0 = 07 | 10111213141516 | 0000000000000000   flags | N | [0]_64
# ->   Ctr1 = 07 | 10111213141516 | 0000000000000001   flags | N | [1]_64
# -> A.2.1 B0 (line 794) = 6e13d4a35d71a5000000000000004401
# ->   flags 6e: Adata 1, t = 12, q = 7, n = 8, N = 13d4a35d71a50000, p = 17409
# ->   text says t = 12, q = 7, p = 17,409, n = 8, N = 13d4a35d71a50000: 5 of 5 equal
# -> Domain separation:
# ->   B0 flags : 98 distinct (2 Adata x 7 t x 7 q), bits 3-5 from 1 to 7
# ->   Ctr flags: 7 distinct (01..07), bits 3-5 always 0
# ->   common values: 0
# -> a_encoding (A.2.2, thresholds 2^16-2^8 = 65280 and 2^32):
# ->   a = 1          -> 0001                 (2 octets)
# ->   a = 65279      -> feff                 (2 octets)
# ->   a = 65280      -> fffe0000ff00         (6 octets)
# ->   a = 65536      -> fffe00010000         (6 octets)
# ->   a = 4294967295 -> fffeffffffff         (6 octets)
# ->   a = 4294967296 -> ffff0000000100000000 (10 octets)
# ->   a = 2^16 printed at line 832: fffe00010000, equal
```

</details>

Từng phần của Output:

- **Số block.** Ví dụ 1 có 3 block: $B_0$, một block AAD vì $2 + 8 = 10$ byte, và một block payload. Ví dụ 4 có $a = 65536$, nên phần mã hóa của $a$ dài 6 byte và $r + 1 = 1 + \lceil (6 + 65536)/16 \rceil + \lceil 32/16 \rceil = 4100$. Cả 21 block $B$ và 10 counter block in trong tài liệu đều bằng block do `ccm.hpp` dựng.
- **Ví dụ 4.** Tài liệu chỉ in 4 block đầu và 5 block cuối của $B$. $B_1$ bắt đầu bằng `fffe00010000`, tức `0xff 0xfe` nối $[65536]_{32}$. Trang bìa ghi bản cập nhật ngày 20/7/2007 "corrected value of parameter B on p.19", tức $B$ của ví dụ 4 ([SP 800-38C trang bìa](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=3)). Dòng `4 margin lines skipped` đếm các dòng ghi chú của bản sửa đó ở lề. pdftotext không đọc được font của các dòng này, nên chương trình bỏ qua chúng.
- **Ví dụ 1.** Byte cờ `4f` là `0 1 001 111`: Adata = 1, $(t-2)/2 = 1$ nên $t = 4$, $q - 1 = 7$ nên $q = 8$ và $n = 7$. $Q = [4]_{64}$ vì payload dài 4 byte. $B_1$ bắt đầu bằng $[8]_{16}$ = `0008`, rồi tới 8 byte AAD và 6 byte 0. Counter block có byte cờ `07`, chỉ còn $q - 1$.
- **$B_0$ mẫu ở phụ lục A.2.1.** Byte cờ `6e` là `0 1 101 110`, nên $t = 12$, $q = 7$, $n = 8$. $Q$ là 7 byte cuối, `00000000004401`, tức $p = 17409$. Cả năm giá trị khớp phần chữ của tài liệu.
- **Byte cờ.** $B_0$ có 98 byte cờ khác nhau, $2 \times 7 \times 7$ theo Adata, $t$ và $q$. Counter block có 7 byte cờ, từ `01` tới `07`. Hai tập không có phần tử chung.
- **Phần mã hóa của $a$.** $a = 65279$ = `0xfeff` là giá trị lớn nhất còn dùng 2 byte. Từ $a = 65280$ trở đi là dạng `ff fe` và 4 byte, và từ $a = 2^{32}$ là dạng `ff ff` và 8 byte.

## 4. CBC-MAC

### 4.1. Chuỗi CBC-MAC

Bước 2-4 ở mục 2 là CBC-MAC: mã hóa CBC với IV bằng 0, rồi lấy block cuối làm MAC. SP 800-38C mô tả đúng như vậy ở [mục 5.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=13). Nó cũng ghi: "This Recommendation does not approve CBC-MAC as an authentication mode outside of the context of the CCM specification". Chuỗi là:

$$
Y_0 = E_K(B_0), \qquad Y_i = E_K(B_i \oplus Y_{i-1}) \;\; (i = 1, \ldots, r), \qquad T = \mathrm{MSB}_{8t}(Y_r)
$$

$Y_0 = E_K(B_0)$ cũng là $E_K(B_0 \oplus 0^{128})$, tức bước đầu của CBC với IV bằng 0. Trạng thái của CBC-MAC chỉ là một block 16 byte, giá trị nối chuỗi (chaining value) $Y_i$. Lần AES thứ $i$ cần $Y_{i-1}$ của lần trước, nên các lần AES của CBC-MAC phải chạy nối tiếp nhau. Mục 9 đo cái giá của chuỗi phụ thuộc này.

[RFC 3610 mục 8](https://www.rfc-editor.org/rfc/rfc3610#section-8) in 24 vector, mỗi vector kèm mọi giá trị trung gian của chuỗi. RFC 3610 đánh số chuỗi từ $X_1 = E(K, B_0)$ ([mục 2.2](https://www.rfc-editor.org/rfc/rfc3610#section-2.2)), nên $X_{i+1}$ của RFC là $Y_i$ của note. Bảng dưới đây ghép nhãn của RFC với ký hiệu của note:

<div align="center">

| Nhãn trong RFC 3610 | Ký hiệu | Ý nghĩa |
|:---|:---|:---|
| `CBC IV in` | $B_0$ | Block đầu của chuỗi |
| `CBC IV out` | $Y_0$ | $E_K(B_0)$ |
| `After xor` | $B_i \oplus Y_{i-1}$ | Đầu vào AES của block $i$, kèm dấu `[hdr]` cho block AAD hay `[msg]` cho block payload |
| `After AES` | $Y_i$ | Giá trị nối chuỗi sau block $i$ |
| `CBC-MAC` | $T$ | $t$ byte đầu của $Y_r$ |

</div>

Chương trình dưới đây đọc 24 vector từ RFC 3610. Nó dựng lại chuỗi bằng `ccm::format` và `ccm::cbc_mac`, so mọi giá trị RFC in ra, và in toàn bộ chuỗi của vector 1:

<details>
<summary>Code</summary>

```cpp
// Recomputes the CBC-MAC chain of CCM (Y0 = E_K(B0), Y_i = E_K(B_i ^ Y_(i-1)),
// T = MSB_t(Y_r)) for the 24 packet vectors of RFC 3610 section 8 and compares
// every printed intermediate value, then traces packet vector #1. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra rfc3610_mac.cpp -o rfc3610_mac && ./rfc3610_mac

#include "code/ccm.hpp"

#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using ccm::block;
using ccm::bytes;

// One labelled value of the RFC: "CBC IV in", "After xor", ... with its
// [hdr] or [msg] mark when the line has one.
struct value {
    std::string label;
    bytes data;
    std::string mark;
};

struct vec {
    int number = 0;
    int line = 0;
    bytes key, nonce, packet, output;
    std::size_t hdr = 0;
    std::size_t in_len = 0, out_len = 0;
    std::vector<value> values;
};

static std::string trim(const std::string& s) {
    const char* ws = " \t\r\f";
    const auto b = s.find_first_not_of(ws);
    if (b == std::string::npos)
        return "";
    return s.substr(b, s.find_last_not_of(ws) - b + 1);
}

// True when every token is two hex digits: a continuation line of a packet.
static bool hex_line(const std::string& s) {
    std::istringstream in(s);
    std::string tok;
    int n = 0;
    while (in >> tok) {
        if (tok.size() != 2 || !isxdigit(tok[0]) || !isxdigit(tok[1]))
            return false;
        ++n;
    }
    return n > 0;
}

static void append(bytes& out, const std::string& hex) {
    const bytes b = aes::from_hex(hex);
    out.insert(out.end(), b.begin(), b.end());
}

static std::vector<vec> parse(const char* path) {
    std::ifstream f(path);
    std::vector<vec> v;
    bytes* target = nullptr;
    std::string raw;
    int line_no = 0;
    while (std::getline(f, raw)) {
        ++line_no;
        const std::string s = trim(raw);
        if (s.empty() || s.rfind("Whiting, et al.", 0) == 0 || s.rfind("RFC 3610 ", 0) == 0)
            continue;  // blank line, page footer or page header
        if (s.find("Packet Vector #") != std::string::npos) {
            vec x;
            x.number = std::stoi(s.substr(s.find('#') + 1));
            x.line = line_no;
            v.push_back(x);
            target = nullptr;
            continue;
        }
        if (v.empty())
            continue;
        vec& x = v.back();
        if (target && hex_line(s)) {
            append(*target, s);
            continue;
        }
        target = nullptr;
        if (s.rfind("AES Key =", 0) == 0) {
            append(x.key, s.substr(9));
        } else if (s.rfind("Nonce =", 0) == 0) {
            append(x.nonce, s.substr(7));
        } else if (s.rfind("Total packet length =", 0) == 0) {
            const std::size_t len = std::stoul(s.substr(21));
            if (s.find("[Input with ") != std::string::npos) {
                x.in_len = len;
                x.hdr = std::stoul(s.substr(s.find("[Input with ") + 12));
                target = &x.packet;
            } else {
                x.out_len = len;
                target = &x.output;
            }
        } else if (s.find(':') != std::string::npos) {
            value y;
            y.label = trim(s.substr(0, s.find(':')));
            std::string rest = s.substr(s.find(':') + 1);
            if (rest.find('[') != std::string::npos) {
                y.mark = rest.substr(rest.find('[') + 1, 3);
                rest = rest.substr(0, rest.find('['));
            }
            if (y.label != "CBC IV in" && y.label != "CBC IV out" && y.label != "After xor" &&
                y.label != "After AES" && y.label != "CBC-MAC")
                continue;  // CTR lines and the prose after the vectors
            append(y.data, rest);
            x.values.push_back(y);
        }
    }
    return v;
}

static std::string hex(const std::uint8_t* p, std::size_t n) {
    std::string s = aes::to_hex(p, n);
    for (char& c : s)
        c = static_cast<char>(toupper(c));
    return s;
}

static std::string hex(const block& b) { return hex(b.data(), b.size()); }

int main() {
    const std::vector<vec> v = parse("rfc3610.txt");
    std::size_t compared = 0, equal = 0, marks = 0, marks_equal = 0, aes_calls = 0;
    std::map<std::size_t, int> m_count, l_count, hdr_count, p_count;
    std::map<std::size_t, int> calls;

    for (const vec& x : v) {
        const std::size_t t = x.out_len - x.in_len;  // M
        const std::size_t n = x.nonce.size();
        const std::size_t p_len = x.in_len - x.hdr;
        ++m_count[t];
        ++l_count[15 - n];
        ++hdr_count[x.hdr];
        ++p_count[p_len];
        if (x.packet.size() != x.in_len || x.output.size() != x.out_len || x.key.size() != 16)
            std::printf("vector #%d: lengths do not match the text\n", x.number);

        const aes k(x.key.data(), 16);
        const std::vector<block> b = ccm::format(x.nonce.data(), n, x.packet.data(), x.hdr,
                                                 x.packet.data() + x.hdr, p_len, t);
        std::vector<block> y;
        const block yr = ccm::cbc_mac(k, b, [&](std::size_t, const block& yi) { y.push_back(yi); });
        ++calls[b.size()];
        aes_calls += b.size();
        const std::size_t u = (2 + x.hdr + 15) / 16;  // blocks holding [a]_16 || A

        // Expected values in the order the RFC prints them.
        std::vector<std::pair<std::string, bytes>> want;
        want.push_back({"CBC IV in", bytes(b[0].begin(), b[0].end())});
        want.push_back({"CBC IV out", bytes(y[0].begin(), y[0].end())});
        for (std::size_t i = 1; i < b.size(); ++i) {
            bytes in(16);
            for (int j = 0; j < 16; ++j)
                in[j] = b[i][j] ^ y[i - 1][j];
            want.push_back({"After xor", in});
            want.push_back({"After AES", bytes(y[i].begin(), y[i].end())});
        }
        want.push_back({"CBC-MAC", bytes(yr.begin(), yr.begin() + t)});

        std::size_t xor_i = 0;
        for (std::size_t i = 0; i < std::max(want.size(), x.values.size()); ++i) {
            ++compared;
            if (i < want.size() && i < x.values.size() && want[i].first == x.values[i].label &&
                want[i].second == x.values[i].data)
                ++equal;
            if (i < x.values.size() && !x.values[i].mark.empty()) {
                ++xor_i;
                ++marks;
                if (x.values[i].mark == (xor_i <= u ? "hdr" : "msg"))
                    ++marks_equal;
            }
        }
    }

    auto list = [](const std::map<std::size_t, int>& m) {
        std::string s;
        for (const auto& [key, count] : m)
            s += (s.empty() ? "" : ", ") + std::to_string(key) + " (" + std::to_string(count) +
                 " vectors)";
        return s;
    };
    std::printf("rfc3610.txt: %zu packet vectors parsed, lines %d-%d\n", v.size(), v.front().line,
                v.back().line);
    std::printf("values compared: %zu, equal: %zu (CBC IV in/out, After xor/AES, CBC-MAC)\n",
                compared, equal);
    std::printf("[hdr]/[msg] marks compared: %zu, equal: %zu\n", marks, marks_equal);
    std::printf("M (octets): %s\n", list(m_count).c_str());
    std::printf("L = 15 - nonce length: %s\n", list(l_count).c_str());
    std::printf("header length a: %s\n", list(hdr_count).c_str());
    std::printf("payload length p: %s\n", list(p_count).c_str());
    std::printf("blocks B0..Br per vector: %s, AES calls in all chains: %zu\n",
                list(calls).c_str(), aes_calls);

    // Trace of packet vector #1.
    const vec& x = v.front();
    const std::size_t t = x.out_len - x.in_len, n = x.nonce.size(), p_len = x.in_len - x.hdr;
    const aes k(x.key.data(), 16);
    const std::vector<block> b =
        ccm::format(x.nonce.data(), n, x.packet.data(), x.hdr, x.packet.data() + x.hdr, p_len, t);
    std::vector<block> y;
    const block yr = ccm::cbc_mac(k, b, [&](std::size_t, const block& yi) { y.push_back(yi); });
    const std::size_t u = (2 + x.hdr + 15) / 16;
    std::printf("\npacket vector #%d (rfc3610.txt line %d)\n", x.number, x.line);
    std::printf("key %s\nnonce %s (n = %zu), a = %zu, p = %zu, t = M = %zu\n",
                hex(x.key.data(), 16).c_str(), hex(x.nonce.data(), n).c_str(), n, x.hdr, p_len, t);
    std::printf("i  kind  B_i                               B_i ^ Y_(i-1)"
                "                     Y_i\n");
    for (std::size_t i = 0; i < b.size(); ++i) {
        block in = b[i];
        if (i > 0)
            for (int j = 0; j < 16; ++j)
                in[j] ^= y[i - 1][j];
        const char* kind = "B0 ";
        if (i > 0)
            kind = i <= u ? "hdr" : "msg";
        std::printf("%zu  %s   %s  %s  %s\n", i, kind, hex(b[i]).c_str(), hex(in).c_str(),
                    hex(y[i]).c_str());
    }
    std::printf("B_1 = [a]_16 %s || A %s || %zu zero octets\n", hex(b[1].data(), 2).c_str(),
                hex(b[1].data() + 2, x.hdr).c_str(), 16 - 2 - x.hdr);
    std::printf("B_%zu..B_%zu = P (%zu octets) || %zu zero octets\n", u + 1, b.size() - 1, p_len,
                16 * (b.size() - 1 - u) - p_len);
    std::printf("T = MSB_%zu(Y_%zu) = %s\n", t, b.size() - 1, hex(yr.data(), t).c_str());
    std::printf("AES calls in the chain: r + 1 = %zu\n", b.size());
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://www.rfc-editor.org/rfc/rfc3610.txt
g++ -std=c++17 -O2 -Wall -Wextra rfc3610_mac.cpp -o rfc3610_mac && ./rfc3610_mac
# -> rfc3610.txt: 24 packet vectors parsed, lines 567-1207
# -> values compared: 216, equal: 216 (CBC IV in/out, After xor/AES, CBC-MAC)
# -> [hdr]/[msg] marks compared: 72, equal: 72
# -> M (octets): 8 (12 vectors), 10 (12 vectors)
# -> L = 15 - nonce length: 2 (24 vectors)
# -> header length a: 8 (12 vectors), 12 (12 vectors)
# -> payload length p: 19 (4 vectors), 20 (4 vectors), 21 (4 vectors), 23 (4 vectors), 24 (4 vectors), 25 (4 vectors)
# -> blocks B0..Br per vector: 4 (24 vectors), AES calls in all chains: 96
# ->
# -> packet vector #1 (rfc3610.txt line 567)
# -> key C0C1C2C3C4C5C6C7C8C9CACBCCCDCECF
# -> nonce 00000003020100A0A1A2A3A4A5 (n = 13), a = 8, p = 23, t = M = 8
# -> i  kind  B_i                               B_i ^ Y_(i-1)                     Y_i
# -> 0  B0    5900000003020100A0A1A2A3A4A50017  5900000003020100A0A1A2A3A4A50017  EB9D5547730955AB231E0A2DFE4B90D6
# -> 1  hdr   00080001020304050607000000000000  EB955546710A51AE25190A2DFE4B90D6  CDB6411E3CDC9B4F5D9258B69EE7F091
# -> 2  msg   08090A0B0C0D0E0F1011121314151617  C5BF4B1530D195404D834AA58AF2E686  9C38405EA03C1BC904B58B40C76CA2EB
# -> 3  msg   18191A1B1C1D1E000000000000000000  84215A45BC2105C904B58B40C76CA2EB  2DC697E411CA83A860C2C406CCAA542F
# -> B_1 = [a]_16 0008 || A 0001020304050607 || 6 zero octets
# -> B_2..B_3 = P (23 octets) || 9 zero octets
# -> T = MSB_8(Y_3) = 2DC697E411CA83A8
# -> AES calls in the chain: r + 1 = 4
```

</details>

Output cho thấy:

- **216 giá trị.** Mỗi vector có 4 block ($r = 3$), nên RFC in 9 giá trị: $B_0$, $Y_0$, 3 đầu vào AES, 3 đầu ra AES và $T$. $24 \times 9 = 216$, và cả 216 giá trị bằng nhau.
- **Tham số.** RFC không in $M$ và $L$. Chương trình lấy $M$ bằng độ dài output trừ độ dài input, được 8 ở 12 vector và 10 ở 12 vector. $L = 2$ ở cả 24 vector, vì nonce dài 13 byte. Độ dài AAD ghi bằng chữ: "[Input with 8 cleartext header octets]".
- **$B_0$ của vector 1.** Byte cờ `59` là `0 1 011 001`: Adata = 1, $M' = 3$ nên $M = 8$, $L' = 1$ nên $L = 2$. Hai byte cuối `0017` là $p = 23$.
- **Hàng 0.** Đầu vào AES bằng chính $B_0$, vì IV bằng 0.
- **$B_1$.** `0008` là $[8]_{16}$, rồi tới 8 byte AAD và 6 byte 0. $B_2$ và $B_3$ chứa 23 byte payload và 9 byte 0.
- **Tag.** $T$ là 8 byte đầu của $Y_3$. Chuỗi của mỗi vector tốn 4 lần AES nối tiếp nhau.

### 4.2. Phép giả trên CBC-MAC thô

CBC-MAC thô chỉ an toàn khi mọi message có cùng một độ dài. Bellare, Kilian và Rogaway chứng minh CBC-MAC là một hàm giả ngẫu nhiên (pseudorandom function, PRF) "when the input is of fixed length" ([2000, trang 366](https://cseweb.ucsd.edu/~mihir/papers/cbc.pdf#page=5)). Cũng bài đó viết: "it is easy to break the CBC MAC construction if the length of strings is allowed to vary" ([trang 395](https://cseweb.ucsd.edu/~mihir/papers/cbc.pdf#page=34)).

Mô hình tấn công như sau. Kẻ tấn công không biết khóa, nhưng được xin tag của các message tùy chọn, mỗi lần xin là một lần hỏi (query). Kẻ tấn công giả được tag khi đưa ra một message chưa từng hỏi, kèm tag đúng của nó.

Phép giả đơn giản nhất cần một lần hỏi tag. Gọi $T = E_K(M)$ là tag của message một block $M$. Với message hai block $M' = M \,\|\, (M \oplus T)$:

$$
Y_1 = E_K(M) = T, \qquad Y_2 = E_K\big((M \oplus T) \oplus Y_1\big) = E_K(M) = T
$$

Tag của $M'$ là $T$, dù kẻ tấn công không biết khóa và chưa từng hỏi tag của $M'$. Bài của Bellare, Kilian và Rogaway dùng một dạng cần hai lần hỏi. Kẻ tấn công hỏi tag $T$ của $M$, rồi hỏi tag của message một block $T$, được $E_K(T)$. Giá trị này cũng là tag của $M \,\|\, 0^{128}$, vì $E_K(0^{128} \oplus E_K(M)) = E_K(T)$.

CCM chặn cả hai phép giả nhờ tính chất 2 ở mục 3: chuỗi block của một message không bao giờ là tiền tố của chuỗi block của message khác. $B_0$ chứa $Q = [p]_{8q}$, nên message 16 byte và message 32 byte khác nhau ngay ở $B_0$. Hai chuỗi tách nhau từ $Y_0$, và block $M \oplus T$ không còn khử được giá trị nối chuỗi. Rogaway và Wagner viết: "We emphasize that CBC is insecure across messages of varying lengths" ([A Critique of CCM, trang 2](https://web.cs.ucdavis.edu/~rogaway/papers/ccm.pdf#page=2)).

Hình dưới đây vẽ phép giả thứ nhất trên CBC-MAC thô, rồi trên chuỗi của CCM:

<p align="center">
  <img src="images/cbc_mac_splice.svg" alt="Phép giả tag CBC-MAC. Trên: M qua E_K cho T. Message M nối M XOR T: Y1 = T, block thứ hai XOR Y1 lại thành M, nên Y2 = T. Dưới: với định dạng CCM, B0 có Q = 16 cho Y0 và tag T của P; message P nối P XOR T có B0 với Q = 32, Y0 khác, Y1 khác T, tag T' khác T">
</p>

Chương trình dưới đây chạy hai phép giả trên CBC-MAC thô, rồi trên chuỗi CBC-MAC của CCM. Ở phần CCM, kẻ tấn công còn được cho sẵn $T$, dù CCM thật chỉ để lộ $U = T \oplus \mathrm{MSB}_{8t}(S_0)$ (mục 5). Khóa và message ngẫu nhiên lấy từ `std::mt19937_64` với seed cố định:

<details>
<summary>Code</summary>

```cpp
// Splice forgeries on CBC-MAC: with one MAC query T = MAC(M), plain CBC-MAC
// (zero IV, no length) also accepts M || (M XOR T), and MAC(M || 0^128) =
// MAC(T). The same splices fail on the CCM formatting, because B0 carries
// the payload length p in Q. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra splice.cpp -o splice && ./splice

#include "code/ccm.hpp"

#include <cstdio>
#include <random>
#include <vector>

using ccm::block;

static block xor_blocks(const block& x, const block& y) {
    block z;
    for (int i = 0; i < 16; ++i)
        z[i] = x[i] ^ y[i];
    return z;
}

static void fill(std::mt19937_64& rng, std::uint8_t* p, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i)
        p[i] = static_cast<std::uint8_t>(rng());
}

static block random_block(std::mt19937_64& rng) {
    block b;
    fill(rng, b.data(), 16);
    return b;
}

// Plain CBC-MAC: zero IV, the message is the blocks, MAC = last chaining value.
static block mac(const aes& k, const std::vector<block>& m) {
    return ccm::cbc_mac(k, m);
}

// CBC-MAC over the CCM formatting B0 || P, no associated data, t = 16.
static std::vector<block> ccm_blocks(const std::uint8_t* nonce, const std::vector<block>& p) {
    std::vector<std::uint8_t> bytes;
    for (const block& b : p)
        bytes.insert(bytes.end(), b.begin(), b.end());
    return ccm::format(nonce, 12, nullptr, 0, bytes.data(), bytes.size(), 16);
}

static const char* yes_no(bool b) { return b ? "yes" : "no"; }

int main() {
    std::mt19937_64 rng(20261117);
    const block zero{};

    std::printf("1. plain CBC-MAC, AES-128, K = 000102..0f\n");
    const auto key = aes::from_hex("000102030405060708090a0b0c0d0e0f");
    const aes k(key.data(), 16);
    block m;
    const char text[] = "pay 100 to bob  ";
    std::copy(text, text + 16, m.begin());
    const block t = mac(k, {m});
    const block m2 = xor_blocks(m, t);
    std::printf("   M                = %s \"%s\"\n", aes::to_hex(m).c_str(), text);
    std::printf("   T = MAC(M)       = %s\n", aes::to_hex(t).c_str());
    std::printf("   M' = M || %s (M XOR T)\n", aes::to_hex(m2).c_str());
    block y_forged{};
    ccm::cbc_mac(k, {m, m2}, [&](std::size_t i, const block& y) {
        std::printf("   Y%zu of M'         = %s\n", i + 1, aes::to_hex(y).c_str());
        y_forged = y;
    });
    std::printf("   MAC(M') == T     : %s\n", yes_no(y_forged == t));
    const block t_zero = mac(k, {m, zero});
    const block t_of_t = mac(k, {t});
    std::printf("   MAC(M || 0^128)  = %s\n", aes::to_hex(t_zero).c_str());
    std::printf("   MAC(T)           = %s  equal: %s\n", aes::to_hex(t_of_t).c_str(),
                yes_no(t_zero == t_of_t));

    const int trials = 1000;
    int splice_ok = 0, bkr_ok = 0;
    for (int i = 0; i < trials; ++i) {
        const auto key_i = random_block(rng);
        const aes ki(key_i.data(), 16);
        const block mi = random_block(rng);
        const block ti = mac(ki, {mi});
        splice_ok += mac(ki, {mi, xor_blocks(mi, ti)}) == ti;
        bkr_ok += mac(ki, {mi, zero}) == mac(ki, {ti});
    }
    std::printf("2. %d random keys and one-block messages\n", trials);
    std::printf("   MAC(M || M XOR T) == T   : %d/%d\n", splice_ok, trials);
    std::printf("   MAC(M || 0^128) == MAC(T): %d/%d\n", bkr_ok, trials);

    std::printf("3. CCM formatting, n = 12, no associated data, t = 16\n");
    const auto nonce = aes::from_hex("101112131415161718191a1b");
    const auto f = ccm_blocks(nonce.data(), {m});
    std::vector<block> y_one;
    const block tc = ccm::cbc_mac(k, f, [&](std::size_t, const block& y) { y_one.push_back(y); });
    const block p2 = xor_blocks(m, tc);
    const auto f2 = ccm_blocks(nonce.data(), {m, p2});
    std::vector<block> y_two;
    const block tc2 = ccm::cbc_mac(k, f2, [&](std::size_t, const block& y) { y_two.push_back(y); });
    std::printf("   N = %s, P = M\n", aes::to_hex(nonce.data(), nonce.size()).c_str());
    std::printf("   B0(P)  = %s  Y0(P)  = %s\n", aes::to_hex(f[0]).c_str(),
                aes::to_hex(y_one[0]).c_str());
    std::printf("   B0(P') = %s  Y0(P') = %s\n", aes::to_hex(f2[0]).c_str(),
                aes::to_hex(y_two[0]).c_str());
    std::printf("   T = Y1(P)   = %s\n", aes::to_hex(tc).c_str());
    std::printf("   Y1(P')      = %s  == T: %s\n", aes::to_hex(y_two[1]).c_str(),
                yes_no(y_two[1] == tc));
    std::printf("   T' = Y2(P') = %s  == T: %s\n", aes::to_hex(tc2).c_str(), yes_no(tc2 == tc));

    int ccm_splice = 0, ccm_bkr = 0, only_q = 0, y0_differs = 0;
    for (int i = 0; i < trials; ++i) {
        const auto key_i = random_block(rng);
        const aes ki(key_i.data(), 16);
        std::uint8_t ni[12];
        fill(rng, ni, 12);
        const block pi = random_block(rng);
        const auto fa = ccm_blocks(ni, {pi});
        const block ti = ccm::cbc_mac(ki, fa);
        const auto fb = ccm_blocks(ni, {pi, xor_blocks(pi, ti)});
        ccm_splice += ccm::cbc_mac(ki, fb) == ti;
        ccm_bkr += ccm::cbc_mac(ki, ccm_blocks(ni, {pi, zero})) ==
                   ccm::cbc_mac(ki, ccm_blocks(ni, {ti}));
        bool same_but_q = fa[0][15] == 0x10 && fb[0][15] == 0x20;
        for (int j = 0; j < 15; ++j)
            same_but_q = same_but_q && fa[0][j] == fb[0][j];
        only_q += same_but_q;
        y0_differs += ki.encrypt(fa[0]) != ki.encrypt(fb[0]);
    }
    std::printf("   %d random keys, nonces and one-block payloads\n", trials);
    std::printf("   CBC-MAC(P || P XOR T) == T       : %d/%d\n", ccm_splice, trials);
    std::printf("   CBC-MAC(P || 0^128) == CBC-MAC(T): %d/%d\n", ccm_bkr, trials);

    std::printf("4. only Q of B0 differs (0x10 vs 0x20): %d/%d, Y0 differs: %d/%d,"
                " T' != T: %d/%d\n",
                only_q, trials, y0_differs, trials, trials - ccm_splice, trials);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra splice.cpp -o splice && ./splice
# -> 1. plain CBC-MAC, AES-128, K = 000102..0f
# ->    M                = 7061792031303020746f20626f622020 "pay 100 to bob  "
# ->    T = MAC(M)       = 89d53ac3036c106e028c6372f8282efc
# ->    M' = M || f9b443e3325c204e76e34310974a0edc (M XOR T)
# ->    Y1 of M'         = 89d53ac3036c106e028c6372f8282efc
# ->    Y2 of M'         = 89d53ac3036c106e028c6372f8282efc
# ->    MAC(M') == T     : yes
# ->    MAC(M || 0^128)  = b4d7743d9ccc7a74d428decc1dae3400
# ->    MAC(T)           = b4d7743d9ccc7a74d428decc1dae3400  equal: yes
# -> 2. 1000 random keys and one-block messages
# ->    MAC(M || M XOR T) == T   : 1000/1000
# ->    MAC(M || 0^128) == MAC(T): 1000/1000
# -> 3. CCM formatting, n = 12, no associated data, t = 16
# ->    N = 101112131415161718191a1b, P = M
# ->    B0(P)  = 3a101112131415161718191a1b000010  Y0(P)  = d3f8ba89188548dc3302bf3c820756fd
# ->    B0(P') = 3a101112131415161718191a1b000020  Y0(P') = d044fc9db3ec062b314ee3398d192ace
# ->    T = Y1(P)   = 7f39c28e27a2fbbea884d3cfe81d93b7
# ->    Y1(P')      = ad7d7bea30bf9bc7020c0f588fe5f8ae  == T: no
# ->    T' = Y2(P') = da0157be985d2d7f7534b16ca3503651  == T: no
# ->    1000 random keys, nonces and one-block payloads
# ->    CBC-MAC(P || P XOR T) == T       : 0/1000
# ->    CBC-MAC(P || 0^128) == CBC-MAC(T): 0/1000
# -> 4. only Q of B0 differs (0x10 vs 0x20): 1000/1000, Y0 differs: 1000/1000, T' != T: 1000/1000
```

</details>

Output cho thấy:

- **Phần 1.** Với message $M$ = "pay 100 to bob  ", $Y_1$ và $Y_2$ của $M'$ cùng bằng $T$, nên tag của $M'$ là $T$. Tag của $M \,\|\, 0^{128}$ bằng tag của message một block $T$, đúng dạng trong bài của Bellare, Kilian và Rogaway.
- **Phần 2.** Hai phép giả đúng với 1000/1000 khóa và message ngẫu nhiên. Đây là đẳng thức đại số, không phụ thuộc may rủi.
- **Phần 3.** Byte cờ `3a` là Adata = 0, $(16-2)/2 = 7$ và $q - 1 = 2$. $B_0$ của $P$ và của $P'$ chỉ khác ở $Q$: `000010` so với `000020`. Vì vậy $Y_0$ khác, $Y_1$ của $P'$ khác $T$, và tag $T'$ khác $T$. Cả hai phép giả thất bại 1000/1000 lần.
- **Phần 4.** Ở cả 1000 lần thử, hai $B_0$ chỉ khác ở byte cuối của $Q$, và $Y_0$ luôn khác. AES là một hoán vị, nên hai $B_0$ khác nhau luôn cho hai $Y_0$ khác nhau.

> CBC-MAC thô chỉ an toàn khi mọi message dài bằng nhau. CCM dùng được CBC-MAC cho message dài khác nhau vì $B_0$ chứa độ dài payload và block AAD đầu tiên chứa độ dài AAD. Chuỗi block của message này vì vậy không bao giờ là tiền tố của chuỗi block của message khác.

## 5. Mã hóa và tag

Phần mã hóa của CCM là CTR như ở [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 3, với counter block của mục 3.5. Keystream bắt đầu từ $S_1$. $S_0$ chỉ dùng để che tag: "Note that S_0 is not used to encrypt the message" ([RFC 3610 mục 2.3](https://www.rfc-editor.org/rfc/rfc3610#section-2.3)). Tag đã che là:

$$
U = T \oplus \mathrm{MSB}_{8t}(S_0), \qquad S_0 = E_K(\mathit{Ctr}_0)
$$

$S_0$ đổi theo nonce, nên mỗi message có một mặt nạ riêng cho tag. GCM làm điều tương tự với $E_K(J_0)$ ([aes-gcm.md](../aes-gcm/aes-gcm.md) mục 3). Bản mã gửi đi là $C \,\|\, U$, dài $p + t$ byte.

Các counter block chỉ khác nhau ở $q$ byte cuối $[i]_{8q}$. Với $p < 2^{8q}$, chỉ số lớn nhất là $m = \lceil p/16 \rceil \le 2^{8q-4}$, nhỏ hơn $2^{8q} - 1$. Cộng 1 vào cả block 128 bit vì vậy không bao giờ tràn sang nonce. Nhờ đó `ccm::ctr_crypt` gọi thẳng `ctr::xor_stream` với hàm tăng `inc128` ở [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 4.2.

Chương trình dưới đây so phần CTR và tag của 24 vector RFC 3610 với mọi giá trị RFC in ra. Nó kiểm bản mã của bốn ví dụ SP 800-38C, và so cả 28 ca (24 vector RFC 3610 và 4 ví dụ SP 800-38C) với OpenSSL. Nó cũng kiểm `inc128` với $q = 2$ và $p = 2^{16} - 1$, payload dài nhất của $q$ nhỏ nhất, đủ 4096 block. Cuối cùng nó đếm số lần gọi AES của vector 1:

<details>
<summary>Code</summary>

```cpp
// CTR half of CCM: Ctr_i, S_i = E_K(Ctr_i), C = P ^ MSB_p(S_1 S_2 ...) and
// U = T ^ MSB_t(S_0), checked against RFC 3610 section 8, SP 800-38C
// Appendix C and OpenSSL. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra rfc3610_enc.cpp -o rfc3610_enc -lcrypto && ./rfc3610_enc
#include "code/ccm.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using bytes = std::vector<std::uint8_t>;
using block = aes::block;

static std::vector<std::string> read_lines(const char* path) {
    std::ifstream f(path);
    std::vector<std::string> lines;
    std::string s;
    while (std::getline(f, s)) {
        s.erase(std::remove(s.begin(), s.end(), '\f'), s.end());
        lines.push_back(s);
    }
    return lines;
}

static bool is_hex(const std::string& w) {
    if (w.empty() || w.size() % 2)
        return false;
    for (char ch : w)
        if (!std::isxdigit(static_cast<unsigned char>(ch)))
            return false;
    return true;
}

// Leading hex words of s; stops at the first word that is not hex.
static bytes hex_words(const std::string& s) {
    std::istringstream in(s);
    std::string w, all;
    while (in >> w && is_hex(w))
        all += w;
    return aes::from_hex(all);
}

static std::string hex(const std::uint8_t* p, std::size_t n) { return aes::to_hex(p, n); }
static std::string hex(const bytes& b) { return hex(b.data(), b.size()); }
static std::string hex(const block& b) { return aes::to_hex(b); }

// ---- RFC 3610 section 8 -----------------------------------------------

struct rfc_vec {
    int num = 0, line = 0, out_line = 0;
    bytes key, nonce, input, cbc_iv_in, ctr_start, s0_mac, output;
    std::size_t h = 0, in_total = 0, out_total = 0;
    std::map<int, bytes> s;  // CTR[i] = S_i
};

static bool page_line(const std::string& s) {
    return s.find("[Page ") != std::string::npos || s.rfind("RFC 3610 ", 0) == 0;
}

static std::vector<rfc_vec> parse_rfc(const std::vector<std::string>& lines) {
    std::vector<rfc_vec> v;
    bytes* cont = nullptr;  // Input or Output, which take the hex-only lines below them
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::string& s = lines[i];
        std::size_t at;
        if ((at = s.find("Packet Vector #")) != std::string::npos) {
            v.emplace_back();
            v.back().num = std::stoi(s.substr(at + 15));
            v.back().line = static_cast<int>(i + 1);
            cont = nullptr;
            continue;
        }
        if (v.empty() || page_line(s) || s.find_first_not_of(' ') == std::string::npos)
            continue;
        rfc_vec& x = v.back();
        const std::size_t colon = s.find_first_of(":=");
        if (colon == std::string::npos) {
            if (cont) {
                const bytes b = hex_words(s);
                cont->insert(cont->end(), b.begin(), b.end());
            }
            continue;
        }
        const bytes val = hex_words(s.substr(colon + 1));
        cont = nullptr;
        if (s.find("AES Key =") != std::string::npos) {
            x.key = val;
        } else if (s.find("Nonce =") != std::string::npos) {
            x.nonce = val;
        } else if ((at = s.find("Total packet length = ")) != std::string::npos) {
            const std::size_t len = std::stoul(s.substr(at + 22));
            if ((at = s.find("[Input with ")) != std::string::npos) {
                x.in_total = len;
                x.h = std::stoul(s.substr(at + 12));
                cont = &x.input;
            } else if (s.find("[Authenticated and Encrypted Output]") != std::string::npos) {
                x.out_total = len;
                x.out_line = static_cast<int>(i + 1);
                cont = &x.output;
            }
        } else if (s.find("CBC IV in:") != std::string::npos) {
            x.cbc_iv_in = val;
        } else if (s.find("CTR Start:") != std::string::npos) {
            x.ctr_start = val;
        } else if (s.find("CTR[MAC ]:") != std::string::npos) {
            x.s0_mac = val;
        } else if ((at = s.find("CTR[")) != std::string::npos) {
            x.s[std::stoi(s.substr(at + 4, 4), nullptr, 16)] = val;
        }
    }
    return v;
}

// ---- SP 800-38C Appendix C --------------------------------------------

struct sp_ex {
    int num = 0;
    std::map<std::string, bytes> f;    // K N A P T C Ctr0 S0 Ctr1 S1 ...
    std::map<std::string, int> line;   // label -> line number
};

static std::vector<sp_ex> parse_sp(const std::vector<std::string>& lines) {
    std::vector<sp_ex> v;
    bool in_c = false;
    std::string label;  // field taking continuation lines
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::string& s = lines[i];
        if (s.rfind("Appendix C: Example Vectors", 0) == 0) in_c = true;
        if (s.rfind("Appendix D:", 0) == 0) break;
        if (!in_c) continue;
        if (s.rfind("C.", 0) == 0 && s.find("Example") != std::string::npos) {
            v.emplace_back();
            v.back().num = s[2] - '0';
            label.clear();
            continue;
        }
        if (v.empty()) continue;
        std::istringstream in(s);
        std::string w;
        if (!(in >> w)) continue;                  // blank line
        std::string rest;
        if (w.size() <= 3 && w.find_first_not_of("0123456789") == std::string::npos && !(in >> rest) &&
            lines[i - 1].find_first_not_of(' ') == std::string::npos)
            continue;                              // page number footer
        if (s[0] != ' ' && w.back() == ':') {      // "K:", "Ctr0:", ...
            label = w.substr(0, w.size() - 1);
            v.back().f[label] = hex_words(s.substr(s.find(':') + 1));
            v.back().line[label] = static_cast<int>(i + 1);
        } else if (s[0] == ' ' && is_hex(w) && !label.empty()) {
            const bytes b = hex_words(s);
            bytes& d = v.back().f[label];
            d.insert(d.end(), b.begin(), b.end());
        } else {
            label.clear();                         // prose, "...", margin note
        }
    }
    return v;
}

// ---- OpenSSL ----------------------------------------------------------

static bytes openssl_ccm(const bytes& key, const bytes& nonce, const bytes& a, const bytes& p, int t) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    bytes out(p.size() + t);
    int len = 0;
    EVP_EncryptInit_ex(ctx, EVP_aes_128_ccm(), nullptr, nullptr, nullptr);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, static_cast<int>(nonce.size()), nullptr);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, t, nullptr);
    EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce.data());
    EVP_EncryptUpdate(ctx, nullptr, &len, nullptr, static_cast<int>(p.size()));
    if (!a.empty())
        EVP_EncryptUpdate(ctx, nullptr, &len, a.data(), static_cast<int>(a.size()));
    EVP_EncryptUpdate(ctx, out.data(), &len, p.data(), static_cast<int>(p.size()));
    EVP_EncryptFinal_ex(ctx, out.data() + len, &len);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, t, out.data() + p.size());
    EVP_CIPHER_CTX_free(ctx);
    return out;
}

static void print_blocks(const char* name, const bytes& x) {
    for (std::size_t i = 0; i < x.size(); i += 16)
        std::printf("  %s%zu %s\n", name, i / 16 + 1, hex(x.data() + i, std::min<std::size_t>(16, x.size() - i)).c_str());
}

int main() {
    // ---- 1-2: RFC 3610 vectors, block by block ----
    const auto rfc = parse_rfc(read_lines("rfc3610.txt"));
    int ok_start = 0, ok_s = 0, n_s = 0, ok_mac = 0, ok_c = 0, ok_u = 0, ok_len = 0, ok_out = 0, ok_enc = 0;
    int ok_ml = 0, m8 = 0, m10 = 0;
    for (const auto& x : rfc) {
        aes k(x.key.data(), 16);
        const std::size_t n = x.nonce.size();
        const std::uint8_t* nn = x.nonce.data();
        const int m_flag = 2 * ((x.cbc_iv_in[0] >> 3) & 7) + 2;   // M from B0 flags
        const int l_flag = (x.cbc_iv_in[0] & 7) + 1;              // L from B0 flags
        const std::size_t t = static_cast<std::size_t>(m_flag);
        ok_ml += (l_flag == static_cast<int>(15 - n) && x.s0_mac.size() == t);
        (t == 8 ? m8 : m10)++;
        const bytes a(x.input.begin(), x.input.begin() + x.h);
        const bytes p(x.input.begin() + x.h, x.input.end());
        const std::size_t m = (p.size() + 15) / 16;

        const block ctr1 = ccm::counter(nn, n, 1);
        ok_start += bytes(ctr1.begin(), ctr1.end()) == x.ctr_start;
        for (std::size_t i = 1; i <= m; ++i) {
            const block si = k.encrypt(ccm::counter(nn, n, i));
            ++n_s;
            ok_s += x.s.count(static_cast<int>(i)) && bytes(si.begin(), si.end()) == x.s.at(static_cast<int>(i));
        }
        n_s += static_cast<int>(x.s.size() > m ? x.s.size() - m : 0);
        const block s0 = k.encrypt(ccm::counter(nn, n, 0));
        ok_mac += bytes(s0.begin(), s0.begin() + t) == x.s0_mac;

        bytes c(p.size());
        ccm::ctr_crypt(k, nn, n, p.data(), c.data(), p.size());
        const block y = ccm::cbc_mac(k, ccm::format(nn, n, a.data(), a.size(), p.data(), p.size(), t));
        bytes u(t);
        for (std::size_t i = 0; i < t; ++i)
            u[i] = y[i] ^ s0[i];
        bytes out = a;
        out.insert(out.end(), c.begin(), c.end());
        out.insert(out.end(), u.begin(), u.end());
        ok_c += x.output.size() == out.size() && std::equal(c.begin(), c.end(), x.output.begin() + x.h);
        ok_u += x.output.size() == out.size() && std::equal(u.begin(), u.end(), x.output.end() - t);
        ok_len += out.size() == x.out_total && x.input.size() == x.in_total;
        ok_out += out == x.output;
        bytes e(p.size() + t);
        ccm::encrypt(k, nn, n, a.data(), a.size(), p.data(), p.size(), e.data(), t);
        e.insert(e.begin(), a.begin(), a.end());
        ok_enc += e == x.output;
    }
    const int nv = static_cast<int>(rfc.size());
    std::printf("RFC 3610: %d vectors (rfc3610.txt lines %d-%d), M = 8 in %d, M = 10 in %d\n", nv,
                rfc.front().line, rfc.back().out_line, m8, m10);
    std::printf("  M, L from CBC IV in flags match CTR[MAC] length, 15 - n : %d/%d\n", ok_ml, nv);
    std::printf("  CTR Start  = Ctr_1 = counter(N, 1)    : %d/%d equal\n", ok_start, nv);
    std::printf("  CTR[000i]  = S_i = E_K(Ctr_i)         : %d/%d equal\n", ok_s, n_s);
    std::printf("  CTR[MAC ]  = MSB_M(S_0)               : %d/%d equal\n", ok_mac, nv);
    std::printf("  C = P ^ MSB_p(S_1 S_2), ctr_crypt     : %d/%d equal\n", ok_c, nv);
    std::printf("  U = T ^ MSB_M(S_0)                    : %d/%d equal\n", ok_u, nv);
    std::printf("  header||C||U, both lengths            : %d/%d equal, %d/%d equal\n", ok_out, nv, ok_len, nv);
    std::printf("  ccm::encrypt                          : %d/%d equal\n", ok_enc, nv);

    // ---- 3: packet vector #1 in full ----
    {
        const auto& x = rfc.front();
        aes k(x.key.data(), 16);
        const std::uint8_t* nn = x.nonce.data();
        const std::size_t n = 13, t = 8;
        const bytes a(x.input.begin(), x.input.begin() + x.h);
        const bytes p(x.input.begin() + x.h, x.input.end());
        std::printf("Packet vector #1: h = %zu, p = %zu, M = %zu, m = %zu\n", x.h, p.size(), t, (p.size() + 15) / 16);
        bytes s;
        for (int i = 0; i <= 2; ++i) {
            const block ci = ccm::counter(nn, n, i), si = k.encrypt(ci);
            std::printf("  Ctr_%d %s  S_%d %s\n", i, hex(ci).c_str(), i, hex(si).c_str());
        }
        bytes c(p.size());
        ccm::ctr_crypt(k, nn, n, p.data(), c.data(), p.size());
        print_blocks("P", p);
        print_blocks("C", c);
        const block y = ccm::cbc_mac(k, ccm::format(nn, n, a.data(), a.size(), p.data(), p.size(), t));
        const block s0 = k.encrypt(ccm::counter(nn, n, 0));
        bytes u(t);
        for (std::size_t i = 0; i < t; ++i)
            u[i] = y[i] ^ s0[i];
        std::printf("  T %s  MSB_M(S_0) %s  U %s\n", hex(y.data(), t).c_str(), hex(s0.data(), t).c_str(), hex(u).c_str());
        std::printf("  out %s %s %s\n", hex(a).c_str(), hex(c).c_str(), hex(u).c_str());
        std::printf("  length %zu + %zu + %zu = %zu, rfc3610.txt line %d: Total packet length = %zu\n", a.size(),
                    c.size(), u.size(), a.size() + c.size() + u.size(), x.out_line, x.out_total);
    }

    // ---- 4: SP 800-38C Appendix C ----
    const auto sp = parse_sp(read_lines("nistspecialpublication800-38c.txt"));
    std::vector<bytes> sp_a;
    for (const auto& e : sp) {
        const bytes& key = e.f.at("K");
        const bytes& nonce = e.f.at("N");
        bytes a = e.f.at("A");
        if (e.num == 4) {   // the 256 printed octets repeated to 65536 octets
            const bytes unit = a;
            while (a.size() < 65536)
                a.insert(a.end(), unit.begin(), unit.end());
        }
        sp_a.push_back(a);
        const bytes& p = e.f.at("P");
        const bytes& want = e.f.at("C");
        const std::size_t t = want.size() - p.size(), n = nonce.size();
        aes k(key.data(), 16);
        int eq = 0, total = 0;
        for (int i = 0; e.f.count("Ctr" + std::to_string(i)); ++i) {
            const block ci = ccm::counter(nonce.data(), n, i), si = k.encrypt(ci);
            eq += bytes(ci.begin(), ci.end()) == e.f.at("Ctr" + std::to_string(i));
            eq += bytes(si.begin(), si.end()) == e.f.at("S" + std::to_string(i));
            total += 2;
        }
        bytes c(p.size() + t);
        ccm::encrypt(k, nonce.data(), n, a.data(), a.size(), p.data(), p.size(), c.data(), t);
        std::printf("SP 800-38C C.%d: n %zu a %zu p %zu t %zu  Ctr_i, S_i %d/%d  C %s (line %d)\n", e.num, n,
                    a.size(), p.size(), t, eq, total, c == want ? "equal" : "DIFFERENT", e.line.at("C"));
    }

    // ---- 5: OpenSSL EVP on all 28 cases ----
    int ossl = 0;
    for (const auto& x : rfc) {
        const bytes a(x.input.begin(), x.input.begin() + x.h);
        const bytes p(x.input.begin() + x.h, x.input.end());
        const int t = 2 * ((x.cbc_iv_in[0] >> 3) & 7) + 2;
        bytes out = a;
        const bytes c = openssl_ccm(x.key, x.nonce, a, p, t);
        out.insert(out.end(), c.begin(), c.end());
        ossl += out == x.output;
    }
    for (std::size_t i = 0; i < sp.size(); ++i) {
        const auto& f = sp[i].f;
        const int t = static_cast<int>(f.at("C").size() - f.at("P").size());
        ossl += openssl_ccm(f.at("K"), f.at("N"), sp_a[i], f.at("P"), t) == f.at("C");
    }
    std::printf("%s EVP_aes_128_ccm: %d/%zu equal\n", OpenSSL_version(OPENSSL_VERSION), ossl, rfc.size() + sp.size());

    // ---- 6: inc128 from Ctr_1 versus counter(N, i), n = 13, p = 2^16 - 1 ----
    {
        const auto& x = rfc.front();
        aes k(x.key.data(), 16);
        const std::uint8_t* nn = x.nonce.data();
        const std::size_t p = 65535, m = (p + 15) / 16;
        block b = ccm::counter(nn, 13, 1);
        std::size_t eq = 0;
        bytes ks;
        for (std::size_t i = 1; i <= m; ++i) {
            const block ci = ccm::counter(nn, 13, i);
            eq += b == ci;
            const block si = k.encrypt(ci);
            ks.insert(ks.end(), si.begin(), si.end());
            if (i < m)
                ctr::inc128(b);
        }
        const bytes zero(p, 0);
        bytes out(p);
        ccm::ctr_crypt(k, nn, 13, zero.data(), out.data(), p);
        std::printf("inc128 from Ctr_1, n = 13, p = %zu: %zu/%zu blocks = counter(N, i), last %s\n", p, eq, m,
                    hex(b).c_str());
        std::printf("  ctr_crypt(0^p) = MSB_p(S_1 .. S_%zu) from counter(N, i): %s\n", m,
                    std::equal(out.begin(), out.end(), ks.begin()) ? "equal" : "DIFFERENT");
    }

    // ---- 7: AES calls for packet vector #1 ----
    {
        const auto& x = rfc.front();
        aes k(x.key.data(), 16);
        int calls = 0;
        k.on_step = [&](int r, const char* name, const block&) { calls += r == 0 && !std::strcmp(name, "input"); };
        const std::uint8_t* nn = x.nonce.data();
        const bytes a(x.input.begin(), x.input.begin() + x.h);
        const bytes p(x.input.begin() + x.h, x.input.end());
        const auto b = ccm::format(nn, 13, a.data(), a.size(), p.data(), p.size(), 8);
        ccm::cbc_mac(k, b);
        const int mac_calls = calls;
        bytes c(p.size());
        ccm::ctr_crypt(k, nn, 13, p.data(), c.data(), p.size());
        k.encrypt(ccm::counter(nn, 13, 0));
        const int ctr_calls = calls - mac_calls;
        calls = 0;
        bytes e(p.size() + 8);
        ccm::encrypt(k, nn, 13, a.data(), a.size(), p.data(), p.size(), e.data(), 8);
        std::printf("AES calls, vector #1: CBC-MAC r + 1 = %d, CTR m + 1 = %d (S_0..S_%d), total %d; ccm::encrypt %d\n",
                    mac_calls, ctr_calls, ctr_calls - 1, mac_calls + ctr_calls, calls);
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://www.rfc-editor.org/rfc/rfc3610.txt
curl -s -O https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf
pdftotext -layout nistspecialpublication800-38c.pdf 2>/dev/null
g++ -std=c++17 -O2 -Wall -Wextra rfc3610_enc.cpp -o rfc3610_enc -lcrypto && ./rfc3610_enc
# -> RFC 3610: 24 vectors (rfc3610.txt lines 567-1227), M = 8 in 12, M = 10 in 12
# ->   M, L from CBC IV in flags match CTR[MAC] length, 15 - n : 24/24
# ->   CTR Start  = Ctr_1 = counter(N, 1)    : 24/24 equal
# ->   CTR[000i]  = S_i = E_K(Ctr_i)         : 48/48 equal
# ->   CTR[MAC ]  = MSB_M(S_0)               : 24/24 equal
# ->   C = P ^ MSB_p(S_1 S_2), ctr_crypt     : 24/24 equal
# ->   U = T ^ MSB_M(S_0)                    : 24/24 equal
# ->   header||C||U, both lengths            : 24/24 equal, 24/24 equal
# ->   ccm::encrypt                          : 24/24 equal
# -> Packet vector #1: h = 8, p = 23, M = 8, m = 2
# ->   Ctr_0 0100000003020100a0a1a2a3a4a50000  S_0 3a2e46c8ec33a5485620542c022cc07d
# ->   Ctr_1 0100000003020100a0a1a2a3a4a50001  S_1 50859d916dcb6ddde077c2d1d4ec9f97
# ->   Ctr_2 0100000003020100a0a1a2a3a4a50002  S_2 7546717ac6de9aff640c9c06de6d0d8f
# ->   P1 08090a0b0c0d0e0f1011121314151617
# ->   P2 18191a1b1c1d1e
# ->   C1 588c979a61c663d2f066d0c2c0f98980
# ->   C2 6d5f6b61dac384
# ->   T 2dc697e411ca83a8  MSB_M(S_0) 3a2e46c8ec33a548  U 17e8d12cfdf926e0
# ->   out 0001020304050607 588c979a61c663d2f066d0c2c0f989806d5f6b61dac384 17e8d12cfdf926e0
# ->   length 8 + 23 + 8 = 39, rfc3610.txt line 586: Total packet length = 39
# -> SP 800-38C C.1: n 7 a 8 p 4 t 4  Ctr_i, S_i 4/4  C equal (line 1014)
# -> SP 800-38C C.2: n 8 a 16 p 16 t 6  Ctr_i, S_i 4/4  C equal (line 1042)
# -> SP 800-38C C.3: n 12 a 20 p 24 t 8  Ctr_i, S_i 6/6  C equal (line 1073)
# -> SP 800-38C C.4: n 13 a 65536 p 32 t 14  Ctr_i, S_i 6/6  C equal (line 1140)
# -> OpenSSL 3.0.2 15 Mar 2022 EVP_aes_128_ccm: 28/28 equal
# -> inc128 from Ctr_1, n = 13, p = 65535: 4096/4096 blocks = counter(N, i), last 0100000003020100a0a1a2a3a4a51000
# ->   ctr_crypt(0^p) = MSB_p(S_1 .. S_4096) from counter(N, i): equal
# -> AES calls, vector #1: CBC-MAC r + 1 = 4, CTR m + 1 = 3 (S_0..S_2), total 7; ccm::encrypt 7
```

</details>

Output cho thấy:

- **Nhãn của RFC.** `CTR Start` là $\mathit{Ctr}_1$, với byte cờ `01` = $L - 1$. `CTR[0001]` và `CTR[0002]` không phải counter block mà là keystream $S_1$ và $S_2$. `CTR[MAC ]` là 8 hay 10 byte đầu của $S_0$. Cả ba loại giá trị đều khớp ở 24/24 vector.
- **Vector 1.** Payload dài 23 byte, nên $m = 2$ và block mã thứ hai chỉ dài 7 byte. $U$ là $T$ XOR 8 byte đầu của $S_0$. Output gồm 8 byte AAD, 23 byte $C$ và 8 byte $U$, tổng 39 byte, đúng dòng "Total packet length = 39" của RFC.
- **SP 800-38C và OpenSSL.** Bản mã của cả bốn ví dụ khớp, kể cả ví dụ 4 với AAD 64 KiB. OpenSSL cho cùng 28 bản mã khi gọi đúng thứ tự ở mục 6.2.
- **Counter block.** Với $n = 13$ và $p = 65535$, $m = 4096$. Cả 4096 block sinh bằng `inc128` đều bằng $\mathit{Ctr}_i$ dựng theo định nghĩa. Block cuối kết thúc bằng `1000`, tức $i = 4096 < 2^{16}$.
- **Số lần AES.** Vector 1 tốn $r + 1 = 4$ lần cho CBC-MAC và $m + 1 = 3$ lần cho CTR, tổng 7 lần.

## 6. Giải mã và kiểm tag

### 6.1. Thứ tự của bên nhận

Quá trình giải mã (decryption-verification) ở [SP 800-38C mục 6.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=16) có mười bước. $\mathit{Clen}$ là độ dài của bản mã nhận được tính theo bit, kể cả $U$, và $\mathrm{LSB}_s$ lấy $s$ bit cuối:

$$
\begin{aligned}
1.\;& \text{if } \mathit{Clen} \le \mathit{Tlen} \text{ return INVALID} \\
2.\;& \mathit{Ctr}_0, \ldots, \mathit{Ctr}_m, \quad m = \lceil (\mathit{Clen} - \mathit{Tlen})/128 \rceil \\
3.\;& S_j = E_K(\mathit{Ctr}_j), \quad j = 0, 1, \ldots, m \\
4.\;& S = S_1 \,\|\, \cdots \,\|\, S_m \\
5.\;& P = \mathrm{MSB}_{\mathit{Clen} - \mathit{Tlen}}(C) \oplus \mathrm{MSB}_{\mathit{Clen} - \mathit{Tlen}}(S) \\
6.\;& T = \mathrm{LSB}_{\mathit{Tlen}}(C) \oplus \mathrm{MSB}_{\mathit{Tlen}}(S_0) \\
7.\;& \text{if } N, A, P \text{ not valid return INVALID, else } B_0, \ldots, B_r = \mathrm{format}(N, A, P) \\
8.\;& Y_0 = E_K(B_0) \\
9.\;& Y_i = E_K(B_i \oplus Y_{i-1}), \quad i = 1, \ldots, r \\
10.\;& \text{if } T \ne \mathrm{MSB}_{\mathit{Tlen}}(Y_r) \text{ return INVALID, else return } P
\end{aligned}
$$

Thứ tự này là bắt buộc, vì MAC tính trên bản rõ. Bên nhận chỉ có $P$ sau bước 5, nên chỉ tính được MAC ở bước 7-9. Với GCM thì ngược lại: GHASH tính trên bản mã, nên bên nhận kiểm tag trước rồi mới giải mã ([aes-gcm.md](../aes-gcm/aes-gcm.md) mục 7.1). Với CCM, toàn bộ bản rõ đã nằm trong bộ nhớ của bên nhận trước khi nó biết message có thật hay không.

Vì vậy cả hai chuẩn đặt yêu cầu cho lúc tag sai. SP 800-38C viết: "When the error message INVALID is returned, the payload P and the MAC T shall not be revealed". Nó còn đòi kẻ tấn công không phân biệt được lỗi ở bước 7 với lỗi ở bước 10, chẳng hạn qua thời gian trả lỗi. [RFC 3610 mục 2.6](https://www.rfc-editor.org/rfc/rfc3610#section-2.6) viết: "If the CBC-MAC verification fails, the receiver MUST destroy all information, except for the fact that the CBC-MAC verification failed".

Bước 10 so hai chuỗi $t$ byte. Phép so phải chạy hết $t$ byte và không dừng ở byte khác đầu tiên, vì lý do ở [hmac.md](../../hash/hmac/hmac.md) mục 7. `ccm::decrypt` dùng `gcm::tags_equal`, còn OpenSSL dùng `CRYPTO_memcmp` ([ciphercommon_ccm_hw.c dòng 59-65](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_ccm_hw.c#L59-L65)).

Bước 1 lệch với phần còn lại của tài liệu. Nó trả INVALID khi $\mathit{Clen} \le \mathit{Tlen}$, tức từ chối cả bản mã chỉ gồm tag. Nhưng chú thích ở [mục 5.3](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=13) viết: "The payload may also be empty, in which case the specification degenerates to an authentication mode on the associated data". Bộ CAVP có 120 ca giải mã hợp lệ với payload rỗng (mục 7.1), và OpenSSL nhận chúng. `ccm::decrypt` vì vậy chỉ từ chối khi $\mathit{Clen} < \mathit{Tlen}$.

Chương trình dưới đây chạy bên nhận từng bước, trên cùng message với lab ở [aes-gcm.md](../aes-gcm/aes-gcm.md) mục 7.1. Khóa là `000102..0f`, nonce dài 12 byte, AAD là header 5 byte của một record TLS, payload dài 29 byte và $t = 16$. Sau đó nó chạy từng ca lỗi qua `ccm::decrypt` và qua OpenSSL:

<details>
<summary>Code</summary>

```cpp
// What the CCM receiver (SP 800-38C section 6.2) holds when it decides:
// decrypt first, recompute the CBC-MAC over that P, compare, and return
// only INVALID on failure. Every failure branch runs with ccm.hpp and
// with OpenSSL. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra verify.cpp -o verify -lcrypto && ./verify

#include "code/ccm.hpp"

#include <openssl/err.h>
#include <openssl/evp.h>

#include <cstdio>
#include <string>

using ccm::block;
using ccm::bytes;

static const bytes key = aes::from_hex("000102030405060708090a0b0c0d0e0f");
static const bytes nonce12 = aes::from_hex("cafebabefacedbaddecaf888");
static const bytes header = aes::from_hex("170303002d");
static const std::string text = "amount=100&to=bob&note=hello!";

static long aes_calls = 0;

static bytes ossl_encrypt(const bytes& p, std::size_t t) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    bytes out(p.size() + t);
    std::uint8_t dummy = 0;
    int len = 0;
    EVP_EncryptInit_ex(ctx, EVP_aes_128_ccm(), nullptr, nullptr, nullptr);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, 12, nullptr);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, static_cast<int>(t), nullptr);
    EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce12.data());
    EVP_EncryptUpdate(ctx, nullptr, &len, nullptr, static_cast<int>(p.size()));
    EVP_EncryptUpdate(ctx, nullptr, &len, header.data(), static_cast<int>(header.size()));
    EVP_EncryptUpdate(ctx, p.empty() ? &dummy : out.data(), &len, p.empty() ? &dummy : p.data(),
                      static_cast<int>(p.size()));
    EVP_EncryptFinal_ex(ctx, out.data() + p.size(), &len);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, static_cast<int>(t), out.data() + p.size());
    EVP_CIPHER_CTX_free(ctx);
    return out;
}

static std::string ossl_error(const std::string& call, int ret) {
    const char* reason = ERR_reason_error_string(ERR_get_error());
    ERR_clear_error();
    return call + " = " + std::to_string(ret) + " (" + (reason ? reason : "no error") + ")";
}

// Splits cu = C || U as a receiver would: the last t octets are the tag.
// Returns the verdict line and sets ok; out gets what OpenSSL left there.
static std::string ossl_decrypt(const bytes& n, const bytes& a, const bytes& cu, std::size_t t,
                                bool& ok, bytes& out) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    const int c_len = static_cast<int>(cu.size()) - static_cast<int>(t);
    const std::uint8_t* tag = cu.size() >= t ? cu.data() + c_len : nullptr;
    std::uint8_t dummy = 0;
    int len = 0;
    std::string r;
    ok = false;
    out.assign(c_len > 0 ? c_len : 0, 0xee);
    EVP_DecryptInit_ex(ctx, EVP_aes_128_ccm(), nullptr, nullptr, nullptr);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, static_cast<int>(n.size()), nullptr);
    int ret = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, static_cast<int>(t),
                                  const_cast<std::uint8_t*>(tag));
    if (tag == nullptr)
        r = "SET_TAG(NULL) = " + std::to_string(ret) + ", ";
    if (ret != 1) {
        r += ossl_error("SET_TAG", ret);
    } else {
        EVP_DecryptInit_ex(ctx, nullptr, nullptr, key.data(), n.data());
        ret = EVP_DecryptUpdate(ctx, nullptr, &len, nullptr, c_len);
        if (ret != 1) {
            r += ossl_error("DecryptUpdate(len " + std::to_string(c_len) + ")", ret);
        } else {
            EVP_DecryptUpdate(ctx, nullptr, &len, a.data(), static_cast<int>(a.size()));
            ret = EVP_DecryptUpdate(ctx, c_len ? out.data() : &dummy, &len,
                                    c_len ? cu.data() : &dummy, c_len);
            ok = ret == 1;
            r += "DecryptUpdate = " + std::to_string(ret);
            ERR_clear_error();
        }
    }
    EVP_CIPHER_CTX_free(ctx);
    return r;
}

// Section 6.2 read literally: step 1 rejects Clen <= Tlen before anything else.
static bool decrypt_literal(const aes& k, const bytes& cu, std::size_t t, std::uint8_t* p) {
    if (8 * cu.size() <= 8 * t)
        return false;
    return ccm::decrypt(k, nonce12.data(), 12, header.data(), header.size(), cu.data(),
                        cu.size(), t, p);
}

static std::string show(const std::uint8_t* p, std::size_t len) {
    std::string s;
    for (std::size_t i = 0; i < len; ++i)
        s += (p[i] >= 0x20 && p[i] < 0x7f) ? static_cast<char>(p[i]) : '.';
    return s;
}

int main() {
    aes k(key.data(), 16);
    k.on_step = [](int, const char* name, const block&) {
        if (std::string(name) == "input")
            ++aes_calls;
    };
    const bytes p(text.begin(), text.end());
    const std::size_t t = 16;

    // 1. Sender: ccm::encrypt and OpenSSL.
    bytes cu(p.size() + t);
    ccm::encrypt(k, nonce12.data(), 12, header.data(), header.size(), p.data(), p.size(),
                 cu.data(), t);
    const bytes cu_ossl = ossl_encrypt(p, t);
    int same = 0;
    for (std::size_t i = 0; i < cu.size(); ++i)
        same += cu[i] == cu_ossl[i];
    std::printf("1. C  %s\n", aes::to_hex(cu.data(), p.size()).c_str());
    std::printf("1. U  %s\n", aes::to_hex(cu.data() + p.size(), t).c_str());
    std::printf("1. ccm::encrypt vs OpenSSL: %d of %zu octets equal\n", same, cu.size());

    // 2. Honest receiver, step by step.
    const std::size_t c_bits = 8 * cu.size(), t_bits = 8 * t, p_len = cu.size() - t;
    std::printf("2. step 1: Clen = %zu bits, Tlen = %zu bits, Clen > Tlen\n", c_bits, t_bits);
    const std::size_t m = (p_len + 15) / 16;
    std::printf("2. step 2: m = ceil((%zu - %zu) / 128) = %zu\n", c_bits, t_bits, m);
    aes_calls = 0;
    std::vector<block> s(m + 1);
    for (std::size_t j = 0; j <= m; ++j) {
        s[j] = k.encrypt(ccm::counter(nonce12.data(), 12, j));
        std::printf("2. step 3: S%zu = E_K(Ctr%zu) = %s\n", j, j, aes::to_hex(s[j]).c_str());
    }
    bytes plain(p_len);
    for (std::size_t i = 0; i < p_len; ++i)
        plain[i] = cu[i] ^ s[1 + i / 16][i % 16];
    std::printf("2. step 5: P = C xor MSB_%zu(S1 || S2) = \"%s\"\n", 8 * p_len,
                show(plain.data(), p_len).c_str());
    std::uint8_t tag[16];
    for (std::size_t i = 0; i < t; ++i)
        tag[i] = cu[p_len + i] ^ s[0][i];
    std::printf("2. step 6: T = U xor MSB_128(S0) = %s\n", aes::to_hex(tag, t).c_str());
    const auto b = ccm::format(nonce12.data(), 12, header.data(), header.size(), plain.data(),
                               p_len, t);
    const std::size_t r = b.size() - 1;
    std::printf("2. step 7: r = %zu, B1 = %s ([5]_16 || A || 0)\n", r,
                aes::to_hex(b[1]).c_str());
    const block y = ccm::cbc_mac(k, b);
    std::printf("2. steps 8-9: Y%zu = %s\n", r, aes::to_hex(y).c_str());
    const bool match = gcm::tags_equal(tag, y.data(), t);
    std::printf("2. step 10: MSB_128(Y%zu) == T: %s, return P\n", r, match ? "yes" : "no");
    const long traced = aes_calls;
    aes_calls = 0;
    bytes got(p_len);
    ccm::decrypt(k, nonce12.data(), 12, header.data(), header.size(), cu.data(), cu.size(), t,
                 got.data());
    std::printf("2. AES calls before the decision: (m + 1) + (r + 1) = %zu + %zu = %zu,"
                " traced %ld, in ccm::decrypt %ld\n",
                m + 1, r + 1, m + 1 + r + 1, traced, aes_calls);

    // 3. Failure cases.
    struct test {
        const char* name;
        bytes n, a, cu;
        std::size_t t;
    };
    std::vector<test> cases;
    cases.push_back({"(a) unchanged", nonce12, header, cu, t});
    cases.push_back({"(b) C[0] ^= 0x02", nonce12, header, cu, t});
    cases.back().cu[0] ^= 0x02;
    cases.push_back({"(c) U[0] ^= 0x01", nonce12, header, cu, t});
    cases.back().cu[p_len] ^= 0x01;
    cases.push_back({"(d) A[4] ^= 0x01", nonce12, header, cu, t});
    cases.back().a[4] ^= 0x01;
    cases.push_back({"(e) N[11] ^= 0x01", nonce12, header, cu, t});
    cases.back().n[11] ^= 0x01;
    cases.push_back({"(f) last octet dropped", nonce12, header, bytes(cu.begin(), cu.end() - 1), t});
    cases.push_back({"(g) decrypt with t = 8", nonce12, header, cu, 8});
    cases.push_back({"(h) 10 octets only", nonce12, header, bytes(cu.begin(), cu.begin() + 10), t});
    std::printf("3. %-23s %-8s %-60s %s\n", "case", "ccm.hpp", "OpenSSL", "agree");
    for (const auto& c : cases) {
        bytes pc(c.cu.size(), 0xee);
        const bool ok = ccm::decrypt(k, c.n.data(), c.n.size(), c.a.data(), c.a.size(),
                                     c.cu.data(), c.cu.size(), c.t, pc.data());
        bool ok_ossl = false;
        bytes po;
        const std::string v = ossl_decrypt(c.n, c.a, c.cu, c.t, ok_ossl, po);
        std::printf("3. %-23s %-8s %-60s %s\n", c.name, ok ? "VALID" : "INVALID", v.c_str(),
                    ok == ok_ossl ? "yes" : "no");
        if (c.name[1] != 'b')
            continue;
        // What the receiver held at steps 5, 6 and 10 of case (b).
        bytes pb(p_len);
        ccm::ctr_crypt(k, nonce12.data(), 12, c.cu.data(), pb.data(), p_len);
        const block yb = ccm::cbc_mac(k, ccm::format(nonce12.data(), 12, header.data(),
                                                     header.size(), pb.data(), p_len, t));
        std::printf("3.     step 5 P'           = \"%s\"\n", show(pb.data(), p_len).c_str());
        std::printf("3.     step 10 MSB_128(Y%zu) = %s\n", r, aes::to_hex(yb).c_str());
        std::printf("3.     step 6 received T   = %s\n", aes::to_hex(tag, t).c_str());
        std::size_t kept = 0, zero = 0;
        for (std::size_t i = 0; i < p_len; ++i) {
            kept += pc[i] == 0xee;
            zero += po[i] == 0;
        }
        std::printf("3.     ccm.hpp p buffer: %zu of %zu octets untouched;"
                    " OpenSSL out buffer: %zu of %zu octets zero\n",
                    kept, p_len, zero, p_len);
    }

    // 4. Empty payload: C || U is just U, Clen = Tlen.
    bytes e(t);
    ccm::encrypt(k, nonce12.data(), 12, header.data(), header.size(), nullptr, 0, e.data(), t);
    const bytes e_ossl = ossl_encrypt(bytes(), t);
    std::printf("4. P empty: C || U = U = %s, OpenSSL encrypt equal: %s\n",
                aes::to_hex(e.data(), t).c_str(), e == e_ossl ? "yes" : "no");
    std::uint8_t none = 0;
    for (int bad = 0; bad < 2; ++bad) {
        bytes ce = e;
        ce[0] ^= bad;
        const bool ok_e = ccm::decrypt(k, nonce12.data(), 12, header.data(), header.size(),
                                       ce.data(), ce.size(), t, &none);
        bool ok_e_ossl = false;
        bytes po;
        const std::string v = ossl_decrypt(nonce12, header, ce, t, ok_e_ossl, po);
        const bool ok_lit = decrypt_literal(k, ce, t, &none);
        std::printf("4. %s Clen = Tlen = %zu bits: ccm.hpp %s, OpenSSL %s, literal step 1 %s\n",
                    bad ? "U[0] ^= 0x01," : "unchanged,   ", 8 * t, ok_e ? "VALID" : "INVALID",
                    v.c_str(), ok_lit ? "VALID" : "INVALID");
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra verify.cpp -o verify -lcrypto && ./verify
# -> 1. C  38326bfb69f1d5451293cb20309d758372a3f4349978014337d6d85281
# -> 1. U  98e07d736e785fc1da181408d722b0c0
# -> 1. ccm::encrypt vs OpenSSL: 45 of 45 octets equal
# -> 2. step 1: Clen = 360 bits, Tlen = 128 bits, Clen > Tlen
# -> 2. step 2: m = ceil((360 - 128) / 128) = 2
# -> 2. step 3: S0 = E_K(Ctr0) = 53887b94859490295cfb6edc0c666e09
# -> 2. step 3: S1 = E_K(Ctr1) = 595f048e0785e87422a3ed545fa017ec
# -> 2. step 3: S2 = E_K(Ctr2) = 10859a5bed1d3c2b52bab43da0a6d654
# -> 2. step 5: P = C xor MSB_232(S1 || S2) = "amount=100&to=bob&note=hello!"
# -> 2. step 6: T = U xor MSB_128(S0) = cb6806e7ebeccfe886e37ad4db44dec9
# -> 2. step 7: r = 3, B1 = 0005170303002d000000000000000000 ([5]_16 || A || 0)
# -> 2. steps 8-9: Y3 = cb6806e7ebeccfe886e37ad4db44dec9
# -> 2. step 10: MSB_128(Y3) == T: yes, return P
# -> 2. AES calls before the decision: (m + 1) + (r + 1) = 3 + 4 = 7, traced 7, in ccm::decrypt 7
# -> 3. case                    ccm.hpp  OpenSSL                                                      agree
# -> 3. (a) unchanged           VALID    DecryptUpdate = 1                                            yes
# -> 3. (b) C[0] ^= 0x02        INVALID  DecryptUpdate = 0                                            yes
# -> 3.     step 5 P'           = "cmount=100&to=bob&note=hello!"
# -> 3.     step 10 MSB_128(Y3) = 3adf04af35b70aa2d97635bd6b810355
# -> 3.     step 6 received T   = cb6806e7ebeccfe886e37ad4db44dec9
# -> 3.     ccm.hpp p buffer: 29 of 29 octets untouched; OpenSSL out buffer: 29 of 29 octets zero
# -> 3. (c) U[0] ^= 0x01        INVALID  DecryptUpdate = 0                                            yes
# -> 3. (d) A[4] ^= 0x01        INVALID  DecryptUpdate = 0                                            yes
# -> 3. (e) N[11] ^= 0x01       INVALID  DecryptUpdate = 0                                            yes
# -> 3. (f) last octet dropped  INVALID  DecryptUpdate = 0                                            yes
# -> 3. (g) decrypt with t = 8  INVALID  DecryptUpdate = 0                                            yes
# -> 3. (h) 10 octets only      INVALID  SET_TAG(NULL) = 1, DecryptUpdate(len -6) = 0 (update error)  yes
# -> 4. P empty: C || U = U = b30bf91b286770057edbefa5bda28706, OpenSSL encrypt equal: yes
# -> 4. unchanged,    Clen = Tlen = 128 bits: ccm.hpp VALID, OpenSSL DecryptUpdate = 1, literal step 1 INVALID
# -> 4. U[0] ^= 0x01, Clen = Tlen = 128 bits: ccm.hpp INVALID, OpenSSL DecryptUpdate = 0, literal step 1 INVALID
```

</details>

Output cho thấy:

- **Phần 2.** Payload dài $360 - 128 = 232$ bit, nên $m = 2$ và bên nhận tính $S_0$, $S_1$, $S_2$. $B_1$ là $[5]_{16}$ = `0005`, rồi tới 5 byte AAD và byte 0, nên $r = 3$. Bên nhận gọi AES $3 + 4 = 7$ lần trước khi biết kết quả. Chương trình gắn vào `aes::on_step`, callback mà `aes.hpp` gọi sau mỗi bước của AES, một hàm đếm bước `input`, tức đếm lần gọi AES. Hàm này cũng đếm được 7 lần trong `ccm::decrypt`.
- **Ca (b).** Lật bit `0x02` của byte mã đầu tiên làm bản rõ ở bước 5 thành "cmount=...". Bên nhận đã có chuỗi này trong bộ nhớ, nhưng MAC tính lại trên nó khác $T$ nhận được, nên bên nhận trả INVALID. `ccm::decrypt` không ghi gì vào buffer của bên gọi. OpenSSL đã ghi bản rõ vào buffer, rồi xóa thành 29 byte 0 bằng `OPENSSL_cleanse` ([ciphercommon_ccm_hw.c dòng 66-67](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_ccm_hw.c#L66-L67)).
- **Ca (c) tới (g).** Mọi thay đổi trên $U$, $A$, nonce, độ dài bản mã hay độ dài tag đều bị từ chối, ở cả hai bản cài. Ở ca (g), bên nhận lấy 8 byte cuối làm $U$ và 37 byte đầu làm payload. Byte cờ của $B_0$ cũng đổi, vì nó chứa $(t-2)/2$.
- **Ca (h).** Bản mã 10 byte ngắn hơn tag. `ccm::decrypt` từ chối trước mọi lần gọi AES. Chương trình cố ý tính độ dài payload $10 - 16 = -6$ và đưa cho OpenSSL. Lệnh `SET_TAG` vẫn trả 1, với con trỏ tag là `NULL` vì bản mã không đủ $t$ byte. Chỉ lệnh `EVP_DecryptUpdate` khai độ dài -6 bị tầng EVP từ chối, với lý do `update error`. Vì vậy bên nhận phải tự kiểm bản mã dài ít nhất $t$ byte trước khi tính độ dài payload.
- **Phần 4.** Với payload rỗng, bản mã chỉ còn $U$, và $\mathit{Clen} = \mathit{Tlen} = 128$ bit. `ccm.hpp` và OpenSSL nhận ca này, còn bản cài làm đúng nguyên văn bước 1 thì từ chối. Lật một bit của $U$ thì cả ba bản cài đều từ chối, nên OpenSSL thật sự kiểm tag ở ca payload rỗng.

### 6.2. Giao diện EVP của OpenSSL

Giao diện EVP của OpenSSL cho CCM khác GCM ở bốn chỗ. Tham số phải đặt trước khóa. Độ dài payload phải khai trước AAD. AAD và payload, mỗi thứ đi trong đúng một lệnh update. Tag được kiểm ở `EVP_DecryptUpdate`, không ở `EVP_DecryptFinal_ex`. Bảng dưới đây là thứ tự gọi khi giải mã, theo man page [EVP_EncryptInit(3), phần CCM Mode](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/EVP_EncryptInit.pod#L1323-L1356) và code provider của OpenSSL 3.0.2:

<div align="center">

| Bước | Lệnh | Ghi chú |
|---:|:---|:---|
| 1 | `EVP_DecryptInit_ex(ctx, EVP_aes_128_ccm(), NULL, NULL, NULL)` | Chưa đặt khóa |
| 2 | `EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, 12, NULL)` | Mặc định là 7 byte |
| 3 | `EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, 16, tag)` | Khi mã hóa thì truyền `NULL`; mặc định là 12 byte |
| 4 | `EVP_DecryptInit_ex(ctx, NULL, NULL, key, nonce)` | Đặt khóa và nonce |
| 5 | `EVP_DecryptUpdate(ctx, NULL, &len, NULL, c_len)` | Khai độ dài payload |
| 6 | `EVP_DecryptUpdate(ctx, NULL, &len, aad, a_len)` | Đúng một lần, chỉ khi $a > 0$ |
| 7 | `EVP_DecryptUpdate(ctx, out, &len, in, c_len)` | Đúng một lần, `in` khác `NULL`; giá trị trả về là kết quả kiểm tag |
| 8 | `EVP_DecryptFinal_ex(ctx, out + len, &len)` | Luôn trả 1 và không ra byte nào |

</div>

Khi mã hóa, thứ tự giống hệt, và tag lấy bằng `EVP_CTRL_AEAD_GET_TAG` sau bước 8. Lý do của từng quy tắc nằm trong code:

- **Mặc định.** Provider giữ $q$ trong biến `l` và $t$ trong biến `m`, khởi tạo `l = 8` và `m = 12` ([ciphercommon_ccm.c dòng 449-450](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_ccm.c#L449-L450)). Độ dài nonce là `15 - ctx->l` ([dòng 63-66](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_ccm.c#L63-L66)), tức 7 byte. Man page cũng ghi "it is 7 by default for AES".
- **Tham số trước khóa.** Lúc đặt khóa, provider gọi `CRYPTO_ccm128_init` ([cipher_aes_ccm_hw.c dòng 20-25](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_ccm_hw.c#L20-L25)). Hàm này ghi $q - 1$ và $(t-2)/2$ vào byte cờ ngay lúc đó ([ccm128.c dòng 31](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ccm128.c#L31)). `CRYPTO_ccm128_setiv` về sau đọc lại $q$ từ byte cờ này ([dòng 40-65](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ccm128.c#L40-L65)).
- **Độ dài trước AAD.** Lệnh mang AAD bị từ chối khi chưa có độ dài, với comment "If we have AAD, we need a message length" ([ciphercommon_ccm.c dòng 406](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_ccm.c#L406)). Độ dài nằm trong $B_0$, và $B_0$ phải đi vào chuỗi CBC-MAC trước block AAD đầu tiên.
- **Một lần AAD.** Mỗi lần gọi, `CRYPTO_ccm128_aad` tính lại $E_K(B_0)$ vào trạng thái CBC-MAC, rồi mã hóa độ dài của riêng phần AAD trong lần gọi đó ([ccm128.c dòng 68-111](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ccm128.c#L68-L111)). Provider chỉ kiểm độ dài payload đã được khai, không chặn lần gọi AAD thứ hai ([ciphercommon_ccm.c dòng 401-411](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_ccm.c#L401-L411)). Chia AAD làm hai lần gọi thì cả hai lần trả 1, nhưng tag chỉ xác thực phần gửi sau cùng (kiểm 8).
- **Một lần update cho payload.** Lệnh mang payload phải chứa đủ $p$ byte. Lệnh mã hóa dựng lại $p$ từ $Q$ và so với độ dài dữ liệu của lần gọi đó ([ccm128.c dòng 154-168](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ccm128.c#L154-L168)), nên chia payload làm hai lần gọi thì lần đầu đã lệch. Lần giải mã thành công xóa các cờ trạng thái, "so calling this method again will fail" ([ciphercommon_ccm.c dòng 428](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_ccm.c#L428)).
- **Tag ở update.** Hàm giải mã của provider tính tag, so bằng `CRYPTO_memcmp`, và xóa output khi tag sai ([ciphercommon_ccm_hw.c dòng 48-68](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_ccm_hw.c#L48-L68)). Còn lệnh có `in == NULL` và `out != NULL` bị coi là lệnh Final: "EVP_\*Final() doesn't return any data" ([ciphercommon_ccm.c dòng 394-396](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_ccm.c#L394-L396)). Nhánh này nhảy thẳng tới nhãn `finish` và trả 1 mà không kiểm tag. `EVP_DecryptFinal_ex` đi đúng nhánh đó ([dòng 284-298](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_ccm.c#L284-L298)).

Chương trình dưới đây chạy từng quy tắc với cả nhánh đúng và nhánh sai. Nó in giá trị trả về và lý do lỗi OpenSSL ghi lại, và so bản mã với `ccm.hpp` khi cần:

<details>
<summary>Code</summary>

```cpp
// How OpenSSL 3.0's EVP interface for AES-128-CCM must be called: default
// lengths, the order of SET_IVLEN / SET_TAG / key, the total length before
// AAD and data, the decryption rules, and AAD passed in two updates. Each
// rule runs with its success and its failure branch; outputs are compared
// with ccm.hpp. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra evp_ccm.cpp -o evp_ccm -lcrypto && ./evp_ccm

#include "code/ccm.hpp"

#include <openssl/err.h>
#include <openssl/evp.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

using bytes = std::vector<std::uint8_t>;

static const bytes key = aes::from_hex("000102030405060708090a0b0c0d0e0f");
static const aes k(key.data(), 16);
static const std::string p_str = "amount=100&to=bob&note=hello!";
static const auto* p = reinterpret_cast<const std::uint8_t*>(p_str.data());
static const int p_len = 29;
static const std::uint8_t a[5] = {0x17, 0x03, 0x03, 0x00, 0x2d};
static const bytes nonce1 = aes::from_hex("101112131415161718191a1b");
static const bytes nonce2 = aes::from_hex("101112131415161718191a1c");

static int n_cmp = 0, n_eq = 0;

// All queued error reasons, then an empty queue for the next check.
static std::string reasons() {
    std::string s;
    while (unsigned long e = ERR_get_error()) {
        const char* r = ERR_reason_error_string(e);
        s += (s.empty() ? "" : " / ") + std::string(r ? r : "?");
    }
    return s.empty() ? "no error queued" : s;
}

// "1", or "0 (reasons)".
static std::string rv(int r) {
    if (r == 1) {
        ERR_clear_error();
        return "1";
    }
    return std::to_string(r) + " (" + reasons() + ")";
}

static int ctrl(EVP_CIPHER_CTX* ctx, int type, int arg, void* ptr) {
    return EVP_CIPHER_CTX_ctrl(ctx, type, arg, ptr);
}

// ccm.hpp: C || T with the first n nonce octets, A included or not.
static bytes ref(const bytes& nonce, std::size_t n, std::size_t t, bool with_a) {
    bytes out(p_len + t);
    ccm::encrypt(k, nonce.data(), n, with_a ? a : nullptr, with_a ? 5 : 0, p, p_len,
                 out.data(), t);
    return out;
}

static const char* same(const bytes& x, const bytes& y) {
    ++n_cmp;
    n_eq += x == y;
    return x == y ? "yes" : "no";
}

// Context initialised with the cipher; m and l set before the key when given.
static EVP_CIPHER_CTX* new_enc(int ivlen, int taglen) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    EVP_EncryptInit_ex(ctx, EVP_aes_128_ccm(), nullptr, nullptr, nullptr);
    if (ivlen)
        ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, ivlen, nullptr);
    if (taglen)
        ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, taglen, nullptr);
    return ctx;
}

// Total length, A, P in one update, final; c gets the 29 ciphertext octets.
static int enc_all(EVP_CIPHER_CTX* ctx, bytes& c) {
    int len = 0, r = 1;
    c.assign(p_len, 0);
    r &= EVP_EncryptUpdate(ctx, nullptr, &len, nullptr, p_len);
    r &= EVP_EncryptUpdate(ctx, nullptr, &len, a, 5);
    r &= EVP_EncryptUpdate(ctx, c.data(), &len, p, p_len);
    r &= EVP_EncryptFinal_ex(ctx, c.data() + len, &len);
    return r;
}

// Encrypts with the given nonce buffer and returns C || T (t octets).
static bytes enc_tag(int ivlen, int taglen, const bytes& nonce, int t) {
    EVP_CIPHER_CTX* ctx = new_enc(ivlen, taglen);
    EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce.data());
    bytes c;
    enc_all(ctx, c);
    c.resize(p_len + t);
    ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, t, c.data() + p_len);
    EVP_CIPHER_CTX_free(ctx);
    return c;
}

// Decryption with SET_IVLEN 12 and m = 16; the expected tag set when not null.
static EVP_CIPHER_CTX* new_dec(const std::uint8_t* tag) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    EVP_DecryptInit_ex(ctx, EVP_aes_128_ccm(), nullptr, nullptr, nullptr);
    ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, 12, nullptr);
    ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, 16, const_cast<std::uint8_t*>(tag));
    EVP_DecryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce1.data());
    int len = 0;
    EVP_DecryptUpdate(ctx, nullptr, &len, nullptr, p_len);
    EVP_DecryptUpdate(ctx, nullptr, &len, a, 5);
    ERR_clear_error();
    return ctx;
}

// Check 7: decrypts the first n_p octets of P (n = 12, t = 16, with A) after
// the length call with n_p and the AAD update. mode 'a': data update with
// in = C and inl = n_p; 'b': data update with in = NULL, inl = 0; 'c': no
// data update. Returns "update u, final f" or "final f".
static std::string empty_case(int n_p, char mode, bool forged) {
    bytes ct(n_p + 16);
    ccm::encrypt(k, nonce1.data(), 12, a, 5, p, n_p, ct.data(), 16);
    if (forged)
        ct[n_p] ^= 0x01;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    EVP_DecryptInit_ex(ctx, EVP_aes_128_ccm(), nullptr, nullptr, nullptr);
    ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, 12, nullptr);
    ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, 16, ct.data() + n_p);
    EVP_DecryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce1.data());
    int len = 0;
    EVP_DecryptUpdate(ctx, nullptr, &len, nullptr, n_p);
    EVP_DecryptUpdate(ctx, nullptr, &len, a, 5);
    ERR_clear_error();
    std::uint8_t out[16];
    std::string s;
    if (mode != 'c') {
        const std::uint8_t* in = mode == 'a' ? ct.data() : nullptr;
        int r = EVP_DecryptUpdate(ctx, out, &len, in, mode == 'a' ? n_p : 0);
        s = "update " + std::to_string(r) + ", ";
    }
    int f = EVP_DecryptFinal_ex(ctx, out, &len);
    ERR_clear_error();
    EVP_CIPHER_CTX_free(ctx);
    return s + "final " + std::to_string(f);
}

// Check 8: decrypts s = C || T (n = 12, t = 16) with the AAD passed as the
// given pieces, one update each; returns the data update's verdict.
static std::string dec_pieces(const bytes& s, const std::vector<bytes>& pieces, bytes& out) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    EVP_DecryptInit_ex(ctx, EVP_aes_128_ccm(), nullptr, nullptr, nullptr);
    ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, 12, nullptr);
    ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, 16, const_cast<std::uint8_t*>(s.data() + p_len));
    EVP_DecryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce1.data());
    int len = 0;
    EVP_DecryptUpdate(ctx, nullptr, &len, nullptr, p_len);
    for (const bytes& piece : pieces)
        EVP_DecryptUpdate(ctx, nullptr, &len, piece.data(), static_cast<int>(piece.size()));
    ERR_clear_error();
    out.assign(p_len, 0);
    std::string r = rv(EVP_DecryptUpdate(ctx, out.data(), &len, s.data(), p_len));
    EVP_CIPHER_CTX_free(ctx);
    return r;
}

int main() {
    // 1. Reported lengths and accepted ranges.
    EVP_CIPHER* fetched = EVP_CIPHER_fetch(nullptr, "AES-128-CCM", nullptr);
    EVP_CIPHER_CTX* ctx = new_enc(0, 0);
    std::printf("1 iv length: EVP_aes_128_ccm %d, fetched %d, ctx after init %d; ctx tag length %d\n",
                EVP_CIPHER_get_iv_length(EVP_aes_128_ccm()), EVP_CIPHER_get_iv_length(fetched),
                EVP_CIPHER_CTX_get_iv_length(ctx), EVP_CIPHER_CTX_get_tag_length(ctx));
    EVP_CIPHER_free(fetched);
    std::string line;
    for (int n : {6, 7, 13, 14})
        line += " " + std::to_string(n) + " -> " + rv(ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, n, nullptr)) + (n == 14 ? "" : ",");
    std::printf("1 SET_IVLEN%s\n", line.c_str());
    line.clear();
    for (int t : {2, 4, 5, 16, 18})
        line += " " + std::to_string(t) + " -> " + rv(ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, t, nullptr)) + (t == 18 ? "" : ",");
    std::printf("1 SET_TAG NULL%s\n", line.c_str());
    EVP_CIPHER_CTX_free(ctx);

    ctx = new_enc(0, 0);
    EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce1.data());
    bytes c;
    std::printf("1 encrypt without SET_TAG -> %s\n", rv(enc_all(ctx, c)).c_str());
    std::uint8_t tag[16];
    std::string g16 = rv(ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, 16, tag));
    std::string g12 = rv(ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, 12, tag));
    std::printf("1 GET_TAG 16 -> %s; GET_TAG 12 -> %s\n", g16.c_str(), g12.c_str());
    EVP_CIPHER_CTX_free(ctx);

    // 2. 12-octet nonce buffers without SET_IVLEN, then in the correct order.
    bytes d1 = enc_tag(0, 0, nonce1, 12), d2 = enc_tag(0, 0, nonce2, 12);
    std::printf("2 default, nonces differ in octet 12: C equal %s, T equal %s\n",
                bytes(d1.begin(), d1.begin() + p_len) == bytes(d2.begin(), d2.begin() + p_len) ? "yes" : "no",
                bytes(d1.begin() + p_len, d1.end()) == bytes(d2.begin() + p_len, d2.end()) ? "yes" : "no");
    std::printf("2 default C||T == ccm.hpp(n = 7, t = 12): %s\n", same(d1, ref(nonce1, 7, 12, true)));
    bytes o1 = enc_tag(12, 16, nonce1, 16), o2 = enc_tag(12, 16, nonce2, 16);
    std::printf("2 SET_IVLEN 12, SET_TAG 16, then key: C equal %s, T equal %s\n",
                bytes(o1.begin(), o1.begin() + p_len) == bytes(o2.begin(), o2.begin() + p_len) ? "yes" : "no",
                bytes(o1.begin() + p_len, o1.end()) == bytes(o2.begin() + p_len, o2.end()) ? "yes" : "no");
    std::printf("2 C||T == ccm.hpp(n = 12, t = 16): nonce 1 %s, nonce 2 %s\n",
                same(o1, ref(nonce1, 12, 16, true)), same(o2, ref(nonce2, 12, 16, true)));

    // 3. SET_IVLEN and SET_TAG after the key.
    ctx = new_enc(0, 0);
    std::string ik = rv(EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), nullptr));
    std::string si = rv(ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, 12, nullptr));
    std::string st = rv(ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, 16, nullptr));
    std::string in = rv(EVP_EncryptInit_ex(ctx, nullptr, nullptr, nullptr, nonce1.data()));
    std::printf("3 init key -> %s, SET_IVLEN 12 -> %s, SET_TAG 16 -> %s, init nonce -> %s; iv length %d, tag length %d\n",
                ik.c_str(), si.c_str(), st.c_str(), in.c_str(), EVP_CIPHER_CTX_get_iv_length(ctx),
                EVP_CIPHER_CTX_get_tag_length(ctx));
    std::printf("3 length, A, P, final -> %s\n", rv(enc_all(ctx, c)).c_str());
    g16 = rv(ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, 16, tag));
    g12 = rv(ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, 12, tag));
    std::printf("3 GET_TAG 16 -> %s; GET_TAG 12 -> %s\n", g16.c_str(), g12.c_str());
    EVP_CIPHER_CTX_free(ctx);
    bytes r12 = ref(nonce1, 12, 16, true);
    bytes ct12 = c;
    ct12.insert(ct12.end(), tag, tag + 12);
    std::printf("3 C == ccm.hpp(n = 12, t = 16): %s; C||T12 == ccm.hpp(n = 7, t = 12): %s\n",
                same(c, bytes(r12.begin(), r12.begin() + p_len)), same(ct12, ref(nonce1, 7, 12, true)));

    // 4. AAD before the total length, then with the length first.
    int len = 0;
    ctx = new_enc(12, 16);
    EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce1.data());
    std::printf("4 AAD as first update -> %s\n", rv(EVP_EncryptUpdate(ctx, nullptr, &len, a, 5)).c_str());
    EVP_CIPHER_CTX_free(ctx);
    ctx = new_enc(12, 16);
    EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce1.data());
    std::string l1 = rv(EVP_EncryptUpdate(ctx, nullptr, &len, nullptr, p_len));
    std::string l2 = rv(EVP_EncryptUpdate(ctx, nullptr, &len, a, 5));
    std::printf("4 length 29 -> %s, then AAD -> %s\n", l1.c_str(), l2.c_str());

    // 5. Payload in two updates after the length, then one update with no length.
    c.assign(p_len, 0);
    std::string u1 = rv(EVP_EncryptUpdate(ctx, c.data(), &len, p, 16));
    std::string u2 = rv(EVP_EncryptUpdate(ctx, c.data() + 16, &len, p + 16, 13));
    std::printf("5 split 16 + 13: first -> %s; second -> %s\n", u1.c_str(), u2.c_str());
    EVP_CIPHER_CTX_free(ctx);
    ctx = new_enc(12, 16);
    EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce1.data());
    std::string one = rv(EVP_EncryptUpdate(ctx, c.data(), &len, p, p_len));
    int out_len = len;
    std::string fin = rv(EVP_EncryptFinal_ex(ctx, c.data() + len, &len));
    c.resize(p_len + 16);
    std::string gt = rv(ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, 16, c.data() + p_len));
    std::printf("5 one update of 29, no length, no AAD -> %s (%d octets), final -> %s, GET_TAG 16 -> %s\n",
                one.c_str(), out_len, fin.c_str(), gt.c_str());
    std::printf("5 C||T == ccm.hpp(n = 12, t = 16, a = 0): %s\n", same(c, ref(nonce1, 12, 16, false)));
    EVP_CIPHER_CTX_free(ctx);

    // 6. Decryption of o1 = C || T (n = 12, t = 16).
    const std::uint8_t* c_in = o1.data();
    bytes t_ok(o1.begin() + p_len, o1.end());
    bytes out(p_len);
    ctx = new_dec(nullptr);
    std::printf("6a data before the tag -> %s\n",
                rv(EVP_DecryptUpdate(ctx, out.data(), &len, c_in, p_len)).c_str());
    EVP_CIPHER_CTX_free(ctx);

    ctx = new_dec(t_ok.data());
    std::string du = rv(EVP_DecryptUpdate(ctx, out.data(), &len, c_in, p_len));
    int dlen = len;
    std::printf("6b correct tag: update -> %s (%d octets), P == \"%s\": %s",
                du.c_str(), dlen, p_str.c_str(),
                std::memcmp(out.data(), p, p_len) == 0 ? "yes" : "no");
    std::string df = rv(EVP_DecryptFinal_ex(ctx, out.data() + dlen, &len));
    std::printf("; final -> %s (%d octets)\n", df.c_str(), len);

    bytes t_bad = t_ok;
    t_bad[0] ^= 0x01;
    EVP_CIPHER_CTX* bad = new_dec(t_bad.data());
    bytes junk(p_len, 0xaa);
    std::string bu = rv(EVP_DecryptUpdate(bad, junk.data(), &len, c_in, p_len));
    int zeros = static_cast<int>(std::count(junk.begin(), junk.end(), 0));
    std::printf("6c tag bit flipped: update -> %s; out[0..7] = %s, %d of 29 octets zero\n",
                bu.c_str(), aes::to_hex(junk.data(), 8).c_str(), zeros);
    EVP_CIPHER_CTX_free(bad);

    std::printf("6d second update on the ctx of 6b -> %s\n",
                rv(EVP_DecryptUpdate(ctx, out.data(), &len, c_in, p_len)).c_str());
    EVP_CIPHER_CTX_free(ctx);

    // 7. Payload of 0 and 1 octets: three ways to pass the data.
    const char* how[3] = {"in = C, inl = p", "in = NULL, inl = 0", "Final only"};
    for (int n_p : {0, 1})
        for (int m = 0; m < 3; ++m) {
            char mode = static_cast<char>('a' + m);
            std::printf("7%c p = %d, %s: correct tag %s; forged tag %s\n", mode, n_p, how[m],
                        empty_case(n_p, mode, false).c_str(), empty_case(n_p, mode, true).c_str());
        }

    // 8. AAD in two updates (2 + 3 octets), then decryption with the pieces changed.
    ctx = new_enc(12, 16);
    EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce1.data());
    EVP_EncryptUpdate(ctx, nullptr, &len, nullptr, p_len);
    std::string a1 = rv(EVP_EncryptUpdate(ctx, nullptr, &len, a, 2));
    std::string a2 = rv(EVP_EncryptUpdate(ctx, nullptr, &len, a + 2, 3));
    bytes s(p_len + 16);
    EVP_EncryptUpdate(ctx, s.data(), &len, p, p_len);
    EVP_EncryptFinal_ex(ctx, s.data() + len, &len);
    ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, 16, s.data() + p_len);
    EVP_CIPHER_CTX_free(ctx);
    std::printf("8 AAD in two updates (2 + 3 octets): first -> %s, second -> %s\n", a1.c_str(), a2.c_str());
    bytes r3(p_len + 16);
    ccm::encrypt(k, nonce1.data(), 12, a + 2, 3, p, p_len, r3.data(), 16);
    const char* eq5 = same(s, ref(nonce1, 12, 16, true));
    std::printf("8 C||T == ccm.hpp(A = 5 octets): %s; == ccm.hpp(A = last 3 octets 03002d): %s\n",
                eq5, same(s, r3));
    bytes pt;
    std::string v = dec_pieces(s, {bytes{0xff, 0xff}, bytes(a + 2, a + 5)}, pt);
    std::printf("8 decrypt, AAD split 2 + 3 with first piece ffff: update -> %s, P equal %s\n",
                v.c_str(), std::memcmp(pt.data(), p, p_len) == 0 ? "yes" : "no");
    std::printf("8 decrypt, AAD 5 octets in one update: update -> %s\n",
                dec_pieces(s, {bytes(a, a + 5)}, pt).c_str());

    std::printf("ccm.hpp comparisons: %d, equal: %d\n", n_cmp, n_eq);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra evp_ccm.cpp -o evp_ccm -lcrypto && ./evp_ccm
# -> 1 iv length: EVP_aes_128_ccm 12, fetched 12, ctx after init 7; ctx tag length 12
# -> 1 SET_IVLEN 6 -> 0 (invalid iv length), 7 -> 1, 13 -> 1, 14 -> 0 (invalid iv length)
# -> 1 SET_TAG NULL 2 -> 0 (invalid tag length), 4 -> 1, 5 -> 0 (invalid tag length), 16 -> 1, 18 -> 0 (invalid tag length)
# -> 1 encrypt without SET_TAG -> 1
# -> 1 GET_TAG 16 -> 0 (no error queued); GET_TAG 12 -> 1
# -> 2 default, nonces differ in octet 12: C equal yes, T equal yes
# -> 2 default C||T == ccm.hpp(n = 7, t = 12): yes
# -> 2 SET_IVLEN 12, SET_TAG 16, then key: C equal no, T equal no
# -> 2 C||T == ccm.hpp(n = 12, t = 16): nonce 1 yes, nonce 2 yes
# -> 3 init key -> 1, SET_IVLEN 12 -> 1, SET_TAG 16 -> 1, init nonce -> 1; iv length 12, tag length 16
# -> 3 length, A, P, final -> 1
# -> 3 GET_TAG 16 -> 0 (no error queued); GET_TAG 12 -> 1
# -> 3 C == ccm.hpp(n = 12, t = 16): no; C||T12 == ccm.hpp(n = 7, t = 12): yes
# -> 4 AAD as first update -> 0 (cipher operation failed)
# -> 4 length 29 -> 1, then AAD -> 1
# -> 5 split 16 + 13: first -> 0 (cipher operation failed); second -> 0 (cipher operation failed)
# -> 5 one update of 29, no length, no AAD -> 1 (29 octets), final -> 1, GET_TAG 16 -> 1
# -> 5 C||T == ccm.hpp(n = 12, t = 16, a = 0): yes
# -> 6a data before the tag -> 0 (cipher operation failed)
# -> 6b correct tag: update -> 1 (29 octets), P == "amount=100&to=bob&note=hello!": yes; final -> 1 (0 octets)
# -> 6c tag bit flipped: update -> 0 (cipher operation failed); out[0..7] = 0000000000000000, 29 of 29 octets zero
# -> 6d second update on the ctx of 6b -> 0 (cipher operation failed)
# -> 7a p = 0, in = C, inl = p: correct tag update 1, final 1; forged tag update 0, final 1
# -> 7b p = 0, in = NULL, inl = 0: correct tag update 1, final 1; forged tag update 1, final 1
# -> 7c p = 0, Final only: correct tag final 1; forged tag final 1
# -> 7a p = 1, in = C, inl = p: correct tag update 1, final 1; forged tag update 0, final 1
# -> 7b p = 1, in = NULL, inl = 0: correct tag update 1, final 1; forged tag update 1, final 1
# -> 7c p = 1, Final only: correct tag final 1; forged tag final 1
# -> 8 AAD in two updates (2 + 3 octets): first -> 1, second -> 1
# -> 8 C||T == ccm.hpp(A = 5 octets): no; == ccm.hpp(A = last 3 octets 03002d): yes
# -> 8 decrypt, AAD split 2 + 3 with first piece ffff: update -> 1, P equal yes
# -> 8 decrypt, AAD 5 octets in one update: update -> 0 (cipher operation failed)
# -> ccm.hpp comparisons: 8, equal: 6
```

</details>

Từng kiểm tra:

- **Kiểm 1.** Thuật toán báo IV dài 12 byte, vì `cipher_aes_ccm.c` khai `IMPLEMENT_aead_cipher(aes, ccm, CCM, AEAD_FLAGS, 128, 8, 96)` ([dòng 44-49](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_ccm.c#L44-L49)). Context vừa khởi tạo lại báo 7 byte. `SET_IVLEN` nhận 7 tới 13, và `SET_TAG` nhận số chẵn từ 4 tới 16 ([ciphercommon_ccm.c dòng 83-112](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_ccm.c#L83-L112)). Mã hóa mà không gọi `SET_TAG` thì tag dài 12 byte. `GET_TAG` với 16 trả 0 mà không ghi lỗi nào.
- **Kiểm 2.** Không gọi `SET_IVLEN`, `EVP_EncryptInit_ex` chỉ chép 7 byte đầu của buffer nonce 12 byte. Hai nonce khác nhau ở byte thứ 12 vì vậy cho cùng bản mã và cùng tag, tức hai message dùng chung keystream (mục 8.4). Output bằng `ccm.hpp` với $n = 7$ và $t = 12$.
- **Kiểm 3.** `SET_IVLEN 12` và `SET_TAG 16` gửi sau khóa đều trả 1, và context còn báo IV 12 byte, tag 16 byte. Bản mã vẫn tính với $n = 7$ và $t = 12$. Dấu hiệu duy nhất là `GET_TAG` với 16 trả 0.
- **Kiểm 4 và 5.** AAD gửi trước độ dài bị từ chối. Payload 29 byte chia làm hai lần update thì cả hai lần đều lỗi. Lần đầu lỗi vì $16 \ne 29$. Trước khi so, lần đầu đã ghi chỉ số counter 1 đè lên $Q$ ([ccm128.c dòng 327-337](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ccm128.c#L327-L337)), nên lần sau dựng lại được độ dài 1 và cũng lỗi. Một lần update 29 byte, không khai độ dài và không AAD, thì chạy được, vì provider tự lấy độ dài của dữ liệu.
- **Kiểm 6.** Với tag đúng, `EVP_DecryptUpdate` trả 1 và ra 29 byte, còn `EVP_DecryptFinal_ex` trả 1 và ra 0 byte. Với tag sai một bit, update trả 0 và buffer, đã điền `0xaa` trước đó, thành 29 byte 0. Update lần hai trên cùng context trả 0.
- **Kiểm 7.** Ba cách gọi cho payload rỗng và payload 1 byte. Chỉ cách (a), update với `in` khác `NULL`, từ chối tag giả. Cách (b) truyền `in = NULL`, cách (c) bỏ hẳn lệnh update, và cả hai trả 1 với tag giả. `EVP_DecryptFinal_ex` trả 1 ở mọi ca, kể cả ngay sau một update trả 0.
- **Kiểm 8.** AAD 5 byte gửi thành hai lần update, 2 rồi 3 byte, thì cả hai lần trả 1. $C \,\|\, T$ khác `ccm.hpp` với $A$ đủ 5 byte, và bằng `ccm.hpp` với $A$ chỉ gồm 3 byte cuối, `03002d`. Bên nhận chia AAD giống vậy thì nhận message cả khi 2 byte đầu bị đổi thành `ffff`. Bên nhận gửi cả 5 byte trong một lần thì từ chối.

Mọi lệnh update bị từ chối ở kiểm 4 tới 6 và kiểm 8 chỉ hiện một lý do, `cipher operation failed`. Chỉ lỗi tham số ở kiểm 1 có lý do riêng, còn `GET_TAG` sai độ dài thì không ghi lỗi nào. Hàng lỗi của OpenSSL vì vậy không cho biết lệnh update vi phạm quy tắc nào.

> Với CCM trong OpenSSL, kết quả kiểm tag là giá trị trả về của lệnh `EVP_DecryptUpdate` mang dữ liệu, gọi với `in` khác `NULL`, kể cả khi payload rỗng. `EVP_DecryptFinal_ex` trả về 1 cả khi tag sai. Code kiểm tag theo kiểu GCM ([aes-gcm.md](../aes-gcm/aes-gcm.md) mục 7.2), tức chỉ xem kết quả của `EVP_DecryptFinal_ex`, sẽ nhận mọi tag giả.

## 7. Kiểm với vector chuẩn

### 7.1. Bộ vector

Có ba nguồn vector chính thức cho CCM, mỗi nguồn kiểm được một phần khác nhau:

<div align="center">

| Bộ | Số ca | Nội dung | Kiểm được gì |
|:---|---:|:---|:---|
| SP 800-38C phụ lục C | 4 | $B$, $\mathit{Ctr}_i$, $S_i$, $T$, $C$; ví dụ 4 có $a = 65536$ | Định dạng, kể cả dạng 6 byte của $a$ |
| RFC 3610 mục 8 | 24 | Mọi giá trị của chuỗi CBC-MAC và CTR; $n = 13$, $t$ là 8 hay 10 | Từng bước bên trong |
| CAVP: VADT, VNT, VPT, VTT | 2160 | Bản mã của phép mã hóa | Phép mã hóa |
| CAVP: DVPT | 720 | 240 bản mã hợp lệ và 480 bản mã bị sửa | Phép giải mã và kiểm tag |

</div>

Bộ CAVP được NIST sinh năm 2011, cho cả ba độ dài khóa. Tên file là tên viết tắt của năm phép kiểm trong tài liệu [CCMVS](https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/mac/CCMVS.pdf#page=5): Variable Associated Data Test (VADT), Variable Payload Test (VPT), Variable Nonce Test (VNT), Variable Tag Test (VTT) và Decryption-Verification Process Test (DVPT). Mỗi loại có một file cho mỗi độ dài khóa, tổng 15 file. Mỗi file của phép mã hóa đổi một độ dài và giữ cố định ba độ dài còn lại. VADT đổi $a$ từ 0 tới 32 byte, VPT đổi $p$ từ 0 tới 24 byte, VNT đổi $n$ từ 7 tới 13, VTT đổi $t$ từ 4 tới 16. DVPT lấy mọi tổ hợp của $a \in \{0, 32\}$, $p \in \{0, 24\}$, $n \in \{7, 13\}$ và $t \in \{4, 16\}$, mỗi tổ hợp 15 ca. CCMVS [mục 6.2-6.6](https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/mac/CCMVS.pdf#page=7) giải thích cách NIST dùng các bộ này để kiểm một bản cài.

Chương trình dưới đây chạy cả 15 file CAVP qua `ccm.hpp` và qua OpenSSL. Sau đó nó so hai bản cài trên 3025 ca ngẫu nhiên vượt ngoài khoảng của CAVP, trong đó có 20 ca với $a$ quanh ngưỡng 65280:

<details>
<summary>Code</summary>

```cpp
// Checks ccm.hpp and OpenSSL against the NIST CAVP CCM vectors (15 .rsp
// files), then against each other on random inputs beyond the CAVP ranges.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra cavp.cpp -o cavp -lcrypto && ./cavp
#include "code/ccm.hpp"

#include <openssl/evp.h>

#include <cstdio>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <vector>

using bytes = std::vector<std::uint8_t>;

// One CAVP case: lengths come from the file and section headers.
struct vec {
    std::string file;
    int line = 0;  // line of "Count ="
    std::map<std::string, long> len;  // Alen Plen Nlen Tlen
    bytes key, nonce, a, p, c;
    bool has_p = false, has_result = false, pass = false;
};

// OpenSSL reads no data when the pointer is NULL, even for 0 octets.
static std::uint8_t dummy[1];
static std::uint8_t* ptr(bytes& x) { return x.empty() ? dummy : x.data(); }
static const std::uint8_t* ptr(const bytes& x) { return x.empty() ? dummy : x.data(); }

static const EVP_CIPHER* cipher_for(std::size_t key_len) {
    if (key_len == 16)
        return EVP_aes_128_ccm();
    if (key_len == 24)
        return EVP_aes_192_ccm();
    return EVP_aes_256_ccm();
}

// Returns C = ciphertext || tag, or empty on an OpenSSL error.
static bytes ossl_encrypt(const bytes& key, const bytes& nonce, const bytes& a, const bytes& p,
                          std::size_t t) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    bytes c(p.size() + t);
    int len = 0;
    const int n = static_cast<int>(nonce.size());
    bool ok = EVP_EncryptInit_ex(ctx, cipher_for(key.size()), nullptr, nullptr, nullptr) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, n, nullptr) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, static_cast<int>(t), nullptr) == 1 &&
              EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce.data()) == 1 &&
              EVP_EncryptUpdate(ctx, nullptr, &len, nullptr, static_cast<int>(p.size())) == 1 &&
              (a.empty() ||
               EVP_EncryptUpdate(ctx, nullptr, &len, a.data(), static_cast<int>(a.size())) == 1) &&
              EVP_EncryptUpdate(ctx, ptr(c), &len, ptr(p), static_cast<int>(p.size())) == 1 &&
              EVP_EncryptFinal_ex(ctx, ptr(c), &len) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, static_cast<int>(t),
                                  c.data() + p.size()) == 1;
    EVP_CIPHER_CTX_free(ctx);
    if (!ok)
        c.clear();
    return c;
}

// The return value of the data update is the verdict.
static bool ossl_decrypt(const bytes& key, const bytes& nonce, const bytes& a, const bytes& c,
                         std::size_t t, bytes& p) {
    if (c.size() < t)
        return false;
    const std::size_t p_len = c.size() - t;
    p.assign(p_len, 0);
    std::uint8_t tag[16];
    std::copy(c.begin() + p_len, c.end(), tag);
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    int len = 0;
    const int n = static_cast<int>(nonce.size());
    bool ok = EVP_DecryptInit_ex(ctx, cipher_for(key.size()), nullptr, nullptr, nullptr) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, n, nullptr) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, static_cast<int>(t), tag) == 1 &&
              EVP_DecryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce.data()) == 1 &&
              EVP_DecryptUpdate(ctx, nullptr, &len, nullptr, static_cast<int>(p_len)) == 1 &&
              (a.empty() ||
               EVP_DecryptUpdate(ctx, nullptr, &len, a.data(), static_cast<int>(a.size())) == 1) &&
              EVP_DecryptUpdate(ctx, ptr(p), &len, ptr(c), static_cast<int>(p_len)) == 1;
    EVP_CIPHER_CTX_free(ctx);
    return ok;
}

static bytes ccm_encrypt(const bytes& key, const bytes& nonce, const bytes& a, const bytes& p,
                         std::size_t t) {
    aes k(key.data(), key.size());
    bytes c(p.size() + t);
    ccm::encrypt(k, nonce.data(), nonce.size(), a.data(), a.size(), p.data(), p.size(), c.data(),
                 t);
    return c;
}

static bool ccm_decrypt(const bytes& key, const bytes& nonce, const bytes& a, const bytes& c,
                        std::size_t t, bytes& p) {
    aes k(key.data(), key.size());
    p.assign(c.size() >= t ? c.size() - t : 0, 0);
    return ccm::decrypt(k, nonce.data(), nonce.size(), a.data(), a.size(), c.data(), c.size(), t,
                        ptr(p));
}

// "Alen = 0" -> len["Alen"] = 0. Returns false for other names.
static bool parse_len(const std::string& s, std::map<std::string, long>& len) {
    const auto eq = s.find(" = ");
    if (eq == std::string::npos)
        return false;
    std::string name = s.substr(0, eq);
    name.erase(0, name.find_first_not_of(' '));
    if (name != "Alen" && name != "Plen" && name != "Nlen" && name != "Tlen")
        return false;
    len[name] = std::stol(s.substr(eq + 3));
    return true;
}

// Key and Nonce stay in force until the next Key or Nonce line, which may
// sit before the first case of a section or inside each case.
static std::vector<vec> parse(const std::string& file) {
    std::ifstream in(file);
    std::vector<vec> out;
    std::map<std::string, long> len;
    bytes key, nonce;
    vec cur;
    bool open = false;
    auto flush = [&] {
        if (open) {
            cur.key = key;
            cur.nonce = nonce;
            cur.len = len;
            out.push_back(cur);
        }
        open = false;
    };
    std::string s;
    int line = 0;
    while (std::getline(in, s)) {
        ++line;
        if (!s.empty() && s.back() == '\r')
            s.pop_back();
        if (s.empty() || s[0] == '#')
            continue;
        if (s[0] == '[') {
            flush();
            std::string body = s.substr(1, s.size() - 2);
            std::size_t pos = 0;
            while (pos != std::string::npos) {
                const auto comma = body.find(',', pos);
                parse_len(body.substr(pos, comma - pos), len);
                pos = comma == std::string::npos ? comma : comma + 1;
            }
            continue;
        }
        if (parse_len(s, len))
            continue;
        const auto eq = s.find(" = ");
        const std::string name = s.substr(0, eq), value = s.substr(eq + 3);
        if (name == "Count") {
            flush();
            cur = vec{};
            cur.file = file;
            cur.line = line;
            open = true;
        } else if (name == "Key") {
            flush();
            key = aes::from_hex(value);
        } else if (name == "Nonce") {
            nonce = aes::from_hex(value);
        } else if (name == "Adata") {
            cur.a = aes::from_hex(value);
        } else if (name == "Payload") {
            cur.p = aes::from_hex(value);
            cur.has_p = true;
        } else if (name == "CT") {
            cur.c = aes::from_hex(value);
        } else if (name == "Result") {
            cur.has_result = true;
            cur.pass = value.rfind("Pass", 0) == 0;
        }
    }
    flush();
    // An empty Adata or Payload is written as "00".
    for (vec& v : out) {
        if (v.len["Alen"] == 0)
            v.a.clear();
        if (v.len["Plen"] == 0)
            v.p.clear();
    }
    return out;
}

static bool lengths_ok(vec& v) {
    const auto alen = static_cast<std::size_t>(v.len["Alen"]);
    const auto plen = static_cast<std::size_t>(v.len["Plen"]);
    return v.a.size() == alen && v.nonce.size() == static_cast<std::size_t>(v.len["Nlen"]) &&
           (!v.has_p || v.p.size() == plen) &&
           v.c.size() == plen + static_cast<std::size_t>(v.len["Tlen"]);
}

int main() {
    const char* types[] = {"VADT", "VNT", "VPT", "VTT", "DVPT"};
    const char* varied[] = {"Alen", "Nlen", "Plen", "Tlen", ""};
    int files = 0, total = 0, len_good = 0;
    for (int ti = 0; ti < 5; ++ti) {
        const std::string type = types[ti];
        int cases = 0, ccm_ok = 0, ossl_ok = 0, pass = 0, fail = 0, pass_p0 = 0;
        int ccm_pay = 0, ossl_pay = 0;
        long lo = 1 << 30, hi = -1;
        std::string first_bad;
        for (int bits : {128, 192, 256}) {
            const std::string file = type + std::to_string(bits) + ".rsp";
            std::vector<vec> vs = parse(file);
            ++files;
            for (vec& v : vs) {
                ++cases;
                len_good += lengths_ok(v);
                const std::size_t t = static_cast<std::size_t>(v.len["Tlen"]);
                bool good_ccm, good_ossl;
                if (type != "DVPT") {
                    lo = std::min(lo, v.len[varied[ti]]);
                    hi = std::max(hi, v.len[varied[ti]]);
                    good_ccm = ccm_encrypt(v.key, v.nonce, v.a, v.p, t) == v.c;
                    good_ossl = ossl_encrypt(v.key, v.nonce, v.a, v.p, t) == v.c;
                } else {
                    if (v.pass)
                        ++pass;
                    else
                        ++fail;
                    pass_p0 += v.pass && v.len["Plen"] == 0;
                    bytes p1, p2;
                    const bool r1 = ccm_decrypt(v.key, v.nonce, v.a, v.c, t, p1);
                    const bool r2 = ossl_decrypt(v.key, v.nonce, v.a, v.c, t, p2);
                    ccm_pay += v.pass && r1 && p1 == v.p;
                    ossl_pay += v.pass && r2 && p2 == v.p;
                    good_ccm = r1 == v.pass && (!v.pass || p1 == v.p);
                    good_ossl = r2 == v.pass && (!v.pass || p2 == v.p);
                }
                ccm_ok += good_ccm;
                ossl_ok += good_ossl;
                if ((!good_ccm || !good_ossl) && first_bad.empty())
                    first_bad = v.file + " line " + std::to_string(v.line);
            }
        }
        total += cases;
        if (type != "DVPT")
            std::printf("%-4s %4d cases (%s %ld..%ld): ccm::encrypt = CT %d, OpenSSL = CT %d\n",
                        type.c_str(), cases, varied[ti], lo, hi, ccm_ok, ossl_ok);
        else {
            std::printf("DVPT %4d cases: %d Pass (%d with Plen = 0), %d Fail\n", cases, pass,
                        pass_p0, fail);
            std::printf("DVPT verdict = Result: ccm::decrypt %d, OpenSSL %d\n", ccm_ok, ossl_ok);
            std::printf("DVPT Pass payload = Payload: ccm::decrypt %d, OpenSSL %d\n", ccm_pay,
                        ossl_pay);
        }
        if (!first_bad.empty())
            std::printf("     first mismatch: %s\n", first_bad.c_str());
    }
    std::printf("%d files, %d cases, lengths match the headers in %d\n", files, total, len_good);

    // Random differential test, mostly beyond the CAVP ranges.
    std::mt19937_64 rng(38);
    auto pick = [&](long lo, long hi) {
        return std::uniform_int_distribution<long>(lo, hi)(rng);
    };
    auto rand_bytes = [&](std::size_t n) {
        bytes x(n);
        for (auto& b : x)
            b = static_cast<std::uint8_t>(rng());
        return x;
    };
    std::vector<std::pair<std::size_t, std::size_t>> shapes;  // (a, p)
    for (int i = 0; i < 3000; ++i) {
        const std::size_t a = pick(0, 9) == 0 ? pick(65, 600) : pick(0, 64);
        const std::size_t p = pick(0, 9) == 0 ? pick(81, 600) : pick(0, 80);
        shapes.push_back({a, p});
    }
    for (long a : {65279, 65280, 65281, 70000})
        for (int i = 0; i < 5; ++i)
            shapes.push_back({static_cast<std::size_t>(a), static_cast<std::size_t>(pick(0, 32))});
    for (int i = 0; i < 5; ++i)
        shapes.push_back({static_cast<std::size_t>(pick(0, 32)),
                          static_cast<std::size_t>(pick(4090, 4100))});

    int cases = 0, enc_eq = 0, ossl_dec = 0, ccm_dec = 0, enc2 = 0, enc6 = 0, beyond = 0;
    std::size_t a_max = 0, p_max = 0;
    for (auto [a_len, p_len] : shapes) {
        const std::size_t key_len = 16 + 8 * pick(0, 2);
        const std::size_t n = pick(7, 13), t = 2 * pick(2, 8);
        const bytes key = rand_bytes(key_len), nonce = rand_bytes(n);
        const bytes a = rand_bytes(a_len), p = rand_bytes(p_len);
        ++cases;
        enc2 += a_len > 0 && a_len < 0xff00;
        enc6 += a_len >= 0xff00;
        beyond += a_len > 32 || p_len > 32;
        a_max = std::max(a_max, a_len);
        p_max = std::max(p_max, p_len);
        const bytes c1 = ccm_encrypt(key, nonce, a, p, t);
        const bytes c2 = ossl_encrypt(key, nonce, a, p, t);
        enc_eq += c1 == c2;
        bytes p1, p2;
        ossl_dec += ossl_decrypt(key, nonce, a, c1, t, p1) && p1 == p;
        ccm_dec += ccm_decrypt(key, nonce, a, c2, t, p2) && p2 == p;
    }
    const bytes e1 = ccm::a_encoding(65279), e2 = ccm::a_encoding(65280);
    std::printf("a_encoding(65279) = %s, a_encoding(65280) = %s\n",
                aes::to_hex(e1.data(), e1.size()).c_str(),
                aes::to_hex(e2.data(), e2.size()).c_str());
    std::printf("random: %d cases, a <= %zu, p <= %zu, %d with a > 32 or p > 32\n", cases, a_max,
                p_max, beyond);
    std::printf("random: [a] in 2 octets %d, in 6 octets %d, a = 0 %d\n", enc2, enc6,
                cases - enc2 - enc6);
    std::printf("random: ccm::encrypt = OpenSSL encrypt %d of %d\n", enc_eq, cases);
    std::printf("random: OpenSSL decrypts ccm::encrypt output %d of %d\n", ossl_dec, cases);
    std::printf("random: ccm::decrypt of OpenSSL output %d of %d\n", ccm_dec, cases);
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/mac/ccmtestvectors.zip
unzip -q ccmtestvectors.zip
g++ -std=c++17 -O2 -Wall -Wextra cavp.cpp -o cavp -lcrypto && ./cavp
# -> VADT  990 cases (Alen 0..32): ccm::encrypt = CT 990, OpenSSL = CT 990
# -> VNT   210 cases (Nlen 7..13): ccm::encrypt = CT 210, OpenSSL = CT 210
# -> VPT   750 cases (Plen 0..24): ccm::encrypt = CT 750, OpenSSL = CT 750
# -> VTT   210 cases (Tlen 4..16): ccm::encrypt = CT 210, OpenSSL = CT 210
# -> DVPT  720 cases: 240 Pass (120 with Plen = 0), 480 Fail
# -> DVPT verdict = Result: ccm::decrypt 720, OpenSSL 720
# -> DVPT Pass payload = Payload: ccm::decrypt 240, OpenSSL 240
# -> 15 files, 2880 cases, lengths match the headers in 2880
# -> a_encoding(65279) = feff, a_encoding(65280) = fffe0000ff00
# -> random: 3025 cases, a <= 70000, p <= 4100, 2516 with a > 32 or p > 32
# -> random: [a] in 2 octets 2967, in 6 octets 15, a = 0 43
# -> random: ccm::encrypt = OpenSSL encrypt 3025 of 3025
# -> random: OpenSSL decrypts ccm::encrypt output 3025 of 3025
# -> random: ccm::decrypt of OpenSSL output 3025 of 3025
```

</details>

Output cho thấy:

- **Mã hóa.** 2160 ca, gồm 990 ca VADT ($33 \times 10 \times 3$), 750 ca VPT, 210 ca VNT và 210 ca VTT. Cả hai bản cài cho đúng bản mã ở mọi ca.
- **Giải mã.** DVPT có 240 ca hợp lệ, trong đó 120 ca có payload rỗng, và 480 ca bị sửa. Cả hai bản cài trả đúng kết quả ở 720/720 ca, và đúng payload ở 240/240 ca hợp lệ.
- **Ngẫu nhiên.** 2516 trong 3025 ca có $a$ hay $p$ dài hơn 32 byte, ngoài khoảng của CAVP. 20 ca quanh ngưỡng có $a$ là 65279, 65280, 65281 hay 70000, mỗi giá trị 5 ca. 5 ca $a = 65279$ vẫn dùng dạng 2 byte, nên chỉ 15 ca dùng dạng 6 byte của $a$. Hai bản cài cho cùng bản mã ở cả 3025 ca, và mỗi bản giải mã đúng bản mã của bản kia.

Với payload rỗng, chương trình truyền cho OpenSSL một con trỏ khác `NULL`. Truyền `NULL`, như kết quả `data()` của một `std::vector` rỗng, thì OpenSSL bỏ qua bước kiểm tag, như kiểm 7 ở mục 6.2.

### 7.2. Lỗi cài đặt

Một bộ vector chỉ bắt được lỗi làm đổi kết quả trên các ca nó có. Chương trình dưới đây chép logic của `ccm.hpp` và cài chín lỗi, mỗi lỗi làm sai một chi tiết ở mục 3 tới 6. Nó bật từng lỗi một, rồi chạy qua sáu tập ca: SP 800-38C, RFC 3610, các file mã hóa của CAVP, DVPT, và hai tập ngẫu nhiên so với OpenSSL, 300 ca mã hóa và 300 ca giải mã. Mỗi ô `x/y` của bảng Output đếm số ca, trong $y$ ca của tập đó, có bản mã, kết quả kiểm hay payload khác giá trị đúng. Đó là số ca bắt được lỗi, nên ô `0/y` nghĩa là tập đó không bắt được lỗi. Hàng `0` không bật lỗi nào, để kiểm bộ đọc vector:

<details>
<summary>Code</summary>

```cpp
// Nine realistic CCM bugs against six test sets. The CCM code of ccm.hpp is
// copied below with a switch per bug; each variant runs every case of SP
// 800-38C Appendix C, RFC 3610 section 8, the CAVP generation files (VADT,
// VNT, VPT, VTT), the CAVP DVPT files and random cases checked against
// OpenSSL. A cell counts the cases that detect the bug: the ciphertext, or
// the verdict or payload, differs from the expected one. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra mutants.cpp -o mutants -lcrypto && ./mutants

#include "code/ccm.hpp"

#include <openssl/evp.h>

#include <cstdio>
#include <fstream>
#include <random>
#include <sstream>
#include <string>

using bytes = std::vector<std::uint8_t>;
using block = aes::block;

static int bug = 0;  // 0 = no bug, 1..9 = the bug switched on

// ---- ccm.hpp with the bugs ------------------------------------------------

// Bug 1: no Adata bit. Bug 2: t field (t/2) << 3, unmasked. Bug 5: Q little-endian.
static block b0(const std::uint8_t* nonce, std::size_t n, std::uint64_t a, std::uint64_t p,
                std::size_t t) {
    const std::size_t q = 15 - n;
    block b{};
    const int adata = (a > 0 && bug != 1) ? 0x40 : 0;
    const int t_bits = bug == 2 ? int(t / 2) << 3 : int((t - 2) / 2) << 3;
    b[0] = static_cast<std::uint8_t>(adata | t_bits | int(q - 1));
    std::copy(nonce, nonce + n, b.begin() + 1);
    for (std::size_t i = 0; i < q; ++i) {
        if (bug == 5)
            b[16 - q + i] = static_cast<std::uint8_t>(p >> (8 * i));
        else
            b[15 - i] = static_cast<std::uint8_t>(p >> (8 * i));
    }
    return b;
}

// Bug 3: always [a]_16.
static bytes a_encoding(std::uint64_t a) {
    if (bug == 3)
        return {static_cast<std::uint8_t>(a >> 8), static_cast<std::uint8_t>(a)};
    return ccm::a_encoding(a);
}

// Bug 4: [a] || A || P padded once, no zeros between A and P.
static std::vector<block> format(const std::uint8_t* nonce, std::size_t n, const std::uint8_t* a,
                                 std::size_t a_len, const std::uint8_t* p, std::size_t p_len,
                                 std::size_t t) {
    std::vector<block> b{b0(nonce, n, a_len, p_len, t)};
    bytes x;
    if (a_len > 0) {
        x = a_encoding(a_len);
        x.insert(x.end(), a, a + a_len);
    }
    if (bug == 4) {
        x.insert(x.end(), p, p + p_len);
        ccm::append_padded(b, x);
        return b;
    }
    ccm::append_padded(b, x);
    ccm::append_padded(b, bytes(p, p + p_len));
    return b;
}

// Bug 9: the flags octet of B0 instead of [q-1]_3.
static block counter(const std::uint8_t* nonce, std::size_t n, std::uint64_t i,
                     std::uint8_t b0_flags) {
    const std::size_t q = 15 - n;
    block c{};
    c[0] = bug == 9 ? b0_flags : static_cast<std::uint8_t>(q - 1);
    std::copy(nonce, nonce + n, c.begin() + 1);
    for (std::size_t j = 0; j < q; ++j)
        c[15 - j] = static_cast<std::uint8_t>(i >> (8 * j));
    return c;
}

// Bug 6: payload keystream from Ctr_0.
static void ctr_crypt(const aes& k, const std::uint8_t* nonce, std::size_t n, std::uint8_t flags,
                      const std::uint8_t* in, std::uint8_t* out, std::size_t len) {
    ctr::xor_stream(k, counter(nonce, n, bug == 6 ? 0 : 1, flags), in, out, len);
}

// Bug 7: T not masked with S0.
static void encrypt(const aes& k, const std::uint8_t* nonce, std::size_t n, const std::uint8_t* a,
                    std::size_t a_len, const std::uint8_t* p, std::size_t p_len,
                    std::uint8_t* out, std::size_t t) {
    const std::vector<block> b = format(nonce, n, a, a_len, p, p_len, t);
    const block y = ccm::cbc_mac(k, b);
    ctr_crypt(k, nonce, n, b[0][0], p, out, p_len);
    const block s0 = k.encrypt(counter(nonce, n, 0, b[0][0]));
    for (std::size_t i = 0; i < t; ++i)
        out[p_len + i] = bug == 7 ? y[i] : y[i] ^ s0[i];
}

// Bug 8: section 6.2 step 1 read literally, INVALID when c_len <= t.
static bool decrypt(const aes& k, const std::uint8_t* nonce, std::size_t n, const std::uint8_t* a,
                    std::size_t a_len, const std::uint8_t* c, std::size_t c_len, std::size_t t,
                    std::uint8_t* p) {
    const bool too_short = bug == 8 ? c_len <= t : c_len < t;
    if (!ccm::params_ok(n, t) || too_short || !ccm::p_fits(n, c_len - t))
        return false;
    const std::size_t p_len = c_len - t;
    const std::uint8_t flags = b0(nonce, n, a_len, p_len, t)[0];
    bytes plain(p_len);
    ctr_crypt(k, nonce, n, flags, c, plain.data(), p_len);
    const block s0 = k.encrypt(counter(nonce, n, 0, flags));
    std::uint8_t tag[16];
    for (std::size_t i = 0; i < t; ++i)
        tag[i] = bug == 7 ? c[p_len + i] : c[p_len + i] ^ s0[i];
    const block y = ccm::cbc_mac(k, format(nonce, n, a, a_len, plain.data(), p_len, t));
    if (!gcm::tags_equal(tag, y.data(), t))
        return false;
    std::copy(plain.begin(), plain.end(), p);
    return true;
}

// ---- test cases ------------------------------------------------------------

struct test_case {
    bytes key, nonce, a, p, c;  // c = C || T
    std::size_t t = 0;
    bool dec = false;   // decryption-verification case
    bool pass = true;   // expected verdict of a decryption case
};

struct test_set {
    const char* name;
    std::vector<test_case> cases;
};

static std::vector<std::string> read_lines(const std::string& file) {
    std::ifstream in(file);
    if (!in)
        throw std::runtime_error("cannot open " + file);
    std::vector<std::string> lines;
    std::string s;
    while (std::getline(in, s)) {
        if (!s.empty() && s.back() == '\r')
            s.pop_back();
        lines.push_back(s);
    }
    return lines;
}

static std::vector<std::string> words(const std::string& s) {
    std::istringstream in(s);
    std::vector<std::string> w;
    std::string x;
    while (in >> x)
        w.push_back(x);
    return w;
}

static bool is_hex(const std::string& s) {
    return !s.empty() && s.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
}

static std::string drop_ff(const std::string& s) {
    return s.size() && s[0] == '\f' ? s.substr(1) : s;
}

// One field of an SP 800-38C example: hex groups after the label, then on the
// following lines, until `need` octets or a "..." line. Blank lines and the
// centred page numbers between two pages are skipped.
static bytes sp_field(const std::vector<std::string>& lines, std::size_t& i,
                      const std::string& label, std::size_t need) {
    while (drop_ff(lines[i]).compare(0, label.size(), label) != 0)
        ++i;
    bytes out;
    std::string s = drop_ff(lines[i]).substr(label.size());
    for (std::size_t j = i;;) {
        std::vector<std::string> w = words(s);
        const bool page_no = w.size() == 1 && s.find_first_not_of(' ') > 30;
        if (!w.empty() && !page_no) {
            if (w[0] == "...")
                return out;
            if (!is_hex(w[0]))
                throw std::runtime_error("sp800-38c: short field " + label);
            for (const std::string& x : w) {
                if (!is_hex(x))
                    break;  // the garbled margin note
                bytes v = aes::from_hex(x);
                out.insert(out.end(), v.begin(), v.end());
            }
        }
        if (out.size() >= need)
            return out;
        s = drop_ff(lines[++j]);
    }
}

static test_set sp800_38c(std::string& note) {
    const std::vector<std::string> lines = read_lines("nistspecialpublication800-38c.txt");
    test_set set{"SP800-38C", {}};
    const std::string intro = "In the following example, ";
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].compare(0, intro.size(), intro) != 0)
            continue;
        int klen, tlen, nlen, alen, plen;
        if (std::sscanf(lines[i].c_str(),
                        "In the following example, Klen = %d, Tlen = %d, Nlen = %d, "
                        "Alen = %d, and Plen = %d",
                        &klen, &tlen, &nlen, &alen, &plen) != 5)
            throw std::runtime_error("sp800-38c: lengths");
        test_case c;
        c.t = tlen / 8;
        std::size_t j = i;
        c.key = sp_field(lines, j, "K:", klen / 8);
        c.nonce = sp_field(lines, j, "N:", nlen / 8);
        c.a = sp_field(lines, j, "A:", alen / 8);
        const std::size_t printed = c.a.size();
        for (std::size_t x = 0; c.a.size() < std::size_t(alen / 8); ++x)
            c.a.push_back(c.a[x % printed]);
        c.p = sp_field(lines, j, "P:", plen / 8);
        c.c = sp_field(lines, j, "C:", (plen + tlen) / 8);
        note += " " + std::to_string(j + 1);
        if (printed != c.a.size())
            note += " (A: " + std::to_string(printed) + " printed octets repeated to " +
                    std::to_string(c.a.size()) + ")";
        set.cases.push_back(c);
    }
    return set;
}

// Hex octets on the lines after line i, up to `need` octets; lines that are
// not all two-digit hex (page footer and header) are skipped.
static bytes rfc_octets(const std::vector<std::string>& lines, std::size_t i, std::size_t need) {
    bytes out;
    while (out.size() < need) {
        std::vector<std::string> w = words(lines[++i]);
        bool all = !w.empty();
        for (const std::string& x : w)
            all = all && x.size() == 2 && is_hex(x);
        for (std::size_t k = 0; all && k < w.size(); ++k)
            out.push_back(aes::from_hex(w[k])[0]);
    }
    return out;
}

static std::string after(const std::string& s, const std::string& label) {
    return s.substr(s.find(label) + label.size());
}

static test_set rfc3610() {
    const std::vector<std::string> lines = read_lines("rfc3610.txt");
    test_set set{"RFC3610", {}};
    test_case c;
    bytes in;
    std::size_t hdr = 0;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::string& s = lines[i];
        unsigned len = 0, h = 0;
        if (s.find("AES Key =") != std::string::npos)
            c.key = aes::from_hex(after(s, "AES Key ="));
        else if (s.find("Nonce =") != std::string::npos)
            c.nonce = aes::from_hex(after(s, "Nonce ="));
        else if (std::sscanf(s.c_str(),
                             " Total packet length = %u. [Input with %u cleartext header octets]",
                             &len, &h) == 2) {
            in = rfc_octets(lines, i, len);
            hdr = h;
        } else if (s.find("[Authenticated and Encrypted Output]") != std::string::npos &&
                   std::sscanf(s.c_str(), " Total packet length = %u.", &len) == 1) {
            const bytes out = rfc_octets(lines, i, len);
            c.a.assign(in.begin(), in.begin() + hdr);
            c.p.assign(in.begin() + hdr, in.end());
            c.c.assign(out.begin() + hdr, out.end());
            c.t = out.size() - in.size();
            set.cases.push_back(c);
        }
    }
    return set;
}

// CAVP .rsp: lengths in the file header or in [..] sections, Key and Nonce
// carried until replaced, one case per Count. A case ends at the next Count,
// section or Key line.
static void cavp_file(const std::string& file, bool dec, test_set& set) {
    std::size_t alen = 0, plen = 0, tlen = 0;
    bytes key, nonce;
    test_case c;
    bool open = false;
    auto flush = [&] {
        if (open) {
            c.key = key;
            c.nonce = nonce;
            c.t = tlen;
            c.a.resize(alen);
            c.p.resize(c.pass ? plen : 0);
            c.dec = dec;
            set.cases.push_back(c);
        }
        open = false;
        c = test_case{};
    };
    for (std::string s : read_lines(file)) {
        if (!s.empty() && s[0] == '[') {
            flush();
            s = s.substr(1, s.find(']') - 1);
        }
        std::istringstream fields(s);
        std::string item;
        while (std::getline(fields, item, ',')) {
            std::vector<std::string> w = words(item);
            if (w.size() != 3 || w[1] != "=")
                continue;
            const std::string& k = w[0];
            const std::string& v = w[2];
            if (k == "Alen") alen = std::stoul(v);
            else if (k == "Plen") plen = std::stoul(v);
            else if (k == "Tlen") tlen = std::stoul(v);
            else if (k == "Key") { flush(); key = aes::from_hex(v); }
            else if (k == "Nonce") nonce = aes::from_hex(v);
            else if (k == "Count") { flush(); open = true; }
            else if (k == "Adata") c.a = aes::from_hex(v);
            else if (k == "Payload") c.p = aes::from_hex(v);
            else if (k == "CT") c.c = aes::from_hex(v);
            else if (k == "Result") c.pass = v == "Pass";
        }
    }
    flush();
}

// ---- OpenSSL ---------------------------------------------------------------

static const EVP_CIPHER* cipher(std::size_t key_len) {
    if (key_len == 16)
        return EVP_aes_128_ccm();
    return key_len == 24 ? EVP_aes_192_ccm() : EVP_aes_256_ccm();
}

static EVP_CIPHER_CTX* ossl_init(const test_case& c, bool enc, std::uint8_t* tag) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    int len, ok = EVP_CipherInit_ex(ctx, cipher(c.key.size()), nullptr, nullptr, nullptr, enc);
    ok &= EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, int(c.nonce.size()), nullptr);
    ok &= EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, int(c.t), tag);
    ok &= EVP_CipherInit_ex(ctx, nullptr, nullptr, c.key.data(), c.nonce.data(), enc);
    const std::size_t p_len = enc ? c.p.size() : c.c.size() - c.t;
    ok &= EVP_CipherUpdate(ctx, nullptr, &len, nullptr, int(p_len));
    if (!c.a.empty())
        ok &= EVP_CipherUpdate(ctx, nullptr, &len, c.a.data(), int(c.a.size()));
    if (!ok)
        throw std::runtime_error("openssl setup");
    return ctx;
}

// Fills c.c = C || T.
static void ossl_encrypt(test_case& c) {
    EVP_CIPHER_CTX* ctx = ossl_init(c, true, nullptr);
    bytes in = c.p, out(c.p.size() + c.t + 1);
    in.push_back(0);
    int len, ok = EVP_EncryptUpdate(ctx, out.data(), &len, in.data(), int(c.p.size()));
    ok &= EVP_EncryptFinal_ex(ctx, out.data() + c.p.size(), &len);
    ok &= EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, int(c.t), out.data() + c.p.size());
    if (!ok)
        throw std::runtime_error("openssl encrypt");
    out.pop_back();
    c.c = out;
    EVP_CIPHER_CTX_free(ctx);
}

// Sets c.pass and c.p from OpenSSL's verdict.
static void ossl_decrypt(test_case& c) {
    const std::size_t p_len = c.c.size() - c.t;
    bytes tag(c.c.end() - c.t, c.c.end()), in(c.c.begin(), c.c.end() - c.t), out(p_len + 1);
    in.push_back(0);
    EVP_CIPHER_CTX* ctx = ossl_init(c, false, tag.data());
    int len;
    c.pass = EVP_DecryptUpdate(ctx, out.data(), &len, in.data(), int(p_len)) == 1;
    c.p = c.pass ? bytes(out.begin(), out.begin() + p_len) : bytes{};
    EVP_CIPHER_CTX_free(ctx);
}

static test_set random_set(bool dec, std::mt19937_64& rng) {
    test_set set{dec ? "rand-dec" : "rand-enc", {}};
    auto uni = [&](std::size_t lo, std::size_t hi) {
        return std::uniform_int_distribution<std::size_t>(lo, hi)(rng);
    };
    auto fill = [&](std::size_t len) {
        bytes b(len);
        for (auto& x : b)
            x = static_cast<std::uint8_t>(rng());
        return b;
    };
    for (int i = 0; i < 300; ++i) {
        test_case c;
        c.dec = dec;
        c.key = fill(8 * uni(2, 4));
        c.nonce = fill(uni(7, 13));
        c.t = 2 * uni(2, 8);
        std::size_t a_len = uni(1, 40);
        if (i % 50 == 0)
            a_len = uni(0xff00, 0xff00 + 2000);
        else if (i % 10 == 1)
            a_len = 0;
        c.a = fill(a_len);
        c.p = fill(i % 7 == 0 ? 0 : uni(1, 48));
        ossl_encrypt(c);
        if (dec) {
            if (i % 3 == 1)
                c.c[uni(0, c.c.size() - 1)] ^= std::uint8_t(1 << uni(0, 7));
            else if (i % 3 == 2 && !c.a.empty())
                c.a[uni(0, c.a.size() - 1)] ^= std::uint8_t(1 << uni(0, 7));
            ossl_decrypt(c);
        }
        set.cases.push_back(c);
    }
    return set;
}

// ---- detection -------------------------------------------------------------

// True when the variant (lib: ccm.hpp itself) gives another result than expected.
static bool differs(const test_case& c, bool lib) {
    const aes k(c.key.data(), c.key.size());
    const std::size_t n = c.nonce.size();
    if (!c.dec) {
        bytes out(c.p.size() + c.t);
        if (lib)
            ccm::encrypt(k, c.nonce.data(), n, c.a.data(), c.a.size(), c.p.data(), c.p.size(),
                         out.data(), c.t);
        else
            encrypt(k, c.nonce.data(), n, c.a.data(), c.a.size(), c.p.data(), c.p.size(),
                    out.data(), c.t);
        return out != c.c;
    }
    bytes p(c.c.size() + 1);
    const bool ok = lib ? ccm::decrypt(k, c.nonce.data(), n, c.a.data(), c.a.size(), c.c.data(),
                                       c.c.size(), c.t, p.data())
                        : decrypt(k, c.nonce.data(), n, c.a.data(), c.a.size(), c.c.data(),
                                  c.c.size(), c.t, p.data());
    if (ok != c.pass)
        return true;
    return ok && !std::equal(c.p.begin(), c.p.end(), p.begin());
}

int main() {
    std::string sp_note;
    std::vector<test_set> sets;
    sets.push_back(sp800_38c(sp_note));
    sets.push_back(rfc3610());
    test_set gen{"CAVP-gen", {}}, dvpt{"DVPT", {}};
    for (const char* f : {"VADT", "VNT", "VPT", "VTT"})
        for (const char* k : {"128", "192", "256"})
            cavp_file(std::string(f) + k + ".rsp", false, gen);
    for (const char* k : {"128", "192", "256"})
        cavp_file(std::string("DVPT") + k + ".rsp", true, dvpt);
    sets.push_back(gen);
    sets.push_back(dvpt);
    std::mt19937_64 rng(1);
    sets.push_back(random_set(false, rng));
    sets.push_back(random_set(true, rng));

    std::printf("SP800-38C: C at lines%s\n", sp_note.c_str());
    std::printf("%-20s", "set");
    for (const test_set& s : sets)
        std::printf("%10s", s.name);
    std::printf("\n");
    static const char* rows[] = {"cases", "with a >= 65280", "with p = 0", "dec: Pass",
                                 "dec: Pass, p = 0"};
    for (int r = 0; r < 5; ++r) {
        std::printf("%-20s", rows[r]);
        for (const test_set& s : sets) {
            int count = 0;
            for (const test_case& c : s.cases) {
                const bool p0 = c.c.size() == c.t;
                const bool hit[] = {true, c.a.size() >= 0xff00, p0, c.pass, c.pass && p0};
                count += hit[r];
            }
            if (r >= 3 && !s.cases[0].dec)
                std::printf("%10s", "-");
            else
                std::printf("%10d", count);
        }
        std::printf("\n");
    }

    static const char* names[] = {
        "0 none, ccm.hpp",    "1 Adata bit unset",   "2 t field (t/2)<<3", "3 [a]_16 always",
        "4 A, P padded once", "5 Q little-endian",   "6 stream from Ctr_0", "7 tag unmasked U=T",
        "8 reject p = 0",     "9 Ctr flags = B0's"};
    std::string missed[10];
    for (bug = 0; bug <= 9; ++bug) {
        std::printf("%-20s", names[bug]);
        for (const test_set& s : sets) {
            int hit = 0;
            for (const test_case& c : s.cases)
                hit += differs(c, false) || (bug == 0 && differs(c, true));
            const std::string cell = std::to_string(hit) + "/" + std::to_string(s.cases.size());
            std::printf("%10s", cell.c_str());
            if (hit == 0)
                missed[bug] += std::string(" ") + s.name;
        }
        std::printf("\n");
    }
    for (bug = 1; bug <= 9; ++bug)
        std::printf("bug %d missed completely by:%s\n", bug,
                    missed[bug].empty() ? " none" : missed[bug].c_str());
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s -O https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf
pdftotext -layout nistspecialpublication800-38c.pdf 2>/dev/null
curl -s -O https://www.rfc-editor.org/rfc/rfc3610.txt
curl -s -O https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/mac/ccmtestvectors.zip
unzip -q ccmtestvectors.zip
g++ -std=c++17 -O2 -Wall -Wextra mutants.cpp -o mutants -lcrypto && ./mutants
# -> SP800-38C: C at lines 1014 1042 1073 1140 (A: 256 printed octets repeated to 65536)
# -> set                  SP800-38C   RFC3610  CAVP-gen      DVPT  rand-enc  rand-dec
# -> cases                        4        24      2160       720       300       300
# -> with a >= 65280              1         0         0         0         6         6
# -> with p = 0                   0         0        30       360        43        43
# -> dec: Pass                    -         -         -       240         -       110
# -> dec: Pass, p = 0             -         -         -       120         -        16
# -> 0 none, ccm.hpp            0/4      0/24    0/2160     0/720     0/300     0/300
# -> 1 Adata bit unset          4/4     24/24 2130/2160   120/720   270/300    90/300
# -> 2 t field (t/2)<<3         4/4     24/24 2160/2160   240/720   300/300   110/300
# -> 3 [a]_16 always            1/4      0/24    0/2160     0/720     6/300     2/300
# -> 4 A, P padded once         4/4     24/24 2040/2160    60/720   211/300    73/300
# -> 5 Q little-endian          4/4     24/24 2130/2160   120/720   257/300    94/300
# -> 6 stream from Ctr_0        4/4     24/24 2130/2160   120/720   257/300    94/300
# -> 7 tag unmasked U=T         4/4     24/24 2160/2160   240/720   300/300   110/300
# -> 8 reject p = 0             0/4      0/24    0/2160   120/720     0/300    16/300
# -> 9 Ctr flags = B0's         4/4     24/24 2160/2160   240/720   300/300   110/300
# -> bug 1 missed completely by: none
# -> bug 2 missed completely by: none
# -> bug 3 missed completely by: RFC3610 CAVP-gen DVPT
# -> bug 4 missed completely by: none
# -> bug 5 missed completely by: none
# -> bug 6 missed completely by: none
# -> bug 7 missed completely by: none
# -> bug 8 missed completely by: SP800-38C RFC3610 CAVP-gen rand-enc
# -> bug 9 missed completely by: none
```

</details>

Các ý dưới đây giải thích vì sao một số tập không bắt được lỗi, và vì sao ba lỗi bị mọi tập bắt:

- **Lỗi 3, luôn mã hóa $a$ bằng 2 byte**, chỉ đổi kết quả khi $a \ge 65280$. Chỉ ví dụ 4 của SP 800-38C và các ca ngẫu nhiên có AAD dài như vậy. RFC 3610 chỉ có AAD 8 hay 12 byte, và CAVP chỉ có AAD tới 32 byte. Ở tập rand-dec, 4 trong 6 ca AAD dài là bản mã bị sửa, mà bản mã bị sửa thì bị từ chối dù có lỗi hay không.
- **Lỗi 8, từ chối payload rỗng**, chỉ lộ ra khi giải mã một ca hợp lệ có $p = 0$. Chỉ DVPT (120 ca) và rand-dec (16 ca) có ca như vậy. Các tập mã hóa không bao giờ thấy lỗi này, kể cả 30 ca VPT có $p = 0$.
- **480 ca sai của DVPT không bắt được lỗi nào.** Khi giải mã, chín lỗi này chỉ lộ ra khi chúng làm một bản mã hợp lệ bị từ chối. Bản mã bị sửa thì bị từ chối dù bản cài có lỗi hay không.
- **Lỗi 1, 4, 5, 6 trượt ở các ca đặc biệt.** Lỗi 1 (thiếu bit Adata) trượt khi $a = 0$. Lỗi 5 ($Q$ ghi ngược thứ tự byte) và lỗi 6 (payload bắt đầu từ $S_0$) trượt khi $p = 0$. Lỗi 4 (không đệm giữa $A$ và $P$) trượt khi $a = 0$, khi $p = 0$, và khi $2 + a$ chia hết cho 16, như $a = 14$ hay $a = 30$. Ở cả ba ca, giữa $A$ và $P$ vốn không có byte đệm nào để bỏ sót.
- **Lỗi 2, 7 và 9 đổi mọi kết quả.** Ở lỗi 2 với $t = 16$, giá trị $16/2 = 8$ tràn sang bit Adata. Ở lỗi 9, byte cờ của counter block mang bit $(t-2)/2$ khác 0, nên mọi $S_i$ đổi.

> Muốn bắt cả chín lỗi, bộ kiểm phải có ví dụ 4 của SP 800-38C hay một ca khác có $a \ge 65280$, và các ca giải mã hợp lệ với payload rỗng của DVPT. Một bản cài qua hết 2880 ca CAVP vẫn có thể sai lỗi 3.

## 8. Tham số và giới hạn

### 8.1. Độ dài nonce và độ dài payload

Mỗi byte nonce thêm vào làm payload dài nhất giảm $2^8$ lần (mục 3.1). Với $n = 12$, payload dài tới 16 MiB - 1 byte, thừa cho một record TLS (mục 10.1). Với $n = 13$, payload chỉ còn tới 64 KiB - 1 byte. OpenSSL nhận $n$ từ 7 tới 13 và $t$ chẵn từ 4 tới 16, nhưng chỉ kiểm giới hạn của $p$ một cách gián tiếp.

Chương trình dưới đây tính bảng của phụ lục A.1 cho đủ bảy giá trị của $n$ (phần 1), và chạy OpenSSL ở hai phía của mỗi giới hạn (phần 2). Phần 3 và 4 tính xác suất giả tag theo $t$ và công thức của phụ lục B.2. Phần 5 mã hóa cùng message với $t = 16$ và $t = 4$, rồi dựng một bản mã giả với tag 4 byte. Ba phần sau dùng ở mục 8.2:

<details>
<summary>Code</summary>

```cpp
// The parameters of CCM and their limits: n, q, the largest payload and the
// number of nonces; OpenSSL 3.0 on both sides of each length boundary,
// checked against ccm::params_ok / p_fits; the forgery probability of each
// tag length and the rule Tlen >= lg(MaxErrs / Risk); C does not depend on
// t, so a receiver that accepts any t takes a forgery with a 4-octet tag.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra params.cpp -o params -lcrypto && ./params

#include "code/ccm.hpp"

#include <openssl/err.h>
#include <openssl/evp.h>

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>

using bytes = std::vector<std::uint8_t>;

static const bytes key = aes::from_hex("000102030405060708090a0b0c0d0e0f");
static const bytes nonce = aes::from_hex("101112131415161718191a1b1c");

static int n_cmp = 0, n_eq = 0;

// All queued error reasons, then an empty queue for the next check.
static std::string reasons() {
    std::string s;
    while (unsigned long e = ERR_get_error()) {
        const char* r = ERR_reason_error_string(e);
        s += (s.empty() ? "" : " / ") + std::string(r ? r : "?");
    }
    return s.empty() ? "no error queued" : s;
}

// "1", or "0 (reasons)".
static std::string rv(int r) {
    if (r == 1) {
        ERR_clear_error();
        return "1";
    }
    return std::to_string(r) + " (" + reasons() + ")";
}

// Counts whether OpenSSL accepted exactly when the SP 800-38C rule allows it.
static void agree(int r, bool allowed) {
    ++n_cmp;
    n_eq += (r == 1) == allowed;
}

static EVP_CIPHER_CTX* new_ctx() {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    EVP_EncryptInit_ex(ctx, EVP_aes_128_ccm(), nullptr, nullptr, nullptr);
    return ctx;
}

// "64 KiB - 1" for 2^bits - 1.
static std::string binary_unit(int bits) {
    static const char* units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
    const int u = bits / 10;
    return std::to_string(1 << (bits - 10 * u)) + " " + units[u] + " - 1";
}

// One whole encryption with nonce length n and payload length p; prints the
// return value of each call and returns C || T on success.
static bytes evp_encrypt(std::size_t n, std::size_t p, int& last) {
    bytes in(p, 0x61), out(p + 16);
    EVP_CIPHER_CTX* ctx = new_ctx();
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, static_cast<int>(n), nullptr);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, 16, nullptr);
    EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce.data());
    int len = 0;
    std::string r_len = rv(EVP_EncryptUpdate(ctx, nullptr, &len, nullptr, static_cast<int>(p)));
    last = EVP_EncryptUpdate(ctx, out.data(), &len, in.data(), static_cast<int>(p));
    std::string r_data = rv(last);
    std::string r_fin = "not called";
    if (last == 1) {
        last = EVP_EncryptFinal_ex(ctx, out.data() + p, &len);
        r_fin = rv(last);
    }
    if (last == 1)
        last = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, 16, out.data() + p);
    EVP_CIPHER_CTX_free(ctx);
    std::printf("  n = %zu, p = %zu: length -> %s, data -> %s, final -> %s\n", n, p,
                r_len.c_str(), r_data.c_str(), r_fin.c_str());
    agree(last, ccm::p_fits(n, p));
    return out;
}

// OpenSSL encryption of p with n = 13, no AAD and tag length t: C || U.
static bytes seal(const bytes& p, int t) {
    bytes out(p.size() + t);
    EVP_CIPHER_CTX* ctx = new_ctx();
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, 13, nullptr);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, t, nullptr);
    EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce.data());
    int len = 0;
    EVP_EncryptUpdate(ctx, nullptr, &len, nullptr, static_cast<int>(p.size()));
    EVP_EncryptUpdate(ctx, out.data(), &len, p.data(), static_cast<int>(p.size()));
    EVP_EncryptFinal_ex(ctx, out.data() + p.size(), &len);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, t, out.data() + p.size());
    EVP_CIPHER_CTX_free(ctx);
    return out;
}

// OpenSSL decryption of c = C || U with tag length t: the return value of the
// data update, which is 1 only when the tag matched; p gets the payload.
static int unseal(const bytes& c, int t, bytes& p) {
    const int p_len = static_cast<int>(c.size()) - t;
    p.assign(p_len, 0);
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    EVP_DecryptInit_ex(ctx, EVP_aes_128_ccm(), nullptr, nullptr, nullptr);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, 13, nullptr);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, t, const_cast<std::uint8_t*>(c.data() + p_len));
    EVP_DecryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce.data());
    int len = 0;
    EVP_DecryptUpdate(ctx, nullptr, &len, nullptr, p_len);
    const int r = EVP_DecryptUpdate(ctx, p.data(), &len, c.data(), p_len);
    EVP_CIPHER_CTX_free(ctx);
    return r;
}

int main() {
    // 1. n, q, the largest payload 2^(8q) - 1 and the 2^(8n) nonces.
    std::printf("1  n  q  largest p = 2^(8q) - 1 octets          nonces\n");
    for (std::size_t n = 7; n <= 13; ++n) {
        const std::size_t q = 15 - n;
        const std::uint64_t max_p =
            q == 8 ? ~std::uint64_t{0} : (std::uint64_t{1} << (8 * q)) - 1;
        const char* mark = n == 12 ? "  RFC 5116, TLS" : n == 13 ? "  RFC 3610 vectors" : "";
        std::printf("  %2zu  %zu  %20llu = %-11s  2^%zu%s\n", n, q,
                    static_cast<unsigned long long>(max_p), binary_unit(8 * q).c_str(), 8 * n,
                    mark);
    }

    // 2. OpenSSL at each boundary.
    std::printf("2 SET_IVLEN:");
    for (int n : {6, 7, 13, 14}) {
        EVP_CIPHER_CTX* ctx = new_ctx();
        int r = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, n, nullptr);
        std::printf(" n = %d -> %s%s", n, rv(r).c_str(), n == 14 ? "\n" : ";");
        agree(r, ccm::params_ok(n, 16));
        EVP_CIPHER_CTX_free(ctx);
    }
    std::printf("2 SET_TAG (NULL, t):");
    for (int t : {2, 4, 5, 14, 16, 18}) {
        EVP_CIPHER_CTX* ctx = new_ctx();
        int r = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, t, nullptr);
        std::printf(" t = %d -> %s%s", t, rv(r).c_str(), t == 18 ? "\n" : ";");
        if (t == 5)
            std::printf("\n ");
        agree(r, ccm::params_ok(13, t));
        EVP_CIPHER_CTX_free(ctx);
    }

    const aes k(key.data(), 16);
    int last = 0;
    std::printf("2 payload, n = 13 (q = 2):\n");
    bytes ok = evp_encrypt(13, 65535, last);
    bytes ref(65535 + 16);
    bytes in(65535, 0x61);
    ccm::encrypt(k, nonce.data(), 13, nullptr, 0, in.data(), in.size(), ref.data(), 16);
    ++n_cmp;
    n_eq += ok == ref;
    std::printf("  p = 65535: OpenSSL C||T == ccm::encrypt C||T: %s\n", ok == ref ? "yes" : "no");
    evp_encrypt(13, 65536, last);
    in.push_back(0x61);
    ref.push_back(0);
    try {
        ccm::encrypt(k, nonce.data(), 13, nullptr, 0, in.data(), in.size(), ref.data(), 16);
        std::printf("  p = 65536: ccm::encrypt returned\n");
    } catch (const std::invalid_argument& e) {
        std::printf("  p = 65536: ccm::encrypt throws invalid_argument: %s\n", e.what());
    }
    std::printf("2 payload, n = 12 (q = 3):\n");
    evp_encrypt(12, (1u << 24) - 1, last);
    evp_encrypt(12, 1u << 24, last);
    std::printf("2 OpenSSL accept/reject vs ccm::params_ok, p_fits and C||T: %d compared, %d agree\n",
                n_cmp, n_eq);

    // 3. Forgery probability per attempt and tries to find the tag by enumeration.
    std::printf("3  t  Tlen  P(one forgery passes) <= 2^-Tlen  expected tries 2^(Tlen-1)\n");
    for (int t = 4; t <= 16; t += 2)
        std::printf("  %2d  %4d  2^-%-3d = %.2e  2^%-3d = %.2e\n", t, 8 * t, 8 * t,
                    std::ldexp(1.0, -8 * t), 8 * t - 1, std::ldexp(1.0, 8 * t - 1));

    // 4. SP 800-38C B.2: Tlen >= lg(MaxErrs / Risk), with the two examples of the text.
    struct ex { int lg_max_errs, lg_risk, doc_tlen; };
    int b2_eq = 0;
    for (ex e : {ex{10, -20, 32}, ex{32, -32, 64}}) {
        const double bound = std::log2(std::ldexp(1.0, e.lg_max_errs) / std::ldexp(1.0, e.lg_risk));
        int t = 4;
        while (8 * t < bound)
            t += 2;
        b2_eq += 8 * t == e.doc_tlen;
        std::printf("4 MaxErrs = 2^%d, Risk = 2^%d: lg(MaxErrs/Risk) = %g, smallest t = %d (Tlen %d), document %d\n",
                    e.lg_max_errs, e.lg_risk, bound, t, 8 * t, e.doc_tlen);
    }
    std::printf("4 B.2 examples: 2 compared, %d equal\n", b2_eq);

    // 5. t enters only B0, so only the tag; Ctr_i and hence C do not hold t.
    std::printf("5 B0 flags (ccm::b0, a = 0, q = 2): t = 16 -> 0x%02x, t = 4 -> 0x%02x;"
                " Ctr_1 flags (ccm::counter): 0x%02x\n",
                ccm::b0(nonce.data(), 13, 0, 17, 16)[0], ccm::b0(nonce.data(), 13, 0, 17, 4)[0],
                ccm::counter(nonce.data(), 13, 1)[0]);
    const std::string s_p = "amount=100&to=bob", s_q = "amount=999&to=eve";
    const bytes p5(s_p.begin(), s_p.end()), q5(s_q.begin(), s_q.end());
    const bytes c16 = seal(p5, 16), c4 = seal(p5, 4);
    const bool c_eq = std::equal(c16.begin(), c16.begin() + p5.size(), c4.begin());
    const bool u_eq = std::equal(c4.begin() + p5.size(), c4.end(), c16.begin() + p5.size());
    std::printf("5 OpenSSL, P = \"%s\": C (t = 16) == C (t = 4): %s\n", s_p.c_str(),
                c_eq ? "yes" : "no");
    std::printf("5 U (t = 4) = %s, first 4 octets of U (t = 16) = %s, equal: %s\n",
                aes::to_hex(c4.data() + p5.size(), 4).c_str(),
                aes::to_hex(c16.data() + p5.size(), 4).c_str(), u_eq ? "yes" : "no");

    // Forgery: C' = C ^ D with D = P ^ P'. U' is the 4-octet tag of P'; here it
    // comes from ccm::encrypt with the key and stands for the attacker's search
    // over 2^32 values (2^31 on average), which the lab does not run.
    bytes forged(c16.begin(), c16.begin() + p5.size());
    for (std::size_t i = 0; i < forged.size(); ++i)
        forged[i] ^= p5[i] ^ q5[i];
    bytes ref4(q5.size() + 4);
    ccm::encrypt(k, nonce.data(), 13, nullptr, 0, q5.data(), q5.size(), ref4.data(), 4);
    const bool f_eq = std::equal(forged.begin(), forged.end(), ref4.begin());
    std::printf("5 C' = C (t = 16) ^ D, D = P ^ P': C' == C of ccm::encrypt(P', t = 4): %s\n",
                f_eq ? "yes" : "no");
    forged.insert(forged.end(), ref4.end() - 4, ref4.end());
    bytes got;
    const int r5 = unseal(forged, 4, got);
    std::printf("5 OpenSSL decrypt, t = 4, of (C ^ D) || U': update -> %s, P = \"%s\"\n",
                rv(r5).c_str(), std::string(got.begin(), got.end()).c_str());
    const int ok5 = c_eq + !u_eq + f_eq + (r5 == 1 && got == q5);
    std::printf("5 checks: 4, as expected: %d\n", ok5);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra params.cpp -o params -lcrypto && ./params
# -> 1  n  q  largest p = 2^(8q) - 1 octets          nonces
# ->    7  8  18446744073709551615 = 16 EiB - 1   2^56
# ->    8  7     72057594037927935 = 64 PiB - 1   2^64
# ->    9  6       281474976710655 = 256 TiB - 1  2^72
# ->   10  5         1099511627775 = 1 TiB - 1    2^80
# ->   11  4            4294967295 = 4 GiB - 1    2^88
# ->   12  3              16777215 = 16 MiB - 1   2^96  RFC 5116, TLS
# ->   13  2                 65535 = 64 KiB - 1   2^104  RFC 3610 vectors
# -> 2 SET_IVLEN: n = 6 -> 0 (invalid iv length); n = 7 -> 1; n = 13 -> 1; n = 14 -> 0 (invalid iv length)
# -> 2 SET_TAG (NULL, t): t = 2 -> 0 (invalid tag length); t = 4 -> 1; t = 5 -> 0 (invalid tag length);
# ->   t = 14 -> 1; t = 16 -> 1; t = 18 -> 0 (invalid tag length)
# -> 2 payload, n = 13 (q = 2):
# ->   n = 13, p = 65535: length -> 1, data -> 1, final -> 1
# ->   p = 65535: OpenSSL C||T == ccm::encrypt C||T: yes
# ->   n = 13, p = 65536: length -> 1, data -> 0 (cipher operation failed), final -> not called
# ->   p = 65536: ccm::encrypt throws invalid_argument: ccm: lengths not valid under SP 800-38C Appendix A.1
# -> 2 payload, n = 12 (q = 3):
# ->   n = 12, p = 16777215: length -> 1, data -> 1, final -> 1
# ->   n = 12, p = 16777216: length -> 1, data -> 0 (cipher operation failed), final -> not called
# -> 2 OpenSSL accept/reject vs ccm::params_ok, p_fits and C||T: 15 compared, 15 agree
# -> 3  t  Tlen  P(one forgery passes) <= 2^-Tlen  expected tries 2^(Tlen-1)
# ->    4    32  2^-32  = 2.33e-10  2^31  = 2.15e+09
# ->    6    48  2^-48  = 3.55e-15  2^47  = 1.41e+14
# ->    8    64  2^-64  = 5.42e-20  2^63  = 9.22e+18
# ->   10    80  2^-80  = 8.27e-25  2^79  = 6.04e+23
# ->   12    96  2^-96  = 1.26e-29  2^95  = 3.96e+28
# ->   14   112  2^-112 = 1.93e-34  2^111 = 2.60e+33
# ->   16   128  2^-128 = 2.94e-39  2^127 = 1.70e+38
# -> 4 MaxErrs = 2^10, Risk = 2^-20: lg(MaxErrs/Risk) = 30, smallest t = 4 (Tlen 32), document 32
# -> 4 MaxErrs = 2^32, Risk = 2^-32: lg(MaxErrs/Risk) = 64, smallest t = 8 (Tlen 64), document 64
# -> 4 B.2 examples: 2 compared, 2 equal
# -> 5 B0 flags (ccm::b0, a = 0, q = 2): t = 16 -> 0x39, t = 4 -> 0x09; Ctr_1 flags (ccm::counter): 0x01
# -> 5 OpenSSL, P = "amount=100&to=bob": C (t = 16) == C (t = 4): yes
# -> 5 U (t = 4) = 59a486d2, first 4 octets of U (t = 16) = ca5805bd, equal: no
# -> 5 C' = C (t = 16) ^ D, D = P ^ P': C' == C of ccm::encrypt(P', t = 4): yes
# -> 5 OpenSSL decrypt, t = 4, of (C ^ D) || U': update -> 1, P = "amount=999&to=eve"
# -> 5 checks: 4, as expected: 4
```

</details>

Phần 1 in đủ bảy giá trị của $n$. Payload dài nhất đi từ 16 EiB - 1 byte với $n = 7$ xuống 64 KiB - 1 byte với $n = 13$, còn số nonce đi từ $2^{56}$ lên $2^{104}$.

Phần 2 cho thấy OpenSSL kiểm giới hạn của $p$ một cách gián tiếp. Lệnh khai độ dài 65536 byte với $n = 13$ vẫn trả 1, và lệnh mang dữ liệu mới lỗi. `CRYPTO_ccm128_setiv` ghi độ dài vào các byte cuối của block, rồi chép nonce đè lên phần đầu, mà không kiểm độ dài có vừa $q$ byte không ([ccm128.c dòng 40-65](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ccm128.c#L40-L65)). Với $q = 2$ chỉ còn 2 byte của độ dài, nên $Q = 65536 \bmod 2^{16} = 0$. Máy đo chạy bản dùng AES-NI. Ở bản này, lệnh mã hóa dựng lại độ dài 0 từ $Q$, thấy khác 65536, và trả lỗi `length mismatch` ([dòng 327-337](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ccm128.c#L327-L337)). Với $n = 12$, độ dài $2^{24}$ bị từ chối theo cùng cách. `ccm::encrypt` từ chối ngay vì `p_fits` kiểm $p < 2^{8q}$.

### 8.2. Độ dài tag

Mỗi lần thử, một bản mã giả qua được bước kiểm với xác suất không quá $2^{-8t}$: "the probability is no greater than 1 in 2^Tlen that a single inauthentic purported ciphertext will pass" ([SP 800-38C phụ lục B.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=21)). Phần 3 của Output in con số này cho mọi $t$. Cột cuối là số lần thử trung bình khi kẻ tấn công thử lần lượt từng giá trị tag, mỗi giá trị một lần: khoảng $2^{8t-1}$.

Phụ lục B.2 cấm tag ngắn hơn 8 byte nếu không phân tích rủi ro ([SP 800-38C phụ lục B.2](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=22)). Nó đưa ra một công thức, với $\mathit{MaxErrs}$ là số lần INVALID tối đa trước khi bỏ khóa và $\mathit{Risk}$ là xác suất chấp nhận được để một message giả lọt qua:

$$
\mathit{Tlen} \ge \lg(\mathit{MaxErrs} / \mathit{Risk})
$$

Phần 4 của Output tính lại hai ví dụ của tài liệu. Với $\mathit{MaxErrs} = 2^{10}$ và $\mathit{Risk} = 2^{-20}$, vế phải là 30 bit, nên tag 4 byte là đủ. Với $\mathit{MaxErrs} = 2^{32}$ và $\mathit{Risk} = 2^{-32}$, vế phải là 64 bit, nên cần tag 8 byte.

Độ dài tag phải cố định cho mỗi khóa: "Tlen ... shall be fixed for all invocations of CCM with the given key" ([SP 800-38C mục 5.3](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=13)). Rogaway và Wagner chỉ ra vì sao, với một bên nhận chấp nhận mọi độ dài tag hợp lệ ([A Critique of CCM, mục 3.4](https://web.cs.ucdavis.edu/~rogaway/papers/ccm.pdf#page=7)). Kẻ tấn công lấy một bản mã có tag 16 byte và biết bản rõ $P$ của nó. Nó XOR hiệu $\Delta = P \oplus P'$ vào $C$ để được bản mã của $P'$ do nó chọn, rồi gửi kèm lần lượt từng tag 4 byte. Bản mã cũ dùng lại được vì $\mathit{Ctr}_i$ không chứa $t$ (mục 3.5): đổi $t$ không đổi keystream, chỉ đổi $B_0$ và tag. Tag 4 byte đúng của $P'$ là giá trị kẻ tấn công phải đoán, nên cần trung bình $2^{31}$ lần thử, thay vì $2^{127}$ với tag 16 byte.

Phần 5 của Output chạy phép giả này, trừ bước đoán tag. Với $t = 16$ và $t = 4$, byte cờ của $B_0$ là `0x39` và `0x09`, còn byte cờ của $\mathit{Ctr}_1$ là `0x01` ở cả hai. Vì vậy $C$ giống hệt ở hai độ dài tag, còn $U$ khác. Chương trình lấy tag 4 byte đúng của $P'$ bằng khóa, thay cho $2^{31}$ lần đoán trung bình. OpenSSL với $t = 4$ nhận bản mã giả và trả về "amount=999&to=eve".

> Mỗi khóa chỉ dùng một độ dài tag. Với OpenSSL, độ dài tag khi giải mã là độ dài truyền cho `EVP_CTRL_AEAD_SET_TAG`, nên bên nhận phải lấy $t$ từ giao thức, không từ message.

Tag 8 byte của `AEAD_AES_128_CCM_8` là trường hợp phải cân nhắc nhất:

- **TLS.** Tag sai làm kết nối kết thúc: "If the decryption fails, the receiver MUST terminate the connection with a "bad_record_mac" alert" ([RFC 8446 mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2)). Mỗi kết nối vì vậy chỉ cho kẻ tấn công một lần thử.
- **DTLS.** Record sai bị bỏ qua và kết nối vẫn chạy: "invalid records SHOULD be silently discarded, thus preserving the association" ([RFC 9147 mục 4.5.2](https://www.rfc-editor.org/rfc/rfc9147#section-4.5.2)). Kẻ tấn công vì vậy thử được nhiều lần trên một kết nối. [RFC 9147 mục 4.5.3](https://www.rfc-editor.org/rfc/rfc9147#section-4.5.3) viết: "TLS_AES_128_CCM_8_SHA256 MUST NOT be used in DTLS without additional safeguards against forgery". Phân tích ở [phụ lục B.3](https://www.rfc-editor.org/rfc/rfc9147#appendix-B.3) cho thấy muốn giữ cùng biên an toàn như các suite khác, số record giả bên nhận chịu được chỉ còn $2^7$.
- **QUIC.** QUIC dùng được mọi suite của TLS 1.3 "with the exception of TLS_AES_128_CCM_8_SHA256", vì RFC không định nghĩa cách bảo vệ header cho suite này ([RFC 9001 mục 5.3](https://www.rfc-editor.org/rfc/rfc9001#section-5.3)).

### 8.3. Giới hạn của một khóa

SP 800-38C giới hạn tổng số lần gọi AES với một khóa: "The total number of invocations of the block cipher algorithm during the lifetime of the key shall be limited to 2^61" ([SP 800-38C mục 5.1](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=12)). [RFC 3610 mục 2.6](https://www.rfc-editor.org/rfc/rfc3610#section-2.6) đặt cùng giới hạn cho CBC-MAC và CTR cộng lại, và ghi nó cho phép "nearly 2^64 octets". Mỗi block payload tốn hai lần AES, nên $2^{61}$ lần gọi ứng với khoảng $2^{60}$ block, tức $2^{64}$ byte.

OpenSSL giữ một bộ đếm số lần gọi AES, `ctx->blocks`, trong context. Bộ đếm về 0 mỗi lần đặt khóa, trong `CRYPTO_ccm128_init` ([ccm128.c dòng 32](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ccm128.c#L32)). Nó tăng 1 cho $B_0$ và cho mỗi block AAD ([dòng 78](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ccm128.c#L78), [110](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ccm128.c#L110), [325](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ccm128.c#L325)). Lệnh mã hóa cộng thêm `((len + 15) >> 3) | 1`, với `len` là $p$. Giá trị này bằng $2m + 1$: $m$ lần cho CBC-MAC, $m$ lần cho CTR và một lần cho $S_0$. Khi tổng vượt $2^{61}$, lệnh mã hóa trả -2 ([dòng 339-341](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ccm128.c#L339-L341), ở bản dùng AES-NI). Lệnh giải mã không cộng và không kiểm bộ đếm. Context mới với cùng khóa vì vậy đếm lại từ 0, nên OpenSSL không giữ giới hạn của cả đời khóa. Giới hạn đó là việc của giao thức, như các giới hạn của QUIC và DTLS ở đoạn dưới.

Giới hạn thực tế chặt hơn nhiều, và đến từ chứng minh của Jonsson năm 2002. [RFC 9001 phụ lục B.2](https://www.rfc-editor.org/rfc/rfc9001#appendix-B.2) chép lại hai cận của chứng minh này. Ở đó $v$ là số message giả bên nhận phải kiểm, $l$ là số block mỗi message, và 128 là số bit của một block. Note gọi số message thật là $g$. RFC 9001 gọi đại lượng này là $q$, khác $q$ ở mục 3.1:

$$
\mathrm{Adv}_{\mathrm{priv}} \le \frac{(2l \cdot g)^2}{2^{128}}, \qquad \mathrm{Adv}_{\mathrm{auth}} \le \frac{v}{2^{8t}} + \frac{\big(2l \cdot (v + g)\big)^2}{2^{128}}
$$

Hệ số 2 đến từ hai lần AES mỗi block. RFC 9001 chọn lợi thế (advantage) tối đa của kẻ tấn công là $2^{-57}$, rồi suy ra $v + g \le 2^{34.5}/l$. [Phần đầu phụ lục B](https://www.rfc-editor.org/rfc/rfc9001#appendix-B) tính với packet dài tới $2^{11}$ byte, tức $l = 2^7$, và tới $2^{16}$ byte, cỡ lớn nhất của một packet QUIC, tức $l = 2^{12}$. Đặt $g = v$ thì $2g \le 2^{34.5}/l$, tức $g \le 2^{33.5}/l$. Kết quả là $2^{26.5}$ packet khi $l = 2^7$, và $2^{21.5}$ packet khi $l = 2^{12}$. [RFC 9001 mục 6.6](https://www.rfc-editor.org/rfc/rfc9001#section-6.6) lấy con số thứ hai làm giới hạn của `AEAD_AES_128_CCM`: $2^{21.5}$ packet mã hóa với mỗi khóa, và $2^{21.5}$ packet giả trong cả một kết nối, tính trên mọi khóa. Endpoint giới hạn cỡ packet được dùng giới hạn cao hơn. RFC 9147 tính với record 16 KiB, và được $2^{23}$ record cho tính bí mật và $2^{23.5}$ record giả cho tính xác thực ([RFC 9147 mục 4.5.3](https://www.rfc-editor.org/rfc/rfc9147#section-4.5.3)). [RFC 8446 mục 5.5](https://www.rfc-editor.org/rfc/rfc8446#section-5.5) chỉ cho con số của AES-GCM và ChaCha20-Poly1305, không cho CCM.

### 8.4. Dùng lại nonce

Nonce phải khác nhau ở mỗi lần mã hóa với cùng một khóa ([SP 800-38C mục 5.3](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf#page=13)). RFC 3610 viết: "Using the same nonce for two different messages encrypted with the same key destroys the security properties of this mode" ([RFC 3610 mục 2.1](https://www.rfc-editor.org/rfc/rfc3610#section-2.1)). RFC 5116 tả thiệt hại cụ thể hơn, và tả khác nhau cho hai chế độ:

- Với GCM, lặp nonce "undermines all of the authenticity and integrity protection provided by that key" ([RFC 5116 mục 5.1.1](https://www.rfc-editor.org/rfc/rfc5116#section-5.1.1)). [aes-gcm.md](../aes-gcm/aes-gcm.md) mục 9 tìm lại khóa băm $H$ từ hai bản mã chung nonce.
- Với CCM, lặp nonce "undermines the security for the messages processed with those invocations. A loss of confidentiality ensues because an adversary will be able to reconstruct the bitwise exclusive-or of the two plaintext values" ([RFC 5116 mục 5.3.1](https://www.rfc-editor.org/rfc/rfc5116#section-5.3.1)).

Chương trình dưới đây cho OpenSSL mã hóa nhiều message dưới cùng khóa và cùng nonce, rồi in những gì người quan sát học được. Nó dùng `ccm.hpp` để tính $T$ và $S_0$ bên trong, để giải thích từng giá trị:

<details>
<summary>Code</summary>

```cpp
// What an observer learns when CCM encrypts two messages under one key and
// one nonce: C1 ^ C2 = P1 ^ P2, U1 ^ U2 = T1 ^ T2, equal inputs give equal
// outputs, and the keystream ignores A and the payload length. OpenSSL is
// the sender; ccm.hpp computes T, S0 and the CBC-MAC chain. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra nonce_reuse.cpp -o nonce_reuse -lcrypto && ./nonce_reuse

#include "code/ccm.hpp"

#include <openssl/evp.h>

#include <cstdio>
#include <string>

using bytes = std::vector<std::uint8_t>;
using ccm::block;

static const bytes key = aes::from_hex("000102030405060708090a0b0c0d0e0f");
static const aes k(key.data(), 16);
static const bytes nonce = aes::from_hex("101112131415161718191a1b");
static const bytes nonce_b = aes::from_hex("101112131415161718191a1a");
static const std::uint8_t a1[5] = {0x17, 0x03, 0x03, 0x00, 0x2d};
static const std::uint8_t a3[5] = {0x17, 0x03, 0x03, 0x00, 0x38};
static const std::string p1 = "amount=100&to=bob&note=hello!";
static const std::string p2 = "amount=999&to=eve&note=hello!";
static const std::string p3 = "amount=500&to=carol&note=rent for July 1";
static const std::size_t len = 29;

static int n_cmp = 0, n_eq = 0, n_ref = 0, n_ref_eq = 0;

static const std::uint8_t* u8(const std::string& s) {
    return reinterpret_cast<const std::uint8_t*>(s.data());
}

static const char* check(bool ok) {
    ++n_cmp;
    n_eq += ok;
    return ok ? "yes" : "no";
}

static bytes xor_of(const std::uint8_t* x, const std::uint8_t* y, std::size_t n) {
    bytes z(n);
    for (std::size_t i = 0; i < n; ++i)
        z[i] = x[i] ^ y[i];
    return z;
}

static std::string hex(const bytes& x) { return aes::to_hex(x.data(), x.size()); }

// OpenSSL sender, n = 12, t = 16: returns C || U. Each output is also
// compared with ccm::encrypt.
static bytes seal(const bytes& n, const std::uint8_t* a, const std::string& p) {
    const int p_len = static_cast<int>(p.size());
    bytes out(p_len + 16);
    int l = 0;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    EVP_EncryptInit_ex(ctx, EVP_aes_128_ccm(), nullptr, nullptr, nullptr);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, 12, nullptr);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, 16, nullptr);
    EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), n.data());
    EVP_EncryptUpdate(ctx, nullptr, &l, nullptr, p_len);
    EVP_EncryptUpdate(ctx, nullptr, &l, a, 5);
    EVP_EncryptUpdate(ctx, out.data(), &l, u8(p), p_len);
    EVP_EncryptFinal_ex(ctx, out.data() + l, &l);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, 16, out.data() + p_len);
    EVP_CIPHER_CTX_free(ctx);

    bytes ref(p_len + 16);
    ccm::encrypt(k, n.data(), 12, a, 5, u8(p), p_len, ref.data(), 16);
    ++n_ref;
    n_ref_eq += out == ref;
    return out;
}

// T = Y_r and the whole chain Y_0 .. Y_r from ccm.hpp.
static block tag(const std::string& p, std::vector<block>& y) {
    return ccm::cbc_mac(k, ccm::format(nonce.data(), 12, a1, 5, u8(p), len, 16),
                        [&](std::size_t, const block& yi) { y.push_back(yi); });
}

int main() {
    const bytes c1 = seal(nonce, a1, p1), c2 = seal(nonce, a1, p2);
    std::printf("N = %s (n = 12), t = 16, A = 170303002d, P1 and P2 29 octets\n",
                hex(nonce).c_str());
    std::printf("C1 = %s\n", aes::to_hex(c1.data(), len).c_str());
    std::printf("C2 = %s\n", aes::to_hex(c2.data(), len).c_str());

    // 1. Same keystream: C1 ^ C2 = P1 ^ P2.
    const bytes dc = xor_of(c1.data(), c2.data(), len);
    const bytes dp = xor_of(u8(p1), u8(p2), len);
    std::printf("1 C1 ^ C2 = %s\n", hex(dc).c_str());
    std::printf("1 P1 ^ P2 = %s, equal: %s\n", hex(dp).c_str(), check(dc == dp));
    bytes s12(32);
    for (std::uint64_t j : {1, 2}) {
        const block s = k.encrypt(ccm::counter(nonce.data(), 12, j));
        std::copy(s.begin(), s.end(), s12.begin() + 16 * (j - 1));
    }
    s12.resize(len);
    std::printf("1 C1 ^ P1 == MSB_29(E_K(Ctr_1) || E_K(Ctr_2)): %s\n",
                check(xor_of(c1.data(), u8(p1), len) == s12));
    const bytes got = xor_of(dc.data(), u8(p1), len);
    const std::string got_s(got.begin(), got.end());
    std::printf("1 observer: C1 ^ C2 ^ P1 = \"%s\", == P2: %s\n", got_s.c_str(),
                check(got_s == p2));

    // 2. Same mask: U_i = T_i ^ S0, so U1 ^ U2 = T1 ^ T2.
    const bytes u1(c1.begin() + len, c1.end()), u2(c2.begin() + len, c2.end());
    std::vector<block> y1, y2;
    const block t1 = tag(p1, y1), t2 = tag(p2, y2);
    const block s0 = k.encrypt(ccm::counter(nonce.data(), 12, 0));
    std::printf("2 S0 = E_K(Ctr_0) = %s\n", aes::to_hex(s0).c_str());
    std::printf("2 U1 = %s, T1 = %s, U1 == T1 ^ S0: %s\n", hex(u1).c_str(),
                aes::to_hex(t1).c_str(), check(u1 == xor_of(t1.data(), s0.data(), 16)));
    std::printf("2 U2 = %s, T2 = %s, U2 == T2 ^ S0: %s\n", hex(u2).c_str(),
                aes::to_hex(t2).c_str(), check(u2 == xor_of(t2.data(), s0.data(), 16)));
    const bytes du = xor_of(u1.data(), u2.data(), 16);
    std::printf("2 U1 ^ U2 = %s, == T1 ^ T2: %s\n", hex(du).c_str(),
                check(du == xor_of(t1.data(), t2.data(), 16)));
    std::printf("2 P1 sealed twice under N: C || U equal: %s\n",
                check(seal(nonce, a1, p1) == c1));

    // 3. Longer payload, other A, same N: the keystream prefix is shared.
    const bytes c3 = seal(nonce, a3, p3);
    std::printf("3 P3 %zu octets, A3 = 1703030038: C3[0..28] ^ C1 == P3[0..28] ^ P1: %s\n",
                p3.size(), check(xor_of(c3.data(), c1.data(), len) == xor_of(u8(p3), u8(p1), len)));
    const bytes got3 = xor_of(xor_of(c3.data(), c1.data(), len).data(), u8(p1), len);
    std::printf("3 observer: C3[0..28] ^ C1 ^ P1 = \"%s\", == P3[0..28]: %s\n",
                std::string(got3.begin(), got3.end()).c_str(),
                check(std::string(got3.begin(), got3.end()) == p3.substr(0, len)));

    // 4. T1 ^ T2 in CCM: two AES outputs of the CBC-MAC chain.
    std::string eq, ne;
    for (std::size_t i = 0; i < y1.size(); ++i)
        (y1[i] == y2[i] ? eq : ne) += " " + std::to_string(i);
    std::printf("4 chain Y_0..Y_%zu: equal at i =%s, differ at i =%s\n", y1.size() - 1,
                eq.c_str(), ne.c_str());
    const std::vector<block> b1 = ccm::format(nonce.data(), 12, a1, 5, u8(p1), len, 16);
    const std::vector<block> b2 = ccm::format(nonce.data(), 12, a1, 5, u8(p2), len, 16);
    const std::size_t r = b1.size() - 1;
    block x1, x2;
    for (int j = 0; j < 16; ++j) {
        x1[j] = b1[r][j] ^ y1[r - 1][j];
        x2[j] = b2[r][j] ^ y2[r - 1][j];
    }
    const block e1 = k.encrypt(x1), e2 = k.encrypt(x2);
    std::printf("4 X_i = B_%zu ^ Y_%zu of message i, X1 == X2: %s; T1 ^ T2 == E_K(X1) ^ E_K(X2): %s\n",
                r, r - 1, x1 == x2 ? "yes" : "no",
                check(xor_of(t1.data(), t2.data(), 16) == xor_of(e1.data(), e2.data(), 16)));

    // Baseline: one nonce bit flipped.
    const bytes cb = seal(nonce_b, a1, p1);
    const bytes db = xor_of(c1.data(), cb.data(), len);
    int zero = 0, same_dp = 0, same_u = 0;
    for (std::size_t i = 0; i < len; ++i) {
        zero += db[i] == 0;
        same_dp += db[i] == dp[i];
    }
    for (std::size_t i = len; i < len + 16; ++i)
        same_u += c1[i] == cb[i];
    std::printf("baseline N' = %s: C1 ^ C1' = %s\n", hex(nonce_b).c_str(), hex(db).c_str());
    std::printf("baseline octets of C1 ^ C1': %d of 29 zero, %d of 29 equal to P1 ^ P2; U1 and U1' equal in %d of 16\n",
                zero, same_dp, same_u);

    std::printf("checks: %d, yes: %d; OpenSSL C || U == ccm.hpp encrypt: %d of %d\n", n_cmp,
                n_eq, n_ref_eq, n_ref);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra nonce_reuse.cpp -o nonce_reuse -lcrypto && ./nonce_reuse
# -> N = 101112131415161718191a1b (n = 12), t = 16, A = 170303002d, P1 and P2 29 octets
# -> C1 = 42d8d6d52c8010833a9c59b41b59b9e91991bcd8412237439384cb3ff2
# -> C2 = 42d8d6d52c80108b339559b41b59bef01e91bcd8412237439384cb3ff2
# -> 1 C1 ^ C2 = 0000000000000008090900000000071907000000000000000000000000
# -> 1 P1 ^ P2 = 0000000000000008090900000000071907000000000000000000000000, equal: yes
# -> 1 C1 ^ P1 == MSB_29(E_K(Ctr_1) || E_K(Ctr_2)): yes
# -> 1 observer: C1 ^ C2 ^ P1 = "amount=999&to=eve&note=hello!", == P2: yes
# -> 2 S0 = E_K(Ctr_0) = 6121385eb53bc46ffe777b30da38cc2d
# -> 2 U1 = a0232540d58d8aeff792ac97f7cda320, T1 = c1021d1e60b64e8009e5d7a72df56f0d, U1 == T1 ^ S0: yes
# -> 2 U2 = 0c6dfa24da141510c9997049f8509fa2, T2 = 6d4cc27a6f2fd17f37ee0b792268538f, U2 == T2 ^ S0: yes
# -> 2 U1 ^ U2 = ac4edf640f999fff3e0bdcde0f9d3c82, == T1 ^ T2: yes
# -> 2 P1 sealed twice under N: C || U equal: yes
# -> 3 P3 40 octets, A3 = 1703030038: C3[0..28] ^ C1 == P3[0..28] ^ P1: yes
# -> 3 observer: C3[0..28] ^ C1 ^ P1 = "amount=500&to=carol&note=rent", == P3[0..28]: yes
# -> 4 chain Y_0..Y_3: equal at i = 0 1, differ at i = 2 3
# -> 4 X_i = B_3 ^ Y_2 of message i, X1 == X2: no; T1 ^ T2 == E_K(X1) ^ E_K(X2): yes
# -> baseline N' = 101112131415161718191a1a: C1 ^ C1' = 77d1bf66756c68c811dbfbeeebdae336d303238c247463bdcb4c59dbf0
# -> baseline octets of C1 ^ C1': 0 of 29 zero, 0 of 29 equal to P1 ^ P2; U1 and U1' equal in 0 of 16
# -> checks: 10, yes: 10; OpenSSL C || U == ccm.hpp encrypt: 5 of 5
```

</details>

Output cho thấy:

- **Phần 1.** Keystream chỉ phụ thuộc $K$ và $N$, nên $C_1 \oplus C_2 = P_1 \oplus P_2$. Hiệu này khác 0 đúng ở chỗ "100" đổi thành "999" và "bob" đổi thành "eve". Biết $P_1$ thì đọc được $P_2$, như với CTR ở [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 5.1.
- **Phần 2.** $U_1 \oplus U_2 = T_1 \oplus T_2$, vì mặt nạ $S_0$ triệt tiêu. Mã hóa cùng một message hai lần cho hai output giống hệt, nên người quan sát biết khi nào hai message bằng nhau.
- **Phần 3.** Keystream không phụ thuộc độ dài payload hay AAD. Message 40 byte với AAD khác vẫn dùng chung keystream với message 29 byte. Người quan sát đọc được 29 byte đầu của nó, còn 11 byte sau không lộ.
- **Phần 4.** Hai chuỗi CBC-MAC trùng nhau ở $Y_0$ và $Y_1$, rồi tách nhau từ $Y_2$, vì byte khác nhau đầu tiên nằm ở block payload thứ nhất, $B_2$. $T_1 \oplus T_2 = E_K(X_1) \oplus E_K(X_2)$, với $X_i$ là đầu vào AES của block cuối. Đây là XOR của hai đầu ra AES, không phải một đa thức theo một khóa băm như ở GCM.
- **Đối chứng.** Đổi một bit của nonce thì hai bản mã không còn liên hệ nào: không byte nào của $C_1 \oplus C'_1$ bằng 0 hay bằng byte của $P_1 \oplus P_2$.

Từ hai message chung nonce và bản rõ $P_1$, người quan sát biết $S_1, S_2, \ldots$ và $T_1 \oplus T_2$, nhưng không biết $S_0$, $T_1$ hay $T_2$. Muốn gửi một message mới với nonce đó, kẻ tấn công phải có $U = T \oplus \mathrm{MSB}_{8t}(S_0)$ của bản rõ mới, tức phải tính CBC-MAC dưới khóa $K$.

> Lặp nonce với CCM làm lộ XOR của hai bản rõ, và cho biết khi nào hai message bằng nhau. Khác GCM, nó không làm lộ khóa phụ nào: muốn có tag cho một bản rõ mới, kẻ tấn công vẫn phải tính CBC-MAC dưới khóa $K$.

## 9. Hiệu năng

### 9.1. Cách đo

Số đo tính bằng chu kỳ CPU cho mỗi block 16 byte, hay cho mỗi message với message ngắn, theo cách ở [sha256.md](../../hash/sha/sha256/sha256.md) mục 9.1 và chương trình đo ở [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 7.1. Máy đo không cho đọc bộ đếm phần cứng qua `perf`. Vì vậy chương trình tự đếm chu kỳ bằng một chuỗi lệnh `xor` phụ thuộc nhau, chạy ngay trước và ngay sau mỗi đoạn đo 50 ms. Mỗi số là trung vị của 5 lần chạy, mỗi lần 4 đoạn 50 ms, kèm min và max của 5 lần. Một lần chạy bị bỏ và đo lại khi luồng còn lại của cùng lõi bận quá 5%, hay khi chương trình được dưới 95% thời gian CPU. Chương trình chạy trên CPU 2, một luồng của P-core, rồi trên CPU 12, một E-core.

Chương trình có ba phần:

1. Đo OpenSSL qua EVP với buffer 16 KiB: AES-128 ở chế độ CTR, CBC khi mã hóa, CCM khi mã hóa và giải mã, và GCM. Với CCM và GCM, mỗi lần gọi là một message đủ: nonce 12 byte, AAD 13 byte, payload và tag 16 byte. AAD 13 byte là cỡ AAD của một record TLS 1.2 (mục 10.2).
2. Đo bốn vòng tự viết bằng lệnh AES-NI trên 1024 block: (a) chỉ chuỗi CBC-MAC, (b) chỉ CTR với 8 block chạy song song, (c) CCM tách rời, chạy (a) rồi (b), và (d) CCM xen kẽ. Ở (d), mỗi vòng AES của một block chạy một lệnh cho CTR và một lệnh cho CBC-MAC, như OpenSSL làm. Mỗi vòng được so kết quả với `ccm.hpp` trước khi đo.
3. Đo message ngắn, tính bằng chu kỳ mỗi message: CCM qua EVP khi mã hóa và giải mã message 1 KiB và 64 byte, và khi mã hóa message rỗng không AAD. Vòng tự viết (e) mã hóa đủ một message 64 byte: $B_0$ và block AAD trên chuỗi, 4 block payload như (d), và $S_0$. Dòng `empty pass` đo một lần gọi rỗng, tức phần đọc đồng hồ mà vòng đo thêm vào mỗi lần gọi.

<details>
<summary>Code</summary>

```cpp
// Why CCM encryption costs what CBC encryption costs: OpenSSL EVP AES-128 in
// CTR, CBC, CCM and GCM, then four hand-written AES-NI loops over 1024 blocks:
// (a) the CBC-MAC chain, (b) CTR with 8 blocks in flight, (c) CCM as (a) then
// (b), (d) CCM with the CTR and CBC-MAC AES of each block interleaved round by
// round, as OpenSSL's aesni_ccm64_encrypt_blocks does. CPU cycles per block.
// Then the cost of one short message, in cycles per message: EVP CCM
// encryption and decryption of 1 KiB and 64 B, EVP CCM encryption of an empty
// message with no A (only B0 and S0 need AES), and (e) a hand-written AES-NI
// 64 B message: B0, B1 = [13]_16 || A || 0, 4 payload blocks as in (d), and
// U = T ^ S0.
// The empty pass is what one timer read per call adds to each of these.
//   g++ -std=c++17 -O2 -Wall -Wextra -maes -mssse3 ccm_speed.cpp -o ccm_speed -lcrypto
//   taskset -c 2 ./ccm_speed
//
// Cycles come from a chain of dependent xor instructions (about one cycle
// each) timed right before and after every 50 ms slice. Each line is the
// median of 5 runs of 4 slices, with the min and max run. A run is discarded
// and repeated when the other hardware thread of the same core was more than
// 5% busy, or when this program got less than 95% of its own CPU.
// AEAD lines time one whole message per call: nonce, (CCM) total length,
// 13 octets of A, P, final and the 16-octet tag, with n = 12 and t = 16.
#include "code/ccm.hpp"
#include <immintrin.h>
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
#include <tuple>
#include <vector>

using u8 = std::uint8_t;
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
template <class Pass>
static timing measure(Pass pass, double units) {
    static const std::vector<int> sib = siblings();
    std::vector<double> per_unit;
    while (per_unit.size() < 5) {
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

// Decimals that print x with 3 significant digits.
static int digits(double x) { return std::max(0, 2 - static_cast<int>(std::floor(std::log10(std::fabs(x) + 1e-9)))); }

static void row(const char* name, const timing& t) {
    const int d = digits(t.med);
    std::printf("%-30s %6.*f %6.*f %6.*f\n", name, d, t.med, d, t.lo, d, t.hi);
}

static volatile u8 sink;

// ---------------------------------------------------------------- data

static const std::size_t big = 16384, big_blocks = big / 16;
static u8 key[16], nonce[12], aad[13], msg[big];

static void ok(int r) {
    if (r != 1) {
        std::printf("EVP call failed\n");
        std::exit(1);
    }
}

// ---------------------------------------------------------------- part 1: EVP

// Context with the key set once, as aes-ctr.md 7.1 measures CTR and CBC.
static EVP_CIPHER_CTX* stream_ctx(const EVP_CIPHER* cipher) {
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    u8 iv[16];
    for (int i = 0; i < 16; ++i) iv[i] = static_cast<u8>(0xf0 + i);
    ok(EVP_EncryptInit_ex(c, cipher, nullptr, key, iv));
    EVP_CIPHER_CTX_set_padding(c, 0);
    return c;
}

// AEAD context: n = 12 and (CCM) t = 16 set before the key.
static EVP_CIPHER_CTX* aead_ctx(const EVP_CIPHER* cipher, bool ccm, int enc) {
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    ok(EVP_CipherInit_ex(c, cipher, nullptr, nullptr, nullptr, enc));
    ok(EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_IVLEN, 12, nullptr));
    if (ccm) ok(EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_TAG, 16, nullptr));
    ok(EVP_CipherInit_ex(c, nullptr, nullptr, key, nullptr, enc));
    return c;
}

// One whole message; out gets C || T. With a_len = 0 there is no AAD update.
// p must not be NULL even when len = 0: the provider takes a data update with
// in == NULL as Final, computes no tag, and GET_TAG then fails.
static void seal(EVP_CIPHER_CTX* c, bool ccm, const u8* p, int len, u8* out, int a_len = 13) {
    int n = 0;
    ok(EVP_EncryptInit_ex(c, nullptr, nullptr, nullptr, nonce));
    if (ccm) ok(EVP_EncryptUpdate(c, nullptr, &n, nullptr, len));
    if (a_len) ok(EVP_EncryptUpdate(c, nullptr, &n, aad, a_len));
    ok(EVP_EncryptUpdate(c, out, &n, p, len));
    ok(EVP_EncryptFinal_ex(c, out + len, &n));
    ok(EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_GET_TAG, 16, out + len));
}

// One whole CCM decryption of C || T; returns the verdict of the data update.
static int open_ccm(EVP_CIPHER_CTX* c, const u8* ct, int len, u8* p) {
    int n = 0;
    ok(EVP_DecryptInit_ex(c, nullptr, nullptr, nullptr, nonce));
    ok(EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_TAG, 16, const_cast<u8*>(ct + len)));
    ok(EVP_DecryptUpdate(c, nullptr, &n, nullptr, len));
    ok(EVP_DecryptUpdate(c, nullptr, &n, aad, 13));
    const int verdict = EVP_DecryptUpdate(c, p, &n, ct, len);
    ok(EVP_DecryptFinal_ex(c, p + n, &n));
    return verdict;
}

// ---------------------------------------------------------------- part 2: AES-NI

static __m128i rk[11];
static const __m128i rev = _mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
static const __m128i one = _mm_set_epi64x(0, 1);

static __m128i load(const u8* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); }
static void store(u8* p, __m128i x) { _mm_storeu_si128(reinterpret_cast<__m128i*>(p), x); }

// AES rounds 1 to 10 on a state that already holds x ^ round key 0.
static __m128i rounds(__m128i x) {
    for (int r = 1; r < 10; ++r) x = _mm_aesenc_si128(x, rk[r]);
    return _mm_aesenclast_si128(x, rk[10]);
}
static __m128i enc1(__m128i x) { return rounds(_mm_xor_si128(x, rk[0])); }

// B ^ round key 0, computed off the CBC-MAC chain as OpenSSL does. The empty
// asm stops g++ from regrouping (Y ^ B) ^ key, which puts two xors on the chain.
static __m128i in_key0(const u8* p) {
    __m128i x = _mm_xor_si128(load(p), rk[0]);
    asm("" : "+x"(x));
    return x;
}

// (a) Y_i = E_K(B_i ^ Y_(i-1)): each block waits for the previous one.
static __m128i mac_chain(const u8* in, std::size_t blocks, __m128i y) {
    for (std::size_t i = 0; i < blocks; ++i)
        y = rounds(_mm_xor_si128(y, in_key0(in + 16 * i)));
    return y;
}

// (b) out = in ^ E_K(Ctr_j), 8 independent blocks per iteration, round by
// round. ctr is the counter block with its octets reversed, so a 64-bit add
// increments the last 8 octets; blocks is a multiple of 8.
static void ctr_8(const u8* in, u8* out, std::size_t blocks, __m128i ctr) {
    for (std::size_t i = 0; i < blocks; i += 8) {
        __m128i s[8];
#pragma GCC unroll 8
        for (int j = 0; j < 8; ++j) {
            s[j] = _mm_xor_si128(_mm_shuffle_epi8(ctr, rev), rk[0]);
            ctr = _mm_add_epi64(ctr, one);
        }
        for (int r = 1; r < 10; ++r)
#pragma GCC unroll 8
            for (int j = 0; j < 8; ++j) s[j] = _mm_aesenc_si128(s[j], rk[r]);
#pragma GCC unroll 8
        for (int j = 0; j < 8; ++j)
            store(out + 16 * (i + j), _mm_xor_si128(load(in + 16 * (i + j)), _mm_aesenclast_si128(s[j], rk[10])));
    }
}

// (c) CBC-MAC over P, then CTR over P.
static __m128i ccm_disjoint(const u8* in, u8* out, std::size_t blocks, __m128i ctr, __m128i y) {
    y = mac_chain(in, blocks, y);
    ctr_8(in, out, blocks, ctr);
    return y;
}

// (d) One loop: per block one CTR AES and one CBC-MAC AES, round by round.
static __m128i ccm_interleaved(const u8* in, u8* out, std::size_t blocks, __m128i ctr, __m128i y) {
    for (std::size_t i = 0; i < blocks; ++i) {
        const __m128i p = load(in + 16 * i);
        __m128i s = _mm_xor_si128(_mm_shuffle_epi8(ctr, rev), rk[0]);
        y = _mm_xor_si128(y, in_key0(in + 16 * i));
        for (int r = 1; r < 10; ++r) {
            s = _mm_aesenc_si128(s, rk[r]);
            y = _mm_aesenc_si128(y, rk[r]);
        }
        s = _mm_aesenclast_si128(s, rk[10]);
        y = _mm_aesenclast_si128(y, rk[10]);
        store(out + 16 * i, _mm_xor_si128(p, s));
        ctr = _mm_add_epi64(ctr, one);
    }
    return y;
}

// Y over B0 and the blocks of A, and Ctr_1 (octets reversed).
static __m128i head_y() {
    const std::vector<ccm::block> b = ccm::format(nonce, 12, aad, 13, msg, big, 16);
    __m128i y = _mm_setzero_si128();
    for (std::size_t i = 0; i + big_blocks < b.size(); ++i) y = enc1(_mm_xor_si128(y, load(b[i].data())));
    return y;
}
static __m128i ctr1() { return _mm_shuffle_epi8(load(ccm::counter(nonce, 12, 1).data()), rev); }

// Whole CCM encryption of msg with body (c) or (d): out gets C || T.
template <class Body>
static void ccm_with(Body body, u8* out) {
    const __m128i y = body(msg, out, big_blocks, ctr1(), head_y());
    store(out + big, _mm_xor_si128(y, enc1(load(ccm::counter(nonce, 12, 0).data()))));
}

// (e) One whole 64-octet message with the 13 octets of A, everything on the
// stack: B0 and B1 on the CBC-MAC chain, the 4 payload blocks as in (d), and
// S0 = E_K(Ctr_0) off the chain. out gets C || U, U = T ^ S0.
static void ccm_64(const u8* p, u8* out) {
    u8 b[32] = {}, c0[16] = {};
    b[0] = 0x40 | ((16 - 2) / 2) << 3 | (3 - 1);  // Adata, t = 16, q = 3
    std::memcpy(b + 1, nonce, 12);
    b[15] = 64;  // Q = [64]_24
    b[17] = 13;  // B1 = [13]_16 || A || 0
    std::memcpy(b + 18, aad, 13);
    c0[0] = 3 - 1;  // Ctr_0 = [q-1] || N || [0]_24
    std::memcpy(c0 + 1, nonce, 12);
    const __m128i s0 = enc1(load(c0));
    __m128i y = enc1(load(b));
    y = rounds(_mm_xor_si128(y, in_key0(b + 16)));
    y = ccm_interleaved(p, out, 4, _mm_add_epi64(_mm_shuffle_epi8(load(c0), rev), one), y);
    store(out + 64, _mm_xor_si128(y, s0));
}

int main() {
    for (int i = 0; i < 16; ++i) key[i] = static_cast<u8>(i);
    for (int i = 0; i < 12; ++i) nonce[i] = static_cast<u8>(0x10 + i);
    for (int i = 0; i < 13; ++i) aad[i] = static_cast<u8>(0xa0 + i);
    for (std::size_t i = 0; i < big; ++i) msg[i] = static_cast<u8>(i * 7 + 1);
    const aes k(key, 16);
    for (int r = 0; r <= 10; ++r) {
        const aes::block b = k.round_key(r);
        rk[r] = load(b.data());
    }
    const int cpu = sched_getcpu();

    // Checks against ccm.hpp before timing.
    std::vector<u8> ref(big + 16), out(big + 16), back(big);
    int evp_eq = 0, open_eq = 0;
    EVP_CIPHER_CTX* ccm_e = aead_ctx(EVP_aes_128_ccm(), true, 1);
    EVP_CIPHER_CTX* ccm_d = aead_ctx(EVP_aes_128_ccm(), true, 0);
    EVP_CIPHER_CTX* gcm_e = aead_ctx(EVP_aes_128_gcm(), false, 1);
    ccm::encrypt(k, nonce, 12, aad, 0, msg, 0, ref.data(), 16);
    seal(ccm_e, true, msg, 0, out.data(), 0);
    evp_eq += std::equal(ref.begin(), ref.begin() + 16, out.begin());
    std::vector<std::vector<u8>> sealed;
    for (std::size_t len : {std::size_t{64}, std::size_t{1024}, big}) {
        ccm::encrypt(k, nonce, 12, aad, 13, msg, len, ref.data(), 16);
        seal(ccm_e, true, msg, static_cast<int>(len), out.data());
        evp_eq += std::equal(ref.begin(), ref.begin() + len + 16, out.begin());
        sealed.emplace_back(out.begin(), out.begin() + len + 16);
        std::fill(back.begin(), back.end(), 0);
        open_eq += open_ccm(ccm_d, sealed.back().data(), static_cast<int>(len), back.data()) == 1 &&
                   std::equal(back.begin(), back.begin() + len, msg);
    }
    std::printf("cpu %d check: EVP ccm C||T == ccm::encrypt at 0 B (a = 0), 64 B, 1 KiB, 16 KiB: %d of 4; "
                "decrypt verdict 1 and P equal: %d of 3\n", cpu, evp_eq, open_eq);

    int hand_eq = 0;
    {
        const std::vector<ccm::block> b = ccm::format(nonce, 12, aad, 13, msg, big, 16);
        std::vector<u8> flat(16 * b.size());
        for (std::size_t i = 0; i < b.size(); ++i) std::copy(b[i].begin(), b[i].end(), flat.begin() + 16 * i);
        aes::block y;
        store(y.data(), mac_chain(flat.data(), b.size(), _mm_setzero_si128()));
        hand_eq += y == ccm::cbc_mac(k, b);
        ccm::ctr_crypt(k, nonce, 12, msg, ref.data(), big);
        ctr_8(msg, out.data(), big_blocks, ctr1());
        hand_eq += std::equal(out.begin(), out.begin() + big, ref.begin());
        ccm::encrypt(k, nonce, 12, aad, 13, msg, big, ref.data(), 16);
        ccm_with(ccm_disjoint, out.data());
        hand_eq += out == ref;
        std::fill(out.begin(), out.end(), 0);
        ccm_with(ccm_interleaved, out.data());
        hand_eq += out == ref;
        std::fill(out.begin(), out.end(), 0);
        ccm_64(msg, out.data());
        hand_eq += std::equal(out.begin(), out.begin() + 80, sealed[0].begin());
    }
    std::printf("cpu %d check: (a) Y_r == ccm::cbc_mac, (b) C == ccm::ctr_crypt, (c), (d), (e) C||T == ccm::encrypt: %d of 5\n",
                cpu, hand_eq);
    if (evp_eq != 4 || open_eq != 3 || hand_eq != 5) return 1;

    // Part 1: OpenSSL EVP.
    EVP_CIPHER_CTX* ctr_e = stream_ctx(EVP_aes_128_ctr());
    EVP_CIPHER_CTX* cbc_e = stream_ctx(EVP_aes_128_cbc());
    const auto update = [&](EVP_CIPHER_CTX* c) {
        int n = 0;
        ok(EVP_EncryptUpdate(c, out.data(), &n, msg, static_cast<int>(big)));
    };
    long opened = 0, verdicts = 0;
    const auto open = [&](int i, int len) {
        ++opened;
        verdicts += open_ccm(ccm_d, sealed[i].data(), len, back.data()) == 1;
    };
    const timing t_ctr = measure([&] { update(ctr_e); }, big_blocks);
    const timing t_cbc = measure([&] { update(cbc_e); }, big_blocks);
    const timing t_ccm = measure([&] { seal(ccm_e, true, msg, big, out.data()); }, big_blocks);
    const timing t_ccm_d = measure([&] { open(2, big); }, big_blocks);
    const timing t_gcm = measure([&] { seal(gcm_e, false, msg, big, out.data()); }, big_blocks);

    // Part 2: hand-written AES-NI over the 1024 blocks of msg.
    const __m128i y0 = head_y(), c1 = ctr1();
    const auto keep = [](__m128i y) { sink = static_cast<u8>(_mm_cvtsi128_si32(y)); };
    const timing t_a = measure([&] { keep(mac_chain(msg, big_blocks, y0)); }, big_blocks);
    const timing t_b = measure([&] { ctr_8(msg, out.data(), big_blocks, c1); }, big_blocks);
    const timing t_c = measure([&] { keep(ccm_disjoint(msg, out.data(), big_blocks, c1, y0)); }, big_blocks);
    const timing t_d = measure([&] { keep(ccm_interleaved(msg, out.data(), big_blocks, c1, y0)); }, big_blocks);

    // Part 3: one short message per call.
    const timing t_1k = measure([&] { seal(ccm_e, true, msg, 1024, out.data()); }, 1);
    const timing t_1k_d = measure([&] { open(1, 1024); }, 1);
    const timing t_64 = measure([&] { seal(ccm_e, true, msg, 64, out.data()); }, 1);
    const timing t_64_d = measure([&] { open(0, 64); }, 1);
    const timing t_0 = measure([&] { seal(ccm_e, true, msg, 0, out.data(), 0); }, 1);
    const timing t_e = measure([&] { ccm_64(msg, out.data()); }, 1);
    const timing t_none = measure([] {}, 1);

    const std::string head = "cpu " + std::to_string(cpu) + ", cycles per block";
    std::printf("%-30s %6s %6s %6s\n", head.c_str(), "median", "min", "max");
    row("EVP aes-128-ctr enc 16 KiB", t_ctr);
    row("EVP aes-128-cbc enc 16 KiB", t_cbc);
    row("EVP aes-128-ccm enc 16 KiB", t_ccm);
    row("EVP aes-128-ccm dec 16 KiB", t_ccm_d);
    row("EVP aes-128-gcm enc 16 KiB", t_gcm);
    row("(a) CBC-MAC chain", t_a);
    row("(b) CTR, 8 blocks in flight", t_b);
    row("(c) CCM disjoint, (a) then (b)", t_c);
    row("(d) CCM interleaved", t_d);
    const std::string head2 = "cpu " + std::to_string(cpu) + ", cycles per message";
    std::printf("%-30s %6s %6s %6s\n", head2.c_str(), "median", "min", "max");
    row("EVP aes-128-ccm enc 1 KiB", t_1k);
    row("EVP aes-128-ccm dec 1 KiB", t_1k_d);
    row("EVP aes-128-ccm enc 64 B", t_64);
    row("EVP aes-128-ccm dec 64 B", t_64_d);
    row("EVP aes-128-ccm enc 0 B, a = 0", t_0);
    row("(e) AES-NI 64 B message", t_e);
    row("empty pass (timer read)", t_none);

    std::printf("cpu %d ratios: ccm enc / cbc enc %.2f, ccm dec / ccm enc %.2f, ccm enc / gcm enc %.2f\n", cpu,
                t_ccm.med / t_cbc.med, t_ccm_d.med / t_ccm.med, t_ccm.med / t_gcm.med);
    std::printf("cpu %d ratios: (d) / (a) %.2f, (c) / (d) %.2f (extremes %.2f to %.2f), (c) - (a) - (b) %.1f cycles/block\n",
                cpu, t_d.med / t_a.med, t_c.med / t_d.med, t_c.lo / t_d.hi, t_c.hi / t_d.lo,
                t_c.med - t_a.med - t_b.med);
    for (const auto& [name, t, blocks] : {std::tuple{"64 B", t_64, 4}, std::tuple{"1 KiB", t_1k, 64}})
        std::printf("cpu %d per message %s: %.0f cycles = %d blocks x %.1f (16 KiB rate) + %.0f fixed\n", cpu, name,
                    t.med, blocks, t_ccm.med, t.med - blocks * t_ccm.med);
    std::printf("cpu %d per message: dec - enc 64 B %.0f, dec - enc 1 KiB %.0f, EVP enc 64 B - (e) %.0f cycles\n", cpu,
                t_64_d.med - t_64.med, t_1k_d.med - t_1k.med, t_64.med - t_e.med);
    std::printf("cpu %d: %.1f GHz, decrypt verdict 1 in %ld of %ld timed calls", cpu, cond.ghz_sum / cond.kept,
                verdicts, opened);
    for (int c : siblings()) std::printf(", cpu%d busy max %.1f%%", c, cond.busy_max);
    std::printf(", %d runs discarded\n", cond.discarded);
    for (EVP_CIPHER_CTX* c : {ctr_e, cbc_e, ccm_e, ccm_d, gcm_e}) EVP_CIPHER_CTX_free(c);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -maes -mssse3 ccm_speed.cpp -o ccm_speed -lcrypto
taskset -c 2 ./ccm_speed
# -> cpu 2 check: EVP ccm C||T == ccm::encrypt at 0 B (a = 0), 64 B, 1 KiB, 16 KiB: 4 of 4; decrypt verdict 1 and P equal: 3 of 3
# -> cpu 2 check: (a) Y_r == ccm::cbc_mac, (b) C == ccm::ctr_crypt, (c), (d), (e) C||T == ccm::encrypt: 5 of 5
# -> cpu 2, cycles per block        median    min    max
# -> EVP aes-128-ctr enc 16 KiB       6.11   6.06   6.13
# -> EVP aes-128-cbc enc 16 KiB       33.2   32.7   33.3
# -> EVP aes-128-ccm enc 16 KiB       33.8   33.8   33.9
# -> EVP aes-128-ccm dec 16 KiB       33.9   33.7   34.1
# -> EVP aes-128-gcm enc 16 KiB       9.89   9.79   9.94
# -> (a) CBC-MAC chain                33.0   32.9   33.2
# -> (b) CTR, 8 blocks in flight      5.92   5.88   5.94
# -> (c) CCM disjoint, (a) then (b)   39.4   39.4   41.0
# -> (d) CCM interleaved              33.3   32.5   33.5
# -> cpu 2, cycles per message      median    min    max
# -> EVP aes-128-ccm enc 1 KiB        2829   2823   2836
# -> EVP aes-128-ccm dec 1 KiB        2901   2863   2905
# -> EVP aes-128-ccm enc 64 B          836    831    838
# -> EVP aes-128-ccm dec 64 B          892    885    897
# -> EVP aes-128-ccm enc 0 B, a = 0    599    599    602
# -> (e) AES-NI 64 B message           308    308    308
# -> empty pass (timer read)          79.2   78.7   79.7
# -> cpu 2 ratios: ccm enc / cbc enc 1.02, ccm dec / ccm enc 1.00, ccm enc / gcm enc 3.42
# -> cpu 2 ratios: (d) / (a) 1.01, (c) / (d) 1.18 (extremes 1.17 to 1.26), (c) - (a) - (b) 0.5 cycles/block
# -> cpu 2 per message 64 B: 836 cycles = 4 blocks x 33.8 (16 KiB rate) + 700 fixed
# -> cpu 2 per message 1 KiB: 2829 cycles = 64 blocks x 33.8 (16 KiB rate) + 664 fixed
# -> cpu 2 per message: dec - enc 64 B 56, dec - enc 1 KiB 71, EVP enc 64 B - (e) 527 cycles
# -> cpu 2: 4.7 GHz, decrypt verdict 1 in 7038441 of 7038441 timed calls, cpu1 busy max 4.8%, 2 runs discarded
taskset -c 12 ./ccm_speed
# -> cpu 12 check: EVP ccm C||T == ccm::encrypt at 0 B (a = 0), 64 B, 1 KiB, 16 KiB: 4 of 4; decrypt verdict 1 and P equal: 3 of 3
# -> cpu 12 check: (a) Y_r == ccm::cbc_mac, (b) C == ccm::ctr_crypt, (c), (d), (e) C||T == ccm::encrypt: 5 of 5
# -> cpu 12, cycles per block       median    min    max
# -> EVP aes-128-ctr enc 16 KiB       5.59   5.57   5.67
# -> EVP aes-128-cbc enc 16 KiB       35.0   34.4   35.2
# -> EVP aes-128-ccm enc 16 KiB       32.5   32.1   34.2
# -> EVP aes-128-ccm dec 16 KiB       32.9   32.7   33.0
# -> EVP aes-128-gcm enc 16 KiB       10.3   10.3   10.7
# -> (a) CBC-MAC chain                32.1   31.0   32.2
# -> (b) CTR, 8 blocks in flight      7.27   7.15   7.29
# -> (c) CCM disjoint, (a) then (b)   39.5   38.5   40.4
# -> (d) CCM interleaved              32.2   31.8   32.2
# -> cpu 12, cycles per message     median    min    max
# -> EVP aes-128-ccm enc 1 KiB        2833   2815   2842
# -> EVP aes-128-ccm dec 1 KiB        2854   2804   2917
# -> EVP aes-128-ccm enc 64 B          902    883    935
# -> EVP aes-128-ccm dec 64 B          927    914    940
# -> EVP aes-128-ccm enc 0 B, a = 0    680    671    684
# -> (e) AES-NI 64 B message           310    308    316
# -> empty pass (timer read)          88.6   87.4   90.4
# -> cpu 12 ratios: ccm enc / cbc enc 0.93, ccm dec / ccm enc 1.01, ccm enc / gcm enc 3.14
# -> cpu 12 ratios: (d) / (a) 1.00, (c) / (d) 1.23 (extremes 1.20 to 1.27), (c) - (a) - (b) 0.1 cycles/block
# -> cpu 12 per message 64 B: 902 cycles = 4 blocks x 32.5 (16 KiB rate) + 772 fixed
# -> cpu 12 per message 1 KiB: 2833 cycles = 64 blocks x 32.5 (16 KiB rate) + 753 fixed
# -> cpu 12 per message: dec - enc 64 B 26, dec - enc 1 KiB 21, EVP enc 64 B - (e) 592 cycles
# -> cpu 12: 3.7 GHz, decrypt verdict 1 in 5418594 of 5418594 timed calls, 0 runs discarded
```

</details>

### 9.2. Chuỗi CBC-MAC và CTR xen kẽ

Bảng dưới đây gom các trung vị ở phần 1 và 2 của Output, tính bằng chu kỳ mỗi block:

<div align="center">

| Phép đo | P-core | E-core |
|:---|---:|---:|
| OpenSSL CTR | 6.11 | 5.59 |
| OpenSSL CBC, mã hóa | 33.2 | 35.0 |
| OpenSSL CCM, mã hóa | 33.8 | 32.5 |
| OpenSSL CCM, giải mã | 33.9 | 32.9 |
| OpenSSL GCM, mã hóa | 9.89 | 10.3 |
| (a) chỉ chuỗi CBC-MAC | 33.0 | 32.1 |
| (b) chỉ CTR | 5.92 | 7.27 |
| (c) CCM tách rời | 39.4 | 39.5 |
| (d) CCM xen kẽ | 33.3 | 32.2 |

</div>

Các con số giải thích được bằng độ trễ và thông lượng của lệnh AES, đo ở [aes.md](../aes/aes.md) mục 10.2. Lệnh AESENC có độ trễ 3 chu kỳ, và CPU bắt đầu được hai lệnh AES mỗi chu kỳ khi chúng không phụ thuộc nhau.

- **Chuỗi CBC-MAC bị giới hạn bởi độ trễ.** Mỗi block trên chuỗi là 10 lệnh AES nối tiếp nhau, cộng một lệnh XOR với block kế tiếp. [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 7.2 dựng mô hình cho đúng chuỗi này ở mã hóa CBC: 32.7 chu kỳ trên P-core và 31.9 trên E-core. Vòng (a) tốn 33.0 và 32.1 chu kỳ, gần mô hình đó.
- **CTR bị giới hạn bởi thông lượng.** 10 lệnh AES mỗi block, hai lệnh mỗi chu kỳ, cho cận 5 chu kỳ. Vòng (b) tốn 5.92 chu kỳ trên P-core. Trên E-core, vòng (b) tốn 7.27 chu kỳ, chậm hơn CTR của OpenSSL (5.59 chu kỳ). Lab không tách được nguyên nhân của khoảng cách này.
- **Xen kẽ giấu CTR vào chuỗi.** Trong 3 chu kỳ của mỗi lệnh trên chuỗi, CPU bắt đầu được $3 \times 2 = 6$ lệnh AES, mà chuỗi chỉ dùng 1, nên còn chỗ cho 5 lệnh khác. Mỗi block chỉ cần thêm 10 lệnh AES cho CTR, nên (d) tốn 33.3 chu kỳ, bằng 1.01 lần (a). Chạy tách rời thì phải trả cả hai: (c) tốn 39.4 chu kỳ, còn $(a) + (b) = 33.0 + 5.92 = 38.9$.
- **OpenSSL làm đúng như (d).** Mã hóa CCM của OpenSSL tốn 33.8 chu kỳ trên P-core, bằng 1.02 lần mã hóa CBC. Comment trong code của OpenSSL viết: "CCM result is identical to CBC, because CBC-MAC is essentially CBC encrypt without saving output. CCM CTR "stays invisible," because it's neatly interleaved with CBC-MAC" ([aesni-x86_64.pl dòng 59-62](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aesni-x86_64.pl#L59-L62)). Vòng trong `.Lccm64_enc2_loop` chạy hai lệnh `aesenc` liên tiếp với cùng khóa vòng, một trên counter block và một trên trạng thái CBC-MAC ([dòng 1030-1037](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aesni-x86_64.pl#L1030-L1037)).
- **Cái lợi của xen kẽ trên máy đo là 1.18 lần trên P-core và 1.23 lần trên E-core**, tỉ số (c)/(d) của hai trung vị. Tính từ min và max của hai dòng, tỉ số nằm trong khoảng 1.17-1.26 trên P-core và 1.20-1.27 trên E-core. Comment của OpenSSL ghi "~30% improvement over "straightforward" CCM implementation" ([dòng 62-64](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aesni-x86_64.pl#L62-L64)), nhưng không ghi đo trên CPU nào. Lab không kiểm được con số đó.
- **Trên E-core, mã hóa CBC của OpenSSL chậm hơn CCM**, 35.0 so với 32.5 chu kỳ. [aes-ctr.md](../aes-ctr/aes-ctr.md) mục 7.2 tìm ra nguyên nhân: cách xếp code của vòng `.Lcbc_enc_loop` làm E-core tốn thêm khoảng 4 chu kỳ mỗi block.
- **CCM chậm hơn GCM 3.42 lần trên P-core** và 3.14 lần trên E-core. Cả CTR lẫn GHASH của GCM đều bị giới hạn bởi thông lượng, còn CCM có một chuỗi phụ thuộc mỗi block.
- **Giải mã tốn bằng mã hóa** ở message 16 KiB, tỉ số 1.00 trên P-core và 1.01 trên E-core. Mục 9.3 so hai chiều ở message ngắn.

### 9.3. Message ngắn

Mỗi message qua EVP tốn thêm 664 tới 772 chu kỳ so với tốc độ của message 16 KiB, và phần lớn số đó nằm ngoài AES. Bảng dưới đây gom các trung vị ở phần 3 của Output, tính bằng chu kỳ mỗi message:

<div align="center">

| Phép đo | P-core | E-core |
|:---|---:|---:|
| OpenSSL CCM, mã hóa 1 KiB | 2829 | 2833 |
| OpenSSL CCM, giải mã 1 KiB | 2901 | 2854 |
| OpenSSL CCM, mã hóa 64 byte | 836 | 902 |
| OpenSSL CCM, giải mã 64 byte | 892 | 927 |
| OpenSSL CCM, mã hóa message rỗng không AAD | 599 | 680 |
| (e) message 64 byte tự viết | 308 | 310 |
| Lần gọi rỗng (`empty pass`) | 79.2 | 88.6 |

</div>

- **Chi phí cố định.** Message 64 byte tốn 836 chu kỳ trên P-core, trong đó 4 block payload ở tốc độ của message 16 KiB chỉ chiếm $4 \times 33.8 = 135$ chu kỳ. Phần thừa là 700 chu kỳ, và message 1 KiB thừa 664 chu kỳ so với cùng tốc độ đó. Trên E-core, hai phần thừa là 772 và 753 chu kỳ.
- **Phần nằm ngoài AES.** Vòng (e) làm đủ phần việc AES của message 64 byte trong 308 chu kỳ. OpenSSL tốn hơn (e) 527 chu kỳ, theo dòng `EVP enc 64 B - (e)` của Output. Đó là phần của các lệnh EVP, provider và hàm của `ccm128.c`. Message rỗng không AAD chỉ cần hai lần AES, $B_0$ và $S_0$, mà vẫn tốn 599 chu kỳ. Trên E-core, hai con số này là 592 và 680.
- **Phần đọc đồng hồ.** Vòng đo gọi `steady_clock::now()` sau mỗi lần gọi, và lần gọi rỗng cho thấy việc này tốn 79 chu kỳ trên P-core. Phần AES của (e) vì vậy là $308 - 79 = 229$ chu kỳ, cho 6 bước nối tiếp trên chuỗi ($B_0$, block AAD và 4 block payload), khoảng 38 chu kỳ mỗi bước. Message rỗng không AAD, trừ phần này, còn $599 - 79 = 520$ chu kỳ. Hiệu giữa hai dòng, như 527 chu kỳ ở trên, không chứa phần đọc đồng hồ.
- **Giải mã message ngắn tốn hơn mã hóa.** Trên P-core, giải mã tốn hơn 56 chu kỳ ở message 64 byte và 71 chu kỳ ở message 1 KiB, tức 1.7 và 2.1 lần một bước AES trên chuỗi, 33.8 chu kỳ. Hiệu này không lớn lên theo độ dài message, nên là chi phí trả một lần mỗi message. Comment của OpenSSL giải thích một bước: "Small-block CCM decrypt is slower than encrypt, because first CTR and last CBC-MAC iterations can't be interleaved" ([aesni-x86_64.pl dòng 73-75](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aesni-x86_64.pl#L73-L75)). Lab không tách phần còn lại. Hai chiều cũng gọi EVP khác nhau: giải mã đặt tag bằng `SET_TAG` trước khi giải mã, còn mã hóa đọc tag bằng `GET_TAG` ở cuối. Trên E-core, hiệu ở 64 byte là 26 chu kỳ. Hiệu ở 1 KiB, 21 chu kỳ, nhỏ hơn khoảng dao động của dòng giải mã 1 KiB, từ 2804 tới 2917 chu kỳ.

## 10. CCM trong TLS

### 10.1. TLS 1.3

TLS 1.3 có hai cipher suite CCM ([RFC 8446 phụ lục B.4](https://www.rfc-editor.org/rfc/rfc8446#appendix-B.4)). Cột cuối lấy từ bảng của IANA, đọc ngày 17/11/2026 ([IANA TLS Cipher Suites](https://www.iana.org/assignments/tls-parameters/tls-parameters.xhtml#tls-parameters-4)):

<div align="center">

| Cipher suite | Giá trị | AEAD | Tag | Recommended |
|:---|:---|:---|---:|:---:|
| `TLS_AES_128_CCM_SHA256` | `{0x13,0x04}` | `AEAD_AES_128_CCM` | 16 byte | Y |
| `TLS_AES_128_CCM_8_SHA256` | `{0x13,0x05}` | `AEAD_AES_128_CCM_8` | 8 byte | N |

</div>

TLS 1.3 dùng mọi AEAD theo cùng một cách, nên record CCM được dựng giống hệt record GCM ở [aes-gcm.md](../aes-gcm/aes-gcm.md) mục 12.1 và [record.md](../../../network/application/tls/record/record.md) mục 3. Nonce là `iv` XOR số thứ tự record. Độ dài của `iv` là "the larger of 8 bytes and N_MIN" ([RFC 8446 mục 5.3](https://www.rfc-editor.org/rfc/rfc8446#section-5.3)), tức 12 byte với CCM, nên $n = 12$ và $q = 3$. AAD là header 5 byte của record ([mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2)). Phần bản rõ bên trong record không vượt $2^{14} + 1$ byte ([mục 5.4](https://www.rfc-editor.org/rfc/rfc8446#section-5.4)), nhỏ hơn nhiều so với giới hạn $2^{24} - 1$ byte của $q = 3$.

OpenSSL 3.0.2 có cả hai suite, nhưng không bật sẵn. Danh sách mặc định của TLS 1.3 chỉ có ba suite GCM và ChaCha20 ([ssl_ciph.c dòng 2229-2239](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_ciph.c#L2229-L2239)), và hai suite CCM mang cờ `SSL_NOT_DEFAULT` ([s3_lib.c dòng 85-115](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L85-L115)). Tầng record của OpenSSL gọi EVP đúng thứ tự ở mục 6.2. Nó chọn nonce 12 byte và tag 16 hay 8 byte ([tls13_enc.c dòng 356-379](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L356-L379)), rồi gọi `SET_IVLEN` và `SET_TAG` trước lệnh đặt khóa ([dòng 387-391](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L387-L391)). Nó cũng khai độ dài trước AAD, với comment "For CCM we must explicitly set the total plaintext length before we add any AAD" ([ssl3_record_tls13.c dòng 162-172](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record_tls13.c#L162-L172)).

Các lệnh dưới đây in danh sách suite mặc định của TLS 1.3 và hai suite CCM khi bật tường minh. Với TLS 1.2, chúng đếm suite CCM trong `DEFAULT`, in các suite CCM của `ALL`, rồi đếm lại khi thêm `-psk` và khi hạ mức bảo mật:

<details>
<summary>Output</summary>

```bash
openssl version
# -> OpenSSL 3.0.2 15 Mar 2022 (Library: OpenSSL 3.0.2 15 Mar 2022)
openssl ciphers -s -tls1_3
# -> TLS_AES_256_GCM_SHA384:TLS_CHACHA20_POLY1305_SHA256:TLS_AES_128_GCM_SHA256
openssl ciphers -s -tls1_3 -v -ciphersuites TLS_AES_128_CCM_SHA256:TLS_AES_128_CCM_8_SHA256
# -> TLS_AES_128_CCM_SHA256         TLSv1.3 Kx=any      Au=any   Enc=AESCCM(128)            Mac=AEAD
# -> TLS_AES_128_CCM_8_SHA256       TLSv1.3 Kx=any      Au=any   Enc=AESCCM8(128)           Mac=AEAD
openssl ciphers -s -tls1_2 -v DEFAULT | grep -c CCM
# -> 0
openssl ciphers -s -tls1_2 -v ALL | grep CCM
# -> ECDHE-ECDSA-AES256-CCM8        TLSv1.2 Kx=ECDH     Au=ECDSA Enc=AESCCM8(256)           Mac=AEAD
# -> ECDHE-ECDSA-AES256-CCM         TLSv1.2 Kx=ECDH     Au=ECDSA Enc=AESCCM(256)            Mac=AEAD
# -> DHE-RSA-AES256-CCM8            TLSv1.2 Kx=DH       Au=RSA   Enc=AESCCM8(256)           Mac=AEAD
# -> DHE-RSA-AES256-CCM             TLSv1.2 Kx=DH       Au=RSA   Enc=AESCCM(256)            Mac=AEAD
# -> ECDHE-ECDSA-AES128-CCM8        TLSv1.2 Kx=ECDH     Au=ECDSA Enc=AESCCM8(128)           Mac=AEAD
# -> ECDHE-ECDSA-AES128-CCM         TLSv1.2 Kx=ECDH     Au=ECDSA Enc=AESCCM(128)            Mac=AEAD
# -> DHE-RSA-AES128-CCM8            TLSv1.2 Kx=DH       Au=RSA   Enc=AESCCM8(128)           Mac=AEAD
# -> DHE-RSA-AES128-CCM             TLSv1.2 Kx=DH       Au=RSA   Enc=AESCCM(128)            Mac=AEAD
# -> AES256-CCM8                    TLSv1.2 Kx=RSA      Au=RSA   Enc=AESCCM8(256)           Mac=AEAD
# -> AES256-CCM                     TLSv1.2 Kx=RSA      Au=RSA   Enc=AESCCM(256)            Mac=AEAD
# -> AES128-CCM8                    TLSv1.2 Kx=RSA      Au=RSA   Enc=AESCCM8(128)           Mac=AEAD
# -> AES128-CCM                     TLSv1.2 Kx=RSA      Au=RSA   Enc=AESCCM(128)            Mac=AEAD
openssl ciphers -s -psk -tls1_2 -v ALL | grep -c CCM
# -> 20
openssl ciphers -s -tls1_2 -v 'ALL:@SECLEVEL=0' | grep -c CCM
# -> 12
openssl ciphers -s -psk -tls1_2 -v ALL | awk '/CCM/ {print $3, $4; print ($5 ~ /CCM8/ ? "CCM8" : "CCM")}' | LC_ALL=C sort | uniq -c
# ->      10 CCM
# ->      10 CCM8
# ->       4 Kx=DH Au=RSA
# ->       4 Kx=DHEPSK Au=PSK
# ->       4 Kx=ECDH Au=ECDSA
# ->       4 Kx=PSK Au=PSK
# ->       4 Kx=RSA Au=RSA
```

</details>

Chương trình dưới đây chạy một client và một server TLS 1.3 trong cùng process, nối với nhau qua bộ nhớ. Nó cho thương lượng thất bại rồi thành công, bắt record mang chữ "hello", và giải mã record đó bằng `ccm.hpp`. Khóa và `iv` được suy ra từ `CLIENT_TRAFFIC_SECRET_0` bằng HKDF-Expand-Label ([key-schedule.md](../../../network/application/tls/key-schedule/key-schedule.md) mục 2). Chứng chỉ của server do lệnh `openssl req` đầu Output tạo ra:

<details>
<summary>Code</summary>

```cpp
// CCM in TLS 1.3: a client and a server in one process, joined by memory
// BIOs. OpenSSL refuses TLS_AES_128_CCM_SHA256 until the server enables it;
// then the record that carries "hello" is decrypted again with ccm.hpp from
// CLIENT_TRAFFIC_SECRET_0 (HKDF-Expand-Label, nonce = iv XOR seq), the
// client Finished record from CLIENT_HANDSHAKE_TRAFFIC_SECRET, and a
// flipped bit makes the server answer bad_record_mac. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra tls13_ccm.cpp -o tls13_ccm -lssl -lcrypto && ./tls13_ccm

#include "code/ccm.hpp"

#include <openssl/err.h>
#include <openssl/hmac.h>
#include <openssl/ssl.h>

#include <cstdio>
#include <cstring>
#include <string>

using bytes = std::vector<std::uint8_t>;

struct side {
    std::string alert_in;   // alert received, "40 handshake failure"
    std::string alert_out;  // alert sent
    std::string error;      // first error reason
};

static std::string traffic_secret;  // hex of CLIENT_TRAFFIC_SECRET_0
static std::string hs_secret;       // hex of CLIENT_HANDSHAKE_TRAFFIC_SECRET
static int n_checks = 0, n_pass = 0;
static bool step6 = false;  // lines of step 6 start with "6"

static char lbl(char step) { return step6 ? '6' : step; }

static bool check(bool ok) {
    ++n_checks;
    n_pass += ok;
    return ok;
}

static void on_info(const SSL* ssl, int where, int ret) {
    if (!(where & SSL_CB_ALERT))
        return;
    auto* s = static_cast<side*>(SSL_get_app_data(ssl));
    std::string text = std::to_string(ret & 0xff) + " " + SSL_alert_desc_string_long(ret);
    (where & SSL_CB_READ ? s->alert_in : s->alert_out) = text;
}

static void on_keylog(const SSL*, const char* line) {
    const std::string l = line;
    const std::string tag = "CLIENT_TRAFFIC_SECRET_0 ";
    const std::string hs_tag = "CLIENT_HANDSHAKE_TRAFFIC_SECRET ";
    if (l.compare(0, tag.size(), tag) == 0)
        traffic_secret = l.substr(l.rfind(' ') + 1);
    if (l.compare(0, hs_tag.size(), hs_tag) == 0)
        hs_secret = l.substr(l.rfind(' ') + 1);
}

// Every entry of the error queue, oldest first, as "library: reason".
static std::string reason() {
    std::string s;
    while (const unsigned long e = ERR_get_error())
        s += (s.empty() ? "" : "; ") + std::string(ERR_lib_error_string(e)) + ": " +
             ERR_reason_error_string(e);
    return s;
}

static bytes drain(BIO* b) {
    bytes out(BIO_ctrl_pending(b));
    if (!out.empty())
        BIO_read(b, out.data(), static_cast<int>(out.size()));
    return out;
}

struct conn {
    SSL_CTX* cctx = SSL_CTX_new(TLS_client_method());
    SSL_CTX* sctx = SSL_CTX_new(TLS_server_method());
    SSL* cli = nullptr;
    SSL* srv = nullptr;
    BIO* c_out = BIO_new(BIO_s_mem());  // client -> wire
    BIO* s_out = BIO_new(BIO_s_mem());  // server -> wire
    BIO* c_in = BIO_new(BIO_s_mem());
    BIO* s_in = BIO_new(BIO_s_mem());
    side cs, ss;
    bytes c2s;  // every octet the client sent

    conn(const char* client_suites, const char* server_suites) {
        for (SSL_CTX* x : {cctx, sctx}) {
            SSL_CTX_set_min_proto_version(x, TLS1_3_VERSION);
            SSL_CTX_set_max_proto_version(x, TLS1_3_VERSION);
        }
        SSL_CTX_set_ciphersuites(cctx, client_suites);
        if (server_suites)
            SSL_CTX_set_ciphersuites(sctx, server_suites);
        SSL_CTX_use_certificate_file(sctx, "cert.pem", SSL_FILETYPE_PEM);
        SSL_CTX_use_PrivateKey_file(sctx, "key.pem", SSL_FILETYPE_PEM);
        SSL_CTX_set_keylog_callback(cctx, on_keylog);
        cli = SSL_new(cctx);
        srv = SSL_new(sctx);
        SSL_set_bio(cli, c_in, c_out);
        SSL_set_bio(srv, s_in, s_out);
        SSL_set_connect_state(cli);
        SSL_set_accept_state(srv);
        SSL_set_app_data(cli, &cs);
        SSL_set_app_data(srv, &ss);
        SSL_set_info_callback(cli, on_info);
        SSL_set_info_callback(srv, on_info);
    }
    ~conn() {
        SSL_free(cli);
        SSL_free(srv);
        SSL_CTX_free(cctx);
        SSL_CTX_free(sctx);
    }

    // Move pending octets both ways; returns how many moved.
    std::size_t pump() {
        bytes a = drain(c_out), b = drain(s_out);
        c2s.insert(c2s.end(), a.begin(), a.end());
        BIO_write(s_in, a.data(), static_cast<int>(a.size()));
        BIO_write(c_in, b.data(), static_cast<int>(b.size()));
        return a.size() + b.size();
    }

    static void step(SSL* ssl, side& s, int& rc) {
        if (rc == 1)
            return;
        rc = SSL_do_handshake(ssl);
        if (rc <= 0 && SSL_get_error(ssl, rc) == SSL_ERROR_SSL && s.error.empty())
            s.error = reason();
    }

    bool handshake() {
        int rc_c = 0, rc_s = 0;
        for (int i = 0; i < 20; ++i) {
            step(cli, cs, rc_c);
            step(srv, ss, rc_s);
            if (pump() == 0 && (rc_c == 1 || !cs.error.empty()) &&
                (rc_s == 1 || !ss.error.empty()))
                break;
        }
        return rc_c == 1 && rc_s == 1;
    }
};

static std::string hex(const bytes& b) { return aes::to_hex(b.data(), b.size()); }

static std::string spaced(const std::uint8_t* p, std::size_t n) {
    std::string s;
    for (std::size_t i = 0; i < n; ++i) {
        char t[4];
        std::snprintf(t, sizeof t, i ? " %02x" : "%02x", p[i]);
        s += t;
    }
    return s;
}

// HKDF-Expand-Label(secret, label, "", len) with SHA-256, RFC 8446 7.1.
// len <= 32, so HKDF-Expand needs one block: T(1) = HMAC(secret, info || 01).
static bytes expand_label(const bytes& secret, const std::string& label, std::size_t len) {
    const std::string full = "tls13 " + label;
    bytes info = {static_cast<std::uint8_t>(len >> 8), static_cast<std::uint8_t>(len),
                  static_cast<std::uint8_t>(full.size())};
    info.insert(info.end(), full.begin(), full.end());
    info.push_back(0);  // empty context
    info.push_back(1);  // HKDF-Expand counter
    std::uint8_t md[32];
    unsigned md_len = 0;
    HMAC(EVP_sha256(), secret.data(), static_cast<int>(secret.size()), info.data(),
         info.size(), md, &md_len);
    return bytes(md, md + len);
}

// additional_data = opaque_type || legacy_record_version || length, RFC 8446
// 5.2, built from the record size rather than copied from the header.
static bytes aad_of(const bytes& rec) {
    const std::size_t len = rec.size() - 5;
    return {0x17, 0x03, 0x03, static_cast<std::uint8_t>(len >> 8),
            static_cast<std::uint8_t>(len)};
}

// Recompute one application data record of the client with ccm.hpp.
static void decrypt_record(const bytes& rec, int rec_no, std::uint64_t seq, std::size_t t,
                           const char* text) {
    if (seq == 0)
        std::printf("%c CLIENT_TRAFFIC_SECRET_0 %s\n", lbl('4'), traffic_secret.c_str());
    const bytes secret = aes::from_hex(traffic_secret);
    const bytes key = expand_label(secret, "key", 16);
    const bytes iv = expand_label(secret, "iv", 12);
    bytes nonce = iv;
    for (int i = 0; i < 8; ++i)
        nonce[11 - i] ^= static_cast<std::uint8_t>(seq >> (8 * i));
    const std::size_t c_len = rec.size() - 5;
    const std::size_t p_len = c_len - t;
    const bytes aad = aad_of(rec);
    const ccm::block b = ccm::b0(nonce.data(), 12, aad.size(), p_len, t);
    const aes k(key.data(), 16);
    bytes p(p_len);
    const bool ok = ccm::decrypt(k, nonce.data(), 12, aad.data(), aad.size(), rec.data() + 5,
                                 c_len, t, p.data());
    bytes want(text, text + std::strlen(text));
    want.push_back(0x17);
    if (seq == 0) {
        std::printf("%c key %s, iv %s\n", lbl('4'), hex(key).c_str(), hex(iv).c_str());
        const bytes hdr(rec.begin(), rec.begin() + 5);
        const bytes c(rec.begin() + 5, rec.begin() + 5 + want.size());
        const bytes u(rec.begin() + 5 + want.size(), rec.end());
        std::printf("%c record %d = header %s | C (%zu) %s | U (%zu) %s\n", lbl('4'), rec_no,
                    spaced(hdr.data(), 5).c_str(), c.size(), hex(c).c_str(), u.size(),
                    hex(u).c_str());
        const bool aad_ok = check(hdr == aad);
        const bool len_ok = check(c.size() == 6 && u.size() == t);
        std::printf("%c AAD given to ccm::decrypt == header: %s; "
                    "len(C) = 6, len(U) = t = %zu: %s\n",
                    lbl('4'), aad_ok ? "yes" : "no", t, len_ok ? "yes" : "no");
    }
    std::printf("%c seq %llu, nonce %s, B0 flags 0x%02x\n", lbl('4'),
                static_cast<unsigned long long>(seq), hex(nonce).c_str(), b[0]);
    std::printf("%c ccm::decrypt(n = 12, t = %zu) -> %s, P = %s, == \"%s\" || 17: %s\n",
                lbl('4'), t, ok ? "ok" : "fail", hex(p).c_str(), text,
                check(ok && p == want) ? "yes" : "no");
}

// The client Finished: TLSInnerPlaintext = Handshake(finished) || 16, under the
// client handshake traffic key, first record of that key so seq 0.
static void decrypt_finished(const conn& c, const bytes& rec, int rec_no, std::size_t t) {
    const bytes secret = aes::from_hex(hs_secret);
    const bytes key = expand_label(secret, "key", 16);
    const bytes iv = expand_label(secret, "iv", 12);
    const bytes aad = aad_of(rec);
    const std::size_t c_len = rec.size() - 5;
    bytes p(c_len - t);
    const aes k(key.data(), 16);
    const bool ok = ccm::decrypt(k, iv.data(), 12, aad.data(), aad.size(), rec.data() + 5,
                                 c_len, t, p.data());
    const std::size_t h_len = EVP_MD_get_size(EVP_sha256());
    std::printf("%c record %d (Finished), client handshake key, seq 0: ccm::decrypt -> %s, "
                "P = %02x %s %s %02x\n",
                lbl('3'), rec_no, ok ? "ok" : "fail", p[0],
                hex(bytes(p.begin() + 1, p.begin() + 4)).c_str(),
                hex(bytes(p.begin() + 4, p.end() - 1)).c_str(), p.back());
    const std::size_t m_len = p[1] << 16 | p[2] << 8 | p[3];
    const bool shape = check(ok && p[0] == 0x14 && m_len == h_len && p.size() == 4 + m_len + 1 &&
                             p.back() == 0x16);
    std::uint8_t fin[64];
    const std::size_t fin_len = SSL_get_finished(c.cli, fin, sizeof fin);
    const bool same = check(fin_len == m_len && std::memcmp(fin, p.data() + 4, m_len) == 0);
    const bool sum = check(rec.size() - 5 == p.size() + t);
    std::printf("%c %02x = finished, %06zx = %zu = SHA-256 size, inner type %02x = handshake: %s; "
                "verify_data == SSL_get_finished: %s; %zu = %zu + %zu (tag): %s\n",
                lbl('3'), p[0], m_len, m_len, p.back(), shape ? "yes" : "no",
                same ? "yes" : "no", rec.size() - 5, p.size(), t, sum ? "yes" : "no");
}

// The record the client produced for one SSL_write, kept off the wire.
static bytes client_write(conn& c, const char* text) {
    SSL_write(c.cli, text, static_cast<int>(std::strlen(text)));
    bytes rec = drain(c.c_out);
    c.c2s.insert(c.c2s.end(), rec.begin(), rec.end());
    return rec;
}

static std::string deliver(conn& c, const bytes& rec) {
    BIO_write(c.s_in, rec.data(), static_cast<int>(rec.size()));
    char buf[64];
    const int n = SSL_read(c.srv, buf, sizeof buf);
    if (n > 0)
        std::printf("%c server SSL_read -> %d, \"%.*s\"\n", lbl('5'), n, n, buf);
    else
        std::printf("%c server SSL_read -> %d, errors: %s\n%c server sends alert %s\n",
                    lbl('5'), n, reason().c_str(), lbl('5'), c.ss.alert_out.c_str());
    return n > 0 ? std::string(buf, n) : "";
}

static void run(const char* suite, std::uint16_t id, std::size_t t, bool flip) {
    traffic_secret.clear();
    hs_secret.clear();
    conn c(suite, "TLS_AES_128_CCM_8_SHA256:TLS_AES_128_CCM_SHA256");
    const bool ok = c.handshake();
    const SSL_CIPHER* ci = SSL_get_current_cipher(c.cli);
    std::printf("%c client offers %s: handshake %s, suite %s id 0x%04x\n", lbl('2'), suite,
                ok ? "ok" : "failed", SSL_CIPHER_get_name(ci), SSL_CIPHER_get_protocol_id(ci));
    check(ok && SSL_CIPHER_get_protocol_id(ci) == id);

    const std::size_t before = c.c2s.size();
    const bytes rec = client_write(c, "hello");
    std::string list;
    int idx = 0, pick = 0, fin_no = 0;
    std::size_t fin_off = 0;
    for (std::size_t off = 0; off + 5 <= c.c2s.size(); ++idx) {
        const std::size_t len = c.c2s[off + 3] << 8 | c.c2s[off + 4];
        char t2[32];
        std::snprintf(t2, sizeof t2, "%s%02x len %zu", idx ? ", " : "", c.c2s[off], len);
        list += t2;
        if (off == before)
            pick = idx;
        if (c.c2s[off] == 0x17 && fin_no == 0) {
            fin_no = idx + 1;
            fin_off = off;
        }
        off += 5 + len;
    }
    std::printf("%c client -> server records (type, length): %s\n", lbl('3'), list.c_str());
    const std::size_t fin_end = fin_off + 5 + (c.c2s[fin_off + 3] << 8 | c.c2s[fin_off + 4]);
    decrypt_finished(c, bytes(c.c2s.begin() + fin_off, c.c2s.begin() + fin_end), fin_no, t);
    const std::uint8_t want[5] = {0x17, 0x03, 0x03, 0x00, static_cast<std::uint8_t>(6 + t)};
    std::printf("%c record %d carries \"hello\": header %s, == 17 03 03 00 %02zx: %s\n",
                lbl('3'), pick + 1, spaced(rec.data(), 5).c_str(), 6 + t,
                check(std::memcmp(rec.data(), want, 5) == 0) ? "yes" : "no");
    decrypt_record(rec, pick + 1, 0, t, "hello");

    if (flip) {
        bytes bad = rec;
        bad[5] ^= 0x01;
        std::printf("5 octet 5 (first ciphertext octet) xor 01, delivered instead\n");
        check(deliver(c, bad).empty());
        check(c.ss.alert_out == "20 bad record mac");
    } else {
        check(deliver(c, rec) == "hello");
        const bytes rec2 = client_write(c, "world");
        std::printf("6 second record carries \"world\": header %s\n",
                    spaced(rec2.data(), 5).c_str());
        decrypt_record(rec2, 0, 1, t, "world");
        check(deliver(c, rec2) == "world");
    }
}

int main() {
    {
        conn c("TLS_AES_128_CCM_SHA256", nullptr);
        const bool ok = c.handshake();
        std::printf("1 client offers TLS_AES_128_CCM_SHA256, server default list: handshake %s\n",
                    ok ? "ok" : "failed");
        std::printf("1 client receives alert %s; server error: %s\n", c.cs.alert_in.c_str(),
                    c.ss.error.c_str());
        check(!ok && c.cs.alert_in == "40 handshake failure" &&
              c.ss.error == "SSL routines: no shared cipher");
    }
    run("TLS_AES_128_CCM_8_SHA256", 0x1305, 8, true);
    step6 = true;
    run("TLS_AES_128_CCM_SHA256", 0x1304, 16, false);
    std::printf("checks: %d, passed: %d\n", n_checks, n_pass);
}
```

</details>

<details>
<summary>Output</summary>

```bash
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout key.pem -out cert.pem -subj /CN=test -days 1 2>/dev/null
g++ -std=c++17 -O2 -Wall -Wextra tls13_ccm.cpp -o tls13_ccm -lssl -lcrypto && ./tls13_ccm
# -> 1 client offers TLS_AES_128_CCM_SHA256, server default list: handshake failed
# -> 1 client receives alert 40 handshake failure; server error: SSL routines: no shared cipher
# -> 2 client offers TLS_AES_128_CCM_8_SHA256: handshake ok, suite TLS_AES_128_CCM_8_SHA256 id 0x1305
# -> 3 client -> server records (type, length): 16 len 216, 14 len 1, 17 len 45, 17 len 14
# -> 3 record 3 (Finished), client handshake key, seq 0: ccm::decrypt -> ok, P = 14 000020 52aaed6d38072890e4a9318c825d833e00f5a6259c140d90a55aefbcc5a7bbd7 16
# -> 3 14 = finished, 000020 = 32 = SHA-256 size, inner type 16 = handshake: yes; verify_data == SSL_get_finished: yes; 45 = 37 + 8 (tag): yes
# -> 3 record 4 carries "hello": header 17 03 03 00 0e, == 17 03 03 00 0e: yes
# -> 4 CLIENT_TRAFFIC_SECRET_0 6e97e9f6cc3b7a721ae69a0f5cfbd877a12b00db74c6159a6e834b34d4a4566e
# -> 4 key 6711208094f747fb7c6ba639d8d2c5a7, iv 928bce54d88591363e6098e9
# -> 4 record 4 = header 17 03 03 00 0e | C (6) 5dd13f7b4816 | U (8) 86a10987807df158
# -> 4 AAD given to ccm::decrypt == header: yes; len(C) = 6, len(U) = t = 8: yes
# -> 4 seq 0, nonce 928bce54d88591363e6098e9, B0 flags 0x5a
# -> 4 ccm::decrypt(n = 12, t = 8) -> ok, P = 68656c6c6f17, == "hello" || 17: yes
# -> 5 octet 5 (first ciphertext octet) xor 01, delivered instead
# -> 5 server SSL_read -> -1, errors: Provider routines: cipher operation failed; SSL routines: decryption failed or bad record mac
# -> 5 server sends alert 20 bad record mac
# -> 6 client offers TLS_AES_128_CCM_SHA256: handshake ok, suite TLS_AES_128_CCM_SHA256 id 0x1304
# -> 6 client -> server records (type, length): 16 len 216, 14 len 1, 17 len 53, 17 len 22
# -> 6 record 3 (Finished), client handshake key, seq 0: ccm::decrypt -> ok, P = 14 000020 4852c9b5b343d40146024bc39c6281bd510c3ec83e8a1363a584af486628a208 16
# -> 6 14 = finished, 000020 = 32 = SHA-256 size, inner type 16 = handshake: yes; verify_data == SSL_get_finished: yes; 53 = 37 + 16 (tag): yes
# -> 6 record 4 carries "hello": header 17 03 03 00 16, == 17 03 03 00 16: yes
# -> 6 CLIENT_TRAFFIC_SECRET_0 16f7180079e6a21f041a63cd45210a8abd7a85927d1ef5fa49fd0c4f6c44d88a
# -> 6 key 871667c4da8f37ed87ecf5131e8a98ca, iv 2fc259f2c02299210525ff41
# -> 6 record 4 = header 17 03 03 00 16 | C (6) 77850f50e569 | U (16) 262880d00fd469fd64f78d430a32db0e
# -> 6 AAD given to ccm::decrypt == header: yes; len(C) = 6, len(U) = t = 16: yes
# -> 6 seq 0, nonce 2fc259f2c02299210525ff41, B0 flags 0x7a
# -> 6 ccm::decrypt(n = 12, t = 16) -> ok, P = 68656c6c6f17, == "hello" || 17: yes
# -> 6 server SSL_read -> 5, "hello"
# -> 6 second record carries "world": header 17 03 03 00 16
# -> 6 seq 1, nonce 2fc259f2c02299210525ff40, B0 flags 0x7a
# -> 6 ccm::decrypt(n = 12, t = 16) -> ok, P = 776f726c6417, == "world" || 17: yes
# -> 6 server SSL_read -> 5, "world"
# -> checks: 22, passed: 22
```

</details>

Output cho thấy:

- **Thương lượng.** Client chỉ đề nghị `TLS_AES_128_CCM_SHA256`, còn server giữ danh sách mặc định. Hai bên không có suite chung, nên server báo `no shared cipher` và gửi alert 40 (handshake_failure). Ở phần 2, server bật hai suite CCM và client chỉ đề nghị `TLS_AES_128_CCM_8_SHA256`, nên handshake thành công với suite `0x1305`. Phần 6 lặp lại với `TLS_AES_128_CCM_SHA256` (`0x1304`).
- **Record.** Client gửi bốn record: ClientHello (loại 22, 216 byte), ChangeCipherSpec của chế độ tương thích với middlebox (loại 20, 1 byte), Finished đã mã hóa (loại 23, 45 byte) và record mang "hello" (loại 23, 14 byte). Output in loại record ở dạng thập lục phân: 16, 14 và 17. Mỗi độ dài là giá trị trường độ dài của header, không tính 5 byte header.
- **Finished.** Record 3 giải mã được bằng khóa và `iv` suy ra từ `CLIENT_HANDSHAKE_TRAFFIC_SECRET`, với số thứ tự 0. Bản rõ dài 37 byte. Header handshake chiếm 4 byte: loại `14` (finished) và độ dài `000020` = 32 ([RFC 8446 mục 4](https://www.rfc-editor.org/rfc/rfc8446#section-4)). Tiếp theo là 32 byte `verify_data`, bằng độ dài output của SHA-256 ([mục 4.4.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.4)), rồi byte loại nội dung `16` (handshake) ([mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2)). Cộng tag thì phần mã hóa dài $37 + 8 = 45$ byte, hay $37 + 16 = 53$ byte với tag 16 byte. `verify_data` giải mã ra trùng giá trị client trả về qua `SSL_get_finished`.
- **Nonce.** Finished dùng khóa handshake, còn "hello" là record đầu tiên dưới khóa application, nên số thứ tự là 0 và nonce bằng `iv`. Record "world" ở phần 6 có số thứ tự 1, nên nonce bằng `iv` với bit thấp nhất của byte cuối bị lật, `41` thành `40`.
- **Giải mã độc lập.** Byte cờ của $B_0$ là `0x5a` với tag 8 byte: Adata = 1, $(8-2)/2 = 3$ và $q - 1 = 2$. Với tag 16 byte, byte cờ là `0x7a`. `ccm::decrypt` qua được bước kiểm tag và trả `68656c6c6f17`, tức "hello" nối byte loại `0x17`. Tag khớp cũng xác nhận khóa và `iv` suy ra đúng.
- **Record bị sửa.** Lật một bit của byte mã đầu tiên thì server từ chối record và gửi alert 20 (bad_record_mac), như [RFC 8446 mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2) đòi. Hàng lỗi có hai mục: `cipher operation failed` từ provider CCM, rồi `decryption failed or bad record mac` từ tầng record.

Bảng dưới đây chia record "hello" của phần 4 theo trường. Phần mã hóa dài $6 + 8 = 14$ byte, đúng giá trị `0e` của trường độ dài:

<div align="center">

| Offset | Độ dài | Trường | Giá trị ở phần 4 | Bên nhận dùng thế nào |
|---:|---:|:---|:---|:---|
| 0 | 5 byte | Header | `17 03 03 00 0e` | Loại 23, phiên bản `0303`, độ dài 14; cũng là AAD |
| 5 | 6 byte | $C$ | `5dd13f7b4816` | Giải mã ra "hello" nối byte loại `17` |
| 11 | 8 byte | $U$ | `86a10987807df158` | Tag đã che, so với tag tính lại |

</div>

Với tag 16 byte ở phần 6, $U$ chiếm offset 11 tới 26, và trường độ dài là `16`, tức $6 + 16 = 22$. Cấu trúc chung của record nằm ở [record.md](../../../network/application/tls/record/record.md) mục 3.

Với TLS 1.2, OpenSSL có 20 suite CCM: bốn suite, khóa AES 128 hay 256 bit và tag 16 hay 8 byte, cho mỗi cách trao đổi khóa RSA, DHE-RSA, ECDHE-ECDSA, PSK và DHE-PSK. Cả 20 suite đều mang cờ `SSL_NOT_DEFAULT` ([s3_lib.c dòng 629-942](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L629-L942)), nên `DEFAULT` không có suite nào. Tùy chọn `-s` chỉ in các suite "consistent with the security level, and minimum and maximum protocol version", và ghi rõ "PSK and SRP ciphers are not enabled by default: they require -psk or -srp to enable them" ([openssl-ciphers(1)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man1/openssl-ciphers.pod.in#L45-L52)). Vì vậy `ALL` chỉ còn 12 suite, và thêm `-psk` thì đủ 20. Hạ mức bảo mật bằng `@SECLEVEL=0` vẫn cho 12, nên mức bảo mật không loại suite nào.

Khóa và secret ngẫu nhiên ở mỗi lần chạy, nên chạy lại chương trình ra các giá trị hex khác. Các độ dài, byte cờ và kết quả kiểm thì không đổi.

### 10.2. TLS 1.2

[RFC 6655 mục 3](https://www.rfc-editor.org/rfc/rfc6655#section-3) định nghĩa các suite AES-CCM cho TLS 1.2, như `TLS_RSA_WITH_AES_128_CCM` `{0xC0,0x9C}` và `TLS_RSA_WITH_AES_128_CCM_8` `{0xC0,0xA0}`. Nonce 12 byte gồm hai phần:

<div align="center">

| Phần | Độ dài | Nguồn |
|:---|---:|:---|
| `salt` | 4 byte | `client_write_IV` hay `server_write_IV`, sinh trong handshake, không gửi đi |
| `nonce_explicit` | 8 byte | Bên gửi chọn và gửi ở đầu mỗi record; "MAY be the 64-bit sequence number" |

</div>

Đây đúng là cách dựng nonce của GCM trong TLS 1.2 ([aes-gcm.md](../aes-gcm/aes-gcm.md) mục 12.2). Record mang thêm 8 byte `nonce_explicit`, nên mỗi record dài hơn bản rõ $8 + t$ byte.

AAD là AAD chung của mọi AEAD trong TLS 1.2: `seq_num || type || version || length`, với `length` là độ dài bản rõ ([RFC 5246 mục 6.2.3.3](https://www.rfc-editor.org/rfc/rfc5246#section-6.2.3.3)). Bốn trường dài 8, 1, 2 và 2 byte, nên $a = 13$. Phần mã hóa của $a$ dài 2 byte, nên $B_1 = [13]_{16} \,\|\, \mathrm{AAD} \,\|\, 0$ vừa đúng một block.

### 10.3. Ngoài TLS

Rogaway liệt kê nơi CCM được dùng: "802.11 (Wi-Fi networks), 802.15.4 (Low-Rate Wireless Personal Area Networks) (ZigBee), IPSec’s ESP (RFC 4309), CMS (RFC 5084), and IKEv2 (RFC 5282)" ([Evaluation of Some Blockcipher Modes of Operation, mục 11.1](https://web.cs.ucdavis.edu/~rogaway/papers/modes.pdf#page=123)). Trong IPsec ESP, nonce dài 11 byte, gồm 3 byte `salt` và 8 byte IV, nên $q = 4$ ([RFC 4309 mục 4](https://www.rfc-editor.org/rfc/rfc4309#section-4)). RFC 4309 chỉ cho tag 8, 12 hay 16 byte: 8 và 16 byte là bắt buộc (MUST), 12 byte là tùy chọn (MAY) ([mục 2](https://www.rfc-editor.org/rfc/rfc4309#section-2), [mục 3.3](https://www.rfc-editor.org/rfc/rfc4309#section-3.3)). Mục 2 của RFC cũng cảnh báo: "reuse of the same IV value with the same key is catastrophic".

## 11. Sai lầm thường gặp

- **Không gọi `EVP_CTRL_AEAD_SET_IVLEN`.** OpenSSL dùng nonce 7 byte theo mặc định và lặng lẽ bỏ 5 byte cuối của nonce 12 byte. Hai nonce chỉ khác nhau ở phần bị bỏ cho cùng keystream (mục 6.2).
- **Đặt độ dài nonce hay tag sau khóa.** Lệnh vẫn trả 1, nhưng OpenSSL tính với tham số cũ (mục 6.2).
- **Chia AAD thành nhiều lần update như GCM.** Mỗi lần gọi bắt đầu lại CBC-MAC từ $B_0$, nên tag chỉ xác thực phần AAD gửi sau cùng (mục 6.2).
- **Kiểm tag bằng `EVP_DecryptFinal_ex` như GCM.** Với CCM, kết quả nằm ở `EVP_DecryptUpdate` mang dữ liệu. Bỏ lệnh đó hay truyền `in = NULL`, kể cả khi payload rỗng, thì tag giả được nhận (mục 6.2).
- **Dùng bản rõ trước khi biết kết quả kiểm.** CCM buộc bên nhận giải mã trước khi kiểm. Bản rõ của message có tag sai phải bị xóa, không được trả ra hay ghi log (mục 6.1).
- **Làm đúng nguyên văn bước 1 của SP 800-38C mục 6.2.** Bản cài như vậy từ chối message hợp lệ có payload rỗng (mục 6.1, 7.2).
- **Chỉ kiểm bằng bộ CAVP.** CAVP không có AAD dài từ 65280 byte, nên không bắt lỗi mã hóa độ dài AAD (mục 7.2).
- **Nhận nhiều độ dài tag với cùng một khóa.** Kẻ tấn công thử ở độ dài ngắn nhất, và có thể đổi message theo ý mình (mục 8.2).
- **Dùng CCM_8 khi kẻ tấn công thử được nhiều lần**, như trong DTLS (mục 8.2).
- **Lặp nonce.** Người quan sát đọc được XOR của hai bản rõ, và biết khi nào hai message giống nhau (mục 8.4).

## 12. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Mục | Giá trị |
|:---|:---|
| Cấu trúc | CTR cho bản rõ, CBC-MAC trên bản rõ, cùng một khóa |
| Tham số | $n \in \{7, \ldots, 13\}$, $q = 15 - n$, $t \in \{4, 6, \ldots, 16\}$, $p < 2^{8q}$ |
| Byte cờ của $B_0$ | $64 \cdot \mathit{Adata} + 8 \cdot (t-2)/2 + (q-1)$ |
| $B_0$ | cờ, $N$, $[p]_{8q}$ |
| Độ dài AAD | $[a]_{16}$; `ff fe` và $[a]_{32}$ từ $a = 65280$; `ff ff` và $[a]_{64}$ từ $a = 2^{32}$ |
| CBC-MAC | $Y_0 = E_K(B_0)$, $Y_i = E_K(B_i \oplus Y_{i-1})$, $T = \mathrm{MSB}_{8t}(Y_r)$ |
| Counter block | $\mathit{Ctr}_i$ = cờ $q - 1$, $N$, $[i]_{8q}$; dữ liệu dùng $S_1, S_2, \ldots$ |
| Tag gửi đi | $U = T \oplus \mathrm{MSB}_{8t}(E_K(\mathit{Ctr}_0))$ |
| Số lần AES | $(r + 1) + (m + 1)$, với $m = \lceil p/16 \rceil$ |
| Bên nhận | Giải mã, tính lại MAC trên bản rõ, so hết $t$ byte, sai thì xóa bản rõ |
| TLS 1.3 | $n = 12$, $q = 3$, $t$ = 16 (`0x1304`) hay 8 (`0x1305`); OpenSSL không bật sẵn |
| OpenSSL EVP | IVLEN và TAG trước khóa; độ dài trước AAD; AAD và payload mỗi thứ một lần update; kết quả kiểm ở update |
| Tốc độ (P-core) | 33.8 chu kỳ mỗi block, bằng mã hóa CBC, gấp 3.42 lần GCM; thêm khoảng 700 chu kỳ mỗi message qua EVP |
| Giới hạn | $2^{61}$ lần gọi AES mỗi khóa; QUIC: $2^{21.5}$ packet mỗi khóa |

</div>

## 13. Nguồn tham khảo

- M. Dworkin, NIST SP 800-38C, *Recommendation for Block Cipher Modes of Operation: The CCM Mode for Authentication and Confidentiality*, 2004, bản cập nhật 20/7/2007, mục 5.1-5.4, 6.1, 6.2, phụ lục A, B, C. [nvlpubs.nist.gov](https://nvlpubs.nist.gov/nistpubs/Legacy/SP/nistspecialpublication800-38c.pdf)
- D. Whiting, R. Housley, N. Ferguson, RFC 3610, *Counter with CBC-MAC (CCM)*, 2003, mục 2, 2.1-2.3, 2.6, 4, 6, 8. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3610)
- D. McGrew, RFC 5116, *An Interface and Algorithms for Authenticated Encryption*, 2008, mục 5.1.1, 5.3, 5.3.1, 5.4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5116)
- D. McGrew, D. Bailey, RFC 6655, *AES-CCM Cipher Suites for Transport Layer Security (TLS)*, 2012, mục 3, 6.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6655)
- T. Dierks, E. Rescorla, RFC 5246, *The Transport Layer Security (TLS) Protocol Version 1.2*, 2008, mục 6.2.3.3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5246)
- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018, mục 4, 4.4.4, 5.2, 5.3, 5.4, 5.5, 9.1, phụ lục B.4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- M. Thomson, S. Turner, RFC 9001, *Using TLS to Secure QUIC*, 2021, mục 5.3, 6.6, phụ lục B, B.2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9001)
- E. Rescorla, H. Tschofenig, N. Modadugu, RFC 9147, *The Datagram Transport Layer Security (DTLS) Protocol Version 1.3*, 2022, mục 4.5.2, 4.5.3, phụ lục B.3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9147)
- R. Housley, RFC 4309, *Using Advanced Encryption Standard (AES) CCM Mode with IPsec Encapsulating Security Payload (ESP)*, 2005, mục 2, 3.3, 4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4309)
- IANA, *Transport Layer Security (TLS) Parameters*, bảng TLS Cipher Suites, đọc ngày 17/11/2026. [iana.org](https://www.iana.org/assignments/tls-parameters/tls-parameters.xhtml#tls-parameters-4)
- NIST CAVP, *CCM Test Vectors* (CAVS 11.0, 2011) và L. Bassham, *The CCM Validation System (CCMVS)*, 2012, mục 6. [csrc.nist.gov, vector](https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/mac/ccmtestvectors.zip), [csrc.nist.gov, CCMVS](https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/mac/CCMVS.pdf)
- M. Bellare, J. Kilian, P. Rogaway, *The Security of the Cipher Block Chaining Message Authentication Code*, Journal of Computer and System Sciences 61(3), 2000, trang 366 và 395. [cseweb.ucsd.edu](https://cseweb.ucsd.edu/~mihir/papers/cbc.pdf)
- P. Rogaway, D. Wagner, *A Critique of CCM*, 2003, mục 3.1 và 3.4. [web.cs.ucdavis.edu](https://web.cs.ucdavis.edu/~rogaway/papers/ccm.pdf)
- P. Rogaway, *Evaluation of Some Blockcipher Modes of Operation*, 2011, chương 11 về CCM. [web.cs.ucdavis.edu](https://web.cs.ucdavis.edu/~rogaway/papers/modes.pdf)
- J. Jonsson, *On the Security of CTR + CBC-MAC*, SAC 2002, định lý 1 và 2, dẫn lại qua RFC 9001 phụ lục B.2. [doi.org](https://doi.org/10.1007/3-540-36492-7_7)
- OpenSSL 3.0.2 (tag `openssl-3.0.2`, 2022), mã nguồn: [crypto/modes/ccm128.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/modes/ccm128.c), [providers/implementations/ciphers/ciphercommon_ccm.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_ccm.c), [ciphercommon_ccm_hw.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/ciphercommon_ccm_hw.c), [cipher_aes_ccm.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_ccm.c), [cipher_aes_ccm_hw.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/ciphers/cipher_aes_ccm_hw.c), [crypto/aes/asm/aesni-x86_64.pl](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/aes/asm/aesni-x86_64.pl), [ssl/record/ssl3_record_tls13.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record_tls13.c), [ssl/tls13_enc.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c), [ssl/ssl_ciph.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_ciph.c), [ssl/s3_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c).
- OpenSSL 3.0, man page [EVP_EncryptInit(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/EVP_EncryptInit.pod), phần CCM Mode, và [openssl-ciphers(1)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man1/openssl-ciphers.pod.in).
