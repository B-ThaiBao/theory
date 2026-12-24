# Thông điệp của TLS (TLS messages)

> Đọc sau [handshake.md](../handshake/handshake.md), nơi các thông điệp xuất hiện theo thứ tự của một handshake. Note này nói phần chung của mọi thông điệp handshake: header handshake 4 byte, cách thông điệp nằm trong record, bản băm transcript (transcript hash), thứ tự hợp lệ, quy tắc của extension và alert. Mục 8 nói thêm ba thông điệp của TLS 1.2 mà TLS 1.3 đã bỏ. Ba note con đi vào từng nhóm thông điệp, theo cách [RFC 8446 mục 4](https://www.rfc-editor.org/rfc/rfc8446#section-4) chia:
>
> 1. [client-hello.md](client-hello/client-hello.md): ClientHello và các extension của nó.
> 2. [server-hello.md](server-hello/server-hello.md): ServerHello, HelloRetryRequest, EncryptedExtensions và CertificateRequest.
> 3. [authentication.md](authentication/authentication.md): Certificate, CertificateVerify và Finished.
>
> NewSessionTicket và EndOfEarlyData nằm ở [resumption.md](../resumption/resumption.md), KeyUpdate ở [record.md](../record/record.md) mục 5.
>
> Điều đáng ngạc nhiên nhất: server nhận một ClientHello bị cắt thành 312 record, mỗi record 1 byte, mà vẫn trả ServerHello. Nhưng chỉ cần thêm 8 byte của một thông điệp khác vào cuối record chứa ClientHello là server đóng kết nối (mục 3.2).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, OpenSSL 3.0.2 (gói Ubuntu 3.0.2-0ubuntu1.30; link tới source trỏ tag openssl-3.0.2), socat 1.7 và g++ 11.4. Các lab chạy trong network namespace và không cần root. `tlsnet.sh` dùng `tc` netem để link WAN trễ 10 ms mỗi chiều. Lệnh `tc` đó tự nạp module `sch_netem` nếu kernel chưa nạp ([sch_api.c dòng 1266-1278](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_api.c#L1266-L1278)).

## 1. Ý chính cần nắm

> Mỗi thông điệp handshake mở đầu bằng header handshake 4 byte: 1 byte loại và 3 byte độ dài của thân. Các thông điệp nối thành một dòng byte riêng, và bên gửi cắt dòng byte này vào record tùy ý. Một thông điệp có thể vắt qua nhiều record, nhiều thông điệp có thể chung một record, miễn chỗ đổi khóa trùng ranh giới record. Hai bên nối các thông điệp theo đúng thứ tự thành transcript, và khóa, chữ ký, Finished đều tính từ bản băm của transcript. Sau HelloRetryRequest, ClientHello đầu chỉ vào transcript qua hash của nó. Bên nhận chạy một state machine. Theo RFC, thông điệp tới sai lúc bị trả `unexpected_message`, thông điệp không phân tích được bị trả `decode_error`, và thông điệp đúng cú pháp nhưng có giá trị sai bị trả `illegal_parameter`. OpenSSL 3.0.2 lệch các quy tắc của RFC ở vài chỗ, liệt kê ở mục 9. Extension theo kiểu hỏi và đáp, và mỗi loại chỉ được ở một số thông điệp. Lý do cụ thể của một alert chỉ nằm trong log của bên gửi alert. Chữ ký của server TLS 1.2 không phủ cipher suite, nên TLS 1.3 ký bản băm của cả transcript.

- **Là gì**: handshake protocol của TLS 1.3, định nghĩa ở [RFC 8446 mục 4](https://www.rfc-editor.org/rfc/rfc8446#section-4), chạy trên record layer ([record.md](../record/record.md)).
- **Để làm gì**: chở các bước thương lượng, trao đổi khóa và xác thực giữa client và server, theo một thứ tự cố định.
- **Vì sao cần hiểu**: để đọc capture hay output `-msg` của OpenSSL, để tìm lý do một kết nối bị trả `unexpected_message` hay `decode_error`, và để tự viết proxy hay parser TLS.

## 2. Header handshake

Mọi thông điệp handshake có cùng một cấu trúc: header handshake 4 byte, rồi thân (body) ([RFC 8446 mục 4](https://www.rfc-editor.org/rfc/rfc8446#section-4)):

$$
\begin{aligned}
\texttt{Handshake} ::= \texttt{struct}\ \{\ \ & \\
& \texttt{msg\_type} & &\texttt{1 byte, HandshakeType}, \\
& \texttt{length} & &\texttt{3 byte, uint24}, \\
& \texttt{body} & &\texttt{length byte} \\
\}\ \ & & &
\end{aligned}
$$

Bảng dưới lấy giá trị từ ServerHello trong lab ở cuối mục này:

<div align="center">

| Offset | Độ dài | Trường | Giá trị trong lab | Bên nhận kiểm |
|---:|---:|:---|:---|:---|
| 0 | 1 | `msg_type` | `02`, server_hello | Loại này được phép tới ở trạng thái hiện tại; sai là `unexpected_message` (mục 5) |
| 1 | 3 | `length` | `00 00 76`, thân 118 byte | Không vượt giới hạn OpenSSL đặt cho loại đó; vượt là `illegal_parameter` (mục 3.3) |
| 4 | `length` | thân | 118 byte của ServerHello | Phân tích hết đúng `length` byte; thiếu hay thừa là `decode_error` (ca 17 và 18 ở mục 3.3) |

</div>

`length` là số nguyên 3 byte big-endian, chưa tính 4 byte header. Thân vì vậy dài tối đa $2^{24} - 1$ byte, gần 16 MiB. Một record chỉ chở tối đa 16 KiB. OpenSSL kiểm `msg_type` trước, rồi mới kiểm `length`, rồi mới đọc thân (mục 3.1).

Bảng dưới là các loại thông điệp của TLS 1.3, cùng khóa bảo vệ chúng. Thông điệp gửi khi chưa có khóa đi dưới dạng bản rõ (plaintext):

<div align="center">

| Loại | Byte | Thông điệp | Ai gửi | Bảo vệ bằng | Chi tiết |
|---:|:---|:---|:---|:---|:---|
| 1 | `01` | ClientHello | client | bản rõ | [client-hello.md](client-hello/client-hello.md) |
| 2 | `02` | ServerHello, HelloRetryRequest | server | bản rõ | [server-hello.md](server-hello/server-hello.md) mục 2 và 4 |
| 4 | `04` | NewSessionTicket | server, sau handshake | khóa ứng dụng | [resumption.md](../resumption/resumption.md) mục 2 |
| 5 | `05` | EndOfEarlyData | client | khóa 0-RTT | [resumption.md](../resumption/resumption.md) mục 4 |
| 8 | `08` | EncryptedExtensions | server | khóa handshake | [server-hello.md](server-hello/server-hello.md) mục 6 |
| 11 | `0b` | Certificate | server, và client nếu bị đòi | khóa handshake | [authentication.md](authentication/authentication.md) mục 2 |
| 13 | `0d` | CertificateRequest | server | khóa handshake | [server-hello.md](server-hello/server-hello.md) mục 7 |
| 15 | `0f` | CertificateVerify | server, và client nếu bị đòi | khóa handshake | [authentication.md](authentication/authentication.md) mục 3 |
| 20 | `14` | Finished | cả hai | khóa handshake | [authentication.md](authentication/authentication.md) mục 4 |
| 24 | `18` | KeyUpdate | cả hai, sau handshake | khóa ứng dụng | [record.md](../record/record.md) mục 5 |
| 254 | `fe` | `message_hash`, chỉ có trong transcript | không ai gửi | không có | mục 4 |

</div>

Khi server xác thực client sau handshake, CertificateRequest, Certificate, CertificateVerify và Finished đi bằng khóa ứng dụng ([RFC 8446 mục 4.6](https://www.rfc-editor.org/rfc/rfc8446#section-4.6), [authentication.md](authentication/authentication.md) mục 6.3).

Hai thông điệp trong bảng thuộc về việc nối lại phiên (resumption). NewSessionTicket trao cho client một ticket để lần sau nối lại phiên bằng PSK, tức khóa chung sinh từ phiên trước ([resumption.md](../resumption/resumption.md) mục 2). Khi nối lại như vậy, client có thể gửi dữ liệu ứng dụng ngay sau ClientHello, trước khi nhận gì từ server. Đó là dữ liệu 0-RTT, mã hóa bằng khóa 0-RTT sinh từ PSK. Client gửi EndOfEarlyData để báo hết dữ liệu 0-RTT, rồi chuyển sang khóa handshake ([resumption.md](../resumption/resumption.md) mục 4).

Ba loại 12 ServerKeyExchange, 14 ServerHelloDone và 16 ClientKeyExchange chỉ có ở TLS 1.2 trở về trước (mục 8). HelloRetryRequest không có số riêng: nó là một ServerHello với random đặc biệt ([server-hello.md](server-hello/server-hello.md) mục 4).

Lab dưới đây cho laptop tải trang bằng `openssl s_client -msg`. Tùy chọn này in dạng hex header record của mọi record, và mọi thông điệp handshake mà s_client gửi (`>>>`) hay nhận (`<<<`), sau khi giải mã. Đoạn awk giữ một dòng cho mỗi record và mỗi thông điệp. Dòng `record` là 5 byte header record: 1 byte loại nội dung, 2 byte phiên bản, 2 byte độ dài ([record.md](../record/record.md) mục 2). Loại nội dung là 20 (byte `14`, change_cipher_spec), 21 (`15`, alert), 22 (`16`, handshake) hay 23 (`17`, application_data). Dòng `message` là 4 byte header handshake, rồi loại và độ dài đọc ra từ chúng. Lần chạy thứ hai, web server cắt phần dữ liệu của mỗi record ở tối đa 512 byte (`-max_send_frag 512`), nên record mã hóa dài tối đa 512 + 1 + 16 = 529 byte: mỗi record mã hóa thêm 1 byte loại thật và 16 byte tag của AES-GCM, như ý thứ ba sau output giải thích. Dòng `== records of up to 512 bytes` của output nói về giới hạn 512 byte này. Lab dùng `office.sh` của [tls.md](../tls.md) mục 3 và `tlsnet.sh` của [handshake.md](../handshake/handshake.md) mục 3.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The laptop fetches a
# page with openssl s_client -msg, which prints as hex every record header
# and every handshake message it sends (>>>) or receives (<<<). The awk
# script keeps one line per record and per message: the first bytes, then the
# type and length they encode. It also keeps the line where s_client names
# the version and cipher suite. Then the same with a web server that cuts its
# records at 512 bytes. Needs no root:
#   unshare --user --map-root-user --net --mount bash messages.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
show() {                                      # show [S_SERVER_OPTIONS]: one connection, one line per record and message
    tls_server "$@"
    (printf 'GET /index.html HTTP/1.0\r\n\r\n'; sleep 0.3) |
        ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
            -CAfile /run/tls/root.pem -msg 2> /dev/null | LC_ALL=C awk '
        function hex(s,   i, n) { n = 0; for (i = 1; i <= length(s); i++) n = n * 16 + index("0123456789abcdef", substr(s, i, 1)) - 1; return n }
        function kind(t) {
            if (t == "14") return "change_cipher_spec"
            if (t == "15") return "alert"
            if (t == "16") return "handshake"
            return "application_data" }
        function flush() { if (rec != "") print rec; rec = "" }
        /^(>>>|<<<) / { dir = substr($0, 1, 3) }
        /RecordHeader/ { flush(); getline
            rec = sprintf("%s record   %s %s %s %s %s  %s, %d byte%s", dir, $1, $2, $3, $4, $5, kind($1), hex($4 $5), hex($4 $5) == 1 ? "" : "s"); next }
        /InnerContent/ { getline; rec = rec sprintf(", inner type %s %s", $1, kind($1)); next }
        /Handshake \[length/ { flush(); name = $NF; getline
            printf "%s   message  %s %s %s %s     %s, %d bytes\n", dir, $1, $2, $3, $4, name, hex($2 $3 $4); next }
        /ChangeCipherSpec \[length/ { flush(); getline; printf "%s   ccs      %s\n", dir, $1; next }
        /Alert \[length/ { flush(); what = $0; sub(/.*\], /, "", what); getline; printf "%s   alert    %s %s        %s\n", dir, $1, $2, what; next }
        /^New, / { flush(); print "    " $0 }
        END { flush() }'
    tls_stop
}
echo "== records of up to 16384 bytes, the default"
show
echo "== records of up to 512 bytes"
show -max_send_frag 512
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash messages.sh
# -> == records of up to 16384 bytes, the default
# -> >>> record   16 03 01 01 38  handshake, 312 bytes
# -> >>>   message  01 00 01 34     ClientHello, 308 bytes
# -> <<< record   16 03 03 00 7a  handshake, 122 bytes
# -> <<<   message  02 00 00 76     ServerHello, 118 bytes
# -> <<< record   14 03 03 00 01  change_cipher_spec, 1 byte
# -> <<< record   17 03 03 00 17  application_data, 23 bytes, inner type 16 handshake
# -> <<<   message  08 00 00 02     EncryptedExtensions, 2 bytes
# -> <<< record   17 03 03 04 18  application_data, 1048 bytes, inner type 16 handshake
# -> <<<   message  0b 00 04 03     Certificate, 1027 bytes
# -> <<< record   17 03 03 00 60  application_data, 96 bytes, inner type 16 handshake
# -> <<<   message  0f 00 00 4b     CertificateVerify, 75 bytes
# -> <<< record   17 03 03 00 45  application_data, 69 bytes, inner type 16 handshake
# -> <<<   message  14 00 00 30     Finished, 48 bytes
# -> >>> record   14 03 03 00 01  change_cipher_spec, 1 byte
# -> >>>   ccs      01
# -> >>> record   17 03 03 00 45  application_data, 69 bytes, inner type 16 handshake
# -> >>>   message  14 00 00 30     Finished, 48 bytes
# ->     New, TLSv1.3, Cipher is TLS_AES_256_GCM_SHA384
# -> >>> record   17 03 03 00 2d  application_data, 45 bytes, inner type 17 application_data
# -> <<< record   17 03 03 00 fa  application_data, 250 bytes, inner type 16 handshake
# -> <<<   message  04 00 00 e5     NewSessionTicket, 229 bytes
# -> <<< record   17 03 03 00 fa  application_data, 250 bytes, inner type 16 handshake
# -> <<<   message  04 00 00 e5     NewSessionTicket, 229 bytes
# -> <<< record   17 03 03 00 4e  application_data, 78 bytes, inner type 17 application_data
# -> <<< record   17 03 03 00 13  application_data, 19 bytes, inner type 15 alert
# -> <<<   alert    01 00        warning close_notify
# -> >>> record   17 03 03 00 13  application_data, 19 bytes, inner type 15 alert
# -> >>>   alert    01 00        warning close_notify
# -> == records of up to 512 bytes
# -> >>> record   16 03 01 01 38  handshake, 312 bytes
# -> >>>   message  01 00 01 34     ClientHello, 308 bytes
# -> <<< record   16 03 03 00 7a  handshake, 122 bytes
# -> <<<   message  02 00 00 76     ServerHello, 118 bytes
# -> <<< record   14 03 03 00 01  change_cipher_spec, 1 byte
# -> <<< record   17 03 03 00 17  application_data, 23 bytes, inner type 16 handshake
# -> <<<   message  08 00 00 02     EncryptedExtensions, 2 bytes
# -> <<< record   17 03 03 02 11  application_data, 529 bytes, inner type 16 handshake
# -> <<< record   17 03 03 02 11  application_data, 529 bytes, inner type 16 handshake
# -> <<< record   17 03 03 00 18  application_data, 24 bytes, inner type 16 handshake
# -> <<<   message  0b 00 04 03     Certificate, 1027 bytes
# -> <<< record   17 03 03 00 60  application_data, 96 bytes, inner type 16 handshake
# -> <<<   message  0f 00 00 4b     CertificateVerify, 75 bytes
# -> <<< record   17 03 03 00 45  application_data, 69 bytes, inner type 16 handshake
# -> <<<   message  14 00 00 30     Finished, 48 bytes
# -> >>> record   14 03 03 00 01  change_cipher_spec, 1 byte
# -> >>>   ccs      01
# -> >>> record   17 03 03 00 45  application_data, 69 bytes, inner type 16 handshake
# -> >>>   message  14 00 00 30     Finished, 48 bytes
# ->     New, TLSv1.3, Cipher is TLS_AES_256_GCM_SHA384
# -> >>> record   17 03 03 00 2d  application_data, 45 bytes, inner type 17 application_data
# -> <<< record   17 03 03 00 fa  application_data, 250 bytes, inner type 16 handshake
# -> <<<   message  04 00 00 e5     NewSessionTicket, 229 bytes
# -> <<< record   17 03 03 00 fa  application_data, 250 bytes, inner type 16 handshake
# -> <<<   message  04 00 00 e5     NewSessionTicket, 229 bytes
# -> <<< record   17 03 03 00 4e  application_data, 78 bytes, inner type 17 application_data
# -> <<< record   17 03 03 00 13  application_data, 19 bytes, inner type 15 alert
# -> <<<   alert    01 00        warning close_notify
# -> >>> record   17 03 03 00 13  application_data, 19 bytes, inner type 15 alert
# -> >>>   alert    01 00        warning close_notify
```

</details>

Mỗi dòng của output đọc như sau. Số byte in sau tên thông điệp là độ dài thân, chưa tính 4 byte header handshake.

- **Byte đầu là loại, ba byte sau là độ dài.** `02 00 00 76` là ServerHello có thân `0x76`, tức 118 byte. `0b 00 04 03` là Certificate có thân `0x403`, tức 1027 byte. `14 00 00 30` là Finished có thân 48 byte. Dòng `New, TLSv1.3, Cipher is TLS_AES_256_GCM_SHA384` cho biết cipher suite, và 48 byte đúng bằng độ dài đầu ra của SHA-384, hàm băm của suite này ([authentication.md](authentication/authentication.md) mục 4.1).
- **Ở lab này, mỗi record bản rõ chở đúng một thông điệp.** Record ClientHello `16 03 01 01 38` dài 312 byte: 4 byte header handshake cộng 308 byte thân. Sau ClientHello và sau ServerHello đều có một lần đổi khóa, nên mỗi thông điệp này phải nằm cuối record của nó (mục 3). Phiên bản `03 01` (TLS 1.0) ở record ClientHello là giá trị [RFC 8446 mục 5.1](https://www.rfc-editor.org/rfc/rfc8446#section-5.1) khuyên dùng (SHOULD) để tương thích ([handshake.md](../handshake/handshake.md) mục 2). Mọi record khác phải mang `03 03`, theo cùng mục đó.
- **Record mã hóa luôn mang loại 23 (byte `17`), loại thật nằm bên trong ([RFC 8446 mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2)).** Bốn record `17 03 03` chở EncryptedExtensions, Certificate, CertificateVerify và Finished. Cả bốn có loại thật 22 (byte `16`, handshake). Cột `inner type` in loại thật ở dạng hex. Độ dài record bằng thông điệp tính cả header handshake, cộng 1 byte loại thật và 16 byte tag của AES-GCM ([record.md](../record/record.md) mục 2). EncryptedExtensions cho record 2 + 4 + 1 + 16 = 23 byte, Certificate cho record 1027 + 4 + 1 + 16 = 1048 byte.
- **OpenSSL đặt mỗi thông điệp vào một record riêng.** Server gửi EncryptedExtensions, Certificate, CertificateVerify và Finished trong bốn record, dù RFC cho phép chúng chung một record (mục 3.4).
- **CertificateVerify có thân 75 byte ở cả hai kết nối**: 2 byte scheme chữ ký, 2 byte độ dài, rồi chữ ký ECDSA dạng DER chứa hai số nguyên r và s. Chữ ký P-256 dạng DER thường dài 70 tới 72 byte tùy giá trị của r và s, nên thân thường dài 74 tới 76 byte ([authentication.md](authentication/authentication.md) mục 3.1).
- **Certificate dài 1027 byte ở cả hai kết nối**, vì server gửi cùng một chuỗi chứng chỉ. Độ dài này lệch vài byte giữa các lần chạy lab, vì `tlsnet.sh` sinh khóa và chứng chỉ mới mỗi lần, và chữ ký ECDSA của CA trong mỗi chứng chỉ cũng đổi độ dài như trên.
- **Change Cipher Spec và alert không phải thông điệp handshake.** Record `14 03 03 00 01` chở một byte `01`, chỉ để handshake trông giống TLS 1.2 với middlebox ([RFC 8446 phụ lục D.4](https://www.rfc-editor.org/rfc/rfc8446#appendix-D.4)). Client in byte `01` của record nó gửi ở dòng `ccs`. Record của server chỉ có dòng header, vì OpenSSL bỏ nó ngay ở tầng record như một record rỗng ([ssl3_record.c dòng 491-518](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L491-L518)). Alert `01 00` là `close_notify` (mục 7). Cả hai không vào transcript (mục 4).
- **Hai record có loại thật 23 chở dữ liệu HTTP.** Record 45 byte chở yêu cầu `GET` 28 byte của laptop. Record 78 byte chở câu trả lời 61 byte của server. Mỗi record thêm 17 byte như trên.
- **Hai NewSessionTicket tới sau Finished của client**, mỗi cái có thân 229 byte trong một record riêng ([resumption.md](../resumption/resumption.md) mục 2). Thông điệp handshake tới sau khi handshake đã xong, như NewSessionTicket, chỉ được OpenSSL xử lý khi ứng dụng gọi `SSL_read` ([rec_layer_s3.c dòng 1684-1729](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1684-L1729)). Ở lab này, s_client đã gửi yêu cầu `GET` trước lần đọc đó, nên hai NewSessionTicket in sau yêu cầu.

Mục 3 giải thích phần sau của output, khi phần dữ liệu của mỗi record tối đa 512 byte.

## 3. Thông điệp trong record

Thông điệp handshake là một dòng byte riêng, chở trong các record bản rõ loại 22 (byte `16`, handshake), hay trong record mã hóa có loại thật 22. Quy tắc của [RFC 8446 mục 5.1](https://www.rfc-editor.org/rfc/rfc8446#section-5.1):

- Nhiều thông điệp có thể nằm chung một record, và một thông điệp có thể bị cắt qua nhiều record.
- Khi một thông điệp bị cắt, không record loại khác nào được chen vào giữa các mảnh. RFC không nêu bên nhận phải trả alert nào khi gặp record chen vào.
- Thông điệp đứng ngay trước một lần đổi khóa phải kết thúc đúng ở cuối record. Byte đứng sau nó phải được bảo vệ bằng khóa mới, mà nếu nằm chung record với nó thì chúng chỉ có khóa cũ bảo vệ, hay không được bảo vệ gì khi record là bản rõ. Vi phạm thì bên nhận trả alert `unexpected_message`. RFC kể năm thông điệp như vậy: ClientHello, ServerHello, EndOfEarlyData, Finished và KeyUpdate.
- Bên gửi không được gửi record handshake rỗng. RFC không nói bên nhận làm gì với record bản rõ rỗng. Với record mã hóa có nội dung handshake hay alert rỗng, [RFC 8446 mục 5.4](https://www.rfc-editor.org/rfc/rfc8446#section-5.4) bắt trả `unexpected_message`.
- Một record bản rõ chở tối đa $2^{14} = 16384$ byte. Record mã hóa dài tối đa $2^{14} + 256 = 16640$ byte ([RFC 8446 mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2)). Nội dung cộng padding vẫn tối đa $2^{14}$ byte ([RFC 8446 mục 5.4](https://www.rfc-editor.org/rfc/rfc8446#section-5.4)). Padding là các byte `00` mà bên gửi được thêm sau loại thật để giấu độ dài thật ([record.md](../record/record.md) mục 2). Phần 256 byte thêm là 1 byte loại thật và tối đa 255 byte mà AEAD được thêm vào. Quá giới hạn là `record_overflow`.

Hình dưới cho thấy flight của server ở lab mục 2, tức nhóm thông điệp server gửi liền nhau trước khi chờ client. Hàng trên là dòng byte thông điệp, các hàng dưới là các cách cắt dòng byte đó vào record. Vạch đỏ là chỗ đổi khóa, nơi không record nào được vắt qua:

<p align="center">
  <img src="images/message_records.svg" alt="Flight của server ở lab mục 2. Hàng trên là dòng byte thông điệp: ServerHello 122 byte, EncryptedExtensions 6 byte, Certificate 1031 byte, CertificateVerify 79 byte và Finished 52 byte, mỗi thông điệp mở đầu bằng header handshake 4 byte. Một vạch đỏ đứng sau ServerHello đánh dấu chỗ đổi khóa sang khóa handshake. Bốn hàng dưới là bốn cách cắt vào record. Mặc định của OpenSSL: mỗi thông điệp một record, một record bản rõ 122 byte rồi các record mã hóa 23, 1048, 96 và 69 byte. Với -max_send_frag 512: Certificate cắt thành ba record mã hóa 529, 529 và 24 byte. Gộp nhiều thông điệp: một record mã hóa chở bốn thông điệp sau ServerHello, RFC cho phép, lab ở mục 3.4 thử với TLS 1.2. Vắt qua chỗ đổi khóa: một record chở cả ServerHello lẫn EncryptedExtensions, bên nhận từ chối với unexpected_message. Số trong ô record là trường độ dài của header record.">
</p>

Phần sau của lab ở mục 2 là hàng `-max_send_frag 512` của hình. Certificate 1031 byte, tính cả header handshake, bị cắt thành ba mảnh dữ liệu 512, 512 và 7 byte. Thêm loại thật và tag, ba record dài 529, 529 và 24 byte. s_client chỉ in thông điệp Certificate một lần, sau khi ghép đủ ba mảnh. ServerHello 122 byte vẫn nằm trong một record.

### 3.1. Ghép thông điệp

OpenSSL ghép lại thông điệp từ các record (message reassembly) bằng hai trạng thái của [`read_state_machine`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c#L577-L640), nửa đọc của state machine (mục 5.1). Việc ghép không quan tâm thông điệp nằm trong bao nhiêu record:

1. Ở `READ_STATE_HEADER`, [`tls_get_message_header`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1160-L1267) gọi `ssl3_read_bytes` tới khi đủ 4 byte header handshake, lấy từ bao nhiêu record cũng được ([dòng 1169-1211](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1169-L1211)).
2. Có header, `read_state_machine` kiểm `msg_type` bằng hàm chuyển trạng thái (transition function) ([statem.c dòng 606-607](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c#L606-L607)). Rồi nó kiểm `length` với giới hạn của loại đó ([dòng 609-613](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c#L609-L613)), và mới cấp bộ đệm (buffer) cho thân ([dòng 616-622](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c#L616-L622)).
3. Ở `READ_STATE_BODY`, [`tls_get_message_body`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1269-L1293) đọc đúng `length` byte. Mỗi lần gọi, `ssl3_read_bytes` chép số byte còn thiếu, nhưng không quá cuối record hiện tại ([rec_layer_s3.c dòng 1448-1479](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1448-L1479)). Thông điệp kết thúc giữa record thì phần còn lại của record nằm chờ cho thông điệp sau.
4. Đủ thân thì thông điệp, kể cả header, mới vào transcript ([statem_lib.c dòng 1316-1339](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1316-L1339)) và tới hàm xử lý của loại đó.

Client có một ngoại lệ ở bước 1. Trong lúc handshake, header `00 00 00 00`, tức HelloRequest của TLS 1.2 với thân rỗng, bị bỏ qua ngay trong `tls_get_message_header` ([statem_lib.c dòng 1213-1231](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1213-L1231)). Nó không qua hàm chuyển trạng thái và không vào transcript, ở mọi phiên bản. Đó là quy tắc của TLS 1.2: client đang handshake bỏ qua HelloRequest ([RFC 5246 mục 7.4.1.1](https://www.rfc-editor.org/rfc/rfc5246#section-7.4.1.1)). Server không có ngoại lệ này.

Ranh giới record chỉ có nghĩa ở năm thông điệp đứng trước một lần đổi khóa. Hàm xử lý của chúng gọi [`RECORD_LAYER_processed_read_pending`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L83-L93) để hỏi record vừa đọc còn byte chưa dùng không. Còn byte nghĩa là thông điệp không kết thúc ở cuối record, và bên nhận trả `unexpected_message` với lý do `not on record boundary`.

<div align="center">

| Thông điệp | Ngay sau nó | Chỗ kiểm trong OpenSSL |
|:---|:---|:---|
| ClientHello | Server đọc bằng khóa handshake, hay khóa 0-RTT | [statem_srvr.c dòng 1661-1665](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1661-L1665), chỉ khi đã chọn TLS 1.3 |
| ServerHello | Client đọc bằng khóa handshake | [statem_clnt.c dòng 1494-1503](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1494-L1503) |
| EndOfEarlyData | Server đọc bằng khóa handshake thay khóa 0-RTT | [statem_srvr.c dòng 4080-4087](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L4080-L4087) |
| Finished | Bên nhận đọc bằng khóa ứng dụng | [statem_lib.c dòng 803-810](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L803-L810) |
| KeyUpdate | Bên nhận đọc bằng khóa ứng dụng mới | [statem_lib.c dòng 656-663](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L656-L663) |

</div>

Khi server chọn TLS 1.2, ClientHello không bị kiểm, vì thông điệp tiếp theo của client trong TLS 1.2 vẫn là bản rõ.

### 3.2. Phân mảnh và ranh giới record

Lab dưới đây thử các quy tắc trên ở phía nhận. Laptop lấy byte của một ClientHello thật từ `s_client -msg`, tự đóng gói vào record theo nhiều cách, rồi gửi bằng socat. Các hàm chung nằm trong `wire.sh`, in cùng khối Code với `raw.sh`. Lab ở mục 5.2, 6.2 và 7.2 cũng dùng file này. Với mỗi ca, `send` chạy một `s_server` chỉ nhận một kết nối (`-naccept 1`) và ghi mọi thông điệp và alert nó gửi hay nhận (`-msg`). Sau đó lab in 7 byte đầu của câu trả lời, các alert trong log của server, và tên hàm cùng lý do lỗi mà OpenSSL ghi. Nhờ `-msg`, lab thấy cả alert server gửi trong record mã hóa.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# wire.sh: helpers for the labs that send hand-made records to the web
# server. Labs source it after office.sh and tlsnet.sh: . ./wire.sh
# client_hello prints the hex of a real ClientHello, taken from openssl
# s_client -msg; hello holds the one of TLS 1.3. hrr_hellos prints the two
# ClientHellos of a handshake with a HelloRetryRequest. For each case, send
# starts an s_server for one connection (-naccept 1) that logs every message
# and alert it sends or receives (-msg), sends the bytes with socat, then
# prints the first 7 bytes of the reply, the alerts in the log of the
# server, and the function and reason of the error OpenSSL logged.
serve() {                                     # serve [S_SERVER_OPTIONS]: an s_server for one connection, logging to server.log
    ip netns exec web openssl s_server -accept 443 -naccept 1 -WWW -msg -cert /run/tls/www.pem \
        -key /run/tls/www.key -cert_chain /run/tls/issuing.pem "$@" > /run/tls/server.log 2>&1 &
    server=$!
    until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
}
client_hello() {                              # client_hello [S_CLIENT_OPTIONS]: hex of a real ClientHello
    serve
    ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile /run/tls/root.pem -msg "$@" < /dev/null 2> /dev/null |
        awk '/^>>> .*Handshake .*ClientHello/ {on = 1; next} on && /^    / {printf "%s", $0; next} on {exit}' | tr -d ' '
    wait $server || true
}
hrr_hellos() {                                # hrr_hellos: hex of the two ClientHellos sent to a server that asks for P-256
    serve -groups P-256
    ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile /run/tls/root.pem -msg < /dev/null 2> /dev/null |
        awk '/^>>> .*Handshake .*ClientHello/ {on = 1; next} on && /^    / {gsub(/ /, ""); printf "%s", $0; next}
            on {print ""; on = 0}'
    wait $server || true
}
hello=$(client_hello)
echo "ClientHello from s_client: $(( ${#hello} / 2 )) bytes with the header, ${hello:0:8} ..."
record() { printf '%s%s%04x%s' $1 ${3:-0301} $(( ${#2} / 2 )) $2; }   # record TYPE HEX [VERSION]: a record around HEX
send() {                                      # send CASE HEX [S_SERVER_OPTIONS]: one connection that sends the bytes HEX
    serve "${@:3}"
    local r=$(xxd -r -p <<< "$2" | ip netns exec laptop socat -t 1 - TCP:198.51.100.10:443 2> /dev/null |
        head -c 7 | xxd -p)
    wait $server || true
    case ${r:0:2} in
        16) printf '%-46s reply %s (handshake record, message type %s)\n' "$1" $r ${r:10:2} ;;
        15) printf '%-46s reply %s (alert record)\n' "$1" $r ;;
        *)  printf '%-46s reply %s\n' "$1" "${r:-nothing}" ;;
    esac
    LC_ALL=C awk '/^>>> .*Alert/ { sub(/.*\], /, ""); print "      server sends    " $0 }
        /^<<< .*Alert/ { sub(/.*\], /, ""); print "      server receives " $0 }
        /:error:/ { split($0, f, ":"); print "      server error    " f[5] ": " f[6] }' /run/tls/server.log
}
```

```bash
#!/bin/bash
# raw.sh: the network of office.sh with the TLS of tlsnet.sh and the helpers
# of wire.sh. The laptop frames the bytes of a real ClientHello into records
# by hand, in different ways, and sends them to the web server: one message
# over many records, other records in between, empty records, records and
# messages at and over the size limits. Records sent after the ClientHello
# carry the version 03 03. Needs no root:
#   unshare --user --map-root-user --net --mount bash raw.sh
. ./office.sh
. ./tlsnet.sh
. ./wire.sh
echo "== one message in many records, two messages in one record"
send "1. one record" "$(record 16 $hello)"
frag=""
for ((i = 0; i < ${#hello}; i += 2)); do frag+=$(record 16 ${hello:i:2}); done
send "2. one record per byte, $(( ${#hello} / 2 )) records" "$frag"
send "3. change_cipher_spec between two halves" "$(record 16 ${hello:0:200})$(record 14 01)$(record 16 ${hello:200})"
send "4. change_cipher_spec inside the header" "$(record 16 ${hello:0:4})$(record 14 01)$(record 16 ${hello:4})"
send "5. hello and a Finished in one record" "$(record 16 ${hello}1400000400000000)"
echo "== empty records"
empty=""
for ((i = 0; i < 32; i++)); do empty+=$(record 16 ''); done
send "6. 32 empty records, then the hello" "$empty$(record 16 $hello)"
send "7. 33 empty records, then the hello" "$empty$(record 16 '')$(record 16 $hello)"
hello12=$(client_hello -tls1_2)
echo "TLS 1.2 ClientHello from s_client -tls1_2: $(( ${#hello12} / 2 )) bytes with the header"
empty=""
for ((i = 0; i < 32; i++)); do empty+=$(record 16 '' 0303); done
send "8. TLS 1.2 hello, then 32 empty records" "$(record 16 $hello12)$empty"
send "9. TLS 1.2 hello, then 33 empty records" "$(record 16 $hello12)$empty$(record 16 '' 0303)"
echo "== record length"
zeros() { head -c $1 /dev/zero | xxd -p | tr -d '\n'; }
send "10. a record of 16384 zero bytes" "$(record 16 $(zeros 16384))"
send "11. a record of 16385 zero bytes" "$(record 16 $(zeros 16385))"
send "12. hello, then type 23 with 16640 bytes" "$(record 16 $hello)$(record 17 $(zeros 16640) 0303)"
send "13. hello, then type 23 with 16641 bytes" "$(record 16 $hello)$(record 17 $(zeros 16641) 0303)"
echo "== message length"
send "14. Finished first, length 0xffffff" "$(record 16 14ffffff00000000)"
send "15. hello, length field 131396" "$(record 16 01020144${hello:8})"
send "16. hello, length field 131397" "$(record 16 01020145${hello:8})"
send "17. hello, length field 10" "$(record 16 0100000a${hello:8})"
send "18. hello, one byte 00 after the extensions" "$(record 16 01$(printf '%06x' $(( 0x${hello:2:6} + 1 )))${hello:8}00)"
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash raw.sh
# -> ClientHello from s_client: 312 bytes with the header, 01000134 ...
# -> == one message in many records, two messages in one record
# -> 1. one record                                  reply 160303007a0200 (handshake record, message type 02)
# ->       server sends    fatal decode_error
# ->       server error    ssl3_read_n: unexpected eof while reading
# -> 2. one record per byte, 312 records            reply 160303007a0200 (handshake record, message type 02)
# ->       server sends    fatal decode_error
# ->       server error    ssl3_read_n: unexpected eof while reading
# -> 3. change_cipher_spec between two halves       reply 1503010002020a (alert record)
# ->       server sends    fatal unexpected_message
# ->       server error    ssl3_read_bytes: unexpected message
# -> 4. change_cipher_spec inside the header        reply 1503030002020a (alert record)
# ->       server sends    fatal unexpected_message
# ->       server error    tls_get_message_header: bad change cipher spec
# -> 5. hello and a Finished in one record          reply 1503030002020a (alert record)
# ->       server sends    fatal unexpected_message
# ->       server error    tls_early_post_process_client_hello: not on record boundary
# -> == empty records
# -> 6. 32 empty records, then the hello            reply 160303007a0200 (handshake record, message type 02)
# ->       server sends    fatal decode_error
# ->       server error    ssl3_read_n: unexpected eof while reading
# -> 7. 33 empty records, then the hello            reply 1503030002020a (alert record)
# ->       server sends    fatal unexpected_message
# ->       server error    ssl3_get_record: record too small
# -> TLS 1.2 ClientHello from s_client -tls1_2: 207 bytes with the header
# -> 8. TLS 1.2 hello, then 32 empty records        reply 16030300410200 (handshake record, message type 02)
# ->       server sends    fatal decode_error
# ->       server error    ssl3_read_n: unexpected eof while reading
# -> 9. TLS 1.2 hello, then 33 empty records        reply 16030300410200 (handshake record, message type 02)
# ->       server sends    fatal unexpected_message
# ->       server error    ssl3_get_record: record too small
# -> == record length
# -> 10. a record of 16384 zero bytes               reply 1503030002020a (alert record)
# ->       server sends    fatal unexpected_message
# ->       server error    ossl_statem_server_read_transition: unexpected message
# -> 11. a record of 16385 zero bytes               reply 15030300020216 (alert record)
# ->       server sends    fatal record_overflow
# ->       server error    ssl3_get_record: data length too long
# -> 12. hello, then type 23 with 16640 bytes       reply 160303007a0200 (handshake record, message type 02)
# ->       server sends    fatal bad_record_mac
# ->       server error    ssl3_get_record: decryption failed or bad record mac
# -> 13. hello, then type 23 with 16641 bytes       reply 160303007a0200 (handshake record, message type 02)
# ->       server sends    fatal record_overflow
# ->       server error    ssl3_get_record: encrypted length too long
# -> == message length
# -> 14. Finished first, length 0xffffff            reply 1503030002020a (alert record)
# ->       server sends    fatal unexpected_message
# ->       server error    ossl_statem_server_read_transition: unexpected message
# -> 15. hello, length field 131396                 reply 15030300020232 (alert record)
# ->       server sends    fatal decode_error
# ->       server error    ssl3_read_n: unexpected eof while reading
# -> 16. hello, length field 131397                 reply 1503030002022f (alert record)
# ->       server sends    fatal illegal_parameter
# ->       server error    read_state_machine: excessive message size
# -> 17. hello, length field 10                     reply 15030300020232 (alert record)
# ->       server sends    fatal decode_error
# ->       server error    tls_process_client_hello: length mismatch
# -> 18. hello, one byte 00 after the extensions    reply 15030300020232 (alert record)
# ->       server sends    fatal decode_error
# ->       server error    tls_process_client_hello: length mismatch
```

</details>

Dòng đầu là ClientHello lab lấy từ s_client: 312 byte kể cả header handshake `01 00 01 34`. Câu trả lời `160303007a0200` là 5 byte header record của ServerHello, `msg_type` `02`, rồi byte đầu `00` của trường `length`. Ca 8 và 9 gửi ClientHello TLS 1.2 dài 207 byte của `s_client -tls1_2`, nên server trả ServerHello của TLS 1.2, trong record 65 byte (`16 03 03 00 41`). Câu trả lời `15 03 03 00 02 02 0a` là record alert bản rõ 2 byte: mức 2 (fatal), mã 10. Log gốc của server còn ghi tên file và số dòng theo bản build của gói Ubuntu, vốn có thêm bản vá so với tag openssl-3.0.2. Lab chỉ giữ tên hàm và lý do, nên mỗi dòng lỗi tra được trong source ở tag đó.

<div align="center">

| Ca | Quy tắc | Kết quả | Chỗ kiểm trong OpenSSL |
|:---|:---|:---|:---|
| 1 | Đối chứng: ClientHello trong một record | ServerHello | |
| 2 | Một thông điệp cắt qua nhiều record | ServerHello | [`tls_get_message_header`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1169-L1211), [`tls_get_message_body`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1283-L1293) |
| 3 | Record khác chen giữa hai mảnh của ClientHello đầu, khi server đang đọc thân | `unexpected_message` (10) | [rec_layer_s3.c dòng 1512-1523](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1512-L1523) |
| 4 | Như trên, khi server đang đọc header | `unexpected_message` (10) | [statem_lib.c dòng 1179-1188](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1179-L1188) |
| 5 | ClientHello phải kết thúc ở cuối record | `unexpected_message` (10) | [statem_srvr.c dòng 1661-1665](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1661-L1665) |
| 6 tới 9 | Tối đa 32 record rỗng liên tiếp | 32 qua được, cái thứ 33 là `unexpected_message` (10) | [ssl3_record.c dòng 752-762](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L752-L762) |
| 10 tới 18 | Giới hạn kích thước | mục 3.3 | mục 3.3 |

</div>

- **Ranh giới record không có nghĩa với thông điệp.** Ở ca 2, ClientHello đi trong 312 record 1 byte, kể cả 4 byte header handshake. Server ghép lại và trả lời như ca 1.
- **Ca 1, 2, 6 và 8 cũng có alert, vì kết nối đóng giữa handshake.** socat gửi hết byte là đóng chiều gửi của TCP (tùy chọn `-t` trong [man page socat của Ubuntu 22.04](https://manpages.ubuntu.com/manpages/jammy/man1/socat.1.html)). Server trả cả flight của nó, đọc flight tiếp theo của client và gặp EOF. OpenSSL 3.0 coi EOF giữa handshake là lỗi: lý do `unexpected eof while reading`, alert `decode_error` ([rec_layer_s3.c dòng 301-310](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L301-L310)). Alert này đi sau flight của server, nên 7 byte đầu của câu trả lời không chứa nó, và chỉ log của server cho thấy nó. Với TLS 1.3, nó còn đã được mã hóa.
- **OpenSSL không có bước kiểm riêng cho quy tắc chen record.** Ca 3 và 4 bị từ chối vì server chưa chọn phiên bản, và chỗ từ chối tùy server đang đọc header hay thân. Sau khi server đã chọn TLS 1.3, kết quả tùy loại record chen vào (ca 32 tới 34 ở mục 5.2).
- **Trước khi chọn phiên bản, Change Cipher Spec chen vào bị chặn ở hai chỗ.** Trong TLS 1.2, Change Cipher Spec báo bên gửi chuyển sang khóa vừa thương lượng, nên state machine phải thấy nó. Vì vậy, khi chưa chọn TLS 1.3, `ssl3_read_bytes` chuyển record Change Cipher Spec lên cho bên gọi nào truyền tham số `recvd_type` ([rec_layer_s3.c dòng 1408-1411](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1408-L1411)). `tls_get_message_header` có truyền, còn `tls_get_message_body` thì không ([statem_lib.c dòng 1171](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1171), [dòng 1284](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1284)). Ở ca 3, header đã đủ và server đang đọc thân. Record rơi xuống nhánh xử lý record lạ khi chưa chọn phiên bản. Lúc đó server chỉ được nhận ClientHello, nên `ssl3_read_bytes` trả `unexpected_message` ([dòng 1512-1523](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1512-L1523)). Trước khi gửi alert, nhánh này chép phiên bản của record bị chặn, `03 01`, vào kết nối, nên alert mang `03 01` (mục 5.2). Ở ca 4, header mới có 2 byte, nên record tới `tls_get_message_header`. Hàm này chỉ chấp nhận Change Cipher Spec khi chưa đọc byte nào của header ([statem_lib.c dòng 1179-1188](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1179-L1188)), nên lý do là `bad change cipher spec`. Ca 20 ở mục 5.2 là nhánh còn lại: Change Cipher Spec tới trước byte header đầu tiên thì đi lên state machine.
- **Ranh giới record có nghĩa ở chỗ đổi khóa.** Ở ca 5, ClientHello đúng nhưng 8 byte của một Finished nằm sau nó trong cùng record. Server từ chối phần đuôi đó và đóng kết nối, với lý do `not on record boundary`. Chấp nhận phần đuôi nghĩa là coi byte bản rõ như byte đã được bảo vệ bằng khóa handshake. Hàng cuối của hình là quy tắc này ở phía client. [server-hello.md](server-hello/server-hello.md) mục 2.3 tăng trường độ dài trong header record của ServerHello, để byte của record kế tiếp thành đuôi của record này, và client trả `unexpected_message` với cùng lý do.
- **OpenSSL đếm record rỗng liên tiếp và từ chối cái thứ 33.** Bộ đếm (counter) có ở mọi phiên bản, và về 0 khi gặp record không rỗng ([ssl3_record.c dòng 752-762](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L752-L762), `MAX_EMPTY_RECORDS` ở [dòng 151-157](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L151-L157)). Record rỗng thứ 33 bị trả `unexpected_message` với lý do `record too small`: ca 7 trước ClientHello, ca 9 sau một ClientHello TLS 1.2. Giới hạn này chỉ để kẻ tấn công không giữ bên nhận trong một vòng lặp vô tận. Khi đã chọn TLS 1.3, record handshake hay alert rỗng bị từ chối trước khi tới bộ đếm ([dòng 706-716](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L706-L716)), như ca 40 ở mục 7.2. Chỉ record application_data rỗng và Change Cipher Spec còn tới bộ đếm (ca 30 và 31 ở mục 5.2).

Ca 5 cho thấy server đọc đúng ClientHello từ một record chứa hai thông điệp, rồi mới từ chối vì quy tắc đổi khóa. Mục 3.4 thử nhánh thành công của quy tắc gộp.

### 3.3. Giới hạn kích thước

Có hai tầng giới hạn. Giới hạn record là của RFC. Giới hạn thông điệp theo từng loại là của OpenSSL.

- **Giới hạn record nằm ở tầng record, trước mọi thông điệp.** Ca 10 là record chứa 16384 byte `00`. Nó qua được tầng record ([ssl3_record.c dòng 726-730](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L726-L730)). Tầng handshake đọc ra một thông điệp loại 0, HelloRequest của TLS 1.2. Server không có ngoại lệ HelloRequest của client (mục 3.1), nên trả `unexpected_message`. Thêm một byte nữa ở ca 11 thì tầng record từ chối ngay với `record_overflow`.
- **Record mã hóa được dài hơn record bản rõ 256 byte.** Sau ClientHello, server đã đọc bằng khóa handshake. Ca 12 gửi record loại 23 dài 16640 byte. Nó qua bước kiểm độ dài ([dòng 393-398](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L393-L398)), rồi hỏng ở bước giải mã với `bad_record_mac`, vì 16640 byte `00` không phải dữ liệu đã mã hóa. Ca 13 dài 16641 byte và bị trả `record_overflow` trước khi giải mã.

RFC không đặt giới hạn riêng cho từng loại thông điệp. Ngoài $2^{24} - 1$ byte của trường `length`, mỗi thông điệp chỉ bị giới hạn bởi cú pháp của chính nó ([RFC 8446 phụ lục B.3](https://www.rfc-editor.org/rfc/rfc8446#appendix-B.3)). OpenSSL đặt giới hạn cho từng loại, và kiểm ngay sau header, trước khi cấp bộ đệm (mục 3.1, bước 2). Một header khai `length` lớn vì vậy không làm OpenSSL cấp tới 16 MiB. Bảng dưới đặt giới hạn của OpenSSL cạnh mức cú pháp cho phép. Mỗi số ở cột cú pháp cộng các trường của thông điệp, mỗi danh sách tính cả trường độ dài của nó. Ví dụ, ServerHello gồm `legacy_version` 2 byte, random 32 byte, session ID tối đa 1 + 32 byte, cipher suite 2 byte, phương thức nén 1 byte và khối extension tối đa 2 + 65535 byte. Ba hàng cuối là thông điệp TLS 1.2, tính cho ECDHE của lab mục 8 ([RFC 8422 mục 5.4](https://www.rfc-editor.org/rfc/rfc8422#section-5.4), [mục 5.7](https://www.rfc-editor.org/rfc/rfc8422#section-5.7)):

<div align="center">

| Thông điệp | Thân tối đa ở OpenSSL (byte) | Thân tối đa theo cú pháp (byte) | So với cú pháp | Chỗ đặt trong OpenSSL |
|:---|---:|:---|:---|:---|
| ClientHello | 131396 | 131396, công thức dưới bảng | bằng | [statem_srvr.c dòng 1112-1127](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1112-L1127) |
| ServerHello, HelloRetryRequest | 65607 | 2 + 32 + 33 + 2 + 1 + 65537 = 65607 | bằng | [statem_local.h dòng 31-32](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_local.h#L31-L32) |
| EncryptedExtensions | 20000 | 2 + 65535 = 65537 | thấp hơn | [statem_local.h dòng 23](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_local.h#L23) |
| Certificate | `max_cert_list`, mặc định 102400 | $2^{24} - 1$, giới hạn của trường `length` | thấp hơn | [ssl.h.in dòng 644](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/ssl.h.in#L644), [statem_clnt.c dòng 970-971](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L970-L971) |
| CertificateRequest | `max_cert_list`, mặc định 102400 | 256 + 65537 = 65793 | cao hơn | [statem_clnt.c dòng 982-988](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L982-L988) |
| CertificateVerify | 16384 | 2 + 65537 = 65539 | thấp hơn | [statem_clnt.c dòng 973-974](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L973-L974) |
| NewSessionTicket | 131338 | 4 + 4 + 256 + 65537 + 65536 = 131337 | cao hơn | [statem_local.h dòng 24](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_local.h#L24) |
| Finished | 64 | độ dài của hàm băm: 32 hay 48 | cao hơn | [statem_local.h dòng 34-35](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_local.h#L34-L35) |
| KeyUpdate | 1 | 1 | bằng | [statem_local.h dòng 28](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_local.h#L28) |
| EndOfEarlyData | 0 | 0 | bằng | [statem_local.h dòng 21](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_local.h#L21) |
| ServerKeyExchange | 102400 | 3 + 256 + 2 + 65537 = 65798 | cao hơn | [statem_local.h dòng 26](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_local.h#L26), [statem_clnt.c dòng 979-980](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L979-L980) |
| ServerHelloDone | 0 | 0 | bằng | [statem_local.h dòng 27](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_local.h#L27), [statem_clnt.c dòng 990-991](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L990-L991) |
| ClientKeyExchange | 2048 | 1 + 255 = 256 | cao hơn | [statem_srvr.c dòng 1129](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1129), [dòng 1154-1155](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1154-L1155) |

</div>

Giới hạn của ClientHello là độ dài lớn nhất mà cú pháp ClientHello cho phép ([RFC 8446 mục 4.1.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.2)). Comment ở statem_srvr.c cộng từng trường như trên. `legacy_version` dài 2 byte, random 32 byte, session ID tối đa 1 + 32 byte. Danh sách cipher suite dài tối đa $2 + (2^{16} - 2)$ byte, danh sách nén $1 + (2^{8} - 1)$ byte, khối extension $2 + (2^{16} - 1)$ byte:

$$
2 + 32 + 1 + 32 + 2 + (2^{16} - 2) + 1 + (2^{8} - 1) + 2 + (2^{16} - 1) = 131396
$$

Cột so sánh chia các giới hạn thành ba nhóm:

- **Ba giới hạn thấp hơn cú pháp: EncryptedExtensions, Certificate và CertificateVerify.** OpenSSL vì vậy từ chối cả thông điệp hợp lệ theo RFC mà dài hơn chúng.
- **Năm giới hạn bằng đúng cú pháp.** Thông điệp vượt chúng thì sai cú pháp. OpenSSL chặn nó ngay ở header với `illegal_parameter`, như ca 16, trong khi RFC đòi `decode_error`.
- **Các giới hạn còn lại cao hơn cú pháp.** Thông điệp dài quá cú pháp mà vẫn dưới giới hạn đi tới hàm xử lý và bị trả `decode_error` ở đó. Ví dụ, Finished của SHA-384 có thân 48 byte. Thân 49 tới 64 byte bị trả `decode_error` với lý do `bad digest length` ([statem_lib.c dòng 821-824](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L821-L824)), còn thân từ 65 byte bị trả `illegal_parameter` ngay ở header.

Năm ca cuối của lab đổi header của thông điệp đầu tiên. Ca 14 gửi 8 byte: header của một Finished khai độ dài `0xffffff`, rồi 4 byte `00`. Bốn ca sau giữ thân ClientHello và đổi trường `length`, và ca 18 còn thêm một byte `00` sau khối extension:

- **Loại được kiểm trước độ dài.** Ca 14 gửi Finished làm thông điệp đầu tiên, với độ dài `0xffffff`. Server trả `unexpected_message` từ hàm chuyển trạng thái, không phải lỗi độ dài, vì `msg_type` được kiểm trước.
- **131396 qua được, 131397 thì không.** Ở ca 15, header khai đúng giới hạn. Server cấp bộ đệm và chờ thân, rồi gặp EOF khi socat đóng kết nối, nên alert là `decode_error` bản rõ. Ở ca 16, header khai thêm một byte, và server trả `illegal_parameter` với lý do `excessive message size` ([statem.c dòng 609-613](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c#L609-L613)).
- **Alert của ca 16 lệch RFC.** 131397 byte vượt mức cú pháp ClientHello cho phép. Với độ dài ngoài khoảng cú pháp, [RFC 8446 mục 6](https://www.rfc-editor.org/rfc/rfc8446#section-6) đòi (MUST) `decode_error`, còn OpenSSL trả `illegal_parameter`.
- **Thân thiếu byte là `decode_error`, ở cả RFC lẫn OpenSSL.** Ở ca 17, độ dài 10 làm thân chỉ còn 2 byte `legacy_version` và 8 byte random. Server không đọc đủ random 32 byte và trả `decode_error` với lý do `length mismatch` ([statem_srvr.c dòng 1505-1512](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1505-L1512)).
- **Thân thừa byte cũng là `decode_error`.** Ca 18 khai độ dài đúng bằng thân, nhưng sau khối extension còn một byte `00`. Khối extension không dùng hết phần còn lại của thân, nên server trả `decode_error` với cùng lý do `length mismatch` ([statem_srvr.c dòng 1552-1556](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1552-L1556)).

### 3.4. Gộp thông điệp

Quy tắc đầu ở mục 3 cho phép nhiều thông điệp chung một record. OpenSSL không tự gửi kiểu đó (mục 2), nên lab dưới đây dựng nó bằng một relay. `relay12` chạy ở router, nơi iptables chuyển mọi kết nối của laptop tới port 443 sang port 8443 của nó. Relay mở kết nối riêng tới server, rồi chuyển từng record nguyên vẹn qua lại hai chiều. Với `merge`, nó giữ các record handshake của server tới hết ServerHelloDone, rồi gửi phần dữ liệu của chúng cho client trong một record. Lab dùng TLS 1.2, vì flight đầu của server TLS 1.2 gồm bốn thông điệp bản rõ liền nhau: ServerHello, Certificate, ServerKeyExchange và ServerHelloDone (mục 8). Với TLS 1.3, relay không có khóa nên không gộp được các record mã hóa. Chế độ `xor` của relay dùng ở mục 8.1, chế độ `insert` ở ca 48 của mục 7.2.

<details>
<summary>Code</summary>

```cpp
// relay12.cpp: an on-path relay for the labs of message.md. It runs on the
// router, where iptables redirects the laptop's connections for port 443 to
// port 8443. The relay accepts one such connection, opens its own connection
// to the server, and relays both directions record by record. It reads each
// record whole before it forwards it, and prints what it changed. Modes:
//   merge: the server's handshake records, up to the one that holds
//     ServerHelloDone, go to the client as one record.
//   xor SIDE TYPE OFFSET MASK: in the first handshake message of type TYPE
//     that SIDE (server or client) sends, byte OFFSET of the body is XORed
//     with MASK. TYPE and MASK are hex. Offsets -4 to -1 reach the 4-byte
//     handshake header; -1 is the low byte of its length field.
//   insert N HEX: after the first N records of the server, the relay sends
//     the bytes HEX to the client.
// merge and xor read the plaintext records of TLS 1.2, which carry one
// handshake message each.
//   g++ -std=c++17 -O2 -Wall -Wextra relay12.cpp -o relay12
//   ./relay12 198.51.100.10 merge
//   ./relay12 198.51.100.10 xor server 0c 3 df
//   ./relay12 198.51.100.10 insert 1 15030300020228
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdio>
#include <string>
#include <vector>

using bytes = std::vector<unsigned char>;

struct edit {                                   // what the relay changes, from the command line
    bool merge = false;
    int side = -1;                              // xor: 0 for records from the server, 1 from the client
    int type = 0, offset = 0, mask = 0;
    int insert_after = -1;                      // insert: server records forwarded before the new bytes
    bytes insert_bytes;
};

static bytes from_hex(const std::string& hex) {
    bytes out;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) out.push_back(std::stoi(hex.substr(i, 2), nullptr, 16));
    return out;
}

int main(int argc, char** argv) {
    edit e;
    if (argc == 3 && std::string(argv[2]) == "merge") {
        e.merge = true;
    } else if (argc == 7 && std::string(argv[2]) == "xor") {
        e.side = std::string(argv[3]) == "client" ? 1 : 0;
        e.type = std::stoi(argv[4], nullptr, 16);
        e.offset = std::stoi(argv[5]);
        e.mask = std::stoi(argv[6], nullptr, 16);
    } else if (argc == 5 && std::string(argv[2]) == "insert") {
        e.insert_after = std::stoi(argv[3]);
        e.insert_bytes = from_hex(argv[4]);
    } else {
        return 1;
    }
    int listener = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(8443);
    bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    listen(listener, 1);
    sockaddr_in server{};
    server.sin_family = AF_INET;
    server.sin_port = htons(443);
    inet_pton(AF_INET, argv[1], &server.sin_addr);
    int client = accept(listener, nullptr, nullptr);
    int up = socket(AF_INET, SOCK_STREAM, 0);
    if (connect(up, reinterpret_cast<sockaddr*>(&server), sizeof server) != 0) return 1;
    int fd[2] = {up, client};                   // index 0: the server side, 1: the client side
    const char* name[2] = {"server", "client"};
    bytes in[2], held;                          // bytes read but not yet a whole record; merged bodies
    bool merged = false, edited = false, inserted = false;
    int server_records = 0;
    unsigned char buf[16384];
    pollfd fds[2] = {{up, POLLIN, 0}, {client, POLLIN, 0}};
    for (bool open = true; open && poll(fds, 2, -1) > 0;) {
        for (int i = 0; i < 2 && open; i++) {
            if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            ssize_t n = read(fd[i], buf, sizeof buf);
            if (n <= 0) {
                open = false;
                break;
            }
            in[i].insert(in[i].end(), buf, buf + n);
            while (in[i].size() >= 5 && in[i].size() >= 5u + (in[i][3] << 8 | in[i][4])) {
                size_t len = 5 + (in[i][3] << 8 | in[i][4]);
                bytes record(in[i].begin(), in[i].begin() + len);
                in[i].erase(in[i].begin(), in[i].begin() + len);
                bool handshake = record[0] == 0x16 && len > 5;
                if (e.merge && i == 0 && !merged && handshake) {
                    held.insert(held.end(), record.begin() + 5, record.end());
                    printf("server record: handshake, %zu bytes, message type %02x\n", len - 5, record[5]);
                    if (record[5] != 0x0e) continue;          // wait for ServerHelloDone
                    bytes out = {0x16, 0x03, 0x03, static_cast<unsigned char>(held.size() >> 8),
                                 static_cast<unsigned char>(held.size() & 0xff)};
                    out.insert(out.end(), held.begin(), held.end());
                    printf("relay sends one record of %zu bytes: %02x %02x %02x %02x %02x\n", held.size(),
                           out[0], out[1], out[2], out[3], out[4]);
                    send(fd[1], out.data(), out.size(), 0);
                    merged = true;
                    continue;
                }
                int pos = 9 + e.offset;                     // 5 bytes of record header, 4 of handshake header
                if (i == e.side && !edited && handshake && record[5] == e.type && pos >= 5
                        && static_cast<size_t>(pos) < len) {
                    unsigned char& b = record[pos];
                    printf("%s message %02x, body byte %d: %02x -> %02x\n", name[i], e.type, e.offset, b, b ^ e.mask);
                    b ^= e.mask;
                    edited = true;
                }
                if (i == 0 && !inserted && server_records == e.insert_after) {
                    printf("inserts before server record %d:", server_records + 1);
                    for (unsigned char c : e.insert_bytes) printf(" %02x", c);
                    printf("\n");
                    send(fd[1], e.insert_bytes.data(), e.insert_bytes.size(), 0);
                    inserted = true;
                }
                send(fd[1 - i], record.data(), record.size(), 0);
                if (i == 0) server_records++;
            }
            fflush(stdout);
        }
    }
    close(client);
    close(up);
}
```

```bash
#!/bin/bash
# merge.sh: the network of office.sh with the TLS of tlsnet.sh. The router
# redirects the laptop's port 443 to relay12, which merges the first flight
# of the TLS 1.2 server, ServerHello to ServerHelloDone, into one record. The
# laptop fetches a page with openssl s_client -tls1_2 -msg; the lab prints
# the records and messages s_client receives before it sends its own flight,
# then how the connection ends. Needs no root:
#   unshare --user --map-root-user --net --mount bash merge.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
tls_server
ip netns exec router iptables -t nat -I PREROUTING -i eth0 -p tcp --dport 443 -j REDIRECT --to-ports 8443
ip netns exec router ./relay12 198.51.100.10 merge > /run/tls/relay.log 2>&1 &
relay=$!
until ip netns exec router ss -ltn | grep -q ':8443 '; do sleep 0.05; done
(printf 'GET /index.html HTTP/1.0\r\n\r\n'; sleep 0.5) |
    ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile /run/tls/root.pem -tls1_2 -msg > /run/tls/client.log 2>&1 || true
wait $relay || true
tls_stop
echo "== relay"
cat /run/tls/relay.log
echo "== s_client, up to its own flight"
LC_ALL=C awk '/^<<< .*RecordHeader/ { getline; print "<<< record   " $1 " " $2 " " $3 " " $4 " " $5 }
    /^<<< .*Handshake/ { print "<<<   message " $NF }
    /^>>> .*ClientKeyExchange/ { exit }' /run/tls/client.log
grep -E '^New, |Verify return code|^HTTP/' /run/tls/client.log
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra relay12.cpp -o relay12
unshare --user --map-root-user --net --mount bash merge.sh
# -> == relay
# -> server record: handshake, 65 bytes, message type 02
# -> server record: handshake, 1023 bytes, message type 0b
# -> server record: handshake, 116 bytes, message type 0c
# -> server record: handshake, 4 bytes, message type 0e
# -> relay sends one record of 1208 bytes: 16 03 03 04 b8
# -> == s_client, up to its own flight
# -> <<< record   16 03 03 04 b8
# -> <<<   message ServerHello
# -> <<<   message Certificate
# -> <<<   message ServerKeyExchange
# -> <<<   message ServerHelloDone
# -> New, TLSv1.2, Cipher is ECDHE-ECDSA-AES256-GCM-SHA384
# ->     Verify return code: 0 (ok)
# -> HTTP/1.0 200 ok
```

</details>

Relay nhận bốn record dài 65, 1023, 116 và 4 byte, và gửi một record 1208 byte, đúng tổng của chúng, với header `16 03 03 04 b8`. s_client đọc bốn thông điệp từ record đó như từ bốn record riêng, rồi xong handshake. Dòng `New, TLSv1.2, ...` cho biết phiên bản và cipher suite, `Verify return code: 0 (ok)` cho biết chứng chỉ được chấp nhận, và `HTTP/1.0 200 ok` cho biết trang đã tải được. Việc ghép thông điệp ở mục 3.1 không quan tâm ranh giới record, nên đây là nhánh thành công của quy tắc gộp. Ca 5 ở mục 3.2 là nhánh lỗi, khi chỗ gộp vắt qua một lần đổi khóa.

## 4. Transcript

Transcript là chuỗi các thông điệp handshake đã gửi và nhận, theo đúng thứ tự, mỗi thông điệp tính cả header handshake 4 byte ([RFC 8446 mục 4.4.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.1)). Nó không gồm header record, record Change Cipher Spec, alert, NewSessionTicket hay KeyUpdate. Bản băm transcript là giá trị băm của cả chuỗi, tính bằng hàm băm của cipher suite đã chọn, như SHA-384 với TLS_AES_256_GCM_SHA384:

$$
\mathrm{TranscriptHash}(M_1, \ldots, M_n) = \mathrm{Hash}(M_1 \,\|\, M_2 \,\|\, \cdots \,\|\, M_n)
$$

Ở đây $M_i$ là thông điệp thứ $i$, tính cả header handshake, và $\mathrm{Hash}$ là hàm băm của cipher suite.

Client chưa biết hàm băm khi gửi ClientHello, vì cipher suite chỉ được chọn ở ServerHello. OpenSSL vì vậy giữ byte của các thông điệp đầu trong một bộ đệm ([s3_enc.c dòng 342-365](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_enc.c#L342-L365)), và chỉ băm cả bộ đệm khi đã biết hàm băm ([dòng 367-404](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_enc.c#L367-L404)). Với TLS 1.3, mỗi thông điệp vào transcript khi đã đọc đủ thân, trừ NewSessionTicket và KeyUpdate, và trừ HelloRetryRequest ở cuối mục này.

Mỗi secret, chữ ký hay MAC dùng transcript tới một điểm khác nhau. Các điểm đó nằm ở bảng Handshake Context của [RFC 8446 mục 4.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.4), ở key schedule của [RFC 8446 mục 7.1](https://www.rfc-editor.org/rfc/rfc8446#section-7.1) và ở quy tắc binder của [RFC 8446 mục 4.2.11.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.11.2). Các secret là các bước của key schedule ([key-schedule.md](../key-schedule/key-schedule.md) mục 3). Handshake traffic secret sinh khóa handshake, application traffic secret sinh khóa ứng dụng. Client early traffic secret sinh khóa 0-RTT (mục 2). Ứng dụng dùng exporter master secret để dẫn khóa cho giao thức khác, gắn với đúng kết nối này ([RFC 8446 mục 7.5](https://www.rfc-editor.org/rfc/rfc8446#section-7.5)). Early exporter master secret làm việc đó cho dữ liệu 0-RTT. Resumption master secret sinh PSK cho lần kết nối sau. Binder là HMAC mà client đặt trong extension `pre_shared_key` ở cuối ClientHello, với khóa sinh từ PSK, để chứng minh nó giữ PSK đó ([resumption.md](../resumption/resumption.md) mục 3).

Cột cuối của bảng là độ dài transcript tới điểm đó, ở kết nối đầu của lab mục 2. Nó cộng độ dài các thông điệp, tính cả header handshake: ClientHello 312 byte, ServerHello 122, EncryptedExtensions 6, Certificate 1031, CertificateVerify 79, mỗi Finished 52.

<div align="center">

| Giá trị | Transcript tới hết | Độ dài transcript ở lab mục 2 |
|:---|:---|---:|
| Binder của PSK | ClientHello cắt trước danh sách binder ([resumption.md](../resumption/resumption.md) mục 3). Sau HelloRetryRequest: `message_hash`, HelloRetryRequest, rồi ClientHello thứ hai cắt như vậy ([RFC 8446 mục 4.2.11.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.11.2)) | không có PSK |
| Client early traffic secret, early exporter master secret | ClientHello ([resumption.md](../resumption/resumption.md) mục 4) | không có 0-RTT |
| Handshake traffic secret của hai chiều | ServerHello | 434 byte |
| CertificateVerify của server | Certificate | 1471 byte |
| Finished của server | CertificateVerify; EncryptedExtensions khi dùng PSK | 1550 byte |
| Application traffic secret, exporter master secret | Finished của server | 1602 byte |
| CertificateVerify của client | Certificate của client | không có |
| Finished của client | Finished của server, cộng EndOfEarlyData nếu có 0-RTT, cộng Certificate và CertificateVerify của client nếu có | 1602 byte |
| Resumption master secret | Finished của client | 1654 byte |
| CertificateVerify của client khi xác thực sau handshake | Finished của client, CertificateRequest sau handshake, rồi Certificate của client ([authentication.md](authentication/authentication.md) mục 6.3) | không có |
| Finished của client khi xác thực sau handshake | Như hàng trên, cộng CertificateVerify của client nếu có | không có |

</div>

Binder là một ngoại lệ của quy tắc mỗi thông điệp vào transcript nguyên vẹn. Binder nằm trong chính ClientHello mà nó phủ, nên ClientHello bị cắt trước danh sách binder, nhưng các trường độ dài vẫn tính như đã có binder.

[authentication.md](authentication/authentication.md) mục 3.3 dựng lại nội dung được ký của CertificateVerify từ capture của một lần tải trang (mục 2.1 của note đó), rồi kiểm chữ ký. Mục 4.2 của note đó tính lại cả hai Finished và so với từng byte trên dây.

Transcript đi vào cả khóa. Nếu kẻ ở giữa (man-in-the-middle) đảo cả 8 bit của byte đầu tiên trong random của ClientHello (XOR với `0xff`), hai bên tính ra hai handshake traffic secret khác nhau. Client không giải mã được record mã hóa đầu tiên của server, và gửi alert `bad_record_mac` trước cả khi đọc tới Finished ([authentication.md](authentication/authentication.md) mục 5.1). Sửa một byte mà bên nhận có kiểm, như trường độ dài, thì handshake dừng sớm hơn, ngay ở bước kiểm đó. Ví dụ, ca 17 ở mục 3.3 đổi trường độ dài của ClientHello, và server trả `decode_error` khi chưa có khóa nào.

HelloRetryRequest có một quy tắc riêng. Sau mọi HelloRetryRequest, cả hai bên thay ClientHello đầu trong transcript bằng một thông điệp tổng hợp (synthetic) loại 254, `message_hash`, có thân là hash của ClientHello đầu ([RFC 8446 mục 4.4.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.1)). Lý do của cách dựng này là server có thể không giữ trạng thái (stateless) giữa hai ClientHello. Server như vậy cất hash của ClientHello đầu vào extension cookie của HelloRetryRequest, và client gửi lại cookie đó trong ClientHello thứ hai ([server-hello.md](server-hello/server-hello.md) mục 4.4). Vì ClientHello đầu chỉ vào transcript qua hash của nó, server lấy lại hash đó từ cookie là tính tiếp được transcript. Thông điệp tổng hợp có dạng:

$$
\mathrm{message\_hash} = \texttt{fe}\ \|\ \texttt{00 00}\ \|\ \mathrm{Hash.length}\ \|\ \mathrm{Hash}(\mathrm{ClientHello}_1)
$$

Bốn byte đầu là header handshake như mọi thông điệp: loại `fe`, rồi độ dài 3 byte. $\mathrm{Hash.length}$ là 1 byte, độ dài đầu ra của hàm băm, nên header là `fe 00 00 30` với SHA-384. Transcript sau HelloRetryRequest là `message_hash`, HelloRetryRequest, ClientHello thứ hai, ServerHello, rồi tiếp như thường. Quy tắc này áp dụng cả khi server giữ trạng thái, như server ở lab mục 5.1. OpenSSL dựng `message_hash` sau mọi HelloRetryRequest, ở server ([statem_srvr.c dòng 2387-2400](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L2387-L2400)) lẫn client ([statem_clnt.c dòng 1739-1746](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1739-L1746)). Hàm [`create_synthetic_message_hash`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L2184-L2236) băm bộ đệm, khởi tạo lại transcript, rồi ghi header và hash vào. Vì vậy OpenSSL không thêm HelloRetryRequest vào transcript lúc đọc xong, mà thêm khi xử lý nó, sau khi đã dựng `message_hash` ([statem_lib.c dòng 1316-1339](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1316-L1339)). [authentication.md](authentication/authentication.md) mục 4.4 cho thấy cả hai Finished chỉ khớp khi tính theo quy tắc này.

## 5. Thứ tự thông điệp

Mỗi bên chạy một state machine: ở mỗi trạng thái, chỉ vài loại thông điệp được phép tới. Hình dưới vẽ lại hai state machine của [RFC 8446 phụ lục A](https://www.rfc-editor.org/rfc/rfc8446#appendix-A), cùng chỗ mỗi bên đổi khóa gửi và khóa nhận. Tên trạng thái là thứ đang chờ: WAIT_SH chờ ServerHello, WAIT_EE chờ EncryptedExtensions, WAIT_CERT_CR chờ Certificate hay CertificateRequest, WAIT_EOED chờ EndOfEarlyData, WAIT_FLIGHT2 chờ flight thứ hai của client. Riêng RECVD_CH là server vừa nhận ClientHello, NEGOTIATED là server đã chọn xong tham số.

<p align="center">
  <img src="images/message_states.svg" alt="Hai state machine. Client: từ START, gửi ClientHello, kèm đổi khóa gửi sang khóa 0-RTT nếu có, sang WAIT_SH; nhận HelloRetryRequest, tối đa một lần, thì quay lại START; nhận ServerHello, khóa nhận thành khóa handshake, sang WAIT_EE; nhận EncryptedExtensions rồi rẽ hai nhánh: dùng PSK thì sang thẳng WAIT_FINISHED, dùng chứng chỉ thì sang WAIT_CERT_CR; từ WAIT_CERT_CR nhận Certificate sang WAIT_CV, hay nhận CertificateRequest sang WAIT_CERT rồi nhận Certificate sang WAIT_CV; nhận CertificateVerify sang WAIT_FINISHED; nhận Finished, gửi EndOfEarlyData nếu có, khóa gửi thành khóa handshake, gửi Certificate và CertificateVerify nếu bị đòi, gửi Finished, khóa gửi và nhận thành khóa ứng dụng, sang CONNECTED. Server: từ START, nhận ClientHello sang RECVD_CH; gửi HelloRetryRequest, tối đa một lần, thì quay lại START; chọn tham số sang NEGOTIATED; gửi ServerHello, khóa gửi thành khóa handshake, gửi EncryptedExtensions, CertificateRequest nếu cần, Certificate và CertificateVerify nếu cần, Finished, khóa gửi thành khóa ứng dụng; rồi rẽ hai nhánh: không có 0-RTT thì khóa nhận thành khóa handshake, bỏ qua record không giải mã được, sang WAIT_FLIGHT2; có 0-RTT thì khóa nhận thành khóa 0-RTT, sang WAIT_EOED, nhận dữ liệu 0-RTT thì ở lại, nhận EndOfEarlyData thì khóa nhận thành khóa handshake và sang WAIT_FLIGHT2; từ WAIT_FLIGHT2, không xác thực client thì sang WAIT_FINISHED, xác thực client thì sang WAIT_CERT; từ WAIT_CERT nhận Certificate rỗng sang WAIT_FINISHED, nhận Certificate sang WAIT_CV, nhận CertificateVerify sang WAIT_FINISHED; nhận Finished, khóa nhận thành khóa ứng dụng, sang CONNECTED.">
</p>

Hình cho thấy năm điều:

- **Mỗi mũi tên nhận là một phép kiểm.** Thông điệp tới mà không có mũi tên nào từ trạng thái hiện tại cho loại đó thì bị trả `unexpected_message` ([RFC 8446 mục 4](https://www.rfc-editor.org/rfc/rfc8446#section-4)).
- **Vòng qua START chỉ đi được một lần.** Mỗi kết nối có tối đa một HelloRetryRequest: client nhận HelloRetryRequest thứ hai phải trả `unexpected_message` ([RFC 8446 mục 4.1.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.4)). Mục 5.3 thử quy tắc này.
- **Khóa đổi ở những mũi tên cố định.** Client đổi khóa nhận sang khóa handshake ngay sau ServerHello. Trong hình, server đổi khóa nhận sau khi gửi Finished: sang khóa handshake, hay sang khóa 0-RTT nếu nó chấp nhận 0-RTT. Server đổi khóa gửi sang khóa ứng dụng ngay sau Finished của nó, trước cả khi nhận Finished của client. Mỗi lần đổi khóa nhận đứng ngay sau thông điệp cuối mà bên đó nhận bằng khóa cũ, tức một trong năm thông điệp ở mục 3.1. Vì vậy năm thông điệp đó phải kết thúc ở cuối record.
- **Server gửi cả flight của nó một lần.** Từ NEGOTIATED tới khi gửi Finished, server không đọc record nào.
- **Server bỏ qua dữ liệu 0-RTT mà nó từ chối.** Trong lúc server gửi flight, record 0-RTT của client đã nằm chờ. Nếu không chấp nhận 0-RTT, server bỏ qua các record nó không giải mã được bằng khóa handshake. OpenSSL làm việc này ở [ssl3_record.c dòng 592-611](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L592-L611), trong giới hạn `max_early_data` của nó.

OpenSSL đổi khóa nhận của server sớm hơn hình. Nó cài khóa nhận 0-RTT ngay khi xử lý extension early_data của ClientHello ([extensions.c dòng 1654-1661](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L1654-L1661)). Khi không có 0-RTT, nó cài khóa nhận handshake ngay sau khi gửi ServerHello ([statem_srvr.c dòng 894-913](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L894-L913)). Hai cách cho cùng kết quả, vì từ NEGOTIATED tới khi gửi Finished server không đọc record nào. Trong dòng byte server nhận, chỗ đổi khóa vẫn đứng ngay sau ClientHello.

### 5.1. Trạng thái trong OpenSSL

OpenSSL cài hai state machine này trong [`ossl_statem_client13_read_transition`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L89-L195) và [`ossl_statem_server13_read_transition`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L57-L145). Khi phiên bản đã là TLS 1.3, hàm bao ngoài (wrapper) [`ossl_statem_client_read_transition`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L206-L219) và [`ossl_statem_server_read_transition`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L156-L164) gọi hai hàm này. Trước khi biết phiên bản, hàm bao ngoài của server chỉ nhận ClientHello ([dòng 170-175](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L170-L175)). Không có bước chuyển nào thì hàm bao ngoài tới nhãn `err` và trả `unexpected_message`: [statem_srvr.c dòng 296-312](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L296-L312) ở server, [statem_clnt.c dòng 382-398](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L382-L398) ở client. Vì vậy log của ca 10 và 14 ở mục 3.3, ca 19 và 20 ở mục 5.2 ghi tên hàm `ossl_statem_server_read_transition`. Ca lỗi phía client nằm ở [server-hello.md](server-hello/server-hello.md) mục 2.3: ServerHello đổi `msg_type` thành 8 bị trả `unexpected_message`.

OpenSSL chạy handshake bằng một vòng lặp luân phiên hai nửa ([statem.c dòng 440-467](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c#L440-L467)). [`write_state_machine`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c#L764) gửi thông điệp tới khi bên này không còn gì để gửi. Rồi [`read_state_machine`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c#L546), phần ghép thông điệp ở mục 3.1, đọc thông điệp tới cho tới khi bên này lại có thông điệp cần gửi.

Lab dưới đây đọc trạng thái trực tiếp. Với `-state`, s_client và s_server in trạng thái của state machine mỗi khi nó sắp rời trạng thái đó ([`apps_ssl_info_callback`](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/lib/s_cb.c#L454-L484)). `read_state_machine` gọi callback ngay sau khi đọc xong header của thông điệp tới, trước khi chuyển trạng thái ([statem.c dòng 595-607](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c#L595-L607)). `write_state_machine` gọi nó trước mỗi lần chọn thông điệp tiếp theo ([dòng 795-803](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c#L795-L803)). Client chạy thêm `-msg`, nên mỗi thông điệp nằm giữa hai dòng trạng thái. Server không gửi session ticket (`-num_tickets 0`), để output dừng ở cuối handshake. Lần chạy thứ hai, server chỉ nhận nhóm P-256, nên nó trả HelloRetryRequest cho ClientHello đầu, vốn chỉ có khóa x25519.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. Both sides run with
# -state: OpenSSL prints the state of its handshake state machine each time
# the machine is about to leave it, as SSL_connect:<state> on the client and
# SSL_accept:<state> on the server. The client also runs with -msg, and the
# awk script keeps the state lines with the handshake messages sent (>>>) and
# received (<<<) between them. The server sends no session ticket
# (-num_tickets 0), so the output stops at the end of the handshake. The
# second run uses a server that only accepts the group P-256, so it answers
# the first ClientHello, which has a key share for x25519 only, with a
# HelloRetryRequest. Needs no root:
#   unshare --user --map-root-user --net --mount bash states.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
states() {                                    # states [S_SERVER_OPTIONS]: one connection, the states of both sides
    tls_server -state -num_tickets 0 "$@"
    (printf 'GET /index.html HTTP/1.0\r\n\r\n'; sleep 0.3) |
        ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
            -CAfile /run/tls/root.pem -state -msg 2>&1 | LC_ALL=C awk '
        /^SSL_connect:/ { print }
        /^(>>>|<<<) .*Handshake/ { print "      " $1 " " $NF }
        /^(>>>|<<<) .*ChangeCipherSpec/ { print "      " $1 " ChangeCipherSpec" }'
    tls_stop
    grep '^SSL_accept:' /run/tls/server.log
}
echo "== a full handshake"
states
echo "== a handshake with a HelloRetryRequest"
states -groups P-256
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash states.sh
# -> == a full handshake
# -> SSL_connect:before SSL initialization
# ->       >>> ClientHello
# -> SSL_connect:SSLv3/TLS write client hello
# -> SSL_connect:SSLv3/TLS write client hello
# ->       <<< ServerHello
# -> SSL_connect:SSLv3/TLS read server hello
# ->       <<< EncryptedExtensions
# -> SSL_connect:TLSv1.3 read encrypted extensions
# ->       <<< Certificate
# -> SSL_connect:SSLv3/TLS read server certificate
# ->       <<< CertificateVerify
# -> SSL_connect:TLSv1.3 read server certificate verify
# ->       <<< Finished
# -> SSL_connect:SSLv3/TLS read finished
# ->       >>> ChangeCipherSpec
# -> SSL_connect:SSLv3/TLS write change cipher spec
# ->       >>> Finished
# -> SSL_connect:SSLv3/TLS write finished
# -> SSL_accept:before SSL initialization
# -> SSL_accept:before SSL initialization
# -> SSL_accept:SSLv3/TLS read client hello
# -> SSL_accept:SSLv3/TLS write server hello
# -> SSL_accept:SSLv3/TLS write change cipher spec
# -> SSL_accept:TLSv1.3 write encrypted extensions
# -> SSL_accept:SSLv3/TLS write certificate
# -> SSL_accept:TLSv1.3 write server certificate verify
# -> SSL_accept:SSLv3/TLS write finished
# -> SSL_accept:TLSv1.3 early data
# -> SSL_accept:TLSv1.3 early data
# -> SSL_accept:SSLv3/TLS read finished
# -> == a handshake with a HelloRetryRequest
# -> SSL_connect:before SSL initialization
# ->       >>> ClientHello
# -> SSL_connect:SSLv3/TLS write client hello
# -> SSL_connect:SSLv3/TLS write client hello
# ->       <<< ServerHello
# -> SSL_connect:SSLv3/TLS read server hello
# ->       >>> ChangeCipherSpec
# -> SSL_connect:SSLv3/TLS write change cipher spec
# ->       >>> ClientHello
# -> SSL_connect:SSLv3/TLS write client hello
# -> SSL_connect:SSLv3/TLS write client hello
# ->       <<< ServerHello
# -> SSL_connect:SSLv3/TLS read server hello
# ->       <<< EncryptedExtensions
# -> SSL_connect:TLSv1.3 read encrypted extensions
# ->       <<< Certificate
# -> SSL_connect:SSLv3/TLS read server certificate
# ->       <<< CertificateVerify
# -> SSL_connect:TLSv1.3 read server certificate verify
# ->       <<< Finished
# -> SSL_connect:SSLv3/TLS read finished
# ->       >>> Finished
# -> SSL_connect:SSLv3/TLS write finished
# -> SSL_accept:before SSL initialization
# -> SSL_accept:before SSL initialization
# -> SSL_accept:SSLv3/TLS read client hello
# -> SSL_accept:SSLv3/TLS write server hello
# -> SSL_accept:SSLv3/TLS write change cipher spec
# -> SSL_accept:TLSv1.3 early data
# -> SSL_accept:TLSv1.3 early data
# -> SSL_accept:SSLv3/TLS read client hello
# -> SSL_accept:SSLv3/TLS write server hello
# -> SSL_accept:TLSv1.3 write encrypted extensions
# -> SSL_accept:SSLv3/TLS write certificate
# -> SSL_accept:TLSv1.3 write server certificate verify
# -> SSL_accept:SSLv3/TLS write finished
# -> SSL_accept:TLSv1.3 early data
# -> SSL_accept:TLSv1.3 early data
# -> SSL_accept:SSLv3/TLS read finished
```

</details>

Mỗi lần chạy, lab in các dòng `SSL_connect` của client trước, rồi các dòng `SSL_accept` của server. Hai nhóm dòng này diễn ra song song trong thời gian thật. Tên trạng thái của OpenSSL là thông điệp vừa xử lý, còn tên trạng thái của RFC là thông điệp đang chờ. Bảng dưới đặt hai tên cạnh nhau cho lần chạy đầu:

<div align="center">

| Bên | Dòng trong output | Trạng thái RFC lúc đó |
|:---|:---|:---|
| client | `before SSL initialization` | START |
| client | `write client hello` | WAIT_SH |
| client | `read server hello` | WAIT_EE |
| client | `TLSv1.3 read encrypted extensions` | WAIT_CERT_CR, hay WAIT_FINISHED khi dùng PSK |
| client | `read server certificate` | WAIT_CV |
| client | `TLSv1.3 read server certificate verify` | WAIT_FINISHED |
| client | `read finished`, `write change cipher spec`, `write finished` | Các bước gửi từ WAIT_FINISHED tới CONNECTED |
| server | `before SSL initialization` | START |
| server | `read client hello` | RECVD_CH rồi NEGOTIATED |
| server | `write server hello` tới `write finished` | Các bước gửi từ NEGOTIATED tới WAIT_FLIGHT2 |
| server | `TLSv1.3 early data` | WAIT_FLIGHT2 khi không có 0-RTT, WAIT_EOED khi có |
| server | `read finished` | Đã nhận Finished, sang CONNECTED |

</div>

- **Dòng in hai lần khi OpenSSL chuyển từ `write_state_machine` sang `read_state_machine`.** Client in `write client hello` một lần ở `write_state_machine`, khi không còn gì để gửi ([statem_clnt.c dòng 540-544](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L540-L544)). Nó in lần nữa ở `read_state_machine`, khi header của ServerHello tới. Server luôn chạy `write_state_machine` trước ([statem.c dòng 436-437](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c#L436-L437)), nhưng ở START nó chưa có gì để gửi ([statem_srvr.c dòng 576-578](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L576-L578)). Vì vậy `before SSL initialization` của server cũng in hai lần.
- **`TLSv1.3 early data` in cả khi không có 0-RTT.** Sau khi gửi Finished, server luôn vào trạng thái `TLS_ST_EARLY_DATA` ([statem_srvr.c dòng 491-496](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L491-L496)). Ở trạng thái đó, nó chờ EndOfEarlyData nếu đã chấp nhận 0-RTT, nếu không thì chờ Certificate hay Finished của client ([dòng 70-99](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L70-L99)). Một trạng thái của OpenSSL vì vậy gánh cả WAIT_EOED lẫn WAIT_FLIGHT2 của RFC.
- **Change Cipher Spec chỉ có trạng thái ghi.** Server ghi Change Cipher Spec ngay sau ServerHello, client ghi nó ngay trước Finished của mình. Change Cipher Spec mà mỗi bên nhận bị bỏ ở tầng record (mục 5.2), nên không có dòng `read change cipher spec`.
- **Sau HelloRetryRequest, OpenSSL không quay về trạng thái đầu, dù RFC đưa cả hai bên về START.** Không bên nào in lại `before SSL initialization`. Ở lần chạy thứ hai, client nhận HelloRetryRequest, in `read server hello`, gửi Change Cipher Spec, rồi lại in `write client hello` hai lần. Server gửi HelloRetryRequest và Change Cipher Spec, rồi vào `TLSv1.3 early data`, nơi nó chỉ chấp nhận ClientHello thứ hai ([statem_srvr.c dòng 447-462](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L447-L462), [dòng 70-76](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L70-L76)).
- **Với một HelloRetryRequest, mỗi bên gửi Change Cipher Spec đúng một lần.** Server chỉ gửi nó sau HelloRetryRequest, không gửi lại sau ServerHello thứ hai. Client gửi nó ngay sau mỗi HelloRetryRequest, và chỉ gửi trước Finished khi không có HelloRetryRequest nào ([statem_clnt.c dòng 439-449](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L439-L449), [dòng 546-557](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L546-L557)).

### 5.2. Kiểm record theo trạng thái

Kiểm thứ tự còn có ở tầng record: ở mỗi thời điểm, bên nhận chỉ chấp nhận vài loại record. Lab dưới đây gửi thông điệp server chưa chờ, record có loại server không chấp nhận lúc đó, và record có phiên bản khác trong header. Các record đó tới trước ClientHello, trong ClientHello, hay sau ClientHello, khi server đã đọc bằng khóa handshake. Ba ca cuối chen một record giữa hai mảnh của ClientHello thứ hai, sau khi server đã chọn TLS 1.3 và gửi HelloRetryRequest. Hai ClientHello của ba ca này lấy từ `hrr_hellos` của `wire.sh` ở mục 3.2, và số ca tiếp theo số ca ở mục đó.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# order.sh: the network of office.sh with the TLS of tlsnet.sh and the
# helpers of wire.sh. The laptop sends messages the server does not expect
# yet, records of types the server does not accept at that point, and
# records with other versions in their header: before the ClientHello, in its
# second record, and after it, once the server reads with the handshake key.
# The last cases put a record between two fragments of the second
# ClientHello, after the server chose TLS 1.3 and sent a HelloRetryRequest.
# Unless a case names another version, records sent after the ClientHello
# carry 03 03. Needs no root:
#   unshare --user --map-root-user --net --mount bash order.sh
. ./office.sh
. ./tlsnet.sh
. ./wire.sh
echo "== messages out of order"
send "19. Finished as the first message" "$(record 16 1400000400000000)"
send "20. change_cipher_spec before the hello" "$(record 14 01)$(record 16 $hello)"
echo "== record types"
send "21. hello in a record of type 0x30" "$(record 30 $hello)"
send "22. hello, then a record of type 0x30" "$(record 16 $hello)$(record 30 00 0303)"
send "23. hello, then a plaintext Finished" "$(record 16 $hello)$(record 16 1400000400000000 0303)"
echo "== record versions"
send "24. hello in two records, the second 03 ff" "$(record 16 ${hello:0:200})$(record 16 ${hello:200} 03ff)"
send "25. hello in two records, the second 02 00" "$(record 16 ${hello:0:200})$(record 16 ${hello:200} 0200)"
send "26. hello, then change_cipher_spec 03 01" "$(record 16 $hello)$(record 14 01)"
hello12=$(client_hello -tls1_2)
send "27. TLS 1.2 hello, then an empty record 03 01" "$(record 16 $hello12)$(record 16 '')"
echo "== change_cipher_spec after the hello"
send "28. change_cipher_spec 01" "$(record 16 $hello)$(record 14 01 0303)"
send "29. change_cipher_spec 02" "$(record 16 $hello)$(record 14 02 0303)"
ccs=""
for ((i = 0; i < 32; i++)); do ccs+=$(record 14 01 0303); done
send "30. 32 change_cipher_spec 01" "$(record 16 $hello)$ccs"
send "31. 33 change_cipher_spec 01" "$(record 16 $hello)$ccs$(record 14 01 0303)"
echo "== a record between two fragments of hello 2, after a HelloRetryRequest"
{ read -r hello1; read -r hello2; } < <(hrr_hellos)
echo "ClientHellos to a server that asks for P-256: $(( ${#hello1} / 2 )) and $(( ${#hello2} / 2 )) bytes"
split2() {                                    # split2 HEX: hello 1, then hello 2 in two records, HEX between them
    record 16 $hello1; record 16 ${hello2:0:200} 0303; printf '%s' "$1"; record 16 ${hello2:200} 0303
}
last_sent() {                                 # last_sent: the last handshake message in the log of the server
    LC_ALL=C awk '/^>>> .*Handshake/ { m = $NF } END { print "      last sent       " m }' /run/tls/server.log
}
send "32. change_cipher_spec 01 between" "$(split2 "$(record 14 01 0303)")" -groups P-256
last_sent
send "33. warning user_canceled between" "$(split2 "$(record 15 015a 0303)")" -groups P-256
last_sent
send "34. application_data between" "$(split2 "$(record 17 00 0303)")" -groups P-256
last_sent
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash order.sh
# -> ClientHello from s_client: 312 bytes with the header, 01000134 ...
# -> == messages out of order
# -> 19. Finished as the first message              reply 1503030002020a (alert record)
# ->       server sends    fatal unexpected_message
# ->       server error    ossl_statem_server_read_transition: unexpected message
# -> 20. change_cipher_spec before the hello        reply 1503030002020a (alert record)
# ->       server sends    fatal unexpected_message
# ->       server error    ossl_statem_server_read_transition: unexpected message
# -> == record types
# -> 21. hello in a record of type 0x30             reply 1503010002020a (alert record)
# ->       server sends    fatal unexpected_message
# ->       server error    ssl3_read_bytes: unexpected message
# -> 22. hello, then a record of type 0x30          reply 160303007a0200 (handshake record, message type 02)
# ->       server sends    fatal unexpected_message
# ->       server error    ssl3_get_record: bad record type
# -> 23. hello, then a plaintext Finished           reply 160303007a0200 (handshake record, message type 02)
# ->       server sends    fatal unexpected_message
# ->       server error    ssl3_get_record: bad record type
# -> == record versions
# -> 24. hello in two records, the second 03 ff     reply 160303007a0200 (handshake record, message type 02)
# ->       server sends    fatal decode_error
# ->       server error    ssl3_read_n: unexpected eof while reading
# -> 25. hello in two records, the second 02 00     reply 15030300020246 (alert record)
# ->       server sends    fatal protocol_version
# ->       server error    ssl3_get_record: wrong version number
# -> 26. hello, then change_cipher_spec 03 01       reply 160303007a0200 (handshake record, message type 02)
# ->       server sends    fatal decode_error
# ->       server error    ssl3_get_record: wrong version number
# -> 27. TLS 1.2 hello, then an empty record 03 01  reply 16030300410200 (handshake record, message type 02)
# ->       server sends    fatal protocol_version
# ->       server error    ssl3_get_record: wrong version number
# -> == change_cipher_spec after the hello
# -> 28. change_cipher_spec 01                      reply 160303007a0200 (handshake record, message type 02)
# ->       server sends    fatal decode_error
# ->       server error    ssl3_read_n: unexpected eof while reading
# -> 29. change_cipher_spec 02                      reply 160303007a0200 (handshake record, message type 02)
# ->       server sends    fatal illegal_parameter
# ->       server error    ssl3_get_record: invalid ccs message
# -> 30. 32 change_cipher_spec 01                   reply 160303007a0200 (handshake record, message type 02)
# ->       server sends    fatal decode_error
# ->       server error    ssl3_read_n: unexpected eof while reading
# -> 31. 33 change_cipher_spec 01                   reply 160303007a0200 (handshake record, message type 02)
# ->       server sends    fatal unexpected_message
# ->       server error    ssl3_get_record: unexpected ccs message
# -> == a record between two fragments of hello 2, after a HelloRetryRequest
# -> ClientHellos to a server that asks for P-256: 312 and 345 bytes
# -> 32. change_cipher_spec 01 between              reply 16030300580200 (handshake record, message type 02)
# ->       server sends    fatal decode_error
# ->       server error    ssl3_read_n: unexpected eof while reading
# ->       last sent       Finished
# -> 33. warning user_canceled between              reply 16030300580200 (handshake record, message type 02)
# ->       server receives warning user_canceled
# ->       server sends    fatal decode_error
# ->       server error    ssl3_read_n: unexpected eof while reading
# ->       last sent       Finished
# -> 34. application_data between                   reply 16030300580200 (handshake record, message type 02)
# ->       server sends    fatal unexpected_message
# ->       server error    ssl3_read_bytes: unexpected record
# ->       last sent       ServerHello
```

</details>

<div align="center">

| Ca | Server đang | Kết quả | Chỗ kiểm trong OpenSSL |
|:---|:---|:---|:---|
| 19. Finished đầu tiên | chờ ClientHello | `unexpected_message` (10) | [statem_srvr.c dòng 170-175, 296-312](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L170-L312) |
| 20. Change Cipher Spec trước ClientHello | chờ ClientHello | `unexpected_message` (10) | như trên |
| 21. ClientHello trong record loại `0x30` | chờ ClientHello | `unexpected_message` (10), alert mang `03 01` | [rec_layer_s3.c dòng 1512-1523](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1512-L1523) |
| 22. Record loại `0x30` sau ClientHello | đọc bằng khóa handshake | `unexpected_message` (10), `bad record type` | [ssl3_record.c dòng 364-374](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L364-L374) |
| 23. Finished bản rõ sau ClientHello | đọc bằng khóa handshake | như trên | như trên |
| 24. Mảnh thứ hai của ClientHello mang `03 ff` | đọc ClientHello đầu | ServerHello | [ssl3_record.c dòng 336-362](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L336-L362) |
| 25. Mảnh thứ hai của ClientHello mang `02 00` | đọc ClientHello đầu | `protocol_version` (70), `wrong version number` | như trên |
| 26. Change Cipher Spec mang `03 01` sau ClientHello | đọc bằng khóa handshake | `decode_error` (50), `wrong version number` | [ssl3_record.c dòng 375-379](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L375-L379) |
| 27. Record rỗng mang `03 01` sau ClientHello TLS 1.2 | đã chọn TLS 1.2 | `protocol_version` (70), `wrong version number` | [ssl3_record.c dòng 308-334](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L308-L334) |
| 28. Change Cipher Spec `01` | đọc bằng khóa handshake | bị bỏ qua | [ssl3_record.c dòng 491-518](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L491-L518) |
| 29. Change Cipher Spec `02` | đọc bằng khóa handshake | `illegal_parameter` (47), `invalid ccs message` | [ssl3_record.c dòng 498-502](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L498-L502) |
| 30, 31. 32 và 33 Change Cipher Spec `01` | đọc bằng khóa handshake | 32 bị bỏ qua, cái thứ 33 là `unexpected_message` (10) | [ssl3_record.c dòng 507-514](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L507-L514) |
| 32. Change Cipher Spec `01` giữa hai mảnh của ClientHello thứ hai | đã chọn TLS 1.3, chưa có khóa nhận | bị bỏ qua, server gửi tới Finished | [ssl3_record.c dòng 491-518](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L491-L518) |
| 33. Alert warning `user_canceled` giữa hai mảnh | như trên | bị bỏ qua, server gửi tới Finished | [rec_layer_s3.c dòng 1575-1576](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1575-L1576) |
| 34. Record application_data giữa hai mảnh | như trên | `unexpected_message` (10), `unexpected record` | [rec_layer_s3.c dòng 1731-1741](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1731-L1741) |

</div>

Câu trả lời của ca 32 tới 34 mở đầu bằng HelloRetryRequest, trong record 88 byte (`16 03 03 00 58`). Ở ca 32 và 33, dòng `last sent` cho thấy server đã gửi tới Finished, và alert `decode_error` là alert khi socat đóng kết nối, như ca 1. Ở ca 34, server dừng ngay sau HelloRetryRequest, mà `-msg` ghi là `ServerHello` vì nó mang loại 2. Bảng dưới gom các ca có một record chen giữa hai mảnh của ClientHello. Kết quả tùy loại record chen vào, và tùy server đã chọn phiên bản chưa:

<div align="center">

| Record chen giữa hai mảnh | Khi chưa chọn phiên bản | Khi đã chọn TLS 1.3 |
|:---|:---|:---|
| Change Cipher Spec `01` | `unexpected_message` (ca 3 và 4) | bị bỏ qua (ca 32) |
| Alert warning `user_canceled` | `unexpected_message`, cùng nhánh với ca 39 | xử lý như alert, handshake chạy tiếp (ca 33) |
| application_data | `unexpected_message`, cùng nhánh với ca 21 | `unexpected_message` (ca 34) |

</div>

Khi chưa chọn phiên bản, record khác loại handshake mà server đọc giữa ClientHello rơi vào nhánh xử lý record lạ ở [rec_layer_s3.c dòng 1512-1523](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1512-L1523), trừ Change Cipher Spec tới khi server đang đọc header (mục 3.2). Khi đã chọn TLS 1.3, Change Cipher Spec `01` bị bỏ ở tầng record như mọi lúc khác, đúng như [RFC 8446 mục 5](https://www.rfc-editor.org/rfc/rfc8446#section-5) bắt. `user_canceled` được bỏ qua như ở ca 42, còn application_data là loại record server không chờ trong handshake.

- **Trước khi chọn phiên bản, server chỉ chấp nhận ClientHello.** Ở ca 19, Finished đi qua tầng record nhưng START không có bước chuyển cho nó. Ở ca 20, Change Cipher Spec tới trước byte header đầu tiên, nên `tls_get_message_header` trả nó lên state machine như một thông điệp ([statem_lib.c dòng 1179-1204](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1179-L1204)), và START cũng không có bước chuyển cho nó. Ở ca 21, `ssl3_read_bytes` chặn ngay record loại lạ.
- **Ở ca 3, 21 và 39, alert mang phiên bản của record gây lỗi.** [rec_layer_s3.c dòng 1520](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1520) chép phiên bản của record bị chặn vào kết nối, rồi mới gửi alert. Laptop gửi `03 01`, nên ba alert này mang `03 01`. Các alert khác mà output in ra mang `03 03`. Trước khi chọn phiên bản, OpenSSL khởi tạo phiên bản của kết nối bằng phiên bản cao nhất nó hỗ trợ, tức TLS 1.3 ([t1_lib.c dòng 131-132](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L131-L132)). Record TLS 1.3 được ghi với `03 03` ([rec_layer_s3.c dòng 851-852](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L851-L852)).
- **Sau ServerHello, server chỉ chấp nhận record mã hóa, trừ hai ngoại lệ.** Server đổi khóa nhận ngay khi gửi ServerHello (mục 5). Từ đó, record có loại khác 23 bị chặn trước khi giải mã, trừ Change Cipher Spec trong handshake đầu và alert bản rõ (mục 7.1). Ca 22 và 23 vì vậy bị trả `bad record type` ([ssl3_record.c dòng 364-374](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L364-L374)). Cùng phép kiểm này chặn loại record lạ sau handshake, như [RFC 8446 mục 5](https://www.rfc-editor.org/rfc/rfc8446#section-5) đòi `unexpected_message`. Với TLS 1.2 trở xuống, loại record lạ tới nhánh `default` của `ssl3_read_bytes` và cũng bị trả `unexpected_message`, với lý do `unexpected record` ([rec_layer_s3.c dòng 1731-1741](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1731-L1741)).
- **OpenSSL kiểm phiên bản trong header record, dù RFC bắt bỏ qua.** [RFC 8446 mục 5.1](https://www.rfc-editor.org/rfc/rfc8446#section-5.1) bắt bên gửi ghi `03 03` vào mọi record trừ ClientHello đầu, và bắt bên nhận bỏ qua trường này. OpenSSL 3.0.2 thì kiểm nó, và cách kiểm tùy trạng thái của kết nối. Byte cao phải là `03` ở mọi record ([ssl3_record.c dòng 336-362](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L336-L362)). Suốt ClientHello đầu, kể cả khi nó trải qua nhiều record, OpenSSL chỉ kiểm byte này. Ca 24 mang `03 ff` ở mảnh thứ hai vẫn nhận ServerHello, còn ca 25 mang `02 00` nhận `protocol_version`. Riêng record đầu tiên có byte cao sai thì server đóng kết nối mà không gửi alert, như ca `record_version_0401` (`04 01`) ở [client-hello.md](client-hello/client-hello.md) mục 5. Với phiên bản dưới `03 00`, như `02 00` ở ca 25, chính [RFC 8446 phụ lục D.5](https://www.rfc-editor.org/rfc/rfc8446#appendix-D.5) khuyên bên nhận không chấp nhận record (SHOULD NOT), nên phần lệch RFC là ca 26, 27 và `record_version_0401`. Đã chọn TLS 1.2, mọi record phải mang đúng phiên bản đã chọn, nên ca 27 nhận `protocol_version` ([dòng 308-334](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L308-L334)). Đã chọn TLS 1.3 và có khóa nhận, mọi record phải mang đúng `03 03`, kể cả record bản rõ như Change Cipher Spec, nên ca 26 nhận `decode_error` ([dòng 375-379](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L375-L379)).
- **Phiên bản trong record mã hóa còn được AEAD bảo vệ.** Header record là dữ liệu bổ sung (additional data) của AEAD ([RFC 8446 mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2)). Kẻ ở giữa sửa trường này thì tag sai. Bên gửi tự ghi giá trị khác thì tag vẫn đúng, vì bên nhận dùng chính header nhận được làm dữ liệu bổ sung. Khi đó chỉ phép kiểm phiên bản riêng của OpenSSL từ chối record.
- **OpenSSL lệch RFC ở Change Cipher Spec có giá trị khác `01`.** Theo [RFC 8446 mục 5](https://www.rfc-editor.org/rfc/rfc8446#section-5), bên nhận bỏ qua record Change Cipher Spec chứa đúng byte `01`. Record đó phải tới sau ClientHello đầu và trước Finished của bên kia. Giá trị khác, hay record Change Cipher Spec đã mã hóa, phải bị trả `unexpected_message`. Change Cipher Spec tới trước ClientHello được coi như loại record lạ. OpenSSL 3.0.2 bỏ qua record `01`, nên ca 28 chỉ hỏng khi socat đóng kết nối. Nhưng ca 29 nhận `illegal_parameter`, không phải `unexpected_message`.
- **Change Cipher Spec tính vào bộ đếm record rỗng.** OpenSSL đổi mỗi Change Cipher Spec `01` của TLS 1.3 thành một record rỗng đã đọc ([ssl3_record.c dòng 491-518](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L491-L518)), và tăng cùng bộ đếm ở mục 3.2. Ca 30 với 32 record qua được. Ca 31 với 33 record bị trả `unexpected_message`, lý do `unexpected ccs message`. RFC 8446 mục 5 bắt bỏ qua mọi record `01` như vậy, dù tới bao nhiêu lần, nên ca 31 cũng lệch RFC.

### 5.3. HelloRetryRequest thứ hai

[RFC 8446 mục 4.1.4](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.4) cho mỗi kết nối tối đa một HelloRetryRequest. HelloRetryRequest thứ hai là HelloRetryRequest trả lời ClientHello thứ hai, tức ClientHello mà client gửi sau HelloRetryRequest đầu. Client nhận nó phải hủy handshake với `unexpected_message`. Lab dưới đây thử quy tắc này với client OpenSSL 3.0.2. `two_hrr` là một server giả: nó trả ClientHello đầu bằng HelloRetryRequest đòi nhóm P-256 (tên trong RFC là secp256r1, mã `00 17`), rồi trả ClientHello thứ hai bằng HelloRetryRequest đòi nhóm x448 (mã `00 1e`). Với mỗi ClientHello, nó in nhóm và độ dài khóa của key_share.

<details>
<summary>Code</summary>

```cpp
// two_hrr.cpp: a fake TLS 1.3 server on port 443 that breaks the rule of
// RFC 8446 section 4.1.4 that a connection has at most one HelloRetryRequest.
// It answers the first ClientHello with a HelloRetryRequest for secp256r1
// and the second ClientHello with another one for x448. It prints every
// record the client sends, and the group and key length of the key_share in
// each ClientHello, until a third ClientHello arrives or the client closes
// the connection.
//   g++ -std=c++17 -O2 -Wall -Wextra two_hrr.cpp -o two_hrr
//   ./two_hrr
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdio>
#include <vector>

using bytes = std::vector<unsigned char>;

static bool read_all(int fd, unsigned char* p, size_t n) {
    while (n > 0) {
        ssize_t r = read(fd, p, n);
        if (r <= 0) return false;
        p += r;
        n -= r;
    }
    return true;
}

static void put_length(bytes& out, size_t at, size_t n, int width) {   // big-endian length at out[at]
    for (int i = 0; i < width; i++) out[at + i] = (n >> (8 * (width - 1 - i))) & 0xff;
}

static void print_key_share(const bytes& hello) {   // the first entry of the key_share extension (51)
    size_t p = 38;                                      // after the header, legacy_version and random
    p += 1 + hello[p];                                  // legacy_session_id
    p += 2 + (hello[p] << 8 | hello[p + 1]);            // cipher_suites
    p += 1 + hello[p];                                  // legacy_compression_methods
    size_t end = p + 2 + (hello[p] << 8 | hello[p + 1]);
    for (p += 2; p + 4 <= end; p += 4 + (hello[p + 2] << 8 | hello[p + 3])) {
        if ((hello[p] << 8 | hello[p + 1]) != 51) continue;
        // extension header (4), length of the list (2), then group (2), key length (2), key
        printf("              key_share group %02x%02x, key %d bytes\n", hello[p + 6], hello[p + 7],
               hello[p + 8] << 8 | hello[p + 9]);
    }
}

static bytes hello_retry_request(const bytes& session_id, int group) {
    static const unsigned char hrr_random[32] = {       // SHA-256 of "HelloRetryRequest"
        0xcf, 0x21, 0xad, 0x74, 0xe5, 0x9a, 0x61, 0x11, 0xbe, 0x1d, 0x8c, 0x02, 0x1e, 0x65, 0xb8, 0x91,
        0xc2, 0xa2, 0x11, 0x16, 0x7a, 0xbb, 0x8c, 0x5e, 0x07, 0x9e, 0x09, 0xe2, 0xc8, 0xa8, 0x33, 0x9c};
    bytes r = {0x16, 0x03, 0x03, 0, 0, 0x02, 0, 0, 0, 0x03, 0x03};   // record, message header, version
    r.insert(r.end(), hrr_random, hrr_random + 32);
    r.push_back(session_id.size());
    r.insert(r.end(), session_id.begin(), session_id.end());
    bytes rest = {0x13, 0x02, 0x00,                     // TLS_AES_256_GCM_SHA384, no compression
                  0x00, 0x0c,                           // 12 bytes of extensions
                  0x00, 0x2b, 0x00, 0x02, 0x03, 0x04,   // supported_versions: TLS 1.3
                  0x00, 0x33, 0x00, 0x02,               // key_share: the group to use
                  static_cast<unsigned char>(group >> 8), static_cast<unsigned char>(group & 0xff)};
    r.insert(r.end(), rest.begin(), rest.end());
    put_length(r, 3, r.size() - 5, 2);
    put_length(r, 6, r.size() - 9, 3);
    return r;
}

int main() {
    int listener = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(443);
    bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    listen(listener, 1);
    int c = accept(listener, nullptr, nullptr);
    const int groups[2] = {0x0017, 0x001e};             // secp256r1, then x448
    int hellos = 0;
    for (;;) {
        unsigned char head[5];
        bytes body;
        if (read_all(c, head, 5)) {
            body.resize(head[3] << 8 | head[4]);
            if (!read_all(c, body.data(), body.size())) body.clear();
        }
        if (body.empty()) {
            printf("client closed the connection\n");
            break;
        }
        if (head[0] == 0x16 && body[0] == 0x01) {
            hellos++;
            printf("client sends  ClientHello %d, %zu bytes with the header, record version %02x %02x\n",
                   hellos, body.size(), head[1], head[2]);
            print_key_share(body);
            if (hellos == 3) break;
            bytes session_id(body.begin() + 39, body.begin() + 39 + body[38]);   // after header, version, random
            bytes hrr = hello_retry_request(session_id, groups[hellos - 1]);
            send(c, hrr.data(), hrr.size(), 0);
            printf("server sends  HelloRetryRequest %d, %zu bytes with the header, group %04x\n", hellos,
                   hrr.size() - 5, groups[hellos - 1]);
        } else if (head[0] == 0x14) {
            printf("client sends  change_cipher_spec %02x\n", body[0]);
        } else if (head[0] == 0x15 && body.size() == 2) {
            printf("client sends  alert %02x %02x\n", body[0], body[1]);
        } else {
            printf("client sends  record type %02x, %zu bytes\n", head[0], body.size());
        }
        fflush(stdout);
    }
    close(c);
    close(listener);
}
```

```bash
#!/bin/bash
# hrr2.sh: the network of office.sh with the TLS of tlsnet.sh. The web
# server runs two_hrr, a fake server that sends two HelloRetryRequests; the
# laptop connects with openssl s_client -msg. The lab prints what the fake
# server saw and sent, then the handshake messages, change_cipher_spec
# records and alerts that s_client logged. Needs no root:
#   unshare --user --map-root-user --net --mount bash hrr2.sh
. ./office.sh
. ./tlsnet.sh
ip netns exec web ./two_hrr > /run/tls/fake.log 2>&1 &
fake=$!
until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
    -CAfile /run/tls/root.pem -msg < /dev/null > /run/tls/client.log 2>&1 || true
wait $fake || true
echo "== fake server"
cat /run/tls/fake.log
echo "== s_client"
LC_ALL=C awk '/^(>>>|<<<) .*Handshake/ { print $1 " " $NF }
    /^(>>>|<<<) .*ChangeCipherSpec/ { print $1 " ChangeCipherSpec" }
    /^(>>>|<<<) .*Alert/ { a = $0; sub(/.*\], /, "", a); print $1 " Alert " a }
    /:error:/ { split($0, f, ":"); print "error " f[5] ": " f[6] }' /run/tls/client.log
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra two_hrr.cpp -o two_hrr
unshare --user --map-root-user --net --mount bash hrr2.sh
# -> == fake server
# -> client sends  ClientHello 1, 312 bytes with the header, record version 03 01
# ->               key_share group 001d, key 32 bytes
# -> server sends  HelloRetryRequest 1, 88 bytes with the header, group 0017
# -> client sends  change_cipher_spec 01
# -> client sends  ClientHello 2, 345 bytes with the header, record version 03 03
# ->               key_share group 0017, key 65 bytes
# -> server sends  HelloRetryRequest 2, 88 bytes with the header, group 001e
# -> client sends  change_cipher_spec 01
# -> client sends  ClientHello 3, 336 bytes with the header, record version 03 03
# ->               key_share group 001e, key 56 bytes
# -> == s_client
# -> >>> ClientHello
# -> <<< ServerHello
# -> >>> ChangeCipherSpec
# -> >>> ClientHello
# -> <<< ServerHello
# -> >>> ChangeCipherSpec
# -> >>> ClientHello
# -> >>> Alert fatal decode_error
# -> error ssl3_read_n: unexpected eof while reading
```

</details>

- **OpenSSL 3.0.2 không kiểm quy tắc này.** Client nhận HelloRetryRequest thứ hai, gửi Change Cipher Spec lần nữa, rồi gửi ClientHello thứ ba. Hàm xử lý ServerHello nhận ra HelloRetryRequest qua random đặc biệt, mà không xem trước đó đã có HelloRetryRequest chưa ([statem_clnt.c dòng 1394-1398](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1394-L1398)). Bản 3.0.15 có thêm bước kiểm đó ([statem_clnt.c dòng 1400-1403 ở tag openssl-3.0.15](https://github.com/openssl/openssl/blob/openssl-3.0.15/ssl/statem/statem_clnt.c#L1400-L1403)).
- **Mỗi ClientHello mang khóa cho nhóm server vừa đòi.** Dòng `key_share` dưới mỗi ClientHello cho thấy nhóm `001d` (x25519) với khóa 32 byte, rồi `0017` (P-256) với 65 byte, rồi `001e` (x448) với 56 byte. Đó là độ dài khóa mà [RFC 8446 mục 4.2.8.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.8.2) quy định, với P-256 ở dạng không nén. ClientHello đầu dài 312 byte, kể cả header handshake. ClientHello thứ hai dài hơn nó 33 byte, ClientHello thứ ba dài hơn nó 24 byte, đúng bằng hiệu độ dài khóa. Từ ClientHello thứ hai, header record mang `03 03`, vì [RFC 8446 mục 5.1](https://www.rfc-editor.org/rfc/rfc8446#section-5.1) chỉ cho `03 01` ở ClientHello đầu.
- **Mỗi HelloRetryRequest dài 88 byte, kể cả header handshake.** Đó là 4 byte header, 2 byte `legacy_version`, 32 byte random đặc biệt, 1 + 32 byte session ID chép lại từ ClientHello, 2 byte cipher suite, 1 byte nén, 2 byte độ dài khối extension, rồi supported_versions và key_share, mỗi cái 6 byte.
- **Hai dòng cuối là alert và lỗi khi kết nối đóng.** Server giả dừng sau ClientHello thứ ba, nên client gặp EOF khi đọc, và gửi `decode_error` như ở ca 1 của mục 3.2.

Client làm đúng RFC thì dừng ngay ở HelloRetryRequest thứ hai. Vòng qua START trong hình vì vậy chỉ đi được một lần.

## 6. Extension

Phiên bản, nhóm khóa, khóa ECDHE, PSK, tên server và giao thức ALPN của TLS 1.3 đều nằm trong extension. Trường cố định của ClientHello chỉ còn random và danh sách cipher suite, cộng ba trường cũ giữ để tương thích ([client-hello.md](client-hello/client-hello.md) mục 3). Mỗi extension có header 4 byte, gồm 2 byte loại và 2 byte độ dài, rồi tới dữ liệu. Ví dụ, client hỏi bằng supported_versions trong ClientHello, kèm danh sách các phiên bản nó chấp nhận ([client-hello.md](client-hello/client-hello.md) mục 4.2). Server đáp bằng supported_versions trong ServerHello, với đúng một phiên bản: mọi ServerHello của TLS 1.3 chứa `00 2b 00 02 03 04` ([RFC 8446 mục 4.2.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.1)), tức loại 43, dài 2 byte, giá trị `03 04` là TLS 1.3. [server-hello.md](server-hello/server-hello.md) mục 2.2 in các byte này từ một capture. Một khối extension mở đầu bằng 2 byte tổng độ dài.

### 6.1. Thông điệp mang từng extension

Extension theo kiểu hỏi và đáp, theo hai chiều ([RFC 8446 mục 4.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2)). Client hỏi trong ClientHello, server đáp trong ServerHello, HelloRetryRequest, EncryptedExtensions hay Certificate. Server hỏi trong CertificateRequest, client đáp trong Certificate. NewSessionTicket mang extension không ai hỏi, và client không đáp. Bảng dưới là bảng của RFC 8446 mục 4.2, đủ 22 extension, với thông điệp được phép chứa từng extension:

<div align="center">

| Extension | Loại | Được phép trong | Chi tiết |
|:---|---:|:---|:---|
| server_name | 0 | ClientHello, EncryptedExtensions | [client-hello.md](client-hello/client-hello.md) mục 4.1 |
| max_fragment_length | 1 | ClientHello, EncryptedExtensions | [RFC 6066 mục 4](https://www.rfc-editor.org/rfc/rfc6066#section-4) |
| status_request | 5 | ClientHello, CertificateRequest, Certificate | [authentication.md](authentication/authentication.md) mục 2.3 |
| supported_groups | 10 | ClientHello, EncryptedExtensions | [client-hello.md](client-hello/client-hello.md) mục 4.3 |
| signature_algorithms | 13 | ClientHello, CertificateRequest | [client-hello.md](client-hello/client-hello.md) mục 4.4 |
| use_srtp | 14 | ClientHello, EncryptedExtensions | [RFC 5764 mục 4.1](https://www.rfc-editor.org/rfc/rfc5764#section-4.1), dùng với DTLS |
| heartbeat | 15 | ClientHello, EncryptedExtensions | [RFC 6520 mục 2](https://www.rfc-editor.org/rfc/rfc6520#section-2) |
| application_layer_protocol_negotiation | 16 | ClientHello, EncryptedExtensions | [client-hello.md](client-hello/client-hello.md) mục 4.5 |
| signed_certificate_timestamp | 18 | ClientHello, CertificateRequest, Certificate | [authentication.md](authentication/authentication.md) mục 2.3 |
| client_certificate_type | 19 | ClientHello, EncryptedExtensions | [RFC 7250 mục 3](https://www.rfc-editor.org/rfc/rfc7250#section-3) |
| server_certificate_type | 20 | ClientHello, EncryptedExtensions | [RFC 7250 mục 3](https://www.rfc-editor.org/rfc/rfc7250#section-3) |
| padding | 21 | ClientHello | [client-hello.md](client-hello/client-hello.md) mục 4.6 |
| pre_shared_key | 41 | ClientHello, ServerHello | [resumption.md](../resumption/resumption.md) mục 3 |
| early_data | 42 | ClientHello, EncryptedExtensions, NewSessionTicket | [resumption.md](../resumption/resumption.md) mục 4 |
| supported_versions | 43 | ClientHello, ServerHello, HelloRetryRequest | [client-hello.md](client-hello/client-hello.md) mục 4.2 |
| cookie | 44 | ClientHello, HelloRetryRequest | [server-hello.md](server-hello/server-hello.md) mục 4 |
| psk_key_exchange_modes | 45 | ClientHello | [resumption.md](../resumption/resumption.md) mục 3 |
| certificate_authorities | 47 | ClientHello, CertificateRequest | [server-hello.md](server-hello/server-hello.md) mục 7 |
| oid_filters | 48 | CertificateRequest | [server-hello.md](server-hello/server-hello.md) mục 7 |
| post_handshake_auth | 49 | ClientHello | [server-hello.md](server-hello/server-hello.md) mục 7 |
| signature_algorithms_cert | 50 | ClientHello, CertificateRequest | [client-hello.md](client-hello/client-hello.md) mục 4.4 |
| key_share | 51 | ClientHello, ServerHello, HelloRetryRequest | [client-hello.md](client-hello/client-hello.md) mục 4.3 |

</div>

Cột thứ ba theo một quy luật. ServerHello chỉ mang ba extension cần để chọn phiên bản và tính khóa: supported_versions, key_share và pre_shared_key. HelloRetryRequest mang hai extension đầu và cookie. Mọi extension khác mà server gửi nằm trong EncryptedExtensions, đã mã hóa, trừ status_request và signed_certificate_timestamp đi theo từng chứng chỉ trong Certificate. CertificateRequest mang những gì server hỏi client.

### 6.2. Quy tắc của khối extension

Năm quy tắc giữ cho kiểu hỏi đáp an toàn. OpenSSL kiểm cả năm trong cùng một vòng lặp của [`tls_collect_extensions`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L547-L640), mỗi lần một extension. Cột cuối là alert mà RFC 8446 đòi. OpenSSL trả đúng alert đó ở bốn quy tắc, còn với quy tắc trùng loại, RFC không nêu alert:

<div align="center">

| Quy tắc | OpenSSL trả | Chỗ kiểm | RFC đòi |
|:---|:---|:---|:---|
| Mỗi extension, gồm 4 byte header và đủ số byte dữ liệu mà header khai, phải nằm gọn trong phần còn lại của khối | `decode_error` (50) | [dòng 579-583](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L579-L583) | `decode_error` ([RFC 8446 mục 6](https://www.rfc-editor.org/rfc/rfc8446#section-6)) |
| Extension chỉ được ở thông điệp mà bảng trên cho phép | `illegal_parameter` (47) | [dòng 584-596](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L584-L596) | `illegal_parameter` ([RFC 8446 mục 4.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2)) |
| Mỗi loại chỉ xuất hiện một lần trong một khối | `illegal_parameter` (47) | cùng chỗ | không nêu alert ([RFC 8446 mục 4.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2)) |
| `pre_shared_key` phải là extension cuối của ClientHello | `illegal_parameter` (47) | [dòng 591-595](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L591-L595) | `illegal_parameter` ([RFC 8446 mục 4.2.11](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.11)) |
| Không đáp extension mà bên kia không hỏi, trừ cookie trong HelloRetryRequest | `unsupported_extension` (110) | [dòng 597-628](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L597-L628) | `unsupported_extension` ([RFC 8446 mục 4.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.2)) |

</div>

Quy tắc thứ sáu thì ngược lại: server phải bỏ qua extension nó không nhận ra ([RFC 8446 mục 4.1.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.2)). Nhờ vậy client thêm được tính năng mới mà server cũ vẫn trả lời bình thường. Client còn có thể chèn các giá trị GREASE vào danh sách cipher suite, nhóm khóa, phiên bản và loại extension ([RFC 8701 mục 3.1](https://www.rfc-editor.org/rfc/rfc8701#section-3.1)). Đó là các giá trị dành riêng dạng `0a 0a`, `1a 1a`, ..., `fa fa` ([RFC 8701 mục 2](https://www.rfc-editor.org/rfc/rfc8701#section-2)). Server làm đúng quy tắc thứ sáu thì không bị ảnh hưởng. Server từ chối giá trị lạ thì hỏng ngay với các client này, nên lỗi lộ ra trước khi có giá trị mới thật ([RFC 8701 mục 1](https://www.rfc-editor.org/rfc/rfc8701#section-1), [client-hello.md](client-hello/client-hello.md) mục 7).

Bảng extension của OpenSSL ([`ext_defs`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L122-L386)) không giống bảng của RFC, nên OpenSSL kiểm khác RFC ở ba chỗ:

- **Với ClientHello, quy tắc thứ hai chỉ từ chối `use_srtp`.** Mọi dòng của `ext_defs` đều cho phép ClientHello. Lần từ chối duy nhất là bước kiểm cờ `SSL_EXT_DTLS_ONLY` của [`validate_context`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L389-L403): trên kết nối TLS, extension mang cờ này bị từ chối ([dòng 398-399](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L398-L399)). `use_srtp` (14) mang cờ đó ([dòng 240-247](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L240-L247)), vì OpenSSL chỉ cài nó cho DTLS, bản TLS chạy trên UDP. ClientHello TLS chứa nó vì vậy bị trả `illegal_parameter` ([client-hello.md](client-hello/client-hello.md) mục 5). Bảng ở RFC 8446 mục 4.2 cho `use_srtp` ở ClientHello, nhưng [RFC 5764 mục 9](https://www.rfc-editor.org/rfc/rfc5764#section-9) chỉ cho dùng nó với DTLS, không với TLS, nên đây không phải chỗ lệch RFC. Quy tắc thứ hai thật sự có tác dụng ở phía client: ServerHello mang cookie (44), extension chỉ được ở HelloRetryRequest, bị trả `illegal_parameter` ([server-hello.md](server-hello/server-hello.md) mục 2.3).
- **Chỉ loại OpenSSL biết mới bị kiểm.** Loại không có trong `ext_defs` được [`verify_extension`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L487-L489) cho qua, không bị kiểm theo quy tắc thứ hai, thứ ba hay thứ năm. Ca 35 của lab dưới gửi hai extension cùng loại `12 34` và vẫn nhận ServerHello. `oid_filters` (48) trong ClientHello cũng được bỏ qua, vì OpenSSL 3.0.2 không biết loại 48 ([client-hello.md](client-hello/client-hello.md) mục 5). Ở phía client, loại lạ trong ServerHello cũng được cho qua, dù RFC 8446 mục 4.2 đòi `unsupported_extension` cho extension không được hỏi ([server-hello.md](server-hello/server-hello.md) mục 2.3).
- **Quy tắc thứ năm miễn thêm ba extension ngoài cookie.** Vòng lặp chỉ áp quy tắc này cho thông điệp đáp: nó bỏ qua bước này khi đọc ClientHello, CertificateRequest và NewSessionTicket ([dòng 612-615](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L612-L615)). Khi gửi thông điệp hỏi, OpenSSL đánh dấu mỗi extension đã gửi bằng cờ `SSL_EXT_FLAG_SENT`. Khi đọc ServerHello, HelloRetryRequest, EncryptedExtensions hay Certificate, nó từ chối extension không có cờ này ([dòng 619](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L619)). Ngoài cookie, nó miễn thêm `renegotiate`, `signed_certificate_timestamp`, và một extension GOST chỉ có ở TLS 1.2 ([dòng 616-623](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L616-L623)). [server-hello.md](server-hello/server-hello.md) mục 2.3 thử quy tắc này: ServerHello mang `pre_shared_key` trong khi client không gửi PSK, và client trả `unsupported_extension`.

Lab dưới đây liệt kê các loại extension trong ClientHello của s_client, rồi thêm extension vào đầu khối extension. Mỗi lần thêm, lab sửa hai trường độ dài: độ dài trong header handshake và độ dài của khối extension. Lab dùng `wire.sh` ở mục 3.2.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# ext.sh: the network of office.sh with the TLS of tlsnet.sh and the helpers
# of wire.sh. The laptop lists the extension types of the ClientHello, then
# adds extensions in front of its extension block and fixes the two lengths:
# the length in the handshake header and the length of the extension block.
# Each added extension is 2 bytes of type and 2 bytes of length; none has
# data, though the one of case 37 claims ffff bytes. Needs no root:
#   unshare --user --map-root-user --net --mount bash ext.sh
. ./office.sh
. ./tlsnet.sh
. ./wire.sh
p=$(( 8 + 4 + 64 ))                           # hex offset after the header, legacy_version and random
p=$(( p + 2 + 2 * 0x${hello:p:2} ))           # legacy_session_id
p=$(( p + 4 + 2 * 0x${hello:p:4} ))           # cipher_suites
p=$(( p + 2 + 2 * 0x${hello:p:2} ))           # legacy_compression_methods; p is now the extension block
types=""
for ((i = p + 4; i < ${#hello}; i += 8 + 2 * 0x${hello:i+4:4})); do types+=" ${hello:i:4}"; done
echo "extension block at offset $(( p / 2 )) of the message, $(( 0x${hello:p:4} )) bytes, types:$types"
add() {                                       # add HEX: the hello with the extensions HEX in front of the others
    local n=$(( ${#1} / 2 ))
    printf '01%06x%s%04x%s%s' $(( 0x${hello:2:6} + n )) ${hello:8:p-8} $(( 0x${hello:p:4} + n )) $1 ${hello:p+4}
}
send "35. an unknown type 1234, twice" "$(record 16 $(add 1234000012340000))"
send "36. extended_master_secret (0017) again" "$(record 16 $(add 00170000))"
send "37. type 1234 that claims ffff bytes" "$(record 16 $(add 1234ffff))"
send "38. pre_shared_key (0029) first, not last" "$(record 16 $(add 00290000))"
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash ext.sh
# -> ClientHello from s_client: 312 bytes with the header, 01000134 ...
# -> extension block at offset 137 of the message, 173 bytes, types: 0000 000b 000a 0023 0016 0017 000d 002b 002d 0033
# -> 35. an unknown type 1234, twice                reply 160303007a0200 (handshake record, message type 02)
# ->       server sends    fatal decode_error
# ->       server error    ssl3_read_n: unexpected eof while reading
# -> 36. extended_master_secret (0017) again        reply 1503030002022f (alert record)
# ->       server sends    fatal illegal_parameter
# ->       server error    tls_collect_extensions: bad extension
# -> 37. type 1234 that claims ffff bytes           reply 15030300020232 (alert record)
# ->       server sends    fatal decode_error
# ->       server error    tls_collect_extensions: bad extension
# -> 38. pre_shared_key (0029) first, not last      reply 1503030002022f (alert record)
# ->       server sends    fatal illegal_parameter
# ->       server error    tls_collect_extensions: bad extension
```

</details>

Khối extension của s_client bắt đầu ở offset 137 của thông điệp, tính từ 0 và tính cả header handshake. Hai byte đầu của khối là tổng độ dài, 173 byte, nên 137 + 2 + 173 = 312 đúng bằng độ dài thông điệp. Khối có 10 extension:

<div align="center">

| Loại | Extension | Ghi chú |
|:---|:---|:---|
| `0000` | server_name | |
| `000b` | ec_point_formats | TLS 1.2 |
| `000a` | supported_groups | |
| `0023` | session_ticket | TLS 1.2 |
| `0016` | encrypt_then_mac | TLS 1.2 |
| `0017` | extended_master_secret | TLS 1.2 |
| `000d` | signature_algorithms | |
| `002b` | supported_versions | |
| `002d` | psk_key_exchange_modes | |
| `0033` | key_share | |

</div>

Bốn extension của TLS 1.2 có mặt vì client vẫn chấp nhận TLS 1.2 nếu server chọn nó ([client-hello.md](client-hello/client-hello.md) mục 4.7). Bốn ca của lab cho thấy:

- **Loại lạ lặp lại vẫn qua.** Ca 35 nhận ServerHello. Alert `decode_error` của nó là alert khi socat đóng kết nối, như ca 1 ở mục 3.2.
- **Loại đã biết lặp lại thì bị từ chối.** Ca 36 thêm extended_master_secret lần thứ hai, và server trả `illegal_parameter` với lý do `bad extension` từ `tls_collect_extensions`.
- **Extension phải nằm gọn trong khối, kể cả phần dữ liệu nó khai.** Ca 37 thêm extension loại `12 34` có header 4 byte nằm gọn, nhưng khai dài `ff ff`, trong khi khối chỉ còn 173 byte sau header đó. Server không đọc đủ byte và trả `decode_error` với lý do `bad extension` ([dòng 579-583](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L579-L583)). Loại lạ không cứu được ca này, vì header được đọc trước khi xét loại.
- **`pre_shared_key` phải đứng cuối.** Ca 38 đặt một `pre_shared_key` rỗng ở đầu khối. Server trả `illegal_parameter` ngay, trước khi đọc nội dung PSK, vì sau nó còn extension khác ([dòng 591-595](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c#L591-L595)).

## 7. Alert

Alert có loại nội dung 21 (byte `15`): record bản rõ loại 21, hay record mã hóa loại 23 với loại thật 21. Nội dung của alert đúng 2 byte: mức độ (level) và mã lỗi (description) ([RFC 8446 mục 6](https://www.rfc-editor.org/rfc/rfc8446#section-6)). Trong TLS 1.3, mã lỗi đã quyết định mức độ, nên bên nhận có thể bỏ qua byte mức độ. Chỉ `close_notify` và `user_canceled` là alert đóng (closure alert), không phải lỗi ([RFC 8446 mục 6.1](https://www.rfc-editor.org/rfc/rfc8446#section-6.1)). `close_notify` báo bên gửi sẽ không gửi gì thêm. `user_canceled` báo bên gửi hủy handshake vì lý do ngoài giao thức, và nên có một `close_notify` theo sau. Tự nó không đóng kết nối, nên OpenSSL bỏ qua nó (ca 42 ở mục 7.2). Mọi alert khác, kể cả mã bên nhận không biết, là alert lỗi, và kết nối đóng ngay.

### 7.1. Alert bản rõ và alert mã hóa

Alert được bảo vệ bằng khóa gửi hiện tại của bên gửi. Trước ServerHello, alert là bản rõ, như các alert ở mục 3.2. Server đổi khóa gửi ngay khi gửi ServerHello, nên mọi alert của server sau đó đã mã hóa, và người đứng giữa đường không đọc được mã lỗi.

Client OpenSSL thì chỉ đổi khóa gửi sang khóa handshake khi bắt đầu gửi Certificate hay Finished của nó ([statem_clnt.c dòng 3514-3517](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L3514-L3517), [statem_lib.c dòng 578-582](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L578-L582)). Alert mà client gửi sau ServerHello và trước lúc đó vì vậy vẫn là bản rõ. Ca 47 ở mục 7.2 thấy alert `unknown_ca` trong record `15 03 03 00 02`, và [authentication.md](authentication/authentication.md) mục 5.1 thấy `bad_record_mac` bản rõ. [RFC 8446 phụ lục A.1](https://www.rfc-editor.org/rfc/rfc8446#appendix-A.1) thừa nhận rằng state machine của RFC cho phép client gửi alert bản rõ như vậy. Phụ lục đó khuyên (SHOULD) client đổi sang khóa handshake trước khi gửi alert, nếu được. OpenSSL 3.0.2 không làm vậy.

Phía server, OpenSSL tạm chấp nhận alert bản rõ từ lúc gửi ServerHello ([statem_srvr.c dòng 908-913](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L908-L913)) tới khi xử lý thông điệp mã hóa đầu tiên của client. Đó là Certificate nếu server đòi chứng chỉ ([statem_srvr.c dòng 3424-3429](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L3424-L3429)), nếu không thì Finished ([statem_lib.c dòng 788-794](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L788-L794)).

Client OpenSSL không có khoảng tạm chấp nhận này. Alert bản rõ tới client sau ServerHello bị chặn ở tầng record với lý do `bad record type`, như ca 22 ở phía server ([ssl3_record.c dòng 364-374](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L364-L374), ca 48 ở mục 7.2). Lý do thật mà bên kia định báo vì vậy không vào log của client. Khi client OpenSSL báo lỗi này ngay sau ServerHello, xem record đó trong capture.

### 7.2. Kiểm alert ở bên nhận

Lab dưới đây gửi alert viết tay tới server: trước ClientHello, rồi sau ClientHello, khi server còn chấp nhận alert bản rõ. Ca 47 cho s_client kết nối mà không tin root CA của lab, rồi in header record và byte của alert client gửi. Ca 48 dùng chế độ `insert` của `relay12` ở mục 3.4 để gửi s_client một alert bản rõ ngay sau ServerHello. Lab dùng `wire.sh` ở mục 3.2.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# alerts.sh: the network of office.sh with the TLS of tlsnet.sh and the
# helpers of wire.sh. The laptop sends plaintext alert records the server
# has to check: before the ClientHello, then after it, while the server
# still accepts plaintext alerts. An alert is 2 bytes, the level (01 warning,
# 02 fatal) and the description; 5a is user_canceled. One case puts a
# change_cipher_spec record between warning alerts. Records sent after the
# ClientHello carry the version 03 03. Then s_client connects without the
# lab root CA, so it rejects the certificate of the server, and the lab
# prints the record header and the bytes of the alert it sends. Last,
# relay12 of message.md section 3.4 sends s_client a plaintext alert right
# after the ServerHello. Needs no root:
#   unshare --user --map-root-user --net --mount bash alerts.sh
. ./office.sh
. ./tlsnet.sh
. ./wire.sh
send "39. warning close_notify before the hello" "$(record 15 0100)$(record 16 $hello)"
send "40. hello, then an empty alert record" "$(record 16 $hello)$(record 15 '' 0303)"
send "41. hello, then an alert of 3 bytes" "$(record 16 $hello)$(record 15 010000 0303)"
send "42. hello, then warning user_canceled" "$(record 16 $hello)$(record 15 015a 0303)"
four=""
for i in 1 2 3 4; do four+=$(record 15 015a 0303); done
send "43. hello, then 5 warning user_canceled" "$(record 16 $hello)$four$(record 15 015a 0303)"
send "44. hello, 4 user_canceled, ccs, user_canceled" "$(record 16 $hello)$four$(record 14 01 0303)$(record 15 015a 0303)"
send "45. hello, then warning handshake_failure" "$(record 16 $hello)$(record 15 0128 0303)"
send "46. hello, then warning with code 255" "$(record 16 $hello)$(record 15 01ff 0303)"
echo "47. s_client without the root CA"
serve
ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
    -verify_return_error -msg < /dev/null 2> /dev/null | LC_ALL=C awk '
    /^>>> .*RecordHeader/ { getline; header = $1 " " $2 " " $3 " " $4 " " $5 }
    /^>>> .*Alert/ { sub(/.*\], /, ""); name = $0; getline
        print "      client sends    record " header ", alert " $1 " " $2 ", " name }' || true
wait $server || true
LC_ALL=C awk '/^<<< .*Alert/ { sub(/.*\], /, ""); print "      server receives " $0 }' /run/tls/server.log
echo "48. a plaintext alert to s_client after the ServerHello"
ip netns exec router iptables -t nat -I PREROUTING -i eth0 -p tcp --dport 443 -j REDIRECT --to-ports 8443
serve
ip netns exec router ./relay12 198.51.100.10 insert 1 15030300020228 > /run/tls/relay.log 2>&1 &
relay=$!
until ip netns exec router ss -ltn | grep -q ':8443 '; do sleep 0.05; done
ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
    -CAfile /run/tls/root.pem -msg < /dev/null > /run/tls/client.log 2>&1 || true
wait $relay $server || true
sed 's/^/      relay           /' /run/tls/relay.log
LC_ALL=C awk '/^>>> .*Alert/ { sub(/.*\], /, ""); print "      client sends    " $0 }
    /:error:/ && !e { split($0, f, ":"); print "      client error    " f[5] ": " f[6]; e = 1 }' /run/tls/client.log
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash alerts.sh
# -> ClientHello from s_client: 312 bytes with the header, 01000134 ...
# -> 39. warning close_notify before the hello      reply 1503010002020a (alert record)
# ->       server sends    fatal unexpected_message
# ->       server error    ssl3_read_bytes: unexpected message
# -> 40. hello, then an empty alert record          reply 160303007a0200 (handshake record, message type 02)
# ->       server sends    fatal unexpected_message
# ->       server error    ssl3_get_record: bad length
# -> 41. hello, then an alert of 3 bytes            reply 160303007a0200 (handshake record, message type 02)
# ->       server sends    fatal unexpected_message
# ->       server error    ssl3_read_bytes: invalid alert
# -> 42. hello, then warning user_canceled          reply 160303007a0200 (handshake record, message type 02)
# ->       server receives warning user_canceled
# ->       server sends    fatal decode_error
# ->       server error    ssl3_read_n: unexpected eof while reading
# -> 43. hello, then 5 warning user_canceled        reply 160303007a0200 (handshake record, message type 02)
# ->       server receives warning user_canceled
# ->       server receives warning user_canceled
# ->       server receives warning user_canceled
# ->       server receives warning user_canceled
# ->       server receives warning user_canceled
# ->       server sends    fatal unexpected_message
# ->       server error    ssl3_read_bytes: too many warn alerts
# -> 44. hello, 4 user_canceled, ccs, user_canceled reply 160303007a0200 (handshake record, message type 02)
# ->       server receives warning user_canceled
# ->       server receives warning user_canceled
# ->       server receives warning user_canceled
# ->       server receives warning user_canceled
# ->       server receives warning user_canceled
# ->       server sends    fatal unexpected_message
# ->       server error    ssl3_read_bytes: too many warn alerts
# -> 45. hello, then warning handshake_failure      reply 160303007a0200 (handshake record, message type 02)
# ->       server receives warning handshake_failure
# ->       server error    ssl3_read_bytes: sslv3 alert handshake failure
# -> 46. hello, then warning with code 255          reply 160303007a0200 (handshake record, message type 02)
# ->       server receives warning ???
# ->       server error    ssl3_read_bytes: reason(1255)
# -> 47. s_client without the root CA
# ->       client sends    record 15 03 03 00 02, alert 02 30, fatal unknown_ca
# ->       server receives fatal unknown_ca
# -> 48. a plaintext alert to s_client after the ServerHello
# ->       relay           inserts before server record 2: 15 03 03 00 02 02 28
# ->       client sends    fatal unexpected_message
# ->       client error    ssl3_get_record: bad record type
```

</details>

Bên nhận kiểm alert ở tầng record và ở [`ssl3_read_bytes`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1530-L1609):

<div align="center">

| Ca | Bước kiểm | Kết quả | Chỗ kiểm trong OpenSSL |
|:---|:---|:---|:---|
| 39 | Trước khi chọn phiên bản, server không chấp nhận alert | `unexpected_message` (10), alert mang `03 01` | [rec_layer_s3.c dòng 1512-1523](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1512-L1523) |
| 40 | Alert của TLS 1.3 không được rỗng | `unexpected_message` (10), `bad length` | [ssl3_record.c dòng 706-716](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L706-L716) |
| 41 | Record alert chở đúng 2 byte | `unexpected_message` (10), `invalid alert` | [rec_layer_s3.c dòng 1536-1542](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1536-L1542) |
| 42 | `user_canceled` bị bỏ qua | server chờ tiếp | [dòng 1575-1576](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1575-L1576) |
| 43 | Alert warning thứ 5 liên tiếp bị từ chối | `unexpected_message` (10), `too many warn alerts` | [dòng 1558-1569](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1558-L1569), [record_local.h dòng 17](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/record_local.h#L17) |
| 44 | Change Cipher Spec không đặt bộ đếm alert warning về 0 | như ca 43 | [dòng 1380-1386](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1380-L1386) |
| 45 | Alert lỗi đóng kết nối dù mức là warning | kết nối đóng, server không gửi alert | [dòng 1581-1590](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1581-L1590) |
| 46 | Mã lạ cũng là alert lỗi | như ca 45 | như trên |
| 48 | Client không chấp nhận alert bản rõ sau ServerHello | `unexpected_message` (10), `bad record type` | [ssl3_record.c dòng 364-374](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L364-L374) |

</div>

- **Bên nhận một alert lỗi không trả alert.** Ở ca 45 và 46, server ghi lỗi với `SSL_AD_NO_ALERT`, rồi đóng kết nối. Lý do trong log là mã alert nhận được cộng [`SSL_AD_REASON_OFFSET`](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/ssl.h.in#L1128), bằng 1000 ([rec_layer_s3.c dòng 1584-1586](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1584-L1586)). Mã 1040 có tên `sslv3 alert handshake failure`. Mã 1255 không có tên, nên log in `reason(1255)`.
- **Bộ đếm alert warning chỉ về 0 khi có record khác đi lên `ssl3_read_bytes`.** Mỗi `user_canceled` làm bộ đếm tăng một. Record không phải alert và không rỗng mới đặt nó về 0 ([dòng 1380-1386](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1380-L1386)). Năm alert liền nhau ở ca 43 vì vậy chạm `MAX_WARN_ALERT_COUNT`, bằng 5. Ở ca 44, Change Cipher Spec chen giữa alert thứ 4 và thứ 5 cũng không cứu được. Nó đã thành record rỗng đã đọc ở tầng record (mục 5.2), nên không tới chỗ đặt bộ đếm về 0.
- **Alert client gửi trước khi đổi khóa gửi là bản rõ.** Ở ca 47, client gửi record `15 03 03 00 02`: loại 21, không mã hóa. Record chở `02 30`, tức mức fatal và mã 48, `unknown_ca`. Server đọc được alert này, nhờ vẫn chấp nhận alert bản rõ (mục 7.1).
- **Client chặn alert bản rõ sau ServerHello.** Ở ca 48, relay chèn record `15 03 03 00 02 02 28`, tức alert `handshake_failure` bản rõ, ngay sau ServerHello. Client đã đọc bằng khóa handshake, nên chặn record loại 21 ở tầng record, gửi `unexpected_message`, và chỉ ghi lý do `bad record type`.

### 7.3. Mã lỗi hay gặp

Bảng dưới là các alert hay gặp, cùng lab trong bộ note này cho thấy chúng:

<div align="center">

| Mã | Alert | Khi nào | Lab |
|---:|:---|:---|:---|
| 0 | close_notify | Đóng kết nối bình thường | mục 2, [record.md](../record/record.md) mục 6 |
| 10 | unexpected_message | Thông điệp hay record sai trạng thái | mục 3.2, 5.2 và 7.2 |
| 20 | bad_record_mac | Tag của AEAD sai: khóa hai bên khác nhau, hay record bị sửa trên đường | ca 12 ở mục 3.3, [authentication.md](authentication/authentication.md) mục 5 |
| 22 | record_overflow | Record dài quá giới hạn | ca 11 và 13 ở mục 3.3 |
| 40 | handshake_failure | Không có tham số chung | [handshake.md](../handshake/handshake.md) mục 5, mục 8.1 |
| 47 | illegal_parameter | Đúng cú pháp nhưng giá trị sai | ca 36 ở mục 6.2, mục 8.1, `share_bad_point_31` ở [client-hello.md](client-hello/client-hello.md) mục 5, [server-hello.md](server-hello/server-hello.md) mục 2.3 và 5.4 |
| 48 | unknown_ca | Chuỗi chứng chỉ không tới được root đã tin | ca 47 ở mục 7.2, [certificate.md](../certificate/certificate.md) mục 8 |
| 50 | decode_error | Không phân tích được thông điệp | ca 17 và 18 ở mục 3.3, `share_extra_empty` ở [client-hello.md](client-hello/client-hello.md) mục 5 |
| 51 | decrypt_error | Chữ ký kiểm sai | mục 8.1, [server-hello.md](server-hello/server-hello.md) mục 5.4 |
| 70 | protocol_version | Không có phiên bản chung; với OpenSSL, cả phiên bản lạ trong header record | [handshake.md](../handshake/handshake.md) mục 5, `versions_empty` ở [client-hello.md](client-hello/client-hello.md) mục 5, ca 25 và 27 ở mục 5.2 |
| 80 | internal_error | Lỗi bên trong bản cài; OpenSSL trả nó cả cho khóa X25519 toàn byte 0 và khóa P-256 sai trong ClientKeyExchange | `share_zero_x25519` ở [client-hello.md](client-hello/client-hello.md) mục 5, mục 8.1 |
| 86 | inappropriate_fallback | Client hạ phiên bản trong khi server có phiên bản cao hơn | `tls12_fallback` ở [client-hello.md](client-hello/client-hello.md) mục 5 |
| 109 | missing_extension | Thiếu extension bắt buộc, như supported_groups hay signature_algorithms | `no_supported_groups` và `no_signature_algorithms` ở [client-hello.md](client-hello/client-hello.md) mục 5 |
| 110 | unsupported_extension | Thông điệp đáp mang extension bên nhận không hỏi | [server-hello.md](server-hello/server-hello.md) mục 2.3 |
| 112 | unrecognized_name | Tên trong SNI sai cú pháp, hay server không phục vụ tên đó | [client-hello.md](client-hello/client-hello.md) mục 4.1 |
| 116 | certificate_required | Server đòi chứng chỉ mà client không gửi | [certificate.md](../certificate/certificate.md) mục 8 |
| 120 | no_application_protocol | Không có giao thức ALPN chung | [client-hello.md](client-hello/client-hello.md) mục 4.5 |

</div>

Bên gửi alert biết lý do cụ thể hơn mã lỗi. Ở OpenSSL, mỗi alert lỗi đi qua [`ossl_statem_fatal`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c#L137-L146): hàm này ghi một mã lý do vào hàng đợi lỗi (error queue), rồi gửi alert. Mã lý do `SSL_R_NOT_ON_RECORD_BOUNDARY` in ra log thành `not on record boundary`, như ở ca 5, còn bên kia chỉ nhận con số 10. Bên nhận alert chỉ log tên của alert, như `sslv3 alert illegal parameter` hay `tlsv1 alert decode error` ở mục 8.1. Khi debug, đọc log của bên gửi alert, không phải của bên nhận alert.

## 8. Thông điệp của TLS 1.2

Handshake của TLS 1.2 có ba thông điệp mà TLS 1.3 đã bỏ: ServerKeyExchange (12, byte `0c`), ServerHelloDone (14, `0e`) và ClientKeyExchange (16, `10`) ([RFC 5246 mục 7.4](https://www.rfc-editor.org/rfc/rfc5246#section-7.4)). Lab dưới đây kết nối bằng `s_client -tls1_2 -msg -keylogfile`, liệt kê các thông điệp, và in các trường của ServerKeyExchange và ClientKeyExchange. Rồi lab tự kiểm chữ ký trong ServerKeyExchange. Dữ liệu được ký gồm random của client, random của server và tham số ECDHE. Khóa công khai lấy từ chứng chỉ đầu tiên trong thông điệp Certificate. Lần kiểm thứ hai đổi byte cuối của random của server thành `00`. Cuối cùng, lab tính lại hai Finished từ master secret trong key log.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The laptop connects with
# openssl s_client -tls1_2 -msg -keylogfile and keeps the hex of every
# handshake message. It lists the messages and the fields of the
# ServerKeyExchange and the ClientKeyExchange. Then it checks the signature of
# the ServerKeyExchange by hand: the two randoms and the ECDHE parameters as
# the signed data, the signature, and the public key of the first certificate
# of the Certificate message, given to openssl dgst; once as sent, once with
# the last byte of the server random changed. Last, it computes both Finished
# messages again with the PRF of TLS 1.2 (openssl kdf TLS1-PRF): the master
# secret from the key log, and the SHA-384 hash of the handshake messages
# before each Finished. Needs no root:
#   unshare --user --map-root-user --net --mount bash tls12.sh
. ./office.sh
. ./tlsnet.sh
tls_server
ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
    -CAfile /run/tls/root.pem -tls1_2 -msg -keylogfile /run/tls/tls12.keys < /dev/null > /run/tls/msg.txt 2> /dev/null || true
tls_stop
cd /run/tls
message() {                                   # message DIR NAME: hex of the handshake message NAME sent (>>>) or received (<<<)
    awk -v dir="$1" -v name="$2" 'index($0, dir) == 1 && /Handshake/ && $NF == name {on = 1; next}
        on && /^    / {printf "%s", $0; next} on {exit}' msg.txt | tr -d ' '
}
echo "== handshake messages of TLS 1.2, length without the header"
for m in ">>> ClientHello" "<<< ServerHello" "<<< Certificate" "<<< ServerKeyExchange" "<<< ServerHelloDone" \
         ">>> ClientKeyExchange" ">>> Finished" "<<< NewSessionTicket" "<<< Finished"; do
    set -- $m
    h=$(message $1 $2)
    printf '%s %-18s %s %s %s %s  %4d bytes\n' $1 $2 ${h:0:2} ${h:2:2} ${h:4:2} ${h:6:2} $(( 0x${h:2:6} ))
done
grep '^New, ' msg.txt
hello=$(message ">>>" ClientHello)
server=$(message "<<<" ServerHello)
cert=$(message "<<<" Certificate)
ske=$(message "<<<" ServerKeyExchange)
cke=$(message ">>>" ClientKeyExchange)
b=${ske:8}                                    # the body of the ServerKeyExchange
sig_len=$(( 0x${b:76:4} ))
echo "== ServerKeyExchange body: offset, length, field, value"
printf '%3d %3d  %-17s %s\n' 0 1 "curve type" ${b:0:2} 1 2 "named curve" ${b:2:4} 3 1 "key length" ${b:6:2} \
    4 32 "ECDHE public key" "${b:8:16}..." 36 2 "signature scheme" ${b:72:4} 38 2 "signature length" ${b:76:4} \
    40 $sig_len "signature" "${b:80:16}..."
echo "== ClientKeyExchange body: offset, length, field, value"
printf '%3d %3d  %-17s %s\n' 0 1 "key length" ${cke:8:2} 1 $(( 0x${cke:8:2} )) "ECDHE public key" "${cke:10:16}..."
client_random=${hello:12:64}                  # after the 4-byte header and the 2-byte version
server_random=${server:12:64}
params=${b:0:72}                              # curve type, named curve, key length, 32-byte X25519 key
der_len=$(( 0x${cert:14:6} ))                 # first entry of the certificate list
xxd -r -p <<< "${cert:20:$(( der_len * 2 ))}" | openssl x509 -inform DER -noout -pubkey > leaf.pub
xxd -r -p <<< "${b:80:$(( sig_len * 2 ))}" > ske.sig
echo "== signature of the ServerKeyExchange"
echo "client random      ${client_random:0:16}...${client_random:48:16}"
echo "server random      ${server_random:0:16}...${server_random:48:16}"
check() {                                     # check WHAT SIGNED_HEX: verify the signature over SIGNED_HEX
    xxd -r -p <<< "$2" > signed.bin
    printf '%-40s %d bytes signed: %s\n' "$1" $(stat -c %s signed.bin) \
        "$(openssl dgst -sha256 -verify leaf.pub -signature ske.sig signed.bin 2> /dev/null)"
}
check "client random, server random, params" "$client_random$server_random$params"
check "with the last byte of server random 00" "$client_random${server_random:0:62}00$params"
echo "== Finished, computed again"
ms=$(awk '$1 == "CLIENT_RANDOM" {print $3}' tls12.keys)
echo "key log: CLIENT_RANDOM ${client_random:0:16}..., master secret $(( ${#ms} / 2 )) bytes"
prf() {                                       # prf LABEL MESSAGES_HEX: verify_data over the messages
    local h=$(xxd -r -p <<< "$2" | openssl dgst -sha384 -binary | xxd -p | tr -d '\n')
    openssl kdf -keylen 12 -kdfopt digest:SHA384 -kdfopt hexsecret:$ms \
        -kdfopt hexseed:$(printf '%s' "$1" | xxd -p)$h TLS1-PRF | tr -d ':' | tr A-F a-f
}
t=""
for m in ">>> ClientHello" "<<< ServerHello" "<<< Certificate" "<<< ServerKeyExchange" "<<< ServerHelloDone" \
         ">>> ClientKeyExchange"; do
    set -- $m
    t+=$(message $1 $2)
done
cf=$(message ">>>" Finished)
nst=$(message "<<<" NewSessionTicket)
sf=$(message "<<<" Finished)
echo "client Finished on the wire  ${cf:8}"
echo "computed over $(( ${#t} / 2 )) bytes        $(prf 'client finished' $t)"
echo "server Finished on the wire  ${sf:8}"
echo "computed over $(( (${#t} + ${#cf} + ${#nst}) / 2 )) bytes        $(prf 'server finished' $t$cf$nst)"
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash tls12.sh
# -> == handshake messages of TLS 1.2, length without the header
# -> >>> ClientHello        01 00 00 cb   203 bytes
# -> <<< ServerHello        02 00 00 3d    61 bytes
# -> <<< Certificate        0b 00 03 fc  1020 bytes
# -> <<< ServerKeyExchange  0c 00 00 70   112 bytes
# -> <<< ServerHelloDone    0e 00 00 00     0 bytes
# -> >>> ClientKeyExchange  10 00 00 21    33 bytes
# -> >>> Finished           14 00 00 0c    12 bytes
# -> <<< NewSessionTicket   04 00 00 b6   182 bytes
# -> <<< Finished           14 00 00 0c    12 bytes
# -> New, TLSv1.2, Cipher is ECDHE-ECDSA-AES256-GCM-SHA384
# -> == ServerKeyExchange body: offset, length, field, value
# ->   0   1  curve type        03
# ->   1   2  named curve       001d
# ->   3   1  key length        20
# ->   4  32  ECDHE public key  9e4e0aef88952475...
# ->  36   2  signature scheme  0403
# ->  38   2  signature length  0048
# ->  40  72  signature         3046022100f16384...
# -> == ClientKeyExchange body: offset, length, field, value
# ->   0   1  key length        20
# ->   1  32  ECDHE public key  7a0052b4b099a547...
# -> == signature of the ServerKeyExchange
# -> client random      e6334fe5a0dcb882...2efb24514f4b49e7
# -> server random      3e48cf7630913f28...444f574e47524401
# -> client random, server random, params     100 bytes signed: Verified OK
# -> with the last byte of server random 00   100 bytes signed: Verification failure
# -> == Finished, computed again
# -> key log: CLIENT_RANDOM e6334fe5a0dcb882..., master secret 48 bytes
# -> client Finished on the wire  2fe31f14718d4cba27d06bc2
# -> computed over 1453 bytes        2fe31f14718d4cba27d06bc2
# -> server Finished on the wire  1bd9c6dc3a1d4ccdad3e2bfc
# -> computed over 1655 bytes        1bd9c6dc3a1d4ccdad3e2bfc
```

</details>

### 8.1. ServerKeyExchange và ClientKeyExchange

Bảng dưới là thân ServerKeyExchange trong output, theo cấu trúc của [RFC 8422 mục 5.4](https://www.rfc-editor.org/rfc/rfc8422#section-5.4), cùng các bước client OpenSSL kiểm:

<div align="center">

| Offset | Độ dài | Trường | Giá trị trong lab | Client kiểm |
|---:|---:|:---|:---|:---|
| 0 | 1 | curve type | `03`, named_curve | Phải là `03`, và nhóm phải nằm trong danh sách client đã gửi; sai là `illegal_parameter` ([statem_clnt.c dòng 2125-2137](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L2125-L2137)) |
| 1 | 2 | named curve | `00 1d`, x25519 | như trên |
| 3 | 1 | độ dài khóa | `20`, tức 32 | Đủ byte cho khóa; thiếu là `decode_error` ([dòng 2145-2148](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L2145-L2148)) |
| 4 | 32 | khóa công khai ECDHE | 32 byte | Khóa hợp lệ với nhóm; sai là `illegal_parameter` ([dòng 2150-2155](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L2150-L2155)). [RFC 8422 mục 5.11](https://www.rfc-editor.org/rfc/rfc8422#section-5.11) bắt kiểm điểm P-256 nằm trên đường cong, và bắt từ chối bí mật chung toàn byte 0 với x25519. OpenSSL kiểm điểm P-256 ở bước này. Với x25519, nó chỉ kiểm độ dài 32 byte ([ecx_kmgmt.c dòng 402-409](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/keymgmt/ecx_kmgmt.c#L402-L409)), và để việc kia tới lúc tính bí mật chung (`share_zero_x25519` ở [client-hello.md](client-hello/client-hello.md) mục 5) |
| 36 | 2 | scheme chữ ký | `04 03`, ecdsa_secp256r1_sha256 | Theo thứ tự: OpenSSL biết scheme, và scheme hợp với khóa của chứng chỉ, sai là `illegal_parameter` ([t1_lib.c dòng 1482-1499](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1482-L1499)); scheme nằm trong danh sách client đã gửi và qua mức an ninh (security level), sai là `handshake_failure` ([dòng 1540-1569](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c#L1540-L1569)) |
| 38 | 2 | độ dài chữ ký | `00 48`, tức 72 | Chữ ký dùng hết phần còn lại; sai là `decode_error` ([dòng 2261-2265](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L2261-L2265)) |
| 40 | 72 | chữ ký | DER | Đúng với khóa của chứng chỉ, kiểm bằng hàm băm của scheme; sai là `decrypt_error` ([dòng 2295-2301](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L2295-L2301)) |

</div>

Thân dài 1 + 2 + 1 + 32 + 2 + 2 + 72 = 112 byte, đúng dòng `0c 00 00 70` của output. Chữ ký ECDSA dạng DER thường dài 70 tới 72 byte (mục 2), nên thân ServerKeyExchange thường dài 110 tới 112 byte. Scheme `04 03` dùng SHA-256, nên lab kiểm bằng `openssl dgst -sha256`. Phần kiểm chữ ký của output đọc như sau:

- **Chữ ký của server chỉ phủ hai random và tham số ECDHE** ([RFC 8422 mục 5.4](https://www.rfc-editor.org/rfc/rfc8422#section-5.4)). Với x25519 của lab, đó là 32 + 32 + 36 = 100 byte. Với P-256, khóa ECDHE ở dạng không nén dài 65 byte ([RFC 8422 mục 5.4.1](https://www.rfc-editor.org/rfc/rfc8422#section-5.4.1)), nên phần được ký là 32 + 32 + 69 = 133 byte. Phần còn lại của ClientHello, cipher suite đã chọn và mọi extension đều nằm ngoài chữ ký. Chỉ Finished ở cuối mới bảo vệ chúng.
- **Dấu hiệu hạ cấp (downgrade sentinel) nằm trong phần được ký.** Random của server kết thúc bằng `44 4f 57 4e 47 52 44 01`, tức "DOWNGRD" và byte `01`. Server đặt dấu này vì nó hỗ trợ TLS 1.3 mà phải chọn 1.2 ([RFC 8446 mục 4.1.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.3)). Đổi byte cuối thành `00` là chữ ký không còn khớp. Kẻ ở giữa vì vậy không xóa được dấu này mà không có khóa riêng của server. Đó là cơ chế chống hạ cấp (downgrade protection) của [server-hello.md](server-hello/server-hello.md) mục 5.
- **Certificate của TLS 1.2 thiếu hai trường của TLS 1.3.** Certificate của TLS 1.3 mở đầu bằng `certificate_request_context`: 1 byte độ dài rồi nội dung. Độ dài là 0, tức chỉ có byte `00`. Chỉ Certificate trả lời một CertificateRequest sau handshake mới mang context khác rỗng ([RFC 8446 mục 4.3.2](https://www.rfc-editor.org/rfc/rfc8446#section-4.3.2), [authentication.md](authentication/authentication.md) mục 6.3). Certificate của TLS 1.3 còn có một khối extension sau mỗi chứng chỉ ([authentication.md](authentication/authentication.md) mục 2.2). Certificate của TLS 1.2 chỉ là độ dài danh sách 3 byte, rồi từng chứng chỉ gồm độ dài 3 byte và DER. Vì vậy lab đọc độ dài của chứng chỉ đầu ở offset 7 của thông điệp, tính từ 0: ngay sau 4 byte header handshake và 3 byte độ dài danh sách.

ServerHelloDone có thân rỗng. Nó chỉ dùng để báo server đã gửi hết flight đầu. Client kiểm nó ngay ở header: OpenSSL cho thân tối đa 0 byte (mục 3.3), nên header khai độ dài 1 bị trả `illegal_parameter` với lý do `excessive message size`, như ca 16. Bước kiểm thân rỗng trong `tls_process_server_done` ([statem_clnt.c dòng 2717-2722](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L2717-L2722), `decode_error`) vì vậy không chạy tới.

Thân ClientKeyExchange là 1 byte độ dài `20`, tức 32, rồi khóa X25519 của client. Client gửi khóa này sau khi đã nhận khóa của server trong ServerKeyExchange. Đó là RTT thêm của TLS 1.2 ([handshake.md](../handshake/handshake.md) mục 3), còn TLS 1.3 đưa khóa của client lên ClientHello ([client-hello.md](client-hello/client-hello.md) mục 4.3). Server kiểm ClientKeyExchange theo thứ tự:

<div align="center">

| Bước server kiểm | Sai là | Chỗ kiểm trong OpenSSL |
|:---|:---|:---|
| Thân tối đa 2048 byte (mục 3.3) | `illegal_parameter` | [statem.c dòng 609-613](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c#L609-L613) |
| Thân không rỗng | `handshake_failure` | [statem_srvr.c dòng 3012-3015](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L3012-L3015) |
| Độ dài khóa dùng hết thân | `decode_error` | [dòng 3026-3029](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L3026-L3029) |
| Khóa hợp lệ với nhóm | `internal_error` | [dòng 3042-3045](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L3042-L3045) |

</div>

Lab dưới đây thử các bước kiểm của hai bảng và của ServerHelloDone, bằng chế độ `xor` của `relay12` ở mục 3.4. Mỗi ca XOR đúng một byte của thông điệp với một mặt nạ (mask), rồi chạy một kết nối TLS 1.2 tới một server chỉ nhận một kết nối. Offset tính từ đầu thân. Offset âm rơi vào header handshake: `-1` là byte thấp của trường `length`, `-2` là byte giữa. Vài ca chạy s_client với thêm tùy chọn, như `-groups P-256` để đổi nhóm sang P-256. Lab in byte relay đã đổi, alert client gửi hay nhận, và lỗi đầu tiên mỗi bên ghi.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# ske.sh: the network of office.sh with the TLS of tlsnet.sh and relay12 of
# section 3.4 on the router. In each case the relay XORs one byte of the
# ServerKeyExchange or ServerHelloDone the TLS 1.2 server sends, or of the
# ClientKeyExchange the laptop sends, and the laptop connects with openssl
# s_client -tls1_2 -msg, to a server that takes one connection. Some cases
# give s_client more options. The lab prints what the relay changed, the
# alerts the client sends or receives, and the first error each side logged.
# Needs no root:
#   unshare --user --map-root-user --net --mount bash ske.sh
. ./office.sh
. ./tlsnet.sh
ip netns exec router iptables -t nat -I PREROUTING -i eth0 -p tcp --dport 443 -j REDIRECT --to-ports 8443
attack() {                                    # attack CASE SIDE TYPE OFFSET MASK [S_CLIENT_OPTIONS]
    local name=$1
    ip netns exec web openssl s_server -accept 443 -naccept 1 -WWW -cert /run/tls/www.pem \
        -key /run/tls/www.key -cert_chain /run/tls/issuing.pem > /run/tls/server.log 2>&1 &   # logs errors
    server=$!
    ip netns exec router ./relay12 198.51.100.10 xor $2 $3 $4 $5 > /run/tls/relay.log 2>&1 &
    relay=$!
    until ip netns exec web ss -ltn | grep -q ':443 ' && ip netns exec router ss -ltn | grep -q ':8443 '; do
        sleep 0.05
    done
    ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile /run/tls/root.pem -tls1_2 -msg "${@:6}" < /dev/null > /run/tls/client.log 2>&1 || true
    wait $relay $server || true
    echo "$name"
    sed 's/^/      relay  /' /run/tls/relay.log
    LC_ALL=C awk '/^>>> .*Alert/ { sub(/.*\], /, ""); print "      client sends     " $0 }
        /^<<< .*Alert/ { sub(/.*\], /, ""); print "      client receives  " $0 }
        /:error:/ && !e { split($0, f, ":"); print "      client error     " f[5] ": " f[6]; e = 1 }' /run/tls/client.log
    LC_ALL=C awk '/:error:/ && !e { split($0, f, ":"); print "      server error     " f[5] ": " f[6]; e = 1 }' \
        /run/tls/server.log
}
echo "== ServerKeyExchange, offsets in the body"
attack "0  curve type, xor 02" server 0c 0 02
attack "2  named curve, low byte, xor 18" server 0c 2 18
attack "3  key length, xor df" server 0c 3 df
attack "3  key length, xor 3f" server 0c 3 3f
attack "68 last byte of a P-256 key, xor 01, s_client -groups P-256" server 0c 68 01 -groups P-256
attack "36 signature scheme, high byte, xor 0c" server 0c 36 0c
attack "36 signature scheme, high byte, xor 01" server 0c 36 01
attack "36 the same, s_client -sigalgs ECDSA+SHA256" server 0c 36 01 -sigalgs ECDSA+SHA256
attack "39 signature length, low byte, xor 01" server 0c 39 01
attack "50 a byte of the signature, xor 01" server 0c 50 01
echo "== ServerHelloDone, offset -1 is the low byte of the length in the header"
attack "-1 length, xor 01" server 0e -1 01
echo "== ClientKeyExchange"
attack "-2 length, middle byte, xor 08" client 10 -2 08
attack "-1 length, low byte, xor 21" client 10 -1 21
attack "0  key length, xor 3f" client 10 0 3f
attack "65 last byte of a P-256 key, xor 01, s_client -groups P-256" client 10 65 01 -groups P-256
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra relay12.cpp -o relay12
unshare --user --map-root-user --net --mount bash ske.sh
# -> == ServerKeyExchange, offsets in the body
# -> 0  curve type, xor 02
# ->       relay  server message 0c, body byte 0: 03 -> 01
# ->       client sends     fatal illegal_parameter
# ->       client error     tls_process_ske_ecdhe: wrong curve
# ->       server error     ssl3_read_bytes: sslv3 alert illegal parameter
# -> 2  named curve, low byte, xor 18
# ->       relay  server message 0c, body byte 2: 1d -> 05
# ->       client sends     fatal illegal_parameter
# ->       client error     tls_process_ske_ecdhe: wrong curve
# ->       server error     ssl3_read_bytes: sslv3 alert illegal parameter
# -> 3  key length, xor df
# ->       relay  server message 0c, body byte 3: 20 -> ff
# ->       client sends     fatal decode_error
# ->       client error     tls_process_ske_ecdhe: length mismatch
# ->       server error     ssl3_read_bytes: tlsv1 alert decode error
# -> 3  key length, xor 3f
# ->       relay  server message 0c, body byte 3: 20 -> 1f
# ->       client sends     fatal illegal_parameter
# ->       client error     tls_process_ske_ecdhe: bad ecpoint
# ->       server error     ssl3_read_bytes: sslv3 alert illegal parameter
# -> 68 last byte of a P-256 key, xor 01, s_client -groups P-256
# ->       relay  server message 0c, body byte 68: a7 -> a6
# ->       client sends     fatal illegal_parameter
# ->       client error     EC_POINT_set_affine_coordinates: point is not on curve
# ->       server error     ssl3_read_bytes: sslv3 alert illegal parameter
# -> 36 signature scheme, high byte, xor 0c
# ->       relay  server message 0c, body byte 36: 04 -> 08
# ->       client sends     fatal illegal_parameter
# ->       client error     tls12_check_peer_sigalg: wrong signature type
# ->       server error     ssl3_read_bytes: sslv3 alert illegal parameter
# -> 36 signature scheme, high byte, xor 01
# ->       relay  server message 0c, body byte 36: 04 -> 05
# ->       client sends     fatal decrypt_error
# ->       client error     tls_process_key_exchange: bad signature
# ->       server error     ssl3_read_bytes: tlsv1 alert decrypt error
# -> 36 the same, s_client -sigalgs ECDSA+SHA256
# ->       relay  server message 0c, body byte 36: 04 -> 05
# ->       client sends     fatal handshake_failure
# ->       client error     tls12_check_peer_sigalg: wrong signature type
# ->       server error     ssl3_read_bytes: sslv3 alert handshake failure
# -> 39 signature length, low byte, xor 01
# ->       relay  server message 0c, body byte 39: 48 -> 49
# ->       client sends     fatal decode_error
# ->       client error     tls_process_key_exchange: length mismatch
# ->       server error     ssl3_read_bytes: tlsv1 alert decode error
# -> 50 a byte of the signature, xor 01
# ->       relay  server message 0c, body byte 50: 34 -> 35
# ->       client sends     fatal decrypt_error
# ->       client error     tls_process_key_exchange: bad signature
# ->       server error     ssl3_read_bytes: tlsv1 alert decrypt error
# -> == ServerHelloDone, offset -1 is the low byte of the length in the header
# -> -1 length, xor 01
# ->       relay  server message 0e, body byte -1: 00 -> 01
# ->       client sends     fatal illegal_parameter
# ->       client error     read_state_machine: excessive message size
# ->       server error     ssl3_read_bytes: sslv3 alert illegal parameter
# -> == ClientKeyExchange
# -> -2 length, middle byte, xor 08
# ->       relay  client message 10, body byte -2: 00 -> 08
# ->       client receives  fatal illegal_parameter
# ->       client error     ssl3_read_bytes: sslv3 alert illegal parameter
# ->       server error     read_state_machine: excessive message size
# -> -1 length, low byte, xor 21
# ->       relay  client message 10, body byte -1: 21 -> 00
# ->       client receives  fatal handshake_failure
# ->       client error     ssl3_read_bytes: sslv3 alert handshake failure
# ->       server error     tls_process_cke_ecdhe: missing tmp ecdh key
# -> 0  key length, xor 3f
# ->       relay  client message 10, body byte 0: 20 -> 1f
# ->       client receives  fatal decode_error
# ->       client error     ssl3_read_bytes: tlsv1 alert decode error
# ->       server error     tls_process_cke_ecdhe: length mismatch
# -> 65 last byte of a P-256 key, xor 01, s_client -groups P-256
# ->       relay  client message 10, body byte 65: c6 -> c7
# ->       client receives  fatal internal_error
# ->       client error     ssl3_read_bytes: tlsv1 alert internal error
# ->       server error     EC_POINT_set_affine_coordinates: point is not on curve
```

</details>

- **Mỗi trường của ServerKeyExchange có bước kiểm của nó.** Đổi curve type thành `01` hay nhóm thành `00 05`, nhóm client không gửi, cho `illegal_parameter` với lý do `wrong curve`. Độ dài khóa `ff` vượt phần còn lại của thân, nên client trả `decode_error`. Độ dài `1f` thì đủ byte, nhưng 31 byte không phải khóa X25519, nên client trả `illegal_parameter` với lý do `bad ecpoint`. Với P-256, đổi byte cuối của khóa làm điểm rời khỏi đường cong. Client trả `illegal_parameter` trước khi kiểm chữ ký, và dòng lỗi đầu tiên là của thư viện EC: `point is not on curve`. Độ dài chữ ký sai một là `decode_error`, và một byte của chữ ký sai là `decrypt_error` với lý do `bad signature`.
- **Một byte của scheme cho ba alert, tùy bước kiểm nào chặn nó.** Scheme `08 03` không có trong bảng scheme của OpenSSL 3.0.2 ([ssl_local.h dòng 2148-2177](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_local.h#L2148-L2177)), nên bước đầu trả `illegal_parameter` với lý do `wrong signature type`. Scheme `05 03` là ecdsa_secp384r1_sha384. OpenSSL biết nó, nó hợp với khóa ECDSA của chứng chỉ, và nó có trong danh sách mặc định mà client gửi. Nó qua cả hai bước, nên chữ ký được kiểm bằng SHA-384 thay SHA-256 và hỏng với `decrypt_error`. Khi client chỉ gửi `04 03` (`-sigalgs ECDSA+SHA256`), cùng scheme `05 03` bị bước thứ hai chặn với `handshake_failure`.
- **ServerHelloDone bị chặn ngay ở header.** Ở ca offset `-1`, độ dài thành 1, và client trả `illegal_parameter` với lý do `excessive message size` từ `read_state_machine`.
- **Mỗi bước kiểm ClientKeyExchange có một ca.** Offset `-2` đổi độ dài thành `0x000821`, tức 2081 byte, vượt 2048, nên server trả `illegal_parameter` ngay ở header. Offset `-1` đổi độ dài thành 0, và server trả `handshake_failure` với lý do `missing tmp ecdh key`. Độ dài khóa `1f` làm khóa không dùng hết thân, và server trả `decode_error` với lý do `length mismatch`. Với P-256, khóa sai ở byte cuối bị server trả `internal_error`.
- **Cùng một khóa P-256 sai cho hai alert khác nhau.** Client trả `illegal_parameter` cho khóa sai trong ServerKeyExchange, còn server trả `internal_error` cho khóa sai trong ClientKeyExchange. [RFC 5246 mục 7.2.2](https://www.rfc-editor.org/rfc/rfc5246#section-7.2.2) dành `internal_error` cho lỗi bên trong, không liên quan tới bên kia, và dành `illegal_parameter` cho trường có giá trị ngoài khoảng cho phép hay không khớp với trường khác. Alert của server ở ClientKeyExchange vì vậy sai nghĩa.
- **Bên nhận alert chỉ biết mã lỗi.** Ở các ca ServerKeyExchange, dòng `server error` chỉ là alert server nhận, như `sslv3 alert illegal parameter`. Ở các ca ClientKeyExchange thì ngược lại: client chỉ biết alert nó nhận. Chuỗi lý do này lấy từ bảng của OpenSSL ([ssl_err.c dòng 388-467](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_err.c#L388-L467)): `sslv3 alert` cho alert có từ SSL 3.0, `tlsv1 alert` cho alert thêm từ TLS 1.0 trở đi, `tlsv13 alert` cho alert của TLS 1.3.

### 8.2. Finished của TLS 1.2

Trong TLS 1.2, master secret là bí mật 48 byte mà mọi khóa của kết nối sinh ra từ đó. Hai bên dẫn nó ra từ bí mật ECDHE, cùng hai random, hay cùng bản băm các thông điệp đầu khi dùng extended master secret ([RFC 5246 mục 8.1](https://www.rfc-editor.org/rfc/rfc5246#section-8.1), [RFC 7627 mục 4](https://www.rfc-editor.org/rfc/rfc7627#section-4)). Hàm dẫn là PRF của TLS 1.2, dựa trên HMAC ([RFC 5246 mục 5](https://www.rfc-editor.org/rfc/rfc5246#section-5)). Key log ghi master secret ở dòng `CLIENT_RANDOM`, sau client random. Finished của TLS 1.2 dài 12 byte, cũng tính bằng PRF trên master secret ([RFC 5246 mục 7.4.9](https://www.rfc-editor.org/rfc/rfc5246#section-7.4.9)):

$$
\texttt{verify\_data} = \mathrm{PRF}(\texttt{master\_secret},\ \texttt{label},\ \mathrm{Hash}(\texttt{handshake\_messages}))[0..11]
$$

`label` là chuỗi `client finished` hay `server finished`. `handshake_messages` là mọi thông điệp handshake trước Finished đó, trừ HelloRequest, tính cả header handshake, không tính header record. Cipher suite ECDHE-ECDSA-AES256-GCM-SHA384 dùng SHA-384 cho cả PRF lẫn Hash ([RFC 5289 mục 3.2](https://www.rfc-editor.org/rfc/rfc5289#section-3.2)). Lab lấy master secret 48 byte ở dòng `CLIENT_RANDOM` của key log, và tính PRF bằng `openssl kdf TLS1-PRF`. Cả hai giá trị khớp từng byte với output:

- **Finished của client** tính trên 1453 byte của sáu thông điệp đầu: ClientHello 207, ServerHello 65, Certificate 1024, ServerKeyExchange 116, ServerHelloDone 4 và ClientKeyExchange 37 byte, tính cả header handshake.
- **Finished của server** tính trên 1655 byte, tức thêm Finished của client (16 byte) và NewSessionTicket (186 byte). Trong TLS 1.2, server gửi NewSessionTicket trong lúc handshake, trước Change Cipher Spec và Finished của nó, nên NewSessionTicket vào phần được băm. Trong TLS 1.3, nó tới sau khi handshake xong và không vào transcript (mục 4).

### 8.3. Phạm vi chữ ký của server

TLS 1.3 ký lên cả transcript trong CertificateVerify ([RFC 8446 mục 4.4.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.3)). Chữ ký ServerKeyExchange của TLS 1.2 chỉ phủ hai random và tham số trao đổi khóa, không phủ cipher suite, và điều đó từng bị khai thác. Tấn công Logjam ([D. Adrian và cộng sự, 2015](https://weakdh.org/imperfect-forward-secrecy-ccs15.pdf)) dùng các cipher suite DHE_EXPORT. Đó là loại suite "xuất khẩu" (export-grade) cũ, dùng số nguyên tố Diffie-Hellman 512 bit (bài báo mục 3). Tấn công đi bốn bước:

1. Kẻ ở giữa sửa ClientHello để chỉ còn cipher suite DHE_EXPORT (bài báo mục 3.2).
2. Server ký tham số Diffie-Hellman 512 bit cùng hai random bằng khóa riêng thật của nó.
3. Kẻ ở giữa sửa ServerHello về cipher suite DHE thường mà client đã đề nghị, và chuyển nguyên ServerKeyExchange. Hai loại suite dùng cùng cấu trúc ServerKeyExchange, và chữ ký không phủ cipher suite, nên client nhận tham số 512 bit như tham số DHE bình thường (bài báo mục 3.2).
4. Kẻ ở giữa tính logarit rời rạc (discrete logarithm), tức tìm khóa riêng Diffie-Hellman từ khóa công khai. Theo bài báo mục 3.3, sau 7 ngày tính trước cho mỗi số nguyên tố 512 bit, mỗi lần tính mất 70 giây, tính theo trung vị (median). Kẻ ở giữa giữ handshake chờ trong lúc tính, ra master secret, rồi đóng vai server với client và tự tính Finished của server (bài báo mục 3.4).

Finished là thông điệp duy nhất phủ các thông điệp đã bị sửa. Nhưng Finished chỉ dựa vào master secret, nên kẻ ở giữa đã tính ra master secret cũng tự tính được Finished. Bài báo kết luận rằng ký thêm cipher suite trong ServerKeyExchange là chặn được các tấn công này (bài báo mục 3.2). CertificateVerify của TLS 1.3 ký bản băm của cả transcript bằng khóa riêng của chứng chỉ, nên kẻ phá được trao đổi khóa vẫn không giả được nó.

## 9. Sai lầm thường gặp

1. **Coi một record là một thông điệp.** Parser hay proxy làm vậy sẽ hỏng khi server cắt Certificate qua nhiều record, hay gộp nhiều thông điệp vào một record (mục 3).
2. **Gộp dữ liệu qua chỗ đổi khóa.** Gửi thêm byte sau ClientHello trong cùng record là `unexpected_message` (mục 3.2).
3. **Tính transcript từ byte trên dây.** Transcript dùng thông điệp đã giải mã, không gồm header record, Change Cipher Spec hay alert (mục 4).
4. **Quên quy tắc `message_hash` sau HelloRetryRequest.** Mọi secret, chữ ký và MAC tính từ transcript sau đó đều sai, nên Finished không khớp (mục 4).
5. **Đọc log của bên nhận alert để debug.** Mã lỗi chỉ là một con số. Lý do cụ thể nằm ở log của bên gửi alert (mục 7.3).
6. **Từ chối extension lạ trong ClientHello.** Server làm vậy sẽ hỏng với mọi client có tính năng mới, và với mọi client gửi GREASE (mục 6.2).
7. **Coi hành vi của OpenSSL là quy tắc của RFC.** OpenSSL 3.0.2 lệch RFC ở các chỗ sau trong note này. Test viết theo RFC sẽ báo lỗi ở đó, và bản cài khác có thể làm đúng RFC:
   - Thông điệp dài quá mức cú pháp và quá giới hạn của OpenSSL nhận `illegal_parameter` ngay ở header (ca 16, ServerHelloDone ở mục 8.1), RFC đòi `decode_error`.
   - Ba giới hạn của EncryptedExtensions, Certificate và CertificateVerify thấp hơn mức cú pháp (mục 3.3). OpenSSL từ chối cả thông điệp hợp lệ dài hơn chúng.
   - Change Cipher Spec khác `01` nhận `illegal_parameter` (ca 29), RFC đòi `unexpected_message`.
   - Change Cipher Spec `01` thứ 33 nhận `unexpected_message` (ca 31), RFC bắt bỏ qua mọi record như vậy.
   - Phiên bản `03 01` hay `04 01` trong header record bị từ chối (ca 26, 27 và `record_version_0401`), RFC bắt bỏ qua trường này.
   - HelloRetryRequest thứ hai được chấp nhận (mục 5.3), RFC đòi `unexpected_message`.
   - Extension loại lạ trong ServerHello được cho qua ([server-hello.md](server-hello/server-hello.md) mục 2.3), RFC đòi `unsupported_extension`.
   - Client gửi alert bản rõ sau ServerHello (ca 47, mục 7.1), RFC khuyên (SHOULD) đổi sang khóa handshake trước.
   - Khóa P-256 sai trong ClientKeyExchange nhận `internal_error` (mục 8.1), RFC 5246 dành alert này cho lỗi không liên quan tới bên kia.

## 10. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| In hex header của mọi record và mọi thông điệp đã giải mã | `openssl s_client -connect host:443 -msg` |
| In từng trường của mọi thông điệp | `openssl s_client -connect host:443 -trace` |
| In trạng thái của state machine | `openssl s_client -state`, `openssl s_server -state` |
| Bắt server cắt dữ liệu của record ở 512 byte | `openssl s_server -max_send_frag 512` |
| Gửi byte tùy ý tới server | `xxd -r -p <<< "$hex" \| socat -t 1 - TCP:host:443 \| xxd` |
| Lọc thông điệp handshake trong Wireshark | `tls.handshake.type == 1` cho ClientHello, 2 cho ServerHello |
| Lọc alert trong Wireshark; alert trong record mã hóa cần key log | `tls.alert_message` |

</div>

<div align="center">

| Con số | Giá trị |
|:---|:---|
| Header handshake | 1 byte loại, 3 byte độ dài |
| Header extension | 2 byte loại, 2 byte độ dài |
| Dữ liệu tối đa mỗi record | 16384 byte; record mã hóa tối đa 16640 byte |
| Thân ClientHello tối đa ở OpenSSL | 131396 byte |
| Số record rỗng liên tiếp tối đa mà OpenSSL bỏ qua | 32 |
| HelloRetryRequest tối đa mỗi kết nối | 1 |
| Alert | 2 byte: mức độ, mã lỗi |
| Alert warning liên tiếp tối đa ở OpenSSL | 4, cái thứ 5 bị từ chối |

</div>

- Các thông điệp handshake là một dòng byte. Record cắt dòng byte đó tùy ý, trừ chỗ đổi khóa phải trùng ranh giới record.
- Transcript là các thông điệp đã giải mã, nối theo thứ tự, tính cả header handshake. Sau HelloRetryRequest, ClientHello đầu vào transcript qua `message_hash`.
- Theo RFC, thông điệp sai trạng thái là `unexpected_message`, không phân tích được là `decode_error`, đúng cú pháp nhưng sai giá trị là `illegal_parameter`. OpenSSL lệch ở vài chỗ (mục 9, ý 7).

## 11. Nguồn tham khảo

- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018. Mục 4, 4.1.2, 4.1.3, 4.1.4, 4.2, 4.2.1, 4.2.8.2, 4.2.11, 4.2.11.2, 4.3.2 và 4.6 về thông điệp handshake, HelloRetryRequest, extension, khóa ECDHE, dấu hiệu hạ cấp, binder và thông điệp sau handshake. Mục 4.4, 4.4.1, 4.4.3, 7.1 và 7.5 về transcript, CertificateVerify, key schedule và exporter. Mục 5, 5.1, 5.2, 5.4 cùng phụ lục D.4 và D.5 về record và Change Cipher Spec. Mục 6 và 6.1 về alert, phụ lục A về state machine, phụ lục B.3 về cú pháp các thông điệp. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- T. Dierks, E. Rescorla, RFC 5246, *The Transport Layer Security (TLS) Protocol Version 1.2*, 2008: mục 5 về PRF, 7.2.2 về alert lỗi, 7.4 về các thông điệp handshake, 7.4.1.1 về HelloRequest, 7.4.9 về Finished, 8.1 về master secret. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5246)
- K. Bhargavan và cộng sự, RFC 7627, *Transport Layer Security (TLS) Session Hash and Extended Master Secret Extension*, 2015: mục 4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7627)
- Y. Nir, S. Josefsson, M. Pegourie-Gonnard, RFC 8422, *Elliptic Curve Cryptography (ECC) Cipher Suites for TLS Versions 1.2 and Earlier*, 2018: mục 5.4 về ServerKeyExchange, 5.4.1 về điểm không nén, 5.7 về ClientKeyExchange, 5.11 về kiểm khóa công khai. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8422)
- E. Rescorla, RFC 5289, *TLS Elliptic Curve Cipher Suites with SHA-256/384 and AES Galois Counter Mode (GCM)*, 2008: mục 3.2 về PRF của suite SHA-384. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5289)
- D. Benjamin, RFC 8701, *Applying Generate Random Extensions And Sustain Extensibility (GREASE) to TLS Extensibility*, 2020: mục 1, 2 và 3.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8701)
- D. Eastlake 3rd, RFC 6066, *Transport Layer Security (TLS) Extensions: Extension Definitions*, 2011: mục 4 về max_fragment_length. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6066)
- D. McGrew, E. Rescorla, RFC 5764, *Datagram Transport Layer Security (DTLS) Extension to Establish Keys for the Secure Real-time Transport Protocol (SRTP)*, 2010: mục 4.1 về use_srtp, mục 9 về việc chỉ dùng nó với DTLS. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5764)
- R. Seggelmann, M. Tuexen, M. Williams, RFC 6520, *Transport Layer Security (TLS) and Datagram Transport Layer Security (DTLS) Heartbeat Extension*, 2012: mục 2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6520)
- P. Wouters, H. Tschofenig và cộng sự, RFC 7250, *Using Raw Public Keys in Transport Layer Security (TLS) and Datagram Transport Layer Security (DTLS)*, 2014: mục 3 về client_certificate_type và server_certificate_type. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7250)
- D. Adrian và cộng sự, *Imperfect Forward Secrecy: How Diffie-Hellman Fails in Practice*, ACM CCS 2015: mục 3 tới 3.4 về tấn công Logjam. [weakdh.org](https://weakdh.org/imperfect-forward-secrecy-ccs15.pdf)
- OpenSSL Project, *OpenSSL 3.0.2*, 2022, mã nguồn ở tag openssl-3.0.2: [`ssl/statem/statem.c`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem.c), [`ssl/statem/statem_lib.c`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c), [`ssl/statem/statem_srvr.c`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c), [`ssl/statem/statem_clnt.c`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c), [`ssl/statem/statem_local.h`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_local.h), [`ssl/statem/extensions.c`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions.c), [`ssl/record/ssl3_record.c`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c), [`ssl/record/rec_layer_s3.c`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c), [`ssl/record/record_local.h`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/record_local.h), [`ssl/s3_enc.c`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/s3_enc.c), [`ssl/ssl_local.h`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_local.h), [`ssl/ssl_err.c`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_err.c), [`ssl/t1_lib.c`](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_lib.c), [`include/openssl/ssl.h.in`](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/ssl.h.in), [`providers/implementations/keymgmt/ecx_kmgmt.c`](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/keymgmt/ecx_kmgmt.c), [`apps/lib/s_cb.c`](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/lib/s_cb.c). Bước kiểm HelloRetryRequest thứ hai ở [`ssl/statem/statem_clnt.c` tag openssl-3.0.15](https://github.com/openssl/openssl/blob/openssl-3.0.15/ssl/statem/statem_clnt.c).
- OpenSSL Project, *openssl-s_client(1)* và *openssl-s_server(1)*, OpenSSL 3.0: `-msg`, `-trace`, `-state`, `-keylogfile`, `-max_send_frag`, `-naccept`, `-num_tickets`, `-groups`, `-sigalgs`. [s_client](https://www.openssl.org/docs/man3.0/man1/openssl-s_client.html), [s_server](https://www.openssl.org/docs/man3.0/man1/openssl-s_server.html)
- Ubuntu, *socat(1)*, Ubuntu 22.04 (socat 1.7.4.1): tùy chọn `-t`. [manpages.ubuntu.com](https://manpages.ubuntu.com/manpages/jammy/man1/socat.1.html)
- IANA, *Transport Layer Security (TLS) Parameters*: danh sách loại thông điệp, extension và alert. [iana.org](https://www.iana.org/assignments/tls-parameters/tls-parameters.xhtml)
- Linux kernel v6.8, mã nguồn. [net/sched/sch_api.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_api.c) về việc `tc` tự nạp module của qdisc.
