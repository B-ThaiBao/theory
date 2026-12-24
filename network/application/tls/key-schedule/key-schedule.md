# Key schedule của TLS 1.3 (TLS 1.3 key schedule)

> Đọc sau [handshake.md](../handshake/handshake.md) và [hkdf.md](../../../../security/kdf/hkdf/hkdf.md). Note handshake nói hai bên trao đổi khóa và xác thực nhau thế nào. Note hkdf nói hai bước Extract và Expand. Note này nói TLS 1.3 ghép các bước đó thành key schedule ra sao. Nó chỉ ra secret nào sinh từ PSK và từ bí mật chung của lần trao đổi khóa, với nhãn và transcript nào, và mỗi bên tính chúng lúc nào. PSK (pre-shared key) là khóa hai bên đã có trước handshake: do cấu hình sẵn, hoặc sinh từ ticket của một kết nối trước ([resumption.md](../resumption/resumption.md) mục 2, mục 7 của note này). Note cũng giải thích vì sao vài dòng key log đủ để giải mã cả kết nối. Transcript và Finished nằm ở [message.md](../message/message.md) mục 4 và [authentication.md](../message/authentication/authentication.md) mục 4.
>
> Điều đáng ngạc nhiên nhất: một client tự viết, chỉ gồm key schedule này cùng HMAC, SHA-256 và AES-GCM, hoàn tất được handshake với `openssl s_server` và tải được trang web (mục 7.4). Cũng đáng ngạc nhiên: sáu lỗi khác nhau, từ thiếu tiền tố `tls13 ` tới sai một bit của PSK, đều bị server bắt ngay ở ClientHello với cùng một alert. Lý do là binder của PSK chạy qua gần đủ key schedule (mục 9).
>
> Note dẫn RFC 9846 (7/2026), bản thay RFC 8446. Phép tính và nhãn của key schedule không đổi. RFC 9846 chỉ nói rõ thêm hàm băm nào dùng cho binder của PSK và cho `message_hash` sau HelloRetryRequest ([RFC 9846 mục 1.2](https://www.rfc-editor.org/rfc/rfc9846#section-1.2)). Mục 7.2 của note này nói về hai điểm đó. Chương 4 được đánh số lại, ví dụ Finished từ mục 4.4.4 thành mục 4.5.3. OpenSSL 3.0.2 cài đặt theo RFC 8446 và dùng tên secret của RFC đó (mục 3).
>
> Số đo lấy trên Ubuntu 22.04 (kernel 6.8), OpenSSL 3.0.2 (gói Ubuntu 3.0.2-0ubuntu1.30), curl 7.81, g++ 11.4 và CPU Intel Core Ultra 7 165H. Các chương trình dùng [code/key_schedule.hpp](code/key_schedule.hpp), gồm HKDF-Expand-Label và Derive-Secret dựng trên HMAC của libcrypto, và [code/rfc8448.hpp](code/rfc8448.hpp), đọc các giá trị in trong RFC 8448. Chương trình nào include hai file này thì lưu cạnh `key-schedule.md`, vì đường dẫn include là tương đối.

## 1. Ý chính cần nắm

> Key schedule nối ba lần HKDF-Extract thành một chuỗi: Early Secret, Handshake Secret, Master Secret. PSK vào đầu chuỗi, bí mật chung Z của lần trao đổi khóa (EC)DHE vào giữa, và đầu vào nào không có thì thay bằng Hash.length byte 0. Từ mỗi secret của chuỗi, Derive-Secret sinh các secret con. Mỗi secret con có nhãn riêng và gắn với bản băm transcript tới một thông điệp định sẵn. Từ mỗi traffic secret, HKDF-Expand-Label sinh key và IV của record. Mọi bước là HMAC với hàm băm của cipher suite, trừ binder của PSK: client tính binder trước khi biết server chọn cipher suite nào, nên binder dùng hàm băm gắn với PSK.

- **Là gì**: thuật toán sinh khóa của TLS 1.3 ở [RFC 9846 mục 7](https://www.rfc-editor.org/rfc/rfc9846#section-7), dựng trên HKDF ([hkdf.md](../../../../security/kdf/hkdf/hkdf.md)).
- **Để làm gì**: biến PSK và bí mật chung Z thành nhiều khóa độc lập. Mỗi khóa dùng cho đúng một chiều, một giai đoạn và một việc, và gắn với đúng handshake đã sinh ra nó.
- **Vì sao cần hiểu cơ chế**: tự cài đặt hay debug một TLS stack, đọc key log, hay dùng exporter đều cần biết secret nào sinh từ đâu và lúc nào. Exporter là khóa mà TLS dẫn ra cho một giao thức khác (mục 8). Đánh giá PSK và 0-RTT an toàn tới đâu cũng cần điều đó. 0-RTT là dữ liệu client gửi ngay sau ClientHello, mã hóa bằng khóa sinh từ PSK, trước khi handshake xong (mục 7.3).

## 2. HKDF trong TLS 1.3

Key schedule có ba tầng, và hình ở mục 3 vẽ cả ba. Tầng trên là chuỗi ba secret Early, Handshake và Master, nối nhau bằng HKDF-Extract. Tầng giữa là Derive-Secret: từ mỗi secret của chuỗi, nó sinh các secret con, mỗi secret con một nhãn như `c hs traffic` hay `derived`. Tầng dưới là HKDF-Expand-Label: từ mỗi traffic secret, nó sinh key và IV của record. Mục này nói hai hàm của tầng giữa và tầng dưới, Derive-Secret và HKDF-Expand-Label. Mỗi nhãn nhắc tới ở đây là tên một ô trong hình ở mục 3.

TLS 1.3 sinh mọi secret bằng HKDF, với hàm băm của cipher suite: SHA-256 cho TLS_AES_128_GCM_SHA256, SHA-384 cho TLS_AES_256_GCM_SHA384 ([RFC 9846 phụ lục B.4](https://www.rfc-editor.org/rfc/rfc9846#appendix-B.4), [sha256.md](../../../../security/hash/sha/sha256/sha256.md), [sha384.md](../../../../security/hash/sha/sha384/sha384.md)). Phần client tính trước khi biết suite, gồm Early Secret, binder và khóa 0-RTT, dùng hàm băm gắn với PSK. Server chỉ nhận PSK có cùng hàm băm với suite nó chọn, nên khi PSK được nhận thì hai hàm băm trùng nhau (mục 7.1). HKDF-Extract(salt, IKM) là một lần HMAC với salt làm khóa ([RFC 5869 mục 2.2](https://www.rfc-editor.org/rfc/rfc5869#section-2.2), [hkdf.md](../../../../security/kdf/hkdf/hkdf.md) mục 3). HKDF-Expand(PRK, info, L) nối các khối $T(i) = \mathrm{HMAC}(\mathrm{PRK}, T(i-1) \,\|\, \mathrm{info} \,\|\, i)$ rồi giữ $L$ byte đầu ([RFC 5869 mục 2.3](https://www.rfc-editor.org/rfc/rfc5869#section-2.3), [hkdf.md](../../../../security/kdf/hkdf/hkdf.md) mục 4.1). Mọi secret, key và IV của key schedule dài tối đa Hash.length byte, nên mỗi lần Expand chỉ là một HMAC, vì $N = \lceil L / \mathrm{HashLen} \rceil = 1$ ([hkdf.md](../../../../security/kdf/hkdf/hkdf.md) mục 4.1). Chỉ exporter cho ứng dụng chọn độ dài lớn hơn (mục 8).

TLS dùng thẳng HKDF-Extract, nhưng không gọi thẳng HKDF-Expand. Mọi lần Expand đi qua HKDF-Expand-Label, với `info` là một cấu trúc cố định gọi là HkdfLabel.

### 2.1. HKDF-Expand-Label và HkdfLabel

HKDF-Expand-Label thêm tiền tố `tls13 ` vào nhãn, rồi ghép độ dài cần sinh, nhãn và context thành `info` ([RFC 9846 mục 7.1](https://www.rfc-editor.org/rfc/rfc9846#section-7.1)):

$$
\begin{aligned}
&\mathrm{HKDFExpandLabel}(\mathrm{Secret}, \mathrm{Label}, \mathrm{Context}, \mathrm{Length}) = \mathrm{HKDFExpand}(\mathrm{Secret}, \mathrm{HkdfLabel}, \mathrm{Length}) \\
&\texttt{struct \{} \\
&\quad \texttt{uint16 length = Length;} \\
&\quad \texttt{opaque label}\langle 7..255 \rangle\texttt{ = "tls13 " + Label;} \\
&\quad \texttt{opaque context}\langle 0..255 \rangle\texttt{ = Context;} \\
&\texttt{\} HkdfLabel;}
\end{aligned}
$$

Trong cú pháp của TLS, `opaque label<7..255>` là một chuỗi byte có một byte độ dài đứng trước, và độ dài đó phải nằm trong khoảng 7 tới 255. Bảng dưới tách HkdfLabel của `c hs traffic` trong handshake của RFC 8448, theo output của chương trình ở mục 4.1:

<div align="center">

| Offset | Độ dài | Trường | Giá trị | Ý nghĩa |
|---:|---:|:---|:---|:---|
| 0 | 2 | `length` | `00 20` | Cần sinh 32 byte, bằng Hash.length của SHA-256 |
| 2 | 1 | Độ dài nhãn | `12` | 18 byte |
| 3 | 18 | `label` | `tls13 c hs traffic` | Tiền tố `tls13 ` và nhãn `c hs traffic`, ASCII, không có byte NUL cuối |
| 21 | 1 | Độ dài context | `20` | 32 byte |
| 22 | 32 | `context` | `86 0c 06 ed ... f0 e1 ca d8` | SHA-256 của ClientHello và ServerHello |

</div>

Với nhãn `key` và độ dài 16 byte, context rỗng. HkdfLabel khi đó chỉ dài 13 byte: `00 10`, `09`, 9 byte `tls13 key`, rồi `00`. Ba quy tắc của cấu trúc này:

- **Độ dài đầu ra nằm trong `info`.** Khóa 16 byte và khóa 32 byte sinh từ cùng secret và cùng nhãn có `info` khác nhau ở byte thứ hai (`10` và `20`). Vì vậy khóa ngắn không phải tiền tố của khóa dài. Với HKDF-Expand thuần và cùng `info` thì ngược lại: khóa 16 byte đúng là 16 byte đầu của khóa 32 byte ([hkdf.md](../../../../security/kdf/hkdf/hkdf.md) mục 4.3). Lab ở mục 8 thấy điều này với exporter.
- **Mỗi trường có byte độ dài riêng.** Nhãn và context không lẫn vào nhau được, khác với `info` ghép không ranh giới ở [hkdf.md](../../../../security/kdf/hkdf/hkdf.md) mục 7.3. Nhãn kể cả tiền tố dài tối đa 255 byte, nên nhãn không kể tiền tố dài 1 tới 249 byte. OpenSSL 3.0.2 kiểm đúng giới hạn 249 đó ([tls13_enc.c dòng 19](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L19), [dòng 53-65](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L53-L65)), và mục 8 chạy ca nhãn 250 byte.
- **Tiền tố tách TLS 1.3 khỏi giao thức khác.** DTLS 1.3 dùng tiền tố `dtls13` để tách khóa của nó khỏi khóa của TLS 1.3 ([RFC 9147 mục 5.9](https://www.rfc-editor.org/rfc/rfc9147#section-5.9)). Tiền tố này không có dấu cách cuối, vì "DTLS" dài hơn "TLS" một chữ. Bỏ dấu cách thì nhãn của DTLS 1.3 dài đúng bằng nhãn của TLS 1.3, và không tốn thêm lần gọi hàm nén nào (mục 2.3). QUIC dùng chính HKDF-Expand-Label của TLS 1.3 với nhãn riêng như `quic key` ([hkdf.md](../../../../security/kdf/hkdf/hkdf.md) mục 6).

OpenSSL 3.0.2 truyền tiền tố `tls13 ` ([tls13_enc.c dòng 21-25](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L21-L25)), nhãn và context cho KDF `TLS13-KDF` của provider. KDF này ghi độ dài 2 byte, rồi tiền tố và nhãn với một byte độ dài chung, rồi context với một byte độ dài ([hkdf.c dòng 543-575](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L543-L575)).

### 2.2. Derive-Secret và transcript

Derive-Secret là HKDF-Expand-Label với context là bản băm transcript ([RFC 9846 mục 7.1](https://www.rfc-editor.org/rfc/rfc9846#section-7.1)):

$$
\mathrm{DeriveSecret}(S, L, M) = \mathrm{HKDFExpandLabel}(S, L, \mathrm{Hash}(M), \mathrm{Hash.length})
$$

Trong công thức, $S$ là secret nguồn, $L$ là nhãn, $M$ là chuỗi các thông điệp handshake, và Hash.length là độ dài đầu ra của hàm băm: 32 byte với SHA-256, 48 byte với SHA-384. Mỗi thông điệp trong $M$ tính cả header handshake 4 byte, gồm loại và độ dài 24 bit, nhưng không tính header record. Các quy tắc còn lại của transcript, như record ChangeCipherSpec không vào transcript, nằm ở [message.md](../message/message.md) mục 4.

Context là chỗ dễ nhầm nhất. Nó có ba dạng. Dạng thứ nhất là bản băm của một chuỗi byte, dài Hash.length kể cả khi chuỗi đó rỗng. Dạng thứ hai là chuỗi rỗng, dài 0. Dạng thứ ba là `ticket_nonce` dùng nguyên. Bảng dưới ghi dạng của từng lời gọi:

<div align="center">

| Lời gọi | Context | Độ dài với SHA-256 |
|:---|:---|---:|
| Derive-Secret với transcript, như `c hs traffic` | Hash(ClientHello..ServerHello) | 32 byte |
| Derive-Secret với $M$ rỗng: `derived`, `ext binder`, `res binder`, tầng trong của exporter | Hash(""), tức `e3 b0 c4 42 ... 78 52 b8 55` | 32 byte |
| HKDF-Expand-Label cho `key`, `iv`, `finished`, `traffic upd` | Rỗng | 0 |
| HKDF-Expand-Label cho `resumption` | `ticket_nonce` của NewSessionTicket (mục 7.1) | 0 tới 255 byte |
| HKDF-Expand-Label cho `exporter` | Hash(context của ứng dụng) (mục 8) | 32 byte |

</div>

Derive-Secret với $M$ rỗng vẫn có context dài Hash.length, vì bản băm của chuỗi rỗng vẫn là một digest đủ độ dài ([sha256.md](../../../../security/hash/sha/sha256/sha256.md) mục 7.1 có giá trị `e3b0c442...`). HKDF-Expand-Label với context `""` thì có context dài 0. Với nhãn `derived`, hai cách hiểu `""` này cho hai HkdfLabel dài 49 và 17 byte. Hiểu sai một trong hai không gây lỗi nào tại chỗ, chỉ cho khóa sai (mục 9).

Điểm cuối transcript của từng secret ghi trong hình ở mục 3. Bảng ở [message.md](../message/message.md) mục 4 ghi độ dài transcript của từng giá trị ở một lab, kể cả chữ ký CertificateVerify và Finished. Sau HelloRetryRequest, ClientHello đầu được thay bằng thông điệp tổng hợp `message_hash` gồm loại `fe`, độ dài 3 byte `00 00` Hash.length (`00 00 20` với SHA-256), rồi Hash(ClientHello1) ([RFC 9846 mục 4.1](https://www.rfc-editor.org/rfc/rfc9846#section-4.1)). Hash ở đây là hàm băm của cipher suite mà HelloRetryRequest đã chọn ([RFC 9846 mục 4.3.11.2](https://www.rfc-editor.org/rfc/rfc9846#section-4.3.11.2)). Mục 4.2 tính lại các secret của một handshake như vậy.

Transcript đi vào mọi traffic secret. Vì vậy một byte của ClientHello hay ServerHello bị sửa trên đường làm hai bên tính ra hai bộ khóa handshake khác nhau. [authentication.md](../message/authentication/authentication.md) mục 5 cho thấy bên nào phát hiện, ở thông điệp nào, và với alert gì.

### 2.3. Độ dài nhãn

RFC 9846 mục 7.1 ghi rằng với các hàm băm thông dụng, nhãn dài hơn 12 ký tự cần thêm một lần lặp của hàm băm (hash iteration). Mọi nhãn của RFC được chọn để không vượt giới hạn này. Một lần lặp ở đây là một lần gọi hàm nén, mỗi lần xử lý một block. RFC không nói con số 12 tính theo phép nào. Phép tính dưới đây cho thấy nó khớp với Derive-Secret dùng SHA-256.

Lần băm trong của HMAC băm khối $K_0 \oplus \mathrm{ipad}$ 64 byte rồi tới message ([hmac.md](../../../../security/hash/hmac/hmac.md) mục 3.2). Với Derive-Secret, message của $T(1)$ là HkdfLabel cộng byte đếm, và padding của SHA-256 cần ít nhất 9 byte ([sha256.md](../../../../security/hash/sha/sha256/sha256.md) mục 3). Lần băm trong vừa đúng hai block 64 byte khi:

$$
64 + (2 + 1 + 6 + n + 1 + 32) + 1 + 9 \le 128 \Leftrightarrow n \le 12
$$

Ở đây $n$ là độ dài nhãn không kể `tls13 `, và 32 là độ dài context, tức một bản băm transcript. `c hs traffic`, `s ap traffic` và `e exp master` dài đúng 12 ký tự. Nhãn 13 ký tự làm lần băm trong cần ba block. Mỗi lần Derive-Secret khi đó tốn 5 lần gọi hàm nén thay vì 4, kể cả 2 lần của lần băm ngoài. [hkdf.md](../../../../security/kdf/hkdf/hkdf.md) mục 8 đếm các lần gọi này trong OpenSSL. Với SHA-384, block dài 128 byte, padding cần ít nhất 17 byte và context dài 48 byte ([sha384.md](../../../../security/hash/sha/sha384/sha384.md) mục 3). Giới hạn khi đó là $128 + (2 + 1 + 6 + n + 1 + 48) + 1 + 17 \le 256$, tức $n \le 52$.

## 3. Chuỗi secret

Hình dưới là key schedule đầy đủ, kèm nhãn của từng secret trong file key log (mục 5). Cột thứ hai là ba secret của chuỗi, cột thứ ba là các secret con cùng transcript của chúng:

<p align="center">
  <img src="images/key_schedule.svg" alt="Sơ đồ key schedule. Cột trái là ba đầu vào: PSK, hay 0 khi không có PSK; bí mật chung Z của lần trao đổi khóa (EC)DHE, hay 0 với psk_ke; và 0, tức Hash.length byte 0. Mỗi đầu vào là IKM của một HKDF-Extract: Early Secret với salt 0, Handshake Secret, Master Secret, xếp từ trên xuống. Giữa hai secret liên tiếp là mũi tên xuống, salt bằng Derive-Secret của secret trên với nhãn derived và transcript rỗng. Cột phải là các Derive-Secret. Từ Early Secret: ext binder hay res binder ra binder_key, transcript rỗng, không ghi vào key log; c e traffic, transcript ClientHello, nhãn CLIENT_EARLY_TRAFFIC_SECRET; e exp master, transcript ClientHello, nhãn EARLY_EXPORTER_SECRET. Từ Handshake Secret: c hs traffic và s hs traffic, transcript ClientHello tới ServerHello, nhãn CLIENT_HANDSHAKE_TRAFFIC_SECRET và SERVER_HANDSHAKE_TRAFFIC_SECRET. Từ Master Secret: c ap traffic, s ap traffic và exp master, transcript tới Finished của server, nhãn CLIENT_TRAFFIC_SECRET_0, SERVER_TRAFFIC_SECRET_0 và EXPORTER_SECRET; res master, transcript tới Finished của client, không ghi vào key log. Dòng phụ trên cột phải: mỗi traffic secret sinh tiếp key và iv, secret handshake sinh thêm finished_key. Chú thích màu: đầu vào, secret chính, khóa handshake, khóa dữ liệu, exporter, PSK và binder.">
</p>

Ba secret của chuỗi tính như sau ([RFC 9846 mục 7.1](https://www.rfc-editor.org/rfc/rfc9846#section-7.1)). Ở mọi chỗ, "0" là chuỗi Hash.length byte 0.

1. **Early Secret = HKDF-Extract(0, PSK).** Không có PSK thì PSK được thay bằng 0, và bước này vẫn được tính. Early Secret khi đó là một hằng số của hàm băm: `33ad0a1c...` với SHA-256, giá trị mà chương trình ở mục 4.1 và mục 4.2 đều in ra. Ba nhánh của Early Secret chỉ có nghĩa khi có PSK. binder_key sinh ra binder, giá trị chứng minh client giữ PSK (mục 7.2). `c e traffic` sinh khóa cho dữ liệu 0-RTT. `e exp master` là secret của early exporter, exporter dùng được ngay khi có 0-RTT (mục 7.3, mục 8).
2. **Handshake Secret = HKDF-Extract(Derive-Secret(Early Secret, "derived", ""), Z).** Z là bí mật chung của lần trao đổi khóa. Z dài 32 byte với X25519 và 56 byte với X448 ([RFC 7748 mục 5](https://www.rfc-editor.org/rfc/rfc7748#section-5)). Với secp256r1, Z là tọa độ x 32 byte của điểm chung, giữ cả byte 0 ở đầu ([RFC 9846 mục 7.4.2](https://www.rfc-editor.org/rfc/rfc9846#section-7.4.2)). Với nhóm ffdhe, Z được đệm byte 0 tới độ dài của số nguyên tố ([RFC 9846 mục 7.4.1](https://www.rfc-editor.org/rfc/rfc9846#section-7.4.1)). Cách tính Z nằm ở [ecdh.md](../../../../security/key-exchange/ecdh/ecdh.md) mục 5 với P-256, mục 6 với X25519 và mục 11 với định dạng trong TLS. Vì sao Z phải qua HKDF-Extract chứ không dùng thẳng làm khóa nằm ở [ecdh.md](../../../../security/key-exchange/ecdh/ecdh.md) mục 7. Chế độ `psk_ke` không trao đổi khóa, nên Z là 0 (mục 7.4).
3. **Master Secret = HKDF-Extract(Derive-Secret(Handshake Secret, "derived", ""), 0).** Không có đầu vào mới, nhưng bước Extract vẫn chạy.

Ba secret này chỉ dùng để sinh secret khác, không mã hóa gì. Secret ghi trong key log là các secret con ở cột phải. RFC yêu cầu (SHOULD) xóa một secret ngay khi đã sinh xong mọi giá trị từ nó ([RFC 9846 mục 7.1](https://www.rfc-editor.org/rfc/rfc9846#section-7.1)).

RFC 9846 đổi tên một số secret nhưng giữ nguyên nhãn. Nhãn vẫn chứa chữ `master` để tương thích, dù RFC mới gọi các giá trị đó là "main" ([RFC 9846 mục 7.1](https://www.rfc-editor.org/rfc/rfc9846#section-7.1)). Bảng dưới đối chiếu tên của hai RFC:

<div align="center">

| RFC 8446 và OpenSSL 3.0.2 | RFC 9846 | Nhãn trong HkdfLabel |
|:---|:---|:---|
| (EC)DHE shared secret | asymmetric shared secret | Không có, là IKM |
| Master Secret | Main Secret | Không có, là kết quả Extract |
| `exporter_master_secret` | `exporter_secret` | `exp master` |
| `early_exporter_master_secret` | `early_exporter_secret` | `e exp master` |
| `resumption_master_secret` | `resumption_secret` | `res master` |

</div>

Tên "asymmetric shared secret" bao cả trao đổi khóa kiểu KEM ([RFC 9846 mục 1.2](https://www.rfc-editor.org/rfc/rfc9846#section-1.2)), như trao đổi khóa lai hậu lượng tử ở [ecdhe.md](../../../../security/key-exchange/ecdhe/ecdhe.md) mục 8. Note này dùng tên của RFC 8446, vì OpenSSL 3.0.2, key log và các note khác đều dùng chúng.

Từ mỗi traffic secret, HKDF-Expand-Label sinh `key` và `iv` của record ([RFC 9846 mục 7.3](https://www.rfc-editor.org/rfc/rfc9846#section-7.3)). `finished_key` chỉ sinh từ các secret mà RFC gọi là base key của Finished: hai handshake traffic secret, application traffic secret khi xác thực client sau handshake (post-handshake authentication), và binder_key cho binder ([RFC 9846 mục 4.5](https://www.rfc-editor.org/rfc/rfc9846#section-4.5), [mục 4.5.3](https://www.rfc-editor.org/rfc/rfc9846#section-4.5.3)). `c e traffic` không sinh `finished_key`. Bảng dưới ghi công thức và độ dài của ba giá trị:

<div align="center">

| Giá trị | Công thức | Độ dài | Dùng để |
|:---|:---|:---|:---|
| `key` | `HKDF-Expand-Label(secret, "key", "", key_length)` | Độ dài khóa của AEAD: 16 byte với AES-128-GCM, 32 byte với AES-256-GCM | Khóa AEAD của record ([record.md](../record/record.md) mục 3) |
| `iv` | `HKDF-Expand-Label(secret, "iv", "", iv_length)` | 12 byte | XOR với số thứ tự record để ra nonce |
| `finished_key` | `HKDF-Expand-Label(secret, "finished", "", Hash.length)` | Hash.length: 32 hay 48 byte | Khóa HMAC của Finished ([authentication.md](../message/authentication/authentication.md) mục 4.1) và của binder (mục 7.2) |

</div>

iv_length là số lớn hơn giữa 8 byte và độ dài nonce tối thiểu N_MIN của AEAD ([RFC 9846 mục 5.3](https://www.rfc-editor.org/rfc/rfc9846#section-5.3)). AES-GCM có N_MIN bằng 12 byte, và khóa dài 16 hay 32 byte ([RFC 5116 mục 5.1](https://www.rfc-editor.org/rfc/rfc5116#section-5.1), [mục 5.2](https://www.rfc-editor.org/rfc/rfc5116#section-5.2)).

Mỗi chiều và mỗi giai đoạn có khóa riêng ([RFC 9846 mục 7.3](https://www.rfc-editor.org/rfc/rfc9846#section-7.3)). Dữ liệu 0-RTT và EndOfEarlyData, thông điệp client gửi để báo hết dữ liệu 0-RTT, dùng khóa từ `c e traffic`. Handshake dùng khóa từ `c hs traffic` hay `s hs traffic`. Dữ liệu sau handshake dùng khóa từ `c ap traffic` hay `s ap traffic`. Mỗi lần đổi khóa, số thứ tự record của chiều đó quay về 0 ([RFC 9846 mục 5.3](https://www.rfc-editor.org/rfc/rfc9846#section-5.3)). KeyUpdate sinh application traffic secret kế tiếp bằng `HKDF-Expand-Label(secret_N, "traffic upd", "", Hash.length)` ([RFC 9846 mục 7.2](https://www.rfc-editor.org/rfc/rfc9846#section-7.2)), và [record.md](../record/record.md) mục 5 có lab của nó.

Exporter master secret và resumption master secret không mã hóa record nào. Exporter master secret dẫn khóa cho giao thức khác (mục 8). Resumption master secret sinh PSK cho kết nối sau (mục 7.1).

## 4. Kiểm bằng RFC 8448

RFC 8448 in đầy đủ một số handshake TLS 1.3 kèm mọi giá trị trung gian: khóa riêng của hai bên, từng thông điệp, từng secret, và cả `info` của từng lần HKDF-Expand-Label. Các chương trình ở mục này, mục 7.3 và mục 9 đọc thẳng file RFC qua `rfc8448.hpp`, tự tính mọi giá trị bằng `key_schedule.hpp`, rồi so với giá trị RFC in ra. Cả hai handshake ở mục này dùng TLS_AES_128_GCM_SHA256, nên mọi bản băm là SHA-256 và mọi secret dài 32 byte.

### 4.1. Handshake 1-RTT

Chương trình dưới đây tính lại handshake ở [RFC 8448 mục 3](https://www.rfc-editor.org/rfc/rfc8448#section-3). Đầu vào lấy từ RFC là khóa riêng X25519 của client, khóa công khai của server, và các thông điệp từ ClientHello tới CertificateVerify. Hai Finished được tính, không đọc. Cuối output là các trường của ba HkdfLabel:

<details>
<summary>Code</summary>

```cpp
// The TLS 1.3 key schedule (RFC 9846 section 7) recomputed for the 1-RTT
// handshake of RFC 8448 section 3 (TLS_AES_128_GCM_SHA256). Inputs read from
// the RFC text: the client's X25519 private key, the server's X25519 public
// key, and ClientHello, ServerHello, EncryptedExtensions, Certificate and
// CertificateVerify. Both Finished messages are computed here. Each value is
// compared with the one the RFC prints, and so is each HkdfLabel ("info").
//   g++ -std=c++17 -O2 -Wall -Wextra schedule.cpp -o schedule -lcrypto
//   ./schedule rfc8448.txt
#include <cstdio>
#include "code/key_schedule.hpp"
#include "code/rfc8448.hpp"

static const EVP_MD* md = EVP_sha256();

static const char* verdict(bool same) { return same ? "same" : "DIFFERENT"; }

// One line: name, first 8 bytes, and the comparison with FIELD of STEP.
static void show(const rfc8448& rfc, const char* name, const bytes& value, const std::string& step,
                 const std::string& field) {
    printf("%-16s %s  %s as RFC 8448\n", name, hex(value, 8).c_str(), verdict(value == rfc.value(step, field)));
}

// The same, plus the HkdfLabel built here against the RFC's INFO_FIELD.
static void show(const rfc8448& rfc, const char* name, const bytes& value, const std::string& step,
                 const std::string& field, const bytes& info, const std::string& info_field) {
    printf("%-16s %s  %s as RFC 8448, info %s\n", name, hex(value, 8).c_str(),
           verdict(value == rfc.value(step, field)), verdict(info == rfc.value(step, info_field)));
}

// The fields of HkdfLabel: offset, size, bytes.
static void dump_label(const std::string& label, const bytes& context, size_t length) {
    bytes info = hkdf_label(label, context, length);
    size_t n = info[2];
    printf("HkdfLabel(\"%s\", %zu-byte context, %zu): %zu bytes\n", label.c_str(), context.size(), length,
           info.size());
    printf("  off  0  len  2  %s\n", hex(bytes(info.begin(), info.begin() + 2)).c_str());
    printf("  off  2  len  1  %s\n", hex(bytes{info[2]}).c_str());
    printf("  off  3  len %2zu  %s \"tls13 %s\"\n", n, hex(bytes(info.begin() + 3, info.begin() + 3 + n)).c_str(),
           label.c_str());
    printf("  off %2zu  len  1  %s\n", 3 + n, hex(bytes{info[3 + n]}).c_str());
    if (!context.empty()) printf("  off %2zu  len %2zu  %s\n", 4 + n, context.size(), hex(context).c_str());
}

// A handshake message: type, 24-bit length, body.
static bytes message(unsigned char type, const bytes& body) {
    size_t n = body.size();
    return cat(bytes{type, static_cast<unsigned char>(n >> 16), static_cast<unsigned char>(n >> 8),
                     static_cast<unsigned char>(n)},
               body);
}

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    rfc8448 rfc(argv[1]);
    rfc.section("3.  Simple 1-RTT Handshake");

    const std::string derived_hs = "derive secret for handshake \"tls13 derived\"";
    const std::string derived_ms = "derive secret for master \"tls13 derived\"";
    const std::string c_hs_step = "derive secret \"tls13 c hs traffic\"";
    const std::string s_hs_step = "derive secret \"tls13 s hs traffic\"";
    const std::string c_ap_step = "derive secret \"tls13 c ap traffic\"";
    const std::string s_ap_step = "derive secret \"tls13 s ap traffic\"";
    const std::string exp_step = "derive secret \"tls13 exp master\"";
    const std::string res_step = "{client}  derive secret \"tls13 res master\":";
    const std::string s_hs_keys = "{server}  derive write traffic keys for handshake data:";
    const std::string c_hs_keys = "{server}  derive read traffic keys for handshake data:";
    const std::string s_ap_keys = "{server}  derive write traffic keys for application data:";
    const std::string c_ap_keys = "{client}  derive write traffic keys for application data:";
    const std::string s_fin_step = "{server}  calculate finished \"tls13 finished\":";
    const std::string c_fin_step = "{client}  calculate finished \"tls13 finished\":";
    const std::string psk_step = "{server}  generate resumption secret \"tls13 resumption\":";

    bytes shared = x25519(rfc.value("{client}  create an ephemeral x25519", "private key"),
                          rfc.value("{server}  create an ephemeral x25519", "public key"));
    bytes ch = rfc.value("construct a ClientHello", "ClientHello");
    bytes sh = rfc.value("construct a ServerHello", "ServerHello");
    bytes ee = rfc.value("construct an EncryptedExtensions", "EncryptedExtensions");
    bytes cert = rfc.value("construct a Certificate handshake", "Certificate");
    bytes cv = rfc.value("construct a CertificateVerify", "CertificateVerify");
    bytes empty_hash = digest(md, {});

    show(rfc, "shared secret", shared, "extract secret \"handshake\"", "IKM");

    // No PSK: salt and IKM are both Hash.length zero bytes.
    bytes early = hkdf_extract(md, zeros(md), zeros(md));
    show(rfc, "early secret", early, "extract secret \"early\"", "secret");
    bytes salt_hs = derive_secret(md, early, "derived", {});
    show(rfc, "derived (hs)", salt_hs, derived_hs, "expanded", hkdf_label("derived", empty_hash, 32), "info");
    bytes hs = hkdf_extract(md, salt_hs, shared);
    show(rfc, "handshake secret", hs, "extract secret \"handshake\"", "secret");

    bytes hello = cat(ch, sh);
    bytes hello_hash = digest(md, hello);
    bytes c_hs = derive_secret(md, hs, "c hs traffic", hello);
    show(rfc, "c hs traffic", c_hs, c_hs_step, "expanded", hkdf_label("c hs traffic", hello_hash, 32), "info");
    bytes s_hs = derive_secret(md, hs, "s hs traffic", hello);
    show(rfc, "s hs traffic", s_hs, s_hs_step, "expanded", hkdf_label("s hs traffic", hello_hash, 32), "info");

    bytes salt_ms = derive_secret(md, hs, "derived", {});
    show(rfc, "derived (ms)", salt_ms, derived_ms, "expanded", hkdf_label("derived", empty_hash, 32), "info");
    bytes master = hkdf_extract(md, salt_ms, zeros(md));
    show(rfc, "master secret", master, "extract secret \"master\"", "secret");

    // Traffic keys: the context is zero-length, not Hash("").
    bytes key_info = hkdf_label("key", {}, 16), iv_info = hkdf_label("iv", {}, 12);
    show(rfc, "s hs key", expand_label(md, s_hs, "key", {}, 16), s_hs_keys, "key expanded", key_info, "key info");
    show(rfc, "s hs iv", expand_label(md, s_hs, "iv", {}, 12), s_hs_keys, "iv expanded", iv_info, "iv info");
    show(rfc, "c hs key", expand_label(md, c_hs, "key", {}, 16), c_hs_keys, "key expanded", key_info, "key info");
    show(rfc, "c hs iv", expand_label(md, c_hs, "iv", {}, 12), c_hs_keys, "iv expanded", iv_info, "iv info");

    // verify_data = HMAC(finished_key, Transcript-Hash(ClientHello..CertificateVerify))
    bytes fin_info = hkdf_label("finished", {}, 32);
    bytes until_cv = cat(cat(cat(hello, ee), cert), cv);
    bytes s_fin = hmac(md, expand_label(md, s_hs, "finished", {}, 32), digest(md, until_cv));
    show(rfc, "s finished", s_fin, s_fin_step, "finished", fin_info, "info");

    bytes until_sf = cat(until_cv, message(20, s_fin));
    bytes sf_hash = digest(md, until_sf);
    bytes c_ap = derive_secret(md, master, "c ap traffic", until_sf);
    show(rfc, "c ap traffic", c_ap, c_ap_step, "expanded", hkdf_label("c ap traffic", sf_hash, 32), "info");
    bytes s_ap = derive_secret(md, master, "s ap traffic", until_sf);
    show(rfc, "s ap traffic", s_ap, s_ap_step, "expanded", hkdf_label("s ap traffic", sf_hash, 32), "info");
    show(rfc, "exp master", derive_secret(md, master, "exp master", until_sf), exp_step, "expanded",
         hkdf_label("exp master", sf_hash, 32), "info");
    show(rfc, "s ap key", expand_label(md, s_ap, "key", {}, 16), s_ap_keys, "key expanded", key_info, "key info");
    show(rfc, "s ap iv", expand_label(md, s_ap, "iv", {}, 12), s_ap_keys, "iv expanded", iv_info, "iv info");
    show(rfc, "c ap key", expand_label(md, c_ap, "key", {}, 16), c_ap_keys, "key expanded", key_info, "key info");
    show(rfc, "c ap iv", expand_label(md, c_ap, "iv", {}, 12), c_ap_keys, "iv expanded", iv_info, "iv info");

    bytes c_fin = hmac(md, expand_label(md, c_hs, "finished", {}, 32), sf_hash);
    show(rfc, "c finished", c_fin, c_fin_step, "finished", fin_info, "info");
    bytes until_cf = cat(until_sf, message(20, c_fin));
    bytes res = derive_secret(md, master, "res master", until_cf);
    show(rfc, "res master", res, res_step, "expanded", hkdf_label("res master", digest(md, until_cf), 32), "info");

    // NewSessionTicket: header (4), lifetime (4), age_add (4), nonce length (1), nonce.
    bytes nst = rfc.value("construct a NewSessionTicket", "NewSessionTicket");
    bytes nonce(nst.begin() + 13, nst.begin() + 13 + nst[12]);
    show(rfc, "ticket PSK", expand_label(md, res, "resumption", nonce, 32), psk_step, "expanded",
         hkdf_label("resumption", nonce, 32), "info");

    dump_label("key", {}, 16);
    dump_label("c hs traffic", hello_hash, 32);
    dump_label("derived", empty_hash, 32);
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s https://www.rfc-editor.org/rfc/rfc8448.txt -o rfc8448.txt
g++ -std=c++17 -O2 -Wall -Wextra schedule.cpp -o schedule -lcrypto
./schedule rfc8448.txt
# -> shared secret    8bd4054fb55b9d63  same as RFC 8448
# -> early secret     33ad0a1c607ec03b  same as RFC 8448
# -> derived (hs)     6f2615a108c702c5  same as RFC 8448, info same
# -> handshake secret 1dc826e93606aa6f  same as RFC 8448
# -> c hs traffic     b3eddb126e067f35  same as RFC 8448, info same
# -> s hs traffic     b67b7d690cc16c4e  same as RFC 8448, info same
# -> derived (ms)     43de77e0c7771385  same as RFC 8448, info same
# -> master secret    18df06843d13a08b  same as RFC 8448
# -> s hs key         3fce516009c21727  same as RFC 8448, info same
# -> s hs iv          5d313eb2671276ee  same as RFC 8448, info same
# -> c hs key         dbfaa693d1762c5b  same as RFC 8448, info same
# -> c hs iv          5bd3c71b836e0b76  same as RFC 8448, info same
# -> s finished       9b9b141d906337fb  same as RFC 8448, info same
# -> c ap traffic     9e40646ce79a7f9d  same as RFC 8448, info same
# -> s ap traffic     a11af9f05531f856  same as RFC 8448, info same
# -> exp master       fe22f881176eda18  same as RFC 8448, info same
# -> s ap key         9f02283b6c9c07ef  same as RFC 8448, info same
# -> s ap iv          cf782b88dd83549a  same as RFC 8448, info same
# -> c ap key         17422dda596ed5d9  same as RFC 8448, info same
# -> c ap iv          5b78923dee085790  same as RFC 8448, info same
# -> c finished       a8ec436d677634ae  same as RFC 8448, info same
# -> res master       7df235f2031d2a05  same as RFC 8448, info same
# -> ticket PSK       4ecd0eb6ec3b4d87  same as RFC 8448, info same
# -> HkdfLabel("key", 0-byte context, 16): 13 bytes
# ->   off  0  len  2  0010
# ->   off  2  len  1  09
# ->   off  3  len  9  746c733133206b6579 "tls13 key"
# ->   off 12  len  1  00
# -> HkdfLabel("c hs traffic", 32-byte context, 32): 54 bytes
# ->   off  0  len  2  0020
# ->   off  2  len  1  12
# ->   off  3  len 18  746c73313320632068732074726166666963 "tls13 c hs traffic"
# ->   off 21  len  1  20
# ->   off 22  len 32  860c06edc07858ee8e78f0e7428c58edd6b43f2ca3e6e95f02ed063cf0e1cad8
# -> HkdfLabel("derived", 32-byte context, 32): 49 bytes
# ->   off  0  len  2  0020
# ->   off  2  len  1  0d
# ->   off  3  len 13  746c7331332064657269766564 "tls13 derived"
# ->   off 16  len  1  20
# ->   off 17  len 32  e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855
```

</details>

- **23 giá trị khớp từng byte, và 19 HkdfLabel khớp `info` mà RFC in ra.** RFC không in `info` cho ba bước Extract và cho bí mật chung, nên bốn dòng đó không có phần `info`. Chương trình so cả giá trị, không chỉ 8 byte in ra.
- **Khóa riêng in trong RFC dùng thẳng được để tính bí mật chung, không cần clamp trước.** RFC 8448 in khóa riêng X25519 trước khi clamp ([erratum 5645](https://www.rfc-editor.org/errata/eid5645)). Clamp là xóa 3 bit thấp của byte đầu, xóa bit cao nhất của byte cuối và đặt bit kế nó. OpenSSL clamp một bản sao của khóa ở mỗi lần nhân vô hướng, như [RFC 7748 mục 5](https://www.rfc-editor.org/rfc/rfc7748#section-5) quy định. Cả ba bản cài đặt phép nhân trong `curve25519.c` đều làm vậy: bản dùng lệnh ADX ([dòng 219-222](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/curve25519.c#L219-L222)), bản 51 bit ([dòng 711-714](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/curve25519.c#L711-L714)) và bản tổng quát ([dòng 4386-4388](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/ec/curve25519.c#L4386-L4388)). Hàm `x25519()` trong `rfc8448.hpp` vì vậy dùng thẳng khóa in trong RFC. [ecdh.md](../../../../security/key-exchange/ecdh/ecdh.md) mục 6.2 giải thích bước clamp này (hàm decodeScalar25519).
- **Ba HkdfLabel cuối output là nguồn của các byte ở mục 2.1.** `key` dài 13 byte vì context rỗng. `derived` dài 49 byte vì context là Hash(""), 32 byte bắt đầu bằng `e3b0c442`.
- **Chỉ một đầu vào là bí mật.** Ngoài khóa riêng X25519, mọi đầu vào của handshake traffic secret đều đi bản rõ trên đường: khóa công khai, ClientHello, ServerHello. Người quan sát có mọi đầu vào trừ bí mật chung, và không tính được bí mật chung từ hai khóa công khai ([ecdh.md](../../../../security/key-exchange/ecdh/ecdh.md) mục 10). Kẻ ở giữa (man-in-the-middle) thay `key_share` bằng khóa của chính nó thì có bí mật chung với từng bên. Nhưng nó không giả được chữ ký CertificateVerify trên transcript chứa `key_share` đó ([authentication.md](../message/authentication/authentication.md) mục 3).
- **Resumption master secret phụ thuộc cả Finished của client**, nên PSK của ticket gắn với toàn bộ handshake này. Dòng `ticket PSK` dùng `ticket_nonce` `00 00` lấy từ NewSessionTicket của RFC (mục 7.1).

### 4.2. HelloRetryRequest

Handshake ở [RFC 8448 mục 5](https://www.rfc-editor.org/rfc/rfc8448#section-5) bắt đầu bằng ClientHello mang khóa X25519, nhưng server chọn P-256 nên trả HelloRetryRequest để đòi khóa P-256. Từ đó transcript bắt đầu bằng `message_hash` thay cho ClientHello đầu (mục 2.2). Chương trình dưới đây dựng `message_hash`, tính bí mật chung P-256 từ khóa riêng của client và khóa công khai của server, rồi tính lại key schedule và so với RFC:

<details>
<summary>Code</summary>

```cpp
// RFC 8448 section 5: a full handshake with a HelloRetryRequest
// (TLS_AES_128_GCM_SHA256, P-256 after the retry). After the retry,
// ClientHello1 enters the transcript as a synthetic message_hash message;
// every value the RFC prints is compared with the value computed here.
//   g++ -std=c++17 -O2 -Wall -Wextra hrr.cpp -o hrr -lcrypto
//   ./hrr rfc8448.txt
#include "code/key_schedule.hpp"
#include "code/rfc8448.hpp"
#include <openssl/core_names.h>
#include <openssl/param_build.h>
#include <cstdio>

static const EVP_MD* md = EVP_sha256();

static void show(const char* what, const bytes& v, const bytes& rfc_value) {
    printf("%-30s %s...  %s\n", what, hex(v, 8).c_str(), v == rfc_value ? "same as RFC 8448" : "DIFFERENT");
}

// A P-256 key from a private scalar, or from an uncompressed public point
static EVP_PKEY* p256(const bytes& priv, const bytes& pub) {
    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    OSSL_PARAM_BLD_push_utf8_string(bld, OSSL_PKEY_PARAM_GROUP_NAME, "P-256", 0);
    BIGNUM* d = BN_bin2bn(priv.data(), priv.size(), nullptr);
    int selection = EVP_PKEY_KEYPAIR;
    if (priv.empty()) {
        OSSL_PARAM_BLD_push_octet_string(bld, OSSL_PKEY_PARAM_PUB_KEY, pub.data(), pub.size());
        selection = EVP_PKEY_PUBLIC_KEY;
    } else {
        OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_PRIV_KEY, d);
    }
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
    EVP_PKEY* key = nullptr;
    EVP_PKEY_fromdata_init(ctx);
    EVP_PKEY_fromdata(ctx, &key, selection, OSSL_PARAM_BLD_to_param(bld));
    return key;
}

// ECDH on P-256: the x coordinate of PRIV * PUB
static bytes ecdh(const bytes& priv, const bytes& pub) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new(p256(priv, {}), nullptr);
    EVP_PKEY_derive_init(ctx);
    EVP_PKEY_derive_set_peer(ctx, p256({}, pub));
    bytes out(32);
    size_t len = out.size();
    EVP_PKEY_derive(ctx, out.data(), &len);
    return out;
}

static bytes finished_msg(const bytes& verify_data) { return cat(bytes{20, 0, 0, 32}, verify_data); }

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    rfc8448 r(argv[1]);
    r.section("5.  HelloRetryRequest");
    bytes ch1 = r.value("construct a ClientHello", "ClientHello");
    bytes hrr = r.value("construct a ServerHello", "ServerHello");
    bytes c_priv = r.value("{client}  create an ephemeral P-256", "private key");
    r.seek("{client}  create an ephemeral P-256 key pair");
    bytes ch2 = r.value("construct a ClientHello", "ClientHello");
    bytes s_pub = r.value("{server}  create an ephemeral P-256", "public key");
    bytes sh = r.value("construct a ServerHello", "ServerHello");
    printf("ClientHello1 %zu, HelloRetryRequest %zu, ClientHello2 %zu, ServerHello %zu bytes\n", ch1.size(),
           hrr.size(), ch2.size(), sh.size());

    // P-256 ECDH: the client's private key with the server's public key
    bytes shared = ecdh(c_priv, s_pub);
    show("P-256 shared secret", shared, r.value("extract secret \"handshake\"", "IKM"));

    // Transcript: message_hash replaces ClientHello1
    bytes message_hash = cat(bytes{254, 0, 0, 32}, digest(md, ch1));
    printf("message_hash %s\n", hex(message_hash).c_str());
    bytes hello = cat(cat(cat(message_hash, hrr), ch2), sh);
    show("Hash(message_hash..SH)", digest(md, hello), r.value("derive secret \"tls13 c hs traffic\"", "hash"));

    bytes early = hkdf_extract(md, zeros(md), zeros(md));
    show("early secret", early, r.value("extract secret \"early\"", "secret"));
    bytes hs = hkdf_extract(md, derive_secret(md, early, "derived", {}), shared);
    show("handshake secret", hs, r.value("extract secret \"handshake\"", "secret"));
    bytes c_hs = derive_secret(md, hs, "c hs traffic", hello);
    bytes rfc_c_hs = r.value("derive secret \"tls13 c hs traffic\"", "expanded");
    show("c hs traffic", c_hs, rfc_c_hs);
    show("c hs traffic, CH1 not hashed", derive_secret(md, hs, "c hs traffic", cat(cat(cat(ch1, hrr), ch2), sh)),
         rfc_c_hs);
    bytes s_hs = derive_secret(md, hs, "s hs traffic", hello);
    show("s hs traffic", s_hs, r.value("derive secret \"tls13 s hs traffic\"", "expanded"));
    show("server handshake key", expand_label(md, s_hs, "key", {}, 16),
         r.value("derive write traffic keys for handshake", "key expanded"));
    show("server handshake iv", expand_label(md, s_hs, "iv", {}, 12),
         r.value("derive write traffic keys for handshake", "iv expanded"));

    bytes until_cv = cat(cat(cat(hello, r.value("construct an EncryptedExtensions", "EncryptedExtensions")),
                             r.value("construct a Certificate handshake", "Certificate")),
                         r.value("construct a CertificateVerify", "CertificateVerify"));
    bytes s_fin = hmac(md, expand_label(md, s_hs, "finished", {}, 32), digest(md, until_cv));
    show("server Finished", s_fin, r.value("{server}  calculate finished \"tls13 finished\":", "finished"));
    bytes until_sf = cat(until_cv, finished_msg(s_fin));

    bytes master = hkdf_extract(md, derive_secret(md, hs, "derived", {}), zeros(md));
    show("master secret", master, r.value("extract secret \"master\"", "secret"));
    show("c ap traffic", derive_secret(md, master, "c ap traffic", until_sf),
         r.value("derive secret \"tls13 c ap traffic\"", "expanded"));
    show("s ap traffic", derive_secret(md, master, "s ap traffic", until_sf),
         r.value("derive secret \"tls13 s ap traffic\"", "expanded"));
    bytes c_fin = hmac(md, expand_label(md, c_hs, "finished", {}, 32), digest(md, until_sf));
    show("client Finished", c_fin, r.value("{client}  calculate finished \"tls13 finished\":", "finished"));
    show("res master", derive_secret(md, master, "res master", cat(until_sf, finished_msg(c_fin))),
         r.value("derive secret \"tls13 res master\"", "expanded"));
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s https://www.rfc-editor.org/rfc/rfc8448.txt -o rfc8448.txt
g++ -std=c++17 -O2 -Wall -Wextra hrr.cpp -o hrr -lcrypto
./hrr rfc8448.txt
# -> ClientHello1 180, HelloRetryRequest 176, ClientHello2 512, ServerHello 123 bytes
# -> P-256 shared secret            c142ce13ca11b5c2...  same as RFC 8448
# -> message_hash fe000020de7420cc7426d2f6b221edcc9c4bdc9bb0ab048b3ddd2411da7e3a01baea6c7e
# -> Hash(message_hash..SH)         8aa8e828ec2f8a88...  same as RFC 8448
# -> early secret                   33ad0a1c607ec03b...  same as RFC 8448
# -> handshake secret               ce022e5e6e81e507...  same as RFC 8448
# -> c hs traffic                   158aa7ab88550735...  same as RFC 8448
# -> c hs traffic, CH1 not hashed   bb81e726fa31cf27...  DIFFERENT
# -> s hs traffic                   3403e781e2af7b65...  same as RFC 8448
# -> server handshake key           4646bfac1712c426...  same as RFC 8448
# -> server handshake iv            c7d395c08d62f297...  same as RFC 8448
# -> server Finished                8863e6bfb0420a92...  same as RFC 8448
# -> master secret                  1131545d0baf79dd...  same as RFC 8448
# -> c ap traffic                   75ecf4b972525aa0...  same as RFC 8448
# -> s ap traffic                   5c74f87df04225db...  same as RFC 8448
# -> client Finished                23f52fdb0709a55b...  same as RFC 8448
# -> res master                     09170c6d47272156...  same as RFC 8448
```

</details>

- **`message_hash` dài 36 byte.** `fe` là loại 254, `00 00 20` là độ dài 32, rồi tới 32 byte SHA-256 của ClientHello đầu dài 180 byte. Bản băm của cả transcript, `8aa8e828...`, đúng giá trị RFC in ở bước `c hs traffic`.
- **Dùng thẳng ClientHello đầu thì `c hs traffic` khác hẳn**: `bb81e726...` thay vì `158aa7ab...`. Một cài đặt làm sai quy tắc này sẽ tính ra khóa handshake khác bên kia, như các lỗi ở mục 9. [authentication.md](../message/authentication/authentication.md) mục 4.4 thấy cùng quy tắc ở Finished, với capture thật của curl và `s_server`.
- **Early Secret vẫn là `33ad0a1c...`** như ở mục 4.1, vì không có PSK.
- **Bí mật chung P-256 là tọa độ x 32 byte** của điểm chung ([RFC 9846 mục 7.4.2](https://www.rfc-editor.org/rfc/rfc9846#section-7.4.2), [ecdh.md](../../../../security/key-exchange/ecdh/ecdh.md) mục 5).

## 5. Key log

File key log ghi các traffic secret của từng kết nối, mỗi secret một dòng. Một dòng gồm ba trường cách nhau một dấu cách: nhãn, random 32 byte của ClientHello viết thành 64 ký tự hex, và secret viết bằng hex. Dòng trống và dòng bắt đầu bằng `#` bị bỏ qua ([RFC 9850 mục 2](https://www.rfc-editor.org/rfc/rfc9850#section-2)). Định dạng này bắt nguồn từ NSS, thư viện TLS của Firefox, và được mô tả ở RFC 9850, một RFC loại Informational ra năm 2026 ([RFC 9850 phần Acknowledgments](https://www.rfc-editor.org/rfc/rfc9850#name-acknowledgments)). Bảng dưới là bảy nhãn của TLS 1.3 ([RFC 9850 mục 2.1](https://www.rfc-editor.org/rfc/rfc9850#section-2.1), [ssl_local.h dòng 2749-2756](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_local.h#L2749-L2756)):

<div align="center">

| Nhãn | Secret | Có khi |
|:---|:---|:---|
| `CLIENT_EARLY_TRAFFIC_SECRET` | `c e traffic` | Client thử gửi 0-RTT. Server chỉ ghi khi nhận 0-RTT |
| `EARLY_EXPORTER_SECRET` | `e exp master` | Client thử gửi 0-RTT. Server chỉ ghi khi nhận 0-RTT |
| `CLIENT_HANDSHAKE_TRAFFIC_SECRET` | `c hs traffic` | Mọi handshake |
| `SERVER_HANDSHAKE_TRAFFIC_SECRET` | `s hs traffic` | Mọi handshake |
| `CLIENT_TRAFFIC_SECRET_0` | `c ap traffic` | Mọi handshake |
| `SERVER_TRAFFIC_SECRET_0` | `s ap traffic` | Mọi handshake |
| `EXPORTER_SECRET` | `exp master` | Mọi handshake |

</div>

Hai dòng early có điều kiện khác nhau ở hai bên. Client thử gửi 0-RTT thì có thể ghi hai dòng này, dù server có nhận 0-RTT hay không. Server từ chối 0-RTT thì không ghi `CLIENT_EARLY_TRAFFIC_SECRET`, và có thể không ghi `EARLY_EXPORTER_SECRET` ([RFC 9850 mục 2.1](https://www.rfc-editor.org/rfc/rfc9850#section-2.1)). Mục 6.2 thấy sự lệch này giữa hai key log của OpenSSL. Khi ECH (Encrypted Client Hello, cơ chế mã hóa ClientHello thật bên trong một ClientHello ngoài) thương lượng thành công, cột thứ hai là random của ClientHello bên trong (cùng mục).

TLS 1.2 chỉ có một nhãn, `CLIENT_RANDOM`, cho master secret ([RFC 9850 mục 2.2](https://www.rfc-editor.org/rfc/rfc9850#section-2.2)). Key log của TLS 1.3 không chứa binder_key, ba secret của chuỗi, resumption master secret, key hay IV. Nó cũng không chứa traffic secret sau KeyUpdate: Wireshark tự tính các secret đó bằng nhãn `traffic upd` ([record.md](../record/record.md) mục 5).

Nhiều chương trình bật key log qua biến môi trường `SSLKEYLOGFILE` ([RFC 9850 mục 1](https://www.rfc-editor.org/rfc/rfc9850#section-1)). curl 7.81 đọc biến này ([keylog.c dòng 51](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/keylog.c#L51)) và ghi nó trong man page ([page-footer dòng 79-84](https://github.com/curl/curl/blob/curl-7_81_0/docs/cmdline-opts/page-footer#L79-L84)). NSS chỉ đọc biến này khi được build với `NSS_ALLOW_SSLKEYLOGFILE=1`, và bản Firefox chính thức được build như vậy ([key_log_format/index.rst dòng 12-17](https://github.com/nss-dev/nss/blob/NSS_3_98_RTM/doc/rst/legacy/key_log_format/index.rst#L12-L17), [sslsock.c dòng 3941-3945](https://github.com/nss-dev/nss/blob/NSS_3_98_RTM/lib/ssl/sslsock.c#L3941-L3945)). Chromium đọc nó ở [network_service_instance_impl.cc dòng 676](https://chromium.googlesource.com/chromium/src/+/refs/tags/120.0.6099.109/content/browser/network_service_instance_impl.cc#676). libssl của OpenSSL 3.0.2 không tự đọc biến này. Nó chỉ đưa từng dòng, đúng định dạng này, cho callback đăng ký bằng `SSL_CTX_set_keylog_callback()`, và chương trình tự ghi dòng đó ra file ([SSL_CTX_set_keylog_callback.pod dòng 28-32](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/SSL_CTX_set_keylog_callback.pod#L28-L32)). `s_client` và `s_server` có tùy chọn `-keylogfile`.

Lệnh dưới đây in file key log mà curl ghi ở lab của [tls.md](../tls.md) mục 3, rút gọn mỗi cột. curl 7.81 của Ubuntu 22.04 dùng libssl của OpenSSL 3.0.2 (`curl --version` in `OpenSSL/3.0.2`), nên mỗi dòng là dòng OpenSSL đưa cho callback key log:

<details>
<summary>Output</summary>

```bash
awk '{ print $1, substr($2, 1, 8) "...", substr($3, 1, 16) "...", length($3) / 2, "bytes" }' https.keys
# -> SERVER_HANDSHAKE_TRAFFIC_SECRET d5b8a929... cfbde8b871728dc6... 48 bytes
# -> EXPORTER_SECRET d5b8a929... 26c03ecfcc4a89ed... 48 bytes
# -> SERVER_TRAFFIC_SECRET_0 d5b8a929... 9f9b5aa3b3306f4c... 48 bytes
# -> CLIENT_HANDSHAKE_TRAFFIC_SECRET d5b8a929... eb2c63177a848e47... 48 bytes
# -> CLIENT_TRAFFIC_SECRET_0 d5b8a929... 98a1b153b269f65c... 48 bytes
```

</details>

- **Năm dòng là bốn traffic secret và exporter master secret**, đúng các ô có nhãn trong hình ở mục 3. Kết nối này không có 0-RTT, nên không có hai nhãn early.
- **Cột thứ hai là random của ClientHello**, `d5b8a929...`, như trong hình ClientHello ở [tls.md](../tls.md) mục 4. Wireshark dùng nó để biết dòng nào thuộc kết nối nào, rồi tự sinh key và IV từ traffic secret như chương trình ở mục 4.1.
- **Secret dài 48 byte** vì kết nối ở lab dùng TLS_AES_256_GCM_SHA384 ([sha384.md](../../../../security/hash/sha/sha384/sha384.md) mục 9.1). Cipher suite quyết định hàm băm của cả key schedule.
- **Thứ tự năm dòng là thứ tự OpenSSL nạp từng khóa vào record layer, không phải thứ tự tính secret.** RFC 9850 không hứa thứ tự nào ([RFC 9850 mục 2.1](https://www.rfc-editor.org/rfc/rfc9850#section-2.1)). Mục 6 giải thích và đo thứ tự này ở cả client lẫn server.

Server không cần ghi key log. Client có đủ năm secret, vì hai bên tính cùng giá trị, và [record.md](../record/record.md) mục 3 giải mã cả hai chiều của capture chỉ bằng key log của client.

> Key log chỉ dùng cho môi trường thử nghiệm: RFC 9850 cấm (MUST NOT) dùng nó trên hệ thống thật ([RFC 9850 mục 1.1](https://www.rfc-editor.org/rfc/rfc9850#section-1.1)). Ai đọc được file thì phá được cả tính bí mật lẫn tính toàn vẹn của mọi kết nối trong đó. Các kết nối đã ghi cũng mất forward secrecy, tức tính chất giữ kết nối cũ an toàn khi khóa dài hạn bị lộ về sau ([RFC 9850 mục 3](https://www.rfc-editor.org/rfc/rfc9850#section-3), [ecdhe.md](../../../../security/key-exchange/ecdhe/ecdhe.md) mục 2). Mỗi kết nối có cặp khóa trao đổi riêng, nên lộ một dòng chỉ lộ đúng một kết nối.

## 6. Thời điểm tính và cài khóa

Một bên tính được một secret ngay khi có đủ hai thứ: secret nguồn, và transcript tới điểm cuối của secret đó. Server có transcript tới ServerHello ngay khi ghi ServerHello, và tới Finished của nó ngay khi ghi Finished. Vì vậy server có khóa ghi ứng dụng trước khi nghe thêm gì từ client. RFC cho phép server gửi dữ liệu ngay sau chuyến đầu (first flight: ServerHello tới Finished của server). Lúc đó server chưa chắc client là ai, và ClientHello có thể là bản kẻ tấn công phát lại (replay) ([RFC 9846 mục 4.5.3](https://www.rfc-editor.org/rfc/rfc9846#section-4.5.3)). Client chỉ có transcript tới ServerHello khi nhận ServerHello, và tới Finished của server khi nhận thông điệp đó.

Cài khóa (install) là việc khác: đó là lúc khóa của một chiều được nạp vào bộ mã hóa record. Thông điệp handshake ngay trước một lần đổi khóa phải kết thúc đúng ranh giới record ([RFC 9846 mục 5.1](https://www.rfc-editor.org/rfc/rfc9846#section-5.1)). OpenSSL cài khóa của mỗi chiều đúng lúc chiều đó cần khóa mới, trong hàm `tls13_change_cipher_state()`. Hàm này chọn chiều và đặt lại số thứ tự ([tls13_enc.c dòng 440-469](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L440-L469)), tính traffic secret, nạp key và IV ([dòng 646-651](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L646-L651)), rồi mới gọi callback key log ([dòng 673-676](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L673-L676)). Vì vậy mỗi dòng traffic secret trong key log đánh dấu đúng lúc khóa của nó được cài. Dòng `EXPORTER_SECRET` không ứng với khóa record nào. OpenSSL tính và ghi nó trong cùng lời gọi cài khóa của `SERVER_TRAFFIC_SECRET_0`, ngay trước dòng của khóa đó ([dòng 653-669](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L653-L669)).

### 6.1. Handshake 1-RTT

Bảng dưới là các lần gọi hàm đó trong một handshake không có 0-RTT:

<div align="center">

| Bên | Lúc | Khóa được cài | Dòng key log | Source |
|:---|:---|:---|:---|:---|
| Server | Vừa ghi ServerHello | Ghi handshake, rồi đọc handshake | `SERVER_HANDSHAKE_...`, `CLIENT_HANDSHAKE_...` | [statem_srvr.c dòng 881-907](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L881-L907) |
| Server | Vừa gửi chuyến đầu, tới Finished | Ghi ứng dụng, sau khi tính Master Secret | `EXPORTER_SECRET`, `SERVER_TRAFFIC_SECRET_0` | [statem_srvr.c dòng 943-966](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L943-L966) |
| Server | Kiểm xong Finished của client | Đọc ứng dụng | `CLIENT_TRAFFIC_SECRET_0` | [statem_lib.c dòng 852-860](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L852-L860) |
| Client | Xử lý ServerHello | Đọc handshake | `SERVER_HANDSHAKE_...` | [statem_clnt.c dòng 1692-1698](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1692-L1698) |
| Client | Kiểm xong Finished của server | Đọc ứng dụng, sau khi tính Master Secret | `EXPORTER_SECRET`, `SERVER_TRAFFIC_SECRET_0` | [statem_lib.c dòng 861-874](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L861-L874) |
| Client | Bắt đầu dựng Finished | Ghi handshake | `CLIENT_HANDSHAKE_...` | [statem_lib.c dòng 574-585](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L574-L585) |
| Client | Vừa gửi Finished | Ghi ứng dụng | `CLIENT_TRAFFIC_SECRET_0` | [statem_clnt.c dòng 832-858](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L832-L858) |

</div>

Nếu server đòi chứng chỉ của client, client cài khóa ghi handshake sớm hơn một thông điệp, khi bắt đầu dựng Certificate của nó ([statem_clnt.c dòng 3514-3517](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L3514-L3517)). Resumption master secret được tính trong cùng lời gọi với `CLIENT_TRAFFIC_SECRET_0`, với transcript đã có Finished của client, và không có dòng key log ([tls13_enc.c dòng 627-639](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L627-L639)).

Lab dưới đây đo các thời điểm đó trên một kết nối thật. Web server và laptop chạy cùng một chương trình, `timeline server` và `timeline client`, cả hai ghim vào CPU 2. Client kiểm chuỗi chứng chỉ, gửi `GET` ngay sau handshake, rồi đọc response. Mỗi process in một dòng cho mỗi sự kiện, kèm thời điểm theo `CLOCK_MONOTONIC`. Chỉ time namespace mới đổi được đồng hồ này ([time_namespaces(7)](https://man7.org/linux/man-pages/man7/time_namespaces.7.html)), mà lab chỉ tạo network namespace, nên hai process đọc cùng một đồng hồ. Script trộn hai bên thành một dòng thời gian tính từ lúc client gọi `connect()`. Sự kiện gồm thông điệp handshake ghi vào hay đọc ra khỏi record layer (`SSL_CTX_set_msg_callback`) kèm độ dài tính cả header 4 byte, lúc socket thật sự gửi byte, và mỗi dòng key log kèm khóa mà nó thuộc về. Script chạy 9 kết nối liên tiếp và kiểm thứ tự sự kiện của cả 9. Nó in median (min-max) của các mốc chính, và của hai khoảng đo trong từng kết nối. Cuối cùng nó chạy curl với `s_server` một lần để so thứ tự trong hai file key log. Hai dòng đầu của Output là load average trước và sau 9 kết nối. Chế độ `early` của chương trình dùng ở mục 6.2. Lab dùng `office.sh` của [tls.md](../tls.md) mục 3 và `tlsnet.sh` của [handshake.md](../handshake/handshake.md) mục 3. `tlsnet.sh` đặt độ trễ 10 ms mỗi chiều, nên RTT giữa laptop và web server là 20 ms:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. timeline runs as the
# web server and as the client on the laptop, both pinned to CPU 2, for 9
# connections one after another. Prints the first connection as one
# timeline, in ms from the client's connect(), checks that every connection
# shows the same events in the same order, and prints the median (min-max)
# over the 9 connections of the main times and of two intervals measured
# inside each connection. The load average is printed before and after.
# Then curl fetches a page from openssl s_server once, and the labels of
# both key log files are printed in order. Needs no root:
#   unshare --user --map-root-user --net --mount bash timeline.sh
. ./office.sh
. ./tlsnet.sh
echo "load average $(cut -d' ' -f1-3 /proc/loadavg)"
cat /run/tls/www.pem /run/tls/issuing.pem > /run/tls/chain.pem
runs=9
for i in $(seq $runs); do
    ip netns exec web taskset -c 2 ./timeline server > /run/tls/web.$i &
    until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
    ip netns exec laptop taskset -c 2 ./timeline client > /run/tls/laptop.$i
    wait $!
    t0=$(awk '$3 == "connect()" { print $1; exit }' /run/tls/laptop.$i)
    LC_ALL=C sort -s -n -k1,1 /run/tls/laptop.$i /run/tls/web.$i > /run/tls/both.$i
    LC_ALL=C awk -v t0=$t0 '{ t = $1 - t0; side = $2; $1 = $2 = ""; sub(/^ +/, "")
        printf "%6.2f  %-6s  %s\n", t, side, $0 }' /run/tls/both.$i > /run/tls/run.$i
    cut -d' ' -f2- /run/tls/both.$i | sed -E 's/ [0-9a-f]{16}$//; s/[0-9]+ bytes/N bytes/' > /run/tls/order.$i
done
echo "load average $(cut -d' ' -f1-3 /proc/loadavg)"
cat /run/tls/run.1
same=0
for i in $(seq $runs); do cmp -s /run/tls/order.1 /run/tls/order.$i && same=$((same + 1)); done
echo "order of the $(wc -l < /run/tls/order.1) events identical in $same/$runs connections"
at() { grep -n -m1 -e "$1" /run/tls/order.1 | cut -d: -f1; }          # line of the first event matching
sent() { LC_ALL=C awk -v s=$1 '$1 == s && $2 == "->" && $3 == "Finished," { f = 1 }
    f && $1 == s && $2 == "send" { print NR; exit }' /run/tls/order.1; }   # the send of the flight ending in Finished
rows() {
    at 'laptop -> ClientHello'; at 'web <- ClientHello'; sent web
    grep -n '^web key' /run/tls/order.1 | head -4 | cut -d: -f1
    at 'laptop <- ServerHello'; grep -n '^laptop key' /run/tls/order.1 | cut -d: -f1; sent laptop
    at 'web key CLIENT_TRAFFIC'; at 'returned the request'; at 'returned the response'
}
summary() { LC_ALL=C sort -n | LC_ALL=C awk -v e="$1" '{ t[NR] = $1 }
    END { printf "  %-56s %6.2f (%.2f-%.2f) ms\n", e, t[(NR + 1) / 2], t[1], t[NR] }'; }
for line in $(rows | sort -n); do
    for i in $(seq $runs); do sed -n "${line}p" /run/tls/run.$i; done |
        summary "$(sed -n "${line}p" /run/tls/order.1 | sed 's/send N bytes$/& (flight ending in Finished)/')"
done
gap() { for i in $(seq $runs); do
        LC_ALL=C awk -v a=$1 -v b=$2 'NR == a { s = $1 } NR == b { printf "%.3f\n", $1 - s }' /run/tls/both.$i
    done | summary "$3"; }
gap $(at 'laptop <- Certificate,') $(at 'laptop <- CertificateVerify') "laptop <- Certificate to <- CertificateVerify"
gap $(at 'laptop <- ServerHello') $(sent laptop) "laptop <- ServerHello to its send of Finished"
tls_server -keylogfile /run/tls/server.keys
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
SSLKEYLOGFILE=/run/tls/curl.keys https https://www.example.net/index.html -o /dev/null
tls_stop
echo "== curl key log:      $(cut -d' ' -f1 /run/tls/curl.keys | paste -sd' ')"
echo "== s_server key log:  $(grep -v '^#' /run/tls/server.keys | cut -d' ' -f1 | paste -sd' ')"
```

```cpp
// TLS 1.3 connections seen from inside OpenSSL: "timeline server" on the web
// server answers one GET, "timeline client" on the laptop sends it. With
// "early" both make 3 connections. The server keeps one SSL_CTX that accepts
// 0-RTT, with OpenSSL's default anti-replay. The client does a full handshake
// and keeps the session, resumes it with the GET sent as early data, then
// uses the same session again. A GET that comes as early data is answered at
// once with SSL_write_early_data(), before the client's Finished. Each
// process prints one line per event with the CLOCK_MONOTONIC time in ms, a
// clock that every network namespace shares:
//   -> X, N bytes  handshake message X of N bytes, 4-byte header included,
//   <- X, N bytes  written to / read from the record layer
//                  (SSL_CTX_set_msg_callback)
//   -> / <- ChangeCipherSpec  the record header of ChangeCipherSpec, since a
//                  TLS 1.3 reader drops the record
//   send N         the socket BIO hands N bytes to the kernel
//   key LABEL      a key log line (SSL_CTX_set_keylog_callback), with the
//                  record key it belongs to and the first 8 bytes of the secret
//   handshake done SSL_CB_HANDSHAKE_DONE (SSL_CTX_set_info_callback); not
//                  printed with "early"
//   SSL_... / early data ...  calls of the program and what they returned
//   g++ -std=c++17 -O2 -Wall -Wextra timeline.cpp -o timeline -lssl -lcrypto
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static bool is_client;
static bool early;

static void event(const std::string& what) {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    printf("%.3f %s %s\n", ts.tv_sec * 1e3 + ts.tv_nsec / 1e6, is_client ? "laptop" : "web", what.c_str());
}

static void fail() {
    ERR_print_errors_fp(stderr);
    exit(1);
}

static std::string handshake_name(int type) {
    switch (type) {
    case 1: return "ClientHello";
    case 2: return "ServerHello";
    case 4: return "NewSessionTicket";
    case 5: return "EndOfEarlyData";
    case 8: return "EncryptedExtensions";
    case 11: return "Certificate";
    case 15: return "CertificateVerify";
    case 20: return "Finished";
    }
    return "handshake type " + std::to_string(type);
}

static void on_msg(int write_p, int, int content_type, const void* buf, size_t len, SSL*, void*) {
    std::string dir = write_p ? "-> " : "<- ";
    int first = static_cast<const unsigned char*>(buf)[0];
    if (content_type == SSL3_RT_HANDSHAKE) event(dir + handshake_name(first) + ", " + std::to_string(len) + " bytes");
    if (content_type == SSL3_RT_HEADER && first == SSL3_RT_CHANGE_CIPHER_SPEC) event(dir + "ChangeCipherSpec");
}

static void on_keylog(const SSL*, const char* line) {
    std::string text = line;                                // LABEL client_random secret
    std::string label = text.substr(0, text.find(' '));
    std::string key = "no record key";
    if (label.find("EXPORTER") == std::string::npos) {
        bool client_key = label.compare(0, 6, "CLIENT") == 0;
        key = client_key == is_client ? "write key" : "read key";
    }
    event("key " + label + " (" + key + ") " + text.substr(text.rfind(' ') + 1, 16));
}

static void on_info(const SSL* ssl, int where, int) {
    if (where & SSL_CB_HANDSHAKE_DONE) event(std::string("handshake done, ") + SSL_get_cipher_name(ssl));
}

static long on_bio(BIO*, int oper, const char*, size_t, int, long, int ret, size_t* done) {
    if (oper == (BIO_CB_WRITE | BIO_CB_RETURN) && ret > 0) event("send " + std::to_string(*done) + " bytes");
    return ret;
}

static SSL* new_ssl(SSL_CTX* ctx, int fd) {
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);   // as curl does
    SSL* ssl = SSL_new(ctx);
    BIO* bio = BIO_new_socket(fd, BIO_NOCLOSE);
    BIO_set_callback_ex(bio, on_bio);
    SSL_set_bio(ssl, bio, bio);
    return ssl;
}

static void early_status(SSL* ssl) {
    const char* names[] = {"not sent", "rejected", "accepted"};   // SSL_EARLY_DATA_NOT_SENT ... _ACCEPTED
    std::string reused = SSL_session_reused(ssl) ? "reused" : "not reused";
    event(std::string("early data ") + names[SSL_get_early_data_status(ssl)] + ", session " + reused);
}

static void finish(SSL* ssl, int fd) {
    if (early) {                       // close_notify both ways, so the server keeps the session in its cache
        SSL_shutdown(ssl);
        SSL_shutdown(ssl);
    }
    SSL_free(ssl);
    close(fd);
}

static sockaddr_in web_addr() {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(443);
    inet_pton(AF_INET, "198.51.100.10", &addr.sin_addr);
    return addr;
}

// One GET on a new connection; with a session, the GET goes first as early data
static SSL_SESSION* client_conn(SSL_CTX* ctx, SSL_SESSION* session) {
    sockaddr_in addr = web_addr();
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    event("connect()");
    connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    event("connect() returned");
    SSL* ssl = new_ssl(ctx, fd);
    SSL_set_tlsext_host_name(ssl, "www.example.net");
    SSL_set1_host(ssl, "www.example.net");
    std::string request = "GET / HTTP/1.1\r\nHost: www.example.net\r\n\r\n";
    if (session != nullptr) {
        SSL_set_session(ssl, session);
        size_t n = 0;
        event("SSL_write_early_data(request)");
        if (SSL_write_early_data(ssl, request.data(), request.size(), &n) != 1) fail();
        event("SSL_write_early_data() returned 1, " + std::to_string(n) + " bytes");
    }
    if (SSL_connect(ssl) != 1) fail();
    if (early) early_status(ssl);
    if (SSL_get_early_data_status(ssl) != SSL_EARLY_DATA_ACCEPTED) {
        event("SSL_write(request)");
        SSL_write(ssl, request.data(), request.size());
    }
    char buf[4096];
    int n = SSL_read(ssl, buf, sizeof buf);
    event("SSL_read() returned the response, " + std::to_string(n) + " bytes");
    SSL_SESSION* kept = SSL_get1_session(ssl);
    finish(ssl, fd);
    return kept;
}

static void server_conn(SSL_CTX* ctx, int listen_fd) {
    int fd = accept(listen_fd, nullptr, nullptr);
    event("accept() returned");
    SSL* ssl = new_ssl(ctx, fd);
    std::string response = "HTTP/1.1 200 OK\r\nContent-Length: 17\r\n\r\n<h1>Example</h1>\n";
    char buf[4096];
    bool answered = false;
    int r = early ? SSL_READ_EARLY_DATA_SUCCESS : SSL_READ_EARLY_DATA_FINISH;
    while (r == SSL_READ_EARLY_DATA_SUCCESS) {
        size_t n = 0;
        r = SSL_read_early_data(ssl, buf, sizeof buf, &n);
        if (r == SSL_READ_EARLY_DATA_ERROR) fail();
        if (r == SSL_READ_EARLY_DATA_FINISH) {
            event("SSL_read_early_data() returned FINISH");
        } else {
            event("SSL_read_early_data() returned the request, " + std::to_string(n) + " bytes");
        }
        if (r == SSL_READ_EARLY_DATA_SUCCESS && !answered) {
            event("SSL_write_early_data(response)");
            if (SSL_write_early_data(ssl, response.data(), response.size(), &n) != 1) fail();
            answered = true;
        }
    }
    if (SSL_accept(ssl) != 1) fail();
    if (early) early_status(ssl);
    if (!answered) {
        int n = SSL_read(ssl, buf, sizeof buf);
        event("SSL_read() returned the request, " + std::to_string(n) + " bytes");
        event("SSL_write(response)");
        SSL_write(ssl, response.data(), response.size());
    }
    finish(ssl, fd);
}

int main(int argc, char** argv) {
    is_client = argc >= 2 && strcmp(argv[1], "client") == 0;
    early = argc == 3 && strcmp(argv[2], "early") == 0;
    SSL_CTX* ctx = SSL_CTX_new(is_client ? TLS_client_method() : TLS_server_method());
    SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION);
    SSL_CTX_set_msg_callback(ctx, on_msg);
    SSL_CTX_set_keylog_callback(ctx, on_keylog);
    if (!early) SSL_CTX_set_info_callback(ctx, on_info);   // with 0-RTT it also fires as early data starts
    int count = early ? 3 : 1;
    if (is_client) {
        SSL_CTX_load_verify_locations(ctx, "/run/tls/root.pem", nullptr);
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
        SSL_SESSION* session = client_conn(ctx, nullptr);
        if (early) {
            uint32_t max = SSL_SESSION_get_max_early_data(session);
            event("session max_early_data " + std::to_string(max) + " bytes");
            if (max == 0) return 1;
        }
        for (int i = 1; i < count; i++) SSL_SESSION_free(client_conn(ctx, session));
    } else {
        SSL_CTX_use_certificate_chain_file(ctx, "/run/tls/chain.pem");   // www.example.net, then the issuing CA
        SSL_CTX_use_PrivateKey_file(ctx, "/run/tls/www.key", SSL_FILETYPE_PEM);
        if (early) SSL_CTX_set_max_early_data(ctx, 16384);             // also turns on anti-replay
        sockaddr_in addr = web_addr();
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        listen(fd, 1);
        for (int i = 0; i < count; i++) server_conn(ctx, fd);
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra timeline.cpp -o timeline -lssl -lcrypto
unshare --user --map-root-user --net --mount bash timeline.sh
# -> load average 2.21 2.57 2.54
# -> load average 2.19 2.56 2.54
# ->   0.00  laptop  connect()
# ->  20.17  laptop  connect() returned
# ->  20.38  laptop  -> ClientHello, 244 bytes
# ->  20.41  laptop  send 249 bytes
# ->  30.20  web     accept() returned
# ->  30.43  web     <- ClientHello, 244 bytes
# ->  30.79  web     -> ServerHello, 122 bytes
# ->  30.79  web     -> ChangeCipherSpec
# ->  30.83  web     key SERVER_HANDSHAKE_TRAFFIC_SECRET (write key) ba1e871d951554d1
# ->  30.86  web     key CLIENT_HANDSHAKE_TRAFFIC_SECRET (read key) aad75f09ada546ad
# ->  30.87  web     -> EncryptedExtensions, 6 bytes
# ->  30.89  web     -> Certificate, 1029 bytes
# ->  30.99  web     -> CertificateVerify, 79 bytes
# ->  31.00  web     -> Finished, 52 bytes
# ->  31.03  web     send 1387 bytes
# ->  31.07  web     key EXPORTER_SECRET (no record key) 63680c42d57bed36
# ->  31.07  web     key SERVER_TRAFFIC_SECRET_0 (write key) 07a462ce5ccaca90
# ->  41.05  laptop  <- ServerHello, 122 bytes
# ->  41.30  laptop  key SERVER_HANDSHAKE_TRAFFIC_SECRET (read key) ba1e871d951554d1
# ->  41.31  laptop  <- ChangeCipherSpec
# ->  41.32  laptop  <- EncryptedExtensions, 6 bytes
# ->  41.33  laptop  <- Certificate, 1029 bytes
# ->  42.74  laptop  <- CertificateVerify, 79 bytes
# ->  42.89  laptop  <- Finished, 52 bytes
# ->  42.93  laptop  key EXPORTER_SECRET (no record key) 63680c42d57bed36
# ->  42.94  laptop  key SERVER_TRAFFIC_SECRET_0 (read key) 07a462ce5ccaca90
# ->  42.94  laptop  -> ChangeCipherSpec
# ->  42.96  laptop  key CLIENT_HANDSHAKE_TRAFFIC_SECRET (write key) aad75f09ada546ad
# ->  42.98  laptop  -> Finished, 52 bytes
# ->  43.00  laptop  send 80 bytes
# ->  43.03  laptop  key CLIENT_TRAFFIC_SECRET_0 (write key) 4bdd9ebe97ff7072
# ->  43.04  laptop  handshake done, TLS_AES_256_GCM_SHA384
# ->  43.04  laptop  SSL_write(request)
# ->  43.05  laptop  send 63 bytes
# ->  53.02  web     <- ChangeCipherSpec
# ->  53.05  web     <- Finished, 52 bytes
# ->  53.09  web     key CLIENT_TRAFFIC_SECRET_0 (read key) 4bdd9ebe97ff7072
# ->  53.09  web     handshake done, TLS_AES_256_GCM_SHA384
# ->  53.16  web     -> NewSessionTicket, 233 bytes
# ->  53.17  web     send 255 bytes
# ->  53.21  web     -> NewSessionTicket, 233 bytes
# ->  53.21  web     send 255 bytes
# ->  53.22  web     SSL_read() returned the request, 41 bytes
# ->  53.23  web     SSL_write(response)
# ->  53.23  web     send 78 bytes
# ->  63.28  laptop  <- NewSessionTicket, 233 bytes
# ->  63.34  laptop  <- NewSessionTicket, 233 bytes
# ->  63.37  laptop  SSL_read() returned the response, 56 bytes
# -> order of the 48 events identical in 9/9 connections
# ->   laptop -> ClientHello, N bytes                            20.39 (20.36-20.41) ms
# ->   web <- ClientHello, N bytes                               30.45 (30.42-30.46) ms
# ->   web key SERVER_HANDSHAKE_TRAFFIC_SECRET (write key)       30.88 (30.83-31.05) ms
# ->   web key CLIENT_HANDSHAKE_TRAFFIC_SECRET (read key)        30.91 (30.86-31.08) ms
# ->   web send N bytes (flight ending in Finished)              31.07 (31.03-31.36) ms
# ->   web key EXPORTER_SECRET (no record key)                   31.12 (31.07-31.46) ms
# ->   web key SERVER_TRAFFIC_SECRET_0 (write key)               31.12 (31.07-31.47) ms
# ->   laptop <- ServerHello, N bytes                            41.11 (41.05-41.41) ms
# ->   laptop key SERVER_HANDSHAKE_TRAFFIC_SECRET (read key)     41.38 (41.30-41.70) ms
# ->   laptop key EXPORTER_SECRET (no record key)                43.09 (42.93-43.46) ms
# ->   laptop key SERVER_TRAFFIC_SECRET_0 (read key)             43.09 (42.94-43.47) ms
# ->   laptop key CLIENT_HANDSHAKE_TRAFFIC_SECRET (write key)    43.12 (42.96-43.50) ms
# ->   laptop send N bytes (flight ending in Finished)           43.18 (43.00-43.55) ms
# ->   laptop key CLIENT_TRAFFIC_SECRET_0 (write key)            43.23 (43.03-43.57) ms
# ->   web key CLIENT_TRAFFIC_SECRET_0 (read key)                53.30 (53.09-53.66) ms
# ->   web SSL_read() returned the request, N bytes              53.42 (53.22-53.83) ms
# ->   laptop SSL_read() returned the response, N bytes          63.52 (63.35-63.99) ms
# ->   laptop <- Certificate to <- CertificateVerify              1.46 (1.41-1.52) ms
# ->   laptop <- ServerHello to its send of Finished              2.07 (1.95-2.18) ms
# -> == curl key log:      SERVER_HANDSHAKE_TRAFFIC_SECRET EXPORTER_SECRET SERVER_TRAFFIC_SECRET_0 CLIENT_HANDSHAKE_TRAFFIC_SECRET CLIENT_TRAFFIC_SECRET_0
# -> == s_server key log:  SERVER_HANDSHAKE_TRAFFIC_SECRET CLIENT_HANDSHAKE_TRAFFIC_SECRET EXPORTER_SECRET SERVER_TRAFFIC_SECRET_0 CLIENT_TRAFFIC_SECRET_0
```

</details>

- **Server cài ba trong bốn khóa trước khi chuyến đầu tới client.** Số trong bullet này và các bullet sau là median của 9 kết nối. Khóa ghi và khóa đọc handshake được cài ở 30.88 và 30.91 ms, ngay sau khi server ghi ServerHello. Khóa ghi ứng dụng được cài ở 31.12 ms, sau khi cả chuyến đầu rời socket ở 31.07 ms. Client nhận ServerHello ở 41.11 ms, tức một chiều 10 ms cộng 0.04 ms sau lần gửi đó. Từ 31.12 tới 53.30 ms, server có khóa để gửi dữ liệu dù chưa biết client là ai. Server ở lab này không dùng khoảng đó vì nó chờ request. Server ở mục 6.2 dùng nó.
- **Client cài khóa đọc trước khóa ghi.** Khóa đọc handshake được cài ở 41.38 ms, khi client xử lý ServerHello. Khóa đọc ứng dụng ở 43.09 ms, ngay sau Finished của server. Khóa ghi handshake chỉ được cài ở 43.12 ms, khi client bắt đầu dựng Finished, dù RFC định nghĩa nó trên cùng transcript với khóa đọc handshake. Trước đó client không có gì cần gửi bằng khóa này. Thứ đầu tiên nó ghi là record ChangeCipherSpec bản rõ, cho các middlebox cũ ([RFC 9846 phụ lục E.4](https://www.rfc-editor.org/rfc/rfc9846#appendix-E.4)), và record này rời socket cùng Finished trong lần gửi 80 byte ở 43.18 ms. OpenSSL giữ bản băm transcript tới ServerHello từ lúc tính `SERVER_HANDSHAKE_TRAFFIC_SECRET`, nên cài muộn vẫn ra đúng secret ([tls13_enc.c dòng 560-576](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L560-L576), [dòng 621-625](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L621-L625)). Hệ quả khác ở [message.md](../message/message.md) mục 7.1: alert mà client gửi trong khoảng này vẫn là bản rõ.
- **`EXPORTER_SECRET` luôn đứng ngay trước `SERVER_TRAFFIC_SECRET_0`**, ở cả hai bên, đúng như source ở đầu mục 6. Ở server, đó là lời gọi cài khóa ghi ứng dụng. Ở client, đó là lời gọi cài khóa đọc ứng dụng.
- **Client mất 1.46 ms (1.41-1.52) giữa Certificate và CertificateVerify** để kiểm chuỗi chứng chỉ. OpenSSL làm việc đó ngay sau khi đọc Certificate, trước khi đọc thông điệp kế ([statem_clnt.c dòng 1864](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1864)). Đó là phần lớn của 2.07 ms (1.95-2.18) từ lúc client nhận ServerHello tới lúc gửi Finished. Hai khoảng này đo trong từng kết nối, rồi lấy median và min-max trên 9 kết nối.
- **Server cài khóa đọc ứng dụng ở 53.30 ms**, chỉ sau khi kiểm xong Finished của client. Request tới cùng Finished, nên server đọc được nó ngay, ở 53.42 ms. Client nhận response ở 63.52 ms, tức 3 RTT cộng 3.52 ms.
- **Thứ tự 48 sự kiện giống nhau ở cả 9 kết nối.** Thời điểm dao động ít. Kết nối chậm nhất lệch khỏi median tối đa 0.47 ms, ở mốc client nhận response (63.99 so với 63.52 ms). Load average lúc chạy khoảng 2.2. Lab chỉ chạy ở mức tải này, nên chưa cho biết độ dao động đổi theo tải ra sao. Các median nằm sát bội của 10 ms. Ví dụ client cài khóa đọc handshake ở 41.38 ms, tức 2 RTT cộng 1.38 ms.
- **Hai dòng cuối là thứ tự trong file key log.** curl ghi đúng thứ tự của `timeline client`, còn `s_server` ghi đúng thứ tự của `timeline server`, vì cả hai chỉ chép dòng mà OpenSSL đưa cho callback. Thứ tự của curl là thứ tự năm dòng ở mục 5. Ở server, hai dòng handshake đứng liền nhau vì server cài hai khóa handshake ở cùng một chỗ.

Mỗi lần gửi trong Output là các record của một chuyến. Record bản rõ có header 5 byte. Record mã hóa thêm 22 byte quanh thông điệp: header 5 byte, byte loại thật và tag 16 byte ([record.md](../record/record.md) mục 3). Bảng dưới tách các lần gửi của kết nối đầu theo độ dài thông điệp mà Output in ra:

<div align="center">

| Lần gửi | Byte | Gồm |
|:---|---:|:---|
| ClientHello | 249 | Header 5 + ClientHello 244 |
| Chuyến đầu của server | 1387 | (ServerHello 122 + 5) + ChangeCipherSpec 6 + (EncryptedExtensions 6 + 22) + (Certificate 1029 + 22) + (CertificateVerify 79 + 22) + (Finished 52 + 22) |
| ChangeCipherSpec và Finished của client | 80 | 6 + (52 + 22) |
| Request | 63 | 41 + 22 |
| Mỗi NewSessionTicket | 255 | 233 + 22 |
| Response | 78 | 56 + 22 |

</div>

Chuyến đầu của server cho thấy OpenSSL đặt mỗi thông điệp handshake mã hóa vào một record riêng: chỉ khi mỗi thông điệp có 22 byte của riêng nó thì tổng mới ra 1387.

### 6.2. Handshake có 0-RTT

Với 0-RTT, mỗi bên có thêm khóa early, và server nhận 0-RTT thì đổi thứ tự cài khóa. Client thử gửi 0-RTT thì cài khóa ghi early ngay sau ClientHello, hay sau record ChangeCipherSpec đi liền ClientHello ([statem_clnt.c dòng 739-754](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L739-L754), [dòng 781-795](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L781-L795)). Server cài khóa đọc early khi quyết định nhận 0-RTT ([extensions.c dòng 1654-1661](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1654-L1661)). Sau ServerHello, server chỉ cài khóa ghi handshake, vì record kế tiếp của client vẫn là dữ liệu 0-RTT, mã hóa bằng khóa early ([statem_srvr.c dòng 902-907](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L902-L907)). Khóa đọc handshake chỉ được cài khi server đọc xong EndOfEarlyData ([dòng 4089-4094](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L4089-L4094)). Trong lời gọi cài khóa early, OpenSSL ghi `EARLY_EXPORTER_SECRET` trước dòng key log chung, nên dòng này đứng trước `CLIENT_EARLY_TRAFFIC_SECRET` ở cả hai bên ([tls13_enc.c dòng 555-559](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L555-L559), [dòng 673-676](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L673-L676)). Bảng dưới là các lần cài khóa khác với bảng ở mục 6.1:

<div align="center">

| Bên | Lúc | Khóa được cài | Dòng key log | Source |
|:---|:---|:---|:---|:---|
| Client | Vừa ghi ClientHello và ChangeCipherSpec | Ghi early | `EARLY_EXPORTER_SECRET`, `CLIENT_EARLY_TRAFFIC_SECRET` | [statem_clnt.c dòng 781-795](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L781-L795) |
| Server | Nhận 0-RTT, khi xử lý ClientHello | Đọc early | `EARLY_EXPORTER_SECRET`, `CLIENT_EARLY_TRAFFIC_SECRET` | [extensions.c dòng 1654-1661](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1654-L1661) |
| Server | Vừa ghi ServerHello | Chỉ ghi handshake | `SERVER_HANDSHAKE_...` | [statem_srvr.c dòng 902-907](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L902-L907) |
| Server | Đọc xong EndOfEarlyData | Đọc handshake | `CLIENT_HANDSHAKE_...` | [statem_srvr.c dòng 4089-4094](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L4089-L4094) |

</div>

Server từ chối 0-RTT thì không có khóa early. Nó cài khóa đọc handshake ngay sau ServerHello như ở mục 6.1, rồi bỏ qua các record 0-RTT không giải mã được bằng khóa đó, tới tối đa `max_early_data_size` byte ([RFC 9846 mục 4.3.10](https://www.rfc-editor.org/rfc/rfc9846#section-4.3.10)). Client không gửi EndOfEarlyData, vì EncryptedExtensions của server không có extension `early_data` ([RFC 9846 mục 4.6](https://www.rfc-editor.org/rfc/rfc9846#section-4.6)).

Lab dưới đây chạy `timeline` của mục 6.1 ở chế độ `early`. Server giữ một `SSL_CTX` cho ba kết nối và bật 0-RTT bằng `SSL_CTX_set_max_early_data()`. Việc này cũng bật cơ chế chống replay mặc định của OpenSSL: mỗi ticket chỉ dùng được một lần, lần thứ hai thành handshake đầy đủ và dữ liệu 0-RTT bị bỏ qua ([SSL_read_early_data.pod dòng 284-304](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/SSL_read_early_data.pod#L284-L304)). Client làm ba kết nối. Kết nối 1 là handshake đầy đủ để lấy ticket. Kết nối 2 nối lại phiên và gửi `GET` bằng 0-RTT. Kết nối 3 dùng lại đúng ticket đó. Request đến bằng 0-RTT thì server trả lời ngay bằng `SSL_write_early_data()`, trước khi nhận Finished của client ([SSL_read_early_data.pod dòng 160-170](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/SSL_read_early_data.pod#L160-L170)). Script chạy cả ba kết nối 5 lần, mỗi lần với server và client mới. Nó in dòng thời gian của kết nối 2 ở lần đầu, và kiểm thứ tự sự kiện của kết nối 2 và 3 qua 5 lần. Sau đó nó in median (min-max) các mốc chính của kết nối 2, rồi in key log và trạng thái 0-RTT của kết nối 3 ở hai bên:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# 0-RTT on the network of office.sh with the TLS of tlsnet.sh. "timeline
# server early" on the web server and "timeline client early" on the laptop,
# both pinned to CPU 2, make 3 connections: a full handshake, a resumption
# whose GET goes as early data, and the same ticket again. The scenario runs
# 5 times with a fresh server and client. Prints connection 2 of the first
# run as one timeline, in ms from the client's connect(), up to the server's
# early data status; checks that connections 2 and 3 show the same events in
# the same order in every run; prints the median (min-max) over the 5 runs of
# the main times of connection 2; and prints the key log labels and the
# early data status of connection 3. Needs no root:
#   unshare --user --map-root-user --net --mount bash early.sh
. ./office.sh
. ./tlsnet.sh
echo "load average $(cut -d' ' -f1-3 /proc/loadavg)"
cat /run/tls/www.pem /run/tls/issuing.pem > /run/tls/chain.pem
runs=5
for i in $(seq $runs); do
    ip netns exec web taskset -c 2 ./timeline server early > /run/tls/web.$i &
    until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
    ip netns exec laptop taskset -c 2 ./timeline client early > /run/tls/laptop.$i
    wait $!
    for c in 2 3; do                               # connection c starts at its connect() and accept()
        awk -v c=$c '/ connect\(\)$/ { n++ } n == c' /run/tls/laptop.$i > /run/tls/laptop.$i.$c
        awk -v c=$c '/ accept\(\) returned$/ { n++ } n == c' /run/tls/web.$i > /run/tls/web.$i.$c
        t0=$(cut -d' ' -f1 /run/tls/laptop.$i.$c | head -1)
        LC_ALL=C sort -s -n -k1,1 /run/tls/laptop.$i.$c /run/tls/web.$i.$c > /run/tls/both.$i.$c
        LC_ALL=C awk -v t0=$t0 '{ t = $1 - t0; side = $2; $1 = $2 = ""; sub(/^ +/, "")
            printf "%6.2f  %-6s  %s\n", t, side, $0 }' /run/tls/both.$i.$c > /run/tls/run.$i.$c
        cut -d' ' -f2- /run/tls/both.$i.$c | sed -E 's/ [0-9a-f]{16}$//; s/[0-9]+ bytes/N bytes/' > /run/tls/order.$i.$c
    done
done
echo "load average $(cut -d' ' -f1-3 /proc/loadavg)"
sed '/ web  *early data/q' /run/tls/run.1.2
for c in 2 3; do
    same=0
    for i in $(seq $runs); do cmp -s /run/tls/order.1.$c /run/tls/order.$i.$c && same=$((same + 1)); done
    echo "connection $c: order of the $(wc -l < /run/tls/order.1.$c) events identical in $same/$runs runs"
done
rows() {
    grep -n -e '^web key' -e '^laptop <- ServerHello' -e '^laptop key' -e 'returned the response' /run/tls/order.1.2 |
        cut -d: -f1
    LC_ALL=C awk '$1 == "laptop" && $3 == "Finished," { f = 1 }
        f && $1 == "laptop" && $2 == "send" { print NR; exit }' /run/tls/order.1.2   # the send of EndOfEarlyData, Finished
}
for line in $(rows | sort -n); do
    for i in $(seq $runs); do sed -n "${line}p" /run/tls/run.$i.2; done | LC_ALL=C sort -n |
        LC_ALL=C awk -v e="$(sed -n "${line}p" /run/tls/order.1.2 | sed 's/send N bytes$/& (flight ending in Finished)/')" '
            { t[NR] = $1 } END { printf "  %-56s %6.2f (%.2f-%.2f) ms\n", e, t[(NR + 1) / 2], t[1], t[NR] }'
done
for side in laptop web; do
    echo "connection 3, $side key log: $(grep "^$side key" /run/tls/order.1.3 | cut -d' ' -f3 | paste -sd' ')"
done
echo "connection 3, laptop sends: $(grep '^laptop -> ' /run/tls/order.1.3 | cut -d' ' -f3 | tr -d , | paste -sd' ')"
grep 'early data [a-z]' /run/tls/order.1.3 | sed 's/^/connection 3, /'
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash early.sh
# -> load average 2.19 2.56 2.54
# -> load average 2.19 2.56 2.54
# ->   0.00  laptop  connect()
# ->  20.08  laptop  connect() returned
# ->  20.10  laptop  SSL_write_early_data(request)
# ->  20.30  laptop  -> ClientHello, 343 bytes
# ->  20.31  laptop  -> ChangeCipherSpec
# ->  20.33  laptop  key EARLY_EXPORTER_SECRET (no record key) e7a2adc29647e92e
# ->  20.35  laptop  key CLIENT_EARLY_TRAFFIC_SECRET (write key) aeaab6a6c60c8d11
# ->  20.38  laptop  send 417 bytes
# ->  20.38  laptop  SSL_write_early_data() returned 1, 41 bytes
# ->  30.10  web     accept() returned
# ->  30.40  web     <- ClientHello, 343 bytes
# ->  30.53  web     key EARLY_EXPORTER_SECRET (no record key) e7a2adc29647e92e
# ->  30.55  web     key CLIENT_EARLY_TRAFFIC_SECRET (read key) aeaab6a6c60c8d11
# ->  30.71  web     -> ServerHello, 128 bytes
# ->  30.71  web     -> ChangeCipherSpec
# ->  30.74  web     key SERVER_HANDSHAKE_TRAFFIC_SECRET (write key) 6aae991b20a879d0
# ->  30.75  web     -> EncryptedExtensions, 10 bytes
# ->  30.76  web     -> Finished, 52 bytes
# ->  30.78  web     send 245 bytes
# ->  30.82  web     key EXPORTER_SECRET (no record key) 1775996c3ff96fac
# ->  30.83  web     key SERVER_TRAFFIC_SECRET_0 (write key) da3c80534ae35242
# ->  30.83  web     <- ChangeCipherSpec
# ->  30.84  web     SSL_read_early_data() returned the request, 41 bytes
# ->  30.84  web     SSL_write_early_data(response)
# ->  30.85  web     send 78 bytes
# ->  40.80  laptop  <- ServerHello, 128 bytes
# ->  40.95  laptop  key SERVER_HANDSHAKE_TRAFFIC_SECRET (read key) 6aae991b20a879d0
# ->  40.96  laptop  <- ChangeCipherSpec
# ->  40.97  laptop  <- EncryptedExtensions, 10 bytes
# ->  40.98  laptop  <- Finished, 52 bytes
# ->  41.02  laptop  key EXPORTER_SECRET (no record key) 1775996c3ff96fac
# ->  41.02  laptop  key SERVER_TRAFFIC_SECRET_0 (read key) da3c80534ae35242
# ->  41.03  laptop  -> EndOfEarlyData, 4 bytes
# ->  41.05  laptop  key CLIENT_HANDSHAKE_TRAFFIC_SECRET (write key) 11ab1ab4110182de
# ->  41.06  laptop  -> Finished, 52 bytes
# ->  41.08  laptop  send 100 bytes
# ->  41.10  laptop  key CLIENT_TRAFFIC_SECRET_0 (write key) 50efd1e6802cf175
# ->  41.11  laptop  early data accepted, session reused
# ->  41.11  laptop  SSL_read() returned the response, 56 bytes
# ->  41.12  laptop  send 24 bytes
# ->  51.10  web     <- EndOfEarlyData, 4 bytes
# ->  51.14  web     key CLIENT_HANDSHAKE_TRAFFIC_SECRET (read key) 11ab1ab4110182de
# ->  51.15  web     <- Finished, 52 bytes
# ->  51.18  web     key CLIENT_TRAFFIC_SECRET_0 (read key) 50efd1e6802cf175
# ->  51.20  web     -> NewSessionTicket, 65 bytes
# ->  51.21  web     send 87 bytes
# ->  51.22  web     SSL_read_early_data() returned FINISH
# ->  51.22  web     early data accepted, session reused
# -> connection 2: order of the 50 events identical in 5/5 runs
# -> connection 3: order of the 55 events identical in 5/5 runs
# ->   laptop key EARLY_EXPORTER_SECRET (no record key)          20.35 (20.29-20.46) ms
# ->   laptop key CLIENT_EARLY_TRAFFIC_SECRET (write key)        20.37 (20.31-20.48) ms
# ->   web key EARLY_EXPORTER_SECRET (no record key)             30.54 (30.49-30.73) ms
# ->   web key CLIENT_EARLY_TRAFFIC_SECRET (read key)            30.57 (30.52-30.76) ms
# ->   web key SERVER_HANDSHAKE_TRAFFIC_SECRET (write key)       30.75 (30.70-30.95) ms
# ->   web key EXPORTER_SECRET (no record key)                   30.82 (30.77-31.04) ms
# ->   web key SERVER_TRAFFIC_SECRET_0 (write key)               30.83 (30.77-31.05) ms
# ->   laptop <- ServerHello, N bytes                            40.80 (40.76-41.09) ms
# ->   laptop key SERVER_HANDSHAKE_TRAFFIC_SECRET (read key)     40.95 (40.89-41.27) ms
# ->   laptop key EXPORTER_SECRET (no record key)                41.02 (40.96-41.34) ms
# ->   laptop key SERVER_TRAFFIC_SECRET_0 (read key)             41.02 (40.97-41.34) ms
# ->   laptop key CLIENT_HANDSHAKE_TRAFFIC_SECRET (write key)    41.05 (41.00-41.37) ms
# ->   laptop send N bytes (flight ending in Finished)           41.08 (41.03-41.40) ms
# ->   laptop key CLIENT_TRAFFIC_SECRET_0 (write key)            41.10 (41.05-41.43) ms
# ->   laptop SSL_read() returned the response, N bytes          41.11 (41.06-41.44) ms
# ->   web key CLIENT_HANDSHAKE_TRAFFIC_SECRET (read key)        51.18 (51.13-51.51) ms
# ->   web key CLIENT_TRAFFIC_SECRET_0 (read key)                51.23 (51.17-51.57) ms
# -> connection 3, laptop key log: EARLY_EXPORTER_SECRET CLIENT_EARLY_TRAFFIC_SECRET SERVER_HANDSHAKE_TRAFFIC_SECRET EXPORTER_SECRET SERVER_TRAFFIC_SECRET_0 CLIENT_HANDSHAKE_TRAFFIC_SECRET CLIENT_TRAFFIC_SECRET_0
# -> connection 3, web key log: SERVER_HANDSHAKE_TRAFFIC_SECRET CLIENT_HANDSHAKE_TRAFFIC_SECRET EXPORTER_SECRET SERVER_TRAFFIC_SECRET_0 CLIENT_TRAFFIC_SECRET_0
# -> connection 3, laptop sends: ClientHello ChangeCipherSpec Finished
# -> connection 3, laptop early data rejected, session not reused
# -> connection 3, web early data rejected, session not reused
```

</details>

- **Server cài khóa đọc handshake sau khóa ghi handshake khoảng một RTT.** Số trong bullet này là median của 5 lần chạy. Ở kết nối 2, server cài khóa ghi handshake ở 30.75 ms, nhưng khóa đọc handshake ở 51.18 ms, ngay sau `<- EndOfEarlyData`, tức chênh 20.43 ms. Vì vậy trong key log của server, `CLIENT_HANDSHAKE_TRAFFIC_SECRET` đứng sau `SERVER_TRAFFIC_SECRET_0`, khác thứ tự ở mục 6.1.
- **Hai bên ghi bảy dòng theo cùng một thứ tự**: `EARLY_EXPORTER_SECRET`, `CLIENT_EARLY_TRAFFIC_SECRET`, `SERVER_HANDSHAKE_TRAFFIC_SECRET`, `EXPORTER_SECRET`, `SERVER_TRAFFIC_SECRET_0`, `CLIENT_HANDSHAKE_TRAFFIC_SECRET`, `CLIENT_TRAFFIC_SECRET_0`. Ở handshake 1-RTT của mục 6.1, hai bên ghi theo hai thứ tự khác nhau. `EARLY_EXPORTER_SECRET` đứng trước `CLIENT_EARLY_TRAFFIC_SECRET`, ngược thứ tự của bảng ở mục 5 và của RFC 9850.
- **Response tới client sớm hơn khoảng một RTT.** Client đọc được response ở 41.11 ms, so với 63.52 ms ở mục 6.1, tức sớm hơn 22.41 ms. Server gửi response ngay sau chuyến đầu của nó, bằng khóa ghi ứng dụng, khi chưa có cả khóa đọc handshake. Response vì vậy tới client ngay sau chuyến đầu của server. Đây là khoảng thời gian mà mục 6.1 nói server có khóa nhưng chưa dùng, và RFC nhắc rằng khi đó server chưa chắc client là ai ([RFC 9846 mục 4.5.3](https://www.rfc-editor.org/rfc/rfc9846#section-4.5.3)).
- **Kết nối 3 bị từ chối 0-RTT, và hai key log lệch nhau.** Ticket đã dùng ở kết nối 2, nên server làm handshake đầy đủ (`session not reused`) và không nhận 0-RTT (`early data rejected`). Server chỉ ghi năm dòng, đúng thứ tự của server ở mục 6.1. Client vẫn ghi đủ bảy dòng, vì nó tính hai secret early ngay sau ClientHello, trước khi biết server có nhận 0-RTT hay không. Client gửi ClientHello, ChangeCipherSpec rồi Finished, không có EndOfEarlyData. Chương trình gửi lại request bằng `SSL_write()` sau handshake, vì RFC để ứng dụng tự quyết việc gửi lại dữ liệu 0-RTT bị từ chối ([RFC 9846 mục 4.3.10](https://www.rfc-editor.org/rfc/rfc9846#section-4.3.10)).
- **Thứ tự sự kiện giống nhau ở cả 5 lần chạy**: 50 sự kiện của kết nối 2 và 55 sự kiện của kết nối 3. Load average lúc chạy khoảng 2.2.

Các độ dài của kết nối 2 tách như ở mục 6.1:

<div align="center">

| Lần gửi | Byte | Gồm |
|:---|---:|:---|
| Chuyến đầu của client | 417 | (ClientHello 343 + 5) + ChangeCipherSpec 6 + (request 41 + 22) |
| Chuyến đầu của server | 245 | (ServerHello 128 + 5) + 6 + (EncryptedExtensions 10 + 22) + (Finished 52 + 22) |
| Response | 78 | 56 + 22 |
| EndOfEarlyData và Finished của client | 100 | (4 + 22) + (52 + 22) |
| NewSessionTicket | 87 | 65 + 22 |
| close_notify của client | 24 | Alert 2 + 22 |

</div>

ClientHello dài hơn ở mục 6.1 99 byte: extension `early_data` 4 byte và `pre_shared_key` 95 byte, trong đó binder dài 48 byte vì suite dùng SHA-384. ServerHello thêm 6 byte của `pre_shared_key`, EncryptedExtensions thêm 4 byte của `early_data`, và chuyến đầu của server không có Certificate hay CertificateVerify. NewSessionTicket chỉ dài 65 byte, vì khi chống replay bật, OpenSSL giữ phiên trong cache và gửi ticket stateful: ticket chỉ là ID 32 byte của phiên ([statem_srvr.c dòng 3950-3962](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L3950-L3962), [dòng 3848-3849](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L3848-L3849)).

## 7. Nhánh PSK

PSK là đầu vào thứ nhất của key schedule (mục 3). Có hai loại PSK. PSK ngoài (external PSK) do hai bên cấu hình ngoài TLS. PSK nối lại (resumption PSK) sinh từ resumption master secret của một kết nối trước ([RFC 9846 mục 7.1](https://www.rfc-editor.org/rfc/rfc9846#section-7.1)). Ticket, handshake nối lại và 0-RTT ở góc nhìn ứng dụng nằm ở [resumption.md](../resumption/resumption.md). Mục này đi vào phần key schedule của nhánh PSK.

### 7.1. PSK và Early Secret

Server phát ticket trong NewSessionTicket sau handshake. PSK ứng với ticket là ([RFC 9846 mục 4.7.1](https://www.rfc-editor.org/rfc/rfc9846#section-4.7.1)):

$$
\mathrm{PSK} = \mathrm{HKDFExpandLabel}(\mathrm{resumption\_master\_secret}, \texttt{"resumption"}, \mathrm{ticket\_nonce}, \mathrm{Hash.length})
$$

`ticket_nonce` là một trường dài 0 tới 255 byte của NewSessionTicket, khác nhau giữa các ticket của một kết nối, nên mỗi ticket có PSK riêng. Server không gửi PSK. Hai bên tự tính nó từ resumption master secret mà cả hai đã có. OpenSSL dùng nonce 8 byte, là một bộ đếm tăng sau mỗi ticket ([statem_srvr.c dòng 30](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L30), [dòng 3911-3926](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L3911-L3926), [dòng 3983](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L3983)). Client tính PSK với đúng nonce nhận được ([statem_clnt.c dòng 2589-2604](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L2589-L2604)).

Mỗi PSK gắn với một hàm băm ([RFC 9846 mục 4.3.11](https://www.rfc-editor.org/rfc/rfc9846#section-4.3.11)). PSK nối lại dùng hàm băm của kết nối đã phát ticket. PSK ngoài phải được cấu hình kèm hàm băm, mặc định là SHA-256. Server phải chọn PSK và cipher suite tương thích với nhau. Khi PSK chủ yếu dùng để nối lại phiên, RFC gợi ý cách đơn giản nhất: chọn cipher suite trước, bỏ mọi PSK có hàm băm khác, và nếu không còn PSK nào thì làm handshake không PSK khi có thể. Với PSK ngoài, RFC lại khuyên (SHOULD) để PSK ảnh hưởng tới việc chọn suite khi cần tương thích ngược. RFC cũng khuyên server chỉ kiểm binder của đúng PSK đã chọn (cùng mục). OpenSSL 3.0.2 làm theo thứ tự sau:

1. **Chọn cipher suite**, trước khi đọc `pre_shared_key` ([statem_srvr.c dòng 1736-1739](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1736-L1739)). Mặc định server theo thứ tự ưu tiên của client ([s3_lib.c dòng 4197-4199](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L4197-L4199)). Riêng server có callback PSK kiểu cũ mà không có chứng chỉ thì chọn suite SHA-256 đầu tiên trong danh sách của client, vì không có PSK thì handshake không thể thành công ([dòng 4205-4217](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L4205-L4217), [dòng 4290-4300](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_lib.c#L4290-L4300)). `s_server -psk` đặt callback đó ([s_server.c dòng 2112-2116](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L2112-L2116)).
2. **Bỏ mọi PSK có hàm băm khác** hàm băm của suite đã chọn, mà không đọc binder của nó ([extensions_srvr.c dòng 1156-1166](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1156-L1166)).
3. **Kiểm binder của PSK còn lại** (mục 7.2). Không còn PSK nào thì server đi tiếp như handshake không PSK, và khi đó nó cần chứng chỉ.

`s_server` và `s_client` với tùy chọn `-psk` đều gắn PSK ngoài với TLS_AES_128_GCM_SHA256, tức SHA-256 ([s_server.c dòng 218-219](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L218-L219), [s_client.c dòng 178-179](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_client.c#L178-L179)). Lab dưới đây cho server bốn cấu hình. Với mỗi cấu hình, client chạy một lần với PSK đúng và một lần với PSK sai byte cuối, mỗi lần gặp một server mới. Lab dùng `office.sh` của [tls.md](../tls.md) mục 3, và `tlsnet.sh` của [handshake.md](../handshake/handshake.md) mục 3 cùng chứng chỉ `www.example.net` mà nó tạo:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the delays and PKI of tlsnet.sh. The web
# server runs openssl s_server with one external PSK (identity "lab"), and
# the laptop runs openssl s_client with the same PSK or a wrong one (last
# byte changed), each against a fresh server, in four server setups:
#   1  no certificate, default TLS 1.3 suites
#   2  no certificate, TLS_AES_256_GCM_SHA384 only
#   3  certificate of www.example.net, default suites
#   4  certificate of www.example.net, TLS_AES_128_GCM_SHA256 only
# Both sides tie the PSK to SHA-256. One line per run: s_client's session
# line, the alert it reports and the error s_server prints. Needs no root:
#   unshare --user --map-root-user --net --mount bash psk_hash.sh
. ./office.sh
. ./tlsnet.sh
psk=000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f
cert="-cert /run/tls/www.pem -key /run/tls/www.key -cert_chain /run/tls/issuing.pem"
run() {                                       # run CASE right|wrong [S_SERVER_OPTIONS]
    local key=$psk
    if [ $2 = wrong ]; then key=${psk%??}20; fi
    ip netns exec web openssl s_server -accept 443 -www -naccept 1 -psk $psk -psk_identity lab "${@:3}" \
        > /dev/null 2> /run/tls/server.err &
    server=$!
    until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
    ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile /run/tls/root.pem -psk $key -psk_identity lab < /dev/null > /run/tls/client.out 2>&1 || true
    wait $server || true
    local line="$1 $2: $(grep -E '^(New|Reused),' /run/tls/client.out)"
    local alert=$(sed -nE 's/.*alert ([a-z ]+):.*SSL alert number ([0-9]+)$/\2 \1/p' /run/tls/client.out)
    local err=$(grep ':error:' /run/tls/server.err | cut -d: -f2-)   # field 1 is a thread id
    if [ -n "$alert" ]; then line+="; alert $alert"; fi
    if [ -n "$err" ]; then line+="; s_server: $err"; fi
    echo "$line"
}
run 1 right -nocert
run 1 wrong -nocert
run 2 right -nocert -ciphersuites TLS_AES_256_GCM_SHA384
run 2 wrong -nocert -ciphersuites TLS_AES_256_GCM_SHA384
run 3 right $cert
run 3 wrong $cert
run 4 right $cert -ciphersuites TLS_AES_128_GCM_SHA256
run 4 wrong $cert -ciphersuites TLS_AES_128_GCM_SHA256
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash psk_hash.sh
# -> 1 right: Reused, TLSv1.3, Cipher is TLS_CHACHA20_POLY1305_SHA256
# -> 1 wrong: New, (NONE), Cipher is (NONE); alert 47 illegal parameter; s_server: error:0A0000FD:SSL routines:tls_psk_do_binder:binder does not verify:../ssl/statem/extensions.c:1612:
# -> 2 right: New, (NONE), Cipher is (NONE); alert 40 handshake failure; s_server: error:0A000076:SSL routines:tls_choose_sigalg:no suitable signature algorithm:../ssl/t1_lib.c:3220:
# -> 2 wrong: New, (NONE), Cipher is (NONE); alert 40 handshake failure; s_server: error:0A000076:SSL routines:tls_choose_sigalg:no suitable signature algorithm:../ssl/t1_lib.c:3220:
# -> 3 right: New, TLSv1.3, Cipher is TLS_AES_256_GCM_SHA384
# -> 3 wrong: New, TLSv1.3, Cipher is TLS_AES_256_GCM_SHA384
# -> 4 right: Reused, TLSv1.3, Cipher is TLS_AES_128_GCM_SHA256
# -> 4 wrong: New, (NONE), Cipher is (NONE); alert 47 illegal parameter; s_server: error:0A0000FD:SSL routines:tls_psk_do_binder:binder does not verify:../ssl/statem/extensions.c:1612:
```

</details>

Bảng dưới gom kết quả. `s_client` đề nghị ba suite TLS 1.3 theo thứ tự mặc định TLS_AES_256_GCM_SHA384, TLS_CHACHA20_POLY1305_SHA256, TLS_AES_128_GCM_SHA256 ([ssl.h.in dòng 198-200](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/ssl.h.in#L198-L200)):

<div align="center">

| Server | PSK đúng | PSK sai |
|:---|:---|:---|
| 1. Không chứng chỉ, suite mặc định | Reused, TLS_CHACHA20_POLY1305_SHA256 | `illegal_parameter` (47), `binder does not verify` |
| 2. Không chứng chỉ, chỉ TLS_AES_256_GCM_SHA384 | `handshake_failure` (40), `no suitable signature algorithm` | Như PSK đúng |
| 3. Có chứng chỉ, suite mặc định | New, TLS_AES_256_GCM_SHA384 | Như PSK đúng |
| 4. Có chứng chỉ, chỉ TLS_AES_128_GCM_SHA256 | Reused, TLS_AES_128_GCM_SHA256 | `illegal_parameter` (47), `binder does not verify` |

</div>

- **Server không có chứng chỉ chọn suite SHA-256 đầu tiên của client** (ca 1). Suite đó là TLS_CHACHA20_POLY1305_SHA256 chứ không phải TLS_AES_128_GCM_SHA256, vì client xếp CHACHA20 trước. PSK hợp hàm băm, nên server kiểm binder. PSK đúng thì phiên được nối lại (`Reused`), PSK sai thì server báo `binder does not verify`.
- **PSK đúng và PSK sai cho cùng kết quả ở ca 2 và ca 3.** Suite dùng SHA-384, nên server bỏ PSK trước khi đọc binder. Ca 2 không có chứng chỉ để làm handshake không PSK, nên hỏng với `handshake_failure` lúc chọn thuật toán chữ ký ([t1_lib.c dòng 3214-3221](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L3214-L3221)). Ca 3 làm handshake đầy đủ bằng chứng chỉ (`New`), và không bên nào báo lỗi. Vì vậy thêm chứng chỉ cho một server dùng PSK ngoài làm PSK lặng lẽ không còn được dùng, khi client xếp suite SHA-384 lên đầu. OpenSSL chỉ để PSK ngoài ảnh hưởng tới việc chọn suite khi server không có chứng chỉ (bước 1).
- **Chứng chỉ không cứu được binder sai** (ca 4). PSK hợp hàm băm thì server kiểm binder, và binder sai là hủy handshake, dù server có thể làm handshake bằng chứng chỉ.

Early Secret = HKDF-Extract(0, PSK). Client đề nghị nhiều PSK thì tính một Early Secret cho mỗi PSK, vì chưa biết server sẽ chọn PSK nào. Server không chọn PSK nào thì client tính lại Early Secret với PSK bằng 0 ([RFC 9846 mục 7.1](https://www.rfc-editor.org/rfc/rfc9846#section-7.1)).

### 7.2. Binder

Binder chứng minh client giữ PSK, và gắn PSK với đúng ClientHello mang nó. Client đặt binder ở cuối extension `pre_shared_key`, và extension này phải đứng cuối ClientHello ([RFC 9846 mục 4.3.11](https://www.rfc-editor.org/rfc/rfc9846#section-4.3.11)). Binder tính như Finished, chỉ khác secret sinh ra finished_key: Finished dùng handshake traffic secret, binder dùng binder_key ([RFC 9846 mục 4.3.11.2](https://www.rfc-editor.org/rfc/rfc9846#section-4.3.11.2)):

$$
\begin{aligned}
\mathrm{binder\_key} &= \mathrm{DeriveSecret}(\mathrm{EarlySecret}, \texttt{"ext binder"}\ \text{or}\ \texttt{"res binder"}, \texttt{""}) \\
\mathrm{finished\_key} &= \mathrm{HKDFExpandLabel}(\mathrm{binder\_key}, \texttt{"finished"}, \texttt{""}, \mathrm{Hash.length}) \\
\mathrm{binder} &= \mathrm{HMAC}(\mathrm{finished\_key}, \mathrm{Hash}(\mathrm{Truncate}(\mathrm{ClientHello})))
\end{aligned}
$$

Ba quy tắc của binder:

- **ClientHello bị cắt trước danh sách binder.** Truncate giữ ClientHello từ header handshake tới hết trường `identities` của `pre_shared_key`. Nhưng các trường độ dài, gồm độ dài thông điệp, độ dài khối extension và độ dài extension `pre_shared_key`, vẫn tính như thể danh sách binder đã có mặt với đúng độ dài ([RFC 9846 mục 4.3.11.2](https://www.rfc-editor.org/rfc/rfc9846#section-4.3.11.2)). Mục 7.3 in các trường này từ RFC 8448.
- **Nhãn tách hai loại PSK.** `ext binder` dành cho PSK ngoài, `res binder` cho PSK nối lại. Cùng một PSK mà đổi nhãn thì binder khác, nên không ai dùng được PSK loại này thay cho loại kia ([RFC 9846 mục 7.1](https://www.rfc-editor.org/rfc/rfc9846#section-7.1)).
- **Sau HelloRetryRequest**, binder của ClientHello thứ hai băm transcript gồm ClientHello1 (dạng `message_hash`), HelloRetryRequest và ClientHello2 đã cắt ([RFC 9846 mục 4.3.11.2](https://www.rfc-editor.org/rfc/rfc9846#section-4.3.11.2)). Lab ở mục 7.4 chạy quy tắc này với `s_server`, ở cả nhánh đúng lẫn nhánh sai.

Binder băm bằng hàm băm gắn với PSK, vì client tính nó trước khi biết server chọn cipher suite nào. Sau HelloRetryRequest, `message_hash` trong transcript của binder lại băm ClientHello1 bằng hàm băm của suite mà HelloRetryRequest đã chọn, và hàm băm này có thể khác hàm băm của PSK ([RFC 9846 mục 4.3.11.2](https://www.rfc-editor.org/rfc/rfc9846#section-4.3.11.2)). RFC 8446 không có hai câu này ([RFC 8446 mục 4.2.11.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.11.2)), và RFC 9846 xếp việc làm rõ chúng vào các thay đổi kỹ thuật ([RFC 9846 mục 1.2](https://www.rfc-editor.org/rfc/rfc9846#section-1.2)). OpenSSL 3.0.2 tính đúng như RFC 9846: binder băm bằng hàm băm của PSK ([extensions.c dòng 1532-1581](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1532-L1581)), còn `message_hash` băm bằng hàm băm của handshake ([statem_lib.c dòng 2183-2217](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L2183-L2217)). Ở OpenSSL hai hàm băm này luôn trùng nhau. Sau HelloRetryRequest, client bỏ PSK nối lại có hàm băm khác suite ([extensions_clnt.c dòng 1017-1023](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L1017-L1023)), và báo lỗi nội bộ với PSK ngoài có hàm băm khác ([dòng 1091-1098](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L1091-L1098)). Server thì bỏ PSK có hàm băm khác trước khi kiểm binder (mục 7.1).

Server MUST kiểm binder trước khi nhận PSK, và MUST hủy handshake nếu binder sai ([RFC 9846 mục 4.3.11](https://www.rfc-editor.org/rfc/rfc9846#section-4.3.11)). Câu đó không nêu tên alert. Khi đó bên hủy nên (SHOULD) gửi alert có mô tả khớp ở [RFC 9846 mục 6.2](https://www.rfc-editor.org/rfc/rfc9846#section-6.2), và mô tả của `decrypt_error` nhắc thẳng binder sai. OpenSSL 3.0.2 so binder bằng `CRYPTO_memcmp`, rồi gửi `illegal_parameter` với lý do `binder does not verify` ([extensions.c dòng 1606-1613](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1606-L1613)). Binder có độ dài khác Hash.length bị chặn sớm hơn, với `decode_error` ([extensions_srvr.c dòng 1173-1197](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1173-L1197)). Lab ở mục 7.4 chạy cả hai ca.

### 7.3. Early traffic secret và early exporter

Hai secret còn lại của Early Secret dùng transcript chỉ gồm ClientHello, lần này là ClientHello đầy đủ, kể cả danh sách binder ([RFC 9846 mục 7.1](https://www.rfc-editor.org/rfc/rfc9846#section-7.1)):

$$
\begin{aligned}
\mathrm{client\_early\_traffic\_secret} &= \mathrm{DeriveSecret}(\mathrm{EarlySecret}, \texttt{"c e traffic"}, \mathrm{ClientHello}) \\
\mathrm{early\_exporter\_master\_secret} &= \mathrm{DeriveSecret}(\mathrm{EarlySecret}, \texttt{"e exp master"}, \mathrm{ClientHello})
\end{aligned}
$$

Khóa của dữ liệu 0-RTT và của EndOfEarlyData sinh từ `c e traffic`. Khóa này chỉ phụ thuộc PSK và ClientHello, không có phần nào do server góp. Vì vậy giao thức không bảo đảm forward secrecy cho dữ liệu 0-RTT: ai lấy được PSK về sau thì giải mã được dữ liệu đã ghi. Mức bảo đảm thật tùy cách server giữ ticket, và client không biết cách đó ([RFC 9846 mục 2.3](https://www.rfc-editor.org/rfc/rfc9846#section-2.3)). Kẻ tấn công cũng phát lại (replay) được dữ liệu 0-RTT ([resumption.md](../resumption/resumption.md) mục 5). Client không được gửi extension `early_data` sau HelloRetryRequest ([RFC 9846 mục 4.3.10](https://www.rfc-editor.org/rfc/rfc9846#section-4.3.10)), nên transcript của hai secret này luôn là ClientHello đầu tiên.

Chương trình dưới đây đi từ ticket ở [RFC 8448 mục 3](https://www.rfc-editor.org/rfc/rfc8448#section-3) tới handshake nối lại có 0-RTT ở [mục 4](https://www.rfc-editor.org/rfc/rfc8448#section-4). Nó tách các trường của NewSessionTicket, tính PSK, rồi tính lại mọi secret của mục 4, kể cả binder trên ClientHello đã cắt:

<details>
<summary>Code</summary>

```cpp
// RFC 8448 section 4: a resumed handshake with 0-RTT data
// (TLS_AES_128_GCM_SHA256). The PSK comes from the NewSessionTicket and the
// resumption master secret of section 3; every value the RFC prints is
// compared with the value computed here.
//   g++ -std=c++17 -O2 -Wall -Wextra resume.cpp -o resume -lcrypto
//   ./resume rfc8448.txt
#include "code/key_schedule.hpp"
#include "code/rfc8448.hpp"
#include <cstdio>
#include <set>

static const EVP_MD* md = EVP_sha256();
static std::set<bytes> transcripts;
static int calls = 0;

// Derive-Secret that also records which Messages it was called with
static bytes ds(const bytes& secret, const std::string& label, const bytes& messages) {
    calls++;
    transcripts.insert(messages);
    return derive_secret(md, secret, label, messages);
}

static void show(const char* what, const bytes& v, const bytes& rfc_value) {
    printf("%-28s %s...  %s\n", what, hex(v, 8).c_str(), v == rfc_value ? "same as RFC 8448" : "DIFFERENT");
}

static unsigned be(const bytes& b, size_t at, size_t n) {
    unsigned v = 0;
    for (size_t i = 0; i < n; i++) v = v << 8 | b[at + i];
    return v;
}

static bytes sub(const bytes& b, size_t at, size_t n) { return bytes(b.begin() + at, b.begin() + at + n); }

static bytes finished_msg(const bytes& verify_data) { return cat(bytes{20, 0, 0, 32}, verify_data); }

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    rfc8448 r(argv[1]);

    // Section 3: the ticket and the secret it refers to
    r.section("3.  Simple 1-RTT Handshake");
    bytes res3 = r.value("{client}  derive secret \"tls13 res master\"", "expanded");
    bytes nst = r.value("construct a NewSessionTicket", "NewSessionTicket");
    size_t ticket_at = 13 + nst[12] + 2, ext_at = ticket_at + be(nst, ticket_at - 2, 2);
    bytes nonce = sub(nst, 13, nst[12]), ticket = sub(nst, ticket_at, be(nst, ticket_at - 2, 2));
    printf("NewSessionTicket %zu bytes, type %u, length %u\n", nst.size(), nst[0], be(nst, 1, 3));
    printf("  @4   ticket_lifetime %u s\n", be(nst, 4, 4));
    printf("  @8   ticket_age_add  %08x\n", be(nst, 8, 4));
    printf("  @12  ticket_nonce    length %u: %s\n", nst[12], hex(nonce).c_str());
    printf("  @%zu  ticket          length %zu\n", ticket_at - 2, ticket.size());
    printf("  @%zu extensions      length %u: type %04x (early_data) max_early_data_size %u\n", ext_at,
           be(nst, ext_at, 2), be(nst, ext_at + 2, 2), be(nst, ext_at + 6, 4));
    printf("  end at %zu\n", ext_at + 2 + be(nst, ext_at, 2));
    printf("%-28s %s...  read from section 3\n", "res master", hex(res3, 8).c_str());
    bytes psk = expand_label(md, res3, "resumption", nonce, 32);
    show("PSK", psk, r.value("generate resumption secret", "expanded"));

    // Section 4: early secret and PSK binder
    r.section("4.  Resumed 0-RTT Handshake");
    show("PSK = IKM of early secret", psk, r.value("extract secret \"early\"", "IKM"));
    bytes early = hkdf_extract(md, zeros(md), psk);
    show("early secret", early, r.value("extract secret \"early\"", "secret"));
    bytes binder_key = ds(early, "res binder", {});
    show("binder_key (res binder)", binder_key, r.value("calculate PSK binder", "PRK"));
    bytes fin_key = expand_label(md, binder_key, "finished", {}, 32);
    show("binder finished key", fin_key, r.value("calculate PSK binder", "expanded"));

    bytes prefix = r.value("calculate PSK binder", "ClientHello prefix");
    bytes ch = r.value("{client}  send handshake record", "payload");
    printf("prefix %zu bytes, ClientHello %zu bytes, prefix = first %zu bytes: %s\n", prefix.size(), ch.size(),
           prefix.size(), prefix == sub(ch, 0, prefix.size()) ? "yes" : "no");
    size_t ext = 4 + 2 + 32 + 1 + prefix[38];
    ext += 2 + be(prefix, ext, 2);
    ext += 1 + prefix[ext];
    size_t psk_at = ext + 2;
    while (be(prefix, psk_at, 2) != 0x29) psk_at += 4 + be(prefix, psk_at + 2, 2);
    size_t ids = psk_at + 4, binders = ids + 2 + be(prefix, ids, 2);
    printf("  @1   handshake length  %u, ends at %u\n", be(prefix, 1, 3), 4 + be(prefix, 1, 3));
    printf("  @%zu  extensions length %u, ends at %zu\n", ext, be(prefix, ext, 2), ext + 2 + be(prefix, ext, 2));
    printf("  @%zu pre_shared_key    length %u, ends at %zu\n", psk_at + 2, be(prefix, psk_at + 2, 2),
           psk_at + 4 + be(prefix, psk_at + 2, 2));
    printf("  @%zu identities        length %u, ends at %zu\n", ids, be(prefix, ids, 2), binders);
    printf("  @%zu binders (only in ClientHello) length %u, ends at %zu\n", binders, be(ch, binders, 2),
           binders + 2 + be(ch, binders, 2));
    size_t age_at = binders - 4;
    printf("  identity: ticket %s, obfuscated_ticket_age %08x - ticket_age_add = %u ms\n",
           sub(prefix, ids + 4, ticket.size()) == ticket ? "same as NewSessionTicket" : "DIFFERENT",
           be(prefix, age_at, 4), be(prefix, age_at, 4) - be(nst, 8, 4));
    show("binder hash = Hash(prefix)", digest(md, prefix), r.value("calculate PSK binder", "binder hash"));
    bytes binder = hmac(md, fin_key, digest(md, prefix));
    show("binder", binder, r.value("calculate PSK binder", "finished"));
    show("binder = last 32 bytes of CH", binder, sub(ch, ch.size() - 32, 32));
    bytes ext_key = expand_label(md, derive_secret(md, early, "ext binder", {}), "finished", {}, 32);
    show("binder with \"ext binder\"", hmac(md, ext_key, digest(md, prefix)), binder);

    // 0-RTT: keys from the early secret and the whole ClientHello
    bytes c_e = ds(early, "c e traffic", ch);
    show("c e traffic [CH]", c_e, r.value("derive secret \"tls13 c e traffic\"", "expanded"));
    show("e exp master [CH]", ds(early, "e exp master", ch), r.value("derive secret \"tls13 e exp master\"", "expanded"));
    show("early data key", expand_label(md, c_e, "key", {}, 16),
         r.value("derive write traffic keys for early application data", "key expanded"));
    show("early data iv", expand_label(md, c_e, "iv", {}, 12),
         r.value("derive write traffic keys for early application data", "iv expanded"));

    // Handshake: X25519 with the client's private key and the server's public key
    bytes shared = x25519(r.value("{client}  create an ephemeral x25519", "private key"),
                          r.value("{server}  create an ephemeral x25519", "public key"));
    show("X25519 shared secret", shared, r.value("extract secret \"handshake\"", "IKM"));

    bytes hs = hkdf_extract(md, ds(early, "derived", {}), shared);
    show("handshake secret", hs, r.value("extract secret \"handshake\"", "secret"));
    bytes hello = cat(ch, r.value("construct a ServerHello", "ServerHello"));
    bytes c_hs = ds(hs, "c hs traffic", hello);
    show("c hs traffic [CH..SH]", c_hs, r.value("derive secret \"tls13 c hs traffic\"", "expanded"));
    bytes s_hs = ds(hs, "s hs traffic", hello);
    show("s hs traffic [CH..SH]", s_hs, r.value("derive secret \"tls13 s hs traffic\"", "expanded"));
    bytes until_ee = cat(hello, r.value("construct an EncryptedExtensions", "EncryptedExtensions"));
    bytes s_fin = hmac(md, expand_label(md, s_hs, "finished", {}, 32), digest(md, until_ee));
    show("server Finished [CH..EE]", s_fin, r.value("{server}  calculate finished \"tls13 finished\":", "finished"));
    bytes until_sf = cat(until_ee, finished_msg(s_fin));

    bytes master = hkdf_extract(md, ds(hs, "derived", {}), zeros(md));
    show("master secret", master, r.value("extract secret \"master\"", "secret"));
    show("c ap traffic [CH..SF]", ds(master, "c ap traffic", until_sf),
         r.value("derive secret \"tls13 c ap traffic\"", "expanded"));
    show("s ap traffic [CH..SF]", ds(master, "s ap traffic", until_sf),
         r.value("derive secret \"tls13 s ap traffic\"", "expanded"));
    show("exp master [CH..SF]", ds(master, "exp master", until_sf),
         r.value("derive secret \"tls13 exp master\"", "expanded"));

    bytes eoed = r.value("construct an EndOfEarlyData", "EndOfEarlyData");
    bytes c_key = expand_label(md, c_hs, "finished", {}, 32);
    bytes c_fin = hmac(md, c_key, digest(md, cat(until_sf, eoed)));
    bytes rfc_c_fin = r.value("{client}  calculate finished \"tls13 finished\":", "finished");
    show("client Finished [CH..EOED]", c_fin, rfc_c_fin);
    show("client Finished [CH..SF]", hmac(md, c_key, digest(md, until_sf)), rfc_c_fin);
    show("res master [CH..CF]", ds(master, "res master", cat(cat(until_sf, eoed), finished_msg(c_fin))),
         r.value("derive secret \"tls13 res master\"", "expanded"));

    size_t empty = transcripts.count(bytes{});
    printf("Derive-Secret calls %d, distinct Messages %zu: %zu empty, %zu handshake transcripts\n", calls,
           transcripts.size(), empty, transcripts.size() - empty);
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s https://www.rfc-editor.org/rfc/rfc8448.txt -o rfc8448.txt
g++ -std=c++17 -O2 -Wall -Wextra resume.cpp -o resume -lcrypto
./resume rfc8448.txt
# -> NewSessionTicket 205 bytes, type 4, length 201
# ->   @4   ticket_lifetime 30 s
# ->   @8   ticket_age_add  fad6aac5
# ->   @12  ticket_nonce    length 2: 0000
# ->   @15  ticket          length 178
# ->   @195 extensions      length 8: type 002a (early_data) max_early_data_size 1024
# ->   end at 205
# -> res master                   7df235f2031d2a05...  read from section 3
# -> PSK                          4ecd0eb6ec3b4d87...  same as RFC 8448
# -> PSK = IKM of early secret    4ecd0eb6ec3b4d87...  same as RFC 8448
# -> early secret                 9b2188e9b2fc6d64...  same as RFC 8448
# -> binder_key (res binder)      69fe131a3bbad5d6...  same as RFC 8448
# -> binder finished key          5588673e72cb59c8...  same as RFC 8448
# -> prefix 477 bytes, ClientHello 512 bytes, prefix = first 477 bytes: yes
# ->   @1   handshake length  508, ends at 512
# ->   @49  extensions length 461, ends at 512
# ->   @289 pre_shared_key    length 221, ends at 512
# ->   @291 identities        length 184, ends at 477
# ->   @477 binders (only in ClientHello) length 33, ends at 512
# ->   identity: ticket same as NewSessionTicket, obfuscated_ticket_age fad6aacb - ticket_age_add = 6 ms
# -> binder hash = Hash(prefix)   63224b2e4573f2d3...  same as RFC 8448
# -> binder                       3add4fb2d8fdf822...  same as RFC 8448
# -> binder = last 32 bytes of CH 3add4fb2d8fdf822...  same as RFC 8448
# -> binder with "ext binder"     2c43f20dd8a457f0...  DIFFERENT
# -> c e traffic [CH]             3fbbe6a60deb66c3...  same as RFC 8448
# -> e exp master [CH]            b2026866610937d7...  same as RFC 8448
# -> early data key               920205a5b7bf2115...  same as RFC 8448
# -> early data iv                6d475f0993c8e564...  same as RFC 8448
# -> X25519 shared secret         f44194756ff9ec9d...  same as RFC 8448
# -> handshake secret             005cb112fd8eb4cc...  same as RFC 8448
# -> c hs traffic [CH..SH]        2faac08f851d35fe...  same as RFC 8448
# -> s hs traffic [CH..SH]        fe927ae271312e8b...  same as RFC 8448
# -> server Finished [CH..EE]     48d3e0e1b3d907c6...  same as RFC 8448
# -> master secret                e2d32d4ed66dd378...  same as RFC 8448
# -> c ap traffic [CH..SF]        2abbf2b8e381d23d...  same as RFC 8448
# -> s ap traffic [CH..SF]        cc21f1bf8feb7dd5...  same as RFC 8448
# -> exp master [CH..SF]          3fd93d4ffddc98e6...  same as RFC 8448
# -> client Finished [CH..EOED]   7230a9c952c25cd6...  same as RFC 8448
# -> client Finished [CH..SF]     a101593a9a3f10d4...  DIFFERENT
# -> res master [CH..CF]          5e95bdf1f89005ea...  same as RFC 8448
# -> Derive-Secret calls 11, distinct Messages 5: 1 empty, 4 handshake transcripts
```

</details>

- **NewSessionTicket dài 205 byte.** Ticket sống 30 giây, `ticket_nonce` dài 2 byte `00 00`, ticket dài 178 byte, và extension `early_data` cho phép tối đa 1024 byte 0-RTT. PSK `4ecd0eb6...` là HKDF-Expand-Label của res master `7df235f2...` với nhãn `resumption` và context `00 00`. Đó cũng là IKM mà mục 4 của RFC đưa vào Early Secret.
- **binder_key `69fe131a...` là giá trị RFC in làm PRK ở bước `calculate PSK binder`.** RFC 8448 gọi binder là `finished`, vì binder dùng cùng phép tính với Finished.
- **Bốn trường độ dài cho thấy quy tắc cắt.** ClientHello đầy đủ dài 512 byte, phần được băm chỉ dài 477 byte. Độ dài thông điệp 508, độ dài khối extension 461 và độ dài extension `pre_shared_key` 221 đều kết thúc ở byte 512. Tức là chúng đã tính 35 byte của danh sách binder: 2 byte độ dài danh sách, 1 byte độ dài binder và 32 byte binder. Riêng `identities` kết thúc ở byte 477, đúng chỗ cắt.
- **Identity là ticket 178 byte của mục 3.** Tuổi ticket là `obfuscated_ticket_age` `fad6aacb` trừ `ticket_age_add` `fad6aac5`, tức 6 ms, theo [RFC 9846 mục 4.3.11.1](https://www.rfc-editor.org/rfc/rfc9846#section-4.3.11.1).
- **Binder `3add4fb2...` là 32 byte cuối của ClientHello trên dây.** Cùng PSK nhưng nhãn `ext binder` cho binder khác, `2c43f20d...`.
- **`c e traffic` và `e exp master` băm cả 512 byte**, kể cả binder, khác với binder chỉ băm 477 byte.
- **Handshake Secret khác mục 4.1 dù cùng dùng X25519**, vì salt của nó sinh từ Early Secret của PSK.
- **Finished của server băm tới EncryptedExtensions**, vì handshake PSK không có Certificate và CertificateVerify. Finished của client chỉ khớp khi transcript có EndOfEarlyData, 4 byte `05 00 00 00`. Bỏ thông điệp đó thì ra `a101593a...`, khác RFC.
- **11 lần Derive-Secret dùng 5 giá trị $M$ khác nhau.** Một giá trị là $M$ rỗng, dùng cho binder_key và hai bước `derived`. Bốn giá trị còn lại là transcript: tới ClientHello, tới ServerHello, tới Finished của server, và tới Finished của client. Bốn transcript này khớp với RFC 9846 mục 7.1: Derive-Secret dùng bốn transcript khác nhau trong handshake 0-RTT, và ba trong handshake 1-RTT.

### 7.4. Chế độ psk_ke

Chế độ `psk_ke` chỉ dùng PSK, không trao đổi khóa. Server MUST NOT gửi `key_share` ([RFC 9846 mục 4.3.9](https://www.rfc-editor.org/rfc/rfc9846#section-4.3.9)), và bí mật chung Z ở mục 3 được thay bằng 0. Khi đó mọi secret chỉ phụ thuộc PSK và transcript. Kẻ có PSK và capture giải mã được cả kết nối, tức không có forward secrecy. [ecdhe.md](../../../../security/key-exchange/ecdhe/ecdhe.md) mục 6.4 chạy đúng tấn công đó với ticket stateless của OpenSSL. OpenSSL chỉ nhận `psk_ke` khi bật `SSL_OP_ALLOW_NO_DHE_KEX` ([extensions_srvr.c dòng 553-558](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L553-L558)), tức tùy chọn `-allow_no_dhe_kex` của `s_server` ([opt.h dòng 193-194](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/include/opt.h#L193-L194)).

Ở chế độ `psk_ke`, client chỉ cần key schedule và AEAD. Chương trình dưới đây là một client TLS 1.3 như vậy, không dùng libssl. Nó dựng ClientHello với một PSK ngoài, tính binder, giải mã chuyến của server, kiểm Finished, gửi Finished của nó rồi tải trang. Web server chạy `openssl s_server -nocert -psk ... -allow_no_dhe_kex -www`. Script chạy client một lần đúng và so key log của client với key log của server.

Lần chạy `hrr` thử quy tắc binder sau HelloRetryRequest ở mục 7.2. `psk_ke` không có `key_share`, nên server không có nhóm nào để đòi lại. Vì vậy lần chạy này dùng chế độ `psk_dhe_ke`. ClientHello đầu đề nghị x25519 nhưng gửi `key_share` rỗng, tức không kèm khóa nào, để server tự chọn nhóm ([RFC 9846 mục 4.3.8](https://www.rfc-editor.org/rfc/rfc9846#section-4.3.8)). Server trả HelloRetryRequest chọn x25519. Client gửi ClientHello thứ hai với một khóa X25519, tính binder trên `message_hash`, HelloRetryRequest và ClientHello thứ hai đã cắt, rồi dùng bí mật chung X25519 làm Z. Script cũng so key log của lần chạy này. Sau đó nó chạy client tám lần, mỗi lần với một lỗi khác nhau và một server mới (mục 9). Lab dùng `office.sh` của [tls.md](../tls.md) mục 3 và `tlsnet.sh` của [handshake.md](../handshake/handshake.md) mục 3:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the delays of tlsnet.sh. The web server runs
# openssl s_server with one external PSK (identity "lab") and no certificate,
# and accepts psk_ke, PSK without key exchange, as well as psk_dhe_ke. The
# laptop runs psk_client: once correct, then once in psk_dhe_ke with a
# HelloRetryRequest ("hrr"), each with its secrets compared to the server's
# key log, then once with each key-schedule bug a to h, each against a fresh
# server. Needs no root:
#   unshare --user --map-root-user --net --mount bash psk.sh
. ./office.sh
. ./tlsnet.sh
psk=000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f
psk_server() {                                # psk_server [S_SERVER_OPTIONS]
    ip netns exec web openssl s_server -nocert -psk $psk -psk_identity lab -allow_no_dhe_kex -www \
        -accept 443 "$@" > /dev/null 2> /run/tls/server.err &
    server=$!
    until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
}
client() { ip netns exec laptop ./psk_client 198.51.100.10 lab $psk /run/tls/client.keys "$@" | sed 's/^/   /' || true; }

for mode in "" hrr; do
    echo "== ${mode:-correct}"
    psk_server -keylogfile /run/tls/server.keys
    client $mode
    tls_stop
    grep -v '^#' /run/tls/server.keys | sort > /run/tls/server.sorted
    if sort /run/tls/client.keys | cmp -s - /run/tls/server.sorted; then verdict=same; else verdict=different; fi
    echo "   key log: $(wc -l < /run/tls/client.keys) lines, $verdict as the server's"
    rm /run/tls/client.keys /run/tls/server.keys   # s_server appends to its key log
done
for b in a b c d e f g h; do
    echo "== bug $b"
    psk_server
    client $b
    sleep 0.2
    tls_stop
    line=$(grep ':error:' /run/tls/server.err | cut -d: -f2-)   # field 1 is a thread id
    echo "   s_server: ${line:-nothing on stderr}"
done
```

```cpp
// A TLS 1.3 client built from the key schedule of key_schedule.hpp and
// AES-128-GCM only, no libssl: one external PSK in psk_ke mode (no key_share,
// so the asymmetric shared secret input is Hash.length zero bytes) and
// TLS_AES_128_GCM_SHA256. It fetches / from "openssl s_server -www", prints
// what it checks, and writes its secrets to a key log in the NSS format.
// With "hrr" it uses psk_dhe_ke instead: ClientHello1 offers x25519 with an
// empty key_share, the server answers with a HelloRetryRequest, and the
// binder of ClientHello2 covers message_hash(ClientHello1), the
// HelloRetryRequest and Truncate(ClientHello2); X25519 gives the shared secret.
// An optional letter puts one key-schedule bug in:
//   a  HkdfLabel without the "tls13 " prefix
//   b  Derive-Secret(., ., "") hashes nothing: zero-length context
//   c  transcript of message bodies, without the 4-byte handshake headers
//   d  SHA-384 instead of SHA-256 (the binder becomes 48 bytes)
//   e  label "res binder" instead of "ext binder" for this external PSK
//   f  wrong PSK: last byte flipped
//   g  empty string instead of Hash.length zero bytes as the shared secret
//   h  the "hrr" run, but the ClientHello2 binder hashes Truncate(ClientHello2)
//      alone, as if there had been no HelloRetryRequest
//   g++ -std=c++17 -O2 -Wall -Wextra psk_client.cpp -o psk_client -lcrypto
//   ./psk_client 198.51.100.10 lab <psk hex> client.keys [hrr | a-h]
#include "code/key_schedule.hpp"
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdio>
#include <fstream>

static const EVP_MD* md = EVP_sha256();
static char bug = 0;
static int fd;

static bytes u16(size_t v) { return {static_cast<unsigned char>(v >> 8), static_cast<unsigned char>(v)}; }
static bytes u24(size_t v) { return cat(bytes{static_cast<unsigned char>(v >> 16)}, u16(v)); }
static bytes str(const std::string& s) { return bytes(s.begin(), s.end()); }

static bytes label(const bytes& secret, const std::string& name, const bytes& ctx, size_t len) {
    if (bug != 'a') return expand_label(md, secret, name, ctx, len);
    bytes info = cat(cat(u16(len), bytes{static_cast<unsigned char>(name.size())}), str(name));
    info.push_back(static_cast<unsigned char>(ctx.size()));
    return hkdf_expand(md, secret, cat(info, ctx), len);
}

static bytes derive(const bytes& secret, const std::string& name, const bytes& msgs) {
    bytes ctx = digest(md, msgs);
    if (bug == 'b' && msgs.empty()) ctx.clear();
    return label(secret, name, ctx, hash_len(md));
}

// What a whole handshake message adds to the transcript.
static bytes entry(const bytes& msg) {
    if (bug == 'c') return bytes(msg.begin() + 4, msg.end());
    return msg;
}

// ClientHello1 in the transcript after a HelloRetryRequest (RFC 9846 section
// 4.1): type message_hash (254), 3-byte length Hash.length, Hash(ClientHello1).
static bytes message_hash(const bytes& ch1) { return cat(cat(bytes{254}, u24(hash_len(md))), digest(md, ch1)); }

// verify_data of Finished, and the PSK binder (RFC 9846 section 4.5.3).
static bytes finished(const bytes& base, const bytes& transcript) {
    return hmac(md, label(base, "finished", {}, hash_len(md)), digest(md, transcript));
}

// Extensions before pre_shared_key. psk_ke: supported_versions TLS 1.3 and
// psk_key_exchange_modes psk_ke. psk_dhe_ke: the same with psk_dhe_ke,
// supported_groups x25519, key_share with SHARES, and the cookie extension of
// the HelloRetryRequest if it had one.
static const bytes ke_exts = {0, 43, 0, 3, 2, 3, 4, 0, 45, 0, 2, 1, 0};

static bytes dhe_exts(const bytes& shares, const bytes& cookie) {
    bytes e = {0, 43, 0, 3, 2, 3, 4, 0, 45, 0, 2, 1, 1, 0, 10, 0, 4, 0, 2, 0, 0x1d};
    e = cat(cat(cat(e, bytes{0, 51}), u16(2 + shares.size())), cat(u16(shares.size()), shares));
    return cat(e, cookie);
}

// Truncate(ClientHello): the ClientHello without the binders list, its length
// fields set as if the list were there.
static bytes truncated_hello(const bytes& random, const std::string& id, bytes exts) {
    size_t binders_size = 2 + 1 + hash_len(md);
    bytes identities = cat(cat(u16(id.size()), str(id)), bytes{0, 0, 0, 0});   // obfuscated_ticket_age 0
    identities = cat(u16(identities.size()), identities);
    exts = cat(cat(cat(exts, bytes{0, 41}), u16(identities.size() + binders_size)), identities);
    bytes body = cat(cat(bytes{3, 3}, random), bytes{0, 0, 2, 0x13, 0x01, 1, 0});   // no session id, 0x1301, null
    body = cat(cat(body, u16(exts.size() + binders_size)), exts);
    return cat(cat(bytes{1}, u24(body.size() + binders_size)), body);
}

static bytes with_binder(const bytes& ch, const bytes& binder) {
    return cat(cat(ch, u16(binder.size() + 1)), cat(bytes{static_cast<unsigned char>(binder.size())}, binder));
}

static EVP_PKEY* x25519_key(bytes& pub) {
    EVP_PKEY* key = EVP_PKEY_Q_keygen(nullptr, nullptr, "X25519");
    size_t n = 32;
    pub.resize(n);
    EVP_PKEY_get_raw_public_key(key, pub.data(), &n);
    return key;
}

static bytes x25519(EVP_PKEY* key, const bytes& peer_pub) {
    EVP_PKEY* peer = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, peer_pub.data(), peer_pub.size());
    EVP_PKEY_CTX* c = EVP_PKEY_CTX_new(key, nullptr);
    bytes out(32);
    size_t n = out.size();
    EVP_PKEY_derive_init(c);
    EVP_PKEY_derive_set_peer(c, peer);
    EVP_PKEY_derive(c, out.data(), &n);
    EVP_PKEY_CTX_free(c);
    EVP_PKEY_free(peer);
    return out;
}

struct keys {
    bytes key, iv;
    uint64_t seq = 0;
};

static keys traffic(const bytes& secret) { return {label(secret, "key", {}, 16), label(secret, "iv", {}, 12)}; }

static bytes nonce(const keys& k) {
    bytes n = k.iv;
    for (int i = 0; i < 8; i++) n[11 - i] ^= static_cast<unsigned char>(k.seq >> (8 * i));
    return n;
}

static void send_bytes(const bytes& b) { send(fd, b.data(), b.size(), 0); }

static void seal(keys& k, unsigned char type, bytes data) {
    data.push_back(type);
    bytes head = cat(bytes{23, 3, 3}, u16(data.size() + 16));
    bytes out(data.size() + 16);
    int len = 0;
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    EVP_EncryptInit_ex(c, EVP_aes_128_gcm(), nullptr, k.key.data(), nonce(k).data());
    EVP_EncryptUpdate(c, nullptr, &len, head.data(), 5);
    EVP_EncryptUpdate(c, out.data(), &len, data.data(), data.size());
    EVP_EncryptFinal_ex(c, out.data() + len, &len);
    EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_GET_TAG, 16, out.data() + data.size());
    EVP_CIPHER_CTX_free(c);
    k.seq++;
    send_bytes(cat(head, out));
}

static bool read_n(bytes& b, size_t n) {
    b.resize(n);
    for (size_t got = 0; got < n;) {
        ssize_t r = recv(fd, b.data() + got, n - got, 0);
        if (r <= 0) return false;
        got += r;
    }
    return true;
}

static const char* alert_name(int d) {
    switch (d) {
        case 0: return "close_notify";
        case 47: return "illegal_parameter";
        case 50: return "decode_error";
    }
    return "?";
}

// One record; plaintext alerts end the program. Returns false on EOF.
static bool read_record(bytes& head, bytes& body) {
    if (!read_n(head, 5) || !read_n(body, head[3] << 8 | head[4])) return false;
    if (head[0] == 21) {
        printf("received alert: level %d, description %d (%s)\n", body[0], body[1], alert_name(body[1]));
        exit(1);
    }
    return true;
}

// The next plaintext handshake record (ServerHello or HelloRetryRequest);
// skips ChangeCipherSpec.
static bytes read_hello() {
    bytes head, body;
    do {
        if (!read_record(head, body)) {
            printf("connection closed\n");
            exit(1);
        }
    } while (head[0] == 20);
    return body;
}

// Decrypts one TLSCiphertext; returns the inner content type.
static int open_record(keys& k, const bytes& head, bytes& body) {
    size_t n = body.size() - 16;
    bytes out(n);
    int len = 0;
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    EVP_DecryptInit_ex(c, EVP_aes_128_gcm(), nullptr, k.key.data(), nonce(k).data());
    EVP_DecryptUpdate(c, nullptr, &len, head.data(), 5);
    EVP_DecryptUpdate(c, out.data(), &len, body.data(), n);
    EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_SET_TAG, 16, body.data() + n);
    int ok = EVP_DecryptFinal_ex(c, out.data() + len, &len);
    EVP_CIPHER_CTX_free(c);
    if (ok <= 0) {
        printf("record %llu: AEAD tag does not verify\n", static_cast<unsigned long long>(k.seq));
        exit(1);
    }
    k.seq++;
    while (out.back() == 0) out.pop_back();
    int type = out.back();
    out.pop_back();
    body = out;
    return type;
}

static size_t message_size(const bytes& b) { return 4 + (static_cast<size_t>(b[1]) << 16 | b[2] << 8 | b[3]); }

// Next whole handshake message protected by K; skips ChangeCipherSpec.
static bytes next_message(keys& k, bytes& buf) {
    while (buf.size() < 4 || buf.size() < message_size(buf)) {
        bytes head, body;
        if (!read_record(head, body)) {
            printf("connection closed\n");
            exit(1);
        }
        if (head[0] == 20) continue;
        if (open_record(k, head, body) == 21) {
            printf("received alert: level %d, description %d (%s)\n", body[0], body[1], alert_name(body[1]));
            exit(1);
        }
        buf = cat(buf, body);
    }
    size_t n = message_size(buf);
    bytes msg(buf.begin(), buf.begin() + n);
    buf.erase(buf.begin(), buf.begin() + n);
    return msg;
}

// ServerHello or HelloRetryRequest: legacy_version, random, session id, suite,
// compression, extensions. key_share keeps the extension data, cookie the
// whole extension.
struct hello {
    unsigned suite = 0, version = 0, selected = 0xffff;
    bytes key_share, cookie;
};

static hello parse_hello(const bytes& sh) {
    hello h;
    size_t p = 4 + 2 + 32;
    p += 1 + sh[p];
    h.suite = sh[p] << 8 | sh[p + 1];
    p += 2 + 1 + 2;
    for (size_t n = 0; p + 4 <= sh.size(); p += 4 + n) {
        unsigned type = sh[p] << 8 | sh[p + 1];
        n = sh[p + 2] << 8 | sh[p + 3];
        if (type == 43) h.version = sh[p + 4] << 8 | sh[p + 5];
        if (type == 41) h.selected = sh[p + 4] << 8 | sh[p + 5];
        if (type == 51) h.key_share = bytes(sh.begin() + p + 4, sh.begin() + p + 4 + n);
        if (type == 44) h.cookie = bytes(sh.begin() + p, sh.begin() + p + 4 + n);
    }
    return h;
}

int main(int argc, char** argv) {
    if (argc < 5) return 1;
    std::string id = argv[2];
    bytes psk = from_hex(argv[3]);
    std::string mode = argc > 5 ? argv[5] : "";
    bool hrr = mode == "hrr" || mode == "h";
    if (mode.size() == 1) bug = mode[0];
    if (bug == 'd') md = EVP_sha384();
    if (bug == 'f') psk.back() ^= 1;
    size_t hl = hash_len(md);
    bytes random(32);
    std::ifstream("/dev/urandom", std::ios::binary).read(reinterpret_cast<char*>(random.data()), 32);

    bytes early = hkdf_extract(md, zeros(md), psk);
    bytes binder_key = derive(early, bug == 'e' ? "res binder" : "ext binder", {});
    bytes ch = truncated_hello(random, id, hrr ? dhe_exts({}, {}) : ke_exts);
    bytes binder = finished(binder_key, entry(ch));
    ch = with_binder(ch, binder);
    printf("ClientHello: %zu bytes, binder %zu bytes\n", ch.size(), binder.size());

    fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(443);
    inet_pton(AF_INET, argv[1], &sa.sin_addr);
    if (connect(fd, reinterpret_cast<sockaddr*>(&sa), sizeof sa) != 0) return 1;
    send_bytes(cat(cat(bytes{22, 3, 1}, u16(ch.size())), ch));

    bytes sh = read_hello(), transcript = entry(ch);
    EVP_PKEY* key = nullptr;
    if (hrr) {
        // A HelloRetryRequest is a ServerHello whose random is SHA-256("HelloRetryRequest").
        hello r = parse_hello(sh);
        if (bytes(sh.begin() + 6, sh.begin() + 38) != digest(EVP_sha256(), str("HelloRetryRequest"))) {
            printf("ServerHello instead of HelloRetryRequest\n");
            return 1;
        }
        printf("HelloRetryRequest: %zu bytes, selected group %s, cookie %s\n", sh.size(), hex(r.key_share).c_str(),
               r.cookie.empty() ? "absent" : "present");
        if (r.key_share != bytes{0, 0x1d}) return 1;

        bytes pub;
        key = x25519_key(pub);
        bytes ch2 = truncated_hello(random, id, dhe_exts(cat(cat(bytes{0, 0x1d}, u16(pub.size())), pub), r.cookie));
        bytes mh = message_hash(ch), retry = sh;
        if (bug == 'h') {   // as if there had been no HelloRetryRequest
            mh.clear();
            retry.clear();
        }
        printf("ClientHello2 binder transcript: message_hash %zu + HelloRetryRequest %zu"
               " + Truncate(ClientHello2) %zu bytes\n", mh.size(), retry.size(), ch2.size());
        binder = finished(binder_key, cat(cat(mh, retry), ch2));
        ch2 = with_binder(ch2, binder);
        printf("ClientHello2: %zu bytes, binder %zu bytes\n", ch2.size(), binder.size());
        send_bytes(cat(cat(bytes{22, 3, 3}, u16(ch2.size())), ch2));
        transcript = cat(cat(message_hash(ch), sh), ch2);
        sh = read_hello();
    }

    hello h = parse_hello(sh);
    printf("ServerHello: %zu bytes, cipher suite %04x, supported_versions %04x, selected_identity %u, key_share %s\n",
           sh.size(), h.suite, h.version, h.selected, h.key_share.empty() ? "absent" : "present");
    if (h.suite != 0x1301 || h.version != 0x0304 || h.selected != 0 || h.key_share.empty() == hrr) return 1;

    // psk_ke: the asymmetric shared secret input is Hash.length zero bytes.
    // psk_dhe_ke: the X25519 shared secret with the server's key_share
    // (group 2 bytes, key length 2 bytes, key).
    transcript = cat(transcript, entry(sh));
    bytes shared = zeros(md);
    if (bug == 'g') shared.clear();
    if (hrr) shared = x25519(key, bytes(h.key_share.begin() + 4, h.key_share.end()));
    EVP_PKEY_free(key);
    bytes hs = hkdf_extract(md, derive(early, "derived", {}), shared);
    bytes c_hs = derive(hs, "c hs traffic", transcript), s_hs = derive(hs, "s hs traffic", transcript);
    keys ck = traffic(c_hs), sk = traffic(s_hs);
    bytes buf;
    for (;;) {
        bytes msg = next_message(sk, buf);
        if (msg[0] == 20) {
            bool ok = bytes(msg.begin() + 4, msg.end()) == finished(s_hs, transcript);
            printf("server Finished: %s\n", ok ? "verify_data matches" : "verify_data differs");
            if (!ok) return 1;
            transcript = cat(transcript, entry(msg));
            break;
        }
        printf("handshake message type %d, %zu bytes\n", msg[0], msg.size());
        transcript = cat(transcript, entry(msg));
    }

    bytes master = hkdf_extract(md, derive(hs, "derived", {}), zeros(md));
    bytes c_ap = derive(master, "c ap traffic", transcript), s_ap = derive(master, "s ap traffic", transcript);
    bytes exp = derive(master, "exp master", transcript);
    seal(ck, 22, cat(cat(bytes{20}, u24(hl)), finished(c_hs, transcript)));
    std::ofstream log(argv[4]);
    const std::pair<const char*, const bytes*> lines[] = {
        {"CLIENT_HANDSHAKE_TRAFFIC_SECRET", &c_hs}, {"SERVER_HANDSHAKE_TRAFFIC_SECRET", &s_hs},
        {"CLIENT_TRAFFIC_SECRET_0", &c_ap},         {"SERVER_TRAFFIC_SECRET_0", &s_ap},
        {"EXPORTER_SECRET", &exp}};
    for (auto& l : lines) log << l.first << ' ' << hex(random) << ' ' << hex(*l.second) << '\n';

    keys cak = traffic(c_ap), sak = traffic(s_ap);
    seal(cak, 23, str("GET / HTTP/1.0\r\n\r\n"));
    std::string response;
    bytes head, body_in;
    while (read_record(head, body_in)) {
        int type = open_record(sak, head, body_in);
        if (type == 22) printf("handshake message type %d, %zu bytes\n", body_in[0], body_in.size());
        if (type == 23) {
            printf("application data, %zu bytes\n", body_in.size());
            response += std::string(body_in.begin(), body_in.end());
        }
        if (type == 21) {
            printf("received alert: level %d, description %d (%s)\n", body_in[0], body_in[1], alert_name(body_in[1]));
            break;
        }
    }
    printf("response: %zu bytes, first line: %s\n", response.size(), response.substr(0, response.find('\r')).c_str());
    size_t at = response.find("Cipher is"), start = response.rfind('\n', at) + 1;
    printf("server page: %s\n", response.substr(start, response.find('\n', at) - start).c_str());
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra psk_client.cpp -o psk_client -lcrypto
unshare --user --map-root-user --net --mount bash psk.sh
# -> == correct
# ->    ClientHello: 110 bytes, binder 32 bytes
# ->    ServerHello: 56 bytes, cipher suite 1301, supported_versions 0304, selected_identity 0, key_share absent
# ->    handshake message type 8, 6 bytes
# ->    server Finished: verify_data matches
# ->    handshake message type 4, 217 bytes
# ->    application data, 3776 bytes
# ->    received alert: level 1, description 0 (close_notify)
# ->    response: 3776 bytes, first line: HTTP/1.0 200 ok
# ->    server page: Reused, TLSv1.3, Cipher is TLS_AES_128_GCM_SHA256
# ->    key log: 5 lines, same as the server's
# -> == hrr
# ->    ClientHello: 124 bytes, binder 32 bytes
# ->    HelloRetryRequest: 56 bytes, selected group 001d, cookie absent
# ->    ClientHello2 binder transcript: message_hash 36 + HelloRetryRequest 56 + Truncate(ClientHello2) 125 bytes
# ->    ClientHello2: 160 bytes, binder 32 bytes
# ->    ServerHello: 96 bytes, cipher suite 1301, supported_versions 0304, selected_identity 0, key_share present
# ->    handshake message type 8, 6 bytes
# ->    server Finished: verify_data matches
# ->    handshake message type 4, 217 bytes
# ->    application data, 3823 bytes
# ->    received alert: level 1, description 0 (close_notify)
# ->    response: 3823 bytes, first line: HTTP/1.0 200 ok
# ->    server page: Reused, TLSv1.3, Cipher is TLS_AES_128_GCM_SHA256
# ->    key log: 5 lines, same as the server's
# -> == bug a
# ->    ClientHello: 110 bytes, binder 32 bytes
# ->    received alert: level 2, description 47 (illegal_parameter)
# ->    s_server: error:0A0000FD:SSL routines:tls_psk_do_binder:binder does not verify:../ssl/statem/extensions.c:1612:
# -> == bug b
# ->    ClientHello: 110 bytes, binder 32 bytes
# ->    received alert: level 2, description 47 (illegal_parameter)
# ->    s_server: error:0A0000FD:SSL routines:tls_psk_do_binder:binder does not verify:../ssl/statem/extensions.c:1612:
# -> == bug c
# ->    ClientHello: 110 bytes, binder 32 bytes
# ->    received alert: level 2, description 47 (illegal_parameter)
# ->    s_server: error:0A0000FD:SSL routines:tls_psk_do_binder:binder does not verify:../ssl/statem/extensions.c:1612:
# -> == bug d
# ->    ClientHello: 126 bytes, binder 48 bytes
# ->    received alert: level 2, description 50 (decode_error)
# ->    s_server: error:0A00006E:SSL routines:tls_parse_ctos_psk:bad extension:../ssl/statem/extensions_srvr.c:1189:
# -> == bug e
# ->    ClientHello: 110 bytes, binder 32 bytes
# ->    received alert: level 2, description 47 (illegal_parameter)
# ->    s_server: error:0A0000FD:SSL routines:tls_psk_do_binder:binder does not verify:../ssl/statem/extensions.c:1612:
# -> == bug f
# ->    ClientHello: 110 bytes, binder 32 bytes
# ->    received alert: level 2, description 47 (illegal_parameter)
# ->    s_server: error:0A0000FD:SSL routines:tls_psk_do_binder:binder does not verify:../ssl/statem/extensions.c:1612:
# -> == bug g
# ->    ClientHello: 110 bytes, binder 32 bytes
# ->    ServerHello: 56 bytes, cipher suite 1301, supported_versions 0304, selected_identity 0, key_share absent
# ->    record 0: AEAD tag does not verify
# ->    s_server: nothing on stderr
# -> == bug h
# ->    ClientHello: 124 bytes, binder 32 bytes
# ->    HelloRetryRequest: 56 bytes, selected group 001d, cookie absent
# ->    ClientHello2 binder transcript: message_hash 0 + HelloRetryRequest 0 + Truncate(ClientHello2) 125 bytes
# ->    ClientHello2: 160 bytes, binder 32 bytes
# ->    received alert: level 2, description 47 (illegal_parameter)
# ->    s_server: error:0A0000FD:SSL routines:tls_psk_do_binder:binder does not verify:../ssl/statem/extensions.c:1612:
```

</details>

Các dòng sau `== correct` cho thấy:

- **Handshake xong, và hai key log trùng nhau.** Server trả `HTTP/1.0 200 ok`, và trang của nó ghi `Reused, TLSv1.3, Cipher is TLS_AES_128_GCM_SHA256`, tức server coi đây là handshake dùng PSK. Năm secret mà client tự tính trùng từng byte với năm dòng `s_server` ghi.
- **ClientHello 110 byte chỉ có ba extension**: `supported_versions`, `psk_key_exchange_modes` với `psk_ke`, và `pre_shared_key`. Không có `key_share` hay `supported_groups`. Binder dài 32 byte, bằng Hash.length của SHA-256.
- **ServerHello 56 byte không có `key_share`**, đúng quy tắc của `psk_ke`. Nó chỉ có `supported_versions` và `pre_shared_key` với `selected_identity` 0. ClientHello không có `key_share`, nên OpenSSL tính Handshake Secret với đầu vào NULL ([extensions_srvr.c dòng 1603-1610](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1603-L1610)), và KDF thay NULL bằng Hash.length byte 0 ([hkdf.c dòng 601-604](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L601-L604)).
- **EncryptedExtensions dài 6 byte**: header 4 byte và danh sách extension rỗng 2 byte. Giải mã được nó nghĩa là client đã tính đúng Handshake Secret.
- **Một NewSessionTicket dài 217 byte.** Server chỉ gửi một ticket sau handshake dùng PSK ([statem_srvr.c dòng 526-535](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L526-L535)). Trừ header 4 byte, lifetime 4, `ticket_age_add` 4, nonce 1 + 8, độ dài ticket 2 và độ dài extension 2 thì ticket dài $217 - 25 = 192$ byte.
- **Trang dài 3776 byte, và độ dài đổi theo tham số của server.** Trang của `-www` in lại cả dòng lệnh của `s_server`, kể cả PSK ([s_server.c dòng 3172-3190](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L3172-L3190)). Đừng dùng `-www` với một PSK thật.

Các dòng sau `== hrr` cho thấy quy tắc binder sau HelloRetryRequest:

- **ClientHello đầu dài 124 byte**, tức 110 byte của lần chạy đúng cộng `supported_groups` 8 byte và `key_share` rỗng 6 byte. Binder của nó băm Truncate(ClientHello1), như mọi ClientHello đầu.
- **HelloRetryRequest dài 56 byte, chọn nhóm `001d` (x25519), và không có cookie.** OpenSSL chỉ gửi cookie ở chế độ stateless, và `s_server` chỉ gọi `SSL_stateless()` khi không chạy `-www` ([s_server.c dòng 2799-2816](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L2799-L2816), [dòng 2709](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L2709)). Client nhận ra HelloRetryRequest nhờ trường random bằng SHA-256 của chuỗi `HelloRetryRequest` ([RFC 9846 mục 4.2.3](https://www.rfc-editor.org/rfc/rfc9846#section-4.2.3)).
- **Binder của ClientHello thứ hai băm 217 byte**: `message_hash` 36 byte, HelloRetryRequest 56 byte và Truncate(ClientHello2) 125 byte. `message_hash` gồm loại 1 byte, độ dài 3 byte và SHA-256 32 byte của ClientHello đầu. ClientHello thứ hai dài 160 byte, tức 124 byte cộng một mục khóa X25519 36 byte (nhóm 2, độ dài 2, khóa 32). Truncate bỏ 35 byte của danh sách binder.
- **Server nhận binder và nối lại phiên.** ServerHello dài 96 byte, tức 56 byte của lần chạy đúng cộng `key_share` 40 byte. Trang ghi `Reused`, và key log hai bên trùng nhau. Vậy transcript bắt đầu bằng `message_hash` và Handshake Secret tính từ bí mật chung X25519 khớp với cách OpenSSL tính.
- **Trang dài 3823 byte, hơn lần chạy đúng 47 byte.** Client gửi `supported_groups`, nên trang của `s_server` có thêm hai dòng `Supported groups: x25519` và `Shared groups: x25519` ([s_server.c dòng 3233](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L3233), [s_cb.c dòng 350-384](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/lib/s_cb.c#L350-L384)). Hai dòng này dài $25 + 22 = 47$ byte, kể cả ký tự xuống dòng.

Các dòng `== bug` là ca lỗi, giải thích ở mục 9.

## 8. Exporter

Exporter cho ứng dụng một chuỗi byte bí mật gắn với đúng một kết nối TLS, để dẫn khóa cho giao thức khác ([RFC 9846 mục 7.5](https://www.rfc-editor.org/rfc/rfc9846#section-7.5)):

$$
\mathrm{TLSExporter}(\mathrm{label}, \mathrm{context}, L) = \mathrm{HKDFExpandLabel}(\mathrm{DeriveSecret}(\mathrm{Secret}, \mathrm{label}, \texttt{""}), \texttt{"exporter"}, \mathrm{Hash}(\mathrm{context}), L)
$$

Secret là exporter master secret. Early exporter master secret chỉ được dùng khi ứng dụng chỉ định rõ. Phép tính có hai tầng. Tầng trong là Derive-Secret với nhãn của ứng dụng và context Hash(""), nên mỗi nhãn có một secret riêng. Tầng ngoài là HKDF-Expand-Label với nhãn `exporter`, context là bản băm của context ứng dụng, và độ dài $L$ ứng dụng cần. Khi biết trước mọi nhãn sẽ dùng, RFC khuyên (SHOULD) tính trước tầng trong cho từng nhãn rồi xóa exporter master secret ([RFC 9846 phụ lục F.1.4](https://www.rfc-editor.org/rfc/rfc9846#appendix-F.1.4)).

Bốn quy tắc khi dùng exporter:

- **Không có context và context rỗng cho cùng giá trị**, vì cả hai đều băm chuỗi rỗng ([RFC 9846 mục 7.5](https://www.rfc-editor.org/rfc/rfc9846#section-7.5)). TLS 1.2 thì khác. Ở đó, có context thì độ dài context được ghép vào seed của PRF, kể cả khi context rỗng, nên hai trường hợp ra hai giá trị ([RFC 5705 mục 4](https://www.rfc-editor.org/rfc/rfc5705#section-4)).
- **Nhãn phải được đăng ký với IANA**, trừ nhãn bắt đầu bằng `EXPERIMENTAL`, dành cho dùng riêng ([RFC 5705 mục 4](https://www.rfc-editor.org/rfc/rfc5705#section-4)). Nhãn đi qua HkdfLabel nên dài tối đa 249 byte (mục 2.1).
- **Độ dài nằm trong HkdfLabel**, nên exporter 16 byte không phải tiền tố của exporter 32 byte với cùng nhãn và context. EAP-TLS 1.3 vì vậy đòi bên dùng xin đủ độ dài rồi tự cắt phần cần dùng ([RFC 9190 mục 2.3](https://www.rfc-editor.org/rfc/rfc9190#section-2.3)).
- **Early exporter chỉ có khi client gửi 0-RTT, và kẻ phát lại (replay) ClientHello tính ra cùng early exporter** ([RFC 9846 phụ lục F.5.1](https://www.rfc-editor.org/rfc/rfc9846#appendix-F.5.1)). Cùng phụ lục không cho (SHOULD NOT) dùng nó sinh khóa cho chiều server tới client. RFC còn khuyên (RECOMMENDED) một API riêng cho early exporter, để ứng dụng không lấy nhầm early exporter thay cho exporter thường hay ngược lại ([RFC 9846 mục 7.5](https://www.rfc-editor.org/rfc/rfc9846#section-7.5)). OpenSSL có hàm riêng `SSL_export_keying_material_early()`.

Hai giao thức dùng exporter:

- **EAP-TLS 1.3**, xác thực bằng chứng chỉ trong mạng Wi-Fi dùng IEEE 802.1X ([RFC 9190 mục 1](https://www.rfc-editor.org/rfc/rfc9190#section-1)). Nó lấy `TLS-Exporter("EXPORTER_EAP_TLS_Key_Material", 0x0D, 128)`. 64 byte đầu là MSK, 64 byte sau là EMSK ([RFC 9190 mục 2.3](https://www.rfc-editor.org/rfc/rfc9190#section-2.3)).
- **DTLS-SRTP**, dẫn khóa cho SRTP từ DTLS. Nó dùng nhãn `EXTRACTOR-dtls_srtp`, context rỗng, và xin $2 \cdot (\mathrm{key} + \mathrm{salt})$ byte, rồi cắt thành khóa và salt SRTP của client và của server ([RFC 5764 mục 4.2](https://www.rfc-editor.org/rfc/rfc5764#section-4.2)).

Lab dưới đây so exporter của OpenSSL với giá trị tự tính từ key log. Web server chạy `openssl s_server` có bật 0-RTT, và in exporter của nó sau mỗi handshake. Laptop chạy một chương trình mở ba kết nối: một handshake đầy đủ, một lần nối lại có 0-RTT, và một kết nối TLS 1.2 để so. Chương trình lấy `EXPORTER_SECRET` và `EARLY_EXPORTER_SECRET` qua callback key log, tính lại từng giá trị bằng `key_schedule.hpp`, rồi so với `SSL_export_keying_material()` và `SSL_export_keying_material_early()`. `s_server` không cho dùng `-early_data` cùng chế độ phục vụ HTTP, nên script tự chạy `s_server` ở chế độ thường thay vì dùng hàm có sẵn của `tlsnet.sh` ([s_server.c dòng 1684-1688](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L1684-L1688)). Lab dùng `office.sh` và `tlsnet.sh` như mục 6:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The web server runs
# openssl s_server with 0-RTT enabled and prints the exporter value for the
# label EXPERIMENTAL-key-schedule, no context, 32 bytes, after each handshake.
# The laptop runs exporter, which makes three connections and compares
# OpenSSL's exporter values with values recomputed from the key log. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash exporter.sh
. ./office.sh
. ./tlsnet.sh
mkfifo /run/tls/stdin
exec 3<> /run/tls/stdin                       # s_server reads commands from stdin: keep it open and empty
ip netns exec web openssl s_server -accept 443 -naccept 3 -early_data \
    -keymatexport EXPERIMENTAL-key-schedule -keymatexportlen 32 \
    -cert /run/tls/www.pem -key /run/tls/www.key -cert_chain /run/tls/issuing.pem <&3 > /run/tls/server.log 2>&1 &
server=$!
until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
ip netns exec laptop ./exporter 198.51.100.10 /run/tls/root.pem
wait $server
echo "== s_server, per connection"
lines='^(No early data received|Early data received:|CIPHER is|Reused session-id|    Keying material:)'
grep -E "$lines" /run/tls/server.log | sed 's/^ */   /'
```

```cpp
// TLS exporters of RFC 9846 section 7.5, computed twice: by OpenSSL's
// SSL_export_keying_material() and SSL_export_keying_material_early(), and
// from the EXPORTER_SECRET and EARLY_EXPORTER_SECRET lines of the key log with
// the functions of key_schedule.hpp. Connection 1 is a full TLS 1.3
// handshake, connection 2 resumes it with 0-RTT, connection 3 is TLS 1.2.
//   g++ -std=c++17 -O2 -Wall -Wextra exporter.cpp -o exporter -lssl -lcrypto
//   ip netns exec laptop ./exporter 198.51.100.10 /run/tls/root.pem
#include "code/key_schedule.hpp"
#include <arpa/inet.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdio>
#include <map>

static const char* server_ip;
static std::map<std::string, bytes> keylog;   // secrets of the current connection, by key log label

static void on_keylog(const SSL*, const char* line) {
    char name[64], random[65], secret[129];
    sscanf(line, "%63s %64s %128s", name, random, secret);
    keylog[name] = from_hex(secret);
}

static SSL* open_tls(SSL_CTX* ctx, SSL_SESSION* session) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(443);
    inet_pton(AF_INET, server_ip, &a.sin_addr);
    connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    SSL* ssl = SSL_new(ctx);
    SSL_set_fd(ssl, fd);
    SSL_set_tlsext_host_name(ssl, "www.example.net");
    SSL_set1_host(ssl, "www.example.net");
    if (session) SSL_set_session(ssl, session);
    keylog.clear();
    return ssl;
}

// Send close_notify, then read up to the server's close_notify, so the
// NewSessionTicket messages sent before it are processed. Returns the session.
static SSL_SESSION* close_tls(SSL* ssl) {
    SSL_shutdown(ssl);
    char buf[256];
    while (SSL_read(ssl, buf, sizeof buf) > 0) {}
    SSL_SESSION* session = SSL_get1_session(ssl);
    close(SSL_get_fd(ssl));
    SSL_free(ssl);
    return session;
}

// OpenSSL's value. CONTEXT nullptr means no context (use_context = 0).
static bytes openssl_export(SSL* ssl, bool early, const std::string& label, const char* context, size_t length) {
    std::string c = context ? context : "";
    const unsigned char* cp = reinterpret_cast<const unsigned char*>(c.data());
    const char* l = label.data();
    bytes out(length);
    int ok;
    if (early) ok = SSL_export_keying_material_early(ssl, out.data(), length, l, label.size(), cp, c.size());
    else ok = SSL_export_keying_material(ssl, out.data(), length, l, label.size(), cp, c.size(), context != nullptr);
    char err[256];
    if (ok != 1) throw std::runtime_error(ERR_error_string(ERR_get_error(), err));
    return out;
}

// TLS-Exporter(label, context_value, key_length) =
//     HKDF-Expand-Label(Derive-Secret(Secret, label, ""), "exporter", Hash(context_value), key_length)
static bytes tls_exporter(const EVP_MD* md, const bytes& secret, const std::string& label, const std::string& context,
                          size_t length) {
    const bytes context_hash = digest(md, bytes(context.begin(), context.end()));
    return expand_label(md, derive_secret(md, secret, label, {}), "exporter", context_hash, length);
}

static std::string shown(const bytes& v) { return hex(v, 16) + (v.size() > 16 ? "..." : ""); }

static const EVP_MD* md_of(SSL* ssl) { return SSL_CIPHER_get_handshake_digest(SSL_get_current_cipher(ssl)); }

static void compare(SSL* ssl, bool early, const char* what, const std::string& label, const char* context,
                    size_t length) {
    bytes theirs = openssl_export(ssl, early, label, context, length);
    const bytes& secret = keylog[early ? "EARLY_EXPORTER_SECRET" : "EXPORTER_SECRET"];
    bytes mine = tls_exporter(md_of(ssl), secret, label, context ? context : "", length);
    printf("   %-27s %2zu  %-35s %s\n", what, length, shown(theirs).c_str(),
           theirs == mine ? "same as OpenSSL" : ("DIFFERENT: " + shown(mine)).c_str());
}

static void show_secret(SSL* ssl, const char* name) {
    printf("   %s, Hash = %s, %s from the key log: %zu bytes\n", SSL_get_cipher_name(ssl),
           EVP_MD_get0_name(md_of(ssl)), name, keylog[name].size());
}

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    server_ip = argv[1];
    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    SSL_CTX_load_verify_locations(ctx, argv[2], nullptr);
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
    SSL_CTX_set_keylog_callback(ctx, on_keylog);
    const std::string label = "EXPERIMENTAL-key-schedule";
    printf("label \"%s\" (%zu bytes)\n", label.c_str(), label.size());

    printf("== connection 1: full handshake\n");
    SSL* ssl = open_tls(ctx, nullptr);
    SSL_connect(ssl);
    show_secret(ssl, "EXPORTER_SECRET");
    compare(ssl, false, "no context", label, nullptr, 32);
    compare(ssl, false, "empty context", label, "", 32);
    compare(ssl, false, "context \"laptop\"", label, "laptop", 32);
    compare(ssl, false, "context \"laptop\"", label, "laptop", 16);
    const std::string long_label = "EXPERIMENTAL-" + std::string(249 - 13, 'x');
    compare(ssl, false, "label of 249 bytes", long_label, "laptop", 32);
    try {
        openssl_export(ssl, false, long_label + "x", "laptop", 32);
    } catch (const std::exception& e) {
        printf("   label of 250 bytes, OpenSSL:          %s\n", e.what());
    }
    try {
        tls_exporter(md_of(ssl), keylog["EXPORTER_SECRET"], long_label + "x", "laptop", 32);
    } catch (const std::exception& e) {
        printf("   label of 250 bytes, key_schedule.hpp: %s\n", e.what());
    }
    SSL_SESSION* session = close_tls(ssl);
    printf("   session saved from NewSessionTicket, max_early_data %u\n", SSL_SESSION_get_max_early_data(session));

    printf("== connection 2: resumption with 0-RTT\n");
    ssl = open_tls(ctx, session);
    size_t written = 0;
    SSL_write_early_data(ssl, "hello\n", 6, &written);
    show_secret(ssl, "EARLY_EXPORTER_SECRET");
    compare(ssl, true, "early, context \"laptop\"", label, "laptop", 32);
    SSL_connect(ssl);
    bool accepted = SSL_get_early_data_status(ssl) == SSL_EARLY_DATA_ACCEPTED;
    printf("   early data %zu bytes %s, session reused: %d\n", written, accepted ? "accepted" : "rejected",
           SSL_session_reused(ssl));
    show_secret(ssl, "EXPORTER_SECRET");
    compare(ssl, false, "context \"laptop\"", label, "laptop", 32);
    compare(ssl, false, "no context", label, nullptr, 32);
    SSL_SESSION_free(session);
    SSL_SESSION_free(close_tls(ssl));

    printf("== connection 3: TLS 1.2\n");
    SSL_CTX_set_max_proto_version(ctx, TLS1_2_VERSION);
    ssl = open_tls(ctx, nullptr);
    SSL_connect(ssl);
    printf("   %s %s\n", SSL_get_version(ssl), SSL_get_cipher_name(ssl));
    printf("   %-27s %2d  %s\n", "no context", 32, shown(openssl_export(ssl, false, label, nullptr, 32)).c_str());
    printf("   %-27s %2d  %s\n", "empty context", 32, shown(openssl_export(ssl, false, label, "", 32)).c_str());
    SSL_SESSION_free(close_tls(ssl));
    SSL_CTX_free(ctx);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra exporter.cpp -o exporter -lssl -lcrypto
unshare --user --map-root-user --net --mount bash exporter.sh
# -> label "EXPERIMENTAL-key-schedule" (25 bytes)
# -> == connection 1: full handshake
# ->    TLS_AES_256_GCM_SHA384, Hash = SHA384, EXPORTER_SECRET from the key log: 48 bytes
# ->    no context                  32  178651914cb296c424f1f70483d7a85e... same as OpenSSL
# ->    empty context               32  178651914cb296c424f1f70483d7a85e... same as OpenSSL
# ->    context "laptop"            32  643d43b8a66f12810c28050adaf2aa7b... same as OpenSSL
# ->    context "laptop"            16  29deb1ba9a196954564f4a4947ee8d0a    same as OpenSSL
# ->    label of 249 bytes          32  608760ef315a7bbd41c0cc8918ab6967... same as OpenSSL
# ->    label of 250 bytes, OpenSSL:          error:0A00016F:SSL routines::tls illegal exporter label
# ->    label of 250 bytes, key_schedule.hpp: HkdfLabel: field out of range
# ->    session saved from NewSessionTicket, max_early_data 16384
# -> == connection 2: resumption with 0-RTT
# ->    TLS_AES_256_GCM_SHA384, Hash = SHA384, EARLY_EXPORTER_SECRET from the key log: 48 bytes
# ->    early, context "laptop"     32  8138b716eb6d0e24afe08d1e6ba4768f... same as OpenSSL
# ->    early data 6 bytes accepted, session reused: 1
# ->    TLS_AES_256_GCM_SHA384, Hash = SHA384, EXPORTER_SECRET from the key log: 48 bytes
# ->    context "laptop"            32  e15ce35a1d406d21ba565c38176efca1... same as OpenSSL
# ->    no context                  32  52c2e9a69776eb83ff97b8c13b85bef3... same as OpenSSL
# -> == connection 3: TLS 1.2
# ->    TLSv1.2 ECDHE-ECDSA-AES256-GCM-SHA384
# ->    no context                  32  3cd671635ce29c69a568758d3be4753f...
# ->    empty context               32  708ac65f220af1cd08135233fb84d9e7...
# -> == s_server, per connection
# ->    No early data received
# ->    CIPHER is TLS_AES_256_GCM_SHA384
# ->    Keying material: 178651914CB296C424F1F70483D7A85E01ADC48C9EB76D7B520EDEF79F763C8E
# ->    Early data received:
# ->    CIPHER is TLS_AES_256_GCM_SHA384
# ->    Reused session-id
# ->    Keying material: 52C2E9A69776EB83FF97B8C13B85BEF3F4252F9F4CC75FA8815F23073FA70B3D
# ->    No early data received
# ->    CIPHER is ECDHE-ECDSA-AES256-GCM-SHA384
# ->    Keying material: 3CD671635CE29C69A568758D3BE4753FFCE1A8BD7D71266256EF5FAAD73A1765
```

</details>

- **Tám giá trị TLS 1.3 khớp OpenSSL từng byte.** Suite là TLS_AES_256_GCM_SHA384, nên hai secret dài 48 byte và mọi bản băm là SHA-384. Output là một lần chạy. Giá trị đổi giữa các lần chạy vì khóa của mỗi kết nối là ngẫu nhiên, còn phép so thì tất định. Chương trình so cả giá trị, không chỉ 16 byte in ra.
- **Không có context và context rỗng cùng ra `17865191...`.** OpenSSL đặt độ dài context về 0 khi `use_context` bằng 0, rồi băm như một context rỗng ([tls13_enc.c dòng 821-826](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L821-L826)). Context `laptop` ra giá trị khác.
- **Exporter 16 byte `29deb1ba...` không phải 16 byte đầu của exporter 32 byte `643d43b8...`.** Hai lần tính chỉ khác ở trường độ dài đầu HkdfLabel, `00 10` và `00 20`.
- **Nhãn 249 byte chạy được, nhãn 250 byte thì không.** Cộng tiền tố `tls13 `, nhãn 250 byte dài 256 byte, quá giới hạn 255 của HkdfLabel. OpenSSL trả lỗi `tls illegal exporter label`, và kết nối vẫn dùng được, vì exporter gọi `tls13_hkdf_expand()` ở chế độ không fatal ([tls13_enc.c dòng 53-65](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L53-L65)). `key_schedule.hpp` từ chối cùng nhãn đó.
- **Ticket cho phép 16384 byte 0-RTT**, giá trị mặc định của `-early_data` ([s_server.c dòng 1624-1627](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L1624-L1627)). Early exporter của kết nối 2 khớp OpenSSL, và khác exporter thường của cùng kết nối dù cùng nhãn và context.
- **Server tính ra cùng giá trị mà không cần thêm thông điệp nào.** `s_server -keymatexport` gọi exporter không có context ([s_server.c dòng 2968-2972](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_server.c#L2968-L2972)). 16 byte đầu của ba giá trị nó in trùng với dòng `no context` của client ở từng kết nối.
- **TLS 1.2 cho hai giá trị khác nhau** với không có context và context rỗng, đúng quy tắc của RFC 5705. Giá trị của server khớp dòng `no context`. Man page của OpenSSL 3.0 cũng ghi khác biệt này giữa TLS 1.2 và TLS 1.3 ([SSL_export_keying_material.pod dòng 34-55](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/SSL_export_keying_material.pod#L34-L55)).

## 9. Lỗi cài đặt

Lỗi trong key schedule không báo lỗi tại chỗ. Mọi hàm vẫn trả về một chuỗi byte trông ngẫu nhiên, chỉ là sai. Lỗi chỉ lộ ra khi bên kia kiểm một giá trị phụ thuộc vào nó: binder, tag của record mã hóa đầu tiên, hay Finished. Chương trình dưới đây chạy năm lỗi cài đặt trên handshake của RFC 8448 mục 3: thiếu tiền tố, nhầm hai dạng context theo hai chiều, quên header thông điệp, và sai hàm băm. Mỗi phiên bản tính server handshake traffic secret, key và IV, rồi thử giải mã record mã hóa đầu tiên của server mà RFC in ra, record chứa EncryptedExtensions tới Finished. Chương trình cũng in giá trị đầu tiên của chuỗi khác với RFC:

<details>
<summary>Code</summary>

```cpp
// Five implementation errors in the TLS 1.3 key schedule, each run on the
// 1-RTT handshake of RFC 8448 section 3. Every version derives the server
// handshake traffic secret, its key and iv, and decrypts the server's first
// encrypted record (EncryptedExtensions..Finished) with AES-128-GCM. It also
// names the first value of the chain that differs from the RFC.
//   g++ -std=c++17 -O2 -Wall -Wextra bugs.cpp -o bugs -lcrypto
//   ./bugs rfc8448.txt
#include <cstdio>
#include "code/key_schedule.hpp"
#include "code/rfc8448.hpp"

enum bug { correct, no_prefix, derived_no_hash, key_hash_context, bodies, sha384 };

struct inputs {
    bytes shared, ch, sh, record;
    std::vector<std::pair<const char*, bytes>> rfc;  // the chain as RFC 8448 prints it
};

static bytes expand(bug b, const EVP_MD* md, const bytes& secret, const std::string& label, const bytes& context,
                    size_t length) {
    if (b != no_prefix) return expand_label(md, secret, label, context, length);
    // HkdfLabel with the bare label: hkdf_label() always adds "tls13 " (and
    // would reject "key", shorter than the 7-byte minimum of label<7..255>).
    bytes info{static_cast<unsigned char>(length >> 8), static_cast<unsigned char>(length),
               static_cast<unsigned char>(label.size())};
    info.insert(info.end(), label.begin(), label.end());
    info.push_back(static_cast<unsigned char>(context.size()));
    return hkdf_expand(md, secret, cat(info, context), length);
}

// AES-128-GCM open of a TLS 1.3 record: AAD = 5-byte header, nonce = iv XOR 0.
static bool open_record(const bytes& key, const bytes& iv, const bytes& record, bytes& plain) {
    const size_t tag = 16, body = record.size() - 5 - tag;
    bytes tag_bytes(record.end() - tag, record.end());
    plain.assign(body, 0);
    int len = 0;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    EVP_DecryptInit_ex(ctx, EVP_aes_128_gcm(), nullptr, key.data(), iv.data());
    EVP_DecryptUpdate(ctx, nullptr, &len, record.data(), 5);
    EVP_DecryptUpdate(ctx, plain.data(), &len, record.data() + 5, body);
    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, tag, tag_bytes.data());
    bool ok = EVP_DecryptFinal_ex(ctx, nullptr, &len) > 0;
    EVP_CIPHER_CTX_free(ctx);
    return ok;
}

static void run(const inputs& in, bug b, const char* name) {
    const EVP_MD* md = b == sha384 ? EVP_sha384() : EVP_sha256();
    bytes early = hkdf_extract(md, zeros(md), zeros(md));
    bytes derived_context = b == derived_no_hash ? bytes{} : digest(md, {});
    bytes salt = expand(b, md, early, "derived", derived_context, hash_len(md));
    bytes hs = hkdf_extract(md, salt, in.shared);
    bytes hello = cat(in.ch, in.sh);
    if (b == bodies) hello = cat(bytes(in.ch.begin() + 4, in.ch.end()), bytes(in.sh.begin() + 4, in.sh.end()));
    bytes s_hs = expand(b, md, hs, "s hs traffic", digest(md, hello), hash_len(md));
    bytes key_context = b == key_hash_context ? digest(md, {}) : bytes{};
    bytes key = expand(b, md, s_hs, "key", key_context, 16);
    bytes iv = expand(b, md, s_hs, "iv", key_context, 12);

    const bytes* mine[] = {&early, &salt, &hs, &s_hs, &key, &iv};
    const char* first = "none";
    for (size_t i = 0; i < 6; i++)
        if (*mine[i] != in.rfc[i].second) {
            first = in.rfc[i].first;
            break;
        }
    printf("%-18s s hs %s  first different: %-16s", name, hex(s_hs, 8).c_str(), first);

    bytes plain;
    if (open_record(key, iv, in.record, plain)) {
        size_t end = plain.size();
        while (plain[end - 1] == 0) end--;  // TLSInnerPlaintext: content, type, zero padding
        printf("tag ok, %zu bytes %s.., type %02x\n", plain.size(), hex(plain, 4).c_str(), plain[end - 1]);
    } else {
        printf("tag mismatch\n");
    }
}

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    rfc8448 rfc(argv[1]);
    rfc.section("3.  Simple 1-RTT Handshake");
    const std::string keys = "{server}  derive write traffic keys for handshake data:";

    inputs in;
    in.shared = x25519(rfc.value("{client}  create an ephemeral x25519", "private key"),
                       rfc.value("{server}  create an ephemeral x25519", "public key"));
    in.ch = rfc.value("construct a ClientHello", "ClientHello");
    in.sh = rfc.value("construct a ServerHello", "ServerHello");
    in.rfc = {{"early secret", rfc.value("extract secret \"early\"", "secret")},
              {"derived", rfc.value("derive secret for handshake \"tls13 derived\"", "expanded")},
              {"handshake secret", rfc.value("extract secret \"handshake\"", "secret")},
              {"s hs traffic", rfc.value("derive secret \"tls13 s hs traffic\"", "expanded")},
              {"key", rfc.value(keys, "key expanded")},
              {"iv", rfc.value(keys, "iv expanded")}};
    rfc.seek("{server}  construct a Finished handshake message");
    in.record = rfc.value("{server}  send handshake record", "complete record");

    run(in, correct, "correct");
    run(in, no_prefix, "no \"tls13 \"");
    run(in, derived_no_hash, "derived ctx \"\"");
    run(in, key_hash_context, "key ctx Hash(\"\")");
    run(in, bodies, "no msg headers");
    run(in, sha384, "SHA-384");
}
```

</details>

<details>
<summary>Output</summary>

```bash
curl -s https://www.rfc-editor.org/rfc/rfc8448.txt -o rfc8448.txt
g++ -std=c++17 -O2 -Wall -Wextra bugs.cpp -o bugs -lcrypto
./bugs rfc8448.txt
# -> correct            s hs b67b7d690cc16c4e  first different: none            tag ok, 658 bytes 08000024.., type 16
# -> no "tls13 "        s hs e0a058d2dc2c0f72  first different: derived         tag mismatch
# -> derived ctx ""     s hs 005a107a31489210  first different: derived         tag mismatch
# -> key ctx Hash("")   s hs b67b7d690cc16c4e  first different: key             tag mismatch
# -> no msg headers     s hs 39ac1d64246dc9dd  first different: s hs traffic    tag mismatch
# -> SHA-384            s hs 25351eb01a5c05cb  first different: early secret    tag mismatch
```

</details>

- **Bản đúng giải mã được 658 byte**, bằng 679 byte của record trừ 5 byte header và 16 byte tag. Bốn byte đầu `08 00 00 24` là header của EncryptedExtensions. Byte loại thật `16`, tức handshake, đứng cuối bản rõ ([record.md](../record/record.md) mục 2).
- **Thiếu tiền tố `tls13 `** không đổi Early Secret, vì Extract không có nhãn. Giá trị sai đầu tiên là salt `derived`, và mọi giá trị sau nó sai theo.
- **Context dài 0 thay cho Hash("") ở bước `derived`** làm HkdfLabel dài 17 byte thay vì 49, nên cũng sai từ salt `derived`.
- **Hash("") thay cho context dài 0 ở `key` và `iv`** là cách nhầm theo chiều ngược lại. Traffic secret vẫn đúng `b67b7d69...`, chỉ key và IV sai, và như vậy đã đủ làm tag hỏng.
- **Quên header 4 byte của thông điệp** không đổi ba secret của chuỗi, vì chúng không dùng transcript. Giá trị sai đầu tiên là `s hs traffic`.
- **SHA-384 thay cho SHA-256 của suite** làm sai ngay từ Early Secret, vì "0" giờ dài 48 byte và HMAC đổi hàm băm.

Cả năm lỗi chỉ cho một triệu chứng là tag sai ở record mã hóa đầu tiên, nên bên nhận không biết bước nào sai. Trong handshake thật không có PSK, client gặp tag sai ngay ở EncryptedExtensions, và RFC đòi nó hủy kết nối với `bad_record_mac` ([RFC 9846 mục 5.2](https://www.rfc-editor.org/rfc/rfc9846#section-5.2)). [authentication.md](../message/authentication/authentication.md) mục 5.1 thấy client OpenSSL gửi đúng alert này, ở dạng bản rõ.

Với PSK, phần lớn lỗi bị bắt sớm hơn, ngay ở ClientHello. Các dòng `== bug` của Output ở mục 7.4 cho thấy server OpenSSL phản ứng với từng lỗi của client. Chữ cái trong bảng là đối số của `psk_client` ở mục 7.4, không liên quan tới thứ tự các dòng của chương trình trên:

<div align="center">

| Lỗi trong client | Client nhận | Dòng lỗi của `s_server` |
|:---|:---|:---|
| a. Thiếu tiền tố `tls13 ` | `illegal_parameter` (47) | `binder does not verify` |
| b. Context dài 0 thay cho Hash("") ở Derive-Secret | `illegal_parameter` (47) | `binder does not verify` |
| c. Quên header 4 byte khi băm transcript | `illegal_parameter` (47) | `binder does not verify` |
| d. SHA-384 thay cho SHA-256, binder 48 byte | `decode_error` (50) | `bad extension` |
| e. Nhãn `res binder` cho PSK ngoài | `illegal_parameter` (47) | `binder does not verify` |
| f. PSK sai một bit | `illegal_parameter` (47) | `binder does not verify` |
| g. Chuỗi rỗng thay cho 0 làm Z | Không có alert, client không giải mã được EncryptedExtensions | Không có |
| h. Sau HelloRetryRequest, binder chỉ băm Truncate(ClientHello2) | `illegal_parameter` (47), ở ClientHello thứ hai | `binder does not verify` |

</div>

Binder chạy qua gần hết key schedule: HKDF-Extract của PSK, Derive-Secret với $M$ rỗng, HkdfLabel, finished_key, HMAC và bản băm transcript. Vì vậy sáu lỗi a, b, c, e, f và h đều làm binder sai, và server không phân biệt được chúng: cùng alert, cùng dòng lỗi ([extensions.c dòng 1612](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1612)). Lỗi d bị chặn trước khi so binder, vì binder dài 48 byte trong khi PSK dùng SHA-256 ([extensions_srvr.c dòng 1188-1191](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_srvr.c#L1188-L1191)). Ở lỗi h, ClientHello đầu có binder đúng nên server vẫn trả HelloRetryRequest. Chỉ ClientHello thứ hai bị từ chối, vì server băm `message_hash` và HelloRetryRequest vào transcript của binder trước Truncate(ClientHello2) ([extensions.c dòng 1532-1581](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1532-L1581)).

Lỗi g chỉ chạm vào Handshake Secret, sau binder. Server nhận ClientHello và trả lời bình thường, còn client hỏng ở record đầu tiên. Chuỗi rỗng và 32 byte 0 là hai message khác nhau của HMAC, nên ra hai Handshake Secret khác nhau. Ở vị trí salt thì ngược lại: salt rỗng và salt 32 byte 0 cho cùng khóa HMAC, vì HMAC đệm khóa bằng byte 0 ([hkdf.md](../../../../security/kdf/hkdf/hkdf.md) mục 3.2). OpenSSL dựa vào điều đó khi tính Early Secret với salt rỗng ([hkdf.c dòng 605-607](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/kdfs/hkdf.c#L605-L607)).

Vì triệu chứng không chỉ ra bước sai, cách debug là so từng giá trị trung gian với một bản đúng, theo thứ tự của chuỗi: Early Secret, salt `derived`, Handshake Secret, traffic secret, rồi key và IV. RFC 8448 in đủ mọi giá trị, kể cả `info` (mục 4). Với một kết nối thật, key log của một cài đặt đúng cho các traffic secret để so (mục 5).

## 10. Sai lầm thường gặp

1. **Nghĩ TLS 1.3 dùng khóa riêng của chứng chỉ để mã hóa dữ liệu.** Khóa đó chỉ ký CertificateVerify. Mọi khóa mã hóa sinh từ PSK và bí mật chung Z (mục 3).
2. **Nhầm context rỗng với Hash("").** Derive-Secret với $M$ rỗng dùng Hash(""), còn `key`, `iv` và `finished` dùng context dài 0. Nhầm một chỗ là sai mọi khóa sau đó mà không có lỗi nào tại chỗ (mục 2.2, mục 9).
3. **Băm transcript thiếu header handshake, hay thừa header record.** Mỗi thông điệp vào transcript với đúng 4 byte header handshake (mục 2.2).
4. **Bật `SSLKEYLOGFILE` trên máy thật.** Ai đọc được file đó thì giải mã được mọi kết nối đã ghi, và RFC 9850 cấm dùng nó trên hệ thống thật (mục 5).
5. **Coi thứ tự dòng hay số dòng trong key log là cố định.** Với handshake 1-RTT, client và server OpenSSL ghi theo hai thứ tự khác nhau. Khi nhận 0-RTT, server ghi `CLIENT_HANDSHAKE_TRAFFIC_SECRET` muộn hơn một RTT. Khi 0-RTT bị từ chối, client có hai dòng early mà server không có. RFC 9850 không hứa thứ tự nào (mục 5, mục 6).
6. **Tự băm secret của TLS để làm khóa cho giao thức khác.** Dùng exporter với một nhãn riêng (mục 8).
7. **Xin exporter ngắn rồi coi nó là phần đầu của exporter dài.** Độ dài nằm trong HkdfLabel, nên phải xin đủ độ dài rồi tự cắt (mục 8).
8. **Dùng early exporter như exporter thường.** Kẻ phát lại (replay) ClientHello cũng tính ra cùng early exporter (mục 8).
9. **Bật `psk_ke` để đỡ một lần trao đổi khóa.** Mọi khóa khi đó chỉ phụ thuộc PSK, và kết nối mất forward secrecy (mục 7.4).
10. **Nghĩ server luôn dùng PSK mà client gửi.** Server chọn cipher suite trước. PSK có hàm băm khác suite bị bỏ mà không báo lỗi, và server có chứng chỉ thì làm handshake đầy đủ (mục 7.1).

## 11. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Secret | Công thức | Nhãn key log |
|:---|:---|:---|
| Early Secret | `HKDF-Extract(0, PSK)` | |
| binder_key | `Derive-Secret(Early, "ext binder" hay "res binder", "")` | |
| Early traffic | `Derive-Secret(Early, "c e traffic", CH)` | `CLIENT_EARLY_TRAFFIC_SECRET` |
| Early exporter | `Derive-Secret(Early, "e exp master", CH)` | `EARLY_EXPORTER_SECRET` |
| Handshake Secret | `HKDF-Extract(Derive-Secret(Early, "derived", ""), Z)` | |
| Handshake traffic | `Derive-Secret(Handshake, "c hs traffic" hay "s hs traffic", CH..SH)` | `CLIENT_` / `SERVER_HANDSHAKE_TRAFFIC_SECRET` |
| Master Secret | `HKDF-Extract(Derive-Secret(Handshake, "derived", ""), 0)` | |
| Application traffic | `Derive-Secret(Master, "c ap traffic" hay "s ap traffic", CH..SF)` | `CLIENT_` / `SERVER_TRAFFIC_SECRET_0` |
| Exporter | `Derive-Secret(Master, "exp master", CH..SF)` | `EXPORTER_SECRET` |
| Resumption | `Derive-Secret(Master, "res master", CH..CF)` | |
| PSK của ticket | `HKDF-Expand-Label(Resumption, "resumption", ticket_nonce, Hash.length)` | |
| key, iv | `HKDF-Expand-Label(traffic, "key" hay "iv", "", độ dài)` | |
| finished_key | `HKDF-Expand-Label(handshake traffic hay binder_key, "finished", "", Hash.length)` | |

</div>

- CH là ClientHello, SH là ServerHello, SF và CF là Finished của server và của client. `0` là Hash.length byte 0. Z là bí mật chung của lần trao đổi khóa, hay `0` với `psk_ke`.
- `""` ở Derive-Secret cho context Hash(""), dài Hash.length. `""` ở HKDF-Expand-Label cho context dài 0.
- HkdfLabel gồm độ dài 2 byte, `tls13 ` cộng nhãn với một byte độ dài, rồi context với một byte độ dài. Nhãn dài tối đa 249 byte.
- Mọi phép là HMAC với hàm băm của cipher suite. Binder dùng hàm băm gắn với PSK. Sau HelloRetryRequest, `message_hash` dùng hàm băm của suite đã chọn.
- Server chọn cipher suite trước, rồi bỏ PSK có hàm băm khác mà không kiểm binder của nó.
- Binder sai: RFC 9846 gợi ý `decrypt_error`, OpenSSL 3.0.2 gửi `illegal_parameter`. Record không giải mã được: `bad_record_mac`.
- Nhận 0-RTT: server cài khóa đọc handshake sau EndOfEarlyData. Từ chối 0-RTT: server không ghi hai dòng early, client vẫn có thể ghi.

## 12. Nguồn tham khảo

- E. Rescorla, RFC 9846, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2026. Mục 1.2 và 2.3 về thay đổi so với RFC 8446 và 0-RTT, mục 4.1 về transcript, mục 4.2.3 về random của HelloRetryRequest, mục 4.3.8 về `key_share` rỗng. Mục 4.3.9 tới 4.3.11.2 về PSK, 0-RTT và binder, mục 4.5 và 4.5.3 về Finished, mục 4.6 về EndOfEarlyData, mục 4.7.1 về NewSessionTicket. Mục 5.1 tới 5.3 về record, mục 6.2 về alert, mục 7.1 tới 7.5 về key schedule và exporter, phụ lục B.4, E.4, F.1.4 và F.5.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9846)
- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018, mục 4.2.11.2 về binder và mục 7.1 với tên cũ của các secret, bản mà OpenSSL 3.0.2 cài đặt. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- M. Thomson, RFC 8448, *Example Handshake Traces for TLS 1.3*, 2019, mục 3, 4 và 5, cùng [erratum 5645](https://www.rfc-editor.org/errata/eid5645) về khóa riêng X25519. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8448)
- M. Thomson, Y. Rosomakho, H. Tschofenig, RFC 9850, *The SSLKEYLOGFILE Format for TLS*, Informational, 2026, mục 1, 1.1, 2, 2.1, 2.2, 3 và phần Acknowledgments về nguồn gốc NSS. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9850)
- H. Krawczyk, P. Eronen, RFC 5869, *HMAC-based Extract-and-Expand Key Derivation Function (HKDF)*, 2010, mục 2.2 và 2.3 về Extract và Expand, mà HKDF-Expand-Label gọi tới. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5869)
- E. Rescorla, H. Tschofenig, N. Modadugu, RFC 9147, *The Datagram Transport Layer Security (DTLS) Protocol Version 1.3*, 2022, mục 5.9 về tiền tố `dtls13`. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9147)
- E. Rescorla, RFC 5705, *Keying Material Exporters for Transport Layer Security (TLS)*, 2010, mục 4 về nhãn và context của exporter. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5705)
- J. Preuß Mattsson, M. Sethi, RFC 9190, *EAP-TLS 1.3: Using the Extensible Authentication Protocol with TLS 1.3*, 2022, mục 1 và 2.3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9190)
- D. McGrew, E. Rescorla, RFC 5764, *Datagram Transport Layer Security (DTLS) Extension to Establish Keys for the Secure Real-time Transport Protocol (SRTP)*, 2010, mục 4.2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5764)
- A. Langley, M. Hamburg, S. Turner, RFC 7748, *Elliptic Curves for Security*, 2016, mục 5 về X25519 và việc clamp khóa riêng. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7748)
- D. McGrew, RFC 5116, *An Interface and Algorithms for Authenticated Encryption*, 2008, mục 5.1 và 5.2 về độ dài khóa và nonce của AES-GCM. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5116)
- OpenSSL, source tại tag openssl-3.0.2 (2022): `ssl/tls13_enc.c`, `ssl/s3_lib.c`, `ssl/t1_lib.c`, `ssl/statem/statem_srvr.c`, `ssl/statem/statem_clnt.c`, `ssl/statem/statem_lib.c`, `ssl/statem/extensions.c`, `ssl/statem/extensions_srvr.c`, `ssl/statem/extensions_clnt.c`, `ssl/ssl_local.h`, `include/openssl/ssl.h.in`, `providers/implementations/kdfs/hkdf.c`, `crypto/ec/curve25519.c`, `apps/s_server.c`, `apps/s_client.c`, `apps/lib/s_cb.c`, `apps/include/opt.h`; man page [SSL_export_keying_material(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/SSL_export_keying_material.pod), [SSL_CTX_set_keylog_callback(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/SSL_CTX_set_keylog_callback.pod), [SSL_read_early_data(3)](https://github.com/openssl/openssl/blob/openssl-3.0.2/doc/man3/SSL_read_early_data.pod) về 0-RTT và chống replay. [github.com](https://github.com/openssl/openssl/tree/openssl-3.0.2)
- Linux man-pages, *time_namespaces(7)*, 2020, về đồng hồ `CLOCK_MONOTONIC` trong time namespace. [man7.org](https://man7.org/linux/man-pages/man7/time_namespaces.7.html)
- curl, source tại tag curl-7_81_0 (2022): `lib/vtls/keylog.c`, `docs/cmdline-opts/page-footer`. [github.com](https://github.com/curl/curl/tree/curl-7_81_0)
- NSS, source tại tag NSS_3_98_RTM (2024): `doc/rst/legacy/key_log_format/index.rst`, `lib/ssl/sslsock.c`. [github.com](https://github.com/nss-dev/nss/tree/NSS_3_98_RTM)
- Chromium, source tại tag 120.0.6099.109 (2023): `content/browser/network_service_instance_impl.cc`. [chromium.googlesource.com](https://chromium.googlesource.com/chromium/src/+/refs/tags/120.0.6099.109)
