# Handshake của TLS (TLS handshake)

> Đọc sau [tls.md](../tls.md). Note này đi qua từng thông điệp của handshake TLS 1.3, so sánh với TLS 1.2 trên cùng một đường truyền, rồi xem handshake tốn thêm một RTT khi nào, hỏng ra sao, và tốn bao nhiêu CPU. Cấu trúc từng byte của mỗi thông điệp, cách bên nhận kiểm nó và alert khi sai nằm ở bộ note [message.md](../message/message.md).
>
> Điều đáng ngạc nhiên nhất: chỉ cần client đoán sai nhóm khóa mà server chấp nhận, handshake TLS 1.3 tốn hai RTT thay vì một. Server trả một ServerHello đặc biệt, có random bằng SHA-256 của chuỗi "HelloRetryRequest", và client phải gửi lại ClientHello (mục 4).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, OpenSSL 3.0.2, curl 7.81 và Wireshark 3.6. Số đo CPU lấy trên một nhân hiệu năng (P-core) của Intel Core Ultra 7 165H. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` nếu kernel chưa nạp ([sch_api.c dòng 1266-1278](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_api.c#L1266-L1278)).

## 1. Ý chính cần nắm

> Handshake TLS 1.3 là một lượt đi và về. Client gửi ClientHello kèm khóa ECDHE của nó, đoán trước nhóm khóa server sẽ chọn. Server trả ServerHello kèm khóa ECDHE của server, rồi gửi luôn chứng chỉ, chữ ký và Finished, đã mã hóa bằng khóa vừa tính. Client kiểm, gửi Finished, và gửi được dữ liệu ngay. TLS 1.2 cần hai lượt đi về, và gửi chứng chỉ dạng bản rõ (plaintext).

- **Là gì**: phần đầu của mọi kết nối TLS, nơi hai bên chọn phiên bản và thuật toán, trao đổi khóa, và server chứng minh danh tính, định nghĩa ở RFC 8446 mục 4.
- **Để làm gì**: tạo ra khóa chung mà kẻ ở giữa (man-in-the-middle) không tính được, và gắn khóa đó với danh tính của server, để không ai chen vào giữa được.
- **Vì sao cần hiểu từng thông điệp**: thời gian kết nối, lỗi "handshake failure", chứng chỉ không hợp lệ hay firewall chặn TLS đều xảy ra ở đây. Mỗi thông điệp quyết định một phần của các chuyện đó.

## 2. Các thông điệp

<div align="center">

| Thông điệp | Ai gửi | Bảo vệ bằng | Nội dung chính | Chi tiết |
|:---|:---|:---|:---|:---|
| ClientHello | client | bản rõ | Random 32 byte, các cipher suite, phiên bản, nhóm khóa, khóa ECDHE, tên server, ALPN | [client-hello.md](../message/client-hello/client-hello.md) |
| ServerHello | server | bản rõ | Cipher suite và phiên bản đã chọn, khóa ECDHE của server | [server-hello.md](../message/server-hello/server-hello.md) mục 2 |
| EncryptedExtensions | server | khóa handshake | Các extension không cần cho trao đổi khóa, như ALPN đã chọn | [server-hello.md](../message/server-hello/server-hello.md) mục 6 |
| CertificateRequest | server, nếu cần | khóa handshake | Đòi client gửi chứng chỉ (mTLS) | [server-hello.md](../message/server-hello/server-hello.md) mục 7 |
| Certificate | server | khóa handshake | Chuỗi chứng chỉ: chứng chỉ của server rồi các CA trung gian | [authentication.md](../message/authentication/authentication.md) mục 2 |
| CertificateVerify | server | khóa handshake | Chữ ký trên toàn bộ handshake tới lúc đó, bằng khóa riêng của chứng chỉ | [authentication.md](../message/authentication/authentication.md) mục 3 |
| Finished | server | khóa handshake | HMAC trên toàn bộ handshake tới lúc đó | [authentication.md](../message/authentication/authentication.md) mục 4 |
| Certificate, CertificateVerify | client, nếu được đòi | khóa handshake | Như của server | [authentication.md](../message/authentication/authentication.md) mục 6 |
| Finished | client | khóa handshake | HMAC trên toàn bộ handshake | [authentication.md](../message/authentication/authentication.md) mục 4 |
| NewSessionTicket | server, sau handshake | khóa ứng dụng | Vé để lần sau kết nối nhanh hơn | [resumption.md](../resumption/resumption.md) mục 2 |

</div>

Ba cơ chế buộc các thông điệp lại với nhau:

- **Trao đổi khóa ECDHE.** Client gửi một khóa công khai X25519 32 byte trong extension `key_share`, server gửi khóa của nó trong ServerHello. Mỗi bên kết hợp khóa riêng của mình với khóa công khai của bên kia ra cùng một bí mật. Người đứng giữa đường thấy cả hai khóa công khai nhưng không tính được bí mật đó. Mọi khóa của kết nối sinh ra từ bí mật này ([key-schedule.md](../key-schedule/key-schedule.md)).
- **Bản băm transcript.** Mỗi bên băm mọi thông điệp handshake đã gửi và nhận, theo đúng thứ tự. Một byte của ClientHello bị sửa trên đường là bản băm hai bên lệch nhau. Mỗi bước dùng transcript phủ những thông điệp nào thì xem [message.md](../message/message.md) mục 4.
- **CertificateVerify và Finished.** Server ký lên bản băm transcript bằng khóa riêng của chứng chỉ, chứng minh nó là chủ chứng chỉ và đã thấy đúng ClientHello mà client gửi. Finished là HMAC trên bản băm transcript, chứng minh hai bên có cùng khóa và cùng transcript.

Nhờ trao đổi khóa nằm ngay trong ClientHello và ServerHello, server có khóa từ lúc gửi ServerHello. Mọi thông điệp handshake sau đó, kể cả chứng chỉ, đã được mã hóa ([RFC 8446 mục 1.2](https://www.rfc-editor.org/rfc/rfc8446#section-1.2)).

Hình ClientHello ở [tls.md](../tls.md) mục 4 cho thấy vài trường giữ giá trị cũ: phiên bản 1.0 ở record, 1.2 ở ClientHello, một session ID 32 byte ngẫu nhiên. Server TLS 1.3 còn gửi một record Change Cipher Spec vô nghĩa. Đó là chế độ tương thích middlebox (RFC 8446 phụ lục D.4): firewall và proxy cũ chặn những gì không giống TLS 1.2, nên TLS 1.3 giả dạng một handshake TLS 1.2 tiếp tục phiên cũ. Phiên bản thật nằm trong extension `supported_versions`.

ClientHello của curl dài đúng 512 byte nhờ extension `padding` 174 byte. OpenSSL đệm như vậy vì một số load balancer cũ treo khi nhận ClientHello dài từ 256 tới 511 byte (RFC 7685).

## 3. TLS 1.3 so với TLS 1.2

Lab dưới đây cho server nhận cả TLS 1.2 và 1.3. Laptop tải trang ba lần bằng curl: với mặc định, với TLS 1.2 là tối đa, và với TLS 1.1 là tối đa. Frame và key log của hai lần đầu được lưu để vẽ hình. Lab dùng `office.sh` của [tls.md](../tls.md) mục 3 và `tlsnet.sh` ở dưới.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The TLS of the labs, added to the network of office.sh: 10 ms of delay each
# way between the router and the ISP, so the laptop is 20 ms from the web
# server, and a small PKI made with openssl in /run/tls, all keys ECDSA P-256:
#   Example Root CA        self-signed; the laptop trusts it (root.pem)
#   Example Issuing CA 1   signed by the root
#   www.example.net        signed by the issuing CA, for www.example.net and
#                          example.net
# Labs start with ". ./office.sh; . ./tlsnet.sh" and run the server with
# tls_server, which serves the files of /run/tls/htdocs. The servers stop
# when the lab script exits.
trap 'kill $(jobs -p) 2> /dev/null' EXIT
ip netns exec router tc qdisc add dev eth1 root netem delay 10ms
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms
mkdir -p /run/tls/htdocs
key() { openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out /run/tls/$1.key; }
sign() {                                      # sign NAME ISSUER SUBJECT DAYS EXTENSIONS
    openssl req -new -key /run/tls/$1.key -subj "$3" |
        openssl x509 -req -CA /run/tls/$2.pem -CAkey /run/tls/$2.key -CAcreateserial -days $4 \
            -extfile <(printf "$5") -out /run/tls/$1.pem 2> /dev/null
}
key root
key issuing
key www
openssl req -x509 -new -key /run/tls/root.key -subj "/C=US/O=Example Trust/CN=Example Root CA" -days 3650 \
    -addext 'basicConstraints=critical,CA:TRUE' -addext 'keyUsage=critical,keyCertSign,cRLSign' -out /run/tls/root.pem
sign issuing root "/C=US/O=Example Trust/CN=Example Issuing CA 1" 1825 \
    'basicConstraints=critical,CA:TRUE,pathlen:0\nkeyUsage=critical,keyCertSign,cRLSign\n'
sign www issuing "/CN=www.example.net" 90 \
    'basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:www.example.net,DNS:example.net\n'
ip netns exec laptop ping -c 1 -q 198.51.100.10 > /dev/null   # fill the ARP caches before any capture

tls_server() {                                # tls_server [S_SERVER_OPTIONS]: TLS on port 443 of the web server
    (cd /run/tls/htdocs && exec ip netns exec web openssl s_server -accept 443 -WWW -quiet \
        -cert /run/tls/www.pem -key /run/tls/www.key -cert_chain /run/tls/issuing.pem "$@") > /run/tls/server.log 2>&1 &
    server=$!
    until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
}
tls_stop() {                                  # stop the server of tls_server
    kill $server
    wait $server || true
}
https() {                                     # https URL [CURL_OPTIONS]: curl on the laptop, trusting the lab root
    ip netns exec laptop curl -s --cacert /run/tls/root.pem --resolve www.example.net:443:198.51.100.10 "$@"
}
```

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The server accepts
# TLS 1.2 and 1.3. The laptop fetches the page with curl three times: with
# its defaults, with TLS 1.2 at most, and with TLS 1.1 at most. Frames of the
# TLS 1.3 and TLS 1.2 fetches are saved in tls13.pcap and tls12.pcap, their
# secrets in tls13.keys and tls12.keys. Needs no root:
#   unshare --user --map-root-user --net --mount bash versions.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
tls_server
fetch() {                                     # fetch CURL_OPTIONS: what was agreed, how long the handshake took
    https https://www.example.net/index.html -o /dev/null -v -w 'handshake %{time_appconnect}\n' "$@" 2>&1 |
        sed -n -e 's/^\* SSL connection using /   /p' -e 's/^\* error:[^:]*:SSL routines::/   error: /p' \
            -e 's/^handshake \(.*\)/\1/p' | LC_ALL=C awk '/^[0-9.]+$/ { if ($1 > 0) printf "   handshake done after %.1f ms\n", $1 * 1000; next } { print }'
}
echo "== curl, defaults"
./capture laptop:eth0 1000 tls13.pcap & capture=$!
sleep 0.2
SSLKEYLOGFILE=tls13.keys fetch
wait $capture
echo "== curl --tls-max 1.2"
./capture laptop:eth0 1000 tls12.pcap & capture=$!
sleep 0.2
SSLKEYLOGFILE=tls12.keys fetch --tls-max 1.2
wait $capture
echo "== curl --tlsv1.1 --tls-max 1.1"
fetch --tlsv1.1 --tls-max 1.1
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash versions.sh
# -> == curl, defaults
# ->    TLSv1.3 / TLS_AES_256_GCM_SHA384
# ->    handshake done after 47.2 ms
# -> == curl --tls-max 1.2
# ->    TLSv1.2 / ECDHE-ECDSA-AES256-GCM-SHA384
# ->    handshake done after 66.7 ms
# -> == curl --tlsv1.1 --tls-max 1.1
# ->    error: no protocols available
```

</details>

Hình dưới vẽ lại hai capture đầu, mỗi mũi tên là một segment TCP:

<p align="center">
  <img src="images/handshake_flights.svg" alt="Hai sơ đồ thời gian, laptop bên trái, web server bên phải, trục dọc từ 0 tới 90 ms. TLS 1.3: SYN, SYN-ACK, rồi ClientHello bản rõ ở khoảng 23 ms; server trả một segment ServerHello, EE, Certificate, CV, Finished, phần sau ServerHello mã hóa bằng khóa handshake, tới laptop ở khoảng 44 ms; laptop gửi Finished rồi GET; server trả hai NewSessionTicket và 200 ok bằng khóa ứng dụng; trang về tới laptop ở 67.3 ms. TLS 1.2: sau ClientHello, server trả ServerHello, Certificate, ServerKeyExchange, ServerHelloDone đều bản rõ; laptop gửi ClientKeyExchange, CCS, Finished; server trả CCS, Finished ở khoảng 66 ms; lúc đó laptop mới gửi GET; trang về tới laptop ở 87.0 ms. ACK thuần vẽ nét đứt">
</p>

- **TLS 1.2 tốn thêm một RTT.** Trong TLS 1.2, client chỉ gửi khóa ECDHE sau khi nhận ServerKeyExchange, rồi phải chờ Finished của server mới gửi được dữ liệu. Handshake xong ở 66.7 ms thay vì 47.2 ms, và trang về chậm hơn đúng 19.7 ms. Byte của ServerKeyExchange, ServerHelloDone và ClientKeyExchange ở [message.md](../message/message.md) mục 8.
- **TLS 1.2 gửi chứng chỉ dạng bản rõ.** Ai đứng giữa đường cũng đọc được chứng chỉ, tức biết chắc website nào đang được truy cập.
- **TLS 1.1 không ra khỏi laptop.** OpenSSL của Ubuntu 22.04 chạy ở security level 2, và Ubuntu đổi nghĩa level 2 để cấm mọi phiên bản dưới TLS 1.2. curl báo `no protocols available` mà không gửi gì.

> Trong capture TLS 1.2, 8 byte cuối của random trong ServerHello là `44 4F 57 4E 47 52 44 01`, tức "DOWNGRD" và một byte 1. Server hỗ trợ TLS 1.3 mà phải chọn 1.2 thì đặt đúng 8 byte này (RFC 8446 mục 4.1.3). Random của server nằm trong phần được ký của handshake 1.2. Nếu kẻ ở giữa xóa TLS 1.3 khỏi ClientHello để ép xuống 1.2, client hỗ trợ 1.3 thấy 8 byte này và hủy kết nối.

## 4. HelloRetryRequest

Client chỉ gửi khóa ECDHE cho một hai nhóm khóa mà nó đoán server sẽ chọn. Gửi khóa cho mọi nhóm thì ClientHello quá lớn, nhất là với các nhóm hậu lượng tử có khóa công khai hơn 1000 byte. Nếu server không nhận nhóm nào trong `key_share`, nó trả HelloRetryRequest, nói nhóm mà nó muốn, và client gửi lại ClientHello.

Lab dưới đây cho server chỉ nhận X25519. curl chỉ gửi khóa cho nhóm đầu tiên trong danh sách của nó: lần đầu là X25519, lần sau là P-256.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The server accepts only
# X25519 for key exchange. curl sends a key share for the first group of its
# list only: X25519 first, then P-256 first. Frames of the second fetch are
# saved in hrr.pcap, its secrets in hrr.keys. Needs no root:
#   unshare --user --map-root-user --net --mount bash hrr.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
tls_server -groups X25519
fetch() {                                     # fetch CURL_OPTIONS: handshake time
    https https://www.example.net/index.html -o /dev/null -w '%{time_appconnect}\n' "$@" |
        LC_ALL=C awk '{ printf "   handshake done after %.1f ms\n", $1 * 1000 }'
}
echo "== curl --curves X25519:P-256"
fetch --curves X25519:P-256
echo "== curl --curves P-256:X25519"
./capture laptop:eth0 1000 hrr.pcap & capture=$!
sleep 0.2
SSLKEYLOGFILE=hrr.keys fetch --curves P-256:X25519
wait $capture
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash hrr.sh
# -> == curl --curves X25519:P-256
# ->    handshake done after 46.1 ms
# -> == curl --curves P-256:X25519
# ->    handshake done after 66.4 ms
```

