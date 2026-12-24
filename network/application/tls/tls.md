# TLS (Transport Layer Security)

> Đọc sau [tcp.md](../../transport/tcp/tcp.md), vì TLS chạy trên một kết nối TCP. Note này nói TLS bảo đảm gì, một kết nối HTTPS trông thế nào trên đường truyền, và người đứng giữa đường còn thấy được những gì. Sáu note con đi sâu vào từng phần:
>
> 1. [handshake.md](handshake/handshake.md): handshake TLS 1.3 theo thời gian, HelloRetryRequest, so sánh với TLS 1.2, alert và chi phí CPU.
> 2. [message.md](message/message.md): header handshake chung của mọi thông điệp, thông điệp trong record, transcript, thứ tự, extension và alert. Ba note con mổ từng byte của ClientHello, của ServerHello và các tham số của server, và của Certificate, CertificateVerify, Finished.
> 3. [key-schedule.md](key-schedule/key-schedule.md): từ PSK và bí mật trao đổi khóa ra mọi secret của kết nối, kiểm bằng vector của RFC 8448, lúc mỗi bên cài khóa, nhánh PSK, exporter và các lỗi cài đặt hay gặp.
> 4. [record.md](record/record.md): record layer, AEAD, kích thước record và byte đầu tiên, KeyUpdate và close_notify.
> 5. [certificate.md](certificate/certificate.md): chứng chỉ X.509, chuỗi tin cậy, các lỗi chứng chỉ hay gặp, kiểm tên, thu hồi, chứng chỉ phía client và trust store.
> 6. [resumption.md](resumption/resumption.md): session ticket, PSK, 0-RTT và tấn công replay.
>
> Điều đáng ngạc nhiên nhất: HTTPS chỉ chậm hơn HTTP đúng một RTT, và mọi thông điệp handshake sau ServerHello, kể cả chứng chỉ, đều đã được mã hóa. Dù vậy, người đứng giữa đường vẫn đọc được tên website: nó nằm nguyên văn trong ClientHello (mục 4).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, OpenSSL 3.0.2, curl 7.81, Python 3.10 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` nếu kernel chưa nạp ([sch_api.c dòng 1266-1278](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_api.c#L1266-L1278)).

## 1. Ý chính cần nắm

> TLS dựng một kênh mã hóa và xác thực trên một dòng byte tin cậy như TCP. Handshake chọn phiên bản và thuật toán, trao đổi khóa bằng ECDHE, và server chứng minh nó giữ khóa riêng ứng với chứng chỉ. Sau đó mọi dữ liệu đi trong record được mã hóa bằng AEAD. TLS 1.3 làm xong việc đó trong một RTT.

- **Là gì**: giao thức chuẩn hóa ở RFC 8446 (TLS 1.3) và RFC 5246 (TLS 1.2), nằm giữa ứng dụng và TCP. Ứng dụng gọi thư viện TLS như OpenSSL thay vì gọi thẳng socket.
- **Để làm gì**: cho hai bên nói chuyện qua một mạng không tin được, như Wi-Fi công cộng hay đường truyền của ISP, mà kẻ ở giữa (man-in-the-middle) không đọc được, không sửa được dữ liệu, và không giả làm server được. HTTPS, SMTP với STARTTLS, MQTT, gRPC và DoT đều dùng TLS.
- **Vì sao cần hiểu cơ chế bên trong**: lỗi chứng chỉ, handshake chậm, kết nối bị firewall chặn hay dữ liệu đi trước khi handshake xong đều chỉ giải thích được khi biết TLS làm gì ở từng bước.

## 2. TLS bảo đảm những gì

TLS bảo đảm ba điều cho dữ liệu đi giữa hai đầu kết nối:

<div align="center">

| Bảo đảm | Nghĩa | Cơ chế |
|:---|:---|:---|
| Bảo mật (confidentiality) | Người đứng giữa đường không đọc được dữ liệu | Mã hóa bằng khóa đối xứng, sinh từ trao đổi khóa ECDHE |
| Toàn vẹn (integrity) | Sửa, xóa hay chèn một byte đều bị phát hiện | Tag 16 byte của AEAD trên mỗi record, số thứ tự record ngầm |
| Xác thực (authentication) | Client biết chắc đang nói chuyện với đúng server | Chứng chỉ, và chữ ký CertificateVerify bằng khóa riêng của chứng chỉ |

</div>

Xác thực mặc định chỉ có một chiều, server chứng minh với client. Server có thể đòi client gửi chứng chỉ, gọi là mutual TLS (mTLS), như các dịch vụ nội bộ hay thiết bị IoT thường làm ([certificate.md](certificate/certificate.md) mục 8).

TLS không giấu siêu dữ liệu. Địa chỉ IP, port, thời điểm và kích thước của từng record vẫn lộ, và phần đầu của handshake là bản rõ (mục 4). TLS cũng không bảo vệ dữ liệu ở hai đầu: server bị chiếm thì dữ liệu lộ dù kênh truyền an toàn.

Hình dưới là chỗ của TLS giữa ứng dụng và TCP:

<p align="center">
  <img src="images/tls_layers.svg" alt="Sơ đồ tầng. Trên cùng là ứng dụng như HTTP, SMTP, MQTT, thấy dữ liệu dạng rõ, gọi SSL_write và SSL_read. Mũi tên xuống khối TLS trong thư viện như OpenSSL, gồm ba giao thức con: Handshake thỏa thuận thuật toán, khóa và xác thực; Alert báo lỗi và close_notify; Application data chở dữ liệu của ứng dụng. Cả ba đi xuống Record layer, nơi dữ liệu được chia thành record tối đa 16 KiB, mã hóa bằng AEAD và thêm header 5 byte. Record layer ghi xuống TCP, dòng byte tin cậy có thứ tự, bằng write và read trên socket">
</p>

TLS gồm ba giao thức con chạy trên record layer. Handshake dựng khóa và xác thực ([handshake.md](handshake/handshake.md)). Alert báo lỗi và báo đóng kết nối. Application data chở dữ liệu của ứng dụng. Record layer chia mọi thứ thành record, mã hóa và gắn header ([record.md](record/record.md)). TLS cần một dòng byte tin cậy bên dưới. QUIC dùng lại handshake của TLS 1.3 nhưng tự làm phần record, vì nó chạy trên UDP.

## 3. Một kết nối HTTPS

Lab dưới đây dùng mạng văn phòng của [ip.md](../../network/ip/ip.md) mục 2.1, với link WAN trễ 10 ms mỗi chiều, nên RTT giữa laptop và web server là 20 ms. `tlsnet.sh` dựng một hạ tầng khóa công khai (PKI) nhỏ bằng openssl. Example Root CA ký Example Issuing CA 1, và CA này ký chứng chỉ cho `www.example.net`. Laptop tin Example Root CA. Web server chạy `openssl s_server` trên port 443 và một server HTTP thường trên port 80, cùng phục vụ một trang. Laptop tải trang đó bằng curl, một lần qua HTTP và một lần qua HTTPS, và in lúc mỗi bước xong. Lần tải qua HTTPS ghi các bí mật TLS vào file `https.keys`, là key log mà Wireshark đọc để giải mã. Frame của laptop được lưu trong `https.pcap`.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of the labs in this note: an office LAN behind a router that
# does NAT, the ISP's router, and a web server.
#   laptop 192.168.1.10 -- switch -- 192.168.1.1 router 203.0.113.2
#     -- 203.0.113.1 isp 198.51.100.1 -- 198.51.100.10 web
# The lab scripts start with ". ./office.sh" and run without root, e.g.
#   unshare --user --map-root-user --net --mount bash path.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
quiet() {                                     # a namespace whose interfaces send nothing by themselves
    ip netns add $1
    ip netns exec $1 sysctl -qw net.ipv6.conf.all.disable_ipv6=1 net.ipv6.conf.default.disable_ipv6=1
    ip -n $1 link set lo up
}
quiet sw
ip -n sw link add br0 type bridge
ip -n sw link set br0 up
for h in router:01:192.168.1.1 laptop:10:192.168.1.10; do
    IFS=: read n mac ip <<< $h
    quiet $n
    ip link add p$n netns sw type veth peer name eth0 netns $n
    ip -n sw link set p$n master br0 up
    ip -n $n link set eth0 address 02:00:00:00:00:$mac up
    ip -n $n addr add $ip/24 dev eth0
done
quiet isp
quiet web
ip link add eth1 netns router type veth peer name eth0 netns isp
ip link add eth1 netns isp type veth peer name eth0 netns web
ip -n router addr add 203.0.113.2/24 dev eth1;  ip -n router link set eth1 address 02:00:00:00:01:02 up
ip -n isp addr add 203.0.113.1/24 dev eth0;     ip -n isp link set eth0 address 02:00:00:00:01:01 up
ip -n isp addr add 198.51.100.1/24 dev eth1;    ip -n isp link set eth1 address 02:00:00:00:02:01 up
ip -n web addr add 198.51.100.10/24 dev eth0;   ip -n web link set eth0 address 02:00:00:00:02:10 up
ip -n laptop route add default via 192.168.1.1
ip -n router route add default via 203.0.113.1
ip -n web route add default via 198.51.100.1
for n in router isp; do ip netns exec $n sysctl -qw net.ipv4.ip_forward=1; done
for n in laptop web; do ip netns exec $n sysctl -qw net.ipv4.ip_forward=0; done
ip netns exec router iptables -t nat -A POSTROUTING -o eth1 -j MASQUERADE
while bridge -n sw link show | grep -q 'state disabled'; do sleep 0.1; done
sleep 1                                       # veth links reach the stack up to 1 s late
```