</details>

<p align="center">
  <img src="images/handshake_hrr.svg" alt="Cửa sổ Wireshark mở hrr.pcap có key log, filter tls || http, thời gian tính từ frame 6. Frame 6 Client Hello 583 byte. Frame 8 ở giây 0.020 từ server: Hello Retry Request, Change Cipher Spec. Frame 10 ở giây 0.0204 từ laptop: Change Cipher Spec, Client Hello 589 byte. Frame 11 ở giây 0.041: Server Hello, Encrypted Extensions, Certificate, Certificate Verify, Finished. Frame 12 Finished, frame 13 GET /index.html, frame 14 và 15 New Session Ticket, frame 16 HTTP/1.0 200 ok ở giây 0.063, frame 17 và 19 Alert Close Notify">
</p>

- **HelloRetryRequest tốn đúng một RTT.** Handshake xong ở 66.4 ms thay vì 46.1 ms. Trong capture, ServerHello thật tới 40.9 ms sau ClientHello đầu, thay vì khoảng 20 ms.
- **HelloRetryRequest là một ServerHello có random cố định.** Random của frame 8 là `cf21ad74...e2c8a8339c`, đúng bằng SHA-256 của chuỗi "HelloRetryRequest" (RFC 8446 mục 4.1.3). Middlebox cũ thấy một ServerHello bình thường, còn client TLS 1.3 nhận ra đây là yêu cầu gửi lại. Cấu trúc trên dây, cookie và các ca client từ chối HelloRetryRequest ở [server-hello.md](../message/server-hello/server-hello.md) mục 4.
- **ClientHello thứ hai giữ nguyên random** và chỉ đổi `key_share` sang X25519. Transcript của handshake bắt đầu bằng hash của ClientHello đầu, gói trong thông điệp `message_hash`, rồi tới HelloRetryRequest và ClientHello thứ hai ([message.md](../message/message.md) mục 4).

Danh sách nhóm của client nên đặt nhóm phổ biến nhất lên đầu, hiện là X25519. Server nên nhận nhóm mà đa số client gửi khóa sẵn. Một cấu hình server chỉ nhận P-384 làm mọi client mặc định tốn thêm một RTT, hoặc hỏng hẳn nếu client không có P-384 (mục 5).

## 5. Khi handshake hỏng

Handshake hỏng thì một bên gửi alert rồi đóng kết nối. Alert là thông điệp 2 byte: mức độ (level, 1 là warning, 2 là fatal), rồi mã alert (description). Alert đi trong một record riêng, bằng khóa gửi (sending key) hiện tại của bên gửi ([message.md](../message/message.md) mục 7.1). Bên gửi chưa mã hóa chiều gửi thì đó là record bản rõ loại 21 (byte `15`). Bên gửi đã đổi khóa gửi sang khóa handshake hay khóa ứng dụng thì đó là record mã hóa. Header của record mã hóa ghi loại 23 (byte `17`), còn loại thật 21 nằm trong phần mã hóa ([record.md](../record/record.md) mục 2). Alert không phải thông điệp handshake, nên câu ở mục 2 về các thông điệp sau ServerHello không áp cho nó.

Lab dưới đây chạy bảy ca, mỗi ca một kết nối:

1. Client không tin Example Root CA.
2. Chứng chỉ server chỉ dùng cho xác thực client.
3. `s_client` kiểm một tên khác tên trong chứng chỉ, với `-verify_return_error`.
4. Như ca 3, nhưng không có `-verify_return_error`.
5. curl truy cập server bằng địa chỉ IP (`https://198.51.100.10/`).
6. Client tối đa TLS 1.2, server chỉ nhận TLS 1.3.
7. Hai bên không có nhóm khóa chung.