```cpp
// Capture every frame of one interface, both directions, into a pcap file
// that Wireshark opens. The interface is given as namespace:interface, or
// namespace:any for every interface of the namespace. Each frame keeps the
// time the kernel saw it on the interface, in nanoseconds: for an outgoing
// frame, the moment it was handed to the driver.
//   g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
//   ./capture isp:any 3000 isp.pcap
#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <poll.h>
#include <sched.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

int main(int argc, char** argv) {
    if (argc != 4) return 1;
    std::string where = argv[1];
    auto colon = where.find(':');
    int home = open("/proc/self/ns/net", O_RDONLY);
    int there = open(("/run/netns/" + where.substr(0, colon)).c_str(), O_RDONLY);
    setns(there, CLONE_NEWNET);                   // the socket stays in this namespace
    int fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_TIMESTAMPNS, &one, sizeof one);   // kernel time of each frame
    sockaddr_ll sll{};
    sll.sll_family = AF_PACKET;
    sll.sll_protocol = htons(ETH_P_ALL);
    std::string dev = where.substr(colon + 1);
    sll.sll_ifindex = dev == "any" ? 0 : if_nametoindex(dev.c_str());   // 0: every interface
    bind(fd, reinterpret_cast<sockaddr*>(&sll), sizeof sll);
    setns(home, CLONE_NEWNET);

    FILE* out = fopen(argv[3], "wb");
    const uint32_t file_header[] = {0xa1b23c4d, 0x00040002, 0, 0, 65535, 1};   // pcap 2.4 in ns, Ethernet
    fwrite(file_header, sizeof file_header, 1, out);
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(atoi(argv[2]));
    static unsigned char frame[65536];
    for (;;) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now());
        pollfd p{fd, POLLIN, 0};
        if (left.count() <= 0 || poll(&p, 1, static_cast<int>(left.count())) <= 0) break;
        char control[64];
        iovec iov{frame, sizeof frame};
        msghdr msg{};
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = control;
        msg.msg_controllen = sizeof control;
        ssize_t n = recvmsg(fd, &msg, 0);
        if (n < 14) continue;
        timespec ts{};
        for (cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c))
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_TIMESTAMPNS) memcpy(&ts, CMSG_DATA(c), sizeof ts);
        const uint32_t record[] = {static_cast<uint32_t>(ts.tv_sec), static_cast<uint32_t>(ts.tv_nsec),
                                   static_cast<uint32_t>(n), static_cast<uint32_t>(n)};
        fwrite(record, sizeof record, 1, out);
        fwrite(frame, n, 1, out);
    }
    fclose(out);
}
```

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
# The network of office.sh with the TLS of tlsnet.sh. The web server serves
# the same page over HTTP on port 80 and over HTTPS on port 443. The laptop
# fetches it once each way with curl and prints when each step finished. The
# HTTPS fetch writes its TLS secrets to https.keys, the key log Wireshark
# reads to decrypt, and the laptop's frames are saved in https.pcap. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash https.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
tls_server
ip netns exec web python3 -m http.server 80 --directory /run/tls/htdocs > /dev/null 2>&1 &
until ip netns exec web ss -ltn | grep -q ':80 '; do sleep 0.05; done
steps='%{time_connect} %{time_appconnect} %{time_starttransfer}'
show() { LC_ALL=C awk -v url=$1 '{ printf "   %-38s TCP %5.1f ms   TLS %5.1f ms   first byte %5.1f ms\n", url, $1 * 1000, $2 * 1000, $3 * 1000 }'; }
https http://www.example.net/index.html --resolve www.example.net:80:198.51.100.10 -o /dev/null -w "$steps" |
    show http://www.example.net/index.html