Năm ca hỏng trong handshake. Ở ca 4 và ca 5, handshake xong rồi client mới đóng kết nối. curl 7.81 chỉ kiểm tên server sau khi handshake xong. Vì vậy ca 3 và ca 4 dùng `openssl s_client -verify_hostname`, kiểm tên ngay trong handshake. Với mỗi ca dùng curl, lab in các alert curl gửi (OUT) hay nhận (IN), dòng `SSL connection using` nếu handshake xong, rồi mã thoát (exit code) và lỗi của curl. Với ca dùng `s_client`, lab in lỗi kiểm chứng chỉ, lỗi OpenSSL nếu có, và mã thoát của `s_client`. Server chạy với `-msg` và in từng phần của mỗi record nó nhận (`<<<`) hay gửi (`>>>`). Dòng `<<<` hay `>>>` ghi phiên bản, tên phần và độ dài, dòng sau là các byte của phần đó. Lab chỉ giữ các record chở alert: record server nhận ở năm ca đầu, record server gửi ở hai ca cuối. `RecordHeader` là 5 byte header record, `InnerContent` là byte loại thật trong record mã hóa, `Alert` là 2 byte alert. Dòng `RecordHeader` ghi TLS 1.2 vì header record mang `03 03` ở mọi record trừ record chở ClientHello đầu ([RFC 8446 mục 5.1](https://www.rfc-editor.org/rfc/rfc8446#section-5.1)).

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. Seven cases, one
# connection each; five fail in the handshake. For a curl case the lab prints
# the alerts curl sent (OUT) or received (IN), the "SSL connection using" line
# if the handshake finished, and curl's exit code and error; for an s_client
# case, the verify error and the result s_client reports. The cases: a client
# that does not trust Example Root CA, a server certificate made for client
# authentication only, a client that checks another server name during the
# handshake (s_client, with and without -verify_return_error), curl fetching
# from the server by its IP address (the handshake succeeds, then curl closes
# the connection), a client limited to TLS 1.2 against a server limited to
# TLS 1.3, and no key exchange group in common. The server logs with -msg, and
# the lab prints the records that carried an alert: the ones the server
# received (<<<), or in the last two cases the ones it sent (>>>). Needs no
# root:
#   unshare --user --map-root-user --net --mount bash alerts.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
key clientonly
sign clientonly issuing "/CN=www.example.net" 90 \
    'basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=clientAuth\nsubjectAltName=DNS:www.example.net\n'
fail() {                                      # fail URL CURL_OPTIONS: alerts, handshake done, exit code and error
    local out=$(ip netns exec laptop curl -sS -v -o /dev/null --resolve www.example.net:443:198.51.100.10 "$@" 2>&1)
    echo "$out" | sed -n -e 's/^\* \(TLSv1.[23] ([A-Z]*), TLS alert, .*\) ([0-9]*):$/   alert \1/p' \
        -e 's/^\* \(SSL connection using .*\)/   \1/p' -e 's/^curl: (\([0-9]*\)) \(.*\)/   curl exit \1: \2/p'
}
records() {                                   # records DIR: the records of the alerts that the logged server
                                              # received (DIR <<<) or sent (DIR >>>)
    awk -v dir="$1" '$1 == dir && /RecordHeader/ { getline h; hdr = $0 "\n" h; inner = ""; next }
         $1 == dir && /InnerContent/ { getline b; inner = $0 "\n" b "\n"; next }
         $1 == dir && /Alert/ { getline a; printf "%s\n%s%s\n%s\n", hdr, inner, $0, a }' /run/tls/server.msg |
        sed 's/^/   server: /'
}
logged() {                                    # logged DIR URL [S_SERVER_OPTIONS]: one curl connection (options
                                              # in CURL_OPTIONS) to s_server -msg; then the alert records
    tls_server -naccept 1 -msg -msgfile /run/tls/server.msg "${@:3}"
    fail $2 ${CURL_OPTIONS:-}
    wait $server || true                      # -naccept 1: s_server exits after this connection
    records $1
}
checked() {                                   # checked [S_CLIENT_OPTIONS]: s_client checks another name; its
                                              # errors and exit code, then the alert records the server received
    tls_server -naccept 1 -msg -msgfile /run/tls/server.msg
    local out code=0
    out=$(ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile /run/tls/root.pem -verify_hostname other.example.net "$@" < /dev/null 2>&1) || code=$?
    echo "$out" | sed -n -e 's/^\(verify error:num=[0-9]*:.*\)/   s_client \1/p' \
        -e 's/^[0-9A-F]*:\(error:.*\)/   s_client \1/p' -e 's/^ *\(Verify return code: .*\)/   s_client \1/p'
    echo "   s_client exit $code"
    wait $server || true
    records '<<<'
}
echo "== root CA not trusted"
logged '<<<' https://www.example.net/index.html
echo "== server certificate for client authentication only"
CURL_OPTIONS="--cacert /run/tls/root.pem" logged '<<<' https://www.example.net/index.html \
    -cert /run/tls/clientonly.pem -key /run/tls/clientonly.key
echo "== another name checked during the handshake (s_client -verify_return_error)"
checked -verify_return_error
echo "== the same check without -verify_return_error"
checked
echo "== fetched by IP address"
CURL_OPTIONS="--cacert /run/tls/root.pem" logged '<<<' https://198.51.100.10/index.html
echo "== client TLS 1.2 at most, server TLS 1.3 only"
CURL_OPTIONS="--cacert /run/tls/root.pem --tls-max 1.2" logged '>>>' https://www.example.net/index.html -tls1_3
echo "== client X25519 only, server P-384 only"
CURL_OPTIONS="--cacert /run/tls/root.pem --curves X25519" logged '>>>' https://www.example.net/index.html \
    -groups P-384
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash alerts.sh
# -> == root CA not trusted
# ->    alert TLSv1.3 (OUT), TLS alert, unknown CA
# ->    curl exit 60: SSL certificate problem: unable to get local issuer certificate
# ->    server: <<< TLS 1.2, RecordHeader [length 0005]
# ->    server:     15 03 03 00 02
# ->    server: <<< TLS 1.3, Alert [length 0002], fatal unknown_ca
# ->    server:     02 30
# -> == server certificate for client authentication only
# ->    alert TLSv1.3 (OUT), TLS alert, unsupported certificate
# ->    curl exit 60: SSL certificate problem: unsupported certificate purpose
# ->    server: <<< TLS 1.2, RecordHeader [length 0005]
# ->    server:     15 03 03 00 02
# ->    server: <<< TLS 1.3, Alert [length 0002], fatal unsupported_certificate
# ->    server:     02 2b
# -> == another name checked during the handshake (s_client -verify_return_error)
# ->    s_client verify error:num=62:hostname mismatch
# ->    s_client error:0A000086:SSL routines:tls_post_process_server_certificate:certificate verify failed:../ssl/statem/statem_clnt.c:1883:
# ->    s_client Verify return code: 62 (hostname mismatch)
# ->    s_client exit 1
# ->    server: <<< TLS 1.2, RecordHeader [length 0005]
# ->    server:     15 03 03 00 02
# ->    server: <<< TLS 1.3, Alert [length 0002], fatal bad_certificate
# ->    server:     02 2a
# -> == the same check without -verify_return_error
# ->    s_client verify error:num=62:hostname mismatch
# ->    s_client Verify return code: 62 (hostname mismatch)
# ->    s_client exit 0
# ->    server: <<< TLS 1.2, RecordHeader [length 0005]
# ->    server:     17 03 03 00 13
# ->    server: <<< TLS 1.3, InnerContent [length 0001]
# ->    server:     15
# ->    server: <<< TLS 1.3, Alert [length 0002], warning close_notify
# ->    server:     01 00
# -> == fetched by IP address
# ->    SSL connection using TLSv1.3 / TLS_AES_256_GCM_SHA384
# ->    alert TLSv1.3 (OUT), TLS alert, close notify
# ->    curl exit 60: SSL: no alternative certificate subject name matches target host name '198.51.100.10'
# ->    server: <<< TLS 1.2, RecordHeader [length 0005]
# ->    server:     17 03 03 00 13
# ->    server: <<< TLS 1.3, InnerContent [length 0001]
# ->    server:     15
# ->    server: <<< TLS 1.3, Alert [length 0002], warning close_notify
# ->    server:     01 00
# -> == client TLS 1.2 at most, server TLS 1.3 only
# ->    alert TLSv1.2 (IN), TLS alert, protocol version
# ->    curl exit 35: error:0A00042E:SSL routines::tlsv1 alert protocol version
# ->    server: >>> TLS 1.2, RecordHeader [length 0005]
# ->    server:     15 03 03 00 02
# ->    server: >>> TLS 1.2, Alert [length 0002], fatal protocol_version
# ->    server:     02 46
# -> == client X25519 only, server P-384 only
# ->    alert TLSv1.3 (IN), TLS alert, handshake failure
# ->    curl exit 35: error:0A000410:SSL routines::sslv3 alert handshake failure
# ->    server: >>> TLS 1.2, RecordHeader [length 0005]
# ->    server:     15 03 03 00 02
# ->    server: >>> TLS 1.3, Alert [length 0002], fatal handshake_failure
# ->    server:     02 28
```

</details>

<div align="center">

| Ca | Ai phát hiện | Alert | Mã thoát và lỗi ở client |
|:---|:---|:---|:---|
| 1. Client không tin Example Root CA | client | `unknown_ca` (48) | curl 60, `unable to get local issuer certificate` |
| 2. Chứng chỉ server chỉ dùng cho xác thực client | client | `unsupported_certificate` (43) | curl 60, `unsupported certificate purpose` |
| 3. `s_client -verify_return_error`, tên sai | client | `bad_certificate` (42) | `s_client` 1, lỗi 62 `hostname mismatch` |
| 4. Như ca 3, không có `-verify_return_error` | client, bỏ qua lỗi | `close_notify` sau handshake | `s_client` 0, `Verify return code: 62` |
| 5. curl truy cập bằng địa chỉ IP | client, sau handshake | `close_notify` | curl 60, `no alternative certificate subject name matches` |
| 6. Client tối đa TLS 1.2, server chỉ TLS 1.3 | server | `protocol_version` (70) | curl 35, `tlsv1 alert protocol version` |
| 7. Không có nhóm khóa chung | server | `handshake_failure` (40) | curl 35, `sslv3 alert handshake failure` |

</div>

Mã alert trong bảng theo [RFC 8446 mục 6](https://www.rfc-editor.org/rfc/rfc8446#section-6). Trong bảy ca này, curl thoát với mã 60 khi chính nó không chấp nhận chứng chỉ của server, trong hay sau handshake. Nó thoát với mã 35 khi nhận một alert lúc handshake chưa xong. Quy tắc đầy đủ của curl 7.81 nằm ở [lib/vtls/openssl.c dòng 3366-3399](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L3366-L3399). Lỗi kiểm chuỗi cho 60. Alert `certificate_expired` nhận được cũng cho 60, dù đó là server từ chối chứng chỉ của client. Alert `certificate_required` cho 58, mọi lỗi khác của handshake cho 35. Alert tới sau khi handshake phía client đã xong chỉ hiện ở lần đọc sau, với mã 56 ([certificate.md](../certificate/certificate.md) mục 8).

Lỗi OpenSSL có dạng `error:<mã>:<thư viện>:<hàm>:<lý do>` ([err.c dòng 538](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/err/err.c#L538)). curl dùng `ERR_error_string_n`, hàm để trống tên hàm ([dòng 546-548](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/err/err.c#L546-L548)), nên lỗi của curl có `::`. `s_client` in đủ tên hàm, rồi thêm file và dòng nơi lỗi được ghi. Mã 8 chữ số hex là mã thư viện dịch trái 23 bit, OR với mã lý do (reason code) ([err.h.in dòng 280-282](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/err.h.in#L280-L282)). Thư viện SSL có mã 20 ([dòng 89](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/err.h.in#L89)), và 20 dịch trái 23 bit là `0x0A000000`. Vì vậy mọi lỗi SSL bắt đầu bằng `0A`. Khi nhận một alert, OpenSSL đặt mã lý do bằng 1000 (`SSL_AD_REASON_OFFSET`, [ssl.h.in dòng 1128](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/ssl.h.in#L1128)) cộng mã alert ([rec_layer_s3.c dòng 1584-1586](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L1584-L1586)). `0A00042E` ở ca 6 vì vậy mang mã lý do `0x42E` = 1070, tức alert 70. `0A000410` ở ca 7 mang `0x410` = 1040, tức alert 40. Tiền tố `sslv3`, `tlsv1` hay `tlsv13` trước tên alert là một phần của chuỗi lý do cố định ([ssl_err.c dòng 400-401](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_err.c#L400-L401), [dòng 438-439](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_err.c#L438-L439), [dòng 460-461](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_err.c#L460-L461)). Nó không phải phiên bản của kết nối: alert TLS 1.2 ở ca 6 in `tlsv1`, alert TLS 1.3 ở ca 7 in `sslv3`.

- **Alert chỉ cho biết nhóm lỗi.** Lý do chi tiết là mã lỗi kiểm chuỗi (verify error) của OpenSSL, và chỉ client có nó. curl in mô tả của mã đó, như `unable to get local issuer certificate`, còn server chỉ thấy mã alert. Client OpenSSL đổi mã lỗi kiểm chuỗi sang mã alert bằng một bảng cố định, tóm tắt ở cuối mục này.
- **Client chỉ gửi alert khi chế độ kiểm khác `SSL_VERIFY_NONE`.** Kiểm chuỗi hỏng mà chế độ kiểm (verify mode) là `SSL_VERIFY_NONE` thì client đi tiếp ([statem_clnt.c dòng 1882-1886](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1882-L1886)). Dòng lỗi của ca 3 chỉ đúng chỗ này: `statem_clnt.c:1883`. `s_client` mặc định dùng `SSL_VERIFY_NONE` ([s_client.c dòng 822](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_client.c#L822)). Callback kiểm của nó in lỗi rồi bỏ qua, trừ khi có `-verify_return_error` ([s_cb.c dòng 65-71](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/lib/s_cb.c#L65-L71)). Cờ này bật `SSL_VERIFY_PEER` và bắt callback trả lỗi ([s_client.c dòng 1042-1044](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_client.c#L1042-L1044)). Vì vậy ca 3 gửi `bad_certificate`, còn ca 4 xong handshake rồi đóng kết nối bằng `close_notify`. curl đặt `SSL_VERIFY_PEER` và không có callback, nên dừng ở lỗi đầu tiên ([openssl.c dòng 3188-3189](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L3188-L3189)).
- **Alert kiểm chuỗi của client là bản rõ.** Ở ca 1-3, log của server ghi header record `15 03 03 00 02`: record loại 21, không phải record mã hóa loại 23. Người đứng giữa đường vì vậy đọc được mã alert. Client OpenSSL kiểm chuỗi ngay khi nhận Certificate của server ([statem_clnt.c dòng 1864-1886](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1864-L1886)). Lúc đó nó đã đổi khóa nhận (receiving key) sang khóa handshake ([dòng 1692-1698](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L1692-L1698)), nhưng chưa đổi khóa gửi. Khóa gửi chỉ đổi khi client gửi Certificate hay Finished của nó ([dòng 3514-3517](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c#L3514-L3517), [statem_lib.c dòng 578-582](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L578-L582)). Server OpenSSL tạm nhận alert bản rõ trong khoảng này, nên log của nó có `fatal unknown_ca` ([message.md](../message/message.md) mục 7.1). Ngoài khoảng đó, alert bản rõ bị trả `unexpected_message` ở tầng record ([ssl3_record.c dòng 364-374](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c#L364-L374)).
- **RFC cho phép alert bản rõ này, nhưng khuyên tránh.** [RFC 8446 phụ lục A.1](https://www.rfc-editor.org/rfc/rfc8446#appendix-A.1) thừa nhận rằng alert về một thông điệp sau ServerHello có thể đi dạng bản rõ. Nó cũng có thể đi bằng khóa 0-RTT, nếu client đang gửi dữ liệu 0-RTT ([resumption.md](../resumption/resumption.md) mục 4). RFC khuyên client đổi sang khóa handshake trước khi gửi alert đó, nếu được (SHOULD). Client làm theo khuyến nghị này thì gửi alert đã mã hóa. OpenSSL 3.0.2 không làm vậy. Nó chọn loại record ở [rec_layer_s3.c dòng 864-870](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c#L864-L870): đã có khóa gửi thì alert đi trong record mã hóa. Ngoại lệ là lúc khóa gửi của client còn là khóa 0-RTT: alert khi đó vẫn đi bản rõ ([tls13_enc.c dòng 685-688](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c#L685-L688)). Lab chỉ chạy handshake không có 0-RTT.
- **curl 7.81 kiểm tên server sau handshake.** Ở ca 5, chuỗi chứng chỉ hợp lệ nên handshake thành công. Output có dòng `SSL connection using TLSv1.3 / TLS_AES_256_GCM_SHA384`, dòng curl in khi handshake xong ([curl lib/vtls/openssl.c dòng 3426-3433](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L3426-L3433)). Sau đó curl mới so tên với chứng chỉ ([dòng 4077-4078](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L4077-L4078), [dòng 3933](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L3933)). Chứng chỉ của lab không có mục IP Address nào ([certificate.md](../certificate/certificate.md) mục 5), nên tên không khớp, và curl báo lỗi 60 ([dòng 1790-1794](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L1790-L1794)). Rồi curl đóng kết nối bình thường bằng `close_notify` ([dòng 1449](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L1449)). Lúc đó curl đã có khóa ứng dụng, nên alert này đi trong một record mã hóa có header `17 03 03 00 13`. Độ dài `00 13` là 19 byte: 2 byte alert, 1 byte loại thật `15` và 16 byte tag ([record.md](../record/record.md) mục 2). Ca 4 cho đúng record này.
- **Lỗi thỏa thuận do server phát hiện ngay sau ClientHello.** Ở ca 6 và 7, server chưa có khóa nào, nên alert của nó là bản rõ: `15 03 03 00 02`, rồi `02 46` (70) hay `02 28` (40). Client tối đa TLS 1.2 không gửi extension `supported_versions` ([extensions_clnt.c dòng 539-540](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c#L539-L540), lab ở [server-hello.md](../message/server-hello/server-hello.md) mục 3). Thiếu extension này mà server chỉ có phiên bản cao hơn `legacy_version` của ClientHello thì [RFC 8446 phụ lục D.2](https://www.rfc-editor.org/rfc/rfc8446#appendix-D.2) bắt server gửi `protocol_version`. Trước khi gửi alert đó, server OpenSSL lấy `legacy_version` của client làm phiên bản kết nối, nên log ghi `TLS 1.2, Alert` ([statem_srvr.c dòng 1652-1655](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L1652-L1655)). Không có nhóm chung thì [RFC 8446 mục 4.1.1](https://www.rfc-editor.org/rfc/rfc8446#section-4.1.1) cho chọn `handshake_failure` hay `insufficient_security`. OpenSSL chọn `handshake_failure` ([server-hello.md](../message/server-hello/server-hello.md) mục 3).

Client OpenSSL 3.0.2 đổi 40 mã lỗi kiểm chuỗi sang 8 alert theo bảng dưới ([statem_lib.c dòng 1350-1404](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c#L1350-L1404)). Mã không có trong bảng thành `certificate_unknown` (46).

<div align="center">

| Alert | Số mã lỗi kiểm chuỗi | Ví dụ |
|:---|---:|:---|
| `bad_certificate` (42) | 19 | chứng chỉ chưa có hiệu lực (`certificate is not yet valid`), sai tên khi OpenSSL tự kiểm tên (lỗi 62, ca 3) |
| `unknown_ca` (48) | 10 | chuỗi không dẫn tới root nào client tin (ca 1) |
| `internal_error` (80) | 4 | hết bộ nhớ, lỗi khi tra kho chứng chỉ |
| `decrypt_error` (51) | 2 | chữ ký trên chứng chỉ hay trên CRL sai |
| `certificate_expired` (45) | 2 | chứng chỉ hay CRL hết hạn |
| `unsupported_certificate` (43) | 1 | sai mục đích sử dụng (ca 2) |
| `certificate_revoked` (44) | 1 | chứng chỉ bị thu hồi |
| `handshake_failure` (40) | 1 | ứng dụng từ chối chứng chỉ |

</div>

Trong TLS 1.3, mọi alert trừ `close_notify` và `user_canceled` đều là alert lỗi (error alert), và kết nối đóng ngay ([RFC 8446 mục 6](https://www.rfc-editor.org/rfc/rfc8446#section-6)). Alert lỗi luôn gửi với mức fatal ([RFC 8446 mục 6.2](https://www.rfc-editor.org/rfc/rfc8446#section-6.2)), nên TLS 1.3 không còn alert lỗi mức warning như TLS 1.2. `close_notify` ở ca 4 và ca 5 vẫn mang mức warning (`01 00`), vì nó là alert đóng kết nối (closure alert), không phải alert lỗi. Bảng các alert, kèm lab cho từng mã, ở [message.md](../message/message.md) mục 7.

## 6. Chi phí CPU

Một handshake đầy đủ tốn hai loại phép tính bất đối xứng. Server tính một lần ECDHE và ký một lần CertificateVerify. Client tính một lần ECDHE và kiểm vài chữ ký: CertificateVerify, rồi chữ ký trên từng chứng chỉ của chuỗi ([certificate.md](../certificate/certificate.md) mục 3). Lệnh dưới đây đo tốc độ các phép tính đó trên một nhân:

<details>
<summary>Output</summary>

```bash
taskset -c 2 openssl speed -seconds 2 ecdsap256 rsa2048 ecdhx25519 ecdhp256 2>/dev/null | tail -7
# ->                   sign    verify    sign/s verify/s
# -> rsa 2048 bits 0.000454s 0.000013s   2205.0  74644.5
# ->                               sign    verify    sign/s verify/s
# ->  256 bits ecdsa (nistp256)   0.0000s   0.0001s  59804.5  18584.0
# ->                               op      op/s
# ->  256 bits ecdh (nistp256)   0.0000s  24200.5
# ->  253 bits ecdh (X25519)   0.0000s  40123.5
```

</details>

<div align="center">

| Phép tính | Mỗi giây trên một nhân | Ai làm trong handshake |
|:---|---:|:---|
| Ký RSA 2048 bit | 2205 | Server có chứng chỉ RSA |
| Kiểm chữ ký RSA 2048 bit | 74645 | Client |
| Ký ECDSA P-256 | 59805 | Server có chứng chỉ ECDSA |
| Kiểm chữ ký ECDSA P-256 | 18584 | Client |
| ECDH X25519 | 40124 | Cả hai |
| ECDH P-256 | 24201 | Cả hai |

</div>

- **Chứng chỉ RSA làm server chậm hơn 27 lần.** Mỗi handshake đầy đủ cần một chữ ký: 0.45 ms với RSA 2048, 0.017 ms với ECDSA P-256. Một nhân chỉ ký được khoảng 2200 handshake RSA mỗi giây.
- **ECDSA dồn phần việc sang client.** Kiểm chữ ký ECDSA chậm hơn kiểm RSA 4 lần, nhưng vẫn dưới 0.06 ms, không đáng kể với client.
- **Resumption bỏ được chữ ký.** Kết nối nối lại bằng PSK không gửi chứng chỉ và không ký, nên server đỡ phần đắt nhất ([resumption.md](../resumption/resumption.md) mục 3).

Bảng trên đo phép ký khi chương trình ký liên tục. Server thật thường ký lẻ: mỗi kết nối một chữ ký, sau một lúc rảnh. Chữ ký đầu tiên còn dùng khóa vừa nạp. Ở lab của [authentication.md](../message/authentication/authentication.md) mục 2.4, server ký RSA-4096 cho mỗi kết nối hết 8.51 ms. Đó là trung vị của 5 lần tải, gấp khoảng 2.6 lần con số của `openssl speed` cho cùng loại khóa ở dưới.

Chương trình dưới đây tìm lý do. Nó ký bằng một khóa RSA-4096 trên CPU 2, như server của lab đó. Có ba điều kiện: sau 200 ms ngủ, giống server rảnh chờ ClientHello tiếp theo; sau 200 ms vòng lặp bận; và ký liên tục không nghỉ. Ngay trước mỗi chữ ký, chương trình đo thời gian một vòng lặp số nguyên cố định. Vòng lặp có 25000 lần lặp, mỗi lần một phép nhân rồi một phép cộng trên kết quả của lần trước. Nó chỉ dùng ALU và thanh ghi, nên thời gian của nó tỉ lệ nghịch với xung nhịp của nhân CPU (core) lúc đó.

Ở hai điều kiện có 200 ms chờ, chương trình đọc khóa từ file năm lần và ký bốn lần với mỗi bản khóa. Chữ ký đầu tiên sau mỗi lần đọc khóa được tính riêng, vì server của lab trên cũng chỉ ký một lần với khóa nó vừa nạp. Với điều kiện vòng lặp bận, chương trình còn đo riêng việc OpenSSL chỉ làm ở chữ ký đầu. Script đi kèm chạy chương trình rồi `openssl speed rsa4096` trên CPU 2. Trước đó, nó in các thông tin về CPU mà số đo phụ thuộc. Sau đó, nó in load average và phần trăm thời gian CPU 1 bận. CPU 1 là luồng phần cứng (hardware thread) còn lại của nhân chứa CPU 2, nên việc chạy trên CPU 1 có thể làm chậm CPU 2.

<details>
<summary>Code</summary>

```cpp
// The time of an RSA-4096 CertificateVerify signature (RSA-PSS with SHA-256
// over 146 bytes, as in TLS 1.3 with SHA-384) in three states of the core,
// and, right before each signature, the time of a fixed integer loop: 25000
// steps, each a multiplication then an addition on the result of the step
// before, which shows how fast the core runs at that moment. The key is read
// five times from the PEM file given, as a new server process reads its key,
// and each copy signs four times, each time after 200 ms of sleep, like a
// server waiting for the next ClientHello. Five more copies do the same
// after 200 ms of busy looping instead; for each of them the program also
// times the values OpenSSL computes at the first private-key operation and
// keeps in the key: the Montgomery contexts of n, p and q, and the blinding.
// Last, one copy signs ten times back to back, as openssl speed does; the
// first of the ten is not counted. Prints the median (min-max) of each case,
// the first signature of each copy apart.
//   g++ -std=c++17 -O2 -Wall -Wextra sign.cpp -o sign -lcrypto
//   taskset -c 2 ./sign rsa.key
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

using std::chrono::steady_clock;

static double ms_since(steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(steady_clock::now() - start).count();
}

static double loop_ms() {                             // 25000 dependent multiply-adds
    volatile uint64_t seed = 1;
    auto start = steady_clock::now();
    uint64_t x = seed;
    for (int i = 0; i < 25000; i++) x = x * 6364136223846793005u + 1442695040888963407u;
    seed = x;
    return ms_since(start);
}

static double sign_ms(EVP_PKEY* key) {                // RSA-PSS, SHA-256, MGF1 with SHA-256, 32-byte salt
    unsigned char content[146] = {0}, sig[512];
    size_t len = sizeof sig;
    auto start = steady_clock::now();
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    EVP_PKEY_CTX* pctx = nullptr;
    EVP_DigestSignInit(ctx, &pctx, EVP_sha256(), nullptr, key);
    EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING);
    EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST);
    EVP_DigestSign(ctx, sig, &len, content, sizeof content);
    EVP_MD_CTX_free(ctx);
    return ms_since(start);
}