sleep 0.3                                     # let the HTTP connection finish before the capture
./capture laptop:eth0 1000 https.pcap & capture=$!
sleep 0.2
SSLKEYLOGFILE=https.keys https https://www.example.net/index.html -o /dev/null -w "$steps" |
    show https://www.example.net/index.html
wait $capture
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
unshare --user --map-root-user --net --mount bash https.sh
# ->    http://www.example.net/index.html      TCP  20.2 ms   TLS   0.0 ms   first byte  45.4 ms
# ->    https://www.example.net/index.html     TCP  20.2 ms   TLS  46.4 ms   first byte  66.7 ms
```

</details>

<div align="center">

| | TCP xong | TLS xong | Byte đầu tiên của trang |
|:---|---:|---:|---:|
| HTTP | 20.2 ms | | 45.4 ms |
| HTTPS | 20.2 ms | 46.4 ms | 66.7 ms |

</div>

HTTPS chậm hơn HTTP 21.3 ms, gần đúng một RTT. Đó là handshake TLS 1.3: một lượt đi về để trao đổi khóa và nhận chứng chỉ, rồi client gửi request ngay.

Hình dưới là capture ở laptop, nhìn hai cách: không có key log, như mọi router trên đường đi thấy, và có key log của curl:

<p align="center">
  <img src="images/tls_capture.svg" alt="Hai cửa sổ Wireshark của https.pcap, filter tls || http. Không có key log: frame 4 Client Hello 583 byte ở giây 0.023; frame 6 Server Hello, Change Cipher Spec rồi các Application Data, 1451 byte ở giây 0.044; frame 8 Change Cipher Spec, Application Data ở giây 0.046; frame 9 tới 15 đều chỉ là Application Data. Có key log: frame 6 thành Server Hello, Change Cipher Spec, Encrypted Extensions, Certificate, Certificate Verify, Finished; frame 8 là Change Cipher Spec, Finished; frame 9 là GET /index.html HTTP/1.1; frame 10 và 11 là New Session Ticket; frame 12 là HTTP/1.0 200 ok; frame 13 và 15 là Alert Close Notify">
</p>

<div align="center">

| Frame | Thời điểm (ms) | Hướng | Nội dung |
|:---|---:|:---|:---|
| 1-3 | 0 tới 20.1 | | Bắt tay TCP |
| 4 | 23.2 | laptop → web | ClientHello: phiên bản, thuật toán, khóa ECDHE của client, tên server |
| 6 | 44.0 | web → laptop | ServerHello với khóa ECDHE của server. Phần còn lại đã mã hóa: EncryptedExtensions, Certificate, CertificateVerify, Finished |
| 8 | 46.2 | laptop → web | Finished của client |
| 9 | 46.3 | laptop → web | Request `GET /index.html` |
| 10, 11 | 66.5 | web → laptop | Hai NewSessionTicket, để lần sau kết nối nhanh hơn |
| 12 | 66.6 | web → laptop | Response `HTTP/1.0 200 ok` |
| 13, 15 | 66.6, 66.7 | hai chiều | Alert close_notify, báo đóng kết nối TLS |

</div>

- **Handshake là một RTT cộng thời gian CPU.** ServerHello về 20.8 ms sau ClientHello, nên server chỉ mất chưa tới 1 ms. curl mất 3.1 ms sau khi TCP xong để gửi ClientHello, và 2.2 ms xử lý thông điệp của server, gồm tính khóa và kiểm chứng chỉ, trước khi gửi Finished.
- **Server gửi cả handshake trong một lượt.** Frame 6 chứa ServerHello cùng bốn thông điệp đã mã hóa, vì server tính được khóa ngay khi nhận khóa ECDHE của client ([key-schedule.md](key-schedule/key-schedule.md)).
- **Client gửi request ngay sau Finished của nó**, không chờ thêm gì từ server ([handshake.md](handshake/handshake.md)).
- **Record Change Cipher Spec không có tác dụng gì trong TLS 1.3.** Nó chỉ để các middlebox cũ tưởng đây là một handshake TLS 1.2 quen thuộc và cho đi qua.
- **NewSessionTicket đến sau handshake.** Server gửi chúng kèm response, để client lần sau bỏ qua chứng chỉ hoặc gửi dữ liệu ngay từ gói đầu ([resumption.md](resumption/resumption.md) mục 2).

## 4. Những gì người đứng giữa đường thấy

Người đứng giữa đường thấy mọi frame của cửa sổ trên trong hình ở mục 3. ClientHello và ServerHello là bản rõ, vì lúc đó hai bên chưa có khóa chung. Hình dưới là ClientHello của frame 4, đọc không cần key log:

<p align="center">
  <img src="images/tls_hello.svg" alt="Khung chi tiết của Wireshark cho frame 4 của https.pcap. Transport Layer Security mở ra: TLSv1.3 Record Layer với Version TLS 1.0 (0x0301); Handshake Protocol Client Hello với Version TLS 1.2 (0x0303), Random, Session ID, Cipher Suites 31 suites; Extension server_name với Server Name www.example.net; Extension supported_groups; Extension application_layer_protocol_negotiation với hai ALPN Next Protocol là h2 và http/1.1; Extension signature_algorithms; Extension supported_versions với TLS 1.3 (0x0304) và TLS 1.2 (0x0303); Extension psk_key_exchange_modes; Extension key_share với Key Share Entry Group x25519, Key Exchange length 32; Extension padding">
</p>

Từng byte của ClientHello, cùng điều server kiểm ở mỗi trường, ở [client-hello.md](message/client-hello/client-hello.md) mục 2.

<div align="center">

| Thông tin | Lộ hay giấu | Ở đâu |
|:---|:---|:---|
| Địa chỉ IP và port | Lộ | Header IP và TCP |
| Tên website, `www.example.net` | Lộ | Extension `server_name` (SNI) của ClientHello |
| Giao thức ứng dụng, `h2` hay `http/1.1` | Lộ | Extension ALPN của ClientHello |
| Phiên bản và thuật toán | Lộ | ClientHello và ServerHello |
| Chứng chỉ của server | Giấu trong TLS 1.3, lộ trong TLS 1.2 | Thông điệp Certificate |
| Đường dẫn, header, nội dung HTTP | Giấu | Record Application Data |
| Kích thước và thời điểm của từng record | Lộ | Header record và thời gian của frame |

</div>

Phiên bản ghi trong record và trong ClientHello là 1.0 và 1.2, không phải 1.3. Hai trường đó giữ giá trị cũ để middlebox cũ không chặn. Phiên bản thật nằm trong extension `supported_versions` ([handshake.md](handshake/handshake.md)).

Client gửi tên server trong ClientHello để server biết dùng chứng chỉ nào, vì một địa chỉ IP thường phục vụ nhiều website. Tên đó vì vậy đi trước khi có khóa. Firewall và hệ thống lọc web đọc SNI để chặn theo tên miền. Encrypted Client Hello (ECH, RFC 9849) mã hóa phần ClientHello chứa SNI bằng khóa công khai server đăng trong DNS. Kể cả khi đó, câu hỏi DNS cho tên đó vẫn lộ, trừ khi DNS cũng được mã hóa ([dns.md](../dns/dns.md) mục 6).

Kích thước cũng nói nhiều điều. Frame 12 chở một record 83 byte, trong đó response HTTP có 61 byte, vì mỗi record TLS 1.3 thêm đúng 22 byte ([record.md](record/record.md)). Người quan sát đoán được trang nào đang được tải chỉ từ chuỗi kích thước response, kể cả khi không đọc được nội dung.

## 5. Các phiên bản

<div align="center">

| Phiên bản | Năm | Trạng thái |
|:---|---:|:---|
| SSL 2.0, SSL 3.0 | 1995, 1996 | Cấm từ lâu (RFC 6176, RFC 7568) |
| TLS 1.0 (RFC 2246), TLS 1.1 (RFC 4346) | 1999, 2006 | Cấm từ năm 2021 (RFC 8996) |
| TLS 1.2 (RFC 5246) | 2008 | Còn dùng rộng rãi, an toàn với cấu hình đúng |
| TLS 1.3 (RFC 8446) | 2018 | Mặc định của trình duyệt và thư viện hiện nay |

</div>

TLS 1.3 bỏ hẳn những phần của 1.2 từng bị tấn công: trao đổi khóa RSA không có forward secrecy, mã hóa CBC, nén, renegotiation. Nó còn rút handshake từ hai RTT xuống một ([handshake.md](handshake/handshake.md)). Forward secrecy nghĩa là lộ khóa riêng của server sau này không giải mã được các kết nối đã ghi lại. Mỗi kết nối TLS 1.3 dùng một cặp khóa ECDHE tạm, xóa ngay sau handshake.

## 6. Sai lầm thường gặp

1. **Tắt kiểm chứng chỉ để "cho chạy được".** Kết nối vẫn mã hóa, nhưng bất kỳ ai đứng giữa đường cũng dựng được TLS với chứng chỉ tự ký của mình, và client tin luôn ([certificate.md](certificate/certificate.md) mục 4).
2. **Nghĩ HTTPS giấu được website đang truy cập.** SNI, câu hỏi DNS và địa chỉ IP vẫn lộ (mục 4).
3. **Đo độ trễ HTTPS mà quên handshake.** Kết nối mới tốn thêm một RTT cho TLS, ngoài RTT của TCP. Giữ kết nối để không trả lại chi phí đó (mục 3). Nối lại phiên chỉ bớt chứng chỉ và chữ ký, còn 0-RTT mới bớt được RTT ([resumption.md](resumption/resumption.md) mục 4).
4. **Coi "đã mã hóa" là "đã an toàn".** TLS không bảo vệ dữ liệu sau khi server giải mã, và không che kích thước, thời điểm của dữ liệu (mục 2, mục 4).
5. **Để key log được ghi trên máy thật.** `SSLKEYLOGFILE` cho bất kỳ ai có file đó giải mã mọi kết nối đã ghi lại. Chỉ dùng khi debug.

## 7. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Xem thời gian từng bước | `curl -w '%{time_connect} %{time_appconnect} %{time_starttransfer}' -o /dev/null -s URL` |
| Xem handshake và chứng chỉ | `openssl s_client -connect host:443 -servername host` |
| Ghi key log để Wireshark giải mã | `SSLKEYLOGFILE=keys.log curl URL`, rồi đặt `tls.keylog_file` trong Wireshark |
| Lọc TLS trong Wireshark | `tls`, `tls.handshake.type == 1` cho ClientHello |
| Tìm tên server trong capture | `tls.handshake.extensions_server_name` |

</div>

- TLS 1.3: handshake một RTT, chứng chỉ được mã hóa, chỉ có trao đổi khóa ECDHE.
- Lộ: IP, port, SNI, ALPN, kích thước và thời điểm. Giấu: nội dung, đường dẫn, header, chứng chỉ trong TLS 1.3.
- Mỗi record TLS 1.3 thêm 22 byte: 5 byte header, 1 byte loại nội dung, 16 byte tag.

## 8. Nguồn tham khảo

- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- T. Dierks, E. Rescorla, RFC 5246, *The Transport Layer Security (TLS) Protocol Version 1.2*, 2008. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5246)
- K. Moriarty, S. Farrell, RFC 8996, *Deprecating TLS 1.0 and TLS 1.1*, 2021. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8996)
- D. Eastlake 3rd, RFC 6066, *Transport Layer Security (TLS) Extensions: Extension Definitions*, 2011, mục 3 về SNI. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6066)
- S. Friedl và cộng sự, RFC 7301, *TLS Application-Layer Protocol Negotiation Extension*, 2014. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7301)
- E. Rescorla, K. Oku, N. Sullivan, C. A. Wood, RFC 9849, *TLS Encrypted Client Hello*, 2026. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9849)
- M. Thomson, Y. Rosomakho, H. Tschofenig, RFC 9850, *The SSLKEYLOGFILE Format for TLS*, 2026. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9850)
- Man page [openssl-s_server(1ssl)](https://www.openssl.org/docs/man3.0/man1/openssl-s_server.html), [openssl-s_client(1ssl)](https://www.openssl.org/docs/man3.0/man1/openssl-s_client.html), [curl(1)](https://curl.se/docs/manpage.html).
- Linux kernel v6.8, mã nguồn. [net/sched/sch_api.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_api.c) về việc `tc` tự nạp module của qdisc.