// The one-time work of the first signature, on copies of the key's numbers, as
// in rsa_ossl.c and RSA_setup_blinding: Montgomery contexts of n, p, q, then
// the blinding pair (a random r, its inverse, r^e) for n
static void one_time_ms(EVP_PKEY* key, double& mont, double& blind) {
    BIGNUM *n = nullptr, *e = nullptr, *p = nullptr, *q = nullptr;
    EVP_PKEY_get_bn_param(key, OSSL_PKEY_PARAM_RSA_N, &n);
    EVP_PKEY_get_bn_param(key, OSSL_PKEY_PARAM_RSA_E, &e);
    EVP_PKEY_get_bn_param(key, OSSL_PKEY_PARAM_RSA_FACTOR1, &p);
    EVP_PKEY_get_bn_param(key, OSSL_PKEY_PARAM_RSA_FACTOR2, &q);
    BN_set_flags(p, BN_FLG_CONSTTIME);
    BN_set_flags(q, BN_FLG_CONSTTIME);
    BN_CTX* ctx = BN_CTX_new();
    BN_MONT_CTX *mont_n = BN_MONT_CTX_new(), *mont_p = BN_MONT_CTX_new(), *mont_q = BN_MONT_CTX_new();
    auto start = steady_clock::now();
    BN_MONT_CTX_set(mont_n, n, ctx);
    BN_MONT_CTX_set(mont_p, p, ctx);
    BN_MONT_CTX_set(mont_q, q, ctx);
    mont = ms_since(start);
    BN_set_flags(n, BN_FLG_CONSTTIME);
    start = steady_clock::now();
    BN_BLINDING* blinding = BN_BLINDING_create_param(nullptr, e, n, ctx, BN_mod_exp_mont, mont_n);
    blind = ms_since(start);
    BN_BLINDING_free(blinding);
    BN_MONT_CTX_free(mont_n);
    BN_MONT_CTX_free(mont_p);
    BN_MONT_CTX_free(mont_q);
    BN_CTX_free(ctx);
    BN_free(n);
    BN_free(e);
    BN_free(p);
    BN_free(q);
}

static void spin(int ms) {                            // keep the core busy
    auto end = steady_clock::now() + std::chrono::milliseconds(ms);
    while (steady_clock::now() < end) {
    }
}

static EVP_PKEY* read_key(const char* path) {
    FILE* f = fopen(path, "r");
    EVP_PKEY* key = f ? PEM_read_PrivateKey(f, nullptr, nullptr, nullptr) : nullptr;
    if (f) fclose(f);
    return key;
}

static void spread(std::vector<double> v, const char* format) {   // median (min-max)
    std::sort(v.begin(), v.end());
    printf(format, v[v.size() / 2]);
    printf(" (");
    printf(format, v.front());
    printf("-");
    printf(format, v.back());
    printf(")");
}

struct samples {
    std::vector<double> loop, sign;
};

static void report(const char* what, const samples& s) {
    printf("%-48s loop ", what);
    spread(s.loop, "%.3f");
    printf(" ms, signature ");
    spread(s.sign, "%.2f");
    printf(" ms, %zu signatures\n", s.sign.size());
}

int main(int argc, char** argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: sign RSA_KEY.pem\n");
        return 1;
    }
    samples cases[2][2];                              // [busy][later]: sleep or busy loop before, first or later
    std::vector<double> mont, blind;
    for (int busy = 0; busy < 2; busy++) {
        for (int copy = 0; copy < 5; copy++) {
            EVP_PKEY* key = read_key(argv[1]);
            if (!key) return 1;
            for (int i = 0; i < 4; i++) {
                if (busy) spin(200);
                else std::this_thread::sleep_for(std::chrono::milliseconds(200));
                double loop = loop_ms();
                double sign = sign_ms(key);
                cases[busy][i > 0].loop.push_back(loop);
                cases[busy][i > 0].sign.push_back(sign);
            }
            if (busy) {
                double m = 0, b = 0;
                spin(200);
                one_time_ms(key, m, b);
                mont.push_back(m);
                blind.push_back(b);
            }
            EVP_PKEY_free(key);
        }
    }
    samples back_to_back;
    EVP_PKEY* key = read_key(argv[1]);
    sign_ms(key);
    for (int i = 0; i < 9; i++) {
        double loop = loop_ms();
        double sign = sign_ms(key);
        back_to_back.loop.push_back(loop);
        back_to_back.sign.push_back(sign);
    }
    EVP_PKEY_free(key);
    report("after 200 ms of sleep, first signature of a key", cases[0][0]);
    report("after 200 ms of sleep, later signatures", cases[0][1]);
    report("after 200 ms of busy loop, first signature", cases[1][0]);
    report("after 200 ms of busy loop, later signatures", cases[1][1]);
    report("back to back", back_to_back);
    printf("after 200 ms of busy loop, one-time work of the first signature: Montgomery contexts of n, p, q ");
    spread(mont, "%.3f");
    printf(" ms, blinding ");
    spread(blind, "%.2f");
    printf(" ms, %zu keys\n", blind.size());
}
```

```bash
#!/bin/bash
# Signature times on CPU 2 of the test machine: ./sign with a new RSA-4096
# key, then openssl speed rsa4096. First the CPU facts the times depend on:
# the performance cores, the CPU that shares a core with CPU 2, the
# intel_pstate mode, and CPU 2's governor and energy-performance hint. Last,
# the load average before and after, and how busy the other hardware thread
# of CPU 2's core was meanwhile.
#   bash sign.sh
set -eu
openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:4096 -out rsa.key 2> /dev/null
cpu=/sys/devices/system/cpu
echo "performance cores: cpu $(cat /sys/devices/cpu_core/cpus);" \
    "cpu2 shares its core with cpu $(cat $cpu/cpu2/topology/thread_siblings_list)"
echo "intel_pstate $(cat $cpu/intel_pstate/status), $(grep -m 1 -o -w hwp /proc/cpuinfo);" \
    "cpu2: $(cat $cpu/cpu2/cpufreq/scaling_governor), $(cat $cpu/cpu2/cpufreq/energy_performance_preference)"
other=$(tr ',-' '\n\n' < $cpu/cpu2/topology/thread_siblings_list | grep -vx 2)
ticks() {                                     # busy and total ticks of the other hardware thread of CPU 2's core
    awk -v cpu=cpu$other '$1 == cpu { print $2 + $3 + $4 + $7 + $8 + $9, $2 + $3 + $4 + $5 + $6 + $7 + $8 + $9 }' /proc/stat
}
load_before=$(cut -d ' ' -f 1-3 /proc/loadavg)
read busy_before all_before < <(ticks)
taskset -c 2 ./sign rsa.key
taskset -c 2 openssl speed -seconds 2 rsa4096 2> /dev/null | tail -2
read busy_after all_after < <(ticks)
echo "load average before: $load_before, after: $(cut -d ' ' -f 1-3 /proc/loadavg)"
echo "cpu$other, the other hardware thread of cpu2's core:" \
    "busy $(( 100 * (busy_after - busy_before) / (all_after - all_before) ))% of the time"
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra sign.cpp -o sign -lcrypto
bash sign.sh
# -> performance cores: cpu 0-11; cpu2 shares its core with cpu 1-2
# -> intel_pstate active, hwp; cpu2: powersave, balance_performance
# -> after 200 ms of sleep, first signature of a key  loop 0.054 (0.036-0.056) ms, signature 8.46 (6.83-9.48) ms, 5 signatures
# -> after 200 ms of sleep, later signatures          loop 0.050 (0.034-0.078) ms, signature 6.95 (4.95-7.92) ms, 15 signatures
# -> after 200 ms of busy loop, first signature       loop 0.022 (0.022-0.023) ms, signature 3.97 (3.94-4.27) ms, 5 signatures
# -> after 200 ms of busy loop, later signatures      loop 0.022 (0.022-0.024) ms, signature 3.20 (3.15-4.13) ms, 15 signatures
# -> back to back                                     loop 0.024 (0.024-0.024) ms, signature 3.34 (3.22-3.60) ms, 9 signatures
# -> after 200 ms of busy loop, one-time work of the first signature: Montgomery contexts of n, p, q 0.026 (0.024-0.033) ms, blinding 0.70 (0.69-0.77) ms, 5 keys
# ->                   sign    verify    sign/s verify/s
# -> rsa 4096 bits 0.003263s 0.000052s    306.5  19408.5
# -> load average before: 3.25 2.62 2.62, after: 4.19 2.85 2.69
# -> cpu1, the other hardware thread of cpu2's core: busy 4% of the time
```

</details>

<div align="center">

| Điều kiện | Vòng lặp (ms) | Chữ ký RSA-4096 (ms) | Số chữ ký |
|:---|---:|---:|---:|
| Sau 200 ms ngủ, chữ ký đầu với khóa | 0.054 (0.036-0.056) | 8.46 (6.83-9.48) | 5 |
| Sau 200 ms ngủ, các chữ ký sau | 0.050 (0.034-0.078) | 6.95 (4.95-7.92) | 15 |
| Sau 200 ms vòng lặp bận, chữ ký đầu với khóa | 0.022 (0.022-0.023) | 3.97 (3.94-4.27) | 5 |
| Sau 200 ms vòng lặp bận, các chữ ký sau | 0.022 (0.022-0.024) | 3.20 (3.15-4.13) | 15 |
| Ký liên tục | 0.024 (0.024-0.024) | 3.34 (3.22-3.60) | 9 |

</div>

Mỗi ô là trung vị (median) kèm khoảng min-max. Trong lúc đo, load average 1 phút tăng từ 3.25 lên 4.19 vì máy đo chạy cả tiến trình khác. CPU 1 bận 4% thời gian.

- **Sau 200 ms ngủ, nhân chạy chậm hơn khoảng 2.3 lần.** Ở các chữ ký sau lúc ngủ, vòng lặp tốn 0.050 ms. Sau 200 ms bận, nó chỉ tốn 0.022 ms. Chữ ký chậm đi gần cùng tỉ lệ: 6.95 so với 3.20 ms, tức 2.2 lần. Lab chỉ đo hai mức này, và không đo nhân phải rảnh bao lâu thì xung nhịp mới hạ.
- **CPU tự chọn xung nhịp.** Dòng thứ hai của output cho thấy `intel_pstate` chạy ở chế độ HWP (hardware-managed P-states). Ở chế độ này, "`intel_pstate` relies on the processor to select P-states by itself". Driver chỉ gửi cho CPU một gợi ý ([tài liệu intel_pstate, mục Active Mode With HWP](https://www.kernel.org/doc/html/v6.8/admin-guide/pm/intel_pstate.html#active-mode-with-hwp)). Với governor `powersave`, gợi ý là giá trị `energy_performance_preference`, ở đây `balance_performance`. Tài liệu chỉ nói gợi ý đó "usually causes the processor's internal P-state selection logic to be less performance-focused" ([mục HWP + powersave](https://www.kernel.org/doc/html/v6.8/admin-guide/pm/intel_pstate.html#hwp-powersave)).
- **Chữ ký đầu với một khóa tốn thêm 0.77 ms khi nhân chạy nhanh**, 3.97 so với 3.20 ms. Khi nhân chạy chậm, nó tốn thêm 1.51 ms, 8.46 so với 6.95 ms. Ở chữ ký đầu, OpenSSL tính rồi cất vào khóa các giá trị mà mọi chữ ký sau dùng lại. Đó là Montgomery context của n, p, q, và cặp blinding ([rsa_ossl.c dòng 295-301](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L295-L301), [dòng 636-652](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c#L636-L652)). Dòng `one-time work of the first signature` của output đo riêng hai việc đó khi nhân chạy nhanh. Dựng blinding tốn 0.70 ms, còn ba Montgomery context chỉ tốn 0.026 ms. Phần thêm của chữ ký đầu vì vậy gần như là blinding.
- **`openssl speed` đo trường hợp ký liên tục.** Nó ký RSA-4096 hết 0.003263 s, tức 3.26 ms một chữ ký, gần 3.34 ms của dòng ký liên tục. `openssl speed` không đặt padding ([speed.c dòng 2362-2366](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/speed.c#L2362-L2366)), nên nó ký bằng PKCS#1 v1.5, padding mặc định của khóa RSA ([rsa_sig.c dòng 416-418](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/signature/rsa_sig.c#L416-L418)), chứ không phải PSS. Phần tốn thời gian của cả hai vẫn là phép lũy thừa bằng khóa riêng. Server ở [authentication.md](../message/authentication/authentication.md) mục 2.4 thì ký một lần cho mỗi kết nối, sau lúc rảnh và với khóa vừa nạp. Chữ ký của nó, 8.51 ms, gần bằng 8.46 ms của dòng đầu bảng, và gấp khoảng 2.6 lần con số của `openssl speed`.

> Server nhận nhiều kết nối mới, như API gateway hay load balancer, nên dùng chứng chỉ ECDSA P-256. Nhiều nơi cấu hình cả hai chứng chỉ, RSA và ECDSA. Server OpenSSL chọn theo `signature_algorithms` trong ClientHello, theo thứ tự client xếp. Client đặt scheme ECDSA trước RSA-PSS, như danh sách mặc định của OpenSSL, mới nhận chứng chỉ ECDSA ([authentication.md](../message/authentication/authentication.md) mục 3.4).

## 7. Sai lầm thường gặp

1. **Đặt server chỉ nhận một nhóm khóa ít phổ biến.** Client nào gửi khóa cho nhóm khác cũng tốn thêm một RTT vì HelloRetryRequest, hoặc hỏng hẳn với `handshake_failure` (mục 4, mục 5).
2. **Mở lại TLS 1.0 và 1.1 để "tương thích".** Hai phiên bản này bị cấm từ năm 2021, và OpenSSL của Ubuntu không còn cho dùng ở cấu hình mặc định (mục 3).
3. **Chặn hay sửa ClientHello trên firewall.** TLS 1.3 vẫn giữ các trường cũ để đi qua middlebox, nhưng transcript được ký, nên mọi thay đổi đều làm handshake hỏng (mục 2, lab ở [authentication.md](../message/authentication/authentication.md) mục 5.1).
4. **Coi `handshake_failure` hay `protocol_version` là lỗi mạng.** Đó là lỗi cấu hình. `protocol_version` (70) là khi hai bên không có phiên bản chung (mục 5). `handshake_failure` (40) là khi không có nhóm khóa chung (mục 5), cipher suite chung ([server-hello.md](../message/server-hello/server-hello.md) mục 3) hay thuật toán chữ ký chung ([client-hello.md](../message/client-hello/client-hello.md) mục 4.4). Server TLS 1.2 đòi chứng chỉ mà client không gửi cũng trả `handshake_failure`, vì TLS 1.2 không có alert `certificate_required` ([t1_enc.c dòng 850-853](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_enc.c#L850-L853)). Lý do cụ thể chỉ có trong log của server.
5. **Dùng chứng chỉ RSA cho server nhận nhiều kết nối mới.** Chữ ký RSA chậm hơn ECDSA 27 lần ở phía server (mục 6).

## 8. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Xem từng thông điệp handshake | `openssl s_client -connect host:443 -servername host -trace` |
| Ép phiên bản | `curl --tls-max 1.2`, `openssl s_client -tls1_2` |
| Đổi thứ tự nhóm khóa của client | `curl --curves X25519:P-256`, `openssl s_client -groups X25519:P-256` |
| Giới hạn nhóm khóa của server | `openssl s_server -groups X25519` |
| Đo tốc độ chữ ký và ECDH | `openssl speed ecdsap256 rsa2048 ecdhx25519` |
| Lọc alert trong Wireshark | [`tls.alert_message`](https://www.wireshark.org/docs/dfref/t/tls.html); alert đã mã hóa chỉ hiện khi nạp key log |

</div>

<div align="center">

| Con số | Giá trị |
|:---|:---|
| Handshake TLS 1.3 | 1 RTT, thêm 1 RTT nếu có HelloRetryRequest |
| Handshake TLS 1.2 | 2 RTT |
| Khóa X25519 trong `key_share` | 32 byte |
| 8 byte cuối random khi server 1.3 chọn 1.2 | `44 4F 57 4E 47 52 44 01` |
| Mã alert ở lab mục 5 | 40 `handshake_failure`, 42 `bad_certificate`, 43 `unsupported_certificate`, 48 `unknown_ca`, 70 `protocol_version` |

</div>

- Mọi thông điệp handshake sau ServerHello đều đã mã hóa trong TLS 1.3. Alert mà client OpenSSL 3.0.2 gửi trước Certificate hay Finished của nó vẫn là bản rõ (mục 5, lab không có 0-RTT).
- CertificateVerify ký transcript, Finished là HMAC trên transcript.

## 9. Nguồn tham khảo

- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018. Mục 1.2 về thông điệp được mã hóa, mục 4 về handshake, mục 4.1.1 về alert khi không có nhóm chung, mục 4.1.3 về HelloRetryRequest và chống hạ cấp (downgrade protection). Mục 5.1 về phiên bản trong header record, mục 6 và 6.2 về alert. Phụ lục A.1 về alert bản rõ của client, phụ lục D.2 về `protocol_version`, phụ lục D.4 về middlebox. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- T. Dierks, E. Rescorla, RFC 5246, *The Transport Layer Security (TLS) Protocol Version 1.2*, 2008, mục 7.3 về handshake. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5246)
- A. Langley, RFC 7685, *A Transport Layer Security (TLS) ClientHello Padding Extension*, 2015. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7685)
- A. Langley, M. Hamburg, S. Turner, RFC 7748, *Elliptic Curves for Security*, 2016, về X25519. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7748)
- OpenSSL, [SSL_CTX_set_security_level(3)](https://www.openssl.org/docs/man3.0/man3/SSL_CTX_set_security_level.html), [openssl-speed(1ssl)](https://www.openssl.org/docs/man3.0/man1/openssl-speed.html).
- Ubuntu, changelog của gói openssl, mục security level 2 cấm TLS dưới 1.2. [launchpad.net](https://launchpad.net/ubuntu/+source/openssl)
- OpenSSL Project, *OpenSSL 3.0.2*, mã nguồn, 2022. [ssl/statem/statem_clnt.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_clnt.c) về lúc client đổi khóa nhận, khóa gửi, kiểm chuỗi chứng chỉ và gửi alert. [ssl/statem/statem_lib.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_lib.c) về khóa gửi khi gửi Finished, lúc server thôi nhận alert bản rõ, và bảng đổi lỗi kiểm chuỗi sang alert. [ssl/statem/statem_srvr.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c) về việc server tạm nhận alert bản rõ và phiên bản của alert `protocol_version`. [ssl/statem/extensions_clnt.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/extensions_clnt.c) về `supported_versions`. [ssl/record/rec_layer_s3.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/rec_layer_s3.c) về mã lý do của alert nhận được và loại record khi gửi alert. [ssl/record/ssl3_record.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/record/ssl3_record.c) về bước kiểm loại record. [ssl/tls13_enc.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/tls13_enc.c) về alert khi khóa gửi là khóa 0-RTT. [ssl/t1_enc.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/t1_enc.c) về alert của TLS 1.2. [ssl/ssl_err.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_err.c), [include/openssl/err.h.in](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/err.h.in), [include/openssl/ssl.h.in](https://github.com/openssl/openssl/blob/openssl-3.0.2/include/openssl/ssl.h.in) và [crypto/err/err.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/err/err.c) về mã lỗi và chuỗi lỗi. [apps/s_client.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/s_client.c) và [apps/lib/s_cb.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/lib/s_cb.c) về chế độ kiểm của `s_client` và `-verify_return_error`. [crypto/rsa/rsa_ossl.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/crypto/rsa/rsa_ossl.c) về các giá trị tính ở chữ ký RSA đầu tiên với một khóa. [apps/speed.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/apps/speed.c) và [providers/implementations/signature/rsa_sig.c](https://github.com/openssl/openssl/blob/openssl-3.0.2/providers/implementations/signature/rsa_sig.c) về padding mà `openssl speed` dùng.
- curl, *curl 7.81.0*, mã nguồn, 2022. [lib/vtls/openssl.c](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c) về chế độ kiểm chứng chỉ, cách chọn mã thoát, lúc curl kiểm tên server và gửi `close_notify`.
- The kernel development community, *intel_pstate CPU Performance Scaling Driver*, tài liệu Linux v6.8, mục Active Mode With HWP và HWP + powersave. [kernel.org](https://www.kernel.org/doc/html/v6.8/admin-guide/pm/intel_pstate.html)
- Linux kernel v6.8, mã nguồn. [net/sched/sch_api.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_api.c) về việc tự nạp module của qdisc.
