# HPACK (Header Compression for HTTP/2)

> Đọc sau [2.md](../2.md), note về HTTP/2. Khối field mà note này giải mã đi trong frame HEADERS và CONTINUATION ([2.md mục 4.3](../2.md#43-headers-đầu-tiên), [2.md mục 5.5](../2.md#55-continuation)). Kích thước bảng của decoder được báo bằng SETTINGS ([2.md mục 4.2](../2.md#42-settings-và-window_update-đầu-tiên)). Field và pseudo-header là phần chung của mọi phiên bản HTTP ([http.md mục 3.1](../../../http.md#31-bốn-phần-của-một-thông-điệp)), còn dạng text mà HPACK thay thế ở [1.1.md mục 4.1](../../1.1/1.1.md#41-ngữ-pháp-của-phần-đầu). Note này nói về RFC 7541: số nguyên và chuỗi trên dây, mã Huffman, bảng tĩnh và bảng động, các cách biểu diễn field, và các giới hạn của decoder. HTTP/3 nén field bằng QPACK, ở note sẽ viết `network/application/http/version/3/qpack/`.
>
> Điều đáng ngạc nhiên nhất: nginx ghi vào bảng động (dynamic table) của client những field mà chính nó không bao giờ dùng lại. Mỗi response 200 của nginx bảo client lưu năm field vào bảng này, nhưng encoder của nginx không giữ bảng nào, nên không bao giờ trỏ tới chúng. Ở mục 8.2, libnghttp2, thư viện HPACK của curl, giải mã lại 20 response của một kết nối và giữ 70 entry, tổng 4067 byte, mà chưa entry nào được đọc. Từ response 15, bảng đã đầy, và entry mới chỉ vào được khi đẩy ra những entry cũ cũng chưa từng được đọc.
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, nginx 1.30.9, curl 7.81.0 với nghttp2 1.43.0, OpenSSL 3.0.2, Chrome 159, Python 3.10 với zlib 1.2.11 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root, trên mạng lab của http.md với RTT 20 ms (mục 2). Không lab nào đo thời gian.

## 1. Ý chính cần nắm

> HPACK nén danh sách field của một request hay response thành một khối field. Field đã gặp thành một byte index, trỏ vào một trong hai bảng mà encoder và decoder cùng giữ. Field mới đi nguyên văn hay nén bằng một mã Huffman cố định, và có thể được thêm vào bảng cho lần sau. Không byte nào trên dây báo trạng thái của bảng, nên hai bên chỉ khớp nhau khi bên nhận làm mọi thay đổi bảng của mọi khối, theo đúng thứ tự (mục 6.1). Bảng chỉ khớp nguyên một field, không khớp từng đoạn như DEFLATE. Vì vậy độ dài của khối không giúp kẻ tấn công đoán bí mật từng ký tự một, như CRIME đã làm với SPDY (mục 10).

- **Là gì**: định dạng nén field của HTTP/2, định nghĩa ở RFC 7541 (2015). Ở mỗi chiều của kết nối, encoder của bên gửi biến danh sách field thành một khối field (field block), đi trong frame HEADERS (mục 3.3), và decoder của bên nhận dựng lại danh sách từ khối. Mỗi field được viết thành một cách biểu diễn field (field representation) trong khối, và các cách biểu diễn đặt liền nhau, không có dấu phân cách (mục 3.4). Field có sẵn trong một bảng đi bằng một index, trỏ vào một entry, tức một cặp tên và giá trị. Index từ 1 tới 61 trỏ vào bảng tĩnh (static table) của RFC, còn index từ 62 trở lên trỏ vào bảng động (dynamic table) mà hai bên dựng trong lúc kết nối chạy (mục 6.1). Field khác đi bằng literal, mang chuỗi ngay trong khối, nguyên văn hay nén Huffman, và encoder chọn có thêm field đó vào bảng động hay không (mục 5, 7).
- **Để làm gì**: bỏ phần lặp lại trong phần đầu của các request và response trên cùng một kết nối. Request đầu của curl ở mục 3.1 có khối field 32 byte, so với 79 byte phần đầu HTTP/1.1, nhờ bảng tĩnh và mã Huffman. Từ request thứ hai, field lặp lại chỉ còn một byte trỏ vào bảng động. Ba request của curl qua TLS có khối 59, 38 và 38 byte, so với 133, 138 và 137 byte của HTTP/1.1 (mục 8.1). Ba request của Chrome có khối 455, 92 rồi 38 byte (mục 8.3).
- **Vì sao cần hiểu cơ chế bên trong**: HPACK có trạng thái, và không byte nào trên dây kiểm tra trạng thái đó. Decoder tính sai kích thước entry hay bỏ qua một khối vẫn chạy tiếp, nhưng các index sau đó trỏ sai entry (mục 6.1, 6.2). Các bản cài cũng khác nhau ở các quy tắc của bên nhận. nginx 1.30.9 nhận padding Huffman dài hơn 7 bit (mục 9.2). Nó nhận cả lệnh cập nhật kích thước bảng động (dynamic table size update), lệnh đổi kích thước tối đa của bảng, khi lệnh nằm sau một field, dù RFC 7541 đòi lệnh đứng ở đầu khối (mục 6.4). nghttp2, thư viện HTTP/2 của curl, và QUICHE, thư viện chứa encoder HPACK của Chrome, từ chối lệnh đặt sai chỗ đó. Với stream mà nó từ chối, nginx chỉ giải mã phần giữ cho bảng khớp. Chuỗi Huffman lỗi của một literal không vào bảng vì vậy không làm đóng kết nối (mục 9.4). Encoder tự chọn field nào vào bảng động, và lựa chọn đó quyết định độ dài khối có để lộ một cookie hay không (mục 10).

## 2. Môi trường lab

### 2.1. Mạng, nginx và các file dùng chung

Mọi lab của note chạy trên mạng lab của [http.md mục 2.3](../../../http.md#23-môi-trường-lab), giống các lab của [2.md mục 3.1](../2.md#31-mạng-nginx-và-các-file-dùng-chung). Laptop có địa chỉ 192.168.1.10, sau một router văn phòng làm NAT. Web server có địa chỉ 198.51.100.10, và RTT giữa laptop và web server là 20 ms. Laptop phân giải `www.example.net` về web server. Lab HTTPS dùng PKI của [tls.md mục 3](../../../../tls/tls.md#3-một-kết-nối-https).

Web server chạy nginx 1.30.9, build bằng script dưới đây của http.md mục 2.3, có module HTTP/2 và debug log. Ở mức debug, bộ giải mã HPACK của nginx ghi từng bước của nó: index nào được đọc, field nào được thêm vào bảng động, và bảng còn trống bao nhiêu byte. Các mục 6 tới 9 đọc trạng thái bên trong của nginx từ những dòng này.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Build the nginx of the HTTP labs from the release tarballs, as a normal
# user and without installing it: nginx 1.30.9 (stable) with HTTP/2, TLS on
# the system OpenSSL, the WebDAV methods, the debug log, and the rewrite
# module on PCRE2 10.50, built from source because the PCRE headers are not
# installed. Downloads the tarballs unless they are in the current directory,
# prints their SHA-256, and leaves ./nginx and ./mime.types here.
#   bash build.sh
set -eu
nginx=nginx-1.30.9
pcre=pcre2-10.50
[ -f $nginx.tar.gz ] || curl -sSfO https://nginx.org/download/$nginx.tar.gz
[ -f $pcre.tar.gz ] || curl -sSfLO https://github.com/PCRE2Project/pcre2/releases/download/$pcre/$pcre.tar.gz
sha256sum $nginx.tar.gz $pcre.tar.gz
tar xzf $nginx.tar.gz
tar xzf $pcre.tar.gz
cd $nginx
./configure --with-http_v2_module --with-http_ssl_module --with-http_dav_module \
    --with-debug --with-pcre=../$pcre > ../build.log 2>&1
make -j8 >> ../build.log 2>&1
cd ..
cp $nginx/objs/nginx $nginx/conf/mime.types .
```

</details>

<details>
<summary>Output</summary>

```bash
bash build.sh
# -> ac9d2bdee6da1f98e12eedf25775048dab2ca2253a4979f54f0402eaaf414039  nginx-1.30.9.tar.gz
# -> 6b82c13aec938cc8187e31d067277160ebd2262524c3ecd2dbf392511d623e4d  pcre2-10.50.tar.gz
./nginx -V
# -> nginx version: nginx/1.30.9
# -> built by gcc 11.4.0 (Ubuntu 11.4.0-1ubuntu1~22.04.5) 
# -> built with OpenSSL 3.0.2 15 Mar 2022
# -> TLS SNI support enabled
# -> configure arguments: --with-http_v2_module --with-http_ssl_module --with-http_dav_module --with-debug --with-pcre=../pcre2-10.50
ldd ./nginx | grep -o 'libz.so.1 => [^ ]*'
# -> libz.so.1 => /lib/x86_64-linux-gnu/libz.so.1
python3 -c 'import ctypes; z = ctypes.CDLL("/lib/x86_64-linux-gnu/libz.so.1"); z.zlibVersion.restype = ctypes.c_char_p; print(z.zlibVersion().decode())'
# -> 1.2.11
```

</details>

Các lab dùng lại bốn file của 2.md mục 3.1, theo thứ tự:

1. Script dựng mạng văn phòng trong các network namespace `laptop`, `router`, `isp` và `web`.
2. Chương trình C++ bắt gói bằng socket AF_PACKET và ghi file pcap. Hình Wireshark ở mục 8.4 vẽ từ file này.
3. Script thêm độ trễ WAN và PKI.
4. Script chạy nginx trên web server. Lab đưa khối `server { ... }` vào stdin của hàm `web_start`, và đặt `WEB_LOG=debug` khi cần debug log.

<details>
<summary>Code (office.sh)</summary>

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

</details>

<details>
<summary>Code (capture.cpp)</summary>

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

</details>

<details>
<summary>Code (tlsnet.sh)</summary>

```bash
#!/bin/bash
# The TLS of the labs, added to the network of office.sh: 10 ms of delay each
# way between the router and the ISP, so the laptop is 20 ms from the web
# server, and a small PKI made with openssl in /run/tls, all keys ECDSA P-256:
#   Example Root CA        self-signed; the laptop trusts it (root.pem)
#   Example Issuing CA 1   signed by the root
#   www.example.net        signed by the issuing CA, for www.example.net and
#                          example.net
# Labs start with ". ./office.sh; . ./tlsnet.sh". The web server is the
# nginx of web.sh, with www.key and chain.pem, the leaf followed by the
# issuing CA. The servers stop when the lab script exits.
trap 'kill $(jobs -p) 2> /dev/null' EXIT
ip netns exec router tc qdisc add dev eth1 root netem delay 10ms
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms
mkdir -p /run/tls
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
cat /run/tls/www.pem /run/tls/issuing.pem > /run/tls/chain.pem
ip netns exec laptop ping -c 1 -q 198.51.100.10 > /dev/null   # fill the ARP caches before any capture

https() {                                     # https URL [CURL_OPTIONS]: curl on the laptop, trusting the lab root
    ip netns exec laptop curl -s --cacert /run/tls/root.pem --resolve www.example.net:443:198.51.100.10 "$@"
}
```

</details>

<details>
<summary>Code (web.sh)</summary>

```bash
#!/bin/bash
# nginx on the web server of office.sh, for the HTTP labs. Needs ./nginx and
# ./mime.types from build.sh in the current directory. Labs start with
# ". ./office.sh; . ./tlsnet.sh; . ./web.sh", put their files in /run/www,
# and give web_start the http-level part of the config (server blocks) on
# stdin, from a here-document or a file, never through a pipe: a function
# at the end of a pipe runs in a subshell, and web_stop would not find it.
#   web_start <<'EOF'
#   server { listen 80; server_name www.example.net; root /run/www; }
#   EOF
#   web_stop
# Logs: /run/nginx/error.log at level ${WEB_LOG:-info} (WEB_LOG=debug for the
# debug log) and /run/nginx/access.log, one line per request: method, URI,
# status, Host as received, the host name nginx used ($host), the first
# server_name of the server block that answered, and User-Agent. On the
# laptop, www.example.net and example.net resolve to the web server through
# this lab's own /etc/hosts.
trap 'kill $(jobs -p) 2> /dev/null || true' EXIT   # also when no job is left, under set -e
mkdir -p /run/nginx /run/www
cp mime.types /run/nginx/
printf '198.51.100.10 www.example.net example.net\n' > /run/hosts
mount --bind /run/hosts /etc/hosts            # seen only by this lab's mount namespace
# nginx runs as uid 1000 of a user namespace nested in the lab's. Started as
# root, it would switch its workers to user nobody, which the lab's user
# namespace does not map. A normal user binds ports below 1024 only if the
# web server's network namespace allows it.
ip netns exec web sysctl -qw net.ipv4.ip_unprivileged_port_start=0

web_start() {                                 # web_start < CONFIG: start nginx, wait for its ports
    if [ $BASHPID != $$ ]; then
        echo 'web_start: run it in the lab shell, not in a pipe or $(...)' >&2
        return 1
    fi
    {
        cat <<EOF
daemon off;
pid /run/nginx/nginx.pid;
error_log /run/nginx/error.log ${WEB_LOG:-info};
events {}
http {
    include mime.types;
    default_type application/octet-stream;
    log_format lab '\$request_method \$request_uri \$status host="\$http_host" name=\$host server=\$server_name ua="\$http_user_agent"';
    access_log /run/nginx/access.log lab;
EOF
        cat
        echo '}'
    } > /run/nginx/nginx.conf
    : > /run/nginx/error.log
    : > /run/nginx/access.log
    ip netns exec web unshare --user --map-user=1000 --map-group=1000 \
        ./nginx -p /run/nginx/ -c /run/nginx/nginx.conf -e /run/nginx/error.log 2> /dev/null &
    web=$!
    for port in $(grep -o -E 'listen +[^ ;]+' /run/nginx/nginx.conf | sed -E 's/.*[ :]//' | sort -u); do
        until ip netns exec web ss -Htln "sport = :$port" | grep -q LISTEN; do
            if ! kill -0 $web 2> /dev/null; then
                cat /run/nginx/error.log
                return 1
            fi
            sleep 0.05
        done
    done
}
web_stop() {                                  # stop the nginx of web_start
    kill $web
    wait $web || true
}
```

</details>

Mỗi script lab bắt đầu bằng `. ./office.sh`, `. ./tlsnet.sh` và `. ./web.sh`, rồi chạy bằng `unshare --user --map-root-user --net --mount bash <script>`, không cần root. Capture HTTP/2 trên TLS được giải mã bằng sharkd, bản không giao diện của Wireshark 3.6, với file key log mà curl và Chrome ghi khi có biến môi trường `SSLKEYLOGFILE`. Không lab nào của note đo thời gian.

### 2.2. Client dựng frame theo byte

Các lab gửi khối field tự dựng tới nginx bằng client dựng frame của [2.md mục 3.2](../2.md#32-chương-trình-gửi-frame-thô). Client dựng từng frame HTTP/2 theo byte, và in mỗi frame nhận được thành một dòng. Hàm `headers()` của nó nhận byte thô của một khối field, nên lab gửi được cả khối field sai luật. Client có sẵn một bộ giải mã HPACK cho response của nginx, và [2.md mục 3.3](../2.md#33-kiểm-tra-client-với-rfc-7541-và-wireshark) đã kiểm bảng Huffman của nó với RFC 7541. Note này chỉ dùng client để mở kết nối h2c, gửi frame và đọc frame trả về. Khối field gửi đi do module ở mục 2.3 dựng.

<details>
<summary>Code (h2raw.py)</summary>

```python
#!/usr/bin/env python3
# h2raw: a small HTTP/2 client for the labs. It sends exactly the bytes a
# lab builds and prints every frame it receives, decoded. It never sends a
# frame on its own: no SETTINGS ACK, no PING ACK, no WINDOW_UPDATE.
#
#   import h2raw
#   c = h2raw.connect('www.example.net', 443, tls='www.example.net', echo=True)
#   c.send(h2raw.PREFACE, h2raw.settings([(2, 0)]),
#          h2raw.headers(1, [(':method', 'GET'), (':scheme', 'https'),
#                            (':authority', 'www.example.net'), (':path', '/')]))
#   frames = c.read(until=1)          # up to END_STREAM on stream 1
#
# connect(host, port, tls=None, alpn=('h2',), keylog=None, echo=False,
#         times=False, body=0) -> conn, or None after "error: ..."
#   TCP to host:port. With tls=SNI: TLS trusting /run/tls/root.pem, the SNI
#   name checked against the certificate, the ALPN list alpn, the key log
#   appended to the file keylog; prints "tls: TLSv1.3, alpn h2". echo:
#   print each frame sent as a "-> " line; times: put the ms since the TCP
#   connect started in front of every line; body: print the first N bytes
#   of each DATA frame.
# c.send(*items)      all items in one write: one TCP segment, or one TLS
#                     record if they fit; an item is any bytes
# c.send_each(*items, gap=0)   one write per item, gap seconds apart
# c.read(until=None, idle=1.0) -> the frames read; prints a "<- " line per
#   frame and stops after the first frame that matches until: a type name
#   ('GOAWAY'), a stream id (DATA or HEADERS with END_STREAM on it) or a
#   function of the frame. Without a match it stops when nothing comes for
#   idle seconds or the connection ends, and prints how: "-- server closed
#   the connection", "-- no data for 1 s, connection still open", "--
#   connection reset by the server", "-- server closed the connection
#   without close_notify" (also in c.end). c.sent and c.frames keep every
#   frame sent and received; c.close() closes the socket.
# Frame builders, each returns bytes:
#   frame(type, flags, sid, payload, r=0)    any frame; r: the reserved bit
#   data(sid, content=b'', end=True, pad=None)          pad: padding length
#   headers(sid, fields, end=True, end_headers=True, pad=None, prio=None)
#                                           prio: (dep, weight 1-256, excl)
#   priority(sid, dep=0, weight=16, excl=0)   rst_stream(sid, code)
#   settings(pairs=(), ack=False)             pairs: [(id, value), ...]
#   push_promise(sid, promised, fields, end_headers=True, pad=None)
#   ping(payload=bytes(8), ack=False)         goaway(last, code=0, debug=b'')
#   window_update(sid, inc)       continuation(sid, fields, end_headers=True)
#   priority_update(sid, value)     RFC 9218, on stream 0, about stream sid
#   fields: [(name, value), ...], encoded by encode(fields) as an indexed
#   static entry if the name and value are in the static table, else a
#   literal without indexing (static name index if any), never Huffman; or
#   the field block itself as bytes.
# parse(data, dec=None) -> (frames, bytes after the last whole frame), for
#   any bytes; dec is an hpack() decoder that keeps its dynamic table
#   between calls. show(f) is the line printed for frame f. hex_dump(data)
#   prints offsets, hex and ASCII. A frame has type, flags, sid, r, length,
#   payload, name, and what its type carries: content, pad, dep, weight,
#   excl, code, settings, promised, ping, last, debug, inc, prio, fields
#   ([(name, value)] once END_HEADERS is seen) and sizes (HPACK dynamic
#   table size updates).
import socket
import ssl
import time

PREFACE = b'PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n'
TYPES = {0: 'DATA', 1: 'HEADERS', 2: 'PRIORITY', 3: 'RST_STREAM', 4: 'SETTINGS',
         5: 'PUSH_PROMISE', 6: 'PING', 7: 'GOAWAY', 8: 'WINDOW_UPDATE',
         9: 'CONTINUATION', 0x10: 'PRIORITY_UPDATE'}
FLAGS = {0: {1: 'END_STREAM', 8: 'PADDED'},
         1: {1: 'END_STREAM', 4: 'END_HEADERS', 8: 'PADDED', 0x20: 'PRIORITY'},
         4: {1: 'ACK'}, 5: {4: 'END_HEADERS', 8: 'PADDED'}, 6: {1: 'ACK'},
         9: {4: 'END_HEADERS'}}
SETTINGS = {1: 'HEADER_TABLE_SIZE', 2: 'ENABLE_PUSH', 3: 'MAX_CONCURRENT_STREAMS',
            4: 'INITIAL_WINDOW_SIZE', 5: 'MAX_FRAME_SIZE', 6: 'MAX_HEADER_LIST_SIZE',
            8: 'ENABLE_CONNECT_PROTOCOL', 9: 'NO_RFC7540_PRIORITIES'}
ERRORS = ['NO_ERROR', 'PROTOCOL_ERROR', 'INTERNAL_ERROR', 'FLOW_CONTROL_ERROR',
          'SETTINGS_TIMEOUT', 'STREAM_CLOSED', 'FRAME_SIZE_ERROR', 'REFUSED_STREAM',
          'CANCEL', 'COMPRESSION_ERROR', 'CONNECT_ERROR', 'ENHANCE_YOUR_CALM',
          'INADEQUATE_SECURITY', 'HTTP_1_1_REQUIRED']

# HPACK static table, RFC 7541 Appendix A; entry i is STATIC[i - 1]
STATIC = [(':authority', ''), (':method', 'GET'), (':method', 'POST'), (':path', '/'),
          (':path', '/index.html'), (':scheme', 'http'), (':scheme', 'https')] + \
    [(':status', s) for s in '200 204 206 304 400 404 500'.split()] + \
    [('accept-charset', ''), ('accept-encoding', 'gzip, deflate')] + \
    [(n, '') for n in '''accept-language accept-ranges accept access-control-allow-origin
    age allow authorization cache-control content-disposition content-encoding
    content-language content-length content-location content-range content-type cookie
    date etag expect expires from host if-match if-modified-since if-none-match if-range
    if-unmodified-since last-modified link location max-forwards proxy-authenticate
    proxy-authorization range referer refresh retry-after server set-cookie
    strict-transport-security transfer-encoding user-agent vary via
    www-authenticate'''.split()]

# Huffman code length in bits of symbols 0..256 (256 = EOS), RFC 7541
# Appendix B. The code is canonical: sorted by (length, symbol), each code is
# the previous one plus 1, shifted left when the length grows.
HUFF_LEN = [
    13, 23, 28, 28, 28, 28, 28, 28, 28, 24, 30, 28, 28, 30, 28, 28,
    28, 28, 28, 28, 28, 28, 30, 28, 28, 28, 28, 28, 28, 28, 28, 28,
    6, 10, 10, 12, 13, 6, 8, 11, 10, 10, 8, 11, 8, 6, 6, 6,
    5, 5, 5, 6, 6, 6, 6, 6, 6, 6, 7, 8, 15, 6, 12, 10,
    13, 6, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
    7, 7, 7, 7, 7, 7, 7, 7, 8, 7, 8, 13, 19, 13, 14, 6,
    15, 5, 6, 5, 6, 5, 6, 6, 6, 5, 7, 7, 6, 6, 6, 5,
    6, 7, 6, 5, 5, 6, 7, 7, 7, 7, 7, 15, 11, 14, 13, 28,
    20, 22, 20, 20, 22, 22, 22, 23, 22, 23, 23, 23, 23, 23, 24, 23,
    24, 24, 22, 23, 24, 23, 23, 23, 23, 21, 22, 23, 22, 23, 23, 24,
    22, 21, 20, 22, 22, 23, 23, 21, 23, 22, 22, 24, 21, 22, 23, 23,
    21, 21, 22, 21, 23, 22, 23, 23, 20, 22, 22, 22, 23, 22, 22, 23,
    26, 26, 20, 19, 22, 23, 22, 25, 26, 26, 26, 27, 27, 26, 24, 25,
    19, 21, 26, 27, 27, 26, 27, 24, 21, 21, 26, 26, 28, 27, 27, 27,
    20, 24, 20, 21, 22, 21, 21, 23, 22, 22, 25, 25, 24, 24, 26, 23,
    26, 27, 26, 26, 27, 27, 27, 27, 27, 28, 27, 27, 27, 27, 27, 26,
    30]


def huff_codes():                             # symbol -> code
    order = sorted(range(257), key=lambda s: (HUFF_LEN[s], s))
    codes = {}
    code = 0
    bits = HUFF_LEN[order[0]]
    for s in order:
        code <<= HUFF_LEN[s] - bits
        bits = HUFF_LEN[s]
        codes[s] = code
        code += 1
    return codes


HUFF_SYM = {(HUFF_LEN[s], c): s for s, c in huff_codes().items()}


def huff_decode(data):
    out = bytearray()
    code = bits = 0
    for byte in data:
        for i in range(7, -1, -1):
            code = code << 1 | (byte >> i) & 1
            bits += 1
            sym = HUFF_SYM.get((bits, code))
            if sym == 256:
                raise ValueError('EOS in a Huffman string')
            if sym is not None:
                out.append(sym)
                code = bits = 0
            elif bits > 30:
                raise ValueError('no Huffman code matches')
    if bits > 7 or code != (1 << bits) - 1:
        raise ValueError('Huffman padding is not a prefix of EOS')
    return bytes(out)


def text(x):
    if isinstance(x, bytes):
        return x.decode('latin-1')
    return x


def esc(s):                                   # printable ASCII as is, the rest escaped
    out = []
    for ch in s:
        if ch == '\\' or ch == '"':
            out.append('\\' + ch)
        elif ' ' <= ch <= '~':
            out.append(ch)
        elif ch == '\r':
            out.append('\\r')
        elif ch == '\n':
            out.append('\\n')
        else:
            out.append('\\x%02x' % ord(ch))
    return ''.join(out)


def quote(s):
    s = esc(text(s))
    if s == '' or ' ' in s or '"' in s:
        return '"' + s + '"'
    return s


def get_int(data, p, n):                      # HPACK integer with an n-bit prefix
    mask = (1 << n) - 1
    i = data[p] & mask
    p += 1
    if i < mask:
        return i, p
    m = 0
    while True:
        b = data[p]
        p += 1
        i += (b & 0x7f) << m
        m += 7
        if not b & 0x80:
            return i, p


def get_str(data, p):
    huff = data[p] & 0x80
    n, p = get_int(data, p, 7)
    s = data[p:p + n]
    if len(s) < n:
        raise ValueError('string past the end of the field block')
    if huff:
        s = huff_decode(s)
    return text(s), p + n


class hpack:                                  # the decoder of one direction
    def __init__(self, limit=4096):
        self.limit = limit                    # SETTINGS_HEADER_TABLE_SIZE of the decoding side
        self.size = limit                     # current maximum, set by size updates
        self.table = []                       # dynamic table, newest first
        self.block = b''                      # field block waiting for END_HEADERS

    def used(self):
        return sum(len(n) + len(v) + 32 for n, v in self.table)

    def evict(self):
        while self.table and self.used() > self.size:
            self.table.pop()

    def entry(self, i):
        if 1 <= i <= len(STATIC):
            return STATIC[i - 1]
        if 0 < i - len(STATIC) <= len(self.table):
            return self.table[i - len(STATIC) - 1]
        raise ValueError('index %d not in the tables' % i)

    def literal(self, block, p, n):
        i, p = get_int(block, p, n)
        if i:
            name = self.entry(i)[0]
        else:
            name, p = get_str(block, p)
        value, p = get_str(block, p)
        return (name, value), p

    def decode(self, block):                  # -> fields, table size updates
        fields = []
        sizes = []
        p = 0
        while p < len(block):
            b = block[p]
            if b & 0x80:
                i, p = get_int(block, p, 7)
                fields.append(self.entry(i))
            elif b & 0x40:
                f, p = self.literal(block, p, 6)
                fields.append(f)
                self.table.insert(0, f)
                self.evict()
            elif b & 0x20:
                self.size, p = get_int(block, p, 5)
                if self.size > self.limit:
                    raise ValueError('table size %d above %d' % (self.size, self.limit))
                sizes.append(self.size)
                self.evict()
            else:
                f, p = self.literal(block, p, 4)
                fields.append(f)
        return fields, sizes


def put_int(i, n, first=0):
    mask = (1 << n) - 1
    if i < mask:
        return bytes([first | i])
    out = bytearray([first | mask])
    i -= mask
    while i >= 0x80:
        out.append(i & 0x7f | 0x80)
        i >>= 7
    out.append(i)
    return bytes(out)


def put_str(s):
    s = text(s).encode('latin-1')
    return put_int(len(s), 7) + s


def encode(fields):
    out = b''
    for name, value in fields:
        name = text(name)
        value = text(value)
        names = [n for n, v in STATIC]
        if (name, value) in STATIC:
            out += put_int(STATIC.index((name, value)) + 1, 7, 0x80)
        elif name in names:
            out += put_int(names.index(name) + 1, 4) + put_str(value)
        else:
            out += b'\x00' + put_str(name) + put_str(value)
    return out


def frame(type, flags, sid, payload, r=0):
    return (len(payload).to_bytes(3, 'big') + bytes([type, flags])
            + (r << 31 | sid).to_bytes(4, 'big') + payload)


def u32(n):
    return n.to_bytes(4, 'big')


def padded(payload, pad):                     # -> payload with Pad Length and padding, flag
    if pad is None:
        return payload, 0
    return bytes([pad]) + payload + bytes(pad), 8


def block_of(fields):
    if isinstance(fields, bytes):
        return fields
    return encode(fields)


def data(sid, content=b'', end=True, pad=None):
    payload, flag = padded(content, pad)
    return frame(0, flag | int(end), sid, payload)


def headers(sid, fields, end=True, end_headers=True, pad=None, prio=None):
    payload = block_of(fields)                # prio: (dep, weight 1-256, excl)
    flags = int(end) | 4 * int(end_headers)
    if prio:
        dep, weight, excl = prio
        payload = u32(excl << 31 | dep) + bytes([weight - 1]) + payload
        flags |= 0x20
    payload, flag = padded(payload, pad)
    return frame(1, flags | flag, sid, payload)


def priority(sid, dep=0, weight=16, excl=0):
    return frame(2, 0, sid, u32(excl << 31 | dep) + bytes([weight - 1]))


def rst_stream(sid, code):
    return frame(3, 0, sid, u32(code))


def settings(pairs=(), ack=False):
    return frame(4, int(ack), 0, b''.join(i.to_bytes(2, 'big') + u32(v) for i, v in pairs))


def push_promise(sid, promised, fields, end_headers=True, pad=None):
    payload, flag = padded(u32(promised) + block_of(fields), pad)
    return frame(5, 4 * int(end_headers) | flag, sid, payload)


def ping(payload=bytes(8), ack=False):
    return frame(6, int(ack), 0, payload)


def goaway(last, code=0, debug=b''):
    return frame(7, 0, 0, u32(last) + u32(code) + debug)


def window_update(sid, inc):
    return frame(8, 0, sid, u32(inc))


def continuation(sid, fields, end_headers=True):
    return frame(9, 4 * int(end_headers), sid, block_of(fields))


def priority_update(sid, value):              # RFC 9218: sent on stream 0, about stream sid
    return frame(0x10, 0, 0, u32(sid) + text(value).encode('latin-1'))


class h2frame:
    def __init__(self, raw):
        self.length = int.from_bytes(raw[0:3], 'big')
        self.type = raw[3]
        self.flags = raw[4]
        self.r = raw[5] >> 7
        self.sid = int.from_bytes(raw[5:9], 'big') & 0x7fffffff
        self.payload = raw[9:]
        self.name = TYPES.get(self.type, 'UNKNOWN_0x%x' % self.type)
        self.text = ''                        # the decoded part of the line
        self.fields = None


def unpad(f, p):                              # -> payload without padding
    if f.flags & 8 and f.type in (0, 1, 5):
        f.pad = p[0]
        if f.pad >= len(p):
            raise ValueError('Pad Length %d, payload %d' % (f.pad, len(p)))
        return p[1:len(p) - f.pad]
    return p


def fill(f, dec):                             # decode the payload of f into its fields
    p = unpad(f, f.payload)
    words = []
    if f.flags & 8 and f.type in (0, 1, 5):
        words.append('pad %d' % f.pad)
    if f.type == 0:
        f.content = p
    elif f.type in (1, 2) and (f.type == 2 or f.flags & 0x20):
        f.dep = int.from_bytes(p[0:4], 'big') & 0x7fffffff
        f.excl = p[0] >> 7
        f.weight = p[4] + 1
        words.append('dep %d weight %d%s' % (f.dep, f.weight, ' exclusive' * f.excl))
        if f.type == 2 and len(p) != 5:
            raise ValueError('length %d' % len(p))
        p = p[5:]
    elif f.type == 3:
        f.code = int.from_bytes(p, 'big')
        words.append(error_name(f.code))
    elif f.type == 4:
        if len(p) % 6:
            raise ValueError('length %d is not a multiple of 6' % len(p))
        f.settings = [(int.from_bytes(p[i:i + 2], 'big'), int.from_bytes(p[i + 2:i + 6], 'big'))
                      for i in range(0, len(p), 6)]
        words += ['%s=%d' % (SETTINGS.get(i, '0x%x' % i), v) for i, v in f.settings]
    elif f.type == 5:
        f.promised = int.from_bytes(p[0:4], 'big') & 0x7fffffff
        words.append('promised %d' % f.promised)
        p = p[4:]
    elif f.type == 6:
        f.ping = p
        words.append(p.hex())
    elif f.type == 7:
        f.last = int.from_bytes(p[0:4], 'big') & 0x7fffffff
        f.code = int.from_bytes(p[4:8], 'big')
        f.debug = p[8:]
        words.append('last_stream_id %d %s' % (f.last, error_name(f.code)))
        if f.debug:
            words.append('debug ' + quote(f.debug))
    elif f.type == 8:
        f.inc = int.from_bytes(p, 'big') & 0x7fffffff
        words.append('increment %d' % f.inc)
    elif f.type == 0x10:
        f.prio = (int.from_bytes(p[0:4], 'big') & 0x7fffffff, text(p[4:]))
        words.append('stream %d %s' % (f.prio[0], quote(f.prio[1])))
    elif f.type not in TYPES and p:
        words.append(p[:16].hex())
    if f.type in (1, 5, 9) and dec is not None:
        dec.block += p
        if f.flags & 4:
            block = dec.block
            dec.block = b''
            f.fields, f.sizes = dec.decode(block)
            words += ['[table size %d]' % s for s in f.sizes]
            words += ['%s=%s' % (esc(n), quote(v)) for n, v in f.fields]
    f.text = ' '.join(words)


def error_name(code):
    if code < len(ERRORS):
        return ERRORS[code]
    return 'error 0x%x' % code


def flag_names(f):
    names = FLAGS.get(f.type, {})
    out = [names[b] for b in sorted(names) if f.flags & b]
    other = f.flags & ~sum(names)
    if other:
        out.append('0x%02x' % other)
    return '|'.join(out)


def show(f):
    head = '%s[%d%s] %d' % (f.name, f.sid, ' R' * f.r, f.length)
    return ' '.join(x for x in (head, flag_names(f), f.text) if x)


def take(data, dec):                          # -> (first whole frame or None, rest)
    if len(data) < 9:
        return None, data
    n = 9 + int.from_bytes(data[0:3], 'big')
    if len(data) < n:
        return None, data
    f = h2frame(data[:n])
    try:
        fill(f, dec)
    except (ValueError, IndexError) as e:
        f.text = 'malformed: %s; payload %s' % (e, f.payload[:32].hex())
    return f, data[n:]


def parse(data, dec=None):                    # -> (frames, bytes left after the last whole frame)
    frames = []
    f, data = take(data, dec)
    while f:
        frames.append(f)
        f, data = take(data, dec)
    return frames, data


def hex_dump(data):
    for i in range(0, len(data), 16):
        row = data[i:i + 16]
        chars = ''.join(chr(b) if 0x20 <= b < 0x7f else '.' for b in row)
        print('%04x  %-47s  %s' % (i, row.hex(' '), chars))


class conn:
    def __init__(self, sock, echo, times, body, start):
        self.sock = sock
        self.echo = echo
        self.times = times
        self.body = body
        self.start = start
        self.buf = b''
        self.end = None
        self.dec = hpack()                    # fields the server sends
        self.dec_sent = hpack()               # fields the client sends, for echo
        self.sent = []                        # frames sent, parsed
        self.frames = []                      # frames received

    def say(self, line):
        if self.times:
            line = '%7.1f ms %s' % ((time.monotonic() - self.start) * 1000, line)
        print(line, flush=True)

    def line(self, arrow, f):
        s = show(f)
        if f.type == 0 and self.body:
            s += ' ' + quote(f.content[:self.body])
        self.say(arrow + ' ' + s)

    def log_sent(self, item):
        if item == PREFACE:
            if self.echo:
                self.say('-> PREFACE')
            return
        frames, rest = parse(item, self.dec_sent)
        self.sent += frames
        if self.echo:
            for f in frames:
                self.line('->', f)
            if rest:
                self.say('-> %d bytes %s' % (len(rest), quote(rest)))

    def write(self, data):
        try:
            self.sock.sendall(data)
        except OSError as e:
            self.say('-- send failed: %s' % e)

    def send(self, *items):
        for item in items:
            self.log_sent(item)
        self.write(b''.join(items))

    def send_each(self, *items, gap=0):
        for i, item in enumerate(items):
            if i and gap:
                time.sleep(gap)
            self.log_sent(item)
            self.write(item)

    def more(self, idle):
        self.sock.settimeout(idle)
        try:
            chunk = self.sock.recv(65536)
        except socket.timeout:
            self.end = 'no data for %g s, connection still open' % idle
            return False
        except ConnectionResetError:
            self.end = 'connection reset by the server'
            return False
        except ssl.SSLEOFError:
            self.end = 'server closed the connection without close_notify'
            return False
        except OSError as e:
            self.end = 'error: %s' % e
            return False
        if not chunk:
            self.end = 'server closed the connection'
            return False
        self.buf += chunk
        return True

    def read(self, until=None, idle=1.0):
        got = []
        while True:
            f, self.buf = take(self.buf, self.dec)
            if f:
                got.append(f)
                self.frames.append(f)
                self.line('<-', f)
                if match(until, f):
                    return got
            elif not self.more(idle):
                break
        if self.buf:
            self.say('<- %d bytes %s' % (len(self.buf), quote(self.buf[:64])))
        self.say('-- ' + self.end)
        return got

    def close(self):
        self.sock.close()


def match(until, f):
    if until is None:
        return False
    if isinstance(until, str):
        return f.name == until
    if isinstance(until, int):
        return f.sid == until and f.type in (0, 1) and f.flags & 1
    return until(f)


def connect(host, port, tls=None, alpn=('h2',), keylog=None, echo=False, times=False, body=0):
    start = time.monotonic()
    try:
        sock = socket.create_connection((host, port))
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        if tls:
            ctx = ssl.create_default_context(cafile='/run/tls/root.pem')
            ctx.set_alpn_protocols(list(alpn))
            if keylog:
                ctx.keylog_filename = keylog
            sock = ctx.wrap_socket(sock, server_hostname=tls)
    except OSError as e:
        print('error: %s' % e, flush=True)
        return None
    c = conn(sock, echo, times, body, start)
    if tls:
        c.say('tls: %s, alpn %s' % (sock.version(), sock.selected_alpn_protocol()))
    return c
```

</details>

### 2.3. Module HPACK của note

Note tự viết lại HPACK trong một module Python, chỉ dùng thư viện chuẩn của Python 3.10. Mọi byte HPACK trong note được module này tính lại độc lập, rồi so với RFC, với Wireshark và với debug log của nginx. Module không gõ tay bảng nào. Nó đọc bảng tĩnh ([RFC 7541 Appendix A](https://www.rfc-editor.org/rfc/rfc7541#appendix-A)) và bảng mã Huffman ([RFC 7541 Appendix B](https://www.rfc-editor.org/rfc/rfc7541#appendix-B)) từ file text của RFC, tải bằng lệnh dưới đây. Dòng hash định danh bản RFC đã dùng.

<details>
<summary>Output</summary>

```bash
curl -sSfO https://www.rfc-editor.org/rfc/rfc7541.txt
sha256sum rfc7541.txt
# -> 2239d7f8fb839b69ae2e928e685559b11376888269f131512197a0e3bacf7f7a  rfc7541.txt
```

</details>

Phần chú thích đầu file là API của module:

- **Số nguyên**. `put_int` và `get_int` theo đúng hai đoạn pseudocode của [RFC 7541 mục 5.1](https://www.rfc-editor.org/rfc/rfc7541#section-5.1) (mục 4).
- **Chuỗi**. `put_str` và `get_str` viết và đọc chuỗi literal. `huff_encode` và `huff_decode` dùng mã Huffman dựng từ Appendix B (mục 5). `put_str(data)` chỉ chọn Huffman khi bản Huffman ngắn hơn bản gốc, dù chỉ một byte. Hai bản dài bằng nhau thì gửi nguyên văn.
- **Bảng động**. `table` giữ các entry, entry mới nhất đứng đầu, và tính kích thước theo [RFC 7541 mục 4.1](https://www.rfc-editor.org/rfc/rfc7541#section-4.1) (mục 6). `lines()` in bảng theo đúng dạng của RFC 7541 Appendix C.
- **Decoder**. `decoder(limit)` giải mã một khối field, với `limit` là kích thước tối đa của bảng động. Nó trả một bản ghi cho mỗi phần tử của khối, tức mỗi cách biểu diễn field và mỗi lệnh cập nhật kích thước. Bản ghi có offset, độ dài, loại, index, tên, giá trị, bit H của mỗi chuỗi, kích thước bảng trước và sau, và các entry bị đẩy ra. Bit H báo chuỗi có nén Huffman hay không (mục 5.1).
- **Encoder**. `encoder(limit)` mã hóa một danh sách field. Mặc định, field có sẵn trong một bảng được gửi bằng index, còn field khác được gửi bằng literal và thêm vào bảng động. Tham số `rep` và `huff` ép cách biểu diễn và bit H của từng field.
- **Lỗi**. Decoder báo lỗi bằng `hpack_error`. Thông điệp mở đầu bằng số mục của RFC 7541 và chép câu quy tắc bị vi phạm.

<details>
<summary>Code (hpack_codec.py)</summary>

```python
# hpack_codec.py - HPACK (RFC 7541) encoder and decoder, Python 3.10 stdlib.
# At import it reads rfc7541.txt from the current directory and parses the
# static table (Appendix A) and the Huffman code (Appendix B) from it.
# Section numbers below are RFC 7541 sections.
#
# API (names and values are str holding octets 0-255, i.e. latin-1)
#   static          61 (name, value) pairs; static[0] is index 1
#   codes           257 (code, bits) pairs; codes[256] is EOS; tree = the
#                   decoding tree (list [child_0, child_1], leaf = symbol)
#   hpack_error     raised for every decoding error; the message starts
#                   with the section it enforces and quotes its rule
#   put_int(value, n, first=0) -> bytes  n-bit prefix integer (5.1); first =
#                   the bits above the prefix in the first octet
#   get_int(data, pos, n) -> (value, pos)      no limit on the value
#   huff_encode(data) -> bytes, huff_decode(data) -> bytes  (5.2, App. B)
#   put_str(data, huff=None) -> bytes   None: Huffman only if strictly shorter
#   get_str(data, pos) -> (data, h_bit, pos)
#   entry_size(name, value) -> len(name) + len(value) + 32   (4.1)
#   table(limit)    dynamic table: .entries [(name, value)] newest first,
#                   .size, .limit, .get(index) (static and dynamic),
#                   .find(name, value) -> (pair index or 0, name index or 0),
#                   .add(name, value) and .resize(limit) -> evicted entries
#                   oldest first, .lines() -> the table in the format of
#                   Appendix C, "[  1] (s =  55) a: b" lines and the line
#                   "      Table size:  55"
#   decoder(limit=4096)  .limit (SETTINGS_HEADER_TABLE_SIZE of this side),
#                   .table, .decode(block) -> one dict per representation:
#                   off len kind index name value name_h value_h new_size
#                   evicted before after; kind: indexed incremental without
#                   never size_update; index None for a literal name;
#                   before/after = dynamic table size around it. The table
#                   is kept between blocks; on an error it keeps the fields
#                   decoded before the error.
#   encoder(limit=4096)  .table, .encode(fields, huff=None) -> bytes;
#                   field = (name, value[, rep[, huff]]); rep None: indexed
#                   if the pair is in a table, else incremental; rep
#                   "indexed" "incremental" "without" "never" forces it; a
#                   literal names the smallest index with that name; one huff
#                   choice (True, False, None) covers name and value.
#                   .set_size(*sizes): the next block starts with one dynamic
#                   table size update per size, in order.
import re


class hpack_error(Exception):
    pass


def _load():
    lines = open("rfc7541.txt", encoding="ascii").read().split("\n")
    a = lines.index("Appendix A.  Static Table Definition")
    b = lines.index("Appendix B.  Huffman Code", a)
    c = lines.index("Appendix C.  Examples", b)
    stat, huff = [], []
    for line in lines[a:b]:
        m = re.match(r" +\| (\d+) +\| (\S+) +\| (.*?) *\|$", line)
        if m:
            if int(m[1]) != len(stat) + 1:
                raise SystemExit("rfc7541.txt: static row out of order: "
                                 + line)
            stat.append((m[2], m[3]))
    for line in lines[b:c]:
        m = re.search(r"\( *(\d+)\)  \|([01|]+) +([0-9a-f]+) +\[ *(\d+)\]$",
                      line)
        if m:
            bits = m[2].replace("|", "")
            if (int(m[1]) != len(huff) or len(bits) != int(m[4])
                    or int(bits, 2) != int(m[3], 16)):
                raise SystemExit("rfc7541.txt: bad Huffman row: " + line)
            huff.append((int(m[3], 16), int(m[4])))
    if len(stat) != 61 or len(huff) != 257:
        raise SystemExit("rfc7541.txt: parsed %d static entries and %d"
                         " Huffman codes, expected 61 and 257"
                         % (len(stat), len(huff)))
    return stat, huff


static, codes = _load()
EOS = 256


def _tree():
    # Binary decoding tree: an internal node is a list [child_0, child_1],
    # a leaf is the symbol (int 0-256).
    root = [None, None]
    for sym, (code, bits) in enumerate(codes):
        node = root
        for i in range(bits - 1, 0, -1):
            b = (code >> i) & 1
            if node[b] is None:
                node[b] = [None, None]
            node = node[b]
        node[code & 1] = sym
    return root


tree = _tree()


def put_int(value, n, first=0):
    top = (1 << n) - 1
    if value < top:
        return bytes([first | value])
    out = [first | top]
    value -= top
    while value >= 128:
        out.append(value % 128 + 128)
        value //= 128
    out.append(value)
    return bytes(out)


def get_int(data, pos, n):
    if pos >= len(data):
        raise hpack_error("5.1: integer truncated: no prefix octet")
    top = (1 << n) - 1
    value = data[pos] & top
    pos += 1
    if value < top:
        return value, pos
    m = 0
    while True:
        if pos >= len(data):
            raise hpack_error("5.1: integer truncated: one more octet"
                              " announced, none left")
        b = data[pos]
        pos += 1
        value += (b & 127) << m
        m += 7
        if b & 128 == 0:
            return value, pos


def huff_encode(data):
    acc, nbits = 0, 0
    for c in data:
        code, bits = codes[c]
        acc = (acc << bits) | code
        nbits += bits
    pad = -nbits % 8
    # padding = the most significant bits of EOS, which are all 1 (5.2)
    acc = (acc << pad) | ((1 << pad) - 1)
    return acc.to_bytes((nbits + pad) // 8, "big")


def huff_decode(data):
    out = bytearray()
    node = tree
    pad_bits, pad_ones = 0, True
    for byte in data:
        for i in range(7, -1, -1):
            b = (byte >> i) & 1
            node = node[b]
            pad_bits += 1
            pad_ones = pad_ones and b == 1
            if isinstance(node, int):
                if node == EOS:
                    raise hpack_error("5.2: A Huffman-encoded string literal"
                                      " containing the EOS symbol MUST be"
                                      " treated as a decoding error.")
                out.append(node)
                node = tree
                pad_bits, pad_ones = 0, True
    if pad_bits > 7:
        raise hpack_error("5.2: A padding strictly longer than 7 bits MUST be"
                          " treated as a decoding error. (padding %d bits)"
                          % pad_bits)
    if not pad_ones:
        raise hpack_error("5.2: A padding not corresponding to the most"
                          " significant bits of the code for the EOS symbol"
                          " MUST be treated as a decoding error.")
    return bytes(out)


def put_str(data, huff=None):
    # RFC 7541 leaves the choice to the encoder; None picks Huffman only
    # when it is strictly shorter, so a tie keeps the raw octets.
    h = huff_encode(data)
    if huff is None:
        huff = len(h) < len(data)
    if huff:
        return put_int(len(h), 7, 0x80) + h
    return put_int(len(data), 7) + bytes(data)


def get_str(data, pos):
    if pos >= len(data):
        raise hpack_error("5.2: string truncated: no length octet")
    h = data[pos] >> 7
    n, pos = get_int(data, pos, 7)
    if pos + n > len(data):
        raise hpack_error("5.2: string truncated: length %d, %d octets left"
                          % (n, len(data) - pos))
    raw = data[pos:pos + n]
    if h:
        raw = huff_decode(raw)
    return raw, h, pos + n


def entry_size(name, value):
    return len(name) + len(value) + 32          # 4.1


class table:
    def __init__(self, limit=4096):
        self.entries = []                       # newest first (2.3.2)
        self.size = 0
        self.limit = limit

    def _evict(self, room):
        gone = []
        while self.entries and self.size > room:
            e = self.entries.pop()              # oldest end (4.3, 4.4)
            self.size -= entry_size(*e)
            gone.append(e)
        return gone

    def add(self, name, value):
        # The caller has already copied a referenced name, so evicting
        # that entry here is harmless (4.4, last paragraph).
        n = entry_size(name, value)
        gone = self._evict(self.limit - n)
        if n <= self.limit:                     # else the table stays empty
            self.entries.insert(0, (name, value))
            self.size += n
        return gone

    def resize(self, limit):
        self.limit = limit
        return self._evict(limit)               # 4.3

    def get(self, index):
        if index < 1 or index > len(static) + len(self.entries):
            raise hpack_error("2.3.3: index %d: Indices strictly greater than"
                              " the sum of the lengths of both tables MUST be"
                              " treated as a decoding error." % index)
        if index <= len(static):
            return static[index - 1]
        return self.entries[index - len(static) - 1]

    def find(self, name, value):
        # (smallest index of the pair or 0, smallest index of the name or 0)
        named = 0
        for i, e in enumerate(static + self.entries, 1):
            if e[0] == name:
                named = named or i
                if e[1] == value:
                    return i, named
        return 0, named

    def lines(self):
        out = ["[%3d] (s = %3d) %s: %s" % (i, entry_size(*e), e[0], e[1])
               for i, e in enumerate(self.entries, 1)]
        return out + ["      Table size: %3d" % self.size]


class decoder:
    def __init__(self, limit=4096):
        self.limit = limit                      # SETTINGS_HEADER_TABLE_SIZE
        self.table = table(limit)

    def _string(self, block, pos):
        raw, h, pos = get_str(block, pos)
        return raw.decode("latin-1"), h, pos

    def decode(self, block):
        out = []
        pos = 0
        fields = 0
        while pos < len(block):
            b = block[pos]
            r = dict(off=pos, kind=None, index=None, name=None, value=None,
                     name_h=None, value_h=None, new_size=None, evicted=[],
                     before=self.table.size)
            if b & 0x80:                        # 1xxxxxxx  6.1
                r["kind"] = "indexed"
                r["index"], pos = get_int(block, pos, 7)
                if r["index"] == 0:
                    raise hpack_error("6.1: The index value of 0 is not used."
                                      " It MUST be treated as a decoding"
                                      " error ...")
                r["name"], r["value"] = self.table.get(r["index"])
            elif b & 0xe0 == 0x20:              # 001xxxxx  6.3
                # Reading of 4.2 implemented: one or more size updates may
                # open a block; one after a field representation is an error.
                if fields:
                    raise hpack_error("4.2: size update after a field: This"
                                      " dynamic table size update MUST occur"
                                      " at the beginning of the first header"
                                      " block following the change to the"
                                      " dynamic table size.")
                r["kind"] = "size_update"
                r["new_size"], pos = get_int(block, pos, 5)
                if r["new_size"] > self.limit:
                    raise hpack_error("6.3: size %d > limit %d: A value that"
                                      " exceeds this limit MUST be treated as"
                                      " a decoding error."
                                      % (r["new_size"], self.limit))
                r["evicted"] = self.table.resize(r["new_size"])
            else:
                if b & 0x40:                    # 01xxxxxx  6.2.1
                    r["kind"], n = "incremental", 6
                elif b & 0x10:                  # 0001xxxx  6.2.3
                    r["kind"], n = "never", 4
                else:                           # 0000xxxx  6.2.2
                    r["kind"], n = "without", 4
                r["index"], pos = get_int(block, pos, n)
                if r["index"]:
                    r["name"] = self.table.get(r["index"])[0]
                else:
                    r["index"] = None
                    r["name"], r["name_h"], pos = self._string(block, pos)
                r["value"], r["value_h"], pos = self._string(block, pos)
                if r["kind"] == "incremental":
                    r["evicted"] = self.table.add(r["name"], r["value"])
            if r["kind"] != "size_update":
                fields += 1
            r["len"] = pos - r["off"]
            r["after"] = self.table.size
            out.append(r)
        return out


class encoder:
    def __init__(self, limit=4096):
        self.table = table(limit)
        self.pending = []

    def set_size(self, *sizes):
        self.pending = list(sizes)

    def encode(self, fields, huff=None):
        out = bytearray()
        for n in self.pending:
            out += put_int(n, 5, 0x20)
            self.table.resize(n)
        self.pending = []
        for f in fields:
            name, value = f[0], f[1]
            rep = f[2] if len(f) > 2 else None
            h = f[3] if len(f) > 3 else huff
            both, named = self.table.find(name, value)
            if rep == "indexed" and not both:
                raise ValueError("not in a table: %s: %s" % (name, value))
            if both and rep in (None, "indexed"):
                out += put_int(both, 7, 0x80)
                continue
            rep = rep or "incremental"
            if rep == "incremental":
                out += put_int(named, 6, 0x40)
            else:
                out += put_int(named, 4, 0x10 if rep == "never" else 0)
            if not named:
                out += put_str(name.encode("latin-1"), h)
            out += put_str(value.encode("latin-1"), h)
            if rep == "incremental":
                self.table.add(name, value)
        return bytes(out)
```

</details>

Chương trình dưới đây kiểm module với mọi ví dụ của [RFC 7541 Appendix C](https://www.rfc-editor.org/rfc/rfc7541#appendix-C), đọc từ cùng file `rfc7541.txt`. Mục 4 và 5 dùng lại các hàm của nó, mục 6.1 và 6.2 chạy nó với tham số để in từng ví dụ, còn mục 7.4 chạy cả bộ ví dụ và đọc kết quả.

<details>
<summary>Code (vec_check.py)</summary>

```python
# vec_check.py - checks hpack_codec.py against every example of RFC 7541
# Appendix C, parsed from rfc7541.txt (only the section numbers are typed).
#   python3 vec_check.py            all vectors, tables, evictions, summary
#   python3 vec_check.py C.3.1 ...  field table of the named blocks
import re
import sys
import hpack_codec as hc


def sections():
    # Appendix C without page footers and headers, keyed by section number
    lines = open("rfc7541.txt", encoding="ascii").read().split("\n")
    a = lines.index("Appendix C.  Examples")
    b = lines.index("Acknowledgments", a)
    out, cur = {}, None
    for line in lines[a:b]:
        if line.startswith(("Peon & Ruellan ", "RFC 7541 ", "\f")):
            continue
        m = re.match(r"(C\.\d(\.\d)?)\.  ", line)
        if m:
            cur = out[m[1]] = [line]
        elif cur is not None:
            cur.append(line)
    return out


def after(sec, start, stop=None):
    # non-empty lines after the line starting with start, up to stop
    i = next(k for k, s in enumerate(sec) if s.strip().startswith(start))
    out = []
    for s in sec[i + 1:]:
        if stop and s.strip().startswith(stop):
            break
        if s.strip():
            out.append(s)
    return out


def field(s):
    s = s.strip()
    i = s.index(": ", 1)
    return s[:i], s[i + 2:]


def block_vector(sec):
    v = {"id": sec[0].split(".  ")[0]}
    dump = after(sec, "Hex dump of encoded data:", "Decoding process:")
    v["hex"] = bytes.fromhex("".join(s.split("|")[0] for s in dump)
                             .replace(" ", ""))
    v["fields"] = [field(s) for s in after(sec, "Header list to encode:",
                                           "Hex dump of encoded data:")]
    v["decoded"] = [field(s) for s in after(sec, "Decoded header list:")]
    t = next(s for s in sec if s.strip().startswith("Dynamic"))
    v["table"] = []
    if not t.endswith("empty."):
        # an entry the RFC wraps onto a second line is joined with one space
        for s in after(sec, t.strip(), "Decoded header list:"):
            if s.strip().startswith(("[", "Table size:")):
                v["table"].append(s[3:])
            else:
                v["table"][-1] += " " + s.strip()
    return v


def int_vector(sec):
    text = " ".join(sec)
    rows = [re.findall(r"\| ([X01]) ", s + " ") for s in sec
            if re.match(r"   \|( [X01] \|){8}", s)]
    return {"id": sec[0].split(".  ")[0],
            "value": int(re.search(r"Encoding (\d+)", text)[1]),
            "n": int(re.search(r"(\d+)-[Bb]it [Pp]refix", text)[1]),
            "bits": ["".join(r) for r in rows]}


def table_flag(dec, v):
    if not v["table"]:
        return not dec.table.entries and dec.table.size == 0
    return dec.table.lines() == v["table"]


def choices(v, recs):
    # representation and H bit of each field, taken from the decoded RFC block
    out = []
    for (name, value), r in zip(v["fields"], recs):
        rep = r["kind"]
        h = r["value_h"]
        if r["name_h"] is not None and r["name_h"] != h:
            raise SystemExit("%s: name and value H bits differ" % v["id"])
        out.append((name, value, rep, None if h is None else bool(h)))
    return out


def short_hex(b):
    if len(b) <= 8:
        return b.hex()
    return b[:4].hex() + ".." + b[-2:].hex()


def where(index):
    if index > len(hc.static):
        return "%d (dynamic %d)" % (index, index - len(hc.static))
    return "%d (static)" % index


def parts(block, r):
    # (octets, meaning) of each part of one representation
    n = {"indexed": 7, "incremental": 6, "size_update": 5}.get(r["kind"], 4)
    pat = {"indexed": "1", "incremental": "01", "size_update": "001",
           "without": "0000", "never": "0001"}[r["kind"]]
    value, pos = hc.get_int(block, r["off"], n)
    text = "%s + %d-bit prefix %d" % (pat, n, value)
    if r["kind"] == "size_update":
        text += ": new maximum size"
    elif value:
        text += ": name of index %d (%s)" % (value, r["name"])
    else:
        text += ": literal name follows"
    out = [(block[r["off"]:pos], text)]
    strings = []
    if r["name_h"] is not None:
        strings.append(("name", r["name"]))
    if r["value_h"] is not None:
        strings.append(("value", r["value"]))
    for what, plain in strings:
        h = block[pos] >> 7
        length, start = hc.get_int(block, pos, 7)
        out.append((block[pos:start], "H=%d, %s length %d (7-bit prefix)"
                    % (h, what, length)))
        form = "Huffman" if h else "raw"
        out.append((block[start:start + length], "%s, %s: %s"
                    % (what, form, plain)))
        pos = start + length
    return out


def field_table(v, block, recs):
    print("%s field block: %d octets, %d representations"
          % (v["id"], len(block), len(recs)))
    for i in range(0, len(block), 16):
        print("%4d  %s" % (i, " ".join("%02x" % b for b in block[i:i + 16])))
    print(" off len  bytes             representation  index           "
          "field / part")
    for r in recs:
        index = ""
        if r["index"] is not None:
            index = where(r["index"])
        print("%4d %3d  %-16s  %-14s  %-14s  %s: %s"
              % (r["off"], r["len"], short_hex(block[r["off"]:r["off"]
                 + r["len"]]), r["kind"], index, r["name"], r["value"]))
        if r["kind"] == "indexed":
            continue
        off = r["off"]
        for b, text in parts(block, r):
            print("%4d %3d  %-16s    %s" % (off, len(b), short_hex(b), text))
            off += len(b)
        if r["kind"] == "incremental":
            print("%10s  table size %d -> %d, %d evicted"
                  % ("", r["before"], r["after"], len(r["evicted"])))


def evictions(v, recs, lim):
    for r in recs:
        if r["kind"] != "incremental" or not r["evicted"]:
            continue
        n = hc.entry_size(r["name"], r["value"])
        print("  %s off %d add %s (%d + %d + 32 = %d): %d + %d = %d > %d"
              % (v["id"], r["off"], r["name"], len(r["name"]),
                 len(r["value"]), n, r["before"], n, r["before"] + n, lim))
        size = r["before"]
        for name, value in r["evicted"]:
            e = hc.entry_size(name, value)
            print("      evict %s: %s (s = %d): %d - %d = %d"
                  % (name, value, e, size, e, size - e))
            size -= e
        print("      add: %d + %d = %d <= %d" % (size, n, size + n, lim))


def limit(secs, seq):
    # C.5 and C.6: "The HTTP/2 setting parameter SETTINGS_HEADER_TABLE_SIZE
    # is set to the value of 256 octets, causing some evictions to occur."
    text = " ".join(" ".join(secs[seq]).split())
    m = re.search(r"SETTINGS_HEADER_TABLE_SIZE is set to the value of (\d+)",
                  text)
    if m:
        return int(m[1])
    return 4096                 # initial SETTINGS_HEADER_TABLE_SIZE


def kinds(recs):
    out = []
    for r in recs:
        k = r["kind"][:3]
        if r["value_h"] is not None:
            k += "/H%d" % r["value_h"]
        out.append(k)
    return out


def run_all(secs):
    count = {"blocks": 0, "fields": 0, "table": 0, "bytes": 0, "default": 0,
             "evicted": 0}
    ints = [int_vector(secs["C.1.%d" % i]) for i in (1, 2, 3)]
    ok_int = 0
    for v in ints:
        got = hc.put_int(v["value"], v["n"])
        bits = ["{:08b}".format(b) for b in got]
        ok = len(bits) == len(v["bits"]) and all(
            x in ("X", y) for r, g in zip(v["bits"], bits)
            for x, y in zip(r, g)) and v["bits"][0].count("X") == 8 - v["n"]
        ok = ok and hc.get_int(got, 0, v["n"]) == (v["value"], len(got))
        ok_int += ok
        print("%s value %d, %d-bit prefix: RFC %s, put_int %s (%s) %s"
              % (v["id"], v["value"], v["n"], " ".join(v["bits"]), got.hex(),
                 " ".join(bits), "ok" if ok else "DIFF"))
    seqs = [["C.2.%d" % i] for i in (1, 2, 3, 4)]
    seqs += [["C.%d.%d" % (s, i) for i in (1, 2, 3)] for s in (3, 4, 5, 6)]
    for seq in seqs:
        lim = limit(secs, seq[0][:3])
        dec, enc, dflt = hc.decoder(lim), hc.encoder(lim), hc.encoder(lim)
        dflt_dec = hc.decoder(lim)
        for bid in seq:
            v = block_vector(secs[bid])
            recs = dec.decode(v["hex"])
            got = [(r["name"], r["value"]) for r in recs]
            f_ok = got == v["decoded"] == v["fields"]
            t_ok = table_flag(dec, v)
            b_ok = enc.encode(choices(v, recs)) == v["hex"]
            d_out = dflt.encode(v["fields"])
            d_ok = d_out == v["hex"]
            d_kinds = kinds(dflt_dec.decode(d_out))
            gone = sum(len(r["evicted"]) for r in recs)
            for k, ok in (("fields", f_ok), ("table", t_ok), ("bytes", b_ok),
                          ("default", d_ok)):
                count[k] += ok
            count["blocks"] += 1
            count["evicted"] += gone
            print("%s %3d octets  fields %s  table %s  bytes %s  default %s"
                  "  evicted %d  [%s]"
                  % (bid, len(v["hex"]), *("ok" if x else "DIFF" for x in
                     (f_ok, t_ok, b_ok, d_ok)), gone, " ".join(kinds(recs))))
            for (name, _), k, d in zip(v["fields"], kinds(recs), d_kinds):
                if k != d:
                    print("    default policy: %s %s, RFC %s"
                          % (name, d, k))
            if not d_ok:
                print("    default policy: %d octets, RFC %d"
                      % (len(d_out), len(v["hex"])))
            if bid[:3] in ("C.3", "C.5"):
                for s in dec.table.lines():
                    print("    " + s)
            if bid[:3] == "C.5":
                evictions(v, recs, lim)
    print("summary: integers %d/%d; blocks %d: fields %d, table %d, bytes %d,"
          " default policy %d; entries evicted %d"
          % (ok_int, len(ints), count["blocks"], count["fields"],
             count["table"], count["bytes"], count["default"],
             count["evicted"]))


def run_fields(secs, ids):
    for bid in ids:
        dec = hc.decoder(limit(secs, bid[:3]))
        seq = [bid]
        if bid[:3] != "C.2":
            seq = ["%s.%d" % (bid[:3], i) for i in range(1, int(bid[-1]) + 1)]
        for prev in seq:
            v = block_vector(secs[prev])
            recs = dec.decode(v["hex"])
        field_table(v, v["hex"], recs)


if __name__ == "__main__":
    if len(sys.argv) > 1:
        run_fields(sections(), sys.argv[1:])
    else:
        run_all(sections())
```

</details>

### 2.4. Độ lặp lại của các lab

Output của các lab trong mục này không chứa thời gian, port hay pid, nên nó không đổi giữa các lần chạy. Mục này chạy lại từng nhóm chương trình nhiều lần và đếm số Output khác nhau. Các lab bắt gói curl và Chrome ở mục 8 thì có `date` và `etag` đổi theo lần chạy, và mục 8.5 đo riêng khác biệt đó. Các chương trình gửi khối field tới nginx ở mục 6, 7.1 và 9.2 dùng chung thư viện ở mục 6.3. Thư viện này bỏ thời gian, pid và số hiệu kết nối khỏi mỗi dòng log, và chỉ in `:status` của response. Chương trình dưới đây chạy mỗi chương trình đó mười lần với cùng một nginx và đếm số Output khác nhau theo hash.

<details>
<summary>Code (dec_runs.py)</summary>

```python
# dec_runs.py - run-to-run variation: runs each dec_*.py program of the lab
# ten times against the same nginx and counts the distinct outputs (by
# sha256 of the whole output).
#   (in the lab) ip netns exec laptop python3 dec_runs.py
import hashlib
import subprocess

RUNS = 10
for prog in ('dec_rep.py', 'dec_evict.py', 'dec_size.py', 'dec_err.py'):
    seen = {}
    for i in range(RUNS):
        out = subprocess.run(['python3', prog], capture_output=True, check=True).stdout
        h = hashlib.sha256(out).hexdigest()[:16]
        seen[h] = seen.get(h, 0) + 1
    print('%-13s %d runs, %d lines, %d distinct outputs: %s'
          % (prog, RUNS, out.count(b'\n'), len(seen), ' '.join('%s x%d' % kv for kv in seen.items())))
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash dec_lab.sh dec_runs.py
# -> dec_rep.py    10 runs, 106 lines, 1 distinct outputs: 1e509f384c5d28f7 x10
# -> dec_evict.py  10 runs, 277 lines, 1 distinct outputs: 9f77a55877fd63b8 x10
# -> dec_size.py   10 runs, 289 lines, 1 distinct outputs: 858f35d6361ab2c0 x10
# -> dec_err.py    10 runs, 619 lines, 1 distinct outputs: 1bb752e42cdc25ef x10
```

</details>

Mỗi chương trình cho đúng một Output qua mười lần chạy, và số dòng bằng số dòng của các Output ở mục 6, 7.1 và 9.2. Bốn chương trình chỉ dùng module cũng vậy. Đó là các chương trình kiểm module (mục 2.3), in số nguyên (mục 4), đo mã Huffman (mục 5.2) và thử lỗi giải mã (mục 9.1). Chúng chỉ đọc `rfc7541.txt` và hằng số của chính chúng. Mười lần chạy cả bốn cho cùng một hash.

<details>
<summary>Output</summary>

```bash
for i in 1 2 3 4 5 6 7 8 9 10; do { python3 vec_check.py; python3 vec_errors.py; python3 vec_int.py; python3 vec_huff.py; } | sha256sum; done | sort | uniq -c
# ->      10 9f2e3d69226c06860b5d971b2ddd38586c36f7ba3a73f5a0bc5b363b2c43fa99  -
```

</details>

Các chương trình của mục 10 chỉ dùng chuỗi cố định, nên mười lần chạy mỗi chương trình cho cùng một Output. Chương trình dưới đây chạy mỗi chương trình đó mười lần và đếm số Output khác nhau.

<details>
<summary>Code</summary>

```bash
# crime_rerun.sh - run every program of this lab 10 times and print, per
# program, how many distinct outputs the 10 runs gave (1 = all identical).
# Run: bash crime_rerun.sh
for p in "crime_deflate.py" "crime_tokens.py" \
         "crime_hpack.py incremental" \
         "crime_hpack.py never" "crime_huff.py"; do
    n=$(for i in 1 2 3 4 5 6 7 8 9 10; do python3 $p | sha256sum; done \
        | sort -u | wc -l)
    echo "$p: 10 runs, $n distinct output(s)"
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash crime_rerun.sh
# -> crime_deflate.py: 10 runs, 1 distinct output(s)
# -> crime_tokens.py: 10 runs, 1 distinct output(s)
# -> crime_hpack.py incremental: 10 runs, 1 distinct output(s)
# -> crime_hpack.py never: 10 runs, 1 distinct output(s)
# -> crime_huff.py: 10 runs, 1 distinct output(s)
```

</details>

Ba lab ở mục 7.2, 7.3 và 9.4 được chạy lại cả bài, mỗi lần trong namespace mới. Lab của stream bị từ chối cho cùng một md5 qua ba lần chạy.

<details>
<summary>Output</summary>

```bash
for i in 1 2 3; do unshare --user --map-root-user --net --mount bash dec_refused.sh | md5sum; done
# -> 16ca93a1cdeda0697880da63b15e75bf  -
# -> 16ca93a1cdeda0697880da63b15e75bf  -
# -> 16ca93a1cdeda0697880da63b15e75bf  -
```

</details>

Lab proxy chạy năm lần qua script dưới đây. Script đếm số Output khác nhau và in mọi dòng khác với lần chạy đầu.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Runs proxy_lab.sh five times, each in a new set of namespaces, keeps each
# output in proxy_run1.txt ... proxy_run5.txt, counts the distinct outputs
# and prints every line in which a run differs from run 1.
#   bash proxy_runs.sh
set -e
for i in 1 2 3 4 5; do
    unshare --user --map-root-user --net --mount bash proxy_lab.sh > proxy_run$i.txt
done
wc -l < proxy_run1.txt
for i in 1 2 3 4 5; do
    md5sum < proxy_run$i.txt
done | sort | uniq -c
for i in 2 3 4 5; do
    diff proxy_run1.txt proxy_run$i.txt || true
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash proxy_runs.sh
# -> 182
# ->       5 0333ac7b3045fe56f0123fd9dcf37bd5  -
```

</details>

Mỗi lần chạy in 182 dòng, và năm Output có cùng một md5. Số thứ tự gói trong capture, số hiệu kết nối của nginx và thứ tự các dòng access log vì vậy giống nhau ở cả năm lần. Lab cookie của curl cho cùng một sha256 qua ba lần chạy.

<details>
<summary>Output</summary>

```bash
for i in 1 2 3; do unshare --user --map-root-user --net --mount bash curl_idx.sh > curl_idx.run$i; done; sha256sum curl_idx.run1 curl_idx.run2 curl_idx.run3
# -> d70e956f9f8a9525e70b7c589bab7174d857f154216752d094ece9e258053274  curl_idx.run1
# -> d70e956f9f8a9525e70b7c589bab7174d857f154216752d094ece9e258053274  curl_idx.run2
# -> d70e956f9f8a9525e70b7c589bab7174d857f154216752d094ece9e258053274  curl_idx.run3
```

</details>

## 3. Tổng quan về HPACK

### 3.1. Cùng một request ở hai dạng

[http.md mục 9.2](../../../http.md#92-cùng-một-get-theo-năm-cách) gửi cùng một GET theo năm cách. Qua h2c, frame HEADERS của request dài 41 byte, gồm 9 byte header của frame và 32 byte khối field. Lab dưới đây giải mã đúng 32 byte đó. curl gửi GET `http://www.example.net/` hai lần trong cùng một capture, một lần qua h2c với prior knowledge và một lần qua HTTP/1.1. Chương trình Python lấy frame HEADERS đầu tiên từ payload TCP của kết nối h2c và giải mã khối field bằng module. Sau đó nó đặt từng field cạnh dòng tương ứng trong phần đầu HTTP/1.1 của kết nối kia.

Thư viện đọc capture dưới đây là thư viện chung của các lab bắt gói ở mục 3, 7 và 8. Nó hỏi sharkd các byte cần thiết: payload TCP với h2c, hay các record TLS đã giải mã với h2. Nó tự cắt mỗi chiều của kết nối thành frame HTTP/2, rồi đưa khối field của mỗi HEADERS cho module, mỗi chiều một decoder. Với h2, nó còn đọc cách sharkd dissect từng field, để so với module.

<details>
<summary>Code (real_h2c.sh)</summary>

```bash
#!/bin/bash
# Part 1: the hub's GET over h2c (HTTP/2 with prior knowledge on port 80),
# then the same URL over HTTP/1.1, both captured at the laptop into
# real_h2c.pcap; real_h2c.py takes the field block and the HTTP/1.1 head
# out of the TCP payloads and compares them field by field.
#   unshare --user --map-root-user --net --mount bash real_h2c.sh
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
printf 'hello\n' > /run/www/index.html
web_start <<'EOF2'
server { listen 80; http2 on; server_name www.example.net; root /run/www; }
EOF2
./capture laptop:eth0 1500 real_h2c.pcap & cap=$!
sleep 0.2
ip netns exec laptop curl -s -o /dev/null --http2-prior-knowledge http://www.example.net/
ip netns exec laptop curl -s -o /dev/null --http1.1 http://www.example.net/
wait $cap
web_stop
cat /run/nginx/access.log
python3 real_h2c.py real_h2c.pcap
```

</details>

<details>
<summary>Code (real_lib.py)</summary>

```python
# real_lib.py - what the lab-real programs share: reading a capture with
# sharkd, cutting each direction of each TCP connection into HTTP/2 frames,
# and printing HPACK records of hpack_codec.py.
#   sk = shark(pcap, keylog=None)   one "sharkd -" process, capture loaded
#   conns(sk) -> {client port: {"c2s": dirn, "s2c": dirn}}; a dirn holds
#     .data (the bytes of that direction: TCP payloads, or for TLS the
#     decrypted application data records) and .parts [(start, frame)]
#   dirn.frame_of(off) -> capture frame that carried byte off of .data
#   h2_frames(data) -> [(off, type, flags, sid, payload)]
#   settings(conn) -> [(direction, capture frame, "NAME=value, ...",
#     {id: value})] for every SETTINGS frame that is not an ACK
#   block_of(flags, payload) -> field block (padding and priority removed)
#   shark_fields(sk, n) -> [[(name, value, kind, index)] per HEADERS frame]
#   decode_all(conn, limits, head=None, client) -> (done, snaps): every
#     HEADERS block of the connection decoded with one decoder per
#     direction (limits: {"c2s": n, "s2c": n}), in stream order; done:
#     [(direction, capture frame, sid, block, records)], snaps: (entries,
#     size) of the request table after each request block. With head (a
#     function of the done tuple giving a title line) it prints per block
#     the title, the hex dump of a request block, the records and the
#     dynamic table after it
#   shark_compare(sk, done) -> a line per field where the module and sharkd
#     differ in name, value, representation or index, then the counts;
#     done: [(direction, capture frame, sid, block, records)]
#   hex_lines(data) -> "0000  82 84 ...  ascii" lines
#   nginx_groups(file) -> nginx's HPACK debug lines, one list per HEADERS
#   nginx_check(recs, snaps, groups) -> per request block: the indexes the
#     module decoded and those nginx logged ("get indexed"), and nginx's
#     table rebuilt from "table add" and "table account" next to the
#     module's table (snaps: (entries, size) after each block)
#   rec_line(r, data, base=0, full=False) -> one line for a record of
#     decoder.decode(): offset (+ base), length, bytes (the first 5),
#     kind, index, H bits of name and value ("-": no string, the name or
#     the field comes from an index), name: value; full: all the bytes
#     on a second line
#   literals(recs) -> [(field name, "name" or "value", H bit, raw length,
#     Huffman length, padding bits, string)] for every string literal
#   strings(recs) -> one line per string literal, from literals()
#   huff_rule(done) -> lines: the string literals of the request blocks and
#     how many have H=1 exactly when the Huffman code is shorter
#   huff_detail(s) -> (raw length, Huffman length, padding bits)
import base64
import json
import os
import re
import subprocess
import hpack_codec as hp

KINDS = {"Indexed Header Field": "indexed",
         "Literal Header Field with Incremental Indexing": "incremental",
         "Literal Header Field without Indexing": "without",
         "Literal Header Field never Indexed": "never"}


class shark:
    def __init__(self, pcap, keylog=None):
        self.p = subprocess.Popen(["sharkd", "-"], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL, text=True)
        self.n = 0
        if keylog:
            self.call("setconf", name="tls.keylog_file",
                      value=os.path.abspath(keylog))
        self.call("load", file=os.path.abspath(pcap))

    def call(self, method, **params):
        self.n += 1
        req = {"jsonrpc": "2.0", "id": self.n, "method": method,
               "params": params}
        self.p.stdin.write(json.dumps(req) + "\n")
        self.p.stdin.flush()
        return json.loads(self.p.stdout.readline())["result"]

    def frames(self, flt):
        return [f["num"] for f in self.call("frames", filter=flt)]

    def tree(self, n):
        return self.call("frame", frame=n, proto=True)["tree"]


class dirn:
    def __init__(self):
        self.data = b""
        self.parts = []

    def add(self, frame, chunk):
        self.parts.append((len(self.data), frame))
        self.data += chunk

    def frame_of(self, off):
        n = None
        for start, frame in self.parts:
            if start <= off:
                n = frame
        return n


def conns(sk):
    out = {}
    for n in sk.frames("tcp.len > 0 && !tcp.analysis.retransmission"):
        r = sk.call("frame", frame=n, proto=True, bytes=True)
        raw = base64.b64decode(r["bytes"])
        dec = [base64.b64decode(d["bytes"]) for d in r.get("ds", [])
               if d["name"].startswith("Decrypted TLS")]
        chunks, tls, ports = [], False, None
        for p in r["tree"]:
            m = re.match(r"Transmission Control Protocol, Src Port: (\d+),"
                         r" Dst Port: (\d+)", p["l"])
            if m:
                ports = int(m[1]), int(m[2])
                pay = [c for c in p["n"] if c["l"].startswith("TCP payload")]
                plain = raw[pay[0]["h"][0]:sum(pay[0]["h"])] if pay else b""
            if p["l"] == "Transport Layer Security":
                tls = True
                for rec in p.get("n", []):
                    types = [c["l"] for c in rec.get("n", [])]
                    if "Opaque Type: Application Data (23)" in types:
                        inner = dec.pop(0)
                        if "Content Type: Application Data (23)" in types:
                            chunks.append(inner)
        if not tls:
            chunks = [plain]
        if ports is None or not chunks:
            continue
        server = ports[1] in (80, 443)
        client = ports[0] if server else ports[1]
        c = out.setdefault(client, {"c2s": dirn(), "s2c": dirn()})
        for chunk in chunks:
            c["c2s" if server else "s2c"].add(n, chunk)
    return out


def h2_frames(data):
    out, pos = [], 0
    if data.startswith(b"PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n"):
        pos = 24
    while pos + 9 <= len(data):
        n = int.from_bytes(data[pos:pos + 3], "big")
        sid = int.from_bytes(data[pos + 5:pos + 9], "big") & 0x7fffffff
        out.append((pos, data[pos + 3], data[pos + 4], sid,
                    data[pos + 9:pos + 9 + n]))
        pos += 9 + n
    return out


SETTINGS = {1: "HEADER_TABLE_SIZE", 2: "ENABLE_PUSH",
            3: "MAX_CONCURRENT_STREAMS", 4: "INITIAL_WINDOW_SIZE",
            5: "MAX_FRAME_SIZE", 6: "MAX_HEADER_LIST_SIZE"}


def settings(conn):
    out = []
    for d in ("c2s", "s2c"):
        for off, typ, flags, sid, payload in h2_frames(conn[d].data):
            if typ == 4 and not flags & 1:
                pairs = [(int.from_bytes(payload[i:i + 2], "big"),
                          int.from_bytes(payload[i + 2:i + 6], "big"))
                         for i in range(0, len(payload), 6)]
                out.append((d, conn[d].frame_of(off), ", ".join(
                    "%s=%d" % (SETTINGS.get(k, k), v) for k, v in pairs),
                    dict(pairs)))
    return out


def block_of(flags, payload):
    start, end = 0, len(payload)
    if flags & 0x08:
        start, end = 1, len(payload) - payload[0]
    if flags & 0x20:
        start += 5
    return payload[start:end]


def shark_fields(sk, n):
    out = []

    def walk(nodes):
        for x in nodes:
            if x["l"].startswith("Stream: HEADERS"):
                out.append([])
            if x["l"].startswith("Header: ") or x["l"].startswith(
                    "Header table size update"):
                kids = {c["l"].split(": ")[0]: c["l"].split(": ", 1)[1]
                        for c in x.get("n", []) if ": " in c["l"]}
                rep = kids.get("Representation", "")
                kind = KINDS.get(rep.split(" - ")[0], rep)
                idx = kids.get("Index")
                if x["l"].startswith("Header table size update"):
                    kind = "size_update"
                    idx = kids["Header table size"]
                out[-1].append((kids.get("Name"), kids.get("Value"), kind,
                                int(idx) if idx else None))
            else:
                walk(x.get("n", []))
    walk(sk.tree(n))
    return out


def decode_all(conn, limits, head=None, client="client"):
    blocks = []
    for d in ("c2s", "s2c"):
        for off, typ, flags, sid, payload in h2_frames(conn[d].data):
            if typ == 1:
                n = conn[d].frame_of(off + 9 + len(payload) - 1)
                blocks.append((d, n, sid, block_of(flags, payload)))
    blocks.sort(key=lambda b: (b[2], b[0]))
    dec = {d: hp.decoder(limits[d]) for d in limits}
    done, snaps = [], []
    for d, n, sid, block in blocks:
        t = dec[d].table
        recs = dec[d].decode(block)
        done.append((d, n, sid, block, recs))
        if d == "c2s":
            snaps.append((list(t.entries), t.size))
        if head is None:
            continue
        print(head(d, n, sid, block, recs))
        if d == "c2s":
            for line in hex_lines(block):
                print(line)
        print(REC_HEAD)
        for r in recs:
            print(rec_line(r, block))
        side = "request direction (nginx's decoder)"
        if d == "s2c":
            side = "response direction (%s's decoder)" % client
        print("dynamic table of the %s after it: %d entries, limit %d" % (
            side, len(t.entries), t.limit))
        for line in t.lines():
            print("  " + line)
    return done, snaps


def shark_compare(sk, done):
    out, total, agree = [], 0, 0
    for x in done:
        d, n, sid, block, recs = x
        same = [y for y in done if y[1] == n and y[0] == d]
        theirs = shark_fields(sk, n)[same.index(x)]
        for r, t in zip(recs, theirs):
            mine = (r["name"], r["value"], r["kind"], r["index"])
            if r["kind"] == "size_update":
                mine = (None, None, "size_update", r["new_size"])
            total += 1
            if mine == t:
                agree += 1
            else:
                out.append("frame %d stream %d differs: module %r, sharkd %r"
                           % (n, sid, mine, t))
        if len(recs) != len(theirs):
            out.append("frame %d stream %d: module %d fields, sharkd %d" % (
                n, sid, len(recs), len(theirs)))
    out.append("fields compared: %d, equal: %d" % (total, agree))
    return out


def nginx_groups(path):
    groups = []
    for line in open(path).read().splitlines():
        if line.startswith("http2 frame type:1 "):
            groups.append([])
        if groups:
            groups[-1].append(line)
    return groups


def nginx_check(recs_list, snaps, groups):
    out, theirs, free = [], [], 4096
    for recs, (want, size), lines in zip(recs_list, snaps, groups):
        for line in lines:
            if line.startswith("http2 table add: "):
                body = line[len('http2 table add: "'):-1]
                theirs.insert(0, tuple(body.split(": ", 1)))
            if line.startswith("http2 table account: "):
                free = int(line.split("free:")[1]) - int(line.split()[3])
        got = [r["index"] for r in recs if r["index"]]
        logged = [int(x.split(": ")[1]) for x in lines
                  if x.startswith("http2 get indexed ")]
        sid = lines[0].split("sid:")[1]
        out.append("stream %s: indexes module %s, nginx %s, equal %s" % (
            sid, got, logged, got == logged))
        out.append("  table after it: nginx %d entries, size 4096 - free %d"
                   " = %d; module %d entries, size %d; same entries in the"
                   " same order: %s" % (len(theirs), free, 4096 - free,
                                        len(want), size, want == theirs))
    return out


def hex_lines(data, width=16):
    out = []
    for i in range(0, len(data), width):
        b = data[i:i + width]
        asc = "".join(chr(c) if 32 <= c < 127 else "." for c in b)
        out.append("%04x  %-*s  %s" % (i, width * 3 - 1, b.hex(" "), asc))
    return out


def huff_detail(s):
    raw = s.encode("latin-1")
    bits = sum(hp.codes[c][1] for c in raw)
    return len(raw), (bits + 7) // 8, -bits % 8


def short(s, n=34):
    if len(s) > n:
        return s[:n - 3] + "..."
    return s


def rec_line(r, data, base=0, full=False):
    b = data[r["off"]:r["off"] + r["len"]]
    hx = b.hex(" ")
    if len(b) > 6:
        hx = b[:5].hex(" ") + " .."
    if r["kind"] == "size_update":
        return "%4d %3d  %-17s %-11s new size %d" % (
            base + r["off"], r["len"], hx, r["kind"], r["new_size"])
    hbits = "%s%s" % ("-" if r["name_h"] is None else r["name_h"],
                      "-" if r["value_h"] is None else r["value_h"])
    if r["kind"] == "indexed":
        hbits = "--"
    idx = "-" if r["index"] is None else str(r["index"])
    line = "%4d %3d  %-17s %-11s %3s %s  %s: %s" % (
        base + r["off"], r["len"], hx, r["kind"], idx, hbits, r["name"],
        short(r["value"]))
    if full and len(b) > 6:
        line += "\n%25s %s" % ("", b.hex(" "))
    return line


def literals(recs):
    out = []
    for r in recs:
        for part, h in (("name", r["name_h"]), ("value", r["value_h"])):
            if h is not None:
                out.append((r["name"], part, h) + huff_detail(r[part])
                           + (r[part],))
    return out


def strings(recs):
    return ["  %-13s %-5s H=%d  raw %3d  Huffman %3d (%d padding bits)  %s"
            % (x[:6] + (short(x[6], 30),)) for x in literals(recs)]


def huff_rule(done):
    reqs = [x[4] for x in done if x[0] == "c2s"]
    lits = [x for recs in reqs for x in literals(recs)]
    rule = [x for x in lits if (x[2] == 1) == (x[4] < x[3])]
    return [line for recs in reqs for line in strings(recs)] + [
        "string literals in the request blocks: %d; H=1 exactly when the"
        " Huffman code is shorter than the raw string: %d" % (len(lits),
                                                             len(rule))]


REC_HEAD = " off len  bytes             kind        idx H   field"
```

</details>

<details>
<summary>Code (real_h2c.py)</summary>

```python
# Part 1: the request HEADERS of curl's h2c GET, byte by byte, decoded by
# hpack_codec.py, then compared field by field with the HTTP/1.1 request
# head of the same URL taken from the same capture.
#   python3 real_h2c.py real_h2c.pcap
import sys
import hpack_codec as hp
import real_lib as rl

sk = rl.shark(sys.argv[1])
cs = rl.conns(sk)
h2 = [c for c in cs.values() if c["c2s"].data.startswith(b"PRI * ")][0]
h1 = [c for c in cs.values() if c["c2s"].data.startswith(b"GET ")][0]

off, typ, flags, sid, payload = [f for f in rl.h2_frames(h2["c2s"].data)
                                 if f[1] == 1][0]
n = h2["c2s"].frame_of(off)
wire = h2["c2s"].data[off:off + 9 + len(payload)]
print("capture frame %d: HEADERS, %d bytes with the frame header, payload %d,"
      " flags 0x%02x, stream %d" % (n, len(wire), len(payload), flags, sid))
for line in rl.hex_lines(wire):
    print(line)
block = rl.block_of(flags, payload)
dec = hp.decoder()
recs = dec.decode(block)
print("field block = bytes 9-%d, %d representations:" % (len(wire) - 1,
                                                          len(recs)))
print(rl.REC_HEAD)
for r in recs:
    print(rl.rec_line(r, block, 9, full=True))
print("dynamic table of the request direction after it:")
for line in dec.table.lines():
    print("  " + line)
print("string literals: field, part, H bit, raw length, Huffman length:")
for line in rl.strings(recs):
    print(line)

head = h1["c2s"].data
head = head[:head.index(b"\r\n\r\n") + 4]
lines = [x + b"\r\n" for x in head.split(b"\r\n")[:-1]]
print("HTTP/1.1 request head, capture frame %d: %d bytes in %d lines" % (
    h1["c2s"].frame_of(0), len(head), len(lines)))
rows = []
for line in lines:
    text = line.decode("latin-1")
    if text == "\r\n":
        mine = []
    elif " HTTP/1.1" in text:
        mine = [r for r in recs if r["name"].startswith(":")
                and r["name"] != ":authority"]
    else:
        name = text.split(":")[0].lower()
        mine = [r for r in recs if r["name"] == name
                or (name == "host" and r["name"] == ":authority")]
    rows.append((text, mine))
print("  %-27s %4s   %-47s %4s" % ("HTTP/1.1 line", "len", "HPACK", "len"))
for text, mine in rows:
    what = ", ".join("%s %s" % (r["name"], r["kind"]) for r in mine) or "-"
    print("  %-27s %4d   %-47s %4d" % (
        text.replace("\r\n", "\\r\\n"), len(text), what,
        sum(r["len"] for r in mine)))
t1 = sum(len(t) for t, m in rows)
t2 = sum(r["len"] for t, m in rows for r in m)
print("  %-27s %4d   %-47s %4d" % ("total", t1, "field block", t2))
print("field block %d bytes = %.1f%% of the HTTP/1.1 head; with the frame"
      " header %d bytes = %.1f%%" % (t2, 100 * t2 / t1, len(wire),
                                     100 * len(wire) / t1))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
unshare --user --map-root-user --net --mount bash real_h2c.sh
# -> GET / 200 host="www.example.net" name=www.example.net server=www.example.net ua="curl/7.81.0"
# -> GET / 200 host="www.example.net" name=www.example.net server=www.example.net ua="curl/7.81.0"
# -> capture frame 7: HEADERS, 41 bytes with the frame header, payload 32, flags 0x05, stream 1
# -> 0000  00 00 20 01 05 00 00 00 01 82 84 86 41 8c f1 e3  .. .........A...
# -> 0010  c2 e5 f2 3a 6b a0 ab d4 54 ff 7a 88 25 b6 50 c3  ...:k...T.z.%.P.
# -> 0020  ab bc 15 c1 53 03 2a 2f 2a                       ....S.*/*
# -> field block = bytes 9-40, 6 representations:
# ->  off len  bytes             kind        idx H   field
# ->    9   1  82                indexed       2 --  :method: GET
# ->   10   1  84                indexed       4 --  :path: /
# ->   11   1  86                indexed       6 --  :scheme: http
# ->   12  14  41 8c f1 e3 c2 .. incremental   1 -1  :authority: www.example.net
# ->                           41 8c f1 e3 c2 e5 f2 3a 6b a0 ab d4 54 ff
# ->   26  10  7a 88 25 b6 50 .. incremental  58 -1  user-agent: curl/7.81.0
# ->                           7a 88 25 b6 50 c3 ab bc 15 c1
# ->   36   5  53 03 2a 2f 2a    incremental  19 -0  accept: */*
# -> dynamic table of the request direction after it:
# ->   [  1] (s =  41) accept: */*
# ->   [  2] (s =  53) user-agent: curl/7.81.0
# ->   [  3] (s =  57) :authority: www.example.net
# ->         Table size: 151
# -> string literals: field, part, H bit, raw length, Huffman length:
# ->   :authority    value H=1  raw  15  Huffman  12 (7 padding bits)  www.example.net
# ->   user-agent    value H=1  raw  11  Huffman   8 (1 padding bits)  curl/7.81.0
# ->   accept        value H=0  raw   3  Huffman   3 (2 padding bits)  */*
# -> HTTP/1.1 request head, capture frame 24: 79 bytes in 5 lines
# ->   HTTP/1.1 line                len   HPACK                                            len
# ->   GET / HTTP/1.1\r\n            16   :method indexed, :path indexed, :scheme indexed    3
# ->   Host: www.example.net\r\n     23   :authority incremental                            14
# ->   User-Agent: curl/7.81.0\r\n   25   user-agent incremental                            10
# ->   Accept: */*\r\n               13   accept incremental                                 5
# ->   \r\n                           2   -                                                  0
# ->   total                         79   field block                                       32
# -> field block 32 bytes = 40.5% of the HTTP/1.1 head; with the frame header 41 bytes = 51.9%
```

</details>

Hai dòng đầu là access log của nginx cho hai request. 9 byte đầu của gói 7 trong capture là header của frame HEADERS ([2.md mục 4.1](../2.md#41-lời-mở-đầu-và-header-của-frame)): độ dài `00 00 20` = 32, loại `01` là HEADERS, cờ `05` là END_STREAM và END_HEADERS, stream 1. Khối field nằm ở byte 9 tới 40 và có sáu cách biểu diễn:

<div align="center">

| Offset | Độ dài | Byte | Ý nghĩa | Bên nhận kiểm |
|---:|---:|:---|:---|:---|
| 9 | 1 | `82` | Bit đầu `1`: field biểu diễn bằng index (indexed header field), cả tên lẫn giá trị lấy từ bảng. Index 2 là `:method: GET` trong bảng tĩnh | Index khác 0, không lớn hơn 61 cộng số entry của bảng động |
| 10 | 1 | `84` | Index 4, `:path: /` | Như trên |
| 11 | 1 | `86` | Index 6, `:scheme: http` | Như trên |
| 12 | 14 | `41 8c` + 12 byte | `0x40` + 1: literal có đánh index (literal with incremental indexing), field được thêm vào bảng động. Tên `:authority` ở index 1. `8c`: H là 1, độ dài 12. 12 byte Huffman của `www.example.net` | Index của tên hợp lệ, chuỗi nằm gọn trong khối, padding Huffman đúng luật |
| 26 | 10 | `7a 88` + 8 byte | `0x40` + 58: tên `user-agent`. H là 1, độ dài 8, giá trị `curl/7.81.0` | Như trên |
| 36 | 5 | `53 03 2a 2f 2a` | `0x40` + 19: tên `accept`. `03`: H là 0, độ dài 3, giá trị `*/*` nguyên văn | Như trên, không có Huffman |

</div>

Ba field đầu tốn một byte mỗi field, vì cả tên lẫn giá trị của chúng có sẵn trong bảng tĩnh. Ba field sau là literal: tên được trỏ bằng index trong bảng tĩnh, còn giá trị đi kèm trong khối. `www.example.net` dài 15 byte, còn 12 byte khi nén Huffman. `curl/7.81.0` dài 11 byte, còn 8 byte. `*/*` tốn 3 byte ở cả hai dạng, nên curl gửi nguyên văn (mục 5.4). Mẫu bit `01` ở đầu ba literal bảo decoder thêm field vào bảng động. Sau khối này, bảng động của chiều request có ba entry, tổng 151 byte, entry mới nhất đứng đầu (mục 6.2).

Phần đầu HTTP/1.1 của cùng request nằm ở gói 24 của capture, dài 79 byte, gồm 5 dòng. Số thứ tự gói có thể khác ở lần chạy khác (mục 8.5). Dòng request 16 byte ứng với ba byte `82 84 86`. Dòng `Host` 23 byte ứng với 14 byte của `:authority`, dòng `User-Agent` 25 byte với 10 byte, dòng `Accept` 13 byte với 5 byte. Dòng trống cuối không ứng với byte nào, vì cờ END_HEADERS đã báo khối field kết thúc. Khối field 32 byte bằng 40.5% của 79 byte, và cả frame 41 byte bằng 51.9%.

Request đầu tiên của một kết nối chỉ được lợi từ bảng tĩnh và mã Huffman. Từ request thứ hai, mỗi field lặp lại thành một byte trỏ vào bảng động. Ba request của curl qua TLS ở mục 8.1 có khối field dài 59, 38 và 38 byte, còn phần đầu HTTP/1.1 của chúng dài 133, 138 và 137 byte. Ở [2.md mục 11.3](../2.md#113-round-trip-của-mỗi-phiên-bản), frame HEADERS của icon đầu tiên trong trang của Chrome dài 131 byte, còn của các icon sau chỉ 30 hay 31 byte.

### 3.2. DEFLATE và CRIME

HPACK không phải cách nén phần đầu đầu tiên. SPDY, bản nháp giao thức có trước HTTP/2, nén phần đầu bằng DEFLATE, định dạng nén mà gzip dùng. [RFC 7541 mục 1](https://www.rfc-editor.org/rfc/rfc7541#section-1) kể lại: "SPDY [SPDY] initially addressed this redundancy by compressing header fields using the DEFLATE [DEFLATE] format, which proved very effective at efficiently representing the redundant header fields. However, that approach exposed a security risk as demonstrated by the CRIME (Compression Ratio Info-leak Made Easy) attack (see [CRIME])."

DEFLATE thay một đoạn byte đã gặp bằng một cặp độ dài và khoảng cách trỏ ngược về lần gặp trước, rồi mã hóa mọi phần tử bằng mã Huffman. Mỗi phần tử là "literal bytes (of strings that have not been detected as duplicated within the previous 32K input bytes)", hay "pointers to duplicated strings" ([RFC 1951 mục 2](https://www.rfc-editor.org/rfc/rfc1951#section-2)). [http.md mục 6.4](../../../http.md#64-giải-nén-lại-response-từ-capture) giải mã một luồng như vậy. Với SPDY, mọi request cùng chiều trên một kết nối dùng chung một luồng nén. Slide "Compression in SPDY" trong [bài trình bày CRIME](https://docs.google.com/presentation/d/11eBmGiHbYcHR9gL5nDyZChu_-lCa2GizeuOfaLU2HOU/edit) của J. Rizzo và T. Duong tại hội nghị ekoparty 2012 ghi: "SPDY uses the same compression context for all requests in one direction on a connection". Khi cookie bí mật của nạn nhân và text do kẻ tấn công chọn nằm chung một luồng nén, độ dài sau khi nén cho biết text đoán có trùng một phần với cookie hay không.

[RFC 7541 mục 7.1](https://www.rfc-editor.org/rfc/rfc7541#section-7.1) nêu hai điều kiện của tấn công: kẻ tấn công "can both define header fields to be encoded and transmitted and observe the length of those fields once they are encoded". TLS không che độ dài: "while TLS provides confidentiality protection for content, it only provides a limited amount of protection for the length of that content". Cùng mục đó chỉ ra điểm yếu riêng của DEFLATE: "The specific attack exploited the fact that DEFLATE [DEFLATE] removes redundancy based on prefix matching. This permitted the attacker to confirm guesses a character at a time, reducing an exponential-time attack into a linear-time attack". Mục 10.1 đo điều đó trên một mô hình offline: bí mật 8 chữ số hex lộ sau 128 lần thử, thay vì $16^8 = 4294967296$ lần.

HPACK là bộ nén mới thay cho DEFLATE. RFC 7541 mục 1 nêu ba mục tiêu của nó: "a new compressor that eliminates redundant header fields, limits vulnerability to known security attacks, and has a bounded memory requirement for use in constrained environments". Mỗi mục tiêu ứng với một quyết định thiết kế mà các mục sau đo:

<div align="center">

| Mục tiêu | Cách HPACK làm | Mục |
|:---|:---|:---|
| Bỏ field lặp lại | Field lặp lại thành một index trỏ vào bảng tĩnh hay bảng động | 6, 7 |
| Hạn chế tấn công đã biết | Bảng chỉ khớp nguyên một field, không khớp từng ký tự. Mã Huffman là một bảng cố định, không đổi theo dữ liệu | 5.2, 10 |
| Bộ nhớ có giới hạn | Bảng động không vượt kích thước mà decoder cho phép | 6.4, 9.3 |

</div>

[RFC 7541 mục 2](https://www.rfc-editor.org/rfc/rfc7541#section-2) chỉ định nghĩa decoder, không định nghĩa thuật toán của encoder. Mỗi encoder tự quyết định field nào thêm vào bảng động và chuỗi nào nén Huffman ([RFC 7541 mục 1.1](https://www.rfc-editor.org/rfc/rfc7541#section-1.1)): "The encoder is responsible for deciding which header fields to insert as new entries in the header field tables. The decoder executes the modifications to the header field tables prescribed by the encoder". Vì vậy curl, Chrome và nginx viết cùng một field theo những cách khác nhau, và cách nào cũng đúng (mục 7.3).

### 3.3. Khối field trên kết nối HTTP/2

[RFC 9113 mục 4.3](https://www.rfc-editor.org/rfc/rfc9113#section-4.3) gọi kết quả nén một danh sách field là khối field (field block). RFC 7541 ra đời trước và dùng chữ header block cho cùng khái niệm. Khối field đi trong payload của frame HEADERS. Khối dài hơn một frame được cắt thành nhiều mảnh, mảnh đầu đi trong HEADERS và các mảnh sau đi trong CONTINUATION ([2.md mục 5.5](../2.md#55-continuation)). RFC 9113 mục 4.3 đòi các mảnh đi liền nhau: "Each field block is processed as a discrete unit. Field blocks MUST be transmitted as a contiguous sequence of frames, with no interleaved frames of any other type or from any other stream."

Nén HPACK có trạng thái. [RFC 9113 mục 4.3.1](https://www.rfc-editor.org/rfc/rfc9113#section-4.3.1) viết: "Each endpoint has an HPACK encoder context and an HPACK decoder context that are used for encoding and decoding all field blocks on a connection". Trạng thái chính của mỗi context là bảng động. Bảng của chiều request, do client ghi và server đọc, tách hẳn khỏi bảng của chiều response ([RFC 7541 mục 2.2](https://www.rfc-editor.org/rfc/rfc7541#section-2.2)). Một khối field có thể đổi bảng động, nên bên nhận phải giải mã mọi khối, kể cả khối của stream mà nó định bỏ. RFC 9113 mục 4.3 viết: "An endpoint receiving HEADERS, PUSH_PROMISE, or CONTINUATION frames needs to reassemble field blocks and perform decompression even if the frames are to be discarded". Lỗi giải mã vì vậy là lỗi của cả kết nối: "A decoding error in a field block MUST be treated as a connection error (Section 5.4.1) of type COMPRESSION_ERROR". nginx đóng kết nối bằng GOAWAY với mã này ở các mục 6.3, 6.4, 7.1 và 9.2. Với stream mà nó từ chối, nginx 1.30.9 chỉ giải mã phần giữ cho bảng khớp. Nó đọc mọi cách biểu diễn và thêm literal có đánh index vào bảng động, còn chuỗi của các literal khác thì nó nhảy qua mà không giải mã. Lỗi Huffman trong các chuỗi đó vì vậy không làm đóng kết nối (mục 9.4).

### 3.4. Năm mẫu bit đầu

Khối field là một dãy cách biểu diễn field (field representation) và lệnh cập nhật kích thước bảng động, đặt liền nhau, không có dấu phân cách ([RFC 7541 mục 6](https://www.rfc-editor.org/rfc/rfc7541#section-6)). Mỗi cách biểu diễn field mang một field. Lệnh cập nhật kích thước bảng động không mang field nào, chỉ đổi kích thước tối đa của bảng động (mục 6.4). Decoder đọc byte đầu của mỗi phần tử và nhận loại của nó qua các bit cao nhất. Phần còn lại của byte đầu là tiền tố của một số nguyên (mục 4).

<div align="center">

| Mẫu bit | Byte đầu | Loại | Số nguyên theo sau | Phần sau số nguyên | Bảng động | RFC 7541 |
|:---|:---|:---|:---|:---|:---|:---|
| `1` | `80` tới `ff` | Field biểu diễn bằng index (indexed header field) | Index của field, tiền tố 7 bit, khác 0 | Không có | Không đổi | Mục 6.1 |
| `01` | `40` tới `7f` | Literal có đánh index (literal with incremental indexing) | Index của tên, tiền tố 6 bit, hay 0 | Tên nếu index là 0, rồi giá trị | Thêm field | Mục 6.2.1 |
| `001` | `20` tới `3f` | Cập nhật kích thước bảng động (dynamic table size update) | Kích thước mới, tiền tố 5 bit | Không có | Đẩy entry ra nếu kích thước giảm | Mục 6.3 |
| `0001` | `10` tới `1f` | Literal không bao giờ đánh index (literal never indexed) | Index của tên, tiền tố 4 bit, hay 0 | Tên nếu index là 0, rồi giá trị | Không đổi | Mục 6.2.3 |
| `0000` | `00` tới `0f` | Literal không đánh index (literal without indexing) | Index của tên, tiền tố 4 bit, hay 0 | Tên nếu index là 0, rồi giá trị | Không đổi | Mục 6.2.2 |

</div>

Mẫu bit dài dần từ 1 tới 4 bit, nên mỗi giá trị của byte đầu thuộc đúng một loại. Ba loại literal mang giá trị là một chuỗi literal (mục 5.1). Tên của literal là một index trỏ vào bảng tĩnh hay bảng động, hoặc là một chuỗi literal khi index bằng 0. Hình dưới đây vẽ năm loại byte đầu, mỗi loại kèm một ví dụ lấy từ mục 7.1 và mục 6.4. Mỗi ô là một bit của byte đầu. Ô màu là mẫu bit, ô trắng là tiền tố của số nguyên.

<p align="center">
  <img src="images/representations.svg" alt="Năm loại byte đầu, của bốn cách biểu diễn field và lệnh cập nhật kích thước bảng động: 1 với tiền tố 7 bit, 01 với 6 bit, 001 với 5 bit, 0001 và 0000 với 4 bit, mỗi loại một ví dụ">
</p>

nginx chọn loại theo đúng thứ tự đó, từ ngưỡng cao xuống ngưỡng thấp ([ngx_http_v2.c dòng 1404-1426](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1404-L1426)). `if (ch >= (1 << 7))` là field biểu diễn bằng index, `>= (1 << 6)` là literal có đánh index, và `>= (1 << 5)` là cập nhật kích thước. `>= (1 << 4)` là literal không bao giờ đánh index, còn lại là literal không đánh index. Trong ba loại literal, chỉ nhánh literal có đánh index đặt cờ `h2c->state.index = 1;`, để field được thêm vào bảng sau khi giải mã xong ([dòng 1761-1768](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1761-L1768)). Hai nhánh cuối chỉ đặt `prefix = ngx_http_v2_prefix(4);`, nên sau byte đầu nginx không còn phân biệt hai loại literal này.

## 4. Số nguyên với tiền tố N bit

Mọi con số trong HPACK, như index, độ dài chuỗi hay kích thước bảng, dùng chung một cách mã hóa số nguyên ([RFC 7541 mục 5.1](https://www.rfc-editor.org/rfc/rfc7541#section-5.1)). Số nguyên bắt đầu ngay sau mẫu bit, trong cùng byte đầu. Các bit cao của byte đó là mẫu bit, còn N bit thấp là tiền tố (prefix) của số nguyên. N là 7 với index của field biểu diễn bằng index và với độ dài chuỗi, 6 với literal có đánh index, 5 với cập nhật kích thước bảng động, và 4 với hai loại literal còn lại (mục 3.4).

Quy tắc mã hóa một giá trị $I$ với tiền tố $N$ bit:

- Nếu $I < 2^N - 1$, $I$ nằm gọn trong N bit của tiền tố.
- Nếu không, N bit của tiền tố đều là 1, và phần dư $I - (2^N - 1)$ được viết thành các nhóm 7 bit, nhóm thấp trước. Mỗi nhóm nằm trong một byte nối tiếp (continuation byte). Bit cao nhất của byte nối tiếp là 1 khi còn byte sau, và là 0 ở byte cuối.

Giải mã làm ngược lại. Khi tiền tố đầy, giá trị là

$$I = (2^N - 1) + \sum_{k=0}^{m-1} b_k \cdot 128^{k}$$

với $m$ là số byte nối tiếp và $b_k$ là 7 bit thấp của byte nối tiếp thứ $k$, đếm từ 0.

Ví dụ C.1.2 của RFC mã hóa 1337 với tiền tố 5 bit. 1337 không nhỏ hơn 31, nên tiền tố là `11111`, và phần dư là 1337 - 31 = 1306 = 26 + 10 × 128. Byte nối tiếp đầu mang 26 với bit nối tiếp 1, tức `0x9a`. Byte thứ hai mang 10 với bit nối tiếp 0, tức `0x0a`. Hình dưới đây vẽ ba byte đó, mỗi ô là một bit.

<p align="center">
  <img src="images/integer_1337.svg" alt="Ba byte 1f 9a 0a mã hóa 1337 với tiền tố 5 bit: tiền tố 31 đầy, hai byte nối tiếp mang 26 và 10">
</p>

Chương trình dưới đây mã hóa các giá trị quanh ngưỡng $2^N - 1$ với tiền tố từ 4 tới 8 bit, cùng 1337, 4096, 65536 và ba ví dụ C.1, rồi đọc lại từng giá trị bằng `get_int`. Bảng thứ hai tìm giá trị lớn nhất viết được với $k$ byte nối tiếp. Byte đầu ở đây chỉ chứa tiền tố. Trong một cách biểu diễn thật, các bit mẫu được OR vào byte đầu, ví dụ `0x80 | 62` = `be`.

<details>
<summary>Code</summary>

```python
# vec_int.py - N-bit prefix integers (RFC 7541 section 5.1) at the
# boundaries, with the C.1 vectors of Appendix C marked.
#   python3 vec_int.py
import hpack_codec as hc
import vec_check as vc

c1 = {}
for i in (1, 2, 3):
    v = vc.int_vector(vc.sections()["C.1.%d" % i])
    c1[(v["n"], v["value"])] = v["id"]

rows = 0
back = 0
print(" N    value  octets  hex             note")
for n in (4, 5, 6, 7, 8):
    top = (1 << n) - 1
    values = {top - 1: "2^N-2", top: "2^N-1", top + 1: "2^N",
              top + 127: "2^N-1+127", top + 128: "2^N-1+128"}
    for v in (1337, 4096, 65536):
        values.setdefault(v, "")
    for pn, pv in c1:
        if pn == n:
            values.setdefault(pv, "")
    for v in sorted(values):
        enc = hc.put_int(v, n)
        back += hc.get_int(enc, 0, n) == (v, len(enc))
        rows += 1
        note = " ".join(x for x in (values[v], c1.get((n, v), "")) if x)
        print(("%2d %8d  %6d  %-14s  %s" % (n, v, len(enc), enc.hex(),
                                           note)).rstrip())
print("rows %d, get_int(put_int(v)) == v for %d" % (rows, back))
print()
print(" N  k  largest value  octets  hex             next value octets")
for n in (5, 7):
    for k in range(1, 6):
        v = (1 << n) - 1 + (1 << 7 * k) - 1
        enc = hc.put_int(v, n)
        print("%2d %2d  %13d  %6d  %-14s  %d" % (n, k, v, len(enc), enc.hex(),
                                                len(hc.put_int(v + 1, n))))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 vec_int.py
# ->  N    value  octets  hex             note
# ->  4       14       1  0e              2^N-2
# ->  4       15       2  0f00            2^N-1
# ->  4       16       2  0f01            2^N
# ->  4      142       2  0f7f            2^N-1+127
# ->  4      143       3  0f8001          2^N-1+128
# ->  4     1337       3  0faa0a
# ->  4     4096       3  0ff11f
# ->  4    65536       4  0ff1ff03
# ->  5       10       1  0a              C.1.1
# ->  5       30       1  1e              2^N-2
# ->  5       31       2  1f00            2^N-1
# ->  5       32       2  1f01            2^N
# ->  5      158       2  1f7f            2^N-1+127
# ->  5      159       3  1f8001          2^N-1+128
# ->  5     1337       3  1f9a0a          C.1.2
# ->  5     4096       3  1fe11f
# ->  5    65536       4  1fe1ff03
# ->  6       62       1  3e              2^N-2
# ->  6       63       2  3f00            2^N-1
# ->  6       64       2  3f01            2^N
# ->  6      190       2  3f7f            2^N-1+127
# ->  6      191       3  3f8001          2^N-1+128
# ->  6     1337       3  3ffa09
# ->  6     4096       3  3fc11f
# ->  6    65536       4  3fc1ff03
# ->  7      126       1  7e              2^N-2
# ->  7      127       2  7f00            2^N-1
# ->  7      128       2  7f01            2^N
# ->  7      254       2  7f7f            2^N-1+127
# ->  7      255       3  7f8001          2^N-1+128
# ->  7     1337       3  7fba09
# ->  7     4096       3  7f811f
# ->  7    65536       4  7f81ff03
# ->  8       42       1  2a              C.1.3
# ->  8      254       1  fe              2^N-2
# ->  8      255       2  ff00            2^N-1
# ->  8      256       2  ff01            2^N
# ->  8      382       2  ff7f            2^N-1+127
# ->  8      383       3  ff8001          2^N-1+128
# ->  8     1337       3  ffba08
# ->  8     4096       3  ff811e
# ->  8    65536       4  ff81fe03
# -> rows 42, get_int(put_int(v)) == v for 42
# -> 
# ->  N  k  largest value  octets  hex             next value octets
# ->  5  1            158       2  1f7f            3
# ->  5  2          16414       3  1fff7f          4
# ->  5  3        2097182       4  1fffff7f        5
# ->  5  4      268435486       5  1fffffff7f      6
# ->  5  5    34359738398       6  1fffffffff7f    7
# ->  7  1            254       2  7f7f            3
# ->  7  2          16510       3  7fff7f          4
# ->  7  3        2097278       4  7fffff7f        5
# ->  7  4      268435582       5  7fffffff7f      6
# ->  7  5    34359738494       6  7fffffffff7f    7
```

</details>

- **Ngưỡng**. Giá trị nhỏ hơn $2^N - 1$ tốn một byte. Giá trị bằng đúng $2^N - 1$ tốn hai byte, vì tiền tố đầy luôn có byte nối tiếp đi theo, ở đây là `00`: `0f00`, `1f00`, `3f00`, `7f00`, `ff00`.
- **Một byte nối tiếp** mang phần dư từ 0 tới 127, ví dụ `0f7f` = 15 + 127 = 142. Phần dư 128 cần hai byte: `0f8001` là 15 + 0 + 1 × 128 = 143.
- **4096** với tiền tố 7 bit là `7f 81 1f` = 127 + 1 + 31 × 128, độ dài của một chuỗi 4096 byte. Với tiền tố 5 bit là `1f e1 1f`, và khi thêm mẫu bit `001` thì thành `3f e1 1f`, cập nhật kích thước bảng động về 4096 (mục 6.4).
- **Dòng `rows 42`** đếm 42 hàng, 8 hàng cho mỗi tiền tố cộng C.1.1 và C.1.3, và `get_int` đọc lại đúng cả 42 giá trị.
- **Bảng thứ hai**. Với $k$ byte nối tiếp, giá trị lớn nhất là $(2^N - 1) + 2^{7k} - 1$. Với tiền tố 7 bit, hai byte nối tiếp tới 16510, ba byte tới 2097278. Cột cuối cho thấy giá trị kế tiếp cần thêm một byte.

Cách mã hóa này không có giới hạn trên. RFC 7541 mục 5.1 cảnh báo: "It is also possible for an encoder to send a large number of zero values, which can waste octets and could be used to overflow integer values. Integer encodings that exceed implementation limits -- in value or octet length -- MUST be treated as decoding errors". Mỗi decoder vì vậy tự đặt giới hạn. nginx đọc tối đa 4 byte cho một số nguyên, kể cả byte chứa tiền tố. Hằng số là `#define NGX_HTTP_V2_INT_OCTETS 4` ([ngx_http_v2.h dòng 23](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.h#L23)). Hàm đọc số nguyên đặt `start` ở byte tiền tố, rồi cắt vùng đọc ở `start + NGX_HTTP_V2_INT_OCTETS` ([ngx_http_v2.c dòng 2663-2681](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L2663-L2681)). Byte thứ tư mà vẫn có bit nối tiếp thì hàm trả `NGX_DECLINED` ([dòng 2704-2705](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L2704-L2705)). Với tiền tố 7 bit, giá trị lớn nhất nginx đọc được là 2097278 = `7f ff ff 7f`, đúng hàng N = 7, k = 3 của bảng thứ hai. Mục 9.2 gửi số nguyên dài 4 và 5 byte tới nginx, kể cả các số hợp lệ có byte `00` thừa.

## 5. Chuỗi và mã Huffman

### 5.1. Chuỗi literal

Tên và giá trị không lấy từ bảng được gửi thành chuỗi literal (string literal, [RFC 7541 mục 5.2](https://www.rfc-editor.org/rfc/rfc7541#section-5.2)). Chuỗi gồm một byte đầu và các byte dữ liệu. Bit cao nhất của byte đầu là cờ H: 1 nghĩa là dữ liệu đã nén bằng mã Huffman, 0 nghĩa là các byte nguyên văn. 7 bit còn lại là tiền tố của độ dài, một số nguyên theo mục 4. Độ dài đếm số byte trên dây, tức số byte sau khi nén khi H là 1.

Hai chuỗi ở mục 3.1 là ví dụ. `8c` là H 1 với độ dài 12, nên 12 byte sau là mã Huffman của `www.example.net`. `03` là H 0 với độ dài 3, nên 3 byte sau là `*/*` nguyên văn. Chuỗi dài từ 127 byte trở lên cần byte nối tiếp, ví dụ chuỗi 4096 byte có độ dài `7f 81 1f` (mục 4).

### 5.2. Mã Huffman của HPACK

Mã Huffman của HPACK là một bảng cố định trong [RFC 7541 Appendix B](https://www.rfc-editor.org/rfc/rfc7541#appendix-B), dựng từ thống kê trên nhiều header HTTP: "This Huffman code was generated from statistics obtained on a large sample of HTTP headers". Bảng có 257 symbol, gồm 256 giá trị byte và EOS (end of string, symbol 256). Ký tự hay gặp có mã ngắn, ký tự hiếm có mã dài. Đây là mã chính tắc (canonical): chỉ cần độ dài mã của từng symbol là dựng lại được mọi mã. [2.md mục 3.2](../2.md#32-chương-trình-gửi-frame-thô) mô tả cách dựng đó, và [2.md mục 3.3](../2.md#33-kiểm-tra-client-với-rfc-7541-và-wireshark) so các mã dựng lại với bảng in trong RFC.

Decoder đọc từng bit và đi xuống một cây nhị phân: bit 0 sang con trái, bit 1 sang con phải. Tới lá thì nó có một symbol và quay về gốc. Cây này là một trie trên chuỗi bit ([trie.md](../../../../../../ds/trie/trie.md)). Không mã nào là tiền tố của mã khác, nên mỗi lá ứng với đúng một symbol.

Chương trình dưới đây đo hình dạng của bảng mã và của cây giải mã, rồi tỉ lệ nén lớn nhất và độ dài Huffman của các chuỗi gặp trong lab. Nó cũng in vị trí từng bit của `www.example.com` trong ví dụ C.4.1, và chạy ba lỗi giải mã của RFC 7541 mục 5.2.

<details>
<summary>Code</summary>

```python
# vec_huff.py - the Huffman code of RFC 7541 Appendix B in numbers: code
# shape, decoding tree, real strings, the bit layout of www.example.com and
# the three decoding errors of section 5.2.
#   python3 vec_huff.py
from fractions import Fraction
import hpack_codec as hc
import vec_check as vc


def bits(sym):
    code, n = hc.codes[sym]
    return format(code, "0%db" % n)


def show(sym):
    if 33 <= sym < 127:
        return chr(sym)
    if sym == 32:
        return "' '"
    if sym == hc.EOS:
        return "EOS"
    return "(%d)" % sym


def from_bits(s):
    return int(s, 2).to_bytes(len(s) // 8, "big")


print("== code shape ==")
by_len = {}
for sym, (code, n) in enumerate(hc.codes):
    by_len.setdefault(n, []).append(sym)
print("symbols %d, Kraft sum %s" % (len(hc.codes), sum(
    Fraction(1, 2 ** n) for _, n in hc.codes)))
print("length:count " + " ".join("%d:%d" % (n, len(by_len[n]))
                                 for n in sorted(by_len)))
for n in (5, 6):
    print("%d-bit codes (%d): %s" % (n, len(by_len[n]),
                                     " ".join(show(s) for s in by_len[n])))
lo, hi = min(by_len), max(by_len)
for n in (lo, hi):
    print("%d bits: %s" % (n, " ".join("%s=%s" % (show(s), bits(s))
                                        for s in by_len[n])))
print("EOS: code %x, %d bits %s" % (hc.codes[hc.EOS][0], hc.codes[hc.EOS][1],
                                    bits(hc.EOS)))

print()
print("== decoding tree ==")
inner, leaves, empty, depth = 0, 0, 0, 0
stack = [(hc.tree, 0)]
while stack:
    node, d = stack.pop()
    if isinstance(node, int):
        leaves += 1
        depth = max(depth, d)
        continue
    inner += 1
    for child in node:
        if child is None:
            empty += 1
        else:
            stack.append((child, d + 1))
print("internal nodes %d, leaves %d, empty children %d, depth %d"
      % (inner, leaves, empty, depth))

print()
print("== largest decoded/encoded ratio ==")
print("L octets  most '%s' fitting  floor(8*L/%d)  nginx alloc L*8/5+1"
      % (show(by_len[lo][0]), lo))
zero = bytes([by_len[lo][0]])
for n in range(1, 9):
    k = 0
    while len(hc.huff_encode(zero * (k + 1))) <= n:
        k += 1
    ok = hc.huff_decode(hc.huff_encode(zero * k)) == zero * k
    print("%8d  %14d %s  %13d  %19d" % (n, k, "ok" if ok else "DIFF",
                                         8 * n // lo, n * 8 // 5 + 1))

print()
print("== real strings ==")
cookie = "Gx3kQ9vB7mZt2LpR8sWc1A"
print("%-30s %4s %9s %9s %4s %6s" % ("string", "raw", "huff bits",
                                     "huff oct", "pad", "put_str"))
picked = {}
for s in ("www.example.net", "www.example.com", "curl/7.81.0", "*/*",
          "nginx/1.30.9", "text/html", "Tue, 22 Dec 2026 15:46:00 GMT",
          "gzip, deflate, br", "/index.html", "ABCDEFGH", cookie, "password"):
    data = s.encode()
    nbits = sum(hc.codes[c][1] for c in data)
    enc = hc.huff_encode(data)
    form = "huff" if hc.put_str(data)[0] & 0x80 else "raw"
    picked[form] = picked.get(form, 0) + 1
    print("%-30s %4d %9d %9d %4d %6s" % (s, len(data), nbits, len(enc),
                                         8 * len(enc) - nbits, form))
print("strings %d: %s; base64 string length %d" % (
    sum(picked.values()),
    ", ".join("%s %d" % kv for kv in sorted(picked.items())), len(cookie)))

print()
print("== bit layout of www.example.com ==")
off = 0
for c in b"www.example.com":
    print("bit %3d  %s  %-6s %d" % (off, chr(c), bits(c), len(bits(c))))
    off += len(bits(c))
pad = -off % 8
print("bit %3d  padding %s %d" % (off, "1" * pad, pad))
enc = hc.huff_encode(b"www.example.com")
v = vc.block_vector(vc.sections()["C.4.1"])
rec = [r for r in hc.decoder().decode(v["hex"]) if r["value_h"]][0]
rfc = vc.parts(v["hex"], rec)[-1][0]
print("octets %d: %s" % (len(enc), " ".join("%02x" % b for b in enc)))
print("RFC C.4.1 %s value octets: %s, equal %s"
      % (rec["name"], " ".join("%02x" % b for b in rfc), enc == rfc))

print()
print("== decoding errors (section 5.2) ==")
a, amp, eos = bits(ord("a")), bits(ord("&")), bits(hc.EOS)
cases = [("control: a + 3 bits padding", a + "111"),
         ("a + 1 octet of 1 bits", a + "111" + "1" * 8),
         ("& + 1 octet of 1 bits", amp + "1" * 8),
         ("a + padding 110", a + "110"),
         ("a + EOS + 5 bits padding", a + eos + "11111")]
for name, s in cases:
    data = from_bits(s)
    try:
        out = "ok: %r" % hc.huff_decode(data).decode()
    except hc.hpack_error as e:
        out = "error: %s" % e
    print("%s\n  %s = %s\n  %s" % (name, data.hex(), s, out))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 vec_huff.py
# -> == code shape ==
# -> symbols 257, Kraft sum 1
# -> length:count 5:10 6:26 7:32 8:6 10:5 11:3 12:2 13:6 14:2 15:3 19:3 20:8 21:13 22:26 23:29 24:12 25:4 26:15 27:19 28:29 30:4
# -> 5-bit codes (10): 0 1 2 a c e i o s t
# -> 6-bit codes (26): ' ' % - . / 3 4 5 6 7 8 9 = A _ b d f g h l m n p r u
# -> 5 bits: 0=00000 1=00001 2=00010 a=00011 c=00100 e=00101 i=00110 o=00111 s=01000 t=01001
# -> 30 bits: (10)=111111111111111111111111111100 (13)=111111111111111111111111111101 (22)=111111111111111111111111111110 EOS=111111111111111111111111111111
# -> EOS: code 3fffffff, 30 bits 111111111111111111111111111111
# -> 
# -> == decoding tree ==
# -> internal nodes 256, leaves 257, empty children 0, depth 30
# -> 
# -> == largest decoded/encoded ratio ==
# -> L octets  most '0' fitting  floor(8*L/5)  nginx alloc L*8/5+1
# ->        1               1 ok              1                    2
# ->        2               3 ok              3                    4
# ->        3               4 ok              4                    5
# ->        4               6 ok              6                    7
# ->        5               8 ok              8                    9
# ->        6               9 ok              9                   10
# ->        7              11 ok             11                   12
# ->        8              12 ok             12                   13
# -> 
# -> == real strings ==
# -> string                          raw huff bits  huff oct  pad put_str
# -> www.example.net                  15        89        12    7   huff
# -> www.example.com                  15        89        12    7   huff
# -> curl/7.81.0                      11        63         8    1   huff
# -> */*                               3        22         3    2    raw
# -> nginx/1.30.9                     12        70         9    2   huff
# -> text/html                         9        51         7    5   huff
# -> Tue, 22 Dec 2026 15:46:00 GMT    29       172        22    4   huff
# -> gzip, deflate, br                17       102        13    2   huff
# -> /index.html                      11        64         8    0   huff
# -> ABCDEFGH                          8        55         7    1   huff
# -> Gx3kQ9vB7mZt2LpR8sWc1A           22       138        18    6   huff
# -> password                          8        45         6    3   huff
# -> strings 12: huff 11, raw 1; base64 string length 22
# -> 
# -> == bit layout of www.example.com ==
# -> bit   0  w  1111000 7
# -> bit   7  w  1111000 7
# -> bit  14  w  1111000 7
# -> bit  21  .  010111 6
# -> bit  27  e  00101  5
# -> bit  32  x  1111001 7
# -> bit  39  a  00011  5
# -> bit  44  m  101001 6
# -> bit  50  p  101011 6
# -> bit  56  l  101000 6
# -> bit  62  e  00101  5
# -> bit  67  .  010111 6
# -> bit  73  c  00100  5
# -> bit  78  o  00111  5
# -> bit  83  m  101001 6
# -> bit  89  padding 1111111 7
# -> octets 12: f1 e3 c2 e5 f2 3a 6b a0 ab 90 f4 ff
# -> RFC C.4.1 :authority value octets: f1 e3 c2 e5 f2 3a 6b a0 ab 90 f4 ff, equal True
# -> 
# -> == decoding errors (section 5.2) ==
# -> control: a + 3 bits padding
# ->   1f = 00011111
# ->   ok: 'a'
# -> a + 1 octet of 1 bits
# ->   1fff = 0001111111111111
# ->   error: 5.2: A padding strictly longer than 7 bits MUST be treated as a decoding error. (padding 11 bits)
# -> & + 1 octet of 1 bits
# ->   f8ff = 1111100011111111
# ->   error: 5.2: A padding strictly longer than 7 bits MUST be treated as a decoding error. (padding 8 bits)
# -> a + padding 110
# ->   1e = 00011110
# ->   error: 5.2: A padding not corresponding to the most significant bits of the code for the EOS symbol MUST be treated as a decoding error.
# -> a + EOS + 5 bits padding
# ->   1fffffffff = 0001111111111111111111111111111111111111
# ->   error: 5.2: A Huffman-encoded string literal containing the EOS symbol MUST be treated as a decoding error.
```

</details>

Phần `code shape` của Output cho thấy:

- **Mã đầy đủ**. 257 mã có tổng Kraft bằng đúng 1. Tổng Kraft là $\sum_{s} 2^{-\ell_s}$, với $\ell_s$ là độ dài mã của symbol $s$. Tổng bằng 1 nghĩa là mọi chuỗi bit đủ dài đều bắt đầu bằng một mã nào đó. Cây giải mã xác nhận điều này: 256 nút trong, 257 lá, không nút nào thiếu con, sâu 30 tầng.
- **Mã ngắn nhất** dài 5 bit, cho 10 symbol `0 1 2 a c e i o s t`. 26 symbol có mã 6 bit, gồm khoảng trắng, `%`, `-`, `.`, `/`, `=`, các chữ số từ 3 tới 9 và các chữ thường hay gặp. Mã dài nhất là 30 bit, cho LF (10), CR (13), symbol 22 và EOS.
- **Không độ dài nào chỉ có một symbol**. Dòng `length:count` cho thấy mỗi độ dài được dùng có ít nhất hai symbol. Appendix B gọi đó là phần chỉnh tay của bảng: "It is a canonical Huffman code (see [CANONICAL]) with some tweaking to ensure that no symbol has a unique code length."
- **EOS** là 30 bit 1 (`3fffffff`). Padding vì vậy là các bit 1 (mục 5.3).

Phần tỉ lệ: mã ngắn nhất dài 5 bit, nên L byte dữ liệu Huffman chứa tối đa $\lfloor 8L/5 \rfloor$ symbol. Chương trình xác nhận điều này với L từ 1 tới 8, bằng cách tìm số ký tự `0` lớn nhất vừa L byte. Decoder cấp bộ đệm trước khi giải mã có thể dùng con số này, ví dụ nginx: nó cấp `len * 8 / 5` + 1 byte cho một chuỗi Huffman dài `len` byte: `alloc = (huff ? len * 8 / 5 : len) + 1;` ([ngx_http_v2.c dòng 1549](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1549)). Cột `nginx alloc` lớn hơn giới hạn đúng một byte ở mọi L.

Phần chuỗi thật: số bit Huffman là tổng độ dài mã, số byte là số bit làm tròn lên, và padding là phần bù tới hết byte. 11 trong 12 chuỗi ngắn hơn khi nén. `*/*` hòa: `/` tốn 6 bit, mỗi `*` tốn 8 bit, tổng 22 bit, vẫn 3 byte như bản gốc. Chuỗi base64 22 ký tự còn 18 byte, còn `ABCDEFGH` chỉ bớt 1 byte, vì `A` tốn 6 bit và mỗi chữ từ `B` tới `H` tốn 7 bit. `/index.html` dài đúng 64 bit nên không có padding.

Hình dưới đây xếp 96 bit của giá trị `www.example.com` trong C.4.1 theo phần `bit layout` của Output. Mỗi khung trên là một byte trên dây. Mỗi ô màu bên dưới là mã của một ký tự, ghi ký tự và số bit, còn ô xám là padding. Ba hàng bắt đầu ở bit 0, 32 và 56, đều là chỗ một mã bắt đầu. Mã của 15 ký tự chiếm bit 0 tới 88, rồi 7 bit padding lấp tới hết byte thứ 12.

<p align="center">
  <img src="images/huffman_www.svg" alt="96 bit của www.example.com nén Huffman: mã của 15 ký tự dài 89 bit, 7 bit padding, 12 byte f1 e3 c2 e5 f2 3a 6b a0 ab 90 f4 ff">
</p>

Mã không thẳng hàng với byte. Dấu `.` đầu tiên chiếm bit 21 tới 26: 3 bit cuối của byte thứ ba (`c2`) và 3 bit đầu của byte thứ tư (`e5`). Byte `3a` gồm 4 bit cuối của `a` và 4 bit đầu của `m`. 12 byte chương trình ghép lại bằng đúng 12 byte trong hex dump của C.4.1 (`equal True`).

### 5.3. Padding và EOS

Dữ liệu Huffman thường không kết thúc đúng ranh giới byte, nên encoder thêm padding tới hết byte. Để padding không bị đọc nhầm thành một phần của chuỗi, RFC 7541 mục 5.2 chọn padding là các bit đầu của mã EOS. Đó là "the most significant bits of the code corresponding to the EOS (end-of-string) symbol", tức các bit 1. Decoder coi mã dở dang ở cuối chuỗi là padding và bỏ đi, nhưng kiểm ba điều, mỗi điều sai là một lỗi giải mã:

1. "A padding strictly longer than 7 bits MUST be treated as a decoding error."
2. "A padding not corresponding to the most significant bits of the code for the EOS symbol MUST be treated as a decoding error."
3. "A Huffman-encoded string literal containing the EOS symbol MUST be treated as a decoding error."

Phần `decoding errors` của Output chạy từng lỗi, cạnh một ca đúng:

<div align="center">

| Byte | Bit | Nội dung | Kết quả |
|:---|:---|:---|:---|
| `1f` | `00011` `111` | `a` (5 bit), padding 3 bit 1 | Giải mã ra `a` |
| `1fff` | `00011` + 11 bit 1 | `a`, rồi 11 bit 1 không tới lá nào | Lỗi 1, padding 11 bit |
| `f8ff` | `11111000` + 8 bit 1 | `&` (8 bit), rồi đúng 8 bit 1 | Lỗi 1, ca ngắn nhất |
| `1e` | `00011` `110` | `a`, padding có bit 0 | Lỗi 2 |
| `1fffffffff` | `00011` + 30 bit 1 + 5 bit 1 | `a`, EOS, padding 5 bit | Lỗi 3 |

</div>

Ở ca `1fff`, decoder không tới lá nào sau `a`. EOS là mã duy nhất toàn bit 1. Mã ngắn hơn mà toàn bit 1 sẽ là tiền tố của EOS, điều mã tiền tố không cho phép. Một dãy bit 1 vì vậy chỉ tới lá sau đủ 30 bit, ở chính EOS. Giới hạn 7 bit bảo đảm padding không chiếm nguyên một byte. nginx 1.30.9 không kiểm quy tắc 1: nó nhận padding 8 bit và 29 bit 1 (mục 9.2).

### 5.4. Lựa chọn Huffman của encoder

Cờ H cho mỗi chuỗi chọn riêng. RFC 7541 mục 5.2 chỉ viết "A string literal is encoded as a sequence of octets, either by directly encoding the string literal's octets or by using a Huffman code", không nói khi nào chọn cách nào. Ba encoder trong lab dùng cùng một quy tắc: Huffman chỉ khi bản Huffman ngắn hơn bản gốc, dù chỉ một byte. Hai bản dài bằng nhau thì gửi nguyên văn.

<div align="center">

| Encoder | Dòng mã quyết định | Nguồn |
|:---|:---|:---|
| nghttp2 1.43.0, encoder của curl | `if (enclen < len) { huffman = 1;` | [nghttp2_hd.c dòng 974-980](https://github.com/nghttp2/nghttp2/blob/v1.43.0/lib/nghttp2_hd.c#L974-L980) |
| QUICHE, encoder của Chrome 159 | `if (encoded_size < str.size()) {` | [hpack_encoder.cc dòng 214-217](https://quiche.googlesource.com/quiche/+/ac027f3065b8dcdf268386040785a5dc759f79a9/quiche/http2/hpack/hpack_encoder.cc#214) |
| nginx 1.30.9, encoder của response | `if (hlen + pending / 8 >= len) { return 0; }` | [ngx_http_huff_encode.c dòng 240-244](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_huff_encode.c#L240-L244) |
| Module của note | `put_str(data, huff=None)` | Mục 2.3 |

</div>

Với chuỗi hòa, như `*/*`, cả bốn đều gửi nguyên văn với H là 0 (mục 3.1). Đây cũng là lý do C.6.2 có dòng `default DIFF` ở mục 7.4. RFC gửi `307` dạng Huffman, `83 64 0e ff`, còn module gửi nguyên văn, `03 33 30 37`, và cả hai đều dài 4 byte. nginx có hai ngoại lệ, luôn gửi nguyên văn mà không thử Huffman: giá trị của `:status` khi mã không có trong bảng tĩnh, như `301`, và giá trị của `content-length` ([ngx_http_v2_filter_module.c dòng 425-427](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_filter_module.c#L425-L427), [dòng 528-530](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_filter_module.c#L528-L530)). Trong 162 chuỗi literal của 20 response ở mục 8.2, ba chuỗi đi nguyên văn dù bản Huffman ngắn hơn: `301` của `:status` và hai giá trị `content-length`.

## 6. Bảng tĩnh và bảng động

### 6.1. Không gian index

HPACK giữ hai bảng field. Bảng tĩnh (static table) có 61 entry cố định trong [RFC 7541 Appendix A](https://www.rfc-editor.org/rfc/rfc7541#appendix-A), giống nhau trên mọi kết nối. Bảng động (dynamic table) bắt đầu rỗng, và lớn dần khi encoder thêm entry trong lúc kết nối chạy. Mỗi entry là một cặp tên và giá trị. Lệnh dưới đây in bảng tĩnh mà module đọc từ `rfc7541.txt`.

<details>
<summary>Output</summary>

```bash
python3 -c 'import hpack_codec as hc; [print(f"{i:2} {n}: {v}" if v else f"{i:2} {n}") for i, (n, v) in enumerate(hc.static, 1)]; print(len(hc.static), "entries,", sum(1 for n, v in hc.static if v), "with a value")'
# ->  1 :authority
# ->  2 :method: GET
# ->  3 :method: POST
# ->  4 :path: /
# ->  5 :path: /index.html
# ->  6 :scheme: http
# ->  7 :scheme: https
# ->  8 :status: 200
# ->  9 :status: 204
# -> 10 :status: 206
# -> 11 :status: 304
# -> 12 :status: 400
# -> 13 :status: 404
# -> 14 :status: 500
# -> 15 accept-charset
# -> 16 accept-encoding: gzip, deflate
# -> 17 accept-language
# -> 18 accept-ranges
# -> 19 accept
# -> 20 access-control-allow-origin
# -> 21 age
# -> 22 allow
# -> 23 authorization
# -> 24 cache-control
# -> 25 content-disposition
# -> 26 content-encoding
# -> 27 content-language
# -> 28 content-length
# -> 29 content-location
# -> 30 content-range
# -> 31 content-type
# -> 32 cookie
# -> 33 date
# -> 34 etag
# -> 35 expect
# -> 36 expires
# -> 37 from
# -> 38 host
# -> 39 if-match
# -> 40 if-modified-since
# -> 41 if-none-match
# -> 42 if-range
# -> 43 if-unmodified-since
# -> 44 last-modified
# -> 45 link
# -> 46 location
# -> 47 max-forwards
# -> 48 proxy-authenticate
# -> 49 proxy-authorization
# -> 50 range
# -> 51 referer
# -> 52 refresh
# -> 53 retry-after
# -> 54 server
# -> 55 set-cookie
# -> 56 strict-transport-security
# -> 57 transfer-encoding
# -> 58 user-agent
# -> 59 vary
# -> 60 via
# -> 61 www-authenticate
# -> 61 entries, 14 with a value
```

</details>

Chỉ 14 entry có giá trị: hai method, hai path, hai scheme, bảy mã `:status` và `accept-encoding: gzip, deflate`. 47 entry còn lại chỉ có tên, để một literal gửi tên bằng index thay cho chuỗi (mục 3.4). Appendix A nói cách chọn các entry: "The static table was created from the most frequent header fields used by popular web sites, with the addition of HTTP/2-specific pseudo-header fields (see Section 8.1.2.1 of [HTTP2]). For header fields with a few frequent values, an entry was added for each of these frequent values. For other header fields, an entry was added with an empty value."

Hai bảng dùng chung một dãy index ([RFC 7541 mục 2.3.3](https://www.rfc-editor.org/rfc/rfc7541#section-2.3.3)). Index từ 1 tới 61 trỏ vào bảng tĩnh. Index từ 62 trở lên trỏ vào bảng động, và entry mới nhất luôn ở 62. [RFC 7541 mục 2.3.2](https://www.rfc-editor.org/rfc/rfc7541#section-2.3.2) viết: "The first and newest entry in a dynamic table is at the lowest index, and the oldest entry of a dynamic table is at the highest index". Với k entry trong bảng động, index hợp lệ đi từ 1 tới 61 + k. RFC 7541 mục 2.3.3 coi index lớn hơn là lỗi giải mã: "Indices strictly greater than the sum of the lengths of both tables MUST be treated as a decoding error". Index 0 cũng là lỗi giải mã ([RFC 7541 mục 6.1](https://www.rfc-editor.org/rfc/rfc7541#section-6.1)): "The index value of 0 is not used. It MUST be treated as a decoding error if found in an indexed header field representation".

Entry mới luôn chen vào ở 62, nên index của mọi entry cũ tăng một sau mỗi lần thêm. Ví dụ C.3 của RFC cho thấy điều đó với ba request trên cùng một kết nối. Chương trình kiểm module của mục 2.3 in từng cách biểu diễn của ba khối, các phần của mỗi literal, và kích thước bảng động sau mỗi literal có đánh index.

<details>
<summary>Output</summary>

```bash
python3 vec_check.py C.3.1 C.3.2 C.3.3
# -> C.3.1 field block: 20 octets, 4 representations
# ->    0  82 86 84 41 0f 77 77 77 2e 65 78 61 6d 70 6c 65
# ->   16  2e 63 6f 6d
# ->  off len  bytes             representation  index           field / part
# ->    0   1  82                indexed         2 (static)      :method: GET
# ->    1   1  86                indexed         6 (static)      :scheme: http
# ->    2   1  84                indexed         4 (static)      :path: /
# ->    3  17  410f7777..6f6d    incremental     1 (static)      :authority: www.example.com
# ->    3   1  41                  01 + 6-bit prefix 1: name of index 1 (:authority)
# ->    4   1  0f                  H=0, value length 15 (7-bit prefix)
# ->    5  15  7777772e..6f6d      value, raw: www.example.com
# ->             table size 0 -> 57, 0 evicted
# -> C.3.2 field block: 14 octets, 5 representations
# ->    0  82 86 84 be 58 08 6e 6f 2d 63 61 63 68 65
# ->  off len  bytes             representation  index           field / part
# ->    0   1  82                indexed         2 (static)      :method: GET
# ->    1   1  86                indexed         6 (static)      :scheme: http
# ->    2   1  84                indexed         4 (static)      :path: /
# ->    3   1  be                indexed         62 (dynamic 1)  :authority: www.example.com
# ->    4  10  58086e6f..6865    incremental     24 (static)     cache-control: no-cache
# ->    4   1  58                  01 + 6-bit prefix 24: name of index 24 (cache-control)
# ->    5   1  08                  H=0, value length 8 (7-bit prefix)
# ->    6   8  6e6f2d6361636865    value, raw: no-cache
# ->             table size 57 -> 110, 0 evicted
# -> C.3.3 field block: 29 octets, 5 representations
# ->    0  82 87 85 bf 40 0a 63 75 73 74 6f 6d 2d 6b 65 79
# ->   16  0c 63 75 73 74 6f 6d 2d 76 61 6c 75 65
# ->  off len  bytes             representation  index           field / part
# ->    0   1  82                indexed         2 (static)      :method: GET
# ->    1   1  87                indexed         7 (static)      :scheme: https
# ->    2   1  85                indexed         5 (static)      :path: /index.html
# ->    3   1  bf                indexed         63 (dynamic 2)  :authority: www.example.com
# ->    4  25  400a6375..7565    incremental                     custom-key: custom-value
# ->    4   1  40                  01 + 6-bit prefix 0: literal name follows
# ->    5   1  0a                  H=0, name length 10 (7-bit prefix)
# ->    6  10  63757374..6579      name, raw: custom-key
# ->   16   1  0c                  H=0, value length 12 (7-bit prefix)
# ->   17  12  63757374..7565      value, raw: custom-value
# ->             table size 110 -> 164, 0 evicted
```

</details>

- **C.3.1** (20 byte). `82 86 84` là ba field biểu diễn bằng index của bảng tĩnh. `41` là mẫu bit `01` của literal có đánh index với index 1: tên `:authority` lấy từ bảng tĩnh. `0f` là H 0 với độ dài 15, rồi 15 byte `www.example.com` nguyên văn. Decoder thêm entry `:authority: www.example.com` vào bảng động ở index 62, kích thước 57 byte (mục 6.2).
- **C.3.2** (14 byte). `be` = `0x80 | 62`: field `:authority` từng tốn 17 byte ở C.3.1 giờ chỉ tốn một byte. Literal `cache-control: no-cache` thêm một entry mới ở 62, và đẩy `:authority` lên 63.
- **C.3.3** (29 byte). `bf` = 63 trỏ vào cùng entry `:authority`. `40` là mẫu bit `01` với index 0, nghĩa là tên cũng là một chuỗi literal: `0a` và 10 byte `custom-key`, rồi `0c` và 12 byte `custom-value`. Sau khối này bảng có ba entry, tổng 164 byte.

Hình dưới đây vẽ bảng động sau mỗi khối của C.3. Mỗi ô màu là một entry của bảng động, ghi index, field và kích thước. Cùng một entry giữ cùng màu ở mọi hàng. Khối xám bên trái là cả 61 entry của bảng tĩnh. Mũi tên nối các vị trí của entry `:authority`.

<p align="center">
  <img src="images/index_space.svg" alt="Bảng động sau C.3.1, C.3.2 và C.3.3: entry :authority đi từ index 62 lên 63 rồi 64 khi hai entry mới chen vào ở 62">
</p>

Không byte nào trên dây báo trạng thái của bảng động. Encoder và decoder của một chiều giữ bảng giống nhau chỉ vì cả hai làm cùng các bước thêm và đẩy ra, trên cùng các khối, theo cùng thứ tự. Đó là lý do bên nhận phải giải mã cả khối của stream mà nó bỏ (mục 3.3). Mục 9.4 đo điều đó với nginx: literal có đánh index trong khối của một stream bị từ chối vẫn vào bảng, và stream sau đọc được entry đó.

### 6.2. Kích thước entry và eviction

Kích thước của bảng động đo bằng byte, không bằng số entry. [RFC 7541 mục 4.1](https://www.rfc-editor.org/rfc/rfc7541#section-4.1) định nghĩa: "The size of an entry is the sum of its name's length in octets (as defined in Section 5.2), its value's length in octets, and 32". Độ dài được tính trên chuỗi đã giải mã: "The size of an entry is calculated using the length of its name and value without any Huffman encoding applied". 32 byte là ước lượng chi phí quản lý một entry trong bộ nhớ của decoder. Ví dụ của RFC là hai con trỏ 64 bit tới tên và giá trị, cùng hai số nguyên 64 bit đếm số lần tham chiếu tới chúng, tổng cộng 32 byte. Kích thước của bảng là tổng kích thước các entry. Nó không được lớn hơn kích thước tối đa của bảng, mặc định là 4096 byte trong HTTP/2 (mục 6.4).

Trước khi thêm một entry, decoder đẩy các entry cũ nhất ra (eviction) cho tới khi entry mới vừa chỗ. Theo [RFC 7541 mục 4.4](https://www.rfc-editor.org/rfc/rfc7541#section-4.4), entry bị đẩy ra từ cuối bảng "until the size of the dynamic table is less than or equal to (maximum size - new entry size) or until the table is empty". Bảng động vì vậy là một hàng đợi FIFO: entry vào ở index 62 và ra ở index lớn nhất. Ví dụ C.5 của RFC dùng bảng tối đa 256 byte cho ba response, để eviction xảy ra ngay. C.6.2 lặp lại C.5.2 với chuỗi nén Huffman.

<details>
<summary>Output</summary>

```bash
python3 vec_check.py C.5.1 C.5.2 C.5.3 C.6.2
# -> C.5.1 field block: 70 octets, 4 representations
# ->    0  48 03 33 30 32 58 07 70 72 69 76 61 74 65 61 1d
# ->   16  4d 6f 6e 2c 20 32 31 20 4f 63 74 20 32 30 31 33
# ->   32  20 32 30 3a 31 33 3a 32 31 20 47 4d 54 6e 17 68
# ->   48  74 74 70 73 3a 2f 2f 77 77 77 2e 65 78 61 6d 70
# ->   64  6c 65 2e 63 6f 6d
# ->  off len  bytes             representation  index           field / part
# ->    0   5  4803333032        incremental     8 (static)      :status: 302
# ->    0   1  48                  01 + 6-bit prefix 8: name of index 8 (:status)
# ->    1   1  03                  H=0, value length 3 (7-bit prefix)
# ->    2   3  333032              value, raw: 302
# ->             table size 0 -> 42, 0 evicted
# ->    5   9  58077072..7465    incremental     24 (static)     cache-control: private
# ->    5   1  58                  01 + 6-bit prefix 24: name of index 24 (cache-control)
# ->    6   1  07                  H=0, value length 7 (7-bit prefix)
# ->    7   7  70726976617465      value, raw: private
# ->             table size 42 -> 94, 0 evicted
# ->   14  31  611d4d6f..4d54    incremental     33 (static)     date: Mon, 21 Oct 2013 20:13:21 GMT
# ->   14   1  61                  01 + 6-bit prefix 33: name of index 33 (date)
# ->   15   1  1d                  H=0, value length 29 (7-bit prefix)
# ->   16  29  4d6f6e2c..4d54      value, raw: Mon, 21 Oct 2013 20:13:21 GMT
# ->             table size 94 -> 159, 0 evicted
# ->   45  25  6e176874..6f6d    incremental     46 (static)     location: https://www.example.com
# ->   45   1  6e                  01 + 6-bit prefix 46: name of index 46 (location)
# ->   46   1  17                  H=0, value length 23 (7-bit prefix)
# ->   47  23  68747470..6f6d      value, raw: https://www.example.com
# ->             table size 159 -> 222, 0 evicted
# -> C.5.2 field block: 8 octets, 4 representations
# ->    0  48 03 33 30 37 c1 c0 bf
# ->  off len  bytes             representation  index           field / part
# ->    0   5  4803333037        incremental     8 (static)      :status: 307
# ->    0   1  48                  01 + 6-bit prefix 8: name of index 8 (:status)
# ->    1   1  03                  H=0, value length 3 (7-bit prefix)
# ->    2   3  333037              value, raw: 307
# ->             table size 222 -> 222, 1 evicted
# ->    5   1  c1                indexed         65 (dynamic 4)  cache-control: private
# ->    6   1  c0                indexed         64 (dynamic 3)  date: Mon, 21 Oct 2013 20:13:21 GMT
# ->    7   1  bf                indexed         63 (dynamic 2)  location: https://www.example.com
# -> C.5.3 field block: 98 octets, 6 representations
# ->    0  88 c1 61 1d 4d 6f 6e 2c 20 32 31 20 4f 63 74 20
# ->   16  32 30 31 33 20 32 30 3a 31 33 3a 32 32 20 47 4d
# ->   32  54 c0 5a 04 67 7a 69 70 77 38 66 6f 6f 3d 41 53
# ->   48  44 4a 4b 48 51 4b 42 5a 58 4f 51 57 45 4f 50 49
# ->   64  55 41 58 51 57 45 4f 49 55 3b 20 6d 61 78 2d 61
# ->   80  67 65 3d 33 36 30 30 3b 20 76 65 72 73 69 6f 6e
# ->   96  3d 31
# ->  off len  bytes             representation  index           field / part
# ->    0   1  88                indexed         8 (static)      :status: 200
# ->    1   1  c1                indexed         65 (dynamic 4)  cache-control: private
# ->    2  31  611d4d6f..4d54    incremental     33 (static)     date: Mon, 21 Oct 2013 20:13:22 GMT
# ->    2   1  61                  01 + 6-bit prefix 33: name of index 33 (date)
# ->    3   1  1d                  H=0, value length 29 (7-bit prefix)
# ->    4  29  4d6f6e2c..4d54      value, raw: Mon, 21 Oct 2013 20:13:22 GMT
# ->             table size 222 -> 235, 1 evicted
# ->   33   1  c0                indexed         64 (dynamic 3)  location: https://www.example.com
# ->   34   6  5a04677a6970      incremental     26 (static)     content-encoding: gzip
# ->   34   1  5a                  01 + 6-bit prefix 26: name of index 26 (content-encoding)
# ->   35   1  04                  H=0, value length 4 (7-bit prefix)
# ->   36   4  677a6970            value, raw: gzip
# ->             table size 235 -> 222, 1 evicted
# ->   40  58  7738666f..3d31    incremental     55 (static)     set-cookie: foo=ASDJKHQKBZXOQWEOPIUAXQWEOIU; max-age=3600; version=1
# ->   40   1  77                  01 + 6-bit prefix 55: name of index 55 (set-cookie)
# ->   41   1  38                  H=0, value length 56 (7-bit prefix)
# ->   42  56  666f6f3d..3d31      value, raw: foo=ASDJKHQKBZXOQWEOPIUAXQWEOIU; max-age=3600; version=1
# ->             table size 222 -> 215, 2 evicted
# -> C.6.2 field block: 8 octets, 4 representations
# ->    0  48 83 64 0e ff c1 c0 bf
# ->  off len  bytes             representation  index           field / part
# ->    0   5  4883640eff        incremental     8 (static)      :status: 307
# ->    0   1  48                  01 + 6-bit prefix 8: name of index 8 (:status)
# ->    1   1  83                  H=1, value length 3 (7-bit prefix)
# ->    2   3  640eff              value, Huffman: 307
# ->             table size 222 -> 222, 1 evicted
# ->    5   1  c1                indexed         65 (dynamic 4)  cache-control: private
# ->    6   1  c0                indexed         64 (dynamic 3)  date: Mon, 21 Oct 2013 20:13:21 GMT
# ->    7   1  bf                indexed         63 (dynamic 2)  location: https://www.example.com
```

</details>

- **C.5.1** (70 byte). Bốn literal có đánh index, tên `:status`, `cache-control`, `date` và `location` lấy từ bảng tĩnh. Bảng tăng 0 → 42 → 94 → 159 → 222 byte, chưa entry nào bị đẩy ra.
- **C.5.2** (8 byte). `:status: 307` cần 7 + 3 + 32 = 42 byte. 222 + 42 = 264 lớn hơn 256, nên entry cũ nhất `:status: 302` (42 byte) ra trước, rồi entry mới vào. Bảng vẫn 222 byte, với `1 evicted`. Ba byte `c1 c0 bf` là index 65, 64 và 63: ba entry còn lại của C.5.1, mỗi entry đã lên một index.
- **C.5.3** (98 byte). Ba literal đẩy ra bốn entry. `date` mới (65 byte) đẩy `cache-control` (52 byte) ra. `content-encoding: gzip` (52 byte) đẩy `date` cũ (65 byte) ra. `set-cookie` (98 byte) cần đẩy hai entry, `location` (63 byte) và `:status: 307` (42 byte), và bảng còn 215 byte. Byte `c1` đứng trước literal `date` nên vẫn trỏ được `cache-control`: mỗi index được giải theo bảng ở đúng thời điểm decoder đọc nó.
- **C.6.2** (8 byte). Giá trị `307` nén Huffman thành `83 64 0e ff`, nhưng entry vẫn tốn 42 byte và vẫn đẩy `:status: 302` ra, vì kích thước tính trên giá trị đã giải mã. Dòng cuối của Output ở mục 7.4 đếm 10 entry bị đẩy ra qua C.5 và C.6, mỗi dãy 5 entry.

Một entry lớn hơn cả kích thước tối đa không gây lỗi. Decoder đẩy mọi entry ra và không thêm entry đó. RFC 7541 mục 4.4 viết: "It is not an error to attempt to add an entry that is larger than the maximum size". Cùng mục đó nhắc một bẫy cho người viết decoder: tên của entry mới có thể lấy từ chính entry sắp bị đẩy ra. RFC dặn: "Implementations are cautioned to avoid deleting the referenced name if the referenced entry is evicted from the dynamic table prior to inserting the new entry". Mục 6.3 đo cả hai trường hợp với nginx.

### 6.3. Bảng động trong nginx

Mục này đọc bảng động của bộ giải mã nginx qua debug log. Các chương trình ở mục 6, 7 và 9 gửi khối field tự dựng tới nginx trên h2c, mỗi khối trong một frame HEADERS. Script đầu dưới đây chạy nginx với debug log trên web server, rồi chạy một chương trình trên laptop. Thư viện thứ hai chứa các bước chung cho mỗi khối: in hex dump, giải mã khối bằng module, gửi khối, in các frame nginx trả về và lọc các dòng HPACK trong error log của nginx. Byte nào không do encoder của module dựng có một dòng `hand-made:` ghi lý do.

<details>
<summary>Code (dec_lab.sh)</summary>

```bash
#!/bin/bash
# nginx 1.30.9 on the web server, h2c prior knowledge on port 80, debug log;
# then the program named on the command line, on the laptop.
#   unshare --user --map-root-user --net --mount bash dec_lab.sh dec_rep.py
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
WEB_LOG=debug web_start <<'CONF'
server {
    listen 80;
    http2 on;
    server_name www.example.net;
    location / {
        return 200 "hello\n";
    }
}
CONF
ip netns exec laptop python3 "$1"
web_stop
```

</details>

<details>
<summary>Code (dec_common.py)</summary>

```python
# dec_common.py - helpers of the dec_*.py programs: one HTTP/2 connection to
# the lab's nginx (h2c, port 80), field blocks sent in HEADERS frames, and for
# each block: its hex dump, its fields as hpack_codec.py decodes them, the
# frames nginx sends back, and the lines nginx writes to its error log for it
# ([info] lines without the ", client: ..." tail; HPACK debug lines without
# time, pid and connection number; values longer than 60 characters cut;
# table lines longer than 70 characters cut).
#   import dec_common as dc; c = dc.conn(); c.step('name', block)
import contextlib
import copy
import io
import re
import time
import h2raw
import hpack_codec as hc

HOST = 'www.example.net'
LOG = '/run/nginx/error.log'
GET = [(':method', 'GET'), (':scheme', 'http'), (':path', '/')]
GET_BLOCK = bytes([0x82, 0x86, 0x84])           # GET as indexed header fields 2, 6, 4
NOGET = (r'^(?!.*(get indexed header: [246]$|header: ":(method|scheme|path):))',
         'without the six lines of 82 86 84')
HPACK = re.compile(r'http2 (get indexed|table |new hpack|encoded string|raw string|header:|send GOAWAY)'
                   r'|http huffman')
CHECK = {'indexed': 'index', 'incremental': 'name, lengths; add', 'without': 'name, lengths',
         'never': 'name, lengths', 'size_update': 'size <= 4096'}
LEGEND = ('  check: index = from 1 up to 61 + entries; name = name index 0 or as index;'
          ' lengths = strings end inside the block; add = entry added')
printed = []


def cut(s, n=60):
    if len(s) > n:
        return '%s...(%d chars)' % (s[:n], len(s))
    return s


def quoted(m):                                # a logged "name: value", cut to 60 characters
    v = m.group(1)
    if v.endswith('"'):
        return '"%s"' % cut(v[:-1])
    return '"%s...(the log line ends here: nginx cuts lines at 2048 bytes)' % v[:60]


def log_raw():                                 # -> [(level, text)] of the error log
    out = []
    for line in open(LOG, encoding='latin-1'):
        m = re.match(r'\S+ \S+ \[(\w+)\] \d+#\d+: (?:\*\d+ )?(.*)', line.rstrip('\n'))
        if m:
            out.append((m.group(1), m.group(2)))
    return out


def log_lines():
    out = []
    for level, text in log_raw():
        if level == 'info':
            out.append('[info] ' + text.split(', client:')[0])
        elif HPACK.search(text):
            out.append('[debug] ' + re.sub(r'"(.*)', quoted, text))
    return out


def valid_prefix(dec, block):                 # -> rows of the longest prefix that decodes
    for k in range(len(block) - 1, -1, -1):
        d = copy.deepcopy(dec)
        try:
            return k, d.decode(block[:k])
        except hc.hpack_error:
            pass
    return 0, []


def trim(lines, keep, what):
    if keep and len(lines) > 2 * keep:
        return lines[:keep] + ['... %d %s' % (len(lines) - 2 * keep, what)] + lines[-keep:]
    return lines


def dump(block, keep=None):                   # h2raw.hex_dump, rows cut to the first and last keep
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        h2raw.hex_dump(block)
    for line in trim(buf.getvalue().splitlines(), keep, 'rows'):
        print(line)


def fields_table(rows, keep=None):
    lines = []
    if LEGEND not in printed:
        print(LEGEND)
        printed.append(LEGEND)
    print('  off len kind         index  H   field                                   check')
    for r in rows:
        if r['kind'] == 'size_update':
            field = 'new size %d' % r['new_size']
            h = '-'
        else:
            field = '%s: %s' % (r['name'], r['value'])
            if len(field) > 39:
                field = cut(field, 24)
            h = ''.join('-' if x is None else str(x) for x in (r['name_h'], r['value_h']))
        index = '-' if r['index'] is None else str(r['index'])
        lines.append('  %3d %3d %-12s %5s  %-3s %-39s %s' % (r['off'], r['len'], r['kind'], index, h,
                                                           field, CHECK[r['kind']]))
    for line in trim(lines, keep, 'rows'):
        print(line)


class conn:
    def __init__(self, quiet=False, only=None):   # quiet: one line for nginx's first frames;
        self.quiet = quiet                          # only: the default log filter of step()
        self.only = only
        self.c = h2raw.connect(HOST, 80)
        self.mod = hc.decoder()               # the module's decoder, fed the same blocks
        self.first = True
        self.sid = 1

    def frames(self, got):
        start = [f for f in got if f.sid == 0 and f.name in ('SETTINGS', 'WINDOW_UPDATE')]
        if self.quiet and start:
            print('<- connection start: ' + ', '.join(h2raw.show(f).split(' ')[0] + ' ACK' * (f.flags & 1)
                                                      for f in start))
            got = [f for f in got if f not in start]
        for f in got:
            if f.name == 'HEADERS':
                status = dict(f.fields or []).get(':status')
                print('<- HEADERS[%d] %d %s :status=%s' % (f.sid, f.length, h2raw.flag_names(f), status))
            else:
                print('<- ' + h2raw.show(f))

    def step(self, name, block, table=False, note=None, keep=None, only=None, log_keep=None):
        print('== ' + name)
        dump(block, keep)
        if note:
            print('  hand-made: ' + note)
        before = len(self.mod.table.entries)
        saved = copy.deepcopy(self.mod)
        try:
            fields_table(self.mod.decode(block), keep)
            self.verdict = 'valid'
        except hc.hpack_error as e:
            k, rows = valid_prefix(saved, block)
            fields_table(rows, keep)
            print('  %3d     decoding error' % k)
            self.verdict = 'decoding error, RFC 7541 section ' + str(e)
        print('module: ' + self.verdict)
        open(LOG, 'w').close()
        sid = self.sid
        self.sid += 2
        items = [h2raw.headers(sid, block)]
        if self.first:
            items = [h2raw.PREFACE, h2raw.settings([])] + items
            self.first = False
        print('-> HEADERS[%d] %d END_STREAM|END_HEADERS' % (sid, len(block)))
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            self.c.send(*items)
            got = self.c.read(until=lambda f: f.name == 'GOAWAY' or f.sid == sid and f.type in (0, 1)
                              and f.flags & 1)
            if got and got[-1].name == 'GOAWAY':
                self.c.read(idle=0.5)
        self.frames(got)
        if self.c.end:
            print('-- ' + self.c.end)
        time.sleep(0.1)
        lines = log_lines()
        self.info = [x for x in lines if x.startswith('[info]')]
        self.lines = lines
        only = only or self.only
        if only:                              # (regex, what it keeps)
            shown = [x for x in lines if x.startswith('[info]') or re.search(only[0], x)]
            print('log: %d of %d lines, %s:' % (len(shown), len(lines), only[1]))
            lines = shown
        for line in trim(lines, log_keep, 'lines'):
            print('log: ' + line)
        if table:
            print('module table (entries %d before, %d after):' % (before, len(self.mod.table.entries)))
            for line in trim(self.mod.table.lines(), keep, 'lines'):
                print('  ' + cut(line, 70))
        return got

    def close(self):
        self.c.close()
```

</details>

Bộ giải mã HPACK của nginx ghi các dòng debug sau:

<div align="center">

| Dòng trong log | Nghĩa | Nguồn |
|:---|:---|:---|
| `http2 get indexed header: N` | Field biểu diễn bằng index N | [ngx_http_v2_table.c dòng 117-119](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L117-L119) |
| `http2 get indexed name: N` | Literal lấy tên ở index N | Như trên |
| `http2 raw string, len:N` | Chuỗi literal N byte, H là 0. Với H là 1, chữ `raw` thành `encoded` | [ngx_http_v2.c dòng 1529-1531](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1529-L1531) |
| `http2 table add: "tên: giá trị"` | Bắt đầu thêm một entry, trước khi kiểm kích thước | [ngx_http_v2_table.c dòng 196-198](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L196-L198) |
| `http2 table account: S free:F` | Entry mới cần S byte, bảng còn trống F byte trước khi thêm | [ngx_http_v2_table.c dòng 309-311](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L309-L311) |
| `http2 new hpack table size: S was:W` | Kích thước tối đa đổi từ W thành S (mục 6.4) | [ngx_http_v2_table.c dòng 348-350](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L348-L350) |
| `http2 header: "tên: giá trị"` | Một field đã giải mã xong | [ngx_http_v2.c dòng 1786-1788](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1786-L1788) cho pseudo-header, [dòng 1865-1867](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1865-L1867) cho field khác |

</div>

Theo mã nguồn, nginx cấp bảng động ở lần thêm entry đầu tiên của kết nối ([ngx_http_v2_table.c dòng 200-219](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L200-L219)). Bảng gồm một mảng con trỏ tới entry, ban đầu 64 con trỏ, và vùng `storage` 4096 byte chứa tên và giá trị (`#define NGX_HTTP_V2_TABLE_SIZE 4096`, [dòng 13](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L13)). 32 byte của mỗi entry chỉ có trong biến đếm `free`, không chiếm chỗ trong `storage` ([dòng 307](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L307): `size += 32;`). Hai biến `added` và `deleted` đếm số entry đã thêm và đã đẩy ra từ đầu kết nối, nên bảng có `added - deleted` entry. Tên và giá trị được chép nối tiếp vào `storage` từ vị trí `pos`. Chuỗi chạm cuối vùng nhớ bị cắt đôi, phần sau ghi tiếp từ byte 0 ([dòng 237-266](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L237-L266)), nên `storage` là một vùng đệm vòng (ring buffer).

Log không in `pos`, `added` hay `deleted`. Chương trình dưới đây vì vậy giữ một mô hình của các biến này, viết theo mã nguồn, và so từng dòng `table account` của nginx với mô hình. Kết nối thứ nhất (các bước B1-B4) dùng entry 128 byte: tên `x-fill-NN` 9 byte, giá trị 87 byte, 9 + 87 + 32 = 128. 32 entry như vậy lấp đúng 4096 byte. Kết nối thứ hai (C1-C4) thêm một entry đúng 4096 byte, rồi một entry 4097 byte.

<details>
<summary>Code (dec_evict.py)</summary>

```python
# dec_evict.py - parts B and C: eviction in nginx's 4096-byte dynamic table.
# Connection 1 fills the table with 32 entries of 128 bytes, adds a 33rd and
# a 34th ... 43rd (each add evicts the oldest), then refers to index 94.
# Connection 2 adds an entry of exactly 4096 bytes, then one of 4097.
# A model of nginx's storage (ngx_http_v2_table.c 200-331: counters added and
# deleted, free bytes, write position pos in the 4096-byte ring of names and
# values) predicts every "table account" line and where each entry is stored.
#   (in the lab) ip netns exec laptop python3 dec_evict.py
import re
import dec_common as dc
import hpack_codec as hc

ALPHA = 'abcdefghijklmnopqrstuvwxyz' * 4


class ring:
    def __init__(self):
        self.size = self.free = 4096
        self.pos = self.added = self.deleted = 0
        self.lens = {}
        self.account = []                     # (size, free) as nginx logs them
        self.where = {}                       # name -> (name at, value at, bytes before the end)

    def add(self, name, value):
        n = len(name) + len(value) + 32
        self.account.append((n, self.free))
        if n <= self.free:
            self.free -= n
        elif n > self.size:
            self.deleted = self.added
            self.free = self.size
            return
        else:
            while n > self.free:
                self.free += 32 + sum(self.lens[self.deleted])
                self.deleted += 1
            self.free -= n
        at = []
        avail = 4096 - self.pos
        for s in (name, value):
            at.append(self.pos)
            if avail >= len(s):
                self.pos += len(s)
                avail -= len(s)
            else:
                self.where[name] = (at[0], self.pos, avail)
                self.pos = len(s) - avail
                avail = 4096 - self.pos
        self.lens[self.added] = (len(name), len(value))
        self.added += 1

    def state(self):
        return 'added %d deleted %d entries %d free %d pos %d' % (
            self.added, self.deleted, self.added - self.deleted, self.free, self.pos)


def fill(k):
    return ('x-fill-%02d' % k, ('%02d-' % k + ALPHA)[:87])


def check(model, c, start):                   # model's account lines against nginx's
    got = [tuple(map(int, m.groups())) for m in
           (re.search(r'account: (\d+) free:(\d+)', x) for x in c.lines) if m]
    want = model.account[start:]
    print('model: %s; %d account lines, equal to nginx\'s: %s' % (model.state(), len(got),
                                                                   got == want))
    return len(model.account)


def from_table(c, index):                     # the value nginx logs after "get indexed header: index"
    lines = [t for _, t in dc.log_raw()]
    i = lines.index('http2 get indexed header: %d' % index)
    return re.match(r'http2 header: "[^:]*: (.*)"$', lines[i + 1]).group(1)


AUTH = (':authority', dc.HOST, 'without')
name, value = fill(1)
print('fill entry: %d + %d + 32 = %d bytes, 4096 / %d = %d entries'
      % (len(name), len(value), hc.entry_size(name, value), hc.entry_size(name, value),
         4096 // hc.entry_size(name, value)))
enc = hc.encoder()
model = ring()
c = dc.conn(only=dc.NOGET)
fills = [fill(k) for k in range(1, 33)]
block = enc.encode(dc.GET + [AUTH] + [f + ('incremental',) for f in fills], huff=False)
for f in fills:
    model.add(*f)
c.step('B1: 32 entries of 128 bytes', block, table=True, keep=4, log_keep=4,
       only=('table account', 'the table account lines'))
n = check(model, c, 0)
block = enc.encode(dc.GET + [AUTH, fill(1) + ('indexed',), fill(33) + ('incremental',),
                             fill(2) + ('indexed',), fill(33) + ('indexed',)], huff=False)
model.add(*fill(33))
c.step('B2: index 93, add a 33rd entry, index 93 again, index 62', block, table=True, keep=4)
n = check(model, c, n)
fills = [fill(k) for k in range(34, 44)]
block = enc.encode(dc.GET + [AUTH] + [f + ('incremental',) for f in fills]
                   + [fill(43) + ('indexed',)], huff=False)
for f in fills:
    model.add(*f)
c.step('B3: entries 34 to 43, then index 62', block, table=True, keep=4,
       only=('table account|indexed header', 'the table account and indexed header lines'), log_keep=4)
n = check(model, c, n)
name, value = fill(43)
at_name, at_value, before_end = model.where[name]
print('model: %s stored at %d, value at %d: %d bytes up to 4096, %d bytes from 0'
      % (name, at_name, at_value, before_end, len(value) - before_end))
print('value nginx read back from index 62 equals the value sent: %s' % (from_table(c, 62) == value))
c.step('B4: index 94', dc.GET_BLOCK + hc.put_int(94, 7, 0x80), table=True, keep=4,
       note='de = indexed header field 94; the encoder refers only to entries it has')
c.close()

enc = hc.encoder()
model = ring()
c = dc.conn(only=dc.NOGET)
big = ('x-big', 'b' * (4096 - 32 - 5))
bigger = ('x-big', 'c' * (4097 - 32 - 5))
print('x-big entries: %d + %d + 32 = %d, %d + %d + 32 = %d'
      % (5, len(big[1]), hc.entry_size(*big), 5, len(bigger[1]), hc.entry_size(*bigger)))
block = enc.encode(dc.GET + [AUTH, ('x-request-id', '7f3a', 'incremental'), big + ('incremental',)],
                   huff=False)
model.add('x-request-id', '7f3a')
model.add(*big)
c.step('C1: an entry of 48 bytes, then one of 4096', block, table=True, keep=2)
n = check(model, c, 0)
c.step('C2: index 62', enc.encode(dc.GET + [AUTH, big + ('indexed',)], huff=False), table=True)
block = enc.encode(dc.GET + [AUTH, bigger + ('incremental',)], huff=False)
model.add(*bigger)
c.step('C3: an entry of 4097 bytes', block, table=True, keep=2)
n = check(model, c, n)
c.step('C4: index 62', dc.GET_BLOCK + hc.put_int(62, 7, 0x80), table=True,
       note='be = indexed header field 62; the encoder refers only to entries it has')
c.close()
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash dec_lab.sh dec_evict.py
# -> fill entry: 9 + 87 + 32 = 128 bytes, 4096 / 128 = 32 entries
# -> == B1: 32 entries of 128 bytes
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 40 09 78 2d 66 69 6c 6c 2d 30 31 57  .net@.x-fill-01W
# -> 0020  30 31 2d 61 62 63 64 65 66 67 68 69 6a 6b 6c 6d  01-abcdefghijklm
# -> 0030  6e 6f 70 71 72 73 74 75 76 77 78 79 7a 61 62 63  nopqrstuvwxyzabc
# -> ... 192 rows
# -> 0c40  67 68 69 6a 6b 6c 6d 6e 6f 70 71 72 73 74 75 76  ghijklmnopqrstuv
# -> 0c50  77 78 79 7a 61 62 63 64 65 66 67 68 69 6a 6b 6c  wxyzabcdefghijkl
# -> 0c60  6d 6e 6f 70 71 72 73 74 75 76 77 78 79 7a 61 62  mnopqrstuvwxyzab
# -> 0c70  63 64 65 66                                      cdef
# ->   check: index = from 1 up to 61 + entries; name = name index 0 or as index; lengths = strings end inside the block; add = entry added
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# -> ... 28 rows
# ->   2792  99 incremental      -  00  x-fill-29: 29-abcdefghij...(98 chars)   name, lengths; add
# ->   2891  99 incremental      -  00  x-fill-30: 30-abcdefghij...(98 chars)   name, lengths; add
# ->   2990  99 incremental      -  00  x-fill-31: 31-abcdefghij...(98 chars)   name, lengths; add
# ->   3089  99 incremental      -  00  x-fill-32: 32-abcdefghij...(98 chars)   name, lengths; add
# -> module: valid
# -> -> HEADERS[1] 3188 END_STREAM|END_HEADERS
# -> <- SETTINGS[0] 18 MAX_CONCURRENT_STREAMS=128 INITIAL_WINDOW_SIZE=65536 MAX_FRAME_SIZE=16777215
# -> <- WINDOW_UPDATE[0] 4 increment 2147418112
# -> <- SETTINGS[0] 0 ACK
# -> <- HEADERS[1] 57 END_HEADERS :status=200
# -> <- DATA[1] 6 END_STREAM
# -> log: 32 of 169 lines, the table account lines:
# -> log: [debug] http2 table account: 128 free:4096
# -> log: [debug] http2 table account: 128 free:3968
# -> log: [debug] http2 table account: 128 free:3840
# -> log: [debug] http2 table account: 128 free:3712
# -> log: ... 24 lines
# -> log: [debug] http2 table account: 128 free:512
# -> log: [debug] http2 table account: 128 free:384
# -> log: [debug] http2 table account: 128 free:256
# -> log: [debug] http2 table account: 128 free:128
# -> module table (entries 0 before, 32 after):
# ->   [  1] (s = 128) x-fill-32: 32-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [  2] (s = 128) x-fill-31: 31-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [  3] (s = 128) x-fill-30: 30-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [  4] (s = 128) x-fill-29: 29-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   ... 25 lines
# ->   [ 30] (s = 128) x-fill-03: 03-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [ 31] (s = 128) x-fill-02: 02-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [ 32] (s = 128) x-fill-01: 01-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->         Table size: 4096
# -> model: added 32 deleted 0 entries 32 free 0 pos 3072; 32 account lines, equal to nginx's: True
# -> == B2: index 93, add a 33rd entry, index 93 again, index 62
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 dd 40 09 78 2d 66 69 6c 6c 2d 33 33  .net.@.x-fill-33
# -> 0020  57 33 33 2d 61 62 63 64 65 66 67 68 69 6a 6b 6c  W33-abcdefghijkl
# -> 0030  6d 6e 6f 70 71 72 73 74 75 76 77 78 79 7a 61 62  mnopqrstuvwxyzab
# -> 0040  63 64 65 66 67 68 69 6a 6b 6c 6d 6e 6f 70 71 72  cdefghijklmnopqr
# -> 0050  73 74 75 76 77 78 79 7a 61 62 63 64 65 66 67 68  stuvwxyzabcdefgh
# -> 0060  69 6a 6b 6c 6d 6e 6f 70 71 72 73 74 75 76 77 78  ijklmnopqrstuvwx
# -> 0070  79 7a 61 62 63 64 65 66 dd be                    yzabcdef..
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20   1 indexed         93  --  x-fill-01: 01-abcdefghij...(98 chars)   index
# ->    21  99 incremental      -  00  x-fill-33: 33-abcdefghij...(98 chars)   name, lengths; add
# ->   120   1 indexed         93  --  x-fill-02: 02-abcdefghij...(98 chars)   index
# ->   121   1 indexed         62  --  x-fill-33: 33-abcdefghij...(98 chars)   index
# -> module: valid
# -> -> HEADERS[3] 122 END_STREAM|END_HEADERS
# -> <- HEADERS[3] 57 END_HEADERS :status=200
# -> <- DATA[3] 6 END_STREAM
# -> log: 14 of 20 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed header: 93
# -> log: [debug] http2 header: "x-fill-01: 01-abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrst...(98 chars)"
# -> log: [debug] http2 raw string, len:9
# -> log: [debug] http2 raw string, len:87
# -> log: [debug] http2 table add: "x-fill-33: 33-abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrst...(98 chars)"
# -> log: [debug] http2 table account: 128 free:0
# -> log: [debug] http2 header: "x-fill-33: 33-abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrst...(98 chars)"
# -> log: [debug] http2 get indexed header: 93
# -> log: [debug] http2 header: "x-fill-02: 02-abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrst...(98 chars)"
# -> log: [debug] http2 get indexed header: 62
# -> log: [debug] http2 header: "x-fill-33: 33-abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrst...(98 chars)"
# -> module table (entries 32 before, 32 after):
# ->   [  1] (s = 128) x-fill-33: 33-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [  2] (s = 128) x-fill-32: 32-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [  3] (s = 128) x-fill-31: 31-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [  4] (s = 128) x-fill-30: 30-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   ... 25 lines
# ->   [ 30] (s = 128) x-fill-04: 04-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [ 31] (s = 128) x-fill-03: 03-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [ 32] (s = 128) x-fill-02: 02-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->         Table size: 4096
# -> model: added 33 deleted 1 entries 32 free 0 pos 3168; 1 account lines, equal to nginx's: True
# -> == B3: entries 34 to 43, then index 62
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 40 09 78 2d 66 69 6c 6c 2d 33 34 57  .net@.x-fill-34W
# -> 0020  33 34 2d 61 62 63 64 65 66 67 68 69 6a 6b 6c 6d  34-abcdefghijklm
# -> 0030  6e 6f 70 71 72 73 74 75 76 77 78 79 7a 61 62 63  nopqrstuvwxyzabc
# -> ... 56 rows
# -> 03c0  69 6a 6b 6c 6d 6e 6f 70 71 72 73 74 75 76 77 78  ijklmnopqrstuvwx
# -> 03d0  79 7a 61 62 63 64 65 66 67 68 69 6a 6b 6c 6d 6e  yzabcdefghijklmn
# -> 03e0  6f 70 71 72 73 74 75 76 77 78 79 7a 61 62 63 64  opqrstuvwxyzabcd
# -> 03f0  65 66 be                                         ef.
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# -> ... 7 rows
# ->   713  99 incremental      -  00  x-fill-41: 41-abcdefghij...(98 chars)   name, lengths; add
# ->   812  99 incremental      -  00  x-fill-42: 42-abcdefghij...(98 chars)   name, lengths; add
# ->   911  99 incremental      -  00  x-fill-43: 43-abcdefghij...(98 chars)   name, lengths; add
# ->   1010   1 indexed         62  --  x-fill-43: 43-abcdefghij...(98 chars)   index
# -> module: valid
# -> -> HEADERS[5] 1011 END_STREAM|END_HEADERS
# -> <- HEADERS[5] 57 END_HEADERS :status=200
# -> <- DATA[5] 6 END_STREAM
# -> log: 14 of 61 lines, the table account and indexed header lines:
# -> log: [debug] http2 get indexed header: 2
# -> log: [debug] http2 get indexed header: 6
# -> log: [debug] http2 get indexed header: 4
# -> log: [debug] http2 table account: 128 free:0
# -> log: ... 6 lines
# -> log: [debug] http2 table account: 128 free:0
# -> log: [debug] http2 table account: 128 free:0
# -> log: [debug] http2 table account: 128 free:0
# -> log: [debug] http2 get indexed header: 62
# -> module table (entries 32 before, 32 after):
# ->   [  1] (s = 128) x-fill-43: 43-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [  2] (s = 128) x-fill-42: 42-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [  3] (s = 128) x-fill-41: 41-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [  4] (s = 128) x-fill-40: 40-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   ... 25 lines
# ->   [ 30] (s = 128) x-fill-14: 14-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [ 31] (s = 128) x-fill-13: 13-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [ 32] (s = 128) x-fill-12: 12-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->         Table size: 4096
# -> model: added 43 deleted 11 entries 32 free 0 pos 32; 10 account lines, equal to nginx's: True
# -> model: x-fill-43 stored at 4032, value at 4041: 55 bytes up to 4096, 32 bytes from 0
# -> value nginx read back from index 62 equals the value sent: True
# -> == B4: index 94
# -> 0000  82 86 84 de                                      ....
# ->   hand-made: de = indexed header field 94; the encoder refers only to entries it has
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3     decoding error
# -> module: decoding error, RFC 7541 section 2.3.3: index 94: Indices strictly greater than the sum of the lengths of both tables MUST be treated as a decoding error.
# -> -> HEADERS[7] 4 END_STREAM|END_HEADERS
# -> <- GOAWAY[0] 8 last_stream_id 7 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: 3 of 9 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed header: 94
# -> log: [info] client sent out of bound hpack table index: 32 while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 7, error 9
# -> module table (entries 32 before, 32 after):
# ->   [  1] (s = 128) x-fill-43: 43-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [  2] (s = 128) x-fill-42: 42-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [  3] (s = 128) x-fill-41: 41-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [  4] (s = 128) x-fill-40: 40-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   ... 25 lines
# ->   [ 30] (s = 128) x-fill-14: 14-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [ 31] (s = 128) x-fill-13: 13-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->   [ 32] (s = 128) x-fill-12: 12-abcdefghijklmnopqrstuvwxyzabcdefghijklmn...(114 chars)
# ->         Table size: 4096
# -> x-big entries: 5 + 4059 + 32 = 4096, 5 + 4060 + 32 = 4097
# -> == C1: an entry of 48 bytes, then one of 4096
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 40 0c 78 2d 72 65 71 75 65 73 74 2d  .net@.x-request-
# -> ... 253 rows
# -> 0ff0  62 62 62 62 62 62 62 62 62 62 62 62 62 62 62 62  bbbbbbbbbbbbbbbb
# -> 1000  62 62 62 62 62 62 62 62 62 62 62 62              bbbbbbbbbbbb
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# -> ... 2 rows
# ->    20  19 incremental      -  00  x-request-id: 7f3a                      name, lengths; add
# ->    39 4069 incremental      -  00  x-big: bbbbbbbbbbbbbbbbb...(4066 chars) name, lengths; add
# -> module: valid
# -> -> HEADERS[1] 4108 END_STREAM|END_HEADERS
# -> <- SETTINGS[0] 18 MAX_CONCURRENT_STREAMS=128 INITIAL_WINDOW_SIZE=65536 MAX_FRAME_SIZE=16777215
# -> <- WINDOW_UPDATE[0] 4 increment 2147418112
# -> <- SETTINGS[0] 0 ACK
# -> <- HEADERS[1] 57 END_HEADERS :status=200
# -> <- DATA[1] 6 END_STREAM
# -> log: 13 of 19 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 raw string, len:12
# -> log: [debug] http2 raw string, len:4
# -> log: [debug] http2 table add: "x-request-id: 7f3a"
# -> log: [debug] http2 table account: 48 free:4096
# -> log: [debug] http2 header: "x-request-id: 7f3a"
# -> log: [debug] http2 raw string, len:5
# -> log: [debug] http2 raw string, len:4059
# -> log: [debug] http2 table add: "x-big: bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb...(the log line ends here: nginx cuts lines at 2048 bytes)
# -> log: [debug] http2 table account: 4096 free:4048
# -> log: [debug] http2 header: "x-big: bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb...(the log line ends here: nginx cuts lines at 2048 bytes)
# -> module table (entries 0 before, 1 after):
# ->   [  1] (s = 4096) x-big: bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb...(4083 chars)
# ->         Table size: 4096
# -> model: added 2 deleted 1 entries 1 free 0 pos 4080; 2 account lines, equal to nginx's: True
# -> == C2: index 62
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 be                                   .net.
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20   1 indexed         62  --  x-big: bbbbbbbbbbbbbbbbb...(4066 chars) index
# -> module: valid
# -> -> HEADERS[3] 21 END_STREAM|END_HEADERS
# -> <- HEADERS[3] 57 END_HEADERS :status=200
# -> <- DATA[3] 6 END_STREAM
# -> log: 5 of 11 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed header: 62
# -> log: [debug] http2 header: "x-big: bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb...(the log line ends here: nginx cuts lines at 2048 bytes)
# -> module table (entries 1 before, 1 after):
# ->   [  1] (s = 4096) x-big: bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb...(4083 chars)
# ->         Table size: 4096
# -> == C3: an entry of 4097 bytes
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 7e 7f dd 1e 63 63 63 63 63 63 63 63  .net~...cccccccc
# -> ... 252 rows
# -> 0fe0  63 63 63 63 63 63 63 63 63 63 63 63 63 63 63 63  cccccccccccccccc
# -> 0ff0  63 63 63 63                                      cccc
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# -> ... 1 rows
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20 4064 incremental     62  -0  x-big: ccccccccccccccccc...(4067 chars) name, lengths; add
# -> module: valid
# -> -> HEADERS[5] 4084 END_STREAM|END_HEADERS
# -> <- HEADERS[5] 57 END_HEADERS :status=200
# -> <- DATA[5] 6 END_STREAM
# -> log: 8 of 14 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed name: 62
# -> log: [debug] http2 raw string, len:4060
# -> log: [debug] http2 table add: "x-big: ccccccccccccccccccccccccccccccccccccccccccccccccccccc...(the log line ends here: nginx cuts lines at 2048 bytes)
# -> log: [debug] http2 table account: 4097 free:0
# -> log: [debug] http2 header: "x-big: ccccccccccccccccccccccccccccccccccccccccccccccccccccc...(the log line ends here: nginx cuts lines at 2048 bytes)
# -> module table (entries 1 before, 0 after):
# ->         Table size:   0
# -> model: added 2 deleted 2 entries 0 free 4096 pos 4080; 1 account lines, equal to nginx's: True
# -> == C4: index 62
# -> 0000  82 86 84 be                                      ....
# ->   hand-made: be = indexed header field 62; the encoder refers only to entries it has
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3     decoding error
# -> module: decoding error, RFC 7541 section 2.3.3: index 62: Indices strictly greater than the sum of the lengths of both tables MUST be treated as a decoding error.
# -> -> HEADERS[7] 4 END_STREAM|END_HEADERS
# -> <- GOAWAY[0] 8 last_stream_id 7 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: 3 of 9 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed header: 62
# -> log: [info] client sent out of bound hpack table index: 0 while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 7, error 9
# -> module table (entries 0 before, 0 after):
# ->         Table size:   0
```

</details>

- **B1**. Một khối 3188 byte chứa 32 literal có đánh index. nginx ghi 32 dòng `table account`, từ `128 free:4096` giảm dần tới `128 free:128`, nên bảng hết chỗ trống sau entry cuối. Module cũng in `Table size: 4096` với 32 entry. Mô hình tới `free 0 pos 3072`, tức 32 lần 96 byte tên và giá trị, và cả 32 dòng account khớp với nginx.
- **B2**. `dd` = index 93 = 61 + 32, entry cũ nhất: nginx ghi `get indexed header: 93` và trả `x-fill-01`. Literal `x-fill-33` sau đó cần 128 byte, trong khi bảng ghi `free:0`. Vòng lặp eviction chạy một lần và đẩy `x-fill-01` ra ([ngx_http_v2_table.c dòng 324-327](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L324-L327)). Cùng byte `dd` sau đó trả `x-fill-02`, và `be` = 62 trả `x-fill-33`: mọi entry đã lên một index.
- **B3**. Mười entry `x-fill-34` tới `x-fill-43` đẩy ra mười entry cũ, mỗi entry một dòng `128 free:0`. Theo mô hình, tên của `x-fill-43` nằm ở byte 4032 của `storage` và giá trị ở byte 4041. Giá trị vì vậy có 55 byte tới cuối vùng nhớ và 32 byte từ byte 0. Theo mã nguồn, nginx đọc một giá trị như vậy bằng cách chép phần tới cuối vùng nhớ rồi phần từ byte 0 ([dòng 166-174](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L166-L174)). Index 62 đọc lại entry đó, và giá trị nginx trả bằng đúng giá trị đã gửi.
- **B4**. `de` = 94, lớn hơn 61 + 32 = 93. nginx ghi `client sent out of bound hpack table index: 32` và đóng kết nối bằng GOAWAY với COMPRESSION_ERROR. Số 32 trong log là index trừ 62, vì hàm trừ 1 rồi trừ 61 trước khi ghi log ([dòng 121-130](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L121-L130), [dòng 181-182](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L181-L182)).
- **C1**. Kết nối mới thêm `x-request-id: 7f3a` (48 byte), rồi `x-big` với giá trị 4059 byte: 5 + 4059 + 32 = 4096. nginx ghi `table account: 4096 free:4048`. Entry không vừa chỗ trống nhưng không lớn hơn bảng, nên vòng lặp đẩy `x-request-id` ra và entry mới lấp đầy bảng.
- **C2**. `be` trả `x-big`. Dòng log của field này dừng sau khoảng 2000 ký tự, vì nginx cắt mọi dòng log ở `NGX_MAX_ERROR_STR` = 2048 byte ([src/core/ngx_log.h dòng 79](https://github.com/nginx/nginx/blob/release-1.30.9/src/core/ngx_log.h#L79)).
- **C3**. `x-big` với giá trị 4060 byte là một entry 4097 byte. Encoder gửi tên bằng index 62, chính entry `x-big` sắp bị đẩy ra, đúng bẫy mà RFC 7541 mục 4.4 nhắc. nginx chép tên vào bộ nhớ của request ngay khi đọc index ([dòng 134-150](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L134-L150)), trước mọi thay đổi của bảng. Dòng `table account: 4097 free:0` cho thấy entry lớn hơn bảng. Hàm `ngx_http_v2_table_account()`, hàm ghi dòng `table account`, đặt `deleted` bằng `added`, tức đẩy mọi entry ra, rồi trả `NGX_DECLINED` ([dòng 318-322](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L318-L322)). Hàm `ngx_http_v2_add_header()`, hàm ghi dòng `table add`, trả về mà không lưu entry ([dòng 221-225](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L221-L225)). Dòng `table add` vẫn có trong log vì nó được ghi trước phép kiểm. Request vẫn nhận 200, và log có dòng `http2 header` của `x-big`.
- **C4**. `be` trên bảng rỗng: `out of bound hpack table index: 0` và GOAWAY với COMPRESSION_ERROR. C3 và C4 cùng cho thấy nginx làm đúng RFC 7541 mục 4.4: entry quá lớn làm rỗng bảng, không gây lỗi.

### 6.4. Cập nhật kích thước bảng động

Kích thước tối đa của bảng động do decoder đặt, vì decoder là bên giữ bộ nhớ. [RFC 9113 mục 4.3.1](https://www.rfc-editor.org/rfc/rfc9113#section-4.3.1) viết: "The dynamic table has a maximum size that is set by an HPACK decoder. An endpoint communicates the size chosen by its HPACK decoder context using the SETTINGS_HEADER_TABLE_SIZE setting". Giá trị đầu là 4096 ở cả hai chiều: "When a connection is established, the dynamic table size for the HPACK decoder and encoder at both endpoints starts at 4,096 bytes, the initial value of the SETTINGS_HEADER_TABLE_SIZE setting". Encoder được dùng bảng nhỏ hơn mức tối đa đó. Nó báo kích thước nó chọn bằng một lệnh cập nhật kích thước bảng động (dynamic table size update): mẫu bit `001` và một số nguyên tiền tố 5 bit ([RFC 7541 mục 6.3](https://www.rfc-editor.org/rfc/rfc7541#section-6.3)).

Ba quy tắc của [RFC 7541 mục 4.2](https://www.rfc-editor.org/rfc/rfc7541#section-4.2) và RFC 7541 mục 6.3 giới hạn lệnh này:

1. **Chỗ đứng**. "This dynamic table size update MUST occur at the beginning of the first header block following the change to the dynamic table size."
2. **Số lệnh**. Khi mức tối đa đổi nhiều lần giữa hai khối, encoder báo mức nhỏ nhất rồi mức cuối cùng: "The final maximum size is always signaled, resulting in at most two dynamic table size updates."
3. **Giới hạn**. "The new maximum size MUST be lower than or equal to the limit determined by the protocol using HPACK. A value that exceeds this limit MUST be treated as a decoding error."

Kích thước giảm thì entry cũ bị đẩy ra cho tới khi bảng vừa ([RFC 7541 mục 4.3](https://www.rfc-editor.org/rfc/rfc7541#section-4.3)). Mục 4.2 dùng điều này để xóa bảng: "This mechanism can be used to completely clear entries from the dynamic table by setting a maximum size of 0, which can subsequently be restored."

Khi làm server, nginx không gửi SETTINGS_HEADER_TABLE_SIZE. Hàm gửi SETTINGS của nó chỉ ghi ba tham số (`len = NGX_HTTP_V2_SETTINGS_PARAM_SIZE * 3;`, [ngx_http_v2.c dòng 2734-2777](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L2734-L2777)). Kích thước tối đa của bảng request vì vậy là giá trị đầu 4096, bằng `NGX_HTTP_V2_TABLE_SIZE`. Ở chiều ngược lại, nginx là encoder của response. Khi client gửi SETTINGS_HEADER_TABLE_SIZE, nginx mở khối response kế tiếp bằng `20`, cập nhật kích thước bảng động về 0, với bất kỳ giá trị nào client gửi ([2.md mục 4.3](../2.md#43-headers-đầu-tiên), [2.md mục 4.6](../2.md#46-lỗi-lúc-mở-kết-nối)). Mục 8.3 xem lệnh đó trong response cho Chrome.

Chương trình dưới đây thử chiều request với sáu kết nối. Hàm `set_size()` của encoder trong module đặt các lệnh cập nhật ở đầu khối kế tiếp. Lệnh nằm sau một field (D6) và giá trị 4097 (D5) được dựng tay.

<details>
<summary>Code (dec_size.py)</summary>

```python
# dec_size.py - part D: dynamic table size updates sent to nginx, one
# connection per case: D1 size 0 after two entries, D2 size 0 as the first
# representation of the connection, D3 sizes 0 and 4096 in one block, D4
# three updates in one block, D5 size 4097, D6 an update after a field.
# Also prints the SETTINGS frame nginx sends first.
#   (in the lab) ip netns exec laptop python3 dec_size.py
import h2raw
import dec_common as dc
import hpack_codec as hc

AUTH = (':authority', dc.HOST, 'without')
TWO = dc.GET + [(':authority', dc.HOST, 'incremental'), ('x-request-id', '7f3a', 'incremental')]


def ref(index):
    return dc.GET_BLOCK + hc.put_int(index, 7, 0x80)


def settings(c):
    for f in c.c.frames:
        if f.name == 'SETTINGS' and not f.flags & 1:
            print('nginx SETTINGS payload %s: %d parameters, %s; HEADER_TABLE_SIZE in it: %s'
                  % (f.payload.hex(' '), len(f.settings),
                     ' '.join('%s=%d' % (h2raw.SETTINGS[i], v) for i, v in f.settings),
                     any(i == 1 for i, v in f.settings)))


enc = hc.encoder()
c = dc.conn(only=dc.NOGET)
c.step('D1 request 1: two entries', enc.encode(TWO, huff=False), table=True)
settings(c)
enc.set_size(0)
c.step('D1 request 2: size update 0 first', enc.encode(dc.GET + [AUTH], huff=False), table=True)
c.step('D1 request 3: index 62', ref(62), table=True,
       note='be = indexed header field 62 on an empty table')
c.close()

enc = hc.encoder()
c = dc.conn(only=dc.NOGET)
enc.set_size(0)
c.step('D2 request 1: size update 0, then a literal with incremental indexing',
       enc.encode(dc.GET + [(':authority', dc.HOST, 'incremental')], huff=False), table=True)
c.step('D2 request 2: index 62', ref(62), table=True,
       note='be = indexed header field 62; the module\'s table (size 0) is empty')
c.close()

enc = hc.encoder()
c = dc.conn(only=dc.NOGET)
c.step('D3 request 1: two entries', enc.encode(TWO, huff=False), table=True)
enc.set_size(0, 4096)
c.step('D3 request 2: size updates 0 and 4096, then a new entry',
       enc.encode(dc.GET + [AUTH, ('x-trace', 'on', 'incremental')], huff=False), table=True)
c.step('D3 request 3: index 62, then 63', ref(62) + hc.put_int(63, 7, 0x80), table=True,
       note='bf = indexed header field 63, the entries of request 1 are gone')
c.close()

enc = hc.encoder()
c = dc.conn(only=dc.NOGET)
enc.set_size(4096, 0, 4096)
c.step('D4: three size updates 4096, 0, 4096 in one block',
       enc.encode(dc.GET + [AUTH], huff=False), table=True)
c.close()

c = dc.conn(only=dc.NOGET)
c.step('D5: size update 4097', hc.put_int(4097, 5, 0x20) + dc.GET_BLOCK,
       note='3f e2 1f = size update 4097 (31 + 0x62 + 0x1f * 128), above the limit 4096')
c.close()

enc = hc.encoder()
c = dc.conn(only=dc.NOGET)
block = enc.encode(dc.GET + [(':authority', dc.HOST, 'incremental')], huff=False)
block += hc.put_int(0, 5, 0x20) + enc.encode([('user-agent', 'h2raw', 'without')], huff=False)
c.step('D6 request 1: size update 0 after an entry was added', block, table=True,
       note='20 at offset 20 = size update 0 after four fields')
c.mod.table.resize(0)
print('module: stopped at offset 20; its table set to size 0, the update nginx applied')
c.step('D6 request 2: index 62', ref(62), table=True,
       note='be = indexed header field 62')
c.close()
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash dec_lab.sh dec_size.py
# -> == D1 request 1: two entries
# -> 0000  82 86 84 41 0f 77 77 77 2e 65 78 61 6d 70 6c 65  ...A.www.example
# -> 0010  2e 6e 65 74 40 0c 78 2d 72 65 71 75 65 73 74 2d  .net@.x-request-
# -> 0020  69 64 04 37 66 33 61                             id.7f3a
# ->   check: index = from 1 up to 61 + entries; name = name index 0 or as index; lengths = strings end inside the block; add = entry added
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 incremental      1  -0  :authority: www.example.net             name, lengths; add
# ->    20  19 incremental      -  00  x-request-id: 7f3a                      name, lengths; add
# -> module: valid
# -> -> HEADERS[1] 39 END_STREAM|END_HEADERS
# -> <- SETTINGS[0] 18 MAX_CONCURRENT_STREAMS=128 INITIAL_WINDOW_SIZE=65536 MAX_FRAME_SIZE=16777215
# -> <- WINDOW_UPDATE[0] 4 increment 2147418112
# -> <- SETTINGS[0] 0 ACK
# -> <- HEADERS[1] 57 END_HEADERS :status=200
# -> <- DATA[1] 6 END_STREAM
# -> log: 10 of 16 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 table add: ":authority: www.example.net"
# -> log: [debug] http2 table account: 57 free:4096
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 raw string, len:12
# -> log: [debug] http2 raw string, len:4
# -> log: [debug] http2 table add: "x-request-id: 7f3a"
# -> log: [debug] http2 table account: 48 free:4039
# -> log: [debug] http2 header: "x-request-id: 7f3a"
# -> module table (entries 0 before, 2 after):
# ->   [  1] (s =  48) x-request-id: 7f3a
# ->   [  2] (s =  57) :authority: www.example.net
# ->         Table size: 105
# -> nginx SETTINGS payload 00 03 00 00 00 80 00 04 00 01 00 00 00 05 00 ff ff ff: 3 parameters, MAX_CONCURRENT_STREAMS=128 INITIAL_WINDOW_SIZE=65536 MAX_FRAME_SIZE=16777215; HEADER_TABLE_SIZE in it: False
# -> == D1 request 2: size update 0 first
# -> 0000  20 82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c   .....www.exampl
# -> 0010  65 2e 6e 65 74                                   e.net
# ->   off len kind         index  H   field                                   check
# ->     0   1 size_update      -  -   new size 0                              size <= 4096
# ->     1   1 indexed          2  --  :method: GET                            index
# ->     2   1 indexed          6  --  :scheme: http                           index
# ->     3   1 indexed          4  --  :path: /                                index
# ->     4  17 without          1  -0  :authority: www.example.net             name, lengths
# -> module: valid
# -> -> HEADERS[3] 21 END_STREAM|END_HEADERS
# -> <- HEADERS[3] 57 END_HEADERS :status=200
# -> <- DATA[3] 6 END_STREAM
# -> log: 4 of 10 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 new hpack table size: 0 was:4096
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> module table (entries 2 before, 0 after):
# ->         Table size:   0
# -> == D1 request 3: index 62
# -> 0000  82 86 84 be                                      ....
# ->   hand-made: be = indexed header field 62 on an empty table
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3     decoding error
# -> module: decoding error, RFC 7541 section 2.3.3: index 62: Indices strictly greater than the sum of the lengths of both tables MUST be treated as a decoding error.
# -> -> HEADERS[5] 4 END_STREAM|END_HEADERS
# -> <- GOAWAY[0] 8 last_stream_id 5 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: 3 of 9 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed header: 62
# -> log: [info] client sent out of bound hpack table index: 0 while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 5, error 9
# -> module table (entries 0 before, 0 after):
# ->         Table size:   0
# -> == D2 request 1: size update 0, then a literal with incremental indexing
# -> 0000  20 82 86 84 41 0f 77 77 77 2e 65 78 61 6d 70 6c   ...A.www.exampl
# -> 0010  65 2e 6e 65 74                                   e.net
# ->   off len kind         index  H   field                                   check
# ->     0   1 size_update      -  -   new size 0                              size <= 4096
# ->     1   1 indexed          2  --  :method: GET                            index
# ->     2   1 indexed          6  --  :scheme: http                           index
# ->     3   1 indexed          4  --  :path: /                                index
# ->     4  17 incremental      1  -0  :authority: www.example.net             name, lengths; add
# -> module: valid
# -> -> HEADERS[1] 21 END_STREAM|END_HEADERS
# -> <- SETTINGS[0] 18 MAX_CONCURRENT_STREAMS=128 INITIAL_WINDOW_SIZE=65536 MAX_FRAME_SIZE=16777215
# -> <- WINDOW_UPDATE[0] 4 increment 2147418112
# -> <- SETTINGS[0] 0 ACK
# -> <- HEADERS[1] 57 END_HEADERS :status=200
# -> <- DATA[1] 6 END_STREAM
# -> log: 6 of 12 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 new hpack table size: 0 was:0
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 table add: ":authority: www.example.net"
# -> log: [debug] http2 table account: 57 free:4096
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> module table (entries 0 before, 0 after):
# ->         Table size:   0
# -> == D2 request 2: index 62
# -> 0000  82 86 84 be                                      ....
# ->   hand-made: be = indexed header field 62; the module's table (size 0) is empty
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3     decoding error
# -> module: decoding error, RFC 7541 section 2.3.3: index 62: Indices strictly greater than the sum of the lengths of both tables MUST be treated as a decoding error.
# -> -> HEADERS[3] 4 END_STREAM|END_HEADERS
# -> <- HEADERS[3] 57 END_HEADERS :status=200
# -> <- DATA[3] 6 END_STREAM
# -> log: 2 of 8 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed header: 62
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> module table (entries 0 before, 0 after):
# ->         Table size:   0
# -> == D3 request 1: two entries
# -> 0000  82 86 84 41 0f 77 77 77 2e 65 78 61 6d 70 6c 65  ...A.www.example
# -> 0010  2e 6e 65 74 40 0c 78 2d 72 65 71 75 65 73 74 2d  .net@.x-request-
# -> 0020  69 64 04 37 66 33 61                             id.7f3a
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 incremental      1  -0  :authority: www.example.net             name, lengths; add
# ->    20  19 incremental      -  00  x-request-id: 7f3a                      name, lengths; add
# -> module: valid
# -> -> HEADERS[1] 39 END_STREAM|END_HEADERS
# -> <- SETTINGS[0] 18 MAX_CONCURRENT_STREAMS=128 INITIAL_WINDOW_SIZE=65536 MAX_FRAME_SIZE=16777215
# -> <- WINDOW_UPDATE[0] 4 increment 2147418112
# -> <- SETTINGS[0] 0 ACK
# -> <- HEADERS[1] 57 END_HEADERS :status=200
# -> <- DATA[1] 6 END_STREAM
# -> log: 10 of 16 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 table add: ":authority: www.example.net"
# -> log: [debug] http2 table account: 57 free:4096
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 raw string, len:12
# -> log: [debug] http2 raw string, len:4
# -> log: [debug] http2 table add: "x-request-id: 7f3a"
# -> log: [debug] http2 table account: 48 free:4039
# -> log: [debug] http2 header: "x-request-id: 7f3a"
# -> module table (entries 0 before, 2 after):
# ->   [  1] (s =  48) x-request-id: 7f3a
# ->   [  2] (s =  57) :authority: www.example.net
# ->         Table size: 105
# -> == D3 request 2: size updates 0 and 4096, then a new entry
# -> 0000  20 3f e1 1f 82 86 84 01 0f 77 77 77 2e 65 78 61   ?.......www.exa
# -> 0010  6d 70 6c 65 2e 6e 65 74 40 07 78 2d 74 72 61 63  mple.net@.x-trac
# -> 0020  65 02 6f 6e                                      e.on
# ->   off len kind         index  H   field                                   check
# ->     0   1 size_update      -  -   new size 0                              size <= 4096
# ->     1   3 size_update      -  -   new size 4096                           size <= 4096
# ->     4   1 indexed          2  --  :method: GET                            index
# ->     5   1 indexed          6  --  :scheme: http                           index
# ->     6   1 indexed          4  --  :path: /                                index
# ->     7  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    24  12 incremental      -  00  x-trace: on                             name, lengths; add
# -> module: valid
# -> -> HEADERS[3] 36 END_STREAM|END_HEADERS
# -> <- HEADERS[3] 57 END_HEADERS :status=200
# -> <- DATA[3] 6 END_STREAM
# -> log: 10 of 16 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 new hpack table size: 0 was:4096
# -> log: [debug] http2 new hpack table size: 4096 was:0
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 raw string, len:7
# -> log: [debug] http2 raw string, len:2
# -> log: [debug] http2 table add: "x-trace: on"
# -> log: [debug] http2 table account: 41 free:4096
# -> log: [debug] http2 header: "x-trace: on"
# -> module table (entries 2 before, 1 after):
# ->   [  1] (s =  41) x-trace: on
# ->         Table size:  41
# -> == D3 request 3: index 62, then 63
# -> 0000  82 86 84 be bf                                   .....
# ->   hand-made: bf = indexed header field 63, the entries of request 1 are gone
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3   1 indexed         62  --  x-trace: on                             index
# ->     4     decoding error
# -> module: decoding error, RFC 7541 section 2.3.3: index 63: Indices strictly greater than the sum of the lengths of both tables MUST be treated as a decoding error.
# -> -> HEADERS[5] 5 END_STREAM|END_HEADERS
# -> <- GOAWAY[0] 8 last_stream_id 5 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: 5 of 11 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed header: 62
# -> log: [debug] http2 header: "x-trace: on"
# -> log: [debug] http2 get indexed header: 63
# -> log: [info] client sent out of bound hpack table index: 1 while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 5, error 9
# -> module table (entries 1 before, 1 after):
# ->   [  1] (s =  41) x-trace: on
# ->         Table size:  41
# -> == D4: three size updates 4096, 0, 4096 in one block
# -> 0000  3f e1 1f 20 3f e1 1f 82 86 84 01 0f 77 77 77 2e  ?.. ?.......www.
# -> 0010  65 78 61 6d 70 6c 65 2e 6e 65 74                 example.net
# ->   off len kind         index  H   field                                   check
# ->     0   3 size_update      -  -   new size 4096                           size <= 4096
# ->     3   1 size_update      -  -   new size 0                              size <= 4096
# ->     4   3 size_update      -  -   new size 4096                           size <= 4096
# ->     7   1 indexed          2  --  :method: GET                            index
# ->     8   1 indexed          6  --  :scheme: http                           index
# ->     9   1 indexed          4  --  :path: /                                index
# ->    10  17 without          1  -0  :authority: www.example.net             name, lengths
# -> module: valid
# -> -> HEADERS[1] 27 END_STREAM|END_HEADERS
# -> <- SETTINGS[0] 18 MAX_CONCURRENT_STREAMS=128 INITIAL_WINDOW_SIZE=65536 MAX_FRAME_SIZE=16777215
# -> <- WINDOW_UPDATE[0] 4 increment 2147418112
# -> <- SETTINGS[0] 0 ACK
# -> <- HEADERS[1] 57 END_HEADERS :status=200
# -> <- DATA[1] 6 END_STREAM
# -> log: 6 of 12 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 new hpack table size: 4096 was:0
# -> log: [debug] http2 new hpack table size: 0 was:4096
# -> log: [debug] http2 new hpack table size: 4096 was:0
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> module table (entries 0 before, 0 after):
# ->         Table size:   0
# -> == D5: size update 4097
# -> 0000  3f e2 1f 82 86 84                                ?.....
# ->   hand-made: 3f e2 1f = size update 4097 (31 + 0x62 + 0x1f * 128), above the limit 4096
# ->   off len kind         index  H   field                                   check
# ->     0     decoding error
# -> module: decoding error, RFC 7541 section 6.3: size 4097 > limit 4096: A value that exceeds this limit MUST be treated as a decoding error.
# -> -> HEADERS[1] 6 END_STREAM|END_HEADERS
# -> <- SETTINGS[0] 18 MAX_CONCURRENT_STREAMS=128 INITIAL_WINDOW_SIZE=65536 MAX_FRAME_SIZE=16777215
# -> <- WINDOW_UPDATE[0] 4 increment 2147418112
# -> <- SETTINGS[0] 0 ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: 2 of 2 lines, without the six lines of 82 86 84:
# -> log: [info] client sent invalid table size update: 4097 while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 9
# -> == D6 request 1: size update 0 after an entry was added
# -> 0000  82 86 84 41 0f 77 77 77 2e 65 78 61 6d 70 6c 65  ...A.www.example
# -> 0010  2e 6e 65 74 20 0f 2b 05 68 32 72 61 77           .net .+.h2raw
# ->   hand-made: 20 at offset 20 = size update 0 after four fields
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 incremental      1  -0  :authority: www.example.net             name, lengths; add
# ->    20     decoding error
# -> module: decoding error, RFC 7541 section 4.2: size update after a field: This dynamic table size update MUST occur at the beginning of the first header block following the change to the dynamic table size.
# -> -> HEADERS[1] 29 END_STREAM|END_HEADERS
# -> <- SETTINGS[0] 18 MAX_CONCURRENT_STREAMS=128 INITIAL_WINDOW_SIZE=65536 MAX_FRAME_SIZE=16777215
# -> <- WINDOW_UPDATE[0] 4 increment 2147418112
# -> <- SETTINGS[0] 0 ACK
# -> <- HEADERS[1] 57 END_HEADERS :status=200
# -> <- DATA[1] 6 END_STREAM
# -> log: 9 of 15 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 table add: ":authority: www.example.net"
# -> log: [debug] http2 table account: 57 free:4096
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 new hpack table size: 0 was:4096
# -> log: [debug] http2 get indexed name: 58
# -> log: [debug] http2 raw string, len:5
# -> log: [debug] http2 header: "user-agent: h2raw"
# -> module table (entries 0 before, 1 after):
# ->   [  1] (s =  57) :authority: www.example.net
# ->         Table size:  57
# -> module: stopped at offset 20; its table set to size 0, the update nginx applied
# -> == D6 request 2: index 62
# -> 0000  82 86 84 be                                      ....
# ->   hand-made: be = indexed header field 62
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3     decoding error
# -> module: decoding error, RFC 7541 section 2.3.3: index 62: Indices strictly greater than the sum of the lengths of both tables MUST be treated as a decoding error.
# -> -> HEADERS[3] 4 END_STREAM|END_HEADERS
# -> <- GOAWAY[0] 8 last_stream_id 3 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: 3 of 9 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed header: 62
# -> log: [info] client sent out of bound hpack table index: 0 while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 3, error 9
# -> module table (entries 0 before, 0 after):
# ->         Table size:   0
```

</details>

- **SETTINGS của nginx**. Dòng `nginx SETTINGS payload` tách frame SETTINGS đầu tiên của nginx thành ba tham số 6 byte: MAX_CONCURRENT_STREAMS 128, INITIAL_WINDOW_SIZE 65536 và MAX_FRAME_SIZE 16777215. Không có HEADER_TABLE_SIZE (`False`).
- **D1, kích thước 0 sau hai entry**. Request 2 mở đầu bằng `20`, mẫu bit `001` với tiền tố 5 bit bằng 0. nginx ghi `new hpack table size: 0 was:4096`. Hàm đổi kích thước ([ngx_http_v2_table.c dòng 352-360](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L352-L360)) tính `needed = h2c->hpack.size - size;` = 4096, đẩy entry ra trong khi `needed` còn lớn hơn `free`, rồi đặt kích thước 0. Cả hai entry ra khỏi bảng, nên request 3 với `be` nhận `out of bound hpack table index: 0` và GOAWAY với COMPRESSION_ERROR. Module cũng báo lỗi giải mã theo RFC 7541 mục 2.3.3.
- **D2, kích thước 0 ở đầu kết nối**. nginx ghi `new hpack table size: 0 was:0`. Trước entry đầu tiên, kích thước trong nginx là 0, vì cấu trúc kết nối được cấp bằng `ngx_pcalloc` ([ngx_http_v2.c dòng 233](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L233)) và bảng chỉ được dựng ở lần thêm đầu tiên. Literal `:authority` ngay sau đó là lần thêm đầu tiên. Nó chạy nhánh dựng bảng, và nhánh này đặt lại `size` và `free` bằng 4096 ([ngx_http_v2_table.c dòng 200-203](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L200-L203)). Số 0 client vừa đặt bị ghi đè, và entry 57 byte được lưu (`table account: 57 free:4096`). Theo RFC 7541 mục 4.3 và 4.4, entry 57 byte lớn hơn mức tối đa 0 nên bảng phải rỗng, và module giữ bảng rỗng. Request 2 với `be` cho thấy hai bảng đã lệch: module báo lỗi giải mã, còn nginx trả `:authority: www.example.net` và 200. Đây là chỗ nginx 1.30.9 khác RFC.
- **D3, kích thước 0 rồi 4096 trong một khối**. `20 3f e1 1f` là hai lệnh: 0, rồi 31 + 97 + 31 × 128 = 4096. nginx ghi hai dòng `new hpack table size`. Entry `x-trace: on` sau đó ghi `table account: 41 free:4096`, tức hai entry của request 1 đã bị đẩy ra bởi lệnh 0. Request 3 cho 62 → `x-trace: on`, còn 63 nhận `out of bound hpack table index: 1`. Đây đúng là cách xóa bảng rồi khôi phục kích thước mà RFC 7541 mục 4.2 mô tả.
- **D4, ba lệnh 4096, 0, 4096**. Cả module lẫn nginx nhận khối, nginx ghi ba dòng `new hpack table size`. "At most two" của RFC 7541 mục 4.2 tả những gì một encoder theo luật gửi. RFC không coi lệnh thứ ba là lỗi giải mã, và nhánh xử lý của nginx ([ngx_http_v2.c dòng 1458-1464](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1458-L1464)) không đếm số lệnh. Theo mã nguồn, bộ giải mã của QUICHE thì từ chối lệnh thứ ba: lệnh thứ hai tắt cờ cho phép cập nhật ([hpack_decoder_state.cc dòng 178-179](https://quiche.googlesource.com/quiche/+/ac027f3065b8dcdf268386040785a5dc759f79a9/quiche/http2/hpack/decoder/hpack_decoder_state.cc#178)), và lệnh kế tiếp nhận lỗi ([dòng 156-159](https://quiche.googlesource.com/quiche/+/ac027f3065b8dcdf268386040785a5dc759f79a9/quiche/http2/hpack/decoder/hpack_decoder_state.cc#156)). Lab không gửi khối này tới QUICHE.
- **D5, kích thước 4097**. `3f e2 1f` = 31 + 98 + 31 × 128 = 4097, lớn hơn 4096. nginx ghi `client sent invalid table size update: 4097` ([ngx_http_v2_table.c dòng 341-346](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L341-L346)) và gửi GOAWAY với COMPRESSION_ERROR ([ngx_http_v2.c dòng 1458-1461](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1458-L1461)), đúng quy tắc 3. Không có dòng `new hpack table size`, vì phép kiểm chạy trước dòng debug đó.
- **D6, lệnh sau một field**. `20` nằm ở offset 20, sau bốn field. Module dừng ở offset 20 theo quy tắc 1. nginx nhận khối và trả 200. Nó thêm `:authority`, rồi đổi kích thước về 0 ngay giữa khối (`new hpack table size: 0 was:4096`), rồi giải mã tiếp `user-agent`. Request 2 với `be` nhận `out of bound hpack table index: 0`, nên lệnh giữa khối đã có hiệu lực.

nginx nhận lệnh đặt sai chỗ ở D6 nhưng không vi phạm luật nào của decoder. Quy tắc 1 là luật của encoder ("MUST occur"), và RFC 7541 không có câu nào bắt decoder coi lệnh đặt sai chỗ là lỗi giải mã. RFC 9113 mục 4.3.1 chỉ đòi COMPRESSION_ERROR trong một trường hợp. Đó là khi decoder đã giảm SETTINGS_HEADER_TABLE_SIZE xuống dưới kích thước hiện tại của bảng động, bên kia đã xác nhận, và khối field kế tiếp "does not start with a conformant Dynamic Table Size Update instruction". Khi làm server, nginx không gửi tham số này, nên trường hợp đó không xảy ra trên kết nối với client. Bộ phân tích của nginx đặt cờ cập nhật cho mọi byte đầu từ `0x20` tới `0x3f` ([ngx_http_v2.c dòng 1414-1417](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1414-L1417)) mà không xét vị trí trong khối. nghttp2 1.43.0, thư viện HPACK của curl, thì từ chối: `"inflatehd: header table size change must appear at the head of header block\n"` ([nghttp2_hd.c dòng 1895-1903](https://github.com/nghttp2/nghttp2/blob/v1.43.0/lib/nghttp2_hd.c#L1895-L1903)). QUICHE, thư viện HTTP/2 chứa encoder HPACK của Chrome (mục 7.3), cũng có bộ giải mã báo lỗi khi lệnh đứng sau một field ([hpack_decoder_state.cc dòng 156-161](https://quiche.googlesource.com/quiche/+/ac027f3065b8dcdf268386040785a5dc759f79a9/quiche/http2/hpack/decoder/hpack_decoder_state.cc#156)). Module của note theo cách đọc chặt này. Nó không làm phép kiểm của RFC 9113 mục 4.3.1, vì phép kiểm đó cần trạng thái SETTINGS của kết nối HTTP/2, còn module chỉ đọc khối field. Trong các lab, chỉ nginx làm proxy giảm tham số này. Nó gửi HEADER_TABLE_SIZE 0 trong SETTINGS đầu tiên tới upstream ([ngx_http_proxy_v2_module.c dòng 203-206](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_proxy_v2_module.c#L203-L206)), như dòng `c2s SETTINGS` ở Output của mục 7.2 cho thấy. Lúc đó bảng động của chiều response còn rỗng, nên trường hợp trên cũng không xảy ra.

## 7. Các cách biểu diễn

### 7.1. Bốn cách biểu diễn field tới nginx

Chương trình dưới đây gửi ba khối trên một kết nối. Khối 1 dùng mỗi cách biểu diễn field ít nhất một lần. Lệnh cập nhật kích thước đã được đo ở mục 6.4. Khối 2 trỏ vào hai entry mà khối 1 thêm. Khối 3 trỏ vào index 64 trong khi bảng động chỉ có hai entry.

<details>
<summary>Code (dec_rep.py)</summary>

```python
# dec_rep.py - part A: the four field representations on one connection to
# nginx. Request 1 uses each of them at least once, request 2 refers to the
# two entries that request 1 added (indexes 62 and 63), request 3 refers to
# index 64. After each request: nginx's HPACK debug lines next to the
# module's table.
#   (in the lab) ip netns exec laptop python3 dec_rep.py
import re
import dec_common as dc
import hpack_codec as hc

enc = hc.encoder()
req1 = enc.encode(dc.GET + [(':authority', dc.HOST, 'incremental'),
                            ('x-request-id', '7f3a', 'incremental'),
                            ('user-agent', 'h2raw', 'without'),
                            ('x-trace', 'on', 'without'),
                            ('authorization', 'Bearer t0k3n', 'never')], huff=False)
req2 = enc.encode(dc.GET + [(':authority', dc.HOST), ('x-request-id', '7f3a')])
req3 = req2[:3] + hc.put_int(64, 7, 0x80)

for name, value in ((':authority', dc.HOST), ('x-request-id', '7f3a')):
    print('entry size %s: %d + %d + 32 = %d' % (name, len(name), len(value),
                                               hc.entry_size(name, value)))


def used():                                   # nginx's table size after the step, from its log
    acc = [re.search(r'account: (\d+) free:(\d+)', x) for x in c.lines]
    acc = [(int(m[1]), int(m[2])) for m in acc if m]
    if acc:
        size, free = acc[-1]
        print('nginx: free after = %d - %d = %d, table size = 4096 - %d = %d'
              % (free, size, free - size, free - size, 4096 - free + size))


c = dc.conn()
c.step('request 1: every representation', req1, table=True)
used()
c.step('request 2: dynamic indexes 63 and 62', req2, table=True)
c.step('request 3: index 64', req3, table=True,
       note='c0 = indexed header field 64; the encoder refers only to entries it has')
c.close()
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash dec_lab.sh dec_rep.py
# -> entry size :authority: 10 + 15 + 32 = 57
# -> entry size x-request-id: 12 + 4 + 32 = 48
# -> == request 1: every representation
# -> 0000  82 86 84 41 0f 77 77 77 2e 65 78 61 6d 70 6c 65  ...A.www.example
# -> 0010  2e 6e 65 74 40 0c 78 2d 72 65 71 75 65 73 74 2d  .net@.x-request-
# -> 0020  69 64 04 37 66 33 61 0f 2b 05 68 32 72 61 77 00  id.7f3a.+.h2raw.
# -> 0030  07 78 2d 74 72 61 63 65 02 6f 6e 1f 08 0c 42 65  .x-trace.on...Be
# -> 0040  61 72 65 72 20 74 30 6b 33 6e                    arer t0k3n
# ->   check: index = from 1 up to 61 + entries; name = name index 0 or as index; lengths = strings end inside the block; add = entry added
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 incremental      1  -0  :authority: www.example.net             name, lengths; add
# ->    20  19 incremental      -  00  x-request-id: 7f3a                      name, lengths; add
# ->    39   8 without         58  -0  user-agent: h2raw                       name, lengths
# ->    47  12 without          -  00  x-trace: on                             name, lengths
# ->    59  15 never           23  -0  authorization: Bearer t0k3n             name, lengths
# -> module: valid
# -> -> HEADERS[1] 74 END_STREAM|END_HEADERS
# -> <- SETTINGS[0] 18 MAX_CONCURRENT_STREAMS=128 INITIAL_WINDOW_SIZE=65536 MAX_FRAME_SIZE=16777215
# -> <- WINDOW_UPDATE[0] 4 increment 2147418112
# -> <- SETTINGS[0] 0 ACK
# -> <- HEADERS[1] 57 END_HEADERS :status=200
# -> <- DATA[1] 6 END_STREAM
# -> log: [debug] http2 get indexed header: 2
# -> log: [debug] http2 header: ":method: GET"
# -> log: [debug] http2 get indexed header: 6
# -> log: [debug] http2 header: ":scheme: http"
# -> log: [debug] http2 get indexed header: 4
# -> log: [debug] http2 header: ":path: /"
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 table add: ":authority: www.example.net"
# -> log: [debug] http2 table account: 57 free:4096
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 raw string, len:12
# -> log: [debug] http2 raw string, len:4
# -> log: [debug] http2 table add: "x-request-id: 7f3a"
# -> log: [debug] http2 table account: 48 free:4039
# -> log: [debug] http2 header: "x-request-id: 7f3a"
# -> log: [debug] http2 get indexed name: 58
# -> log: [debug] http2 raw string, len:5
# -> log: [debug] http2 header: "user-agent: h2raw"
# -> log: [debug] http2 raw string, len:7
# -> log: [debug] http2 raw string, len:2
# -> log: [debug] http2 header: "x-trace: on"
# -> log: [debug] http2 get indexed name: 23
# -> log: [debug] http2 raw string, len:12
# -> log: [debug] http2 header: "authorization: Bearer t0k3n"
# -> module table (entries 0 before, 2 after):
# ->   [  1] (s =  48) x-request-id: 7f3a
# ->   [  2] (s =  57) :authority: www.example.net
# ->         Table size: 105
# -> nginx: free after = 4039 - 48 = 3991, table size = 4096 - 3991 = 105
# -> == request 2: dynamic indexes 63 and 62
# -> 0000  82 86 84 bf be                                   .....
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3   1 indexed         63  --  :authority: www.example.net             index
# ->     4   1 indexed         62  --  x-request-id: 7f3a                      index
# -> module: valid
# -> -> HEADERS[3] 5 END_STREAM|END_HEADERS
# -> <- HEADERS[3] 57 END_HEADERS :status=200
# -> <- DATA[3] 6 END_STREAM
# -> log: [debug] http2 get indexed header: 2
# -> log: [debug] http2 header: ":method: GET"
# -> log: [debug] http2 get indexed header: 6
# -> log: [debug] http2 header: ":scheme: http"
# -> log: [debug] http2 get indexed header: 4
# -> log: [debug] http2 header: ":path: /"
# -> log: [debug] http2 get indexed header: 63
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed header: 62
# -> log: [debug] http2 header: "x-request-id: 7f3a"
# -> module table (entries 2 before, 2 after):
# ->   [  1] (s =  48) x-request-id: 7f3a
# ->   [  2] (s =  57) :authority: www.example.net
# ->         Table size: 105
# -> == request 3: index 64
# -> 0000  82 86 84 c0                                      ....
# ->   hand-made: c0 = indexed header field 64; the encoder refers only to entries it has
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3     decoding error
# -> module: decoding error, RFC 7541 section 2.3.3: index 64: Indices strictly greater than the sum of the lengths of both tables MUST be treated as a decoding error.
# -> -> HEADERS[5] 4 END_STREAM|END_HEADERS
# -> <- GOAWAY[0] 8 last_stream_id 5 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: [debug] http2 get indexed header: 2
# -> log: [debug] http2 header: ":method: GET"
# -> log: [debug] http2 get indexed header: 6
# -> log: [debug] http2 header: ":scheme: http"
# -> log: [debug] http2 get indexed header: 4
# -> log: [debug] http2 header: ":path: /"
# -> log: [debug] http2 get indexed header: 64
# -> log: [info] client sent out of bound hpack table index: 2 while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 5, error 9
# -> module table (entries 2 before, 2 after):
# ->   [  1] (s =  48) x-request-id: 7f3a
# ->   [  2] (s =  57) :authority: www.example.net
# ->         Table size: 105
```

</details>

Khối 1 dài 74 byte và có tám cách biểu diễn:

<div align="center">

| Offset | Byte | Cách biểu diễn | Giải mã |
|---:|:---|:---|:---|
| 0 | `82 86 84` | Ba field biểu diễn bằng index | Index 2, 6, 4 của bảng tĩnh: `:method: GET`, `:scheme: http`, `:path: /` |
| 3 | `41 0f` + 15 byte | Literal có đánh index | `01` với index 1: tên `:authority`. `0f`: H 0, giá trị 15 byte |
| 20 | `40 0c` + 12 byte, `04` + 4 byte | Literal có đánh index, tên mới | `01` với index 0: tên là chuỗi `x-request-id`, giá trị `7f3a` |
| 39 | `0f 2b 05` + 5 byte | Literal không đánh index | Tiền tố 4 bit đầy (15), byte nối tiếp `2b` thêm 43: tên ở index 58, `user-agent`. Giá trị `h2raw` |
| 47 | `00 07` + 7 byte, `02` + 2 byte | Literal không đánh index, tên mới | `x-trace: on` |
| 59 | `1f 08 0c` + 12 byte | Literal không bao giờ đánh index | 15 + 8 = 23: tên `authorization`. Giá trị `Bearer t0k3n` |

</div>

- **Khối 1 ở phía nginx**. Ba field đầu cho dòng `get indexed header`. Ba literal có tên lấy từ bảng tĩnh cho dòng `get indexed name` với index 1, 58 và 23. Mỗi chuỗi đọc được cho một dòng `raw string`. Chỉ hai literal có đánh index có dòng `table add` và `table account`. Hai entry tốn 10 + 15 + 32 = 57 và 12 + 4 + 32 = 48 byte, nên bảng của nginx dùng 4096 - 3991 = 105 byte, bằng `Table size: 105` của module.
- **Literal không đánh index và literal không bao giờ đánh index** cho cùng một dạng log: `user-agent` và `authorization` đều chỉ có `get indexed name`, `raw string` và `header`. Không loại nào đổi bảng động. RFC 7541 mục 6.2.2 và 6.2.3 viết cùng một câu cho cả hai: "without altering the dynamic table".
- **Khối 2** chỉ dài 5 byte. `bf` = 63 trả `:authority: www.example.net` và `be` = 62 trả `x-request-id: 7f3a`. Entry thêm sau cùng có index nhỏ nhất. Không có dòng `table add`, vì field biểu diễn bằng index không đổi bảng.
- **Khối 3**. `c0` = 64, lớn hơn 61 + 2 = 63. Module báo lỗi giải mã theo RFC 7541 mục 2.3.3. nginx ghi `out of bound hpack table index: 2`, tức 64 - 62 (mục 6.3), rồi gửi GOAWAY với COMPRESSION_ERROR. Mã lỗi đó là `#define NGX_HTTP_V2_COMP_ERROR 0x9` ([ngx_http_v2.c dòng 24](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L24)), đúng như RFC 9113 mục 4.3 đòi (mục 3.3).

### 7.2. Literal không bao giờ đánh index

Literal không bao giờ đánh index được mã hóa giống hệt literal không đánh index, chỉ khác mẫu bit. Khác biệt nằm ở phần nghĩa dành cho bên chuyển tiếp ([RFC 7541 mục 6.2.3](https://www.rfc-editor.org/rfc/rfc7541#section-6.2.3)): "When a header field is represented as a literal header field never indexed, it MUST always be encoded with this specific literal representation. In particular, when a peer sends a header field that it received represented as a literal header field never indexed, it MUST use the same representation to forward this header field". Mục tiêu là giữ một giá trị nhạy cảm ngoài mọi bảng động trên đường đi. [RFC 7541 mục 7.1.3](https://www.rfc-editor.org/rfc/rfc7541#section-7.1.3) nêu ví dụ: "An encoder might also choose not to index values for header fields that are considered to be highly valuable or sensitive to recovery, such as the Cookie or Authorization header fields". Mục 10 đo lý do bằng một phép tính offline.

Như mục 3.4 cho thấy, nginx bỏ dấu hiệu này ngay khi giải mã: nhánh của literal không bao giờ đánh index và nhánh của literal không đánh index chỉ khác nhau ở dòng chú thích. Lab dưới đây đo hệ quả khi nginx làm proxy HTTP/2. Một nginx chạy hai server h2c trên web server. Server trước nghe ở cổng 80 và chuyển mọi request lên upstream ở 127.0.0.1:8080 bằng `proxy_pass` với `proxy_http_version 2`. Upstream trả lại giá trị `authorization` mà nó nhận. Laptop gửi một GET có `authorization: Bearer t0k3n` dạng literal không bao giờ đánh index. Lab bắt gói ở cả hai chặng, trên `eth0` và `lo` của web server. Sau đó web server gửi cùng khối thẳng tới upstream để đối chứng.

Script chạy lab dựng mạng, chạy hai server và hai lần gửi. Chương trình thứ hai dựng khối bằng module, ép cách biểu diễn của từng field và không dùng Huffman, để byte dễ đọc. Chương trình thứ ba đọc capture qua sharkd, giải mã khối HEADERS của mỗi kết nối bằng module và so với cách sharkd đọc, rồi đặt hai chặng cạnh nhau. Nó cũng in các dòng HPACK trong debug log của nginx cho từng kết nối.

<details>
<summary>Code (proxy_lab.sh)</summary>

```bash
#!/bin/bash
# One nginx with two h2c servers on the web server: the front on port 80
# proxies every request over HTTP/2 to the upstream on 127.0.0.1:8080. The
# laptop sends one crafted GET to the front; then the same GET goes from the
# web server straight to the upstream (control). Both hops are captured in
# the web server's namespace: eth0 (proxy_client.pcap) and lo (proxy_up.pcap,
# then proxy_ctl.pcap). proxy_read.py decodes the HEADERS of each
# connection from the captures and prints nginx's HPACK debug lines.
#   unshare --user --map-root-user --net --mount bash proxy_lab.sh
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
WEB_LOG=debug web_start <<'EOF2'
server {
    listen 80; http2 on; server_name www.example.net;
    location / { proxy_pass http://127.0.0.1:8080; proxy_http_version 2; }
}
server {
    listen 127.0.0.1:8080; http2 on; server_name upstream;
    location / { return 200 "upstream got authorization: $http_authorization\n"; }
}
EOF2
./capture web:eth0 1500 proxy_client.pcap & cap1=$!
./capture web:lo 1500 proxy_up.pcap & cap2=$!
sleep 0.2
echo '== sent by the laptop to the front (port 80)'
ip netns exec laptop python3 proxy_send.py www.example.net 80
wait $cap1 $cap2
python3 proxy_read.py /run/nginx/error.log proxy_client.pcap proxy_up.pcap
: > /run/nginx/error.log
./capture web:lo 1500 proxy_ctl.pcap & cap=$!
sleep 0.2
echo '== control, sent by the web server to the upstream (127.0.0.1 port 8080)'
ip netns exec web python3 proxy_send.py 127.0.0.1 8080
wait $cap
python3 proxy_read.py /run/nginx/error.log proxy_ctl.pcap
web_stop
cat /run/nginx/access.log
```

</details>

<details>
<summary>Code (proxy_send.py)</summary>

```python
# proxy_send.py - one GET on a new h2c connection (prior knowledge) whose
# field block carries user-agent as a literal with incremental indexing and
# authorization as a literal never indexed (RFC 7541 sections 6.2.1 and
# 6.2.3); prints the block, its representations as hpack_codec.py decodes
# them, and the response.
#   python3 proxy_send.py HOST PORT
import contextlib
import io
import sys
import h2raw
import hpack_codec as hp
import real_lib as rl

FIELDS = [(":method", "GET", "indexed"), (":scheme", "http", "indexed"),
          (":path", "/", "indexed"),
          (":authority", "www.example.net", "without", False),
          ("user-agent", "h2raw", "incremental", False),
          ("authorization", "Bearer t0k3n", "never", False)]

host, port = sys.argv[1], int(sys.argv[2])
block = hp.encoder().encode(FIELDS)
print("field block sent to %s port %d, %d bytes:" % (host, port, len(block)))
for line in rl.hex_lines(block):
    print(line)
print(rl.REC_HEAD)
for r in hp.decoder().decode(block):
    print(rl.rec_line(r, block, full=True))
buf = io.StringIO()
with contextlib.redirect_stdout(buf):
    c = h2raw.connect(host, port)
    c.send(h2raw.PREFACE, h2raw.settings([]), h2raw.headers(1, block))
    got = c.read(until=1)
c.close()
for f in got:
    if f.sid == 1 and f.name == "HEADERS":
        print("<- HEADERS[1] :status %s" % dict(f.fields)[":status"])
    if f.sid == 1 and f.name == "DATA":
        print("<- DATA[1] %r" % f.content)
```

</details>

<details>
<summary>Code (proxy_read.py)</summary>

```python
# proxy_read.py - the request side of every HTTP/2 connection in captures
# of the web server (proxy_lab.sh): the frames the client sent, the field
# block of its HEADERS as a hex dump and as hpack_codec.py decodes it,
# sharkd's representation of each field, and the response status and body.
# With both hops (laptop -> front, front -> upstream) it lines up the fields
# of the two blocks. Then nginx's debug lines for the HEADERS blocks, per
# connection, and the request the front built checked against the capture.
#   python3 proxy_read.py /run/nginx/error.log CAPTURE.pcap...
import base64
import re
import sys
import dec_common as dc
import hpack_codec as hp
import real_lib as rl

NAMES = {0: "DATA", 1: "HEADERS", 4: "SETTINGS", 8: "WINDOW_UPDATE"}
HOPS = {80: "capture: laptop -> front (port 80)",
        8080: "capture: front -> upstream (port 8080)"}


def hops(sk, name):                            # -> [(server port, {"c2s": dirn, "s2c": dirn})]
    out = {}
    kept = sk.frames("tcp.len > 0 && !tcp.analysis.retransmission")
    loaded = len(sk.frames("tcp.len > 0"))
    print("%s: %d frames, %d with TCP payload, %d of them a second copy of a segment" % (
        name, len(sk.frames("")), loaded, loaded - len(kept)))
    for n in kept:
        r = sk.call("frame", frame=n, proto=True, bytes=True)
        raw = base64.b64decode(r["bytes"])
        for p in r["tree"]:
            m = re.match(r"Transmission Control Protocol, Src Port: (\d+),"
                         r" Dst Port: (\d+)", p["l"])
            if m:
                ports = int(m[1]), int(m[2])
                pay = [c for c in p["n"] if c["l"].startswith("TCP payload")][0]
                chunk = raw[pay["h"][0]:sum(pay["h"])]
        server = ports[1] in HOPS
        key = ports if server else ports[::-1]
        c = out.setdefault(key, {"c2s": rl.dirn(), "s2c": rl.dirn()})
        c["c2s" if server else "s2c"].add(n, chunk)
    return [(k[1], c) for k, c in out.items()]


def show(sk, port, conn):
    print("== %s" % HOPS[port])
    frames = rl.h2_frames(conn["c2s"].data)
    print("client sends, capture frame %d: %s" % (conn["c2s"].frame_of(0), ", ".join(
        "%s[%d] %d" % (NAMES[t], sid, len(p)) + " ACK" * (t == 4 and f & 1)
        for o, t, f, sid, p in frames)))
    limit = {"c2s": 4096, "s2c": 4096}
    for d, frame, text, pairs in rl.settings(conn):
        print("  %s SETTINGS, capture frame %d: %s" % (d, frame, text or "no parameters"))
        limit["s2c" if d == "c2s" else "c2s"] = pairs.get(1, 4096)
    off, typ, flags, sid, payload = [f for f in frames if f[1] == 1][0]
    n = conn["c2s"].frame_of(off)
    block = rl.block_of(flags, payload)
    print("HEADERS[%d], capture frame %d, flags 0x%02x, field block %d bytes:" % (
        sid, n, flags, len(block)))
    for line in rl.hex_lines(block):
        print(line)
    recs = hp.decoder(limit["c2s"]).decode(block)
    print(rl.REC_HEAD)
    for r in recs:
        print(rl.rec_line(r, block, full=True))
    theirs = rl.shark_fields(sk, n)[-1]
    same = sum((r["name"], r["value"], r["kind"], r["index"]) == t for r, t in zip(recs, theirs))
    print("sharkd: %s; same name, value, representation and index as the module: %d of %d" % (
        ", ".join("%s %s" % (t[0], t[2]) for t in theirs), same, len(recs)))
    dec = hp.decoder(limit["s2c"])
    for o, t, f, s, p in rl.h2_frames(conn["s2c"].data):
        if t == 1:
            status = [r["value"] for r in dec.decode(rl.block_of(f, p)) if r["name"] == ":status"]
            print("<- HEADERS[%d] :status %s" % (s, status[0]))
        if t == 0:
            print("<- DATA[%d] %r" % (s, p))
    return recs


def compare(client, upstream):
    print("== field by field: laptop -> front, then front -> upstream")
    print("%-14s %-16s %-16s %s" % ("field", "laptop->front", "front->upstream", "value"))
    mine = {r["name"]: r for r in upstream}
    for r in client:
        u = mine.get(r["name"])
        if u is None:
            print("%-14s %-16s %-16s dropped" % (r["name"], r["kind"], "-"))
            continue
        what = "same"
        if u["value"] != r["value"]:
            what = "changed to %s" % u["value"]
        print("%-14s %-16s %-16s %s" % (r["name"], r["kind"], u["kind"], what))
    sent = [r["name"] for r in client]
    for u in upstream:
        if u["name"] not in sent:
            print("%-14s %-16s %-16s added: %s" % (u["name"], "-", u["kind"], u["value"]))
    print("fields: laptop->front %d, front->upstream %d" % (len(client), len(upstream)))
    for r in client:
        if r["kind"] == "never":
            kind = mine[r["name"]]["kind"]
            print("%s: received as never, forwarded as %s; RFC 7541 section 6.2.3"
                  " (forward as never): %s" % (r["name"], kind,
                                               "met" if kind == "never" else "not met"))


def nginx(path, wire):
    who, kept, built = {}, {}, set()
    for line in open(path, encoding="latin-1"):
        m = re.match(r"\S+ \S+ \[debug\] \d+#\d+: \*(\d+) (.*)", line.rstrip("\n"))
        if not m:
            continue
        c, text = int(m[1]), m[2]
        a = re.match(r"accept: ([\d.]+):\d+", text)
        if a:
            who[c] = a[1]
        if c not in who:
            continue
        lines = kept.setdefault(c, [])
        h = re.match(r"http proxy header: ([0-9a-f]+), len: (\d+)", text)
        if h:
            sent = bytes.fromhex(h[1])
            lines.append("http proxy header: %s...(%d hex digits), len: %s" % (
                h[1][:24], len(h[1]), h[2]))
            diff = [i for i in range(len(sent)) if wire[i] != sent[i]]
            lines.append("  against the first %d bytes the front sent in the capture: %d differ%s" % (
                len(sent), len(diff), "".join(" (byte %d: log 0x%02x, capture 0x%02x)" % (
                    i, sent[i], wire[i]) for i in diff)))
            built.add(c)
        elif text.startswith("http proxy header: ") and c not in built:
            lines.append(text)
        elif text.startswith("http2 frame type:1 ") or dc.HPACK.search(text):
            lines.append(text)
    for c in sorted(kept):
        logged = [x for x in kept[c] if not x.startswith("  ")]
        print("nginx connection *%d, accepted from %s: %d lines" % (c, who[c], len(logged)))
        for line in kept[c]:
            print("  " + line)


seen = []
for f in sys.argv[2:]:
    sk = rl.shark(f)
    seen += [(sk,) + h for h in hops(sk, f)]
if len(seen) == 1:
    HOPS[8080] = "capture: web server -> upstream (port 8080), control"
recs, wire = {}, b""
for sk, port, conn in seen:
    recs[port] = show(sk, port, conn)
    if port == 8080:
        wire = conn["c2s"].data
if len(recs) == 2:
    compare(recs[80], recs[8080])
nginx(sys.argv[1], wire)
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash proxy_lab.sh
# -> == sent by the laptop to the front (port 80)
# -> field block sent to www.example.net port 80, 42 bytes:
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 7a 05 68 32 72 61 77 1f 08 0c 42 65  .netz.h2raw...Be
# -> 0020  61 72 65 72 20 74 30 6b 33 6e                    arer t0k3n
# ->  off len  bytes             kind        idx H   field
# ->    0   1  82                indexed       2 --  :method: GET
# ->    1   1  86                indexed       6 --  :scheme: http
# ->    2   1  84                indexed       4 --  :path: /
# ->    3  17  01 0f 77 77 77 .. without       1 -0  :authority: www.example.net
# ->                           01 0f 77 77 77 2e 65 78 61 6d 70 6c 65 2e 6e 65 74
# ->   20   7  7a 05 68 32 72 .. incremental  58 -0  user-agent: h2raw
# ->                           7a 05 68 32 72 61 77
# ->   27  15  1f 08 0c 42 65 .. never        23 -0  authorization: Bearer t0k3n
# ->                           1f 08 0c 42 65 61 72 65 72 20 74 30 6b 33 6e
# -> <- HEADERS[1] :status 200
# -> <- DATA[1] b'upstream got authorization: Bearer t0k3n\n'
# -> <- DATA[1] b''
# -> proxy_client.pcap: 16 frames, 5 with TCP payload, 0 of them a second copy of a segment
# -> proxy_up.pcap: 26 frames, 8 with TCP payload, 4 of them a second copy of a segment
# -> == capture: laptop -> front (port 80)
# -> client sends, capture frame 4: SETTINGS[0] 0, HEADERS[1] 42
# ->   c2s SETTINGS, capture frame 4: no parameters
# ->   s2c SETTINGS, capture frame 6: MAX_CONCURRENT_STREAMS=128, INITIAL_WINDOW_SIZE=65536, MAX_FRAME_SIZE=16777215
# -> HEADERS[1], capture frame 4, flags 0x05, field block 42 bytes:
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 7a 05 68 32 72 61 77 1f 08 0c 42 65  .netz.h2raw...Be
# -> 0020  61 72 65 72 20 74 30 6b 33 6e                    arer t0k3n
# ->  off len  bytes             kind        idx H   field
# ->    0   1  82                indexed       2 --  :method: GET
# ->    1   1  86                indexed       6 --  :scheme: http
# ->    2   1  84                indexed       4 --  :path: /
# ->    3  17  01 0f 77 77 77 .. without       1 -0  :authority: www.example.net
# ->                           01 0f 77 77 77 2e 65 78 61 6d 70 6c 65 2e 6e 65 74
# ->   20   7  7a 05 68 32 72 .. incremental  58 -0  user-agent: h2raw
# ->                           7a 05 68 32 72 61 77
# ->   27  15  1f 08 0c 42 65 .. never        23 -0  authorization: Bearer t0k3n
# ->                           1f 08 0c 42 65 61 72 65 72 20 74 30 6b 33 6e
# -> sharkd: :method indexed, :scheme indexed, :path indexed, :authority without, user-agent incremental, authorization never; same name, value, representation and index as the module: 6 of 6
# -> <- HEADERS[1] :status 200
# -> <- DATA[1] b'upstream got authorization: Bearer t0k3n\n'
# -> <- DATA[1] b''
# -> == capture: front -> upstream (port 8080)
# -> client sends, capture frame 7: SETTINGS[0] 18, WINDOW_UPDATE[0] 4, HEADERS[1] 50, SETTINGS[0] 0 ACK
# ->   c2s SETTINGS, capture frame 7: HEADER_TABLE_SIZE=0, ENABLE_PUSH=0, INITIAL_WINDOW_SIZE=2147483647
# ->   s2c SETTINGS, capture frame 11: MAX_CONCURRENT_STREAMS=128, INITIAL_WINDOW_SIZE=65536, MAX_FRAME_SIZE=16777215
# -> HEADERS[1], capture frame 7, flags 0x05, field block 50 bytes:
# -> 0000  82 86 84 41 8a 08 9d 5c 0b 81 70 dc 78 0f 03 00  ...A...\..p.x...
# -> 0010  87 b5 05 b1 61 cc 5a 93 84 9c 56 0f c7 00 89 1d  ....a.Z...V.....
# -> 0020  a9 9c f6 1b d8 d2 63 d5 89 ba 51 d8 5b 14 48 3a  ......c...Q.[.H:
# -> 0030  b3 57                                            .W
# ->  off len  bytes             kind        idx H   field
# ->    0   1  82                indexed       2 --  :method: GET
# ->    1   1  86                indexed       6 --  :scheme: http
# ->    2   1  84                indexed       4 --  :path: /
# ->    3  12  41 8a 08 9d 5c .. incremental   1 -1  :authority: 127.0.0.1:8080
# ->                           41 8a 08 9d 5c 0b 81 70 dc 78 0f 03
# ->   15  14  00 87 b5 05 b1 .. without       - 11  user-agent: h2raw
# ->                           00 87 b5 05 b1 61 cc 5a 93 84 9c 56 0f c7
# ->   29  21  00 89 1d a9 9c .. without       - 11  authorization: Bearer t0k3n
# ->                           00 89 1d a9 9c f6 1b d8 d2 63 d5 89 ba 51 d8 5b 14 48 3a b3 57
# -> sharkd: :method indexed, :scheme indexed, :path indexed, :authority incremental, user-agent without, authorization without; same name, value, representation and index as the module: 6 of 6
# -> <- HEADERS[1] :status 200
# -> <- DATA[1] b'upstream got authorization: Bearer t0k3n\n'
# -> == field by field: laptop -> front, then front -> upstream
# -> field          laptop->front    front->upstream  value
# -> :method        indexed          indexed          same
# -> :scheme        indexed          indexed          same
# -> :path          indexed          indexed          same
# -> :authority     without          incremental      changed to 127.0.0.1:8080
# -> user-agent     incremental      without          same
# -> authorization  never            without          same
# -> fields: laptop->front 6, front->upstream 6
# -> authorization: received as never, forwarded as without; RFC 7541 section 6.2.3 (forward as never): not met
# -> nginx connection *1, accepted from 203.0.113.2: 25 lines
# ->   http2 frame type:1 f:5 l:42 sid:1
# ->   http2 get indexed header: 2
# ->   http2 header: ":method: GET"
# ->   http2 get indexed header: 6
# ->   http2 header: ":scheme: http"
# ->   http2 get indexed header: 4
# ->   http2 header: ":path: /"
# ->   http2 get indexed name: 1
# ->   http2 raw string, len:15
# ->   http2 header: ":authority: www.example.net"
# ->   http2 get indexed name: 58
# ->   http2 raw string, len:5
# ->   http2 table add: "user-agent: h2raw"
# ->   http2 table account: 47 free:4096
# ->   http2 header: "user-agent: h2raw"
# ->   http2 get indexed name: 23
# ->   http2 raw string, len:12
# ->   http2 header: "authorization: Bearer t0k3n"
# ->   http proxy header: ":method: GET"
# ->   http proxy header: ":scheme: http"
# ->   http proxy header: ":path: /"
# ->   http proxy header: ":authority: 127.0.0.1:8080"
# ->   http proxy header: "user-agent: h2raw"
# ->   http proxy header: "authorization: Bearer t0k3n"
# ->   http proxy header: 505249202a20485454502f32...(246 hex digits), len: 123
# ->     against the first 123 bytes the front sent in the capture: 1 differ (byte 68: log 0x04, capture 0x05)
# -> nginx connection *3, accepted from 127.0.0.1: 19 lines
# ->   http2 frame type:1 f:5 l:50 sid:1
# ->   http2 get indexed header: 2
# ->   http2 header: ":method: GET"
# ->   http2 get indexed header: 6
# ->   http2 header: ":scheme: http"
# ->   http2 get indexed header: 4
# ->   http2 header: ":path: /"
# ->   http2 get indexed name: 1
# ->   http2 encoded string, len:10
# ->   http2 table add: ":authority: 127.0.0.1:8080"
# ->   http2 table account: 56 free:4096
# ->   http2 header: ":authority: 127.0.0.1"
# ->   http2 encoded string, len:7
# ->   http2 encoded string, len:4
# ->   http2 header: "user-agent: h2raw"
# ->   http2 encoded string, len:9
# ->   http2 encoded string, len:9
# ->   http2 header: "authorization: Bearer t0k3n"
# ->   http2 table size update: 0
# -> == control, sent by the web server to the upstream (127.0.0.1 port 8080)
# -> field block sent to 127.0.0.1 port 8080, 42 bytes:
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 7a 05 68 32 72 61 77 1f 08 0c 42 65  .netz.h2raw...Be
# -> 0020  61 72 65 72 20 74 30 6b 33 6e                    arer t0k3n
# ->  off len  bytes             kind        idx H   field
# ->    0   1  82                indexed       2 --  :method: GET
# ->    1   1  86                indexed       6 --  :scheme: http
# ->    2   1  84                indexed       4 --  :path: /
# ->    3  17  01 0f 77 77 77 .. without       1 -0  :authority: www.example.net
# ->                           01 0f 77 77 77 2e 65 78 61 6d 70 6c 65 2e 6e 65 74
# ->   20   7  7a 05 68 32 72 .. incremental  58 -0  user-agent: h2raw
# ->                           7a 05 68 32 72 61 77
# ->   27  15  1f 08 0c 42 65 .. never        23 -0  authorization: Bearer t0k3n
# ->                           1f 08 0c 42 65 61 72 65 72 20 74 30 6b 33 6e
# -> <- HEADERS[1] :status 200
# -> <- DATA[1] b'upstream got authorization: Bearer t0k3n\n'
# -> proxy_ctl.pcap: 24 frames, 6 with TCP payload, 3 of them a second copy of a segment
# -> == capture: web server -> upstream (port 8080), control
# -> client sends, capture frame 7: SETTINGS[0] 0, HEADERS[1] 42
# ->   c2s SETTINGS, capture frame 7: no parameters
# ->   s2c SETTINGS, capture frame 11: MAX_CONCURRENT_STREAMS=128, INITIAL_WINDOW_SIZE=65536, MAX_FRAME_SIZE=16777215
# -> HEADERS[1], capture frame 7, flags 0x05, field block 42 bytes:
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 7a 05 68 32 72 61 77 1f 08 0c 42 65  .netz.h2raw...Be
# -> 0020  61 72 65 72 20 74 30 6b 33 6e                    arer t0k3n
# ->  off len  bytes             kind        idx H   field
# ->    0   1  82                indexed       2 --  :method: GET
# ->    1   1  86                indexed       6 --  :scheme: http
# ->    2   1  84                indexed       4 --  :path: /
# ->    3  17  01 0f 77 77 77 .. without       1 -0  :authority: www.example.net
# ->                           01 0f 77 77 77 2e 65 78 61 6d 70 6c 65 2e 6e 65 74
# ->   20   7  7a 05 68 32 72 .. incremental  58 -0  user-agent: h2raw
# ->                           7a 05 68 32 72 61 77
# ->   27  15  1f 08 0c 42 65 .. never        23 -0  authorization: Bearer t0k3n
# ->                           1f 08 0c 42 65 61 72 65 72 20 74 30 6b 33 6e
# -> sharkd: :method indexed, :scheme indexed, :path indexed, :authority without, user-agent incremental, authorization never; same name, value, representation and index as the module: 6 of 6
# -> <- HEADERS[1] :status 200
# -> <- DATA[1] b'upstream got authorization: Bearer t0k3n\n'
# -> nginx connection *4, accepted from 127.0.0.1: 18 lines
# ->   http2 frame type:1 f:5 l:42 sid:1
# ->   http2 get indexed header: 2
# ->   http2 header: ":method: GET"
# ->   http2 get indexed header: 6
# ->   http2 header: ":scheme: http"
# ->   http2 get indexed header: 4
# ->   http2 header: ":path: /"
# ->   http2 get indexed name: 1
# ->   http2 raw string, len:15
# ->   http2 header: ":authority: www.example.net"
# ->   http2 get indexed name: 58
# ->   http2 raw string, len:5
# ->   http2 table add: "user-agent: h2raw"
# ->   http2 table account: 47 free:4096
# ->   http2 header: "user-agent: h2raw"
# ->   http2 get indexed name: 23
# ->   http2 raw string, len:12
# ->   http2 header: "authorization: Bearer t0k3n"
# -> GET / 200 host="127.0.0.1:8080" name=127.0.0.1 server=upstream ua="h2raw"
# -> GET / 200 host="www.example.net" name=www.example.net server=www.example.net ua="h2raw"
# -> GET / 200 host="www.example.net" name=www.example.net server=upstream ua="h2raw"
```

</details>

- **Chặng laptop tới server trước**, gói 4 của capture trên `eth0`. Khối 42 byte giống hệt khối mà laptop in trước khi gửi. `authorization` ở offset 27 là `1f 08 0c` + 12 byte: mẫu bit `0001`, tên ở index 23, giá trị 12 byte nguyên văn. sharkd đọc cả 6 field giống module.
- **Chặng server trước tới upstream**, gói 7 của capture trên `lo`. Khối dài 50 byte. `authorization` thành `00 89` + 9 byte + `89` + 9 byte: literal không đánh index với tên mới, tên và giá trị đều nén Huffman, 21 byte thay cho 15. `user-agent` tới bằng literal có đánh index nhưng cũng đi tiếp bằng `00`. `:authority` được viết lại thành `127.0.0.1:8080`, bằng literal có đánh index `41`. Dòng `authorization: received as never, forwarded as without` tóm tắt kết quả.
- **Nguồn của byte `00`**. Vòng lặp chép field của client sang upstream ghi hằng số `0` làm byte đầu cho mọi field thường, bất kể field tới bằng cách nào ([ngx_http_proxy_v2_module.c dòng 829-857](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_proxy_v2_module.c#L829-L857)). Mỗi field trong danh sách request của nginx chỉ giữ hash, tên, giá trị, tên chữ thường và con trỏ tới field cùng tên kế tiếp ([ngx_hash.h dòng 94-100](https://github.com/nginx/nginx/blob/release-1.30.9/src/core/ngx_hash.h#L94-L100)), nên không còn cách biểu diễn nào để chép lại.
- **Debug log của server trước**, kết nối `*1`. `:authority`, gửi bằng literal không đánh index, và `authorization`, gửi bằng literal không bao giờ đánh index, cho cùng ba loại dòng: `get indexed name`, `raw string` và `header`. Log vì vậy không cho biết field tới bằng cách nào, và byte trên dây là bằng chứng duy nhất.
- **Dòng `http proxy header:` dạng hex** là request mà proxy dựng, 123 byte, gồm cả preface. Nó trùng byte trên dây trừ byte 68, byte cờ của frame HEADERS. Dòng log được ghi trước khi proxy bật END_STREAM cho request không có body ([ngx_http_proxy_v2_module.c dòng 921-941](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_proxy_v2_module.c#L921-L941)).
- **Đối chứng**, gói 7 của capture thứ ba. Cùng 42 byte gửi thẳng tới upstream qua `lo` được module và sharkd đọc là `never`. `without` ở chặng proxy vì vậy là byte mà server trước gửi, không phải sai sót của cách đo.
- **Capture trên `lo`** chứa mỗi segment có payload hai lần, như dòng `8 with TCP payload, 4 of them a second copy` cho thấy. Trên `lo`, mỗi gói đi qua thiết bị hai lần. Lúc gửi, kernel chép gói cho mọi socket bắt gói với `pkt_type = PACKET_OUTGOING` ([dev.c dòng 3542-3543](https://github.com/torvalds/linux/blob/v6.8/net/core/dev.c#L3542-L3543), [dòng 2301](https://github.com/torvalds/linux/blob/v6.8/net/core/dev.c#L2301)). Rồi `loopback_xmit()` đưa chính gói đó vào đường nhận ([loopback.c dòng 86-89](https://github.com/torvalds/linux/blob/v6.8/drivers/net/loopback.c#L86-L89)), và đường nhận chép nó cho các socket đó lần nữa ([dev.c dòng 5376-5386](https://github.com/torvalds/linux/blob/v6.8/net/core/dev.c#L5376-L5386)). Chương trình bắt gói của lab ghi mọi bản nó nhận, còn chương trình đọc giữ bản mà sharkd không đánh dấu là retransmission. Trên `eth0`, mỗi gói chỉ đi qua thiết bị một lần, theo chiều đi hay chiều đến, nên capture không có bản thứ hai.

Server trước vì vậy vi phạm câu MUST của RFC 7541 mục 6.2.3 ở đoạn đầu, và câu thứ hai của [RFC 7541 mục 7.1.3](https://www.rfc-editor.org/rfc/rfc7541#section-7.1.3): "If HPACK is used for re-encoding, the never-indexed literal representation MUST be used". Câu đầu của mục RFC đó thì được giữ: "An intermediary MUST NOT re-encode a value that uses the never-indexed literal representation with another representation that would index it". Literal không đánh index không thêm field vào bảng của upstream, và log của upstream, kết nối `*3`, không có dòng `table add` cho `authorization`. Thứ mất đi là dấu hiệu cho hop sau rằng giá trị cố ý đi ngoài bảng.

### 7.3. Lựa chọn của từng encoder

RFC 7541 để encoder tự chọn (mục 3.2). Ba encoder trong lab chọn khác nhau, theo mã nguồn, theo các khối thật ở mục 8 và theo lab cuối mục này:

<div align="center">

| Encoder | Field có nguyên cặp trong một bảng | Thêm vào bảng động | Không thêm | Literal không bao giờ đánh index | Nguồn |
|:---|:---|:---|:---|:---|:---|
| nghttp2 1.43.0, của curl | Field biểu diễn bằng index | Mọi field còn lại | `:path`, `age`, `content-length`, `etag`, `if-modified-since`, `if-none-match`, `location`, `set-cookie`, và entry lớn hơn 3/4 bảng | `authorization`, `cookie` có giá trị ngắn hơn 20 byte, field có cờ `NGHTTP2_NV_FLAG_NO_INDEX` | [nghttp2_hd.c dòng 1321-1334](https://github.com/nghttp2/nghttp2/blob/v1.43.0/lib/nghttp2_hd.c#L1321-L1334), [dòng 1358-1367](https://github.com/nghttp2/nghttp2/blob/v1.43.0/lib/nghttp2_hd.c#L1358-L1367) |
| QUICHE, của Chrome 159 | Field biểu diễn bằng index | Mọi field thường và `:authority` | Các pseudo-header khác `:authority` | Không bao giờ dùng | [hpack_encoder.cc dòng 72-83](https://quiche.googlesource.com/quiche/+/ac027f3065b8dcdf268386040785a5dc759f79a9/quiche/http2/hpack/hpack_encoder.cc#72), [dòng 140-157](https://quiche.googlesource.com/quiche/+/ac027f3065b8dcdf268386040785a5dc759f79a9/quiche/http2/hpack/hpack_encoder.cc#140) |
| nginx 1.30.9, của response | Chỉ `:status` 200, 204, 206, 304, 400, 404, 500 | `:status` khác, `server`, `date`, `content-type`, `content-length`, `last-modified`, `location`, `vary` | Mọi field khác, với tên mới | Không bao giờ dùng | [ngx_http_v2_filter_module.c dòng 166-216](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_filter_module.c#L166-L216), [dòng 421-607](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_filter_module.c#L421-L607) |

</div>

Ba khác biệt đáng chú ý:

- **Cookie**. curl gửi `cookie: id=42` bằng literal không bao giờ đánh index ở cả ba request, 7 byte mỗi lần (mục 8.1). Chrome cắt cookie thành từng mẩu và thêm mỗi mẩu vào bảng động, nên ở request thứ ba mỗi mẩu chỉ còn một byte (mục 8.3). Trong QUICHE, mẫu bit `0001` của literal không bao giờ đánh index chỉ còn trong một dòng chú thích: `// const HpackPrefix kLiteralNeverIndexOpcode = {0b0001, 4};` ([hpack_constants.h dòng 64-66](https://quiche.googlesource.com/quiche/+/ac027f3065b8dcdf268386040785a5dc759f79a9/quiche/http2/hpack/hpack_constants.h#64)).
- **`:path`**. Cả curl lẫn Chrome gửi `:path` khác `/` bằng literal không đánh index trên tên ở index 4, nên đường dẫn không chiếm chỗ trong bảng động. `:path: /` có nguyên cặp ở index 4 của bảng tĩnh, nên chỉ tốn `84`.
- **nginx thêm entry mà không bao giờ dùng**. Encoder response của nginx không giữ bảng nào và không tìm kiếm gì. Mọi lời gọi `ngx_http_v2_indexed()` của nó truyền một hằng số của bảng tĩnh. Năm literal có đánh index trong mỗi response 200 vì vậy chỉ làm đầy bảng động của client, và mục 8.2 đo hệ quả đó.

Lab dưới đây đo hai ngưỡng của nghttp2 trên curl thật. Mỗi lệnh curl gửi hai GET trên một kết nối h2c, nên request 2 cho thấy request 1 đã thêm gì vào bảng động. Bốn kết nối, mỗi kết nối đổi đúng một đầu vào: cookie có giá trị 19 hay 20 byte, hay field `x-big` có entry lớn hơn 3/4 bảng một byte hay bằng đúng 3/4 bảng. Field `x-small: a` đi theo trên mọi kết nối. Script chạy lab tự tính ngưỡng và độ dài của `x-big`. Chương trình thứ hai giải mã mọi khối request bằng module, mỗi kết nối một decoder, rồi so cách biểu diễn trên dây với hai quy tắc của nghttp2.

<details>
<summary>Code (curl_idx.sh)</summary>

```bash
#!/bin/bash
# Which representation curl's HPACK encoder (nghttp2) gives a request field:
# four h2c connections (curl, prior knowledge, port 80), two GETs each, so
# request 2 shows what request 1 put into the dynamic table. Cases: a
# cookie of 19 bytes, a cookie of 20 bytes, an x-big field whose entry is
# one byte larger than 3/4 of the deflate table, and one exactly at 3/4;
# x-small: a rides along on every connection. Captured at the laptop into
# curl_idx.pcap; curl_idx.py decodes every request block.
#   unshare --user --map-root-user --net --mount bash curl_idx.sh
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
printf 'hi\n' > /run/www/hi.txt
web_start <<'EOF2'
server { listen 80; http2 on; server_name www.example.net; root /run/www; }
EOF2
table=$((1 << 12))
room=$((table * 3 / 4))
above=$((room + 1 - 32 - 5))
at=$((room - 32 - 5))
echo "deflate table $table, threshold $table * 3 / 4 = $room"
echo "x-big value $above bytes: entry 5 + $above + 32 = $((5 + above + 32))"
echo "x-big value $at bytes: entry 5 + $at + 32 = $((5 + at + 32))"
url=http://www.example.net/hi.txt
get() {
    ip netns exec laptop curl -s --http2-prior-knowledge -H 'x-small: a' \
        "$@" -o /dev/null $url -o /dev/null $url
}
./capture laptop:eth0 2000 curl_idx.pcap & cap=$!
sleep 0.2
get -b 'id=1234567890123456'
get -b 'id=12345678901234567'
get -H "x-big: $(head -c $above /dev/zero | tr '\0' x)"
get -H "x-big: $(head -c $at /dev/zero | tr '\0' x)"
wait $cap
web_stop
awk '{print $1, $2, $3}' /run/nginx/access.log | uniq -c
python3 curl_idx.py curl_idx.pcap $room
```

</details>

<details>
<summary>Code (curl_idx.py)</summary>

```python
# The request blocks of the four connections of curl_idx.sh, decoded by
# hpack_codec.py with one decoder per connection (nginx's side, table
# limit 4096). Per request: every field with its offset, length, first
# bytes, representation, index, entry size (all bytes of a case field
# longer than 6 bytes, up to 17, else the first 9); then the dynamic
# table after it. Last, nghttp2's two indexing rules applied to every
# field, compared with the representation on the wire. Argument 2: the 3/4
# threshold.
#   python3 curl_idx.py curl_idx.pcap 3072
import sys
import hpack_codec as hp
import real_lib as rl

room = int(sys.argv[2])
never_names = ("authorization",)
without_names = (":path", "age", "content-length", "etag",
                 "if-modified-since", "if-none-match", "location",
                 "set-cookie")
cases = ["cookie of 19 bytes", "cookie of 20 bytes",
         "x-big above the threshold", "x-big at the threshold"]


def cut(v):
    if len(v) > 24:
        return "%s... (%d bytes)" % (v[:12], len(v))
    return v


def rule(name, value):
    if name in never_names or (name == "cookie" and len(value) < 20):
        return "never"
    if name in without_names or hp.entry_size(name, value) > room:
        return "without"
    return "incremental"


sk = rl.shark(sys.argv[1])
cs = list(rl.conns(sk).values())
print("connections: %d" % len(cs))
total = agree = 0
for case, conn in zip(cases, cs):
    print("== %s" % case)
    for d, n, text, pairs in rl.settings(conn):
        if d == "s2c":
            print("nginx SETTINGS: %s; HEADER_TABLE_SIZE sent: %s" % (
                text, "yes" if 1 in pairs else "no"))
    done, snaps = rl.decode_all(conn, {"c2s": 4096, "s2c": 4096})
    mirror = hp.table(4096)
    k = 0
    for d, n, sid, block, recs in done:
        if d != "c2s":
            continue
        k += 1
        print("request %d, stream %d, field block %d bytes" % (
            k, sid, len(block)))
        print(" off len  bytes             kind        idx  size  field")
        for r in recs:
            b = block[r["off"]:r["off"] + r["len"]]
            hx = b.hex(" ")
            if len(b) > 6:
                hx = b[:5].hex(" ") + " .."
            idx = "-" if r["index"] is None else str(r["index"])
            print("%4d %3d  %-17s %-11s %3s  %4d  %s: %s" % (
                r["off"], r["len"], hx, r["kind"], idx,
                hp.entry_size(r["name"], r["value"]), r["name"],
                cut(r["value"])))
            if r["name"] in ("cookie", "x-small", "x-big") and len(b) > 6:
                tail = ""
                if len(b) > 17:
                    b, tail = b[:9], " .. (%d bytes)" % len(b)
                print("%25s %s%s" % ("", b.hex(" "), tail))
            want = rule(r["name"], r["value"])
            if want != "never" and mirror.find(r["name"], r["value"])[0]:
                want = "indexed"
            if want == "incremental":
                mirror.add(r["name"], r["value"])
            total += 1
            if want == r["kind"]:
                agree += 1
            else:
                print("     rule gives %s" % want)
        t = snaps[k - 1]
        if k > 1 and t == snaps[k - 2]:
            print("table after it: unchanged")
            continue
        print("table after it: %d entries, size %d" % (len(t[0]), t[1]))
        for i, e in enumerate(t[0], 62):
            print("  [%d] (s = %4d) %s: %s" % (i, hp.entry_size(*e), e[0],
                                               cut(e[1])))
print("fields: %d; representation equal to nghttp2's rules: %d" % (
    total, agree))
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash curl_idx.sh
# -> deflate table 4096, threshold 4096 * 3 / 4 = 3072
# -> x-big value 3036 bytes: entry 5 + 3036 + 32 = 3073
# -> x-big value 3035 bytes: entry 5 + 3035 + 32 = 3072
# ->       8 GET /hi.txt 200
# -> connections: 4
# -> == cookie of 19 bytes
# -> nginx SETTINGS: MAX_CONCURRENT_STREAMS=128, INITIAL_WINDOW_SIZE=65536, MAX_FRAME_SIZE=16777215; HEADER_TABLE_SIZE sent: no
# -> request 1, stream 1, field block 65 bytes
# ->  off len  bytes             kind        idx  size  field
# ->    0   1  82                indexed       2    42  :method: GET
# ->    1   7  04 85 62 73 2e .. without       4    44  :path: /hi.txt
# ->    8   1  86                indexed       6    43  :scheme: http
# ->    9  14  41 8c f1 e3 c2 .. incremental   1    57  :authority: www.example.net
# ->   23  10  7a 88 25 b6 50 .. incremental  58    53  user-agent: curl/7.81.0
# ->   33   5  53 03 2a 2f 2a    incremental  19    41  accept: */*
# ->   38  17  1f 11 8e 34 90 .. never        32    57  cookie: id=1234567890123456
# ->                           1f 11 8e 34 90 04 4c b4 db 8e bc f8 02 26 5a 6d cf
# ->   55  10  40 86 f2 b2 29 .. incremental   -    40  x-small: a
# ->                           40 86 f2 b2 29 1d 14 7f 01 61
# -> table after it: 4 entries, size 191
# ->   [62] (s =   40) x-small: a
# ->   [63] (s =   41) accept: */*
# ->   [64] (s =   53) user-agent: curl/7.81.0
# ->   [65] (s =   57) :authority: www.example.net
# -> request 2, stream 3, field block 30 bytes
# ->  off len  bytes             kind        idx  size  field
# ->    0   1  82                indexed       2    42  :method: GET
# ->    1   7  04 85 62 73 2e .. without       4    44  :path: /hi.txt
# ->    8   1  86                indexed       6    43  :scheme: http
# ->    9   1  c1                indexed      65    57  :authority: www.example.net
# ->   10   1  c0                indexed      64    53  user-agent: curl/7.81.0
# ->   11   1  bf                indexed      63    41  accept: */*
# ->   12  17  1f 11 8e 34 90 .. never        32    57  cookie: id=1234567890123456
# ->                           1f 11 8e 34 90 04 4c b4 db 8e bc f8 02 26 5a 6d cf
# ->   29   1  be                indexed      62    40  x-small: a
# -> table after it: unchanged
# -> == cookie of 20 bytes
# -> nginx SETTINGS: MAX_CONCURRENT_STREAMS=128, INITIAL_WINDOW_SIZE=65536, MAX_FRAME_SIZE=16777215; HEADER_TABLE_SIZE sent: no
# -> request 1, stream 1, field block 65 bytes
# ->  off len  bytes             kind        idx  size  field
# ->    0   1  82                indexed       2    42  :method: GET
# ->    1   7  04 85 62 73 2e .. without       4    44  :path: /hi.txt
# ->    8   1  86                indexed       6    43  :scheme: http
# ->    9  14  41 8c f1 e3 c2 .. incremental   1    57  :authority: www.example.net
# ->   23  10  7a 88 25 b6 50 .. incremental  58    53  user-agent: curl/7.81.0
# ->   33   5  53 03 2a 2f 2a    incremental  19    41  accept: */*
# ->   38  17  60 8f 34 90 04 .. incremental  32    58  cookie: id=12345678901234567
# ->                           60 8f 34 90 04 4c b4 db 8e bc f8 02 26 5a 6d c7 7f
# ->   55  10  40 86 f2 b2 29 .. incremental   -    40  x-small: a
# ->                           40 86 f2 b2 29 1d 14 7f 01 61
# -> table after it: 5 entries, size 249
# ->   [62] (s =   40) x-small: a
# ->   [63] (s =   58) cookie: id=12345678901234567
# ->   [64] (s =   41) accept: */*
# ->   [65] (s =   53) user-agent: curl/7.81.0
# ->   [66] (s =   57) :authority: www.example.net
# -> request 2, stream 3, field block 14 bytes
# ->  off len  bytes             kind        idx  size  field
# ->    0   1  82                indexed       2    42  :method: GET
# ->    1   7  04 85 62 73 2e .. without       4    44  :path: /hi.txt
# ->    8   1  86                indexed       6    43  :scheme: http
# ->    9   1  c2                indexed      66    57  :authority: www.example.net
# ->   10   1  c1                indexed      65    53  user-agent: curl/7.81.0
# ->   11   1  c0                indexed      64    41  accept: */*
# ->   12   1  bf                indexed      63    58  cookie: id=12345678901234567
# ->   13   1  be                indexed      62    40  x-small: a
# -> table after it: unchanged
# -> == x-big above the threshold
# -> nginx SETTINGS: MAX_CONCURRENT_STREAMS=128, INITIAL_WINDOW_SIZE=65536, MAX_FRAME_SIZE=16777215; HEADER_TABLE_SIZE sent: no
# -> request 1, stream 1, field block 2714 bytes
# ->  off len  bytes             kind        idx  size  field
# ->    0   1  82                indexed       2    42  :method: GET
# ->    1   7  04 85 62 73 2e .. without       4    44  :path: /hi.txt
# ->    8   1  86                indexed       6    43  :scheme: http
# ->    9  14  41 8c f1 e3 c2 .. incremental   1    57  :authority: www.example.net
# ->   23  10  7a 88 25 b6 50 .. incremental  58    53  user-agent: curl/7.81.0
# ->   33   5  53 03 2a 2f 2a    incremental  19    41  accept: */*
# ->   38  10  40 86 f2 b2 29 .. incremental   -    40  x-small: a
# ->                           40 86 f2 b2 29 1d 14 7f 01 61
# ->   48 2666  00 84 f2 b4 66 .. without       -  3073  x-big: xxxxxxxxxxxx... (3036 bytes)
# ->                           00 84 f2 b4 66 9b ff e2 13 .. (2666 bytes)
# -> table after it: 4 entries, size 191
# ->   [62] (s =   40) x-small: a
# ->   [63] (s =   41) accept: */*
# ->   [64] (s =   53) user-agent: curl/7.81.0
# ->   [65] (s =   57) :authority: www.example.net
# -> request 2, stream 3, field block 2679 bytes
# ->  off len  bytes             kind        idx  size  field
# ->    0   1  82                indexed       2    42  :method: GET
# ->    1   7  04 85 62 73 2e .. without       4    44  :path: /hi.txt
# ->    8   1  86                indexed       6    43  :scheme: http
# ->    9   1  c1                indexed      65    57  :authority: www.example.net
# ->   10   1  c0                indexed      64    53  user-agent: curl/7.81.0
# ->   11   1  bf                indexed      63    41  accept: */*
# ->   12   1  be                indexed      62    40  x-small: a
# ->   13 2666  00 84 f2 b4 66 .. without       -  3073  x-big: xxxxxxxxxxxx... (3036 bytes)
# ->                           00 84 f2 b4 66 9b ff e2 13 .. (2666 bytes)
# -> table after it: unchanged
# -> == x-big at the threshold
# -> nginx SETTINGS: MAX_CONCURRENT_STREAMS=128, INITIAL_WINDOW_SIZE=65536, MAX_FRAME_SIZE=16777215; HEADER_TABLE_SIZE sent: no
# -> request 1, stream 1, field block 2713 bytes
# ->  off len  bytes             kind        idx  size  field
# ->    0   1  82                indexed       2    42  :method: GET
# ->    1   7  04 85 62 73 2e .. without       4    44  :path: /hi.txt
# ->    8   1  86                indexed       6    43  :scheme: http
# ->    9  14  41 8c f1 e3 c2 .. incremental   1    57  :authority: www.example.net
# ->   23  10  7a 88 25 b6 50 .. incremental  58    53  user-agent: curl/7.81.0
# ->   33   5  53 03 2a 2f 2a    incremental  19    41  accept: */*
# ->   38  10  40 86 f2 b2 29 .. incremental   -    40  x-small: a
# ->                           40 86 f2 b2 29 1d 14 7f 01 61
# ->   48 2665  40 84 f2 b4 66 .. incremental   -  3072  x-big: xxxxxxxxxxxx... (3035 bytes)
# ->                           40 84 f2 b4 66 9b ff e1 13 .. (2665 bytes)
# -> table after it: 5 entries, size 3263
# ->   [62] (s = 3072) x-big: xxxxxxxxxxxx... (3035 bytes)
# ->   [63] (s =   40) x-small: a
# ->   [64] (s =   41) accept: */*
# ->   [65] (s =   53) user-agent: curl/7.81.0
# ->   [66] (s =   57) :authority: www.example.net
# -> request 2, stream 3, field block 14 bytes
# ->  off len  bytes             kind        idx  size  field
# ->    0   1  82                indexed       2    42  :method: GET
# ->    1   7  04 85 62 73 2e .. without       4    44  :path: /hi.txt
# ->    8   1  86                indexed       6    43  :scheme: http
# ->    9   1  c2                indexed      66    57  :authority: www.example.net
# ->   10   1  c1                indexed      65    53  user-agent: curl/7.81.0
# ->   11   1  c0                indexed      64    41  accept: */*
# ->   12   1  bf                indexed      63    40  x-small: a
# ->   13   1  be                indexed      62  3072  x-big: xxxxxxxxxxxx... (3035 bytes)
# -> table after it: unchanged
# -> fields: 64; representation equal to nghttp2's rules: 64
```

</details>

- **Ngưỡng 3072 byte**. nghttp2 so entry với `hd_table_bufsize_max * 3 / 4` ([nghttp2_hd.c dòng 1321-1334](https://github.com/nghttp2/nghttp2/blob/v1.43.0/lib/nghttp2_hd.c#L1321-L1334)). Bảng của encoder giữ mức 4096, vì SETTINGS của nginx không có HEADER_TABLE_SIZE (dòng `HEADER_TABLE_SIZE sent: no`). Hai giá trị của `x-big` cho entry 5 + 3036 + 32 = 3073 và 5 + 3035 + 32 = 3072 byte.
- **Cookie 19 byte** đi bằng literal không bao giờ đánh index, `1f 11` + 15 byte, ở cả hai request: 17 byte mỗi lần. Bảng sau request 1 không có cookie. Với cách biểu diễn này, nghttp2 chỉ tìm tên trong bảng, không tìm cả cặp ([nghttp2_hd.c dòng 1191-1216](https://github.com/nghttp2/nghttp2/blob/v1.43.0/lib/nghttp2_hd.c#L1191-L1216)), nên cookie không bao giờ thành một byte.
- **Cookie 20 byte** đi bằng literal có đánh index, `60 8f` + 15 byte, và vào bảng ở index 63. Request 2 gửi nó bằng `bf`, một byte. Khối của request 2 dài 14 byte, so với 30 byte khi cookie ngắn hơn một byte.
- **`x-big` với entry 3073 byte** đi bằng literal không đánh index với tên mới, 2666 byte ở cả hai request, và không vào bảng. Khối của request 2 vẫn dài 2679 byte.
- **`x-big` với entry 3072 byte** đi bằng literal có đánh index, 2665 byte, và vào bảng ở index 62. Bảng có 5 entry, 3263 byte, chưa tới 4096 nên không entry nào bị đẩy ra. Request 2 gửi cả field bằng `be`, và khối chỉ còn 14 byte. Quy tắc là "lớn hơn" 3/4, nên entry bằng đúng 3/4 bảng vẫn được thêm.
- **`x-small: a`** đi bằng literal có đánh index với tên mới ở request 1, và bằng một byte ở request 2: `be`, hay `bf` khi `x-big` vào bảng sau nó.
- **Dòng cuối**. Cả 64 field của 8 khối có đúng cách biểu diễn mà hai quy tắc của nghttp2 cho.

Một byte thêm vào giá trị cookie vì vậy đổi giá của nó ở mọi request sau trên kết nối, từ 17 byte xuống 1 byte. Chú thích trong nghttp2 nêu lý do của ngưỡng 20 byte: "Also cookie header field with less than 20 bytes value is also never indexed. This is the same criteria used in Firefox codebase" ([nghttp2_hd.c dòng 1358-1367](https://github.com/nghttp2/nghttp2/blob/v1.43.0/lib/nghttp2_hd.c#L1358-L1367)). Ngưỡng 20 byte và ngưỡng 3/4 là lựa chọn của nghttp2, không phải quy tắc của RFC 7541.

### 7.4. Module và các ví dụ của RFC 7541

Chương trình kiểm module ở mục 2.3 chạy với mọi ví dụ của [RFC 7541 Appendix C](https://www.rfc-editor.org/rfc/rfc7541#appendix-C). Với mỗi khối của Appendix C, nó đọc danh sách field cần mã hóa, các byte hex, bảng động sau khối và danh sách field đã giải mã. C.1 là ba số nguyên. C.2 là bốn khối độc lập. C.3 tới C.6 là bốn dãy, mỗi dãy ba khối trên cùng một kết nối. C.3 và C.5 gửi chuỗi nguyên văn, còn C.4 và C.6 lặp lại chúng với chuỗi nén Huffman. C.5 và C.6 dùng bảng động 256 byte thay cho 4096, để có entry bị đẩy ra.

<details>
<summary>Output</summary>

```bash
python3 vec_check.py
# -> C.1.1 value 10, 5-bit prefix: RFC XXX01010, put_int 0a (00001010) ok
# -> C.1.2 value 1337, 5-bit prefix: RFC XXX11111 10011010 00001010, put_int 1f9a0a (00011111 10011010 00001010) ok
# -> C.1.3 value 42, 8-bit prefix: RFC 00101010, put_int 2a (00101010) ok
# -> C.2.1  26 octets  fields ok  table ok  bytes ok  default DIFF  evicted 0  [inc/H0]
# ->     default policy: custom-key inc/H1, RFC inc/H0
# ->     default policy: 20 octets, RFC 26
# -> C.2.2  14 octets  fields ok  table ok  bytes ok  default DIFF  evicted 0  [wit/H0]
# ->     default policy: :path inc/H1, RFC wit/H0
# ->     default policy: 11 octets, RFC 14
# -> C.2.3  17 octets  fields ok  table ok  bytes ok  default DIFF  evicted 0  [nev/H0]
# ->     default policy: password inc/H1, RFC nev/H0
# ->     default policy: 13 octets, RFC 17
# -> C.2.4   1 octets  fields ok  table ok  bytes ok  default ok  evicted 0  [ind]
# -> C.3.1  20 octets  fields ok  table ok  bytes ok  default DIFF  evicted 0  [ind ind ind inc/H0]
# ->     default policy: :authority inc/H1, RFC inc/H0
# ->     default policy: 17 octets, RFC 20
# ->     [  1] (s =  57) :authority: www.example.com
# ->           Table size:  57
# -> C.3.2  14 octets  fields ok  table ok  bytes ok  default DIFF  evicted 0  [ind ind ind ind inc/H0]
# ->     default policy: cache-control inc/H1, RFC inc/H0
# ->     default policy: 12 octets, RFC 14
# ->     [  1] (s =  53) cache-control: no-cache
# ->     [  2] (s =  57) :authority: www.example.com
# ->           Table size: 110
# -> C.3.3  29 octets  fields ok  table ok  bytes ok  default DIFF  evicted 0  [ind ind ind ind inc/H0]
# ->     default policy: custom-key inc/H1, RFC inc/H0
# ->     default policy: 24 octets, RFC 29
# ->     [  1] (s =  54) custom-key: custom-value
# ->     [  2] (s =  53) cache-control: no-cache
# ->     [  3] (s =  57) :authority: www.example.com
# ->           Table size: 164
# -> C.4.1  17 octets  fields ok  table ok  bytes ok  default ok  evicted 0  [ind ind ind inc/H1]
# -> C.4.2  12 octets  fields ok  table ok  bytes ok  default ok  evicted 0  [ind ind ind ind inc/H1]
# -> C.4.3  24 octets  fields ok  table ok  bytes ok  default ok  evicted 0  [ind ind ind ind inc/H1]
# -> C.5.1  70 octets  fields ok  table ok  bytes ok  default DIFF  evicted 0  [inc/H0 inc/H0 inc/H0 inc/H0]
# ->     default policy: :status inc/H1, RFC inc/H0
# ->     default policy: cache-control inc/H1, RFC inc/H0
# ->     default policy: date inc/H1, RFC inc/H0
# ->     default policy: location inc/H1, RFC inc/H0
# ->     default policy: 54 octets, RFC 70
# ->     [  1] (s =  63) location: https://www.example.com
# ->     [  2] (s =  65) date: Mon, 21 Oct 2013 20:13:21 GMT
# ->     [  3] (s =  52) cache-control: private
# ->     [  4] (s =  42) :status: 302
# ->           Table size: 222
# -> C.5.2   8 octets  fields ok  table ok  bytes ok  default ok  evicted 1  [inc/H0 ind ind ind]
# ->     [  1] (s =  42) :status: 307
# ->     [  2] (s =  63) location: https://www.example.com
# ->     [  3] (s =  65) date: Mon, 21 Oct 2013 20:13:21 GMT
# ->     [  4] (s =  52) cache-control: private
# ->           Table size: 222
# ->   C.5.2 off 0 add :status (7 + 3 + 32 = 42): 222 + 42 = 264 > 256
# ->       evict :status: 302 (s = 42): 222 - 42 = 180
# ->       add: 180 + 42 = 222 <= 256
# -> C.5.3  98 octets  fields ok  table ok  bytes ok  default DIFF  evicted 4  [ind ind inc/H0 ind inc/H0 inc/H0]
# ->     default policy: date inc/H1, RFC inc/H0
# ->     default policy: content-encoding inc/H1, RFC inc/H0
# ->     default policy: set-cookie inc/H1, RFC inc/H0
# ->     default policy: 79 octets, RFC 98
# ->     [  1] (s =  98) set-cookie: foo=ASDJKHQKBZXOQWEOPIUAXQWEOIU; max-age=3600; version=1
# ->     [  2] (s =  52) content-encoding: gzip
# ->     [  3] (s =  65) date: Mon, 21 Oct 2013 20:13:22 GMT
# ->           Table size: 215
# ->   C.5.3 off 2 add date (4 + 29 + 32 = 65): 222 + 65 = 287 > 256
# ->       evict cache-control: private (s = 52): 222 - 52 = 170
# ->       add: 170 + 65 = 235 <= 256
# ->   C.5.3 off 34 add content-encoding (16 + 4 + 32 = 52): 235 + 52 = 287 > 256
# ->       evict date: Mon, 21 Oct 2013 20:13:21 GMT (s = 65): 235 - 65 = 170
# ->       add: 170 + 52 = 222 <= 256
# ->   C.5.3 off 40 add set-cookie (10 + 56 + 32 = 98): 222 + 98 = 320 > 256
# ->       evict location: https://www.example.com (s = 63): 222 - 63 = 159
# ->       evict :status: 307 (s = 42): 159 - 42 = 117
# ->       add: 117 + 98 = 215 <= 256
# -> C.6.1  54 octets  fields ok  table ok  bytes ok  default ok  evicted 0  [inc/H1 inc/H1 inc/H1 inc/H1]
# -> C.6.2   8 octets  fields ok  table ok  bytes ok  default DIFF  evicted 1  [inc/H1 ind ind ind]
# ->     default policy: :status inc/H0, RFC inc/H1
# ->     default policy: 8 octets, RFC 8
# -> C.6.3  79 octets  fields ok  table ok  bytes ok  default ok  evicted 4  [ind ind inc/H1 ind inc/H1 inc/H1]
# -> summary: integers 3/3; blocks 16: fields 16, table 16, bytes 16, default policy 7; entries evicted 10
```

</details>

- **Ba dòng C.1**. `put_int` cho đúng các bit mà RFC vẽ cho 10, 1337 và 42 (mục 4).
- **Bốn cờ của mỗi khối**. `fields ok`: danh sách field module giải mã ra bằng danh sách của RFC. `table ok`: bảng động sau khối giống từng ký tự với bảng RFC in. `bytes ok`: khi được cho cùng cách biểu diễn và cùng bit H như RFC, encoder ra đúng từng byte của RFC. `default` so byte của encoder khi nó tự chọn.
- **Ngoặc vuông cuối dòng**. Cách biểu diễn RFC chọn cho từng field: `ind` là field biểu diễn bằng index, `inc` là literal có đánh index, `wit` là literal không đánh index, `nev` là literal không bao giờ đánh index. `H0` và `H1` là bit H của giá trị.
- **Dòng cuối**. Cả 3 số nguyên đúng, cả 16 khối đúng ba cờ đầu, 7 khối trùng byte khi encoder tự chọn, và 10 entry bị đẩy ra qua C.5 và C.6.

Các khối có dòng `default DIFF` khác RFC vì lựa chọn của encoder, không vì lỗi. C.2.1, C.3 và C.5 gửi chuỗi nguyên văn, nên bản mặc định có Huffman ngắn hơn, ví dụ 20 thay cho 26 byte ở C.2.1. C.2.2 và C.2.3 dùng literal không đánh index và literal không bao giờ đánh index, hai lựa chọn mà encoder quyết định riêng cho từng field. C.6.2 có cùng 8 byte ở cả hai bản: giá trị `307` tốn 3 byte cả khi nén lẫn khi không nén (mục 5.4). [RFC 7541 mục 2](https://www.rfc-editor.org/rfc/rfc7541#section-2) cho phép mọi bản như vậy: "This specification does not describe a specific algorithm for an encoder. Instead, it defines precisely how a decoder is expected to operate, allowing encoders to produce any encoding that this definition permits."

## 8. Khối field thật từ curl, Chrome và nginx

Mục này giải mã các khối field mà curl, Chrome và nginx gửi trên kết nối thật. Lab ở mục 8.1 và 8.3 chạy h2 qua TLS và giải mã TLS bằng file key log. Lab ở mục 8.2 chạy h2c trên cổng 80. Mỗi lab bắt gói ở laptop, rồi đưa mỗi khối cho module, mỗi chiều một decoder, qua thư viện đọc capture ở mục 3.1. Các khối còn được đọc theo những cách độc lập. sharkd tự giải mã HPACK, debug log của nginx ghi những gì bộ giải mã của nginx thấy, và ở mục 8.2 bộ giải mã của libnghttp2 đọc lại các response.

### 8.1. Ba request của curl trên một kết nối

curl gửi ba GET, `/`, `/a.css` và `/b.js`, trên một kết nối h2. Lệnh có tên người dùng và mật khẩu (`-u alice:s3cret`), thành field `authorization`, và một cookie ngắn (`-b id=42`). Sau đó cùng lệnh chạy lại với `--http1.1`, để capture có thêm phần đầu HTTP/1.1 của đúng ba request đó.

<details>
<summary>Code (real_curl.sh)</summary>

```bash
#!/bin/bash
# Part 2: curl, three GETs on one h2 connection over TLS, with a user name
# and password (authorization) and a short cookie, then the same three GETs
# over HTTP/1.1 on one TLS connection. Both connections are captured at the
# laptop into real_curl.pcap, curl's TLS key log is real_curl.keys, and
# the HPACK lines of nginx's debug log for the h2 connection go to
# real_curl.nginx; real_curl.py decodes every field block.
#   unshare --user --map-root-user --net --mount bash real_curl.sh
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
printf 'hello\n' > /run/www/index.html
printf 'p { color: red }\n' > /run/www/a.css
printf 'let x = 1;\n' > /run/www/b.js
WEB_LOG=debug web_start <<'EOF2'
server { listen 443 ssl; http2 on; server_name www.example.net; root /run/www;
         ssl_certificate /run/tls/chain.pem; ssl_certificate_key /run/tls/www.key; }
EOF2
opts='-s -o /dev/null -o /dev/null -o /dev/null --cacert /run/tls/root.pem -u alice:s3cret -b id=42'
urls='https://www.example.net/ https://www.example.net/a.css https://www.example.net/b.js'
: > /run/keys.txt
./capture laptop:eth0 2000 real_curl.pcap & cap=$!
sleep 0.2
SSLKEYLOGFILE=/run/keys.txt ip netns exec laptop curl --http2 $opts $urls
SSLKEYLOGFILE=/run/keys.txt ip netns exec laptop curl --http1.1 $opts $urls
wait $cap
web_stop
cp /run/keys.txt real_curl.keys
conn=$(grep -m1 -o '\*[0-9]* http2 frame type:1 ' /run/nginx/error.log | cut -d' ' -f1)
grep -F "$conn http2 " /run/nginx/error.log |
    grep -E 'http2 (frame type:1 |get indexed|table add|table account|new hpack|encoded string|raw string|header:)' |
    sed -E 's/^.*\[debug\] [0-9#]+: \*[0-9]+ //' > real_curl.nginx
awk '{print $1, $2, $3}' /run/nginx/access.log
echo "nginx HPACK debug lines kept: $(wc -l < real_curl.nginx)"
```

</details>

<details>
<summary>Code (real_curl.py)</summary>

```python
# Part 2: curl's three requests on one h2 connection and nginx's three
# responses, decoded by hpack_codec.py with one decoder per direction.
#   blocks  per block: the records and the dynamic table after it, with
#           the length of the same request over HTTP/1.1
#   checks  the hypotheses on the request blocks, then the comparison of
#           every field with sharkd
#   nginx   nginx's HPACK debug lines per request block, and nginx's
#           indexes and table next to the module's
#   python3 real_curl.py blocks|checks|nginx real_curl.pcap real_curl.keys \
#       real_curl.nginx
import sys
import real_lib as rl

what, pcap, keys, nginx_log = sys.argv[1:5]
sk = rl.shark(pcap, keys)
cs = rl.conns(sk)
h2 = [c for c in cs.values() if c["c2s"].data.startswith(b"PRI * ")][0]
h1 = [c for c in cs.values() if c["c2s"].data.startswith(b"GET ")][0]
heads = [x + b"\r\n\r\n" for x in h1["c2s"].data.split(b"\r\n\r\n")[:-1]]


def head(d, n, sid, block, recs):
    if d == "s2c":
        return "== response on stream %d, capture frame %d: field block %d" \
               " bytes" % (sid, n, len(block))
    return "== request %d, stream %d, capture frame %d: field block %d" \
           " bytes" % (sid // 2 + 1, sid, n, len(block))


done, snaps = rl.decode_all(h2, {"c2s": 4096, "s2c": 4096},
                            head if what == "blocks" else None, "curl")
reqs = [x for x in done if x[0] == "c2s"]
if what == "checks":
    print("request  HPACK block  HTTP/1.1 head (capture frame)")
    for (d, n, sid, block, recs), h in zip(reqs, heads):
        path = [r["value"] for r in recs if r["name"] == ":path"][0]
        frame = h1["c2s"].frame_of(h1["c2s"].data.index(h))
        print("%-7s  %5d        %5d (%d)" % (path, len(block), len(h), frame))
    for d, n, sid, block, recs in reqs:
        kinds = ["%s %s %s" % (r["name"], r["kind"], r["index"])
                 for r in recs
                 if r["name"] in ("authorization", "cookie", ":path")]
        dyn = ["%s %d" % (r["name"], r["index"]) for r in recs
               if r["index"] and r["index"] >= 62]
        print("stream %d: %s; dynamic indexes: %s" % (
            sid, ", ".join(kinds), ", ".join(dyn) or "none"))
    for line in rl.huff_rule(done):
        print(line)
    print("sharkd, per field (name, value, representation, index):")
    for line in rl.shark_compare(sk, done):
        print(line)
if what == "nginx":
    groups = rl.nginx_groups(nginx_log)
    for lines in groups:
        for line in lines:
            print(line)
    for line in rl.nginx_check([x[4] for x in reqs], snaps, groups):
        print(line)
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash real_curl.sh
# -> GET / 200
# -> GET /a.css 200
# -> GET /b.js 200
# -> GET / 200
# -> GET /a.css 200
# -> GET /b.js 200
# -> nginx HPACK debug lines kept: 68
```

</details>

Access log có ba GET hai lần, lần đầu trên kết nối h2, lần sau trên kết nối HTTP/1.1. Chế độ `blocks` in từng khối field của kết nối h2 và bảng động của chiều đó sau khối.

<details>
<summary>Output</summary>

```bash
python3 real_curl.py blocks real_curl.pcap real_curl.keys real_curl.nginx
# -> == request 1, stream 1, capture frame 12: field block 59 bytes
# -> 0000  82 84 87 41 8c f1 e3 c2 e5 f2 3a 6b a0 ab d4 54  ...A......:k...T
# -> 0010  ff 1f 08 91 ba 34 18 8a 73 e5 e6 be 62 e0 e1 3d  .....4..s...b..=
# -> 0020  e9 e8 4a 78 83 7a 88 25 b6 50 c3 ab bc 15 c1 53  ..Jx.z.%.P.....S
# -> 0030  03 2a 2f 2a 1f 11 84 34 90 34 2f                 .*/*...4.4/
# ->  off len  bytes             kind        idx H   field
# ->    0   1  82                indexed       2 --  :method: GET
# ->    1   1  84                indexed       4 --  :path: /
# ->    2   1  87                indexed       7 --  :scheme: https
# ->    3  14  41 8c f1 e3 c2 .. incremental   1 -1  :authority: www.example.net
# ->   17  20  1f 08 91 ba 34 .. never        23 -1  authorization: Basic YWxpY2U6czNjcmV0
# ->   37  10  7a 88 25 b6 50 .. incremental  58 -1  user-agent: curl/7.81.0
# ->   47   5  53 03 2a 2f 2a    incremental  19 -0  accept: */*
# ->   52   7  1f 11 84 34 90 .. never        32 -1  cookie: id=42
# -> dynamic table of the request direction (nginx's decoder) after it: 3 entries, limit 4096
# ->   [  1] (s =  41) accept: */*
# ->   [  2] (s =  53) user-agent: curl/7.81.0
# ->   [  3] (s =  57) :authority: www.example.net
# ->         Table size: 151
# -> == response on stream 1, capture frame 16: field block 104 bytes
# ->  off len  bytes             kind        idx H   field
# ->    0   1  88                indexed       8 --  :status: 200
# ->    1  11  76 89 aa 63 55 .. incremental  54 -1  server: nginx/1.30.9
# ->   12  24  61 96 df 69 7e .. incremental  33 -1  date: Tue, 22 Dec 2026 09:22:03 GMT
# ->   36   9  5f 87 49 7c a5 .. incremental  31 -1  content-type: text/html
# ->   45   3  5c 01 36          incremental  28 -0  content-length: 6
# ->   48  24  6c 96 df 69 7e .. incremental  44 -1  last-modified: Tue, 22 Dec 2026 09:22:02 GMT
# ->   72  16  00 83 2a 47 37 .. without       - 11  etag: "6b2a413a-6"
# ->   88  16  00 89 19 08 5a .. without       - 11  accept-ranges: bytes
# -> dynamic table of the response direction (curl's decoder) after it: 5 entries, limit 4096
# ->   [  1] (s =  74) last-modified: Tue, 22 Dec 2026 09:22:02 GMT
# ->   [  2] (s =  47) content-length: 6
# ->   [  3] (s =  53) content-type: text/html
# ->   [  4] (s =  65) date: Tue, 22 Dec 2026 09:22:03 GMT
# ->   [  5] (s =  50) server: nginx/1.30.9
# ->         Table size: 289
# -> == request 2, stream 3, capture frame 19: field block 38 bytes
# -> 0000  82 04 84 60 6b 91 08 87 c0 1f 08 91 ba 34 18 8a  ...`k........4..
# -> 0010  73 e5 e6 be 62 e0 e1 3d e9 e8 4a 78 83 bf be 1f  s...b..=..Jx....
# -> 0020  11 84 34 90 34 2f                                ..4.4/
# ->  off len  bytes             kind        idx H   field
# ->    0   1  82                indexed       2 --  :method: GET
# ->    1   6  04 84 60 6b 91 08 without       4 -1  :path: /a.css
# ->    7   1  87                indexed       7 --  :scheme: https
# ->    8   1  c0                indexed      64 --  :authority: www.example.net
# ->    9  20  1f 08 91 ba 34 .. never        23 -1  authorization: Basic YWxpY2U6czNjcmV0
# ->   29   1  bf                indexed      63 --  user-agent: curl/7.81.0
# ->   30   1  be                indexed      62 --  accept: */*
# ->   31   7  1f 11 84 34 90 .. never        32 -1  cookie: id=42
# -> dynamic table of the request direction (nginx's decoder) after it: 3 entries, limit 4096
# ->   [  1] (s =  41) accept: */*
# ->   [  2] (s =  53) user-agent: curl/7.81.0
# ->   [  3] (s =  57) :authority: www.example.net
# ->         Table size: 151
# -> == response on stream 3, capture frame 21: field block 104 bytes
# ->  off len  bytes             kind        idx H   field
# ->    0   1  88                indexed       8 --  :status: 200
# ->    1  11  76 89 aa 63 55 .. incremental  54 -1  server: nginx/1.30.9
# ->   12  24  61 96 df 69 7e .. incremental  33 -1  date: Tue, 22 Dec 2026 09:22:03 GMT
# ->   36   8  5f 86 49 7c a5 .. incremental  31 -1  content-type: text/css
# ->   44   4  5c 02 31 37       incremental  28 -0  content-length: 17
# ->   48  24  6c 96 df 69 7e .. incremental  44 -1  last-modified: Tue, 22 Dec 2026 09:22:02 GMT
# ->   72  16  00 83 2a 47 37 .. without       - 11  etag: "6b2a413a-11"
# ->   88  16  00 89 19 08 5a .. without       - 11  accept-ranges: bytes
# -> dynamic table of the response direction (curl's decoder) after it: 10 entries, limit 4096
# ->   [  1] (s =  74) last-modified: Tue, 22 Dec 2026 09:22:02 GMT
# ->   [  2] (s =  48) content-length: 17
# ->   [  3] (s =  52) content-type: text/css
# ->   [  4] (s =  65) date: Tue, 22 Dec 2026 09:22:03 GMT
# ->   [  5] (s =  50) server: nginx/1.30.9
# ->   [  6] (s =  74) last-modified: Tue, 22 Dec 2026 09:22:02 GMT
# ->   [  7] (s =  47) content-length: 6
# ->   [  8] (s =  53) content-type: text/html
# ->   [  9] (s =  65) date: Tue, 22 Dec 2026 09:22:03 GMT
# ->   [ 10] (s =  50) server: nginx/1.30.9
# ->         Table size: 578
# -> == request 3, stream 5, capture frame 22: field block 38 bytes
# -> 0000  82 04 84 62 35 fa 23 87 c0 1f 08 91 ba 34 18 8a  ...b5.#......4..
# -> 0010  73 e5 e6 be 62 e0 e1 3d e9 e8 4a 78 83 bf be 1f  s...b..=..Jx....
# -> 0020  11 84 34 90 34 2f                                ..4.4/
# ->  off len  bytes             kind        idx H   field
# ->    0   1  82                indexed       2 --  :method: GET
# ->    1   6  04 84 62 35 fa 23 without       4 -1  :path: /b.js
# ->    7   1  87                indexed       7 --  :scheme: https
# ->    8   1  c0                indexed      64 --  :authority: www.example.net
# ->    9  20  1f 08 91 ba 34 .. never        23 -1  authorization: Basic YWxpY2U6czNjcmV0
# ->   29   1  bf                indexed      63 --  user-agent: curl/7.81.0
# ->   30   1  be                indexed      62 --  accept: */*
# ->   31   7  1f 11 84 34 90 .. never        32 -1  cookie: id=42
# -> dynamic table of the request direction (nginx's decoder) after it: 3 entries, limit 4096
# ->   [  1] (s =  41) accept: */*
# ->   [  2] (s =  53) user-agent: curl/7.81.0
# ->   [  3] (s =  57) :authority: www.example.net
# ->         Table size: 151
# -> == response on stream 5, capture frame 23: field block 114 bytes
# ->  off len  bytes             kind        idx H   field
# ->    0   1  88                indexed       8 --  :status: 200
# ->    1  11  76 89 aa 63 55 .. incremental  54 -1  server: nginx/1.30.9
# ->   12  24  61 96 df 69 7e .. incremental  33 -1  date: Tue, 22 Dec 2026 09:22:03 GMT
# ->   36  18  5f 90 1d 75 d0 .. incremental  31 -1  content-type: application/javascript
# ->   54   4  5c 02 31 31       incremental  28 -0  content-length: 11
# ->   58  24  6c 96 df 69 7e .. incremental  44 -1  last-modified: Tue, 22 Dec 2026 09:22:02 GMT
# ->   82  16  00 83 2a 47 37 .. without       - 11  etag: "6b2a413a-b"
# ->   98  16  00 89 19 08 5a .. without       - 11  accept-ranges: bytes
# -> dynamic table of the response direction (curl's decoder) after it: 15 entries, limit 4096
# ->   [  1] (s =  74) last-modified: Tue, 22 Dec 2026 09:22:02 GMT
# ->   [  2] (s =  48) content-length: 11
# ->   [  3] (s =  66) content-type: application/javascript
# ->   [  4] (s =  65) date: Tue, 22 Dec 2026 09:22:03 GMT
# ->   [  5] (s =  50) server: nginx/1.30.9
# ->   [  6] (s =  74) last-modified: Tue, 22 Dec 2026 09:22:02 GMT
# ->   [  7] (s =  48) content-length: 17
# ->   [  8] (s =  52) content-type: text/css
# ->   [  9] (s =  65) date: Tue, 22 Dec 2026 09:22:03 GMT
# ->   [ 10] (s =  50) server: nginx/1.30.9
# ->   [ 11] (s =  74) last-modified: Tue, 22 Dec 2026 09:22:02 GMT
# ->   [ 12] (s =  47) content-length: 6
# ->   [ 13] (s =  53) content-type: text/html
# ->   [ 14] (s =  65) date: Tue, 22 Dec 2026 09:22:03 GMT
# ->   [ 15] (s =  50) server: nginx/1.30.9
# ->         Table size: 881
```

</details>

- **Request 1** (59 byte). Sáu field của mục 3.1 vẫn có, cùng byte, trừ `87` là `:scheme: https`. Hai field thêm, `authorization` ở offset 17 và `cookie` ở offset 52, là literal không bao giờ đánh index. `1f 08 91`: mẫu bit `0001`, tiền tố 4 bit đầy cộng 8 là index 23 (`authorization`), rồi H 1 với 17 byte Huffman. `1f 11 84`: 15 + 17 = 32 (`cookie`), rồi 4 byte Huffman của `id=42`. Sau khối, bảng của chiều request có ba entry, `accept` ở 62, `user-agent` ở 63 và `:authority` ở 64.
- **Request 2 và 3** (38 byte mỗi khối). `:authority`, `user-agent` và `accept` chỉ còn `c0`, `bf` và `be`. `authorization` (20 byte) và `cookie` (7 byte) lặp lại nguyên vẹn, nên chiếm 27 trong 38 byte. Hình ở mục 8.4 cho thấy khối của request 2 trong Wireshark. Đó là giá của lựa chọn không đưa hai giá trị này vào bảng (mục 10). `:path` khác `/` đi bằng literal không đánh index, 6 byte.
- **Response** (104, 104 và 114 byte). Mỗi khối có `88` (`:status: 200`), năm literal có đánh index và hai literal không đánh index với tên mới. Bảng của chiều response, tính bằng module, tăng 5 entry sau mỗi response: 289, 578 rồi 881 byte. Không response nào trỏ vào các entry đó. Ở lần chạy khác, khối của `/a.css` có thể dài 105 byte, vì độ dài Huffman của `etag` đổi theo giây file được ghi (mục 8.5).

<details>
<summary>Output</summary>

```bash
python3 real_curl.py checks real_curl.pcap real_curl.keys real_curl.nginx
# -> request  HPACK block  HTTP/1.1 head (capture frame)
# -> /           59          133 (36)
# -> /a.css      38          138 (41)
# -> /b.js       38          137 (43)
# -> stream 1: :path indexed 4, authorization never 23, cookie never 32; dynamic indexes: none
# -> stream 3: :path without 4, authorization never 23, cookie never 32; dynamic indexes: :authority 64, user-agent 63, accept 62
# -> stream 5: :path without 4, authorization never 23, cookie never 32; dynamic indexes: :authority 64, user-agent 63, accept 62
# ->   :authority    value H=1  raw  15  Huffman  12 (7 padding bits)  www.example.net
# ->   authorization value H=1  raw  22  Huffman  17 (2 padding bits)  Basic YWxpY2U6czNjcmV0
# ->   user-agent    value H=1  raw  11  Huffman   8 (1 padding bits)  curl/7.81.0
# ->   accept        value H=0  raw   3  Huffman   3 (2 padding bits)  */*
# ->   cookie        value H=1  raw   5  Huffman   4 (4 padding bits)  id=42
# ->   :path         value H=1  raw   6  Huffman   4 (0 padding bits)  /a.css
# ->   authorization value H=1  raw  22  Huffman  17 (2 padding bits)  Basic YWxpY2U6czNjcmV0
# ->   cookie        value H=1  raw   5  Huffman   4 (4 padding bits)  id=42
# ->   :path         value H=1  raw   5  Huffman   4 (2 padding bits)  /b.js
# ->   authorization value H=1  raw  22  Huffman  17 (2 padding bits)  Basic YWxpY2U6czNjcmV0
# ->   cookie        value H=1  raw   5  Huffman   4 (4 padding bits)  id=42
# -> string literals in the request blocks: 11; H=1 exactly when the Huffman code is shorter than the raw string: 11
# -> sharkd, per field (name, value, representation, index):
# -> fields compared: 48, equal: 48
```

</details>

Chế độ `checks` đặt mỗi khối cạnh phần đầu HTTP/1.1 của cùng request, giải mã từ cùng capture: 59, 38 và 38 byte so với 133, 138 và 137 byte. Ba dòng `stream` xác nhận cách nghttp2 chọn cho `:path`, `authorization` và `cookie` (mục 7.3). Ở cả 11 chuỗi literal, H là 1 khi và chỉ khi bản Huffman ngắn hơn. `*/*` là chuỗi duy nhất có H là 0. sharkd giải mã 48 field của sáu khối, và cả 48 trùng với module về tên, giá trị, cách biểu diễn và index.

<details>
<summary>Output</summary>

```bash
python3 real_curl.py nginx real_curl.pcap real_curl.keys real_curl.nginx
# -> http2 frame type:1 f:5 l:59 sid:1
# -> http2 get indexed header: 2
# -> http2 header: ":method: GET"
# -> http2 get indexed header: 4
# -> http2 header: ":path: /"
# -> http2 get indexed header: 7
# -> http2 header: ":scheme: https"
# -> http2 get indexed name: 1
# -> http2 encoded string, len:12
# -> http2 table add: ":authority: www.example.net"
# -> http2 table account: 57 free:4096
# -> http2 header: ":authority: www.example.net"
# -> http2 get indexed name: 23
# -> http2 encoded string, len:17
# -> http2 header: "authorization: Basic YWxpY2U6czNjcmV0"
# -> http2 get indexed name: 58
# -> http2 encoded string, len:8
# -> http2 table add: "user-agent: curl/7.81.0"
# -> http2 table account: 53 free:4039
# -> http2 header: "user-agent: curl/7.81.0"
# -> http2 get indexed name: 19
# -> http2 raw string, len:3
# -> http2 table add: "accept: */*"
# -> http2 table account: 41 free:3986
# -> http2 header: "accept: */*"
# -> http2 get indexed name: 32
# -> http2 encoded string, len:4
# -> http2 header: "cookie: id=42"
# -> http2 frame type:1 f:5 l:38 sid:3
# -> http2 get indexed header: 2
# -> http2 header: ":method: GET"
# -> http2 get indexed name: 4
# -> http2 encoded string, len:4
# -> http2 header: ":path: /a.css"
# -> http2 get indexed header: 7
# -> http2 header: ":scheme: https"
# -> http2 get indexed header: 64
# -> http2 header: ":authority: www.example.net"
# -> http2 get indexed name: 23
# -> http2 encoded string, len:17
# -> http2 header: "authorization: Basic YWxpY2U6czNjcmV0"
# -> http2 get indexed header: 63
# -> http2 header: "user-agent: curl/7.81.0"
# -> http2 get indexed header: 62
# -> http2 header: "accept: */*"
# -> http2 get indexed name: 32
# -> http2 encoded string, len:4
# -> http2 header: "cookie: id=42"
# -> http2 frame type:1 f:5 l:38 sid:5
# -> http2 get indexed header: 2
# -> http2 header: ":method: GET"
# -> http2 get indexed name: 4
# -> http2 encoded string, len:4
# -> http2 header: ":path: /b.js"
# -> http2 get indexed header: 7
# -> http2 header: ":scheme: https"
# -> http2 get indexed header: 64
# -> http2 header: ":authority: www.example.net"
# -> http2 get indexed name: 23
# -> http2 encoded string, len:17
# -> http2 header: "authorization: Basic YWxpY2U6czNjcmV0"
# -> http2 get indexed header: 63
# -> http2 header: "user-agent: curl/7.81.0"
# -> http2 get indexed header: 62
# -> http2 header: "accept: */*"
# -> http2 get indexed name: 32
# -> http2 encoded string, len:4
# -> http2 header: "cookie: id=42"
# -> stream 1: indexes module [2, 4, 7, 1, 23, 58, 19, 32], nginx [2, 4, 7, 1, 23, 58, 19, 32], equal True
# ->   table after it: nginx 3 entries, size 4096 - free 3945 = 151; module 3 entries, size 151; same entries in the same order: True
# -> stream 3: indexes module [2, 4, 7, 64, 23, 63, 62, 32], nginx [2, 4, 7, 64, 23, 63, 62, 32], equal True
# ->   table after it: nginx 3 entries, size 4096 - free 3945 = 151; module 3 entries, size 151; same entries in the same order: True
# -> stream 5: indexes module [2, 4, 7, 64, 23, 63, 62, 32], nginx [2, 4, 7, 64, 23, 63, 62, 32], equal True
# ->   table after it: nginx 3 entries, size 4096 - free 3945 = 151; module 3 entries, size 151; same entries in the same order: True
```

</details>

Chế độ `nginx` in các dòng HPACK trong debug log của nginx cho ba khối request. Với H là 1, nginx ghi `encoded string` thay cho `raw string`, và `len` là độ dài trên dây: 12 byte cho `www.example.net`. Index nginx đọc trùng index module đọc ở cả ba khối. Bảng của nginx sau mỗi khối có 3 entry và 151 byte, tính từ dòng `table account` cuối (`4096 - free 3945`), và trùng bảng của module từng entry.

### 8.2. Hai mươi response của nginx

Ở mục 8.1, các entry nginx thêm vào bảng của chiều response không được dùng tới. Lab này đo chúng qua 20 response trên một kết nối h2c. curl tải 16 file nhỏ, một file không có (404), một thư mục thiếu dấu `/` (301), và hai location trả 204 và 418. File `.html` và `.txt` được nén gzip, nên response của chúng có `vary`. curl không gửi SETTINGS_HEADER_TABLE_SIZE, nên bảng của chiều response giữ mức 4096 byte, và nginx không gửi lệnh cập nhật kích thước nào. Chương trình phân tích giải mã mỗi khối hai lần: bằng module, và bằng bộ giải mã HPACK của libnghttp2 1.43.0, thư viện mà curl 7.81.0 dùng, gọi qua `ctypes` của Python. Hai hàm của thư viện cho số entry và kích thước bảng sau mỗi khối ([nghttp2.h dòng 5341-5372](https://github.com/nghttp2/nghttp2/blob/v1.43.0/lib/includes/nghttp2/nghttp2.h#L5341-L5372)).

<details>
<summary>Code (real_many.sh)</summary>

```bash
#!/bin/bash
# Part 3: 20 GETs on one h2c connection (curl, prior knowledge, port 80),
# captured at the laptop into real_many.pcap: 16 small files of six types,
# one missing file (404), a directory without its slash (301), a location
# that returns 204 and one that returns 418. Text files are gzipped, so
# their responses carry vary. real_many.py decodes the 20 response blocks
# with one decoder, as curl's own decoder sees them.
#   unshare --user --map-root-user --net --mount bash real_many.sh
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
mkdir /run/www/dir
i=0
for f in index.html a.css b.js c.txt d.svg e.json f.html g.css h.js i.txt j.json k.svg l.html m.css n.js o.txt; do
    i=$((i + 1))
    head -c $((i * 37)) /dev/zero | tr '\0' 'x' > /run/www/$f
done
web_start <<'EOF2'
server { listen 80; http2 on; server_name www.example.net; root /run/www;
         gzip on; gzip_vary on; gzip_min_length 1; gzip_types text/plain;
         location = /empty { return 204; }
         location = /teapot { return 418; } }
EOF2
urls=()
for p in index.html a.css b.js c.txt d.svg e.json missing f.html dir g.css h.js empty i.txt teapot j.json k.svg l.html m.css n.js o.txt; do
    urls+=(-o /dev/null http://www.example.net/$p)
done
./capture laptop:eth0 2000 real_many.pcap & cap=$!
sleep 0.2
ip netns exec laptop curl -s --compressed --http2-prior-knowledge "${urls[@]}"
wait $cap
web_stop
awk '{printf "%s %s%s", $2, $3, NR % 5 ? "  " : "\n"}' /run/nginx/access.log
python3 real_many.py real_many.pcap
```

</details>

<details>
<summary>Code (real_many.py)</summary>

```python
# Part 3: nginx's 20 response blocks on one connection, decoded in order by
# one hpack_codec.py decoder (curl's side, table limit 4096) and by the
# HPACK decoder of libnghttp2, the library of curl 7.81.0, through ctypes.
# Per response: the status, the count of each representation, whether a
# field refers to a dynamic entry (index from 62 up), the dynamic table
# after it in the module and in libnghttp2, and what it evicted. Then the
# response kinds with their string literals, every string sent raw, the
# representation each field name got over all 20 blocks, the first
# eviction with its size arithmetic, and the comparison with sharkd.
#   python3 real_many.py real_many.pcap
import collections
import ctypes
import sys
import hpack_codec as hp
import real_lib as rl


class nv(ctypes.Structure):                  # nghttp2_nv
    _fields_ = [("name", ctypes.c_void_p), ("value", ctypes.c_void_p),
                ("namelen", ctypes.c_size_t), ("valuelen", ctypes.c_size_t),
                ("flags", ctypes.c_uint8)]


class info(ctypes.Structure):                # nghttp2_info
    _fields_ = [("age", ctypes.c_int), ("version_num", ctypes.c_int),
                ("version_str", ctypes.c_char_p),
                ("proto_str", ctypes.c_char_p)]


ng = ctypes.CDLL("libnghttp2.so.14")
ng.nghttp2_version.restype = ctypes.POINTER(info)
ng.nghttp2_hd_inflate_hd2.restype = ctypes.c_ssize_t
ng.nghttp2_hd_inflate_hd2.argtypes = [
    ctypes.c_void_p, ctypes.POINTER(nv), ctypes.POINTER(ctypes.c_int),
    ctypes.c_char_p, ctypes.c_size_t, ctypes.c_int]
for fn in (ng.nghttp2_hd_inflate_end_headers,
           ng.nghttp2_hd_inflate_get_num_table_entries,
           ng.nghttp2_hd_inflate_get_dynamic_table_size,
           ng.nghttp2_hd_inflate_get_max_dynamic_table_size):
    fn.argtypes = [ctypes.c_void_p]
    fn.restype = ctypes.c_size_t
inf = ctypes.c_void_p()
ng.nghttp2_hd_inflate_new(ctypes.byref(inf))


def ng_inflate(block):                        # -> fields libnghttp2 emits
    out, flags, n = nv(), ctypes.c_int(), 0
    while True:
        rv = ng.nghttp2_hd_inflate_hd2(inf, ctypes.byref(out),
                                       ctypes.byref(flags), block,
                                       len(block), 1)
        if rv < 0:
            sys.exit("libnghttp2: decoding error %d" % rv)
        block = block[rv:]
        if flags.value & 2:                   # NGHTTP2_HD_INFLATE_EMIT
            n += 1
        if flags.value & 1:                   # NGHTTP2_HD_INFLATE_FINAL
            ng.nghttp2_hd_inflate_end_headers(inf)
            return n


sk = rl.shark(sys.argv[1])
conn = list(rl.conns(sk).values())[0]
for d, n, text, pairs in rl.settings(conn):
    print("%s SETTINGS, capture frame %d: %s" % (
        "curl" if d == "c2s" else "nginx", n, text))
print("libnghttp2 %s: decoder table limit %d" % (
    ng.nghttp2_version(0).contents.version_str.decode(),
    ng.nghttp2_hd_inflate_get_max_dynamic_table_size(inf)))
dec = hp.decoder(4096)
seen = collections.defaultdict(set)
kinds = collections.defaultdict(list)
first = None
lits = []
total = agree = same = 0
print(" #  sid status  idx inc w/o never  dyn  entries size"
      "  ng entries size  evicted")
k = 0
for off, typ, flags, sid, payload in rl.h2_frames(conn["s2c"].data):
    if typ != 1:
        continue
    k += 1
    block = rl.block_of(flags, payload)
    before = dec.table.size
    recs = dec.decode(block)
    got = ng_inflate(block)
    ng_entries = ng.nghttp2_hd_inflate_get_num_table_entries(inf) - 61
    ng_size = ng.nghttp2_hd_inflate_get_dynamic_table_size(inf)
    same += (got, ng_entries, ng_size) == (len(recs), len(dec.table.entries),
                                           dec.table.size)
    lit = rl.literals(recs)
    lits += lit
    count = collections.Counter(r["kind"] for r in recs)
    dyn = [r for r in recs if r["index"] and r["index"] >= 62]
    gone = [e for r in recs for e in r["evicted"]]
    for r in recs:
        idx = r["index"]
        if r["name"] == ":status":
            idx = "%d (%s)" % (idx, r["value"])
        seen[r["name"]].add("%s %s" % (r["kind"], idx or "new name"))
    status = [r["value"] for r in recs if r["name"] == ":status"][0]
    gzip = any(r["name"] == "content-encoding" for r in recs)
    names = tuple(" ".join(r["name"] for r in recs if r["kind"] == x)
                  for x in ("indexed", "incremental", "without"))
    kinds[status + " gzip" * gzip].append(
        (count["indexed"], count["incremental"], count["without"], len(lit),
         names))
    print("%2d %4d  %s  %4d %3d %3d %5d  %-4s %7d %5d  %10d %4d  %s" % (
        k, sid, status, count["indexed"], count["incremental"],
        count["without"], count["never"], "yes" if dyn else "no",
        len(dec.table.entries), dec.table.size, ng_entries, ng_size,
        ", ".join(e[0] for e in gone) or "-"))
    if gone and first is None:
        added = [(r["name"], hp.entry_size(r["name"], r["value"]))
                 for r in recs if r["kind"] == "incremental"]
        first = (k, before, added, gone)
    n = conn["s2c"].frame_of(off + 9 + len(payload) - 1)
    for r, t in zip(recs, rl.shark_fields(sk, n)[-1]):
        total += 1
        agree += (r["name"], r["value"], r["kind"], r["index"]) == t
print("responses: %d; libnghttp2 gives the module's field count, entries"
      " and size after %d of them" % (k, same))
print("response kinds: responses, representations and string literals each,"
      " then the field names: indexed | incremental | without")
print("  kind      responses  idx inc w/o  strings  total")
for kind, rows in kinds.items():
    for row, m in sorted(collections.Counter(rows).items()):
        print("  %-9s %9d  %3d %3d %3d  %7d  %5d" % (
            (kind, m) + row[:4] + (m * row[3],)))
        print("            " + " | ".join(x or "-" for x in row[4]))
print("  all       %9d  %26d" % (k, len(lits)))
huff = [x for x in lits if x[2] == 1]
lost = collections.Counter(x[0] for x in lits if x[2] == 0 and x[4] < x[3])
print("string literals: %d; Huffman-coded: %d; raw although the Huffman"
      " code is shorter: %d (%s)" % (len(lits), len(huff), sum(lost.values()),
                                    ", ".join("%s %d" % kv for kv in
                                              sorted(lost.items()))))
raw = collections.Counter((x[0], x[1], x[6], x[3], x[4])
                          for x in lits if x[2] == 0)
print("raw strings: %d; octets raw and as Huffman, count:" % sum(raw.values()))
for (name, part, s, n_raw, n_huff), m in sorted(
        raw.items(), key=lambda kv: (kv[0][0], len(kv[0][2]), kv[0][2])):
    print("  %-15s %-5s %-12s %2d %2d  x%d%s" % (
        name, part, s, n_raw, n_huff, m,
        "  Huffman shorter" if n_huff < n_raw else ""))
print("representation per field name over all responses:")
for name in seen:
    print("  %-17s %s" % (name, "; ".join(sorted(seen[name]))))
k, before, added, gone = first
print("first eviction: response %d. Table size before it %d; it adds %s"
      % (k, before, " + ".join("%d (%s)" % (s, n) for n, s in added)))
run = before
for name, size in added:
    run += size
    print("  + %-14s %3d -> %4d%s" % (name, size, run,
                                       " > 4096" if run > 4096 else ""))
print("  evicted %d entries, oldest first: %s (sizes %s)" % (
    len(gone), ", ".join(e[0] for e in gone),
    " + ".join(str(hp.entry_size(*e)) for e in gone)))
print("sharkd: fields compared %d, equal %d" % (total, agree))
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash real_many.sh
# -> /index.html 200  /a.css 200  /b.js 200  /c.txt 200  /d.svg 200
# -> /e.json 200  /missing 404  /f.html 200  /dir 301  /g.css 200
# -> /h.js 200  /empty 204  /i.txt 200  /teapot 418  /j.json 200
# -> /k.svg 200  /l.html 200  /m.css 200  /n.js 200  /o.txt 200
# -> curl SETTINGS, capture frame 5: MAX_CONCURRENT_STREAMS=100, INITIAL_WINDOW_SIZE=33554432, ENABLE_PUSH=0
# -> nginx SETTINGS, capture frame 12: MAX_CONCURRENT_STREAMS=128, INITIAL_WINDOW_SIZE=65536, MAX_FRAME_SIZE=16777215
# -> libnghttp2 1.43.0: decoder table limit 4096
# ->  #  sid status  idx inc w/o never  dyn  entries size  ng entries size  evicted
# ->  1    1  200     1   5   2     0  no         5   293           5  293  -
# ->  2    3  200     1   5   2     0  no        10   582          10  582  -
# ->  3    5  200     1   5   2     0  no        15   886          15  886  -
# ->  4    7  200     1   5   2     0  no        20  1180          20 1180  -
# ->  5    9  200     1   5   2     0  no        25  1475          25 1475  -
# ->  6   11  200     1   5   2     0  no        30  1773          30 1773  -
# ->  7   13  404     1   4   1     0  no        34  1992          34 1992  -
# ->  8   15  200     1   5   2     0  no        39  2285          39 2285  -
# ->  9   17  301     0   6   0     0  no        45  2611          45 2611  -
# -> 10   19  200     1   5   2     0  no        50  2901          50 2901  -
# -> 11   21  200     1   5   2     0  no        55  3205          55 3205  -
# -> 12   23  204     1   2   0     0  no        57  3320          57 3320  -
# -> 13   25  200     1   5   2     0  no        62  3614          62 3614  -
# -> 14   27  418     0   4   0     0  no        66  3818          66 3818  -
# -> 15   29  200     1   5   2     0  no        70  4066          70 4066  server
# -> 16   31  200     1   5   2     0  no        70  4068          70 4068  date, content-type, last-modified, vary, server
# -> 17   33  200     1   5   2     0  no        70  4072          70 4072  date, content-type, content-length, last-modified, server
# -> 18   35  200     1   5   2     0  no        70  4058          70 4058  date, content-type, content-length, last-modified, server
# -> 19   37  200     1   5   2     0  no        70  4068          70 4068  date, content-type, last-modified, vary, server
# -> 20   39  200     1   5   2     0  no        70  4067          70 4067  date, content-type, content-length, last-modified, server
# -> responses: 20; libnghttp2 gives the module's field count, entries and size after 20 of them
# -> response kinds: responses, representations and string literals each, then the field names: indexed | incremental | without
# ->   kind      responses  idx inc w/o  strings  total
# ->   200 gzip          6    1   5   2        9     54
# ->             :status | server date content-type last-modified vary | etag content-encoding
# ->   200              10    1   5   2        9     90
# ->             :status | server date content-type content-length last-modified | etag accept-ranges
# ->   404 gzip          1    1   4   1        6      6
# ->             :status | server date content-type vary | content-encoding
# ->   301               1    0   6   0        6      6
# ->             - | :status server date content-type content-length location | -
# ->   204               1    1   2   0        2      2
# ->             :status | server date | -
# ->   418               1    0   4   0        4      4
# ->             - | :status server date content-length | -
# ->   all              20                         162
# -> string literals: 162; Huffman-coded: 148; raw although the Huffman code is shorter: 3 (:status 1, content-length 2)
# -> raw strings: 14; octets raw and as Huffman, count:
# ->   :status         value 301           3  2  x1  Huffman shorter
# ->   :status         value 418           3  3  x1
# ->   content-length  value 0             1  1  x1
# ->   content-length  value 74            2  2  x1
# ->   content-length  value 111           3  2  x1  Huffman shorter
# ->   content-length  value 169           3  3  x1
# ->   content-length  value 185           3  3  x1
# ->   content-length  value 222           3  2  x1  Huffman shorter
# ->   content-length  value 296           3  3  x1
# ->   content-length  value 333           3  3  x1
# ->   content-length  value 407           3  3  x1
# ->   content-length  value 444           3  3  x1
# ->   content-length  value 518           3  3  x1
# ->   content-length  value 555           3  3  x1
# -> representation per field name over all responses:
# ->   :status           incremental 8 (301); incremental 8 (418); indexed 13 (404); indexed 8 (200); indexed 9 (204)
# ->   server            incremental 54
# ->   date              incremental 33
# ->   content-type      incremental 31
# ->   last-modified     incremental 44
# ->   vary              incremental 59
# ->   etag              without new name
# ->   content-encoding  without new name
# ->   content-length    incremental 28
# ->   accept-ranges     without new name
# ->   location          incremental 46
# -> first eviction: response 15. Table size before it 3818; it adds 50 (server) + 65 (date) + 60 (content-type) + 49 (content-length) + 74 (last-modified)
# ->   + server          50 -> 3868
# ->   + date            65 -> 3933
# ->   + content-type    60 -> 3993
# ->   + content-length  49 -> 4042
# ->   + last-modified   74 -> 4116 > 4096
# ->   evicted 1 entries, oldest first: server (sizes 50)
# -> sharkd: fields compared 147, equal 147
```

</details>

- **Mỗi response 200** có một field biểu diễn bằng index (`:status`), năm literal có đánh index và hai literal không đánh index. Với response nén gzip, `vary` thay chỗ `content-length` trong năm literal có đánh index, và `content-encoding` thay chỗ `accept-ranges` trong hai literal không đánh index. Dòng `representation per field name` khớp với bảng nginx ở mục 7.3: `:status` 200, 204 và 404 là index 8, 9 và 13, còn 301 và 418 là literal có đánh index trên tên ở index 8.
- **Cột `dyn`** là `no` ở cả 20 dòng: không field nào trỏ vào bảng động.
- **Bảng đầy ở response 15**. Trước response 15, bảng có 66 entry và 3818 byte. Năm entry mới cần 50 + 65 + 60 + 49 + 74 byte. Entry thứ năm đưa tổng lên 4116, lớn hơn 4096, nên entry cũ nhất `server` (50 byte) bị đẩy ra. Từ response 16, mỗi response đẩy ra 5 entry và thêm 5 entry, nên bảng đứng ở 70 entry, từ 4058 tới 4072 byte.
- **Entry trùng nhau**. 20 response thêm 20 lần cùng `server: nginx/1.30.9`. RFC 7541 mục 2.3.2 cho phép điều đó: "The dynamic table can contain duplicate entries (i.e., entries with the same name and same value). Therefore, duplicate entries MUST NOT be treated as an error by a decoder."
- **Số chuỗi literal**. Bảng `response kinds` chia 20 response thành sáu loại, kèm tên field theo cách biểu diễn. Response 200, nén hay không, có 9 chuỗi: giá trị của năm literal có tên trong bảng tĩnh, cộng tên và giá trị của hai literal tên mới. Response 404 có 6 chuỗi, 301 có 6, 204 có 2 và 418 có 4. Tổng là 54 + 90 + 6 + 6 + 2 + 4 = 162 (dòng `all`).
- **Huffman**. 148 trong 162 chuỗi literal được nén Huffman. 14 chuỗi còn lại đi nguyên văn, và đều là giá trị của `:status` hay `content-length`, hai field mà nginx luôn ghi nguyên văn (mục 5.4). Với ba chuỗi, `301`, `111` và `222`, bản Huffman ngắn hơn một byte. 11 chuỗi kia, như `418`, `0` và `74`, dài bằng nhau ở cả hai dạng, nên một encoder chọn theo quy tắc của mục 5.4 cũng gửi chúng nguyên văn.
- **libnghttp2**. Hai cột `ng` là bảng của bộ giải mã libnghttp2 sau mỗi khối: số entry, đã trừ 61 entry tĩnh, và kích thước. Thư viện có giới hạn bảng 4096 như module. Ở cả 20 khối, nó ra cùng số field, cùng số entry và cùng kích thước với module (dòng `responses`).
- **sharkd** trùng module ở cả 147 field.

Encoder response của nginx không giữ bảng nào (mục 7.3). 70 entry mà libnghttp2 giữ sau 20 khối, tổng 4067 byte theo cách tính của RFC, vì vậy không bao giờ được đọc. Chi phí này chỉ có với client không gửi SETTINGS_HEADER_TABLE_SIZE. Với client có gửi, như Chrome ở mục 8.3, nginx đặt bảng của chiều response về 0 ở response đầu tiên, và các literal có đánh index sau đó không lưu gì.

### 8.3. Ba request của Chrome

Chrome cắt cookie thành từng mẩu, thêm mỗi mẩu vào bảng động, và từ request thứ ba gửi mỗi mẩu bằng một byte. Lab của mục này đo điều đó trên một trang có ba request. Chrome tải `https://www.example.net/`. Response của trang đặt hai cookie bằng `Set-Cookie: a=1` và `Set-Cookie: b=22`, và trang tải `/a.css` và `/b.js` trên cùng kết nối. Chrome tin root của lab qua policy `CACertificates`. Lần chạy đầu được bắt gói với key log của Chrome và debug log của nginx. Chín lần sau chỉ được bắt gói, để so độ dài các khối giữa các lần chạy. Script cũng in những gì NetLog của Chrome ghi về SETTINGS và field của mỗi request.

<details>
<summary>Code (real_chrome.sh)</summary>

```bash
#!/bin/bash
# Part 4: Chrome loads https://www.example.net/, whose response sets two
# cookies; the page loads /a.css and /b.js on the same HTTP/2 connection.
# Chrome trusts the lab root through the CACertificates policy. The first
# run is captured at the laptop into real_chrome.pcap, with Chrome's key
# log real_chrome.keys and the HPACK lines of nginx's debug log for that
# connection in real_chrome.nginx; the script prints what Chrome's NetLog
# says it sent. RUNS more runs (default 9) are captured the same way and
# real_chrome_runs.py prints the block lengths of every run.
#   unshare --user --map-root-user --net --mount bash real_chrome.sh
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
RUNS=${RUNS:-9}
mkdir -p /run/real
mount -t tmpfs tmpfs /etc/opt
mkdir -p /etc/opt/chrome/policies/managed
printf '{"CACertificates": ["%s"]}\n' "$(openssl x509 -in /run/tls/root.pem -outform der | base64 -w0)" \
    > /etc/opt/chrome/policies/managed/lab.json
printf '<!doctype html><link rel="icon" href="data:,"><link rel="stylesheet" href="/a.css">\n<p id="out">page</p><script src="/b.js"></script>\n' \
    > /run/www/index.html
printf 'p { color: red }\n' > /run/www/a.css
printf 'document.getElementById("out").textContent += " b.js";\n' > /run/www/b.js

chrome() {                                    # chrome N: one run, capture and key log in /run/real
    : > /run/real/keys$1.txt
    ./capture laptop:eth0 6000 /run/real/cap$1.pcap & cap=$!
    sleep 0.2
    SSLKEYLOGFILE=/run/real/keys$1.txt ip netns exec laptop google-chrome --headless=new --no-sandbox \
        --user-data-dir=/run/real/profile --log-net-log=/run/real/net$1.json \
        --virtual-time-budget=3000 --dump-dom https://www.example.net/ > /run/real/dom$1.html 2> /run/real/chrome$1.err
    wait $cap
    rm -r /run/real/profile
    sed -n 's/.*<p id="out">\([^<]*\).*/page: \1/p' /run/real/dom$1.html
}

WEB_LOG=debug web_start <<'EOF2'
server { listen 443 ssl; http2 on; server_name www.example.net; root /run/www;
         ssl_certificate /run/tls/chain.pem; ssl_certificate_key /run/tls/www.key;
         location = /index.html { add_header Set-Cookie a=1; add_header Set-Cookie b=22; } }
EOF2
chrome 0
web_stop
cp /run/real/cap0.pcap real_chrome.pcap
cp /run/real/keys0.txt real_chrome.keys
conn=$(grep -m1 -o '\*[0-9]* http2 frame type:1 ' /run/nginx/error.log | cut -d' ' -f1)
grep -F "$conn http2 " /run/nginx/error.log |
    grep -E 'http2 (frame type:1 |setting |table size update|get indexed|table add|table account|new hpack|send SETTINGS)' |
    sed -E 's/^.*\[debug\] [0-9#]+: \*[0-9]+ //' > real_chrome.nginx
awk '{print $1, $2, $3}' /run/nginx/access.log
python3 real_chrome.py netlog real_chrome.pcap real_chrome.keys real_chrome.nginx /run/real/net0.json
web_start <<'EOF2'
server { listen 443 ssl; http2 on; server_name www.example.net; root /run/www;
         ssl_certificate /run/tls/chain.pem; ssl_certificate_key /run/tls/www.key;
         location = /index.html { add_header Set-Cookie a=1; add_header Set-Cookie b=22; } }
EOF2
for ((i = 1; i <= RUNS; i++)); do
    chrome $i > /dev/null
done
web_stop
python3 real_chrome_runs.py $RUNS
```

</details>

<details>
<summary>Code (real_chrome.py)</summary>

```python
# Part 4: Chrome's request blocks and nginx's response blocks on Chrome's
# HTTP/2 connection, decoded by hpack_codec.py with one decoder per
# direction (limits from the SETTINGS of the other side).
#   blocks  per block: the records and the dynamic table after it, with
#           the HTTP/1.1 length of each request computed from its fields
#   checks  both SETTINGS frames, the hypotheses on the request blocks, the
#           response blocks that start with a dynamic table size update,
#           the comparison with sharkd, nginx's debug lines and its table
#           next to the module's
#   netlog  Chrome's NetLog: the SETTINGS it sent and the cookie fields of
#           each request, next to the fields on the wire
#   python3 real_chrome.py blocks|checks|netlog real_chrome.pcap \
#       real_chrome.keys real_chrome.nginx [netlog.json]
import json
import sys
import real_lib as rl

def h1_length(recs):
    f = {r["name"]: r["value"] for r in recs}
    lines = ["%s %s HTTP/1.1\r\n" % (f[":method"], f[":path"]),
             "host: %s\r\n" % f[":authority"]]
    for r in recs:
        if not r["name"].startswith(":") and r["name"] != "cookie":
            lines.append("%s: %s\r\n" % (r["name"], r["value"]))
    crumbs = [r["value"] for r in recs if r["name"] == "cookie"]
    if crumbs:
        lines.append("cookie: %s\r\n" % "; ".join(crumbs))
    return sum(len(x) for x in lines) + 2


def head(d, n, sid, block, recs):
    if d == "s2c":
        return "== response on stream %d, capture frame %d: field block %d" \
               " bytes" % (sid, n, len(block))
    path = [r["value"] for r in recs if r["name"] == ":path"][0]
    return "== request %s, stream %d, capture frame %d: field block %d" \
           " bytes; HTTP/1.1 head computed from its fields: %d bytes" % (
               path, sid, n, len(block), h1_length(recs))


what, pcap, keys, nginx_log = sys.argv[1:5]
sk = rl.shark(pcap, keys)
h2 = [c for c in rl.conns(sk).values()
      if c["c2s"].data.startswith(b"PRI * ")]
limits = {"c2s": 4096, "s2c": 4096}
for d, n, text, pairs in rl.settings(h2[0]):
    if 1 in pairs:
        limits["s2c" if d == "c2s" else "c2s"] = pairs[1]
done, snaps = rl.decode_all(h2[0], limits,
                            head if what == "blocks" else None, "Chrome")
reqs = [x for x in done if x[0] == "c2s"]
if what == "checks":
    print("TLS connections that carry HTTP/2: %d" % len(h2))
    for d, n, text, pairs in rl.settings(h2[0]):
        print("%s SETTINGS, capture frame %d: %s" % (
            "Chrome" if d == "c2s" else "nginx", n, text))
    print("decoder limits: request direction %d, response direction %d" % (
        limits["c2s"], limits["s2c"]))
    for d, n, sid, block, recs in reqs:
        pseudo = ["%s %s" % (r["name"], r["kind"]) for r in recs
                  if r["name"].startswith(":")]
        crumbs = ["%s %s %s" % (r["value"], r["kind"], r["index"])
                  for r in recs if r["name"] == "cookie"]
        print("stream %d: %s; cookie fields: %d%s" % (
            sid, ", ".join(pseudo), len(crumbs),
            "".join(" [%s]" % c for c in crumbs)))
    print(rl.huff_rule(done)[-1])
    for d, n, sid, block, recs in done:
        if d == "s2c":
            ups = [r["new_size"] for r in recs if r["kind"] == "size_update"]
            inc = [r for r in recs if r["kind"] == "incremental"]
            print("response block on stream %d: size update %s, %d fields,"
                  " %d with incremental indexing, the largest entry %d"
                  % (sid, ups or "none", len(recs) - len(ups), len(inc),
                     max(rl.hp.entry_size(r["name"], r["value"])
                         for r in inc)))
    print("sharkd, per field (name, value, representation, index):")
    for line in rl.shark_compare(sk, done):
        print(line)
    print("nginx debug log, SETTINGS, HEADERS and size update lines:")
    for line in open(nginx_log).read().splitlines():
        if not line.startswith(("http2 get indexed", "http2 table add",
                                "http2 table account")):
            print("  " + line)
    for line in rl.nginx_check([x[4] for x in reqs], snaps,
                               rl.nginx_groups(nginx_log)):
        print(line)
if what == "netlog":
    log = json.load(open(sys.argv[5]))
    names = {v: k for k, v in log["constants"]["logEventTypes"].items()}
    for e in log["events"]:
        name = names[e["type"]]
        p = e.get("params", {})
        if name == "HTTP2_SESSION_SEND_SETTINGS":
            print("NetLog SEND_SETTINGS: %s" % "; ".join(p["settings"]))
        if name == "HTTP2_SESSION_SEND_HEADERS":
            hs = p["headers"]
            wire = [x[4] for x in reqs if x[2] == p["stream_id"]][0]
            print("NetLog SEND_HEADERS stream %d %s: %d fields, cookie: %s;"
                  " on the wire %d fields, %d of them cookie" % (
                      p["stream_id"],
                      [h for h in hs if h.startswith(":path: ")][0],
                      len(hs), [h for h in hs if h.startswith("cookie: ")]
                      or "none", len(wire),
                      len([r for r in wire if r["name"] == "cookie"])))
```

</details>

<details>
<summary>Code (real_chrome_runs.py)</summary>

```python
# Part 4, run-to-run variation: for Chrome runs 0..N captured by
# real_chrome.sh in /run/real, the request paths in stream order, the field
# block lengths of the requests and of the responses, the response blocks
# that carry a dynamic table size update, and whether the two subresource
# requests carry both cookie crumbs; then the count of each sequence.
#   python3 real_chrome_runs.py N
import collections
import sys
import hpack_codec as hp
import real_lib as rl

runs = int(sys.argv[1]) + 1
seqs = collections.defaultdict(collections.Counter)
print("run  paths                 request blocks  response blocks  update"
      "  cookies")
for i in range(runs):
    sk = rl.shark("/run/real/cap%d.pcap" % i, "/run/real/keys%d.txt" % i)
    h2 = [c for c in rl.conns(sk).values()
          if c["c2s"].data.startswith(b"PRI * ")]
    got = {}
    for d in ("c2s", "s2c"):
        dec = hp.decoder(65536 if d == "s2c" else 4096)
        for off, typ, flags, sid, payload in rl.h2_frames(h2[0][d].data):
            if typ == 1:
                block = rl.block_of(flags, payload)
                got[d, sid] = (len(block), dec.decode(block))
    sids = sorted(s for d, s in got if d == "c2s")
    paths = " ".join([r["value"] for r in got["c2s", s][1]
                      if r["name"] == ":path"][0] for s in sids)
    req = "/".join(str(got["c2s", s][0]) for s in sids)
    resp = "/".join(str(got["s2c", s][0]) for s in sids)
    ups = ",".join(str(s) for s in sids
                   if got["s2c", s][1][0]["kind"] == "size_update")
    crumbs = "/".join(str(len([r for r in got["c2s", s][1]
                               if r["name"] == "cookie"])) for s in sids)
    print("%3d  %-20s  %-14s  %-15s  %-6s  %s" % (i, paths, req, resp, ups,
                                                 crumbs))
    for key, val in (("paths", paths), ("request blocks", req),
                     ("response blocks", resp), ("update on stream", ups),
                     ("cookie fields per request", crumbs)):
        seqs[key][val] += 1
    sk.p.stdin.close()
    sk.p.wait()
print("runs: %d" % runs)
for key, count in seqs.items():
    print("%s: %s" % (key, ", ".join("%s x%d" % kv
                                       for kv in count.most_common())))
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash real_chrome.sh
# -> page: page b.js
# -> GET / 200
# -> GET /a.css 200
# -> GET /b.js 200
# -> NetLog SEND_SETTINGS: [id:1 (SETTINGS_HEADER_TABLE_SIZE) value:65536]; [id:2 (SETTINGS_ENABLE_PUSH) value:0]; [id:4 (SETTINGS_INITIAL_WINDOW_SIZE) value:6291456]; [id:6 (SETTINGS_MAX_HEADER_LIST_SIZE) value:262144]
# -> NetLog SEND_HEADERS stream 1 :path: /: 17 fields, cookie: none; on the wire 17 fields, 0 of them cookie
# -> NetLog SEND_HEADERS stream 3 :path: /a.css: 17 fields, cookie: ['cookie: [9 bytes were stripped]']; on the wire 18 fields, 2 of them cookie
# -> NetLog SEND_HEADERS stream 5 :path: /b.js: 17 fields, cookie: ['cookie: [9 bytes were stripped]']; on the wire 18 fields, 2 of them cookie
# -> run  paths                 request blocks  response blocks  update  cookies
# ->   0  / /a.css /b.js        455/92/38       133/104/115      1       0/2/2
# ->   1  / /a.css /b.js        455/92/38       133/104/115      1       0/2/2
# ->   2  / /a.css /b.js        455/92/38       133/104/115      1       0/2/2
# ->   3  / /a.css /b.js        455/92/38       133/104/115      1       0/2/2
# ->   4  / /a.css /b.js        455/92/38       133/104/115      1       0/2/2
# ->   5  / /a.css /b.js        455/92/38       133/104/115      1       0/2/2
# ->   6  / /a.css /b.js        455/92/38       133/104/115      1       0/2/2
# ->   7  / /a.css /b.js        455/92/38       133/104/115      1       0/2/2
# ->   8  / /a.css /b.js        455/92/38       133/104/115      1       0/2/2
# ->   9  / /a.css /b.js        455/92/38       133/104/115      1       0/2/2
# -> runs: 10
# -> paths: / /a.css /b.js x10
# -> request blocks: 455/92/38 x10
# -> response blocks: 133/104/115 x10
# -> update on stream: 1 x10
# -> cookie fields per request: 0/2/2 x10
```

</details>

- **SETTINGS của Chrome** có SETTINGS_HEADER_TABLE_SIZE 65536, như [2.md mục 4.2](../2.md#42-settings-và-window_update-đầu-tiên) đã đo.
- **Cookie trong NetLog và trên dây**. NetLog ghi danh sách field mà Chrome giao cho phiên HTTP/2: 17 field cho mỗi request, trong đó request `/a.css` và `/b.js` có một field `cookie` (NetLog che giá trị). Trên dây, hai request đó có 18 field, trong đó có 2 field `cookie`. Cookie vì vậy được cắt sau điểm mà NetLog ghi danh sách field, tức trong lúc mã hóa HPACK. Mã nguồn cho thấy đúng thứ tự đó. `SpdySession::CreateHeaders` ghi sự kiện NetLog `HTTP2_SESSION_SEND_HEADERS` với danh sách field, rồi mới gọi `SerializeFrame` ([spdy_session.cc dòng 1103-1121](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/spdy/spdy_session.cc#1103)). Lời gọi đó đi qua `BufferedSpdyFramer` ([buffered_spdy_framer.h dòng 245-247](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/spdy/buffered_spdy_framer.h#245)) tới `SpdyFramer` của QUICHE. Ở đó, `SerializeHeaders` gọi `SerializeHeadersBuilderHelper` ([spdy_framer.cc dòng 594-595](https://quiche.googlesource.com/quiche/+/ac027f3065b8dcdf268386040785a5dc759f79a9/quiche/http2/core/spdy_framer.cc#594)), và hàm này gọi `GetHpackEncoder()->EncodeHeaderBlock(...)` ([dòng 561-562](https://quiche.googlesource.com/quiche/+/ac027f3065b8dcdf268386040785a5dc759f79a9/quiche/http2/core/spdy_framer.cc#561)). Encoder HPACK cắt cookie ở mỗi dấu `;` khi `crumble_cookies_` bật, và nó bật từ lúc encoder được tạo ([hpack_encoder.cc dòng 86-118](https://quiche.googlesource.com/quiche/+/ac027f3065b8dcdf268386040785a5dc759f79a9/quiche/http2/hpack/hpack_encoder.cc#86), `CookieToCrumbs` ở [dòng 253-282](https://quiche.googlesource.com/quiche/+/ac027f3065b8dcdf268386040785a5dc759f79a9/quiche/http2/hpack/hpack_encoder.cc#253)).
- **Mười lần chạy** cho cùng độ dài khối: 455, 92 và 38 byte cho request, 133, 104 và 115 byte cho response. Lệnh cập nhật kích thước chỉ có ở response trên stream 1, và số field `cookie` luôn là 0, 2 và 2. Ba file được ghi một lần trước mười lần chạy, nên `etag` giống nhau. Ở lần chạy lab khác, khối 104 byte của `/a.css` có thể dài 105 byte, còn khối 133 và 115 byte có thể ngắn đi một byte (mục 8.5).

[RFC 9113 mục 8.2.3](https://www.rfc-editor.org/rfc/rfc9113#section-8.2.3) cho phép cắt cookie để nén tốt hơn: "To allow for better compression efficiency, the Cookie header field MAY be split into separate header fields, each with one or more cookie-pairs". Sau khi giải nén, bên nhận phải nối các mẩu lại trước khi đưa ra ngoài HTTP/2: "these MUST be concatenated into a single octet string using the two-octet delimiter of 0x3b, 0x20 (the ASCII string "; ")". nginx nối các mẩu bằng `"; "` khi dựng request ([ngx_http_v2.c dòng 3684-3709](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L3684-L3709)).

<details>
<summary>Output</summary>

```bash
python3 real_chrome.py blocks real_chrome.pcap real_chrome.keys real_chrome.nginx
# -> == request /, stream 1, capture frame 19: field block 455 bytes; HTTP/1.1 head computed from its fields: 664 bytes
# -> 0000  82 41 8c f1 e3 c2 e5 f2 3a 6b a0 ab d4 54 ff 87  .A......:k...T..
# -> 0010  84 40 87 41 48 b1 27 5a d1 ff b8 fe 71 1c f3 50  .@.AH.'Z....q..P
# -> 0020  55 2f 4f 61 e9 2f f3 f7 de 0f e4 2d bf fc fd 29  U/Oa./.....-...)
# -> 0030  fc e9 3a 58 87 fb bb 60 ea 93 f9 fb ef 07 f2 f7  ..:X...`........
# -> 0040  f3 f4 a7 f3 7a 7b 0f 49 ad a7 f9 fb ef 07 f2 16  ....z{.I........
# -> 0050  df fe 7f 40 8b 41 48 b1 27 5a d1 ad 49 e3 35 05  ...@.AH.'Z..I.5.
# -> 0060  02 3f 30 40 8d 41 48 b1 27 5a d1 ad 5d 03 4c a7  .?0@.AH.'Z..].L.
# -> 0070  b2 9f 07 22 4c 69 6e 75 78 22 40 92 b6 b9 ac 1c  ..."Linux"@.....
# -> 0080  85 58 d5 20 a4 b6 c2 ad 61 7b 5a 54 25 1f 01 31  .X. ....a{ZT%..1
# -> 0090  7a d3 d0 7f 66 a2 81 b0 da e0 53 fa fc 08 7e d4  z...f.....S...~.
# -> 00a0  ce 6a ad f2 a7 97 9c 89 c6 bf b5 21 ae ba 0b c8  .j.........!....
# -> 00b0  b1 e6 32 58 6d 97 57 65 c5 3f ac d8 f7 e8 cf f4  ..2Xm.We.?......
# -> 00c0  a5 06 ea 55 31 14 9d 4f fd a9 8c a3 92 82 a1 17  ...U1..O........
# -> 00d0  a7 b0 f4 95 80 b6 fa e0 5c 0b 81 4d c3 94 76 19  ........\..M..v.
# -> 00e0  86 d9 75 76 5c 53 ec 49 7c a5 89 d3 4d 1f 43 ae  ..uv\S.I|...M.C.
# -> 00f0  ba 0c 41 a4 c7 a9 8f 33 a6 9a 3f df 9a 68 fa 1d  ..A....3..?..h..
# -> 0100  75 d0 62 0d 26 3d 4c 79 a6 8f be d0 01 77 fe 8d  u.b.&=Ly.....w..
# -> 0110  48 e6 2b 1d 3c d1 f4 6a 47 31 58 1f 73 4b f4 6a  H.+.<..jG1X.sK.j
# -> 0120  47 31 58 f0 58 eb fa 35 23 98 ac 0e ba a6 fa f9  G1X.X..5#.......
# -> 0130  63 e7 ef b4 00 5d ef a1 d7 5d 06 20 d2 63 d4 c2  c....]...]. .c..
# -> 0140  0d 35 45 91 62 f9 24 e3 aa 62 fd f7 82 36 7e fb  .5E.b.$..b...6~.
# -> 0150  40 05 dd 40 8a 41 48 b4 a5 49 27 59 06 49 7f 83  @..@.AH..I'Y.I..
# -> 0160  a8 f5 17 40 8a 41 48 b4 a5 49 27 5a 93 c8 5f 86  ...@.AH..I'Z.._.
# -> 0170  a8 7d cd 30 d2 5f 40 8a 41 48 b4 a5 49 27 5a d4  .}.0._@.AH..I'Z.
# -> 0180  16 cf 02 3f 31 40 8a 41 48 b4 a5 49 27 5a 42 a1  ...?1@.AH..I'ZB.
# -> 0190  3f 86 90 e4 b6 92 d4 9f 50 92 9b d9 ab fa 52 42  ?.......P.....RB
# -> 01a0  cb 40 d2 5f a5 23 b3 e9 4f 68 4c 9f 51 8b 2d 4b  .@._.#..OhL.Q.-K
# -> 01b0  70 dd f4 5a be fb 40 05 df 40 86 ae c3 1e c3 27  p..Z..@..@.....'
# -> 01c0  d7 85 b6 00 7d 28 6f                             ....}(o
# ->  off len  bytes             kind        idx H   field
# ->    0   1  82                indexed       2 --  :method: GET
# ->    1  14  41 8c f1 e3 c2 .. incremental   1 -1  :authority: www.example.net
# ->   15   1  87                indexed       7 --  :scheme: https
# ->   16   1  84                indexed       4 --  :path: /
# ->   17  66  40 87 41 48 b1 .. incremental   - 11  sec-ch-ua: "Google Chrome";v="159", "Not/A...
# ->   83  16  40 8b 41 48 b1 .. incremental   - 10  sec-ch-ua-mobile: ?0
# ->   99  23  40 8d 41 48 b1 .. incremental   - 10  sec-ch-ua-platform: "Linux"
# ->  122  22  40 92 b6 b9 ac .. incremental   - 10  upgrade-insecure-requests: 1
# ->  144  85  7a d3 d0 7f 66 .. incremental  58 -1  user-agent: Mozilla/5.0 (X11; Linux x86_64)...
# ->  229 110  53 ec 49 7c a5 .. incremental  19 -1  accept: text/html,application/xhtml+xml...
# ->  339  16  40 8a 41 48 b4 .. incremental   - 11  sec-fetch-site: none
# ->  355  19  40 8a 41 48 b4 .. incremental   - 11  sec-fetch-mode: navigate
# ->  374  15  40 8a 41 48 b4 .. incremental   - 10  sec-fetch-user: ?1
# ->  389  19  40 8a 41 48 b4 .. incremental   - 11  sec-fetch-dest: document
# ->  408  20  50 92 9b d9 ab .. incremental  16 -1  accept-encoding: gzip, deflate, br, zstd
# ->  428  13  51 8b 2d 4b 70 .. incremental  17 -1  accept-language: en-US,en;q=0.9
# ->  441  14  40 86 ae c3 1e .. incremental   - 11  priority: u=0, i
# -> dynamic table of the request direction (nginx's decoder) after it: 14 entries, limit 4096
# ->   [  1] (s =  46) priority: u=0, i
# ->   [  2] (s =  61) accept-language: en-US,en;q=0.9
# ->   [  3] (s =  70) accept-encoding: gzip, deflate, br, zstd
# ->   [  4] (s =  54) sec-fetch-dest: document
# ->   [  5] (s =  48) sec-fetch-user: ?1
# ->   [  6] (s =  54) sec-fetch-mode: navigate
# ->   [  7] (s =  50) sec-fetch-site: none
# ->   [  8] (s = 183) accept: text/html,application/xhtml+xml,application/xml;q=0.9,image/jxl,image/avif,image/webp,image/apng,*/*;q=0.8,application/signed-exchange;v=b3;q=0.7
# ->   [  9] (s = 151) user-agent: Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) HeadlessChrome/159.0.0.0 Safari/537.36
# ->   [ 10] (s =  58) upgrade-insecure-requests: 1
# ->   [ 11] (s =  57) sec-ch-ua-platform: "Linux"
# ->   [ 12] (s =  50) sec-ch-ua-mobile: ?0
# ->   [ 13] (s = 105) sec-ch-ua: "Google Chrome";v="159", "Not/A)Brand";v="8", "Chromium";v="159"
# ->   [ 14] (s =  57) :authority: www.example.net
# ->         Table size: 1044
# -> == response on stream 1, capture frame 32: field block 133 bytes
# ->  off len  bytes             kind        idx H   field
# ->    0   1  20                size_update new size 0
# ->    1   1  88                indexed       8 --  :status: 200
# ->    2  11  76 89 aa 63 55 .. incremental  54 -1  server: nginx/1.30.9
# ->   13  24  61 96 df 69 7e .. incremental  33 -1  date: Tue, 22 Dec 2026 09:22:10 GMT
# ->   37   9  5f 87 49 7c a5 .. incremental  31 -1  content-type: text/html
# ->   46   5  5c 03 31 33 34    incremental  28 -0  content-length: 134
# ->   51  24  6c 96 df 69 7e .. incremental  44 -1  last-modified: Tue, 22 Dec 2026 09:22:10 GMT
# ->   75  17  00 83 2a 47 37 .. without       - 11  etag: "6b2a4142-86"
# ->   92  12  00 87 41 52 b1 .. without       - 11  set-cookie: a=1
# ->  104  13  00 87 41 52 b1 .. without       - 11  set-cookie: b=22
# ->  117  16  00 89 19 08 5a .. without       - 11  accept-ranges: bytes
# -> dynamic table of the response direction (Chrome's decoder) after it: 0 entries, limit 0
# ->         Table size:   0
# -> == request /a.css, stream 3, capture frame 34: field block 92 bytes; HTTP/1.1 head computed from its fields: 546 bytes
# -> 0000  82 cb 87 04 84 60 6b 91 08 c8 c6 ca c9 53 8e 49  .....`k......S.I
# -> 0010  7c a5 82 21 1f 5f 2c 7c fd f6 80 0b 87 7f 06 88  |..!._,|........
# -> 0020  40 e9 2a c7 b0 d3 1a af 7f 06 85 a8 eb 10 f6 23  @.*............#
# -> 0030  7f 05 84 42 7d 50 5f 73 92 9d 29 ad 17 18 63 c7  ...B}P_s..)...c.
# -> 0040  8f 0b 97 c8 e9 ae 82 af 51 52 c7 c5 c4 60 82 1c  ........QR...`..
# -> 0050  01 60 83 8e 01 0b 7f 06 03 75 3d 30              .`.......u=0
# ->  off len  bytes             kind        idx H   field
# ->    0   1  82                indexed       2 --  :method: GET
# ->    1   1  cb                indexed      75 --  :authority: www.example.net
# ->    2   1  87                indexed       7 --  :scheme: https
# ->    3   6  04 84 60 6b 91 08 without       4 -1  :path: /a.css
# ->    9   1  c8                indexed      72 --  sec-ch-ua-platform: "Linux"
# ->   10   1  c6                indexed      70 --  user-agent: Mozilla/5.0 (X11; Linux x86_64)...
# ->   11   1  ca                indexed      74 --  sec-ch-ua: "Google Chrome";v="159", "Not/A...
# ->   12   1  c9                indexed      73 --  sec-ch-ua-mobile: ?0
# ->   13  16  53 8e 49 7c a5 .. incremental  19 -1  accept: text/css,*/*;q=0.1
# ->   29  11  7f 06 88 40 e9 .. incremental  69 -1  sec-fetch-site: same-origin
# ->   40   8  7f 06 85 a8 eb .. incremental  69 -1  sec-fetch-mode: no-cors
# ->   48   7  7f 05 84 42 7d .. incremental  68 -1  sec-fetch-dest: style
# ->   55  20  73 92 9d 29 ad .. incremental  51 -1  referer: https://www.example.net/
# ->   75   1  c5                indexed      69 --  accept-encoding: gzip, deflate, br, zstd
# ->   76   1  c4                indexed      68 --  accept-language: en-US,en;q=0.9
# ->   77   4  60 82 1c 01       incremental  32 -1  cookie: a=1
# ->   81   5  60 83 8e 01 0b    incremental  32 -1  cookie: b=22
# ->   86   6  7f 06 03 75 3d 30 incremental  69 -0  priority: u=0
# -> dynamic table of the request direction (nginx's decoder) after it: 22 entries, limit 4096
# ->   [  1] (s =  43) priority: u=0
# ->   [  2] (s =  42) cookie: b=22
# ->   [  3] (s =  41) cookie: a=1
# ->   [  4] (s =  63) referer: https://www.example.net/
# ->   [  5] (s =  51) sec-fetch-dest: style
# ->   [  6] (s =  53) sec-fetch-mode: no-cors
# ->   [  7] (s =  57) sec-fetch-site: same-origin
# ->   [  8] (s =  56) accept: text/css,*/*;q=0.1
# ->   [  9] (s =  46) priority: u=0, i
# ->   [ 10] (s =  61) accept-language: en-US,en;q=0.9
# ->   [ 11] (s =  70) accept-encoding: gzip, deflate, br, zstd
# ->   [ 12] (s =  54) sec-fetch-dest: document
# ->   [ 13] (s =  48) sec-fetch-user: ?1
# ->   [ 14] (s =  54) sec-fetch-mode: navigate
# ->   [ 15] (s =  50) sec-fetch-site: none
# ->   [ 16] (s = 183) accept: text/html,application/xhtml+xml,application/xml;q=0.9,image/jxl,image/avif,image/webp,image/apng,*/*;q=0.8,application/signed-exchange;v=b3;q=0.7
# ->   [ 17] (s = 151) user-agent: Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) HeadlessChrome/159.0.0.0 Safari/537.36
# ->   [ 18] (s =  58) upgrade-insecure-requests: 1
# ->   [ 19] (s =  57) sec-ch-ua-platform: "Linux"
# ->   [ 20] (s =  50) sec-ch-ua-mobile: ?0
# ->   [ 21] (s = 105) sec-ch-ua: "Google Chrome";v="159", "Not/A)Brand";v="8", "Chromium";v="159"
# ->   [ 22] (s =  57) :authority: www.example.net
# ->         Table size: 1450
# -> == response on stream 3, capture frame 37: field block 104 bytes
# ->  off len  bytes             kind        idx H   field
# ->    0   1  88                indexed       8 --  :status: 200
# ->    1  11  76 89 aa 63 55 .. incremental  54 -1  server: nginx/1.30.9
# ->   12  24  61 96 df 69 7e .. incremental  33 -1  date: Tue, 22 Dec 2026 09:22:11 GMT
# ->   36   8  5f 86 49 7c a5 .. incremental  31 -1  content-type: text/css
# ->   44   4  5c 02 31 37       incremental  28 -0  content-length: 17
# ->   48  24  6c 96 df 69 7e .. incremental  44 -1  last-modified: Tue, 22 Dec 2026 09:22:10 GMT
# ->   72  16  00 83 2a 47 37 .. without       - 11  etag: "6b2a4142-11"
# ->   88  16  00 89 19 08 5a .. without       - 11  accept-ranges: bytes
# -> dynamic table of the response direction (Chrome's decoder) after it: 0 entries, limit 0
# ->         Table size:   0
# -> == request /b.js, stream 5, capture frame 35: field block 38 bytes; HTTP/1.1 head computed from its fields: 531 bytes
# -> 0000  82 d3 87 04 84 62 35 fa 23 d0 ce d2 d1 53 03 2a  .....b5.#....S.*
# -> 0010  2f 2a c5 c4 7f 04 84 41 2c 35 69 c3 ca c9 c2 c1  /*.....A,5i.....
# -> 0020  7f 01 03 75 3d 31                                ...u=1
# ->  off len  bytes             kind        idx H   field
# ->    0   1  82                indexed       2 --  :method: GET
# ->    1   1  d3                indexed      83 --  :authority: www.example.net
# ->    2   1  87                indexed       7 --  :scheme: https
# ->    3   6  04 84 62 35 fa 23 without       4 -1  :path: /b.js
# ->    9   1  d0                indexed      80 --  sec-ch-ua-platform: "Linux"
# ->   10   1  ce                indexed      78 --  user-agent: Mozilla/5.0 (X11; Linux x86_64)...
# ->   11   1  d2                indexed      82 --  sec-ch-ua: "Google Chrome";v="159", "Not/A...
# ->   12   1  d1                indexed      81 --  sec-ch-ua-mobile: ?0
# ->   13   5  53 03 2a 2f 2a    incremental  19 -0  accept: */*
# ->   18   1  c5                indexed      69 --  sec-fetch-site: same-origin
# ->   19   1  c4                indexed      68 --  sec-fetch-mode: no-cors
# ->   20   7  7f 04 84 41 2c .. incremental  67 -1  sec-fetch-dest: script
# ->   27   1  c3                indexed      67 --  referer: https://www.example.net/
# ->   28   1  ca                indexed      74 --  accept-encoding: gzip, deflate, br, zstd
# ->   29   1  c9                indexed      73 --  accept-language: en-US,en;q=0.9
# ->   30   1  c2                indexed      66 --  cookie: a=1
# ->   31   1  c1                indexed      65 --  cookie: b=22
# ->   32   6  7f 01 03 75 3d 31 incremental  64 -0  priority: u=1
# -> dynamic table of the request direction (nginx's decoder) after it: 25 entries, limit 4096
# ->   [  1] (s =  43) priority: u=1
# ->   [  2] (s =  52) sec-fetch-dest: script
# ->   [  3] (s =  41) accept: */*
# ->   [  4] (s =  43) priority: u=0
# ->   [  5] (s =  42) cookie: b=22
# ->   [  6] (s =  41) cookie: a=1
# ->   [  7] (s =  63) referer: https://www.example.net/
# ->   [  8] (s =  51) sec-fetch-dest: style
# ->   [  9] (s =  53) sec-fetch-mode: no-cors
# ->   [ 10] (s =  57) sec-fetch-site: same-origin
# ->   [ 11] (s =  56) accept: text/css,*/*;q=0.1
# ->   [ 12] (s =  46) priority: u=0, i
# ->   [ 13] (s =  61) accept-language: en-US,en;q=0.9
# ->   [ 14] (s =  70) accept-encoding: gzip, deflate, br, zstd
# ->   [ 15] (s =  54) sec-fetch-dest: document
# ->   [ 16] (s =  48) sec-fetch-user: ?1
# ->   [ 17] (s =  54) sec-fetch-mode: navigate
# ->   [ 18] (s =  50) sec-fetch-site: none
# ->   [ 19] (s = 183) accept: text/html,application/xhtml+xml,application/xml;q=0.9,image/jxl,image/avif,image/webp,image/apng,*/*;q=0.8,application/signed-exchange;v=b3;q=0.7
# ->   [ 20] (s = 151) user-agent: Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) HeadlessChrome/159.0.0.0 Safari/537.36
# ->   [ 21] (s =  58) upgrade-insecure-requests: 1
# ->   [ 22] (s =  57) sec-ch-ua-platform: "Linux"
# ->   [ 23] (s =  50) sec-ch-ua-mobile: ?0
# ->   [ 24] (s = 105) sec-ch-ua: "Google Chrome";v="159", "Not/A)Brand";v="8", "Chromium";v="159"
# ->   [ 25] (s =  57) :authority: www.example.net
# ->         Table size: 1586
# -> == response on stream 5, capture frame 38: field block 115 bytes
# ->  off len  bytes             kind        idx H   field
# ->    0   1  88                indexed       8 --  :status: 200
# ->    1  11  76 89 aa 63 55 .. incremental  54 -1  server: nginx/1.30.9
# ->   12  24  61 96 df 69 7e .. incremental  33 -1  date: Tue, 22 Dec 2026 09:22:11 GMT
# ->   36  18  5f 90 1d 75 d0 .. incremental  31 -1  content-type: application/javascript
# ->   54   4  5c 02 35 35       incremental  28 -0  content-length: 55
# ->   58  24  6c 96 df 69 7e .. incremental  44 -1  last-modified: Tue, 22 Dec 2026 09:22:10 GMT
# ->   82  17  00 83 2a 47 37 .. without       - 11  etag: "6b2a4142-37"
# ->   99  16  00 89 19 08 5a .. without       - 11  accept-ranges: bytes
# -> dynamic table of the response direction (Chrome's decoder) after it: 0 entries, limit 0
# ->         Table size:   0
```

</details>

- **Request `/`** (455 byte). Ngoài `:method`, `:scheme` và `:path: /`, cả 14 field đều là literal có đánh index. Các field như `sec-ch-ua` và `sec-fetch-site` có tên mới: byte đầu `40`, rồi tên dạng chuỗi. Bảng của nginx có 14 entry và 1044 byte sau khối. Cùng request viết theo HTTP/1.1, dựng lại từ các field, dài 664 byte.
- **Response trên stream 1** (133 byte) mở đầu bằng `20`, cập nhật kích thước bảng động về 0. Decoder của Chrome cho chiều response bắt đầu với mức 65536 mà Chrome đã quảng bá ([spdy_session.cc dòng 1654-1659](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/spdy/spdy_session.cc#1654)). Sau lệnh `20`, mỗi literal có đánh index là một entry lớn hơn mức tối đa 0, nên bảng chỉ bị làm rỗng (mục 6.2). Ba response đều để bảng ở `0 entries`.
- **Request `/a.css`** (92 byte). Bảy field trỏ vào bảng động. `cb` = 75 là `:authority`, entry cũ nhất của 14 entry (61 + 14). Bốn literal lấy tên từ bảng động. Ví dụ `7f 06 88`: tiền tố 6 bit đầy cộng 6 là index 69, tên `sec-fetch-site` của request trước, rồi H 1 với 8 byte của `same-origin`. Hai mẩu cookie là `60 82 1c 01` và `60 83 8e 01 0b`: literal có đánh index trên tên `cookie` ở index 32.
- **Request `/b.js`** (38 byte). 14 trong 18 field chỉ tốn một byte: 2 field của bảng tĩnh và 12 field của bảng động, trong đó có hai mẩu cookie, `c2` = 66 và `c1` = 65.

<details>
<summary>Output</summary>

```bash
python3 real_chrome.py checks real_chrome.pcap real_chrome.keys real_chrome.nginx
# -> TLS connections that carry HTTP/2: 1
# -> Chrome SETTINGS, capture frame 18: HEADER_TABLE_SIZE=65536, ENABLE_PUSH=0, INITIAL_WINDOW_SIZE=6291456, MAX_HEADER_LIST_SIZE=262144
# -> nginx SETTINGS, capture frame 22: MAX_CONCURRENT_STREAMS=128, INITIAL_WINDOW_SIZE=65536, MAX_FRAME_SIZE=16777215
# -> decoder limits: request direction 4096, response direction 65536
# -> stream 1: :method indexed, :authority incremental, :scheme indexed, :path indexed; cookie fields: 0
# -> stream 3: :method indexed, :authority indexed, :scheme indexed, :path without; cookie fields: 2 [a=1 incremental 32] [b=22 incremental 32]
# -> stream 5: :method indexed, :authority indexed, :scheme indexed, :path without; cookie fields: 2 [a=1 indexed 66] [b=22 indexed 65]
# -> string literals in the request blocks: 36; H=1 exactly when the Huffman code is shorter than the raw string: 36
# -> response block on stream 1: size update [0], 10 fields, 5 with incremental indexing, the largest entry 74
# -> response block on stream 3: size update none, 8 fields, 5 with incremental indexing, the largest entry 74
# -> response block on stream 5: size update none, 8 fields, 5 with incremental indexing, the largest entry 74
# -> sharkd, per field (name, value, representation, index):
# -> fields compared: 80, equal: 80
# -> nginx debug log, SETTINGS, HEADERS and size update lines:
# ->   http2 send SETTINGS frame
# ->   http2 setting 1:65536
# ->   http2 setting 2:0
# ->   http2 setting 4:6291456
# ->   http2 setting 6:262144
# ->   http2 frame type:1 f:25 l:460 sid:1
# ->   http2 table size update: 0
# ->   http2 frame type:1 f:25 l:97 sid:3
# ->   http2 frame type:1 f:25 l:43 sid:5
# -> stream 1: indexes module [2, 1, 7, 4, 58, 19, 16, 17], nginx [2, 1, 7, 4, 58, 19, 16, 17], equal True
# ->   table after it: nginx 14 entries, size 4096 - free 3052 = 1044; module 14 entries, size 1044; same entries in the same order: True
# -> stream 3: indexes module [2, 75, 7, 4, 72, 70, 74, 73, 19, 69, 69, 68, 51, 69, 68, 32, 32, 69], nginx [2, 75, 7, 4, 72, 70, 74, 73, 19, 69, 69, 68, 51, 69, 68, 32, 32, 69], equal True
# ->   table after it: nginx 22 entries, size 4096 - free 2646 = 1450; module 22 entries, size 1450; same entries in the same order: True
# -> stream 5: indexes module [2, 83, 7, 4, 80, 78, 82, 81, 19, 69, 68, 67, 67, 74, 73, 66, 65, 64], nginx [2, 83, 7, 4, 80, 78, 82, 81, 19, 69, 68, 67, 67, 74, 73, 66, 65, 64], equal True
# ->   table after it: nginx 25 entries, size 4096 - free 2510 = 1586; module 25 entries, size 1586; same entries in the same order: True
```

</details>

Chế độ `checks` của Chrome xác nhận phần còn lại. Bảng của chiều request giữ mức 4096, vì nginx không gửi SETTINGS_HEADER_TABLE_SIZE. Chrome vì vậy không gửi lệnh cập nhật kích thước nào, và mọi khối request mở đầu bằng `82`. Cả 36 chuỗi literal trong ba khối request theo đúng quy tắc Huffman của mục 5.4. sharkd trùng module ở cả 80 field, kể cả lệnh cập nhật kích thước. Debug log của nginx ghi `http2 setting 1:65536` khi nhận SETTINGS của Chrome, và `http2 table size update: 0` khi ghi response đầu tiên. Index và bảng của nginx sau mỗi khối trùng module.

### 8.4. Bảng động qua ba request

Chương trình dưới đây lặp lại phép so module với sharkd của mục 8.1 và 8.3 trên cả hai capture trong một lần chạy. Phần mới là số field mà mỗi request lấy từ bảng động, và cách sharkd đọc khối request của curl lấy nhiều field từ bảng động nhất.

<details>
<summary>Code</summary>

```python
# Part 5: the module against sharkd over the captures of parts 2 and 4, one
# line per field where they differ and the counts; then, per request block,
# how many fields come from the dynamic table, and sharkd's view of the
# curl request block with the most fields from the dynamic table.
#   python3 real_cmp.py real_curl.pcap real_curl.keys 4096 \
#       real_chrome.pcap real_chrome.keys 65536
import sys
import real_lib as rl

best = None
args = sys.argv[1:]
for i in range(0, len(args), 3):
    pcap, keys, resp = args[i], args[i + 1], int(args[i + 2])
    sk = rl.shark(pcap, keys)
    conn = [c for c in rl.conns(sk).values()
            if c["c2s"].data.startswith(b"PRI * ")][0]
    done = rl.decode_all(conn, {"c2s": 4096, "s2c": resp})[0]
    print("== %s: %d HEADERS blocks" % (pcap, len(done)))
    for line in rl.shark_compare(sk, done):
        print("  " + line)
    for d, n, sid, block, recs in done:
        if d != "c2s":
            continue
        dyn = [r for r in recs if r["index"] and r["index"] >= 62]
        ind = [r for r in dyn if r["kind"] == "indexed"]
        print("  request frame %d stream %d: %d bytes, %d fields, %d indexed"
              " from the dynamic table, %d literals with a dynamic name" % (
                  n, sid, len(block), len(recs), len(ind),
                  len(dyn) - len(ind)))
        if "curl" in pcap and (best is None or len(ind) > best[2]):
            best = (sk, n, len(ind), pcap)
sk, n, k, pcap = best
print("sharkd's view of the curl request block with the most fields from"
      " the dynamic table, %s frame %d:" % (pcap, n))
for name, value, kind, index in rl.shark_fields(sk, n)[0]:
    print("  %-14s %-12s %-6s %s" % (name, kind, index, rl.short(value)))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 real_cmp.py real_curl.pcap real_curl.keys 4096 real_chrome.pcap real_chrome.keys 65536
# -> == real_curl.pcap: 6 HEADERS blocks
# ->   fields compared: 48, equal: 48
# ->   request frame 12 stream 1: 59 bytes, 8 fields, 0 indexed from the dynamic table, 0 literals with a dynamic name
# ->   request frame 19 stream 3: 38 bytes, 8 fields, 3 indexed from the dynamic table, 0 literals with a dynamic name
# ->   request frame 22 stream 5: 38 bytes, 8 fields, 3 indexed from the dynamic table, 0 literals with a dynamic name
# -> == real_chrome.pcap: 6 HEADERS blocks
# ->   fields compared: 80, equal: 80
# ->   request frame 19 stream 1: 455 bytes, 17 fields, 0 indexed from the dynamic table, 0 literals with a dynamic name
# ->   request frame 34 stream 3: 92 bytes, 18 fields, 7 indexed from the dynamic table, 4 literals with a dynamic name
# ->   request frame 35 stream 5: 38 bytes, 18 fields, 12 indexed from the dynamic table, 2 literals with a dynamic name
# -> sharkd's view of the curl request block with the most fields from the dynamic table, real_curl.pcap frame 19:
# ->   :method        indexed      2      GET
# ->   :path          without      4      /a.css
# ->   :scheme        indexed      7      https
# ->   :authority     indexed      64     www.example.net
# ->   authorization  never        23     Basic YWxpY2U6czNjcmV0
# ->   user-agent     indexed      63     curl/7.81.0
# ->   accept         indexed      62     */*
# ->   cookie         never        32     id=42
```

</details>

Không field nào khác nhau: 48 trên 48 với curl, 80 trên 80 với Chrome. Request đầu của mỗi kết nối không lấy gì từ bảng động, vì bảng còn rỗng. curl lấy 3 field ở mỗi request sau. Chrome lấy 7 field rồi 12 field, cộng 4 rồi 2 literal có tên lấy từ bảng động. Phần cuối của Output là các field mà sharkd đọc được trong gói 19 của capture curl.

Hình dưới đây vẽ đúng các field đó trong cửa sổ Wireshark: request 2, gói 19 của capture, giải mã bằng key log của curl. Khung dưới là cây dissect của frame HEADERS, mỗi dòng `Header` là một field. Mỗi ô vàng đánh dấu một dòng mà mục 8.1 nhắc tới. Ba ô `Index` cho thấy `:authority`, `user-agent` và `accept` trỏ vào index 64, 63 và 62 của bảng động. Hai ô `Representation` cho thấy `authorization` và `cookie` là literal không bao giờ đánh index.

<p align="center">
  <img src="images/wireshark_curl_hpack.svg" alt="Wireshark giải mã frame HEADERS của request 2 của curl: ba field một byte trỏ vào index 64, 63 và 62 của bảng động, authorization và cookie là literal không bao giờ đánh index">
</p>

### 8.5. Khác biệt giữa các lần chạy

Các khối request không chứa field nào đổi theo thời gian: mười lần chạy của Chrome cho cùng 455, 92 và 38 byte. Khối response có ba field đổi giữa các lần chạy. `date` đổi mỗi giây. `last-modified` và `etag` mang thời điểm sửa file, và lab ghi lại file mỗi lần chạy. `etag` của nginx ghép thời điểm đó với kích thước file, cả hai viết bằng hex. Giá trị đổi, còn độ dài Huffman đổi nhiều nhất một byte: trong ngày chạy lab, `date` luôn dài 22 byte, còn `etag` dài 10 hay 11 byte. Phần đổi là chữ số và chữ hex, mỗi ký tự có mã Huffman 5 hay 6 bit (dòng đầu của Output). Chương trình dưới đây đếm độ dài Huffman của các giá trị đó qua mọi giây của ngày chạy lab và của cả năm 2026. Nó cũng tính độ dài của mỗi khối response trong capture của mục 8.1 và mục 8.3 khi chỉ một field đổi. [2.md mục 5.5](../2.md#55-continuation) đo cùng hiệu ứng với các file của lab HTTP/2.

<details>
<summary>Code</summary>

```python
# Run-to-run variation: the Huffman length of nginx's date and
# last-modified values (IMF-fixdate, 29 characters) and of its etag
# ("<mtime hex>-<size hex>" in quotes, for the file sizes of parts 2 and 4)
# over every second of 2026-12-22 and of 2026, and the length of each
# captured response block of parts 2 and 4 when only its date, or only the
# mtime in its etag, changes. A Huffman string is the sum of the code
# lengths of its characters, padded to whole bytes (RFC 7541 section 5.2).
#   python3 real_dates.py real_curl.pcap real_curl.keys \
#       real_chrome.pcap real_chrome.keys
import calendar
import collections
import sys
import time
import hpack_codec as hp
import real_lib as rl


def fmt(t):
    return time.strftime("%a, %d %b %Y %H:%M:%S GMT", time.gmtime(t))


def nbits(s):
    return sum(hp.codes[ord(c)][1] for c in s)


def show(what, bits):
    c = collections.Counter((b + 7) // 8 for b in bits.elements())
    print("%s: %d values, %d-%d bits, Huffman length %s" % (
        what, sum(bits.values()), min(bits), max(bits), ", ".join(
            "%d bytes x%d" % kv for kv in sorted(c.items()))))


start = calendar.timegm((2026, 1, 1, 0, 0, 0))
day = calendar.timegm((2026, 12, 22, 0, 0, 0))
end = calendar.timegm((2027, 1, 1, 0, 0, 0))
print("code length in bits: %s" % " ".join(
    "%s=%d" % (c, hp.codes[ord(c)][1]) for c in "0123456789abcdef"))

hms = collections.Counter(nbits(fmt(s)[17:25]) for s in range(86400))
date = collections.Counter()
days = collections.Counter()
for d in range(start, end, 86400):
    rest = nbits(fmt(d)[:17] + fmt(d)[25:])
    for b, k in hms.items():
        date[rest + b] += k
    lens = sorted({(rest + b + 7) // 8 for b in hms})
    days["/".join(map(str, lens))] += 1
    if d == day:
        print("2026-12-22: %d bits without the time; the time adds %d-%d;"
              " Huffman length %s bytes" % (rest, min(hms), max(hms),
                                            "/".join(map(str, lens))))
show("date, every second of 2026", date)
print("days of 2026 by the date lengths their seconds give: %s" % ", ".join(
    "%s bytes x%d" % kv for kv in sorted(days.items())))

low = collections.Counter(nbits("%03x" % v) for v in range(4096))
for size in (0x6, 0xb, 0x11, 0x37, 0x86):
    for first, last, what in ((day, day + 86400, "2026-12-22"),
                              (start, end, "2026")):
        etag = collections.Counter()
        tail = nbits('-%x"' % size)
        for top in range(first >> 12, (last >> 12) + 1):
            lo, hi = max(first, top << 12), min(last, (top + 1) << 12)
            if lo == top << 12 and hi == (top + 1) << 12:
                head = nbits('"%05x' % top) + tail
                for b, k in low.items():
                    etag[head + b] += k
            else:
                for t in range(lo, hi):
                    etag[nbits('"%x' % t) + tail] += 1
        show("etag of a %d-byte file, every mtime of %s" % (size, what),
             etag)

for pcap, keys in zip(sys.argv[1::2], sys.argv[2::2]):
    print("== " + pcap)
    sk = rl.shark(pcap, keys)
    conn = [c for c in rl.conns(sk).values()
            if c["c2s"].data.startswith(b"PRI * ")][0]
    for d, n, sid, block, recs in rl.decode_all(conn, {"c2s": 4096,
                                                       "s2c": 4096})[0]:
        if d != "s2c":
            continue
        size = int([r for r in recs
                    if r.get("name") == "content-length"][0]["value"])
        for name in ("date", "etag"):
            r = [r for r in recs if r.get("name") == name][0]
            sizes = collections.Counter()
            for t in range(day, day + 86400):
                if name == "date":
                    rep = bytes([0x40 | r["index"]]) + hp.put_str(
                        fmt(t).encode())
                else:
                    rep = b"\x00" + hp.put_str(b"etag") + hp.put_str(
                        ('"%x-%x"' % (t, size)).encode())
                sizes[len(block) - r["len"] + len(rep)] += 1
            print("frame %d stream %d: %d bytes, %s %s (%d bytes); only the %s"
                  " changed over every second of 2026-12-22: %s" % (
                      n, sid, len(block), name, r["value"], r["len"], name,
                      ", ".join("%d bytes x%d" % kv for kv in sorted(
                          sizes.items()))))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 real_dates.py real_curl.pcap real_curl.keys real_chrome.pcap real_chrome.keys
# -> code length in bits: 0=5 1=5 2=5 3=6 4=6 5=6 6=6 7=6 8=6 9=6 a=5 b=6 c=5 d=6 e=5 f=6
# -> 2026-12-22: 125 bits without the time; the time adds 44-49; Huffman length 22 bytes
# -> date, every second of 2026: 31536000 values, 168-178 bits, Huffman length 21 bytes x1458, 22 bytes x30126303, 23 bytes x1408239
# -> days of 2026 by the date lengths their seconds give: 21/22 bytes x2, 22 bytes x240, 22/23 bytes x123
# -> etag of a 6-byte file, every mtime of 2026-12-22: 86400 values, 74-79 bits, Huffman length 10 bytes x86400
# -> etag of a 6-byte file, every mtime of 2026: 31536000 values, 73-80 bits, Huffman length 10 bytes x31536000
# -> etag of a 11-byte file, every mtime of 2026-12-22: 86400 values, 74-79 bits, Huffman length 10 bytes x86400
# -> etag of a 11-byte file, every mtime of 2026: 31536000 values, 73-80 bits, Huffman length 10 bytes x31536000
# -> etag of a 17-byte file, every mtime of 2026-12-22: 86400 values, 78-83 bits, Huffman length 10 bytes x35856, 11 bytes x50544
# -> etag of a 17-byte file, every mtime of 2026: 31536000 values, 77-84 bits, Huffman length 10 bytes x9090954, 11 bytes x22445046
# -> etag of a 55-byte file, every mtime of 2026-12-22: 86400 values, 80-85 bits, Huffman length 10 bytes x1296, 11 bytes x85104
# -> etag of a 55-byte file, every mtime of 2026: 31536000 values, 79-86 bits, Huffman length 10 bytes x559872, 11 bytes x30976128
# -> etag of a 134-byte file, every mtime of 2026-12-22: 86400 values, 80-85 bits, Huffman length 10 bytes x1296, 11 bytes x85104
# -> etag of a 134-byte file, every mtime of 2026: 31536000 values, 79-86 bits, Huffman length 10 bytes x559872, 11 bytes x30976128
# -> == real_curl.pcap
# -> frame 16 stream 1: 104 bytes, date Tue, 22 Dec 2026 09:22:03 GMT (24 bytes); only the date changed over every second of 2026-12-22: 104 bytes x86400
# -> frame 16 stream 1: 104 bytes, etag "6b2a413a-6" (16 bytes); only the etag changed over every second of 2026-12-22: 104 bytes x86400
# -> frame 21 stream 3: 104 bytes, date Tue, 22 Dec 2026 09:22:03 GMT (24 bytes); only the date changed over every second of 2026-12-22: 104 bytes x86400
# -> frame 21 stream 3: 104 bytes, etag "6b2a413a-11" (16 bytes); only the etag changed over every second of 2026-12-22: 104 bytes x35856, 105 bytes x50544
# -> frame 23 stream 5: 114 bytes, date Tue, 22 Dec 2026 09:22:03 GMT (24 bytes); only the date changed over every second of 2026-12-22: 114 bytes x86400
# -> frame 23 stream 5: 114 bytes, etag "6b2a413a-b" (16 bytes); only the etag changed over every second of 2026-12-22: 114 bytes x86400
# -> == real_chrome.pcap
# -> frame 32 stream 1: 133 bytes, date Tue, 22 Dec 2026 09:22:10 GMT (24 bytes); only the date changed over every second of 2026-12-22: 133 bytes x86400
# -> frame 32 stream 1: 133 bytes, etag "6b2a4142-86" (17 bytes); only the etag changed over every second of 2026-12-22: 132 bytes x1296, 133 bytes x85104
# -> frame 37 stream 3: 104 bytes, date Tue, 22 Dec 2026 09:22:11 GMT (24 bytes); only the date changed over every second of 2026-12-22: 104 bytes x86400
# -> frame 37 stream 3: 104 bytes, etag "6b2a4142-11" (16 bytes); only the etag changed over every second of 2026-12-22: 104 bytes x35856, 105 bytes x50544
# -> frame 38 stream 5: 115 bytes, date Tue, 22 Dec 2026 09:22:11 GMT (24 bytes); only the date changed over every second of 2026-12-22: 115 bytes x86400
# -> frame 38 stream 5: 115 bytes, etag "6b2a4142-37" (17 bytes); only the etag changed over every second of 2026-12-22: 114 bytes x1296, 115 bytes x85104
```

</details>

- **`date` và `last-modified`**. Mọi giây của 2026-12-22 cho giá trị Huffman 22 byte (dòng `2026-12-22` của Output). Qua cả năm 2026, độ dài là 21, 22 hay 23 byte, tùy ngày. Chạy lab vào ngày khác có thể làm mỗi field ngày dài hơn hay ngắn hơn một byte.
- **`etag`**. Với file 6 và 11 byte, `etag` dài 10 byte ở mọi giây của 2026-12-22. Với file 17 byte (`/a.css`, kích thước `11` trong hex), nó dài 10 byte ở 35856 giây và 11 byte ở 50544 giây. Với file 55 và 134 byte, nó dài 10 byte ở 1296 giây và 11 byte ở 85104 giây.
- **Khối response trong hai capture**. Chỉ `etag` làm khối đổi độ dài, còn `date` cho cùng độ dài ở mọi giây. Khối 104 byte của `/a.css` dài 105 byte ở 50544 giây của ngày, ở cả mục 8.1 lẫn mục 8.3. Ở mục 8.3, khối 115 byte của `/b.js` (file 55 byte) và khối 133 byte của trang (file 134 byte) ngắn đi một byte ở 1296 giây.
- **Bảng động không đổi theo**. Kích thước entry tính trên chuỗi đã giải mã (mục 6.2), nên số entry, kích thước bảng và điểm eviction ở mục 8.2 không phụ thuộc vào độ dài Huffman.

Ngoài các giá trị đó, port, số thứ tự gói trong capture và kích thước record TLS cũng có thể khác giữa các lần chạy. Không Output nào phụ thuộc vào port. Số thứ tự gói in trong Output là của capture lần chạy này.

## 9. Giới hạn và ca lỗi

### 9.1. Lỗi giải mã theo RFC 7541

Mỗi quy tắc "MUST be treated as a decoding error" của RFC 7541 là một phép kiểm trong decoder của module. Chương trình dưới đây dựng một khối field cho mỗi quy tắc, giải mã trên một decoder mới với mức tối đa 4096, và đặt một ca hợp lệ cạnh ca lỗi. Hai ca cuối cho thấy eviction khi kích thước giảm và khi entry lớn hơn bảng.

<details>
<summary>Code</summary>

```python
# vec_errors.py - decoding errors and dynamic table edge cases of
# hpack_codec.decoder: crafted field blocks (several blocks on one decoder
# are separated by a space), a valid control case next to each rule.
#   python3 vec_errors.py
import hpack_codec as hc

cases = [
    ("indexed, index 2 (control)", "82"),
    ("indexed, index 0", "80"),
    ("indexed, index 62, dynamic table empty", "be"),
    ("abc: d incremental, index 62 (control)", "40036162630164be"),
    ("abc: d incremental, index 63", "40036162630164bf"),
    ("size update 4096 at the start (control)", "3fe11f82"),
    ("size update 4097 > limit 4096", "3fe21f82"),
    ("two size updates at the start (control)", "203fe11f82"),
    ("size update after a field", "8220"),
    ("integer truncated", "ff"),
    ("string truncated", "0005616263"),
    ("Huffman value, padding 110", "4003616263811e"),
    ("abc: d, next block size update 0 (evicts)", "40036162630164 20"),
    ("size update 40, entry 36, entry 45 > 40",
     "3f09400361626301644003616263" + "0a" + "64" * 10),
]
errors = 0
for name, blocks in cases:
    dec = hc.decoder()
    print("%-42s %s" % (name, blocks))
    for block in blocks.split():
        try:
            recs = dec.decode(bytes.fromhex(block))
        except hc.hpack_error as e:
            errors += 1
            print("    error: %s" % e)
            continue
        for r in recs:
            what = "%s: %s" % (r["name"], r["value"])
            if r["kind"] == "size_update":
                what = str(r["new_size"])
            print("    ok: %s %s; table %d -> %d, evicted %d"
                  % (r["kind"], what, r["before"], r["after"],
                     len(r["evicted"])))
print("cases %d, decoding errors %d" % (len(cases), errors))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 vec_errors.py
# -> indexed, index 2 (control)                 82
# ->     ok: indexed :method: GET; table 0 -> 0, evicted 0
# -> indexed, index 0                           80
# ->     error: 6.1: The index value of 0 is not used. It MUST be treated as a decoding error ...
# -> indexed, index 62, dynamic table empty     be
# ->     error: 2.3.3: index 62: Indices strictly greater than the sum of the lengths of both tables MUST be treated as a decoding error.
# -> abc: d incremental, index 62 (control)     40036162630164be
# ->     ok: incremental abc: d; table 0 -> 36, evicted 0
# ->     ok: indexed abc: d; table 36 -> 36, evicted 0
# -> abc: d incremental, index 63               40036162630164bf
# ->     error: 2.3.3: index 63: Indices strictly greater than the sum of the lengths of both tables MUST be treated as a decoding error.
# -> size update 4096 at the start (control)    3fe11f82
# ->     ok: size_update 4096; table 0 -> 0, evicted 0
# ->     ok: indexed :method: GET; table 0 -> 0, evicted 0
# -> size update 4097 > limit 4096              3fe21f82
# ->     error: 6.3: size 4097 > limit 4096: A value that exceeds this limit MUST be treated as a decoding error.
# -> two size updates at the start (control)    203fe11f82
# ->     ok: size_update 0; table 0 -> 0, evicted 0
# ->     ok: size_update 4096; table 0 -> 0, evicted 0
# ->     ok: indexed :method: GET; table 0 -> 0, evicted 0
# -> size update after a field                  8220
# ->     error: 4.2: size update after a field: This dynamic table size update MUST occur at the beginning of the first header block following the change to the dynamic table size.
# -> integer truncated                          ff
# ->     error: 5.1: integer truncated: one more octet announced, none left
# -> string truncated                           0005616263
# ->     error: 5.2: string truncated: length 5, 3 octets left
# -> Huffman value, padding 110                 4003616263811e
# ->     error: 5.2: A padding not corresponding to the most significant bits of the code for the EOS symbol MUST be treated as a decoding error.
# -> abc: d, next block size update 0 (evicts)  40036162630164 20
# ->     ok: incremental abc: d; table 0 -> 36, evicted 0
# ->     ok: size_update 0; table 36 -> 0, evicted 1
# -> size update 40, entry 36, entry 45 > 40    3f094003616263016440036162630a64646464646464646464
# ->     ok: size_update 40; table 0 -> 0, evicted 0
# ->     ok: incremental abc: d; table 0 -> 36, evicted 0
# ->     ok: incremental abc: dddddddddd; table 36 -> 0, evicted 1
# -> cases 14, decoding errors 8
```

</details>

- **Index**. `80` là index 0 (RFC 7541 mục 6.1). `be` trên bảng rỗng là index 62, lớn hơn 61 + 0 (RFC 7541 mục 2.3.3). Sau một lần thêm `abc: d` (3 + 1 + 32 = 36 byte), `be` hợp lệ còn `bf` là lỗi.
- **Kích thước**. `3f e1 1f` là 4096, bằng mức tối đa, nên hợp lệ. `3f e2 1f` là 4097, lớn hơn mức tối đa (RFC 7541 mục 6.3). Hai lệnh 0 rồi 4096 ở đầu khối hợp lệ. `82 20`, lệnh nằm sau một field, bị module từ chối theo quy tắc chỗ đứng của RFC 7541 mục 4.2. Đây là cách đọc chặt mà nghttp2 và QUICHE cũng dùng, còn nginx thì không (mục 6.4).
- **Dữ liệu bị cắt**. `ff` báo còn byte nối tiếp nhưng khối đã hết (RFC 7541 mục 5.1). `00 05 abc` khai báo tên 5 byte nhưng chỉ còn 3 byte.
- **Huffman**. `81 1e` là chuỗi Huffman một byte: mã của `a` (`00011`) và padding `110` có một bit 0 (mục 5.3).
- **Eviction**. Lệnh `20` ở khối sau đẩy entry 36 byte ra (`evicted 1`). Với mức tối đa 40 (`3f 09`), `abc: d` (36 byte) vừa bảng, còn `abc: dddddddddd` (45 byte) làm rỗng bảng mà không gây lỗi.

Dòng cuối đếm 14 ca, trong đó 8 ca là lỗi giải mã.

### 9.2. Các ca lỗi gửi tới nginx

Chương trình dưới đây gửi 24 khối, mỗi khối trên một kết nối riêng. Mỗi khối mở đầu bằng `82 86 84` và `:authority` dạng literal không đánh index, rồi tới các byte của ca, từ offset 20. Riêng `size_4` và `size_5` đặt lệnh cập nhật kích thước ở đầu khối. Các ca chia thành bốn nhóm: nhóm E là lỗi index, nhóm F là giới hạn số nguyên, nhóm G là chuỗi Huffman, nhóm H là khối dừng giữa một cách biểu diễn. Với các ca Huffman, chương trình in từng mã và từng bit padding. Cuối Output là bảng tổng hợp: kết luận của module, câu trả lời của nginx, dòng `[info]` của nginx và lớp của ca.

<details>
<summary>Code (dec_err.py)</summary>

```python
# dec_err.py - parts E to H: one crafted field block per connection to nginx.
# E index errors, F integer limits, G Huffman strings, H blocks that end
# inside a representation. Every block starts with GET (82 86 84) and
# :authority as a literal without indexing; the hand-made bytes follow.
# Ends with a summary: the module's verdict, nginx's answer, its log line.
#   (in the lab) ip netns exec laptop python3 dec_err.py
import re
import dec_common as dc
import hpack_codec as hc

P = hc.encoder().encode(dc.GET + [(':authority', dc.HOST, 'without')], huff=False)
UA = hc.put_int(58, 4)                        # literal without indexing, name user-agent
LONG = ('h2raw ' * 22)[:128]


def bits(code):
    return format(code[0], '0%db' % code[1])


def layout(syms, pad):                        # Huffman string from (label, bits) and padding
    s = ''.join(b for _, b in syms) + pad
    print('  ' + ' '.join('%s=%s' % x for x in syms) + ' pad=' + (pad or '(none)'))
    print('  %d code bits + %d padding bits = %d octets: %s' % (
        len(s) - len(pad), len(pad), len(s) // 8,
        ' '.join(s[i:i + 8] for i in range(0, len(s), 8))))
    return int(s, 2).to_bytes(len(s) // 8, 'big')


def huff(text, pad=None, eos_at=None):
    syms = [(chr(ch), bits(hc.codes[ch])) for ch in text.encode()]
    if eos_at is not None:
        syms.insert(eos_at, ('EOS', bits(hc.codes[hc.EOS])))
    n = sum(len(b) for _, b in syms)
    if pad is None:
        pad = '1' * (-n % 8)
    data = layout(syms, pad)
    if eos_at is None and pad == '1' * (-n % 8):
        print('  equal to huff_encode(%r): %s' % (text, data == hc.huff_encode(text.encode())))
    return hc.put_int(len(data), 7, 0x80) + data


print('integer limit: NGX_HTTP_V2_INT_OCTETS = 4 octets, the prefix octet included')
for n in (7, 6, 5, 4):
    top = (1 << n) - 1 + (1 << 21) - 1
    print('  %d-bit prefix: largest accepted %d = %s (%d octets); %d = %s (%d octets)'
          % (n, top, hc.put_int(top, n).hex(' '), len(hc.put_int(top, n)), top + 1,
             hc.put_int(top + 1, n).hex(' '), len(hc.put_int(top + 1, n))))

CASES = [
    ('E', 'idx0', P + bytes([0x80]), '80 = indexed header field 0'),
    ('E', 'idx62', P + hc.put_int(62, 7, 0x80), 'be = indexed header field 62, empty table'),
    ('E', 'name62', P + hc.put_int(62, 6, 0x40) + hc.put_str(b'7f3a', False),
     '7e = literal with incremental indexing, name index 62, empty table'),
    ('F', 'idx_max', P + hc.put_int((1 << 21) + 126, 7, 0x80),
     'indexed header field 2097278 in 4 octets'),
    ('F', 'idx_over', P + hc.put_int((1 << 21) + 127, 7, 0x80),
     'indexed header field 2097279 in 5 octets'),
    ('F', 'name_4', P + bytes.fromhex('0f ab 80 00') + hc.put_str(b'h2raw', False),
     '0f ab 80 00 = name index 15 + 43 + 0 + 0 = 58 in 4 octets; minimal: 0f 2b'),
    ('F', 'name_5', P + bytes.fromhex('0f ab 80 80 00') + hc.put_str(b'h2raw', False),
     '0f ab 80 80 00 = name index 58 in 5 octets'),
    ('F', 'size_4', bytes.fromhex('3f e1 9f 00') + P,
     '3f e1 9f 00 = size update 31 + 97 + 31 * 128 + 0 = 4096 in 4 octets; minimal: 3f e1 1f'),
    ('F', 'size_5', bytes.fromhex('3f e1 9f 80 00') + P,
     '3f e1 9f 80 00 = size update 4096 in 5 octets'),
    ('F', 'len_4', P + UA + bytes.fromhex('7f 81 80 00') + LONG.encode(),
     '7f 81 80 00 = string length 127 + 1 + 0 + 0 = 128 in 4 octets; minimal: 7f 01'),
    ('F', 'len_5', P + UA + bytes.fromhex('7f 81 80 80 00') + LONG.encode(),
     '7f 81 80 80 00 = string length 128 in 5 octets'),
    ('G', 'huff_ok', lambda: P + UA + huff('h2raw/1.0'), 'none: huff_encode, 5 padding bits'),
    ('G', 'huff_pad7', lambda: P + UA + huff('lab'), 'none: huff_encode, 7 padding bits'),
    ('G', 'huff_pad8', lambda: P + UA + huff('h2raw/1', pad='1' * 8),
     'padding of 8 one bits (octet ff) after 40 code bits'),
    ('G', 'huff_pad29', lambda: P + UA + huff('h2raw/1.0', pad='1' * 29),
     'padding of 29 one bits after 51 code bits'),
    ('G', 'huff_pad0', lambda: P + UA + huff('h2raw/1.0', pad='11110'),
     'last padding bit changed from 1 to 0'),
    ('G', 'huff_eos', lambda: P + UA + huff('hr', eos_at=1),
     'the 30-bit EOS code between h and r'),
    ('H', 'cut_index', P + bytes.fromhex('ff'), 'ff = indexed header field, 7-bit prefix full, block ends'),
    ('H', 'cut_index4', P + bytes.fromhex('ff 80 80 80'),
     'ff 80 80 80 = 4 octets, the last with its continuation bit, block ends'),
    ('H', 'cut_name', P + UA, '0f 2b = literal, name user-agent, block ends before the value'),
    ('H', 'cut_len', P + UA + bytes.fromhex('7f'), '7f = value length, 7-bit prefix full, block ends'),
    ('H', 'cut_value', P + UA + bytes.fromhex('05') + b'h2r', '05 = value length 5, 3 octets follow'),
    ('H', 'cut_huff', P + UA + hc.put_int(7, 7, 0x80) + hc.huff_encode(b'h2raw/1.0')[:3],
     '87 = Huffman value length 7, 3 octets follow'),
    ('H', 'cut_newname', P + bytes.fromhex('00') + hc.put_str(b'x-trace', False),
     '00 07 x-trace = literal with a new name, block ends before the value'),
]

rows = []
for part, name, block, note in CASES:
    print()
    if callable(block):
        print('== %s %s: Huffman bit layout' % (part, name))
        block = block()
    c = dc.conn(quiet=True, only=dc.NOGET)
    got = c.step('%s %s' % (part, name), block, note=note)
    c.close()
    last = got[-1] if got else None
    if last and last.name == 'GOAWAY':
        answer = 'GOAWAY ' + dc.h2raw.error_name(last.code)
    elif last:
        heads = [f for f in got if f.name == 'HEADERS']
        answer = ':status ' + dict(heads[0].fields).get(':status')
    else:
        answer = 'nothing'
    info = c.info[0][len('[info] client sent '):].split(' while ')[0] if c.info else '-'
    valid = c.verdict == 'valid'
    rule = 'valid' if valid else 'error ' + re.match(r'.*section (\S+):', c.verdict).group(1)
    if valid and answer.startswith(':status'):
        cls = 'valid, accepted'
    elif valid:
        cls = "valid; nginx's own limit"
    elif answer == 'GOAWAY COMPRESSION_ERROR':
        cls = 'decoding error, COMPRESSION_ERROR'
    elif answer.startswith('GOAWAY'):
        cls = 'decoding error, other code'
    else:
        cls = 'decoding error accepted'
    rows.append((part, name, rule, answer, info, cls))

print()
print('summary: %d cases' % len(rows))
for r in rows:
    print('%s %-11s %-11s %-26s %-46s %s' % r)
for what, i in (('module', 2), ('nginx', 3), ('class', 5)):
    counts = {}
    for r in rows:
        counts[r[i]] = counts.get(r[i], 0) + 1
    print('%s: %s' % (what, ', '.join('%s %d' % kv for kv in sorted(counts.items()))))
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash dec_lab.sh dec_err.py
# -> integer limit: NGX_HTTP_V2_INT_OCTETS = 4 octets, the prefix octet included
# ->   7-bit prefix: largest accepted 2097278 = 7f ff ff 7f (4 octets); 2097279 = 7f 80 80 80 01 (5 octets)
# ->   6-bit prefix: largest accepted 2097214 = 3f ff ff 7f (4 octets); 2097215 = 3f 80 80 80 01 (5 octets)
# ->   5-bit prefix: largest accepted 2097182 = 1f ff ff 7f (4 octets); 2097183 = 1f 80 80 80 01 (5 octets)
# ->   4-bit prefix: largest accepted 2097166 = 0f ff ff 7f (4 octets); 2097167 = 0f 80 80 80 01 (5 octets)
# -> 
# -> == E idx0
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 80                                   .net.
# ->   hand-made: 80 = indexed header field 0
# ->   check: index = from 1 up to 61 + entries; name = name index 0 or as index; lengths = strings end inside the block; add = entry added
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20     decoding error
# -> module: decoding error, RFC 7541 section 6.1: The index value of 0 is not used. It MUST be treated as a decoding error ...
# -> -> HEADERS[1] 21 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: 5 of 11 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [info] client sent invalid hpack table index 0 while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 9
# -> 
# -> == E idx62
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 be                                   .net.
# ->   hand-made: be = indexed header field 62, empty table
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20     decoding error
# -> module: decoding error, RFC 7541 section 2.3.3: index 62: Indices strictly greater than the sum of the lengths of both tables MUST be treated as a decoding error.
# -> -> HEADERS[1] 21 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: 6 of 12 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed header: 62
# -> log: [info] client sent out of bound hpack table index: 0 while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 9
# -> 
# -> == E name62
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 7e 04 37 66 33 61                    .net~.7f3a
# ->   hand-made: 7e = literal with incremental indexing, name index 62, empty table
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20     decoding error
# -> module: decoding error, RFC 7541 section 2.3.3: index 62: Indices strictly greater than the sum of the lengths of both tables MUST be treated as a decoding error.
# -> -> HEADERS[1] 26 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: 6 of 12 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed name: 62
# -> log: [info] client sent out of bound hpack table index: 0 while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 9
# -> 
# -> == F idx_max
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 ff ff ff 7f                          .net....
# ->   hand-made: indexed header field 2097278 in 4 octets
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20     decoding error
# -> module: decoding error, RFC 7541 section 2.3.3: index 2097278: Indices strictly greater than the sum of the lengths of both tables MUST be treated as a decoding error.
# -> -> HEADERS[1] 24 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: 6 of 12 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed header: 2097278
# -> log: [info] client sent out of bound hpack table index: 2097216 while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 9
# -> 
# -> == F idx_over
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 ff 80 80 80 01                       .net.....
# ->   hand-made: indexed header field 2097279 in 5 octets
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20     decoding error
# -> module: decoding error, RFC 7541 section 2.3.3: index 2097279: Indices strictly greater than the sum of the lengths of both tables MUST be treated as a decoding error.
# -> -> HEADERS[1] 25 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: 5 of 11 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [info] client sent header block with too long header index value while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 9
# -> 
# -> == F name_4
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 0f ab 80 00 05 68 32 72 61 77        .net.....h2raw
# ->   hand-made: 0f ab 80 00 = name index 15 + 43 + 0 + 0 = 58 in 4 octets; minimal: 0f 2b
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20  10 without         58  -0  user-agent: h2raw                       name, lengths
# -> module: valid
# -> -> HEADERS[1] 30 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- HEADERS[1] 57 END_HEADERS :status=200
# -> <- DATA[1] 6 END_STREAM
# -> log: 6 of 12 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed name: 58
# -> log: [debug] http2 raw string, len:5
# -> log: [debug] http2 header: "user-agent: h2raw"
# -> 
# -> == F name_5
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 0f ab 80 80 00 05 68 32 72 61 77     .net......h2raw
# ->   hand-made: 0f ab 80 80 00 = name index 58 in 5 octets
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20  11 without         58  -0  user-agent: h2raw                       name, lengths
# -> module: valid
# -> -> HEADERS[1] 31 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: 5 of 11 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [info] client sent header block with too long header index value while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 9
# -> 
# -> == F size_4
# -> 0000  3f e1 9f 00 82 86 84 01 0f 77 77 77 2e 65 78 61  ?........www.exa
# -> 0010  6d 70 6c 65 2e 6e 65 74                          mple.net
# ->   hand-made: 3f e1 9f 00 = size update 31 + 97 + 31 * 128 + 0 = 4096 in 4 octets; minimal: 3f e1 1f
# ->   off len kind         index  H   field                                   check
# ->     0   4 size_update      -  -   new size 4096                           size <= 4096
# ->     4   1 indexed          2  --  :method: GET                            index
# ->     5   1 indexed          6  --  :scheme: http                           index
# ->     6   1 indexed          4  --  :path: /                                index
# ->     7  17 without          1  -0  :authority: www.example.net             name, lengths
# -> module: valid
# -> -> HEADERS[1] 24 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- HEADERS[1] 57 END_HEADERS :status=200
# -> <- DATA[1] 6 END_STREAM
# -> log: 4 of 10 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 new hpack table size: 4096 was:0
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> 
# -> == F size_5
# -> 0000  3f e1 9f 80 00 82 86 84 01 0f 77 77 77 2e 65 78  ?.........www.ex
# -> 0010  61 6d 70 6c 65 2e 6e 65 74                       ample.net
# ->   hand-made: 3f e1 9f 80 00 = size update 4096 in 5 octets
# ->   off len kind         index  H   field                                   check
# ->     0   5 size_update      -  -   new size 4096                           size <= 4096
# ->     5   1 indexed          2  --  :method: GET                            index
# ->     6   1 indexed          6  --  :scheme: http                           index
# ->     7   1 indexed          4  --  :path: /                                index
# ->     8  17 without          1  -0  :authority: www.example.net             name, lengths
# -> module: valid
# -> -> HEADERS[1] 25 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: 2 of 2 lines, without the six lines of 82 86 84:
# -> log: [info] client sent header block with too long size update value while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 9
# -> 
# -> == F len_4
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 0f 2b 7f 81 80 00 68 32 72 61 77 20  .net.+....h2raw 
# -> 0020  68 32 72 61 77 20 68 32 72 61 77 20 68 32 72 61  h2raw h2raw h2ra
# -> 0030  77 20 68 32 72 61 77 20 68 32 72 61 77 20 68 32  w h2raw h2raw h2
# -> 0040  72 61 77 20 68 32 72 61 77 20 68 32 72 61 77 20  raw h2raw h2raw 
# -> 0050  68 32 72 61 77 20 68 32 72 61 77 20 68 32 72 61  h2raw h2raw h2ra
# -> 0060  77 20 68 32 72 61 77 20 68 32 72 61 77 20 68 32  w h2raw h2raw h2
# -> 0070  72 61 77 20 68 32 72 61 77 20 68 32 72 61 77 20  raw h2raw h2raw 
# -> 0080  68 32 72 61 77 20 68 32 72 61 77 20 68 32 72 61  h2raw h2raw h2ra
# -> 0090  77 20 68 32 72 61 77 20 68 32                    w h2raw h2
# ->   hand-made: 7f 81 80 00 = string length 127 + 1 + 0 + 0 = 128 in 4 octets; minimal: 7f 01
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20 134 without         58  -0  user-agent: h2raw h2raw ...(140 chars)  name, lengths
# -> module: valid
# -> -> HEADERS[1] 154 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- HEADERS[1] 57 END_HEADERS :status=200
# -> <- DATA[1] 6 END_STREAM
# -> log: 6 of 12 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed name: 58
# -> log: [debug] http2 raw string, len:128
# -> log: [debug] http2 header: "user-agent: h2raw h2raw h2raw h2raw h2raw h2raw h2raw h2raw ...(140 chars)"
# -> 
# -> == F len_5
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 0f 2b 7f 81 80 80 00 68 32 72 61 77  .net.+.....h2raw
# -> 0020  20 68 32 72 61 77 20 68 32 72 61 77 20 68 32 72   h2raw h2raw h2r
# -> 0030  61 77 20 68 32 72 61 77 20 68 32 72 61 77 20 68  aw h2raw h2raw h
# -> 0040  32 72 61 77 20 68 32 72 61 77 20 68 32 72 61 77  2raw h2raw h2raw
# -> 0050  20 68 32 72 61 77 20 68 32 72 61 77 20 68 32 72   h2raw h2raw h2r
# -> 0060  61 77 20 68 32 72 61 77 20 68 32 72 61 77 20 68  aw h2raw h2raw h
# -> 0070  32 72 61 77 20 68 32 72 61 77 20 68 32 72 61 77  2raw h2raw h2raw
# -> 0080  20 68 32 72 61 77 20 68 32 72 61 77 20 68 32 72   h2raw h2raw h2r
# -> 0090  61 77 20 68 32 72 61 77 20 68 32                 aw h2raw h2
# ->   hand-made: 7f 81 80 80 00 = string length 128 in 5 octets
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20 135 without         58  -0  user-agent: h2raw h2raw ...(140 chars)  name, lengths
# -> module: valid
# -> -> HEADERS[1] 155 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: 6 of 12 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed name: 58
# -> log: [info] client sent header field with too long length value while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 9
# -> 
# -> == G huff_ok: Huffman bit layout
# ->   h=100111 2=00010 r=101100 a=00011 w=1111000 /=011000 1=00001 .=010111 0=00000 pad=11111
# ->   51 code bits + 5 padding bits = 7 octets: 10011100 01010110 00001111 11000011 00000001 01011100 00011111
# ->   equal to huff_encode('h2raw/1.0'): True
# -> == G huff_ok
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 0f 2b 87 9c 56 0f c3 01 5c 1f        .net.+..V...\.
# ->   hand-made: none: huff_encode, 5 padding bits
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20  10 without         58  -1  user-agent: h2raw/1.0                   name, lengths
# -> module: valid
# -> -> HEADERS[1] 30 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- HEADERS[1] 57 END_HEADERS :status=200
# -> <- DATA[1] 6 END_STREAM
# -> log: 6 of 12 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed name: 58
# -> log: [debug] http2 encoded string, len:7
# -> log: [debug] http2 header: "user-agent: h2raw/1.0"
# -> 
# -> == G huff_pad7: Huffman bit layout
# ->   l=101000 a=00011 b=100011 pad=1111111
# ->   17 code bits + 7 padding bits = 3 octets: 10100000 01110001 11111111
# ->   equal to huff_encode('lab'): True
# -> == G huff_pad7
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 0f 2b 83 a0 71 ff                    .net.+..q.
# ->   hand-made: none: huff_encode, 7 padding bits
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20   6 without         58  -1  user-agent: lab                         name, lengths
# -> module: valid
# -> -> HEADERS[1] 26 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- HEADERS[1] 57 END_HEADERS :status=200
# -> <- DATA[1] 6 END_STREAM
# -> log: 6 of 12 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed name: 58
# -> log: [debug] http2 encoded string, len:3
# -> log: [debug] http2 header: "user-agent: lab"
# -> 
# -> == G huff_pad8: Huffman bit layout
# ->   h=100111 2=00010 r=101100 a=00011 w=1111000 /=011000 1=00001 pad=11111111
# ->   40 code bits + 8 padding bits = 6 octets: 10011100 01010110 00001111 11000011 00000001 11111111
# -> == G huff_pad8
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 0f 2b 86 9c 56 0f c3 01 ff           .net.+..V....
# ->   hand-made: padding of 8 one bits (octet ff) after 40 code bits
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20     decoding error
# -> module: decoding error, RFC 7541 section 5.2: A padding strictly longer than 7 bits MUST be treated as a decoding error. (padding 8 bits)
# -> -> HEADERS[1] 29 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- HEADERS[1] 57 END_HEADERS :status=200
# -> <- DATA[1] 6 END_STREAM
# -> log: 6 of 12 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed name: 58
# -> log: [debug] http2 encoded string, len:6
# -> log: [debug] http2 header: "user-agent: h2raw/1"
# -> 
# -> == G huff_pad29: Huffman bit layout
# ->   h=100111 2=00010 r=101100 a=00011 w=1111000 /=011000 1=00001 .=010111 0=00000 pad=11111111111111111111111111111
# ->   51 code bits + 29 padding bits = 10 octets: 10011100 01010110 00001111 11000011 00000001 01011100 00011111 11111111 11111111 11111111
# -> == G huff_pad29
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 0f 2b 8a 9c 56 0f c3 01 5c 1f ff ff  .net.+..V...\...
# -> 0020  ff                                               .
# ->   hand-made: padding of 29 one bits after 51 code bits
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20     decoding error
# -> module: decoding error, RFC 7541 section 5.2: A padding strictly longer than 7 bits MUST be treated as a decoding error. (padding 29 bits)
# -> -> HEADERS[1] 33 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- HEADERS[1] 57 END_HEADERS :status=200
# -> <- DATA[1] 6 END_STREAM
# -> log: 6 of 12 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed name: 58
# -> log: [debug] http2 encoded string, len:10
# -> log: [debug] http2 header: "user-agent: h2raw/1.0"
# -> 
# -> == G huff_pad0: Huffman bit layout
# ->   h=100111 2=00010 r=101100 a=00011 w=1111000 /=011000 1=00001 .=010111 0=00000 pad=11110
# ->   51 code bits + 5 padding bits = 7 octets: 10011100 01010110 00001111 11000011 00000001 01011100 00011110
# -> == G huff_pad0
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 0f 2b 87 9c 56 0f c3 01 5c 1e        .net.+..V...\.
# ->   hand-made: last padding bit changed from 1 to 0
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20     decoding error
# -> module: decoding error, RFC 7541 section 5.2: A padding not corresponding to the most significant bits of the code for the EOS symbol MUST be treated as a decoding error.
# -> -> HEADERS[1] 30 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: 8 of 14 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed name: 58
# -> log: [debug] http2 encoded string, len:7
# -> log: [debug] http huffman decoding error: incomplete code 0x1E
# -> log: [info] client sent invalid encoded header field while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 9
# -> 
# -> == G huff_eos: Huffman bit layout
# ->   h=100111 EOS=111111111111111111111111111111 r=101100 pad=111111
# ->   42 code bits + 6 padding bits = 6 octets: 10011111 11111111 11111111 11111111 11111011 00111111
# -> == G huff_eos
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 0f 2b 86 9f ff ff ff fb 3f           .net.+......?
# ->   hand-made: the 30-bit EOS code between h and r
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20     decoding error
# -> module: decoding error, RFC 7541 section 5.2: A Huffman-encoded string literal containing the EOS symbol MUST be treated as a decoding error.
# -> -> HEADERS[1] 29 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: 8 of 14 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed name: 58
# -> log: [debug] http2 encoded string, len:6
# -> log: [debug] http huffman decoding error at state 250: bad code 0xF
# -> log: [info] client sent invalid encoded header field while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 9
# -> 
# -> == H cut_index
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 ff                                   .net.
# ->   hand-made: ff = indexed header field, 7-bit prefix full, block ends
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20     decoding error
# -> module: decoding error, RFC 7541 section 5.1: integer truncated: one more octet announced, none left
# -> -> HEADERS[1] 21 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 FRAME_SIZE_ERROR
# -> -- server closed the connection
# -> log: 5 of 11 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [info] client sent header block with incorrect length while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 6
# -> 
# -> == H cut_index4
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 ff 80 80 80                          .net....
# ->   hand-made: ff 80 80 80 = 4 octets, the last with its continuation bit, block ends
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20     decoding error
# -> module: decoding error, RFC 7541 section 5.1: integer truncated: one more octet announced, none left
# -> -> HEADERS[1] 24 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 FRAME_SIZE_ERROR
# -> -- server closed the connection
# -> log: 5 of 11 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [info] client sent header block with incorrect length while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 6
# -> 
# -> == H cut_name
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 0f 2b                                .net.+
# ->   hand-made: 0f 2b = literal, name user-agent, block ends before the value
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20     decoding error
# -> module: decoding error, RFC 7541 section 5.2: string truncated: no length octet
# -> -> HEADERS[1] 22 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 FRAME_SIZE_ERROR
# -> -- server closed the connection
# -> log: 6 of 12 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed name: 58
# -> log: [info] client sent header block with incorrect length while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 6
# -> 
# -> == H cut_len
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 0f 2b 7f                             .net.+.
# ->   hand-made: 7f = value length, 7-bit prefix full, block ends
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20     decoding error
# -> module: decoding error, RFC 7541 section 5.1: integer truncated: one more octet announced, none left
# -> -> HEADERS[1] 23 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 FRAME_SIZE_ERROR
# -> -- server closed the connection
# -> log: 6 of 12 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed name: 58
# -> log: [info] client sent header block with incorrect length while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 6
# -> 
# -> == H cut_value
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 0f 2b 05 68 32 72                    .net.+.h2r
# ->   hand-made: 05 = value length 5, 3 octets follow
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20     decoding error
# -> module: decoding error, RFC 7541 section 5.2: string truncated: length 5, 3 octets left
# -> -> HEADERS[1] 26 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 FRAME_SIZE_ERROR
# -> -- server closed the connection
# -> log: 7 of 13 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed name: 58
# -> log: [debug] http2 raw string, len:5
# -> log: [info] client sent header field with incorrect length while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 6
# -> 
# -> == H cut_huff
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 0f 2b 87 9c 56 0f                    .net.+..V.
# ->   hand-made: 87 = Huffman value length 7, 3 octets follow
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20     decoding error
# -> module: decoding error, RFC 7541 section 5.2: string truncated: length 7, 3 octets left
# -> -> HEADERS[1] 26 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 FRAME_SIZE_ERROR
# -> -- server closed the connection
# -> log: 7 of 13 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed name: 58
# -> log: [debug] http2 encoded string, len:7
# -> log: [info] client sent header field with incorrect length while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 6
# -> 
# -> == H cut_newname
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 00 07 78 2d 74 72 61 63 65           .net..x-trace
# ->   hand-made: 00 07 x-trace = literal with a new name, block ends before the value
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20     decoding error
# -> module: decoding error, RFC 7541 section 5.2: string truncated: no length octet
# -> -> HEADERS[1] 29 END_STREAM|END_HEADERS
# -> <- connection start: SETTINGS[0], WINDOW_UPDATE[0], SETTINGS[0] ACK
# -> <- GOAWAY[0] 8 last_stream_id 1 FRAME_SIZE_ERROR
# -> -- server closed the connection
# -> log: 6 of 12 lines, without the six lines of 82 86 84:
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 raw string, len:7
# -> log: [info] client sent header block with incorrect length while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 1, error 6
# -> 
# -> summary: 24 cases
# -> E idx0        error 6.1   GOAWAY COMPRESSION_ERROR   invalid hpack table index 0                    decoding error, COMPRESSION_ERROR
# -> E idx62       error 2.3.3 GOAWAY COMPRESSION_ERROR   out of bound hpack table index: 0              decoding error, COMPRESSION_ERROR
# -> E name62      error 2.3.3 GOAWAY COMPRESSION_ERROR   out of bound hpack table index: 0              decoding error, COMPRESSION_ERROR
# -> F idx_max     error 2.3.3 GOAWAY COMPRESSION_ERROR   out of bound hpack table index: 2097216        decoding error, COMPRESSION_ERROR
# -> F idx_over    error 2.3.3 GOAWAY COMPRESSION_ERROR   header block with too long header index value  decoding error, COMPRESSION_ERROR
# -> F name_4      valid       :status 200                -                                              valid, accepted
# -> F name_5      valid       GOAWAY COMPRESSION_ERROR   header block with too long header index value  valid; nginx's own limit
# -> F size_4      valid       :status 200                -                                              valid, accepted
# -> F size_5      valid       GOAWAY COMPRESSION_ERROR   header block with too long size update value   valid; nginx's own limit
# -> F len_4       valid       :status 200                -                                              valid, accepted
# -> F len_5       valid       GOAWAY COMPRESSION_ERROR   header field with too long length value        valid; nginx's own limit
# -> G huff_ok     valid       :status 200                -                                              valid, accepted
# -> G huff_pad7   valid       :status 200                -                                              valid, accepted
# -> G huff_pad8   error 5.2   :status 200                -                                              decoding error accepted
# -> G huff_pad29  error 5.2   :status 200                -                                              decoding error accepted
# -> G huff_pad0   error 5.2   GOAWAY COMPRESSION_ERROR   invalid encoded header field                   decoding error, COMPRESSION_ERROR
# -> G huff_eos    error 5.2   GOAWAY COMPRESSION_ERROR   invalid encoded header field                   decoding error, COMPRESSION_ERROR
# -> H cut_index   error 5.1   GOAWAY FRAME_SIZE_ERROR    header block with incorrect length             decoding error, other code
# -> H cut_index4  error 5.1   GOAWAY FRAME_SIZE_ERROR    header block with incorrect length             decoding error, other code
# -> H cut_name    error 5.2   GOAWAY FRAME_SIZE_ERROR    header block with incorrect length             decoding error, other code
# -> H cut_len     error 5.1   GOAWAY FRAME_SIZE_ERROR    header block with incorrect length             decoding error, other code
# -> H cut_value   error 5.2   GOAWAY FRAME_SIZE_ERROR    header field with incorrect length             decoding error, other code
# -> H cut_huff    error 5.2   GOAWAY FRAME_SIZE_ERROR    header field with incorrect length             decoding error, other code
# -> H cut_newname error 5.2   GOAWAY FRAME_SIZE_ERROR    header block with incorrect length             decoding error, other code
# -> module: error 2.3.3 4, error 5.1 3, error 5.2 8, error 6.1 1, valid 8
# -> nginx: :status 200 7, GOAWAY COMPRESSION_ERROR 10, GOAWAY FRAME_SIZE_ERROR 7
# -> class: decoding error accepted 2, decoding error, COMPRESSION_ERROR 7, decoding error, other code 7, valid, accepted 5, valid; nginx's own limit 3
```

</details>

Dòng `class` cuối Output chia 24 ca thành năm lớp:

<div align="center">

| Lớp | Số ca | Ca | So với RFC |
|:---|---:|:---|:---|
| Hợp lệ, nginx nhận | 5 | `name_4`, `size_4`, `len_4`, `huff_ok`, `huff_pad7` | Đúng |
| Hợp lệ, vượt giới hạn riêng của nginx | 3 | `name_5`, `size_5`, `len_5` | Được phép (RFC 7541 mục 5.1) |
| Lỗi giải mã, nginx gửi COMPRESSION_ERROR | 7 | `idx0`, `idx62`, `name62`, `idx_max`, `idx_over`, `huff_pad0`, `huff_eos` | Đúng |
| Lỗi giải mã, nginx gửi FRAME_SIZE_ERROR | 7 | `cut_index`, `cut_index4`, `cut_name`, `cut_len`, `cut_value`, `cut_huff`, `cut_newname` | Mã lỗi khác RFC 9113 mục 4.3 |
| Lỗi giải mã mà nginx nhận | 2 | `huff_pad8`, `huff_pad29` | Khác RFC 7541 mục 5.2 |

</div>

- **Nhóm E, lỗi index**. `80` bị kiểm trước cả dòng debug ([ngx_http_v2_table.c dòng 111-115](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L111-L115)), nên log chỉ có `client sent invalid hpack table index 0`. Index 0 chỉ là lỗi với field biểu diễn bằng index. Với literal, index 0 nghĩa là tên mới (`if (value == 0) { h2c->state.parse_name = 1;`, [ngx_http_v2.c dòng 1466-1467](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1466-L1467)). `name62` là literal lấy tên ở index 62 trên bảng rỗng. nginx dừng trước khi đọc giá trị, nên log không có dòng `raw string`.
- **Nhóm F, giới hạn số nguyên**. Dòng đầu Output tính giới hạn 4 byte của nginx (mục 4) cho từng tiền tố. `idx_max` (`ff ff ff 7f`, 2097278) được đọc xong rồi mới vượt bảng: `out of bound hpack table index: 2097216`. `idx_over` cần 5 byte và dừng ngay khi đọc số: `too long header index value`. Ba cặp `_4` và `_5` viết cùng một giá trị bằng nhiều byte hơn bản tối thiểu `0f 2b` (58), `3f e1 1f` (4096) và `7f 01` (128). `name_4` và `len_4` thêm hai byte nối tiếp `80 00`, còn `size_4` thêm một byte (`9f` thay cho `1f`, rồi `00`). Mỗi bản `_5` thêm một byte `80` nữa. Điều quyết định là tổng số byte: bản `_4` dài 4 byte, bản `_5` dài 5 byte. RFC 7541 mục 5.1 đọc ra cùng giá trị, và module coi cả sáu khối là hợp lệ. nginx nhận bản 4 byte và từ chối bản 5 byte ([ngx_http_v2.c dòng 1436-1441](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1436-L1441), [dòng 1516-1521](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1516-L1521)). RFC 7541 mục 5.1 cho phép giới hạn đó: "Integer encodings that exceed implementation limits -- in value or octet length -- MUST be treated as decoding errors."
- **Nhóm G, chuỗi Huffman**. `huff_pad0` đổi bit padding cuối thành 0, và `huff_eos` chèn mã EOS 30 bit giữa `h` và `r`. nginx ghi `http huffman decoding error` cho cả hai và đóng kết nối với COMPRESSION_ERROR ([ngx_http_v2.c dòng 1585-1594](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1585-L1594)). Hai ca padding dài thì khác. `huff_pad8` thêm nguyên một byte `ff` sau 40 bit mã của `h2raw/1`, và `huff_pad29` thêm 29 bit 1 sau `h2raw/1.0`. Module từ chối cả hai theo quy tắc 1 của mục 5.3, còn nginx nhận và trả 200.
- **Nhóm H, khối dừng giữa chừng**. Bảy khối dừng trong một số nguyên, trước một chuỗi hay trong một chuỗi. nginx ghi một trong hai dòng `[info]`, rồi đóng kết nối với FRAME_SIZE_ERROR (`#define NGX_HTTP_V2_SIZE_ERROR 0x6`, [ngx_http_v2.c dòng 21](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L21)). Khối hết trong một số nguyên, hay ngay trước byte độ dài của một chuỗi, cho `header block with incorrect length` ([dòng 1443-1447](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1443-L1447), [dòng 1495-1499](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1495-L1499), [dòng 1522-1526](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1522-L1526)). Đó là `cut_index`, `cut_index4`, `cut_name`, `cut_len` và `cut_newname`. Khối hết giữa thân một chuỗi cho `header field with incorrect length` ([dòng 1609-1613](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1609-L1613) với chuỗi Huffman, [dòng 1654-1658](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1654-L1658) với chuỗi nguyên văn). Đó là `cut_value` và `cut_huff`. Cả hai lỗi chỉ xảy ra khi frame có cờ END_HEADERS. Không có cờ đó, nginx giữ phần dở dang và chờ phần còn lại của khối trong frame CONTINUATION ([dòng 1392-1397](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1392-L1397), [2.md mục 5.5](../2.md#55-continuation)). `cut_index4` và `idx_over` cho thấy thứ tự kiểm: cùng bốn byte đầu, nhưng khối hết ngay sau đó thì nginx báo độ dài sai trước, còn có thêm byte thì nó báo số nguyên quá dài.

Hai ca lệch khỏi RFC cần giải thích kỹ hơn.

**Padding dài hơn 7 bit**. Bộ giải mã Huffman của nginx đi qua một bảng trạng thái, mỗi bước 4 bit. Mỗi ô của bảng là `{next, emit, sym, ending}` ([ngx_http_huff_decode.c dòng 13-18](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_huff_decode.c#L13-L18)). Cuối chuỗi, hàm chỉ báo lỗi `if (!ending)` ([dòng 2677-2684](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_huff_decode.c#L2677-L2684)). `ending` bằng 1 ở mọi trạng thái chỉ gồm bit 1 kể từ symbol cuối, bất kể bao nhiêu bit. Ví dụ, từ trạng thái 0, nibble `f` dẫn tới trạng thái `0x40` với `ending` 1 ([dòng 36](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_huff_decode.c#L36)). Bảng chỉ từ chối dãy bit 1 khi dãy đó thành mã EOS, như ca `huff_eos`. nginx vì vậy kiểm hai quy tắc của mục 5.3, padding là phần đầu của EOS và không có EOS, nhưng không kiểm quy tắc "không quá 7 bit". Đây là chỗ nginx 1.30.9 khác RFC 7541 mục 5.2. Các bước trạng thái trên được đọc từ bảng trong mã nguồn. nginx chỉ ghi trạng thái khi có lỗi, và lab chỉ thử padding 8 và 29 bit.

**Mã lỗi của khối bị cắt**. nginx đóng kết nối đúng như RFC đòi, chỉ khác ở mã lỗi: FRAME_SIZE_ERROR thay cho COMPRESSION_ERROR mà RFC 9113 mục 4.3 nêu. Bảy ca của nhóm H là lỗi giải mã, và RFC 9113 mục 4.3 viết: "A decoding error in a field block MUST be treated as a connection error (Section 5.4.1) of type COMPRESSION_ERROR". [RFC 9113 mục 7](https://www.rfc-editor.org/rfc/rfc9113#section-7) định nghĩa FRAME_SIZE_ERROR là "The endpoint received a frame with an invalid size". Frame HEADERS ở đây có đúng độ dài nó khai báo, chỉ khối field bên trong bị cắt. Mặt khác, [RFC 9113 mục 5.4](https://www.rfc-editor.org/rfc/rfc9113#section-5.4) cho phép "an endpoint MAY use any applicable error code when it detects an error condition".

### 9.3. Bộ nhớ của decoder

Bộ nhớ của bảng bị giới hạn bằng kích thước tối đa mà decoder đặt. [RFC 7541 mục 7.3](https://www.rfc-editor.org/rfc/rfc7541#section-7.3) viết: "The amount of memory used by the compressor is limited by the protocol using HPACK through the definition of the maximum size of the dynamic table. In HTTP/2, this value is controlled by the decoder through the setting parameter SETTINGS_HEADER_TABLE_SIZE". Giới hạn này tính cả dữ liệu lẫn phần quản lý: "This limit takes into account both the size of the data stored in the dynamic table, plus a small allowance for overhead". Phần quản lý là 32 byte của mỗi entry (mục 6.2). Ở nginx, bảng của mỗi kết nối có ba phần, đều cấp từ pool của kết nối. Vùng `storage` 4096 byte giữ tên và giá trị, cấp khi có entry đầu tiên (mục 6.3). Mỗi entry có thêm một struct `ngx_http_v2_header_t`, cấp mới hay lấy lại struct của một entry đã bị đẩy ra ([ngx_http_v2_table.c dòng 227-235](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L227-L235)). Mảng con trỏ tới các struct được cấp cùng lúc với `storage`, bắt đầu với 64 con trỏ ([dòng 200-219](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L200-L219)), và được cấp lại lớn hơn 64 con trỏ mỗi khi đầy ([dòng 268-294](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_table.c#L268-L294)). Entry nhỏ nhất tốn 32 byte, nên bảng 4096 byte giữ được tới 4096 / 32 = 128 entry, quá 64 con trỏ ban đầu.

Bảng có giới hạn, nhưng dữ liệu giải mã ra từ một khối thì không. Ở ca C2 của mục 6.3, một byte `be` trả field `x-big` dài 5 + 4059 byte. Một khối gồm nhiều byte như vậy giải mã ra nhiều lần 4064 byte. [RFC 7541 mục 7.4](https://www.rfc-editor.org/rfc/rfc7541#section-7.4) giao phần này cho từng bản cài: "An implementation has to set a limit for the values it accepts for integers, as well as for the encoded length (see Section 5.1). In the same way, it has to set a limit to the length it accepts for string literals (see Section 5.2)". nginx có bốn giới hạn: 4 byte cho mỗi số nguyên (mục 4), độ dài của mỗi chuỗi, tổng tên cộng giá trị của mọi field trong một khối, và số dòng field của một request. [2.md mục 10.3](../2.md#103-giới-hạn-field-và-continuation-flood) đo ba giới hạn sau. Một chuỗi 8193 byte và một khối có tổng 32769 byte đều nhận ENHANCE_YOUR_CALM, còn dòng field thứ 1001 nhận response 400. Giới hạn của khối đếm byte sau khi giải mã, nên nó chặn được cả các byte index chỉ dài một byte. Module của note thì không đặt giới hạn nào cho số nguyên, độ dài chuỗi hay tổng kích thước của danh sách field, như API của nó ghi cho `get_int`: "no limit on the value". Nó đủ cho các lab của note, nhưng chưa đủ cho một decoder nhận dữ liệu từ mạng. RFC 7541 mục 5.1 viết "Integer encodings that exceed implementation limits -- in value or octet length -- MUST be treated as decoding errors", và câu của RFC 7541 mục 7.4 ở trên đòi giới hạn cho cả số nguyên lẫn độ dài chuỗi.

### 9.4. Khối field của stream bị từ chối

RFC 9113 mục 4.3 đòi bên nhận giải mã cả khối của stream mà nó bỏ, và coi mọi lỗi giải mã trong khối là lỗi của kết nối (mục 3.3). Lab dưới đây đo nginx làm gì với khối của một stream mà nó từ chối. nginx ở đây chỉ cho một stream mở trên mỗi kết nối, bằng `http2_max_concurrent_streams 1`. Chương trình gửi năm bước trên một kết nối h2c:

1. Stream 1 là một PUT chưa có END_STREAM. Nó giữ chỗ duy nhất.
2. Stream 3 vượt giới hạn. Khối của nó thêm `x-a: 1` bằng literal có đánh index, rồi kết thúc bằng `user-agent` dạng literal không đánh index. Giá trị Huffman của `user-agent` có padding `11110`, sai như ca `huff_pad0` của mục 9.2.
3. DATA có END_STREAM kết thúc stream 1.
4. Stream 5 gửi `be`, tức index 62.
5. Stream 7 gửi lại đúng khối của bước 2, lần này trên một stream mà nginx nhận.

Với mỗi bước, chương trình in khối, cách module giải mã nó, các frame nginx trả về và các dòng debug log của nginx cho bước đó.

<details>
<summary>Code (dec_refused.sh)</summary>

```bash
#!/bin/bash
# nginx 1.30.9 on the web server, h2c prior knowledge on port 80, at most one
# open stream per connection, debug log; then dec_refused.py on the laptop
# and the access log.
#   unshare --user --map-root-user --net --mount bash dec_refused.sh
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
mkdir -p /run/www/dav
WEB_LOG=debug web_start <<'CONF'
server {
    listen 80;
    http2 on;
    http2_max_concurrent_streams 1;
    server_name www.example.net;
    location / {
        return 200 "hello\n";
    }
    location /dav/ {
        root /run/www;
        dav_methods PUT;
    }
}
CONF
ip netns exec laptop python3 dec_refused.py
echo '== access log'
sed 's/^/  /' /run/nginx/access.log
web_stop
```

</details>

<details>
<summary>Code (dec_refused.py)</summary>

```python
# dec_refused.py - a field block on a stream that nginx refuses still changes
# nginx's dynamic table. One h2c connection to the lab's nginx, which allows
# one open stream (http2_max_concurrent_streams 1):
#   1  stream 1, PUT without END_STREAM: it holds the only slot
#   2  stream 3, refused; its block adds x-a: 1 and ends with a user-agent
#      value whose Huffman padding is 11110 (case huff_pad0)
#   3  DATA with END_STREAM ends stream 1, which frees the slot
#   4  stream 5 asks for index 62
#   5  stream 7 sends the block of step 2 again, on a stream nginx accepts
# Per step: the block (hex dump, fields as hpack_codec.py decodes them, the
# module's dynamic table), the frames nginx sends back, and nginx's error log
# lines for the step: [info] lines and the debug lines of HPACK, RST_STREAM,
# WINDOW_UPDATE, GOAWAY, stream close and frames written (the frame's
# address removed). Ends with nginx's and the module's view per step.
#   (in the lab) ip netns exec laptop python3 dec_refused.py
import copy
import contextlib
import io
import re
import time
import dec_common as dc
import h2raw
import hpack_codec as hc

KEEP = re.compile(dc.HPACK.pattern + r'|http2 send (RST_STREAM|WINDOW_UPDATE)'
                  r'|http2 close stream \d|http2 frame sent')
AUTH = hc.encoder().encode([(':authority', dc.HOST, 'without')], huff=False)
PUT = hc.encoder().encode([(':method', 'PUT', 'without'), (':scheme', 'http'),
                           (':path', '/dav/up.txt', 'without'),
                           (':authority', dc.HOST, 'without')], huff=False)
XA = bytes([0x40]) + hc.put_str(b'x-a', False) + hc.put_str(b'1', False)
UA = hc.put_int(58, 4)


def bad_ua(text, pad):                        # user-agent field, Huffman value padded with pad
    s = ''.join(format(hc.codes[ch][0], '0%db' % hc.codes[ch][1]) for ch in text)
    data = int(s + pad, 2).to_bytes((len(s) + len(pad)) // 8, 'big')
    head = hc.put_int(len(data), 7, 0x80)
    print('  value %s: %d code bits + padding %s = %d octets: %s' % (
        text.decode(), len(s), pad, len(data), data.hex(' ')))
    print('  huff_encode pads with %s: %s' % ('1' * len(pad), hc.huff_encode(text).hex(' ')))
    print('  field, %d octets: %s | %s | %s' % (len(UA + head + data), UA.hex(' '), head.hex(),
                                               data.hex(' ')))
    print('  %s = literal without indexing, name index %d + %d = %d (user-agent); %s = H bit %d,'
          ' length %d' % (UA.hex(' '), UA[0] & 15, UA[1], hc.get_int(UA, 0, 4)[0], head.hex(),
                          head[0] >> 7, hc.get_int(head, 0, 7)[0]))
    return UA + head + data


def log_step():                               # -> (lines kept, number of lines)
    raw = dc.log_raw()
    out = []
    for level, text in raw:
        if level != 'debug':
            out.append('[%s] %s' % (level, text.split(', client:')[0]))
        elif KEEP.search(text):
            text = re.sub(r'(frame sent: )[0-9A-F]+ ', r'\1', text)
            out.append('[debug] ' + re.sub(r'"(.*)', dc.quoted, text))
    return out, len(raw)


class lab:
    def __init__(self):
        self.c = h2raw.connect(dc.HOST, 80)
        self.mod = hc.decoder()
        self.rows = []

    def module(self, block):                  # the module's view of block
        saved = copy.deepcopy(self.mod)
        try:
            dc.fields_table(self.mod.decode(block))
            self.verdict = 'valid'
            print('module: valid')
        except hc.hpack_error as e:
            k, rows = dc.valid_prefix(saved, block)
            dc.fields_table(rows)
            print('  %3d     decoding error' % k)
            self.verdict = 'error ' + str(e).split(':')[0]
            print('module: decoding error, RFC 7541 section ' + str(e))
        print('module table: %d entries' % len(self.mod.table.entries))
        for line in self.mod.table.lines():
            print('  ' + line)

    def read(self, until, idle=0.5):
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            got = self.c.read(until=until, idle=idle)
            if got and got[-1].name in ('GOAWAY', 'RST_STREAM'):
                got += self.c.read(idle=idle)
        for f in got:
            if f.name == 'HEADERS':
                status = dict(f.fields or []).get(':status')
                print('<- HEADERS[%d] %d %s :status=%s' % (f.sid, f.length, h2raw.flag_names(f), status))
            else:
                print('<- ' + h2raw.show(f))
        if self.c.end:
            print('-- ' + self.c.end)
            self.c.end = ''
        return got

    def step(self, name, sid, items, sent, block=None, until=None):
        print()
        print('== ' + name)
        self.verdict = '-'
        if block is not None:
            dc.dump(block)
            self.module(block)
        open(dc.LOG, 'w').close()
        self.c.send(*items)
        for line in sent:
            print('-> ' + line)
        got = self.read(until)
        time.sleep(0.1)
        lines, total = log_step()
        print('log: %d of %d lines:' % (len(lines), total))
        for line in lines:
            print('log: ' + line)
        answer = ', '.join(short(f) for f in got) or 'nothing'
        adds = [x.split('table add: ')[1] for x in lines if 'table add: ' in x]
        self.rows.append((name.split(':')[0], sid, answer, ', '.join(adds) or '-',
                          self.verdict, len(self.mod.table.entries)))
        return got


def short(f):                                 # a frame in the summary
    if f.name in ('RST_STREAM', 'GOAWAY'):
        return '%s[%d] %s' % (f.name, f.sid, h2raw.error_name(f.code))
    if f.name == 'HEADERS':
        return 'HEADERS[%d] %s' % (f.sid, dict(f.fields or []).get(':status'))
    return '%s[%d]' % (f.name, f.sid)


def ends(sid):                                # until: GOAWAY, RST_STREAM or END_STREAM on sid
    def end(f):
        if f.name == 'GOAWAY':
            return True
        return f.sid == sid and (f.name == 'RST_STREAM' or f.type in (0, 1) and f.flags & 1)
    return end


t = lab()
print('== connection start')
t.c.send(h2raw.PREFACE, h2raw.settings([]))
print('-> preface, SETTINGS[0] 0')
t.read(None)

t.step('step 1: stream 1 holds the slot', 1,
       [h2raw.settings(ack=True), h2raw.headers(1, PUT, end=False)],
       ['SETTINGS[0] 0 ACK', 'HEADERS[1] %d END_HEADERS' % len(PUT)], PUT)
print()
print('== user-agent value of steps 2 and 5')
refused = dc.GET_BLOCK + AUTH + XA + bad_ua(b'h2raw/1.0', '11110')
t.step('step 2: stream 3, refused', 3, [h2raw.headers(3, refused)],
       ['HEADERS[3] %d END_STREAM|END_HEADERS' % len(refused)], refused, ends(3))
t.step('step 3: stream 1 ends', 1, [h2raw.data(1, b'hello\n')],
       ['DATA[1] 6 END_STREAM'], None, ends(1))
use = dc.GET_BLOCK + AUTH + hc.put_int(62, 7, 0x80)
t.step('step 4: stream 5 reads index 62', 5, [h2raw.headers(5, use)],
       ['HEADERS[5] %d END_STREAM|END_HEADERS' % len(use)], use, ends(5))
t.step('step 5: stream 7, the block of step 2 accepted', 7, [h2raw.headers(7, refused)],
       ['HEADERS[7] %d END_STREAM|END_HEADERS' % len(refused)], refused, ends(7))
t.c.close()

print()
print('summary: %d steps' % len(t.rows))
print('step    sid  nginx answer                    nginx table add  module     module entries')
for r in t.rows:
    print('%-7s %3d  %-31s %-16s %-10s %d' % r)
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash dec_refused.sh
# -> == connection start
# -> -> preface, SETTINGS[0] 0
# -> <- SETTINGS[0] 18 MAX_CONCURRENT_STREAMS=1 INITIAL_WINDOW_SIZE=65536 MAX_FRAME_SIZE=16777215
# -> <- WINDOW_UPDATE[0] 4 increment 2147418112
# -> <- SETTINGS[0] 0 ACK
# -> -- no data for 0.5 s, connection still open
# -> 
# -> == step 1: stream 1 holds the slot
# -> 0000  02 03 50 55 54 86 04 0b 2f 64 61 76 2f 75 70 2e  ..PUT.../dav/up.
# -> 0010  74 78 74 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  txt..www.example
# -> 0020  2e 6e 65 74                                      .net
# ->   check: index = from 1 up to 61 + entries; name = name index 0 or as index; lengths = strings end inside the block; add = entry added
# ->   off len kind         index  H   field                                   check
# ->     0   5 without          2  -0  :method: PUT                            name, lengths
# ->     5   1 indexed          6  --  :scheme: http                           index
# ->     6  13 without          4  -0  :path: /dav/up.txt                      name, lengths
# ->    19  17 without          1  -0  :authority: www.example.net             name, lengths
# -> module: valid
# -> module table: 0 entries
# ->         Table size:   0
# -> -> SETTINGS[0] 0 ACK
# -> -> HEADERS[1] 36 END_HEADERS
# -> <- WINDOW_UPDATE[1] 4 increment 2147418111
# -> -- no data for 0.5 s, connection still open
# -> log: 13 of 61 lines:
# -> log: [debug] http2 get indexed name: 2
# -> log: [debug] http2 raw string, len:3
# -> log: [debug] http2 header: ":method: PUT"
# -> log: [debug] http2 get indexed header: 6
# -> log: [debug] http2 header: ":scheme: http"
# -> log: [debug] http2 get indexed name: 4
# -> log: [debug] http2 raw string, len:11
# -> log: [debug] http2 header: ":path: /dav/up.txt"
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 send WINDOW_UPDATE frame sid:1, window:2147418111
# -> log: [debug] http2 frame sent: sid:0 bl:0 len:4
# -> 
# -> == user-agent value of steps 2 and 5
# ->   value h2raw/1.0: 51 code bits + padding 11110 = 7 octets: 9c 56 0f c3 01 5c 1e
# ->   huff_encode pads with 11111: 9c 56 0f c3 01 5c 1f
# ->   field, 10 octets: 0f 2b | 87 | 9c 56 0f c3 01 5c 1e
# ->   0f 2b = literal without indexing, name index 15 + 43 = 58 (user-agent); 87 = H bit 1, length 7
# -> 
# -> == step 2: stream 3, refused
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 40 03 78 2d 61 01 31 0f 2b 87 9c 56  .net@.x-a.1.+..V
# -> 0020  0f c3 01 5c 1e                                   ...\.
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20   7 incremental      -  00  x-a: 1                                  name, lengths; add
# ->    27     decoding error
# -> module: decoding error, RFC 7541 section 5.2: A padding not corresponding to the most significant bits of the code for the EOS symbol MUST be treated as a decoding error.
# -> module table: 1 entries
# ->   [  1] (s =  36) x-a: 1
# ->         Table size:  36
# -> -> HEADERS[3] 37 END_STREAM|END_HEADERS
# -> <- RST_STREAM[3] 4 REFUSED_STREAM
# -> -- no data for 0.5 s, connection still open
# -> log: 14 of 30 lines:
# -> log: [info] concurrent streams exceeded 1 while processing HTTP/2 connection
# -> log: [debug] http2 send RST_STREAM frame sid:3, status:7
# -> log: [debug] http2 get indexed header: 2
# -> log: [debug] http2 get indexed header: 6
# -> log: [debug] http2 get indexed header: 4
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 raw string, len:3
# -> log: [debug] http2 raw string, len:1
# -> log: [debug] http2 table add: "x-a: 1"
# -> log: [debug] http2 table account: 36 free:4096
# -> log: [debug] http2 get indexed name: 58
# -> log: [debug] http2 encoded string, len:7
# -> log: [debug] http2 frame sent: sid:0 bl:0 len:4
# -> 
# -> == step 3: stream 1 ends
# -> -> DATA[1] 6 END_STREAM
# -> <- HEADERS[1] 70 END_STREAM|END_HEADERS :status=201
# -> log: 2 of 61 lines:
# -> log: [debug] http2 frame sent: sid:1 bl:1 len:70
# -> log: [debug] http2 close stream 1, queued 0, processing 1
# -> 
# -> == step 4: stream 5 reads index 62
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 be                                   .net.
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20   1 indexed         62  --  x-a: 1                                  index
# -> module: valid
# -> module table: 1 entries
# ->   [  1] (s =  36) x-a: 1
# ->         Table size:  36
# -> -> HEADERS[5] 21 END_STREAM|END_HEADERS
# -> <- HEADERS[5] 57 END_HEADERS :status=200
# -> <- DATA[5] 6 END_STREAM
# -> log: 14 of 76 lines:
# -> log: [debug] http2 get indexed header: 2
# -> log: [debug] http2 header: ":method: GET"
# -> log: [debug] http2 get indexed header: 6
# -> log: [debug] http2 header: ":scheme: http"
# -> log: [debug] http2 get indexed header: 4
# -> log: [debug] http2 header: ":path: /"
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 get indexed header: 62
# -> log: [debug] http2 header: "x-a: 1"
# -> log: [debug] http2 frame sent: sid:5 bl:1 len:57
# -> log: [debug] http2 frame sent: sid:5 bl:0 len:6
# -> log: [debug] http2 close stream 5, queued 0, processing 1
# -> 
# -> == step 5: stream 7, the block of step 2 accepted
# -> 0000  82 86 84 01 0f 77 77 77 2e 65 78 61 6d 70 6c 65  .....www.example
# -> 0010  2e 6e 65 74 40 03 78 2d 61 01 31 0f 2b 87 9c 56  .net@.x-a.1.+..V
# -> 0020  0f c3 01 5c 1e                                   ...\.
# ->   off len kind         index  H   field                                   check
# ->     0   1 indexed          2  --  :method: GET                            index
# ->     1   1 indexed          6  --  :scheme: http                           index
# ->     2   1 indexed          4  --  :path: /                                index
# ->     3  17 without          1  -0  :authority: www.example.net             name, lengths
# ->    20   7 incremental      -  00  x-a: 1                                  name, lengths; add
# ->    27     decoding error
# -> module: decoding error, RFC 7541 section 5.2: A padding not corresponding to the most significant bits of the code for the EOS symbol MUST be treated as a decoding error.
# -> module table: 2 entries
# ->   [  1] (s =  36) x-a: 1
# ->   [  2] (s =  36) x-a: 1
# ->         Table size:  72
# -> -> HEADERS[7] 37 END_STREAM|END_HEADERS
# -> <- GOAWAY[0] 8 last_stream_id 7 COMPRESSION_ERROR
# -> -- server closed the connection
# -> log: 22 of 53 lines:
# -> log: [debug] http2 get indexed header: 2
# -> log: [debug] http2 header: ":method: GET"
# -> log: [debug] http2 get indexed header: 6
# -> log: [debug] http2 header: ":scheme: http"
# -> log: [debug] http2 get indexed header: 4
# -> log: [debug] http2 header: ":path: /"
# -> log: [debug] http2 get indexed name: 1
# -> log: [debug] http2 raw string, len:15
# -> log: [debug] http2 header: ":authority: www.example.net"
# -> log: [debug] http2 raw string, len:3
# -> log: [debug] http2 raw string, len:1
# -> log: [debug] http2 table add: "x-a: 1"
# -> log: [debug] http2 table account: 36 free:4060
# -> log: [debug] http2 header: "x-a: 1"
# -> log: [debug] http2 get indexed name: 58
# -> log: [debug] http2 encoded string, len:7
# -> log: [debug] http huffman decoding error: incomplete code 0x1E
# -> log: [info] client sent invalid encoded header field while processing HTTP/2 connection
# -> log: [debug] http2 send GOAWAY frame: last sid 7, error 9
# -> log: [debug] http2 frame sent: sid:0 bl:0 len:8
# -> log: [debug] http2 close stream 7, queued 0, processing 1
# -> log: [debug] http2 send RST_STREAM frame sid:7, status:2
# -> 
# -> summary: 5 steps
# -> step    sid  nginx answer                    nginx table add  module     module entries
# -> step 1    1  WINDOW_UPDATE[1]                -                valid      0
# -> step 2    3  RST_STREAM[3] REFUSED_STREAM    "x-a: 1"         error 5.2  1
# -> step 3    1  HEADERS[1] 201                  -                -          1
# -> step 4    5  HEADERS[5] 200, DATA[5]         -                valid      1
# -> step 5    7  GOAWAY[0] COMPRESSION_ERROR     "x-a: 1"         error 5.2  2
# -> == access log
# ->   PUT /dav/up.txt 201 host="www.example.net" name=www.example.net server=www.example.net ua="-"
# ->   GET / 200 host="www.example.net" name=www.example.net server=www.example.net ua="-"
# ->   GET / 000 host="-" name=www.example.net server=www.example.net ua="-"
```

</details>

- **Bước 1**. nginx mở cửa sổ nhận của stream 1 cho body của PUT (`WINDOW_UPDATE[1]`), rồi chờ DATA. Khối không có literal có đánh index, nên bảng của nginx vẫn rỗng.
- **Bước 2, câu trả lời**. nginx gửi `RST_STREAM[3]` với REFUSED_STREAM, không gửi GOAWAY, và kết nối vẫn mở. Log ghi `concurrent streams exceeded 1` ([ngx_http_v2.c dòng 1284-1290](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1284-L1290)). Sau RST_STREAM, nginx vẫn đọc tiếp khối ([dòng 1371-1375](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1371-L1375)).
- **Bước 2, bảng động**. Dòng `table add: "x-a: 1"` cho thấy literal có đánh index vào bảng của nginx. nginx thêm entry trước khi kiểm stream có tồn tại hay không ([dòng 1761-1772](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1761-L1772)). Module cũng có entry đó, 36 byte.
- **Bước 2, chuỗi lỗi**. Với `user-agent`, log chỉ có `get indexed name: 58` và `encoded string, len:7`. Trên stream bị từ chối, chuỗi của literal không thêm vào bảng được nhảy qua mà không giải mã ([dòng 1543-1547](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1543-L1547)). Bộ giải mã Huffman không chạy, nên padding sai không bị phát hiện. Module báo lỗi giải mã theo RFC 7541 mục 5.2 ở offset 27.
- **Bước 3 và 4**. Stream 1 kết thúc với `:status` 201, và chỗ trống lại. `be` của stream 5 trả `x-a: 1`, và nginx trả 200. Entry thêm trên stream bị từ chối vẫn ở trong bảng, nên hai bảng vẫn khớp. Nếu nginx bỏ entry đó, `be` trỏ ra ngoài bảng rỗng, và kết nối bị đóng như ca `idx62` của mục 9.2.
- **Bước 5**. Trên stream được nhận, nginx giải mã cả chuỗi Huffman, ghi `http huffman decoding error: incomplete code 0x1E` và gửi GOAWAY với COMPRESSION_ERROR ([dòng 1585-1595](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1585-L1595)). `table account: 36 free:4060` cho thấy entry của bước 2 vẫn còn khi entry thứ hai được thêm. Log còn có `send RST_STREAM frame sid:7` sau GOAWAY, nhưng client chỉ nhận GOAWAY (`GOAWAY[0]` ở dòng tóm tắt): nginx bỏ hàng đợi output khi đóng kết nối, như [2.md mục 6.3](../2.md#63-frame-gửi-tới-stream-idle-half-closed-và-closed) giải thích cho cùng dòng log.

nginx vì vậy làm đúng phần của RFC 9113 mục 4.3 giữ cho bảng động khớp: mọi cách biểu diễn của khối bị từ chối được đọc, và literal có đánh index vào bảng. Nó không làm đúng câu "A decoding error in a field block MUST be treated as a connection error (Section 5.4.1) of type COMPRESSION_ERROR" với các chuỗi mà nó nhảy qua. Cùng một padding sai cho RST_STREAM trên stream bị từ chối, và GOAWAY trên stream được nhận. Sai lệch này chỉ ở chuỗi không vào bảng, nên trạng thái nén của hai bên vẫn giống nhau.

## 10. Bảo mật

Mục này đo nguyên lý của CRIME (mục 3.2) bằng một mô hình offline. Các chương trình chỉ nén những chuỗi tự đặt trong bộ nhớ, bằng `zlib` của Python và module của note. Chúng không mở socket, không gửi gì ra mạng và không nhắm vào hệ thống nào. Mỗi lần thử (probe) là một kết nối mô hình, gồm một context nén cho hai request. Request đầu của nạn nhân mang cookie bí mật `sid=7f3a9c2e`. Request sau mang phần đoán của kẻ tấn công. Đại lượng duy nhất kẻ tấn công dùng là độ dài đã nén của request sau. Đó chính là điều kiện của RFC 7541 mục 7.1: kẻ tấn công chọn được một phần nội dung và thấy được độ dài sau khi nén.

### 10.1. CRIME trên DEFLATE

Mô hình của SPDY dùng một luồng `zlib` cho mỗi kết nối. Phần đầu của mỗi request được nén rồi đẩy ra bằng `Z_SYNC_FLUSH`. Lệnh này chỉ kết thúc khối DEFLATE hiện tại, còn lịch sử chỉ bị xóa khi `flush == Z_FULL_FLUSH` ([deflate.c dòng 1021-1032 của zlib 1.2.11](https://github.com/madler/zlib/blob/v1.2.11/deflate.c#L1021-L1032)). Request trước vì vậy vẫn nằm trong cửa sổ của DEFLATE. Kẻ tấn công chỉ chọn đường dẫn `/?sid=<đoán>`. Chương trình dưới đây in độ dài của 16 lần đoán cho ký tự đầu và byte của hai lần thử, rồi lần lượt tìm lại cả bí mật. Byte đầu của một lần thử mang 3 bit header của khối DEFLATE: `BFINAL` báo khối cuối, còn `BTYPE 1` báo khối dùng mã Huffman cố định. zlib chỉ chọn mã Huffman động khi nó cho khối ngắn hơn mã cố định ([trees.c dòng 945-952](https://github.com/madler/zlib/blob/v1.2.11/trees.c#L945-L952)). Trong mã cố định, mỗi byte literal từ 0 tới 143, gồm mọi ký tự ASCII của lần thử, tốn đúng 8 bit ([RFC 1951 mục 3.2.6](https://www.rfc-editor.org/rfc/rfc1951#section-3.2.6)).

<details>
<summary>Code</summary>

```python
# crime_deflate.py - CRIME principle on a SPDY-like DEFLATE context, offline.
# One zlib.compressobj() per connection; each request's header text is
# compressed with Z_SYNC_FLUSH, so the earlier request stays in the window.
# A probe = one connection: the victim's request (carries the secret
# cookie), then a request whose path the attacker chooses. The length of
# the probe request's compressed bytes is the only thing the attacker uses.
# Run: python3 crime_deflate.py
import zlib

secret = "7f3a9c2e"
alphabet = "0123456789abcdef"


def request(path):
    return ("GET %s HTTP/1.1\r\nhost: www.example.net\r\n"
            "user-agent: Mozilla/5.0\r\naccept: */*\r\n"
            "cookie: sid=%s\r\n\r\n" % (path, secret)).encode("ascii")


def probe_bytes(guess):
    conn = zlib.compressobj()
    conn.compress(request("/"))
    conn.flush(zlib.Z_SYNC_FLUSH)
    return conn.compress(request("/?sid=" + guess)) + conn.flush(
        zlib.Z_SYNC_FLUSH)


def probe(guess):
    return len(probe_bytes(guess))


def position(known):
    # lengths of the 16 candidates; winner = the unique shortest, else None
    lens = {c: probe(known + c) for c in alphabet}
    best = min(lens.values())
    tied = [c for c in alphabet if lens[c] == best]
    winner = tied[0] if len(tied) == 1 else None
    return lens, winner, tied


def main():
    print("zlib %s, secret cookie: sid=%s" % (
        zlib.ZLIB_RUNTIME_VERSION, secret))
    lens, winner, tied = position("")
    print("position 0, guess /?sid=<c>:")
    for c in alphabet:
        mark = "  <- secret[0]" if c == secret[0] else ""
        print("  c=%s  len %d%s" % (c, lens[c], mark))
    for g in (secret[0], alphabet[(alphabet.index(secret[0]) + 1) % 16]):
        b = probe_bytes(g)
        print("probe %-8s %2d bytes: %s  BFINAL %d BTYPE %d" % (
            "/?sid=" + g, len(b), b.hex(" "), b[0] & 1, b[0] >> 1 & 3))
    known, probes = "", 0
    print("recovery:")
    for i in range(len(secret)):
        lens, winner, tied = position(known)
        probes += len(lens)
        order = sorted(lens.values())
        print("  pos %d tried %d  winner %s len %d  runner-up len %d"
              "  ties %d" % (i, len(lens), winner, order[0], order[1],
                             len(tied) - 1))
        if winner is None:
            print("  tie between", tied)
            return
        known += winner
    print("recovered %s, equals secret: %s" % (known, known == secret))
    print("probes %d, brute force 16^%d = %d, ratio %d" % (
        probes, len(secret), 16 ** len(secret),
        16 ** len(secret) // probes))


if __name__ == "__main__":
    main()
```

</details>

<details>
<summary>Output</summary>

```bash
python3 crime_deflate.py
# -> zlib 1.2.11, secret cookie: sid=7f3a9c2e
# -> position 0, guess /?sid=<c>:
# ->   c=0  len 16
# ->   c=1  len 16
# ->   c=2  len 16
# ->   c=3  len 16
# ->   c=4  len 16
# ->   c=5  len 16
# ->   c=6  len 16
# ->   c=7  len 15  <- secret[0]
# ->   c=8  len 16
# ->   c=9  len 16
# ->   c=a  len 16
# ->   c=b  len 16
# ->   c=c  len 16
# ->   c=d  len 16
# ->   c=e  len 16
# ->   c=f  len 16
# -> probe /?sid=7  15 bytes: 72 07 59 62 0f 16 a5 b5 55 00 00 00 00 ff ff  BFINAL 0 BTYPE 1
# -> probe /?sid=8  16 bytes: 72 07 59 62 0f 12 b5 a0 b5 55 00 00 00 00 ff ff  BFINAL 0 BTYPE 1
# -> recovery:
# ->   pos 0 tried 16  winner 7 len 15  runner-up len 16  ties 0
# ->   pos 1 tried 16  winner f len 15  runner-up len 16  ties 0
# ->   pos 2 tried 16  winner 3 len 15  runner-up len 16  ties 0
# ->   pos 3 tried 16  winner a len 15  runner-up len 16  ties 0
# ->   pos 4 tried 16  winner 9 len 15  runner-up len 16  ties 0
# ->   pos 5 tried 16  winner c len 15  runner-up len 16  ties 0
# ->   pos 6 tried 16  winner 2 len 15  runner-up len 16  ties 0
# ->   pos 7 tried 16  winner e len 15  runner-up len 16  ties 0
# -> recovered 7f3a9c2e, equals secret: True
# -> probes 128, brute force 16^8 = 4294967296, ratio 33554432
```

</details>

Với bí mật `7f3a9c2e` của Output, ở cả 8 vị trí, ký tự đúng cho 15 byte và là ký tự duy nhất ngắn nhất, còn các ký tự sai cho từ 16 byte trở lên. Kẻ tấn công nối ký tự thắng vào phần đã biết rồi sang vị trí sau, nên 8 vị trí tốn 8 × 16 = 128 lần thử. Các độ dài này là của zlib 1.2.11 với mức nén mặc định, như dòng đầu của Output và lời gọi `zlib.compressobj()` không tham số cho thấy. Đoán mò cả 8 chữ số hex cần tới $16^8 = 4294967296$ lần. Đây là câu "reducing an exponential-time attack into a linear-time attack" của RFC 7541 mục 7.1: chi phí tăng theo 16 nhân độ dài, thay vì 16 lũy thừa độ dài.

Chương trình dưới đây dùng lại chương trình ở trên để dựng các khối. Nó giải mã ngược hai khối DEFLATE của vị trí 0 thành các phần tử literal và cặp (độ dài, khoảng cách), để thấy byte chênh lệch nằm ở đâu.

<details>
<summary>Code</summary>

```python
# crime_tokens.py - decode the probe blocks of crime_deflate.py back into
# DEFLATE tokens (literal, or match length + distance) with the bits each
# token costs. Only fixed-code blocks (BTYPE 1), the kind the probes use.
# The text of a match is resolved against the victim's request, which is
# already in the window. Last, per position, the bits of the block and
# the length of the match that starts with sid=, for the right candidate
# and for the next hex digit.
# Run: python3 crime_tokens.py
import crime_deflate as cd

len_base, len_extra, d_base, d_extra = [], [], [], []
b = 3
for i in range(28):                      # length codes 257-284
    len_base.append(b)
    len_extra.append(0 if i < 8 else (i - 4) // 4)
    b += 1 << len_extra[-1]
len_base.append(258)                     # code 285
len_extra.append(0)
b = 1
for i in range(30):                      # distance codes 0-29
    d_base.append(b)
    d_extra.append(0 if i < 4 else (i - 2) // 2)
    b += 1 << d_extra[-1]


class bits:
    def __init__(self, data):
        self.data, self.pos = data, 0

    def get(self, n):                    # n bits, least significant first
        v = 0
        for i in range(n):
            byte = self.data[self.pos >> 3]
            v |= (byte >> (self.pos & 7) & 1) << i
            self.pos += 1
        return v

    def code(self, n):                   # Huffman code bits, MSB first
        v = 0
        for _ in range(n):
            v = v << 1 | self.get(1)
        return v


def fixed_symbol(r):
    c = r.code(7)
    if c <= 0x17:
        return 256 + c
    c = c << 1 | r.get(1)
    if 0x30 <= c <= 0xbf:
        return c - 0x30
    if 0xc0 <= c <= 0xc7:
        return 280 + c - 0xc0
    return 144 + (c << 1 | r.get(1)) - 0x190


def tokens(block, history, say=print):
    r = bits(block)
    out = bytearray(history)
    sid = 0
    head = r.get(3)
    say("  header BFINAL %d BTYPE %d: 3 bits" % (head & 1, head >> 1))
    while True:
        start = r.pos
        sym = fixed_symbol(r)
        if sym == 256:
            say("  end of block: %d bits" % (r.pos - start))
            break
        if sym < 256:
            out.append(sym)
            say("  literal %-26r %2d bits" % (chr(sym), r.pos - start))
            continue
        k = sym - 257
        n = len_base[k] + r.get(len_extra[k])
        d = r.code(5)
        dist = d_base[d] + r.get(d_extra[d])
        for _ in range(n):
            out.append(out[-dist])
        text = out[-n:].decode("ascii")
        if text.startswith("sid="):
            sid = n
        say("  match len %3d dist %3d %-12r %2d bits" % (
            n, dist, text[:10] + ("..." if n > 10 else ""), r.pos - start))
    octets = (r.pos + 3 + 7) // 8
    say("  block %d bits + 3 bits stored-block header = %d octets,"
        " + 00 00 ff ff = %d bytes; measured %d" % (
            r.pos, octets, octets + 4, len(block)))
    return bytes(out[len(history):]), r.pos, sid


def quiet(*args):
    pass


victim = cd.request("/")
for g in ("7", "8"):
    print("probe /?sid=%s:" % g)
    text = tokens(cd.probe_bytes(g), victim)[0]
    print("  decoded text equals the probe request: %s" % (
        text == cd.request("/?sid=" + g)))
print("per position: right candidate / next hex digit:"
      " sid= match length, block bits, bytes")
for k in range(len(cd.secret)):
    row = []
    for c in (cd.secret[k], cd.alphabet[(cd.alphabet.index(cd.secret[k])
                                         + 1) % 16]):
        block = cd.probe_bytes(cd.secret[:k] + c)
        text, nbits, sid = tokens(block, victim, quiet)
        row.append("%s match %2d, %d bits, %d bytes" % (
            c, sid, nbits, len(block)))
    print("  pos %d  %s / %s" % (k, row[0], row[1]))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 crime_tokens.py
# -> probe /?sid=7:
# ->   header BFINAL 0 BTYPE 1: 3 bits
# ->   literal 'G'                         8 bits
# ->   match len   4 dist 101 'ET /'       17 bits
# ->   literal '?'                         8 bits
# ->   match len   5 dist  22 'sid=7'      15 bits
# ->   match len  96 dist 107 ' HTTP/1.1\r...' 21 bits
# ->   end of block: 7 bits
# ->   block 79 bits + 3 bits stored-block header = 11 octets, + 00 00 ff ff = 15 bytes; measured 15
# ->   decoded text equals the probe request: True
# -> probe /?sid=8:
# ->   header BFINAL 0 BTYPE 1: 3 bits
# ->   literal 'G'                         8 bits
# ->   match len   4 dist 101 'ET /'       17 bits
# ->   literal '?'                         8 bits
# ->   match len   4 dist  22 'sid='       15 bits
# ->   literal '8'                         8 bits
# ->   match len  96 dist 107 ' HTTP/1.1\r...' 21 bits
# ->   end of block: 7 bits
# ->   block 87 bits + 3 bits stored-block header = 12 octets, + 00 00 ff ff = 16 bytes; measured 16
# ->   decoded text equals the probe request: True
# -> per position: right candidate / next hex digit: sid= match length, block bits, bytes
# ->   pos 0  7 match  5, 79 bits, 15 bytes / 8 match  4, 87 bits, 16 bytes
# ->   pos 1  f match  6, 79 bits, 15 bytes / 0 match  5, 87 bits, 16 bytes
# ->   pos 2  3 match  7, 79 bits, 15 bytes / 4 match  6, 87 bits, 16 bytes
# ->   pos 3  a match  8, 79 bits, 15 bytes / b match  7, 87 bits, 16 bytes
# ->   pos 4  9 match  9, 79 bits, 15 bytes / a match  8, 87 bits, 16 bytes
# ->   pos 5  c match 10, 79 bits, 15 bytes / d match  9, 87 bits, 16 bytes
# ->   pos 6  2 match 11, 80 bits, 15 bytes / 3 match 10, 87 bits, 16 bytes
# ->   pos 7  e match 12, 80 bits, 15 bytes / f match 11, 88 bits, 16 bytes
```

</details>

- **Byte chênh lệch**. Chuỗi `sid=` của lần thử chép lại `sid=` trong cookie của nạn nhân, ở 22 byte trước trong cửa sổ. Khi đoán đúng, đoạn chép dài thêm một ký tự (`match len 5 'sid=7'`). Khi đoán sai, đoạn chép dừng sau `sid=`, và ký tự đoán đi riêng thành một literal 8 bit. Khối đúng dài 79 bit, khối sai 87 bit, kể cả 3 bit header. `Z_SYNC_FLUSH` thêm sau đó một khối stored rỗng: 3 bit header, phần đệm tới hết byte, rồi 4 byte `00 00 ff ff`. Khối đúng thành 79 + 3 = 82 bit, tức 11 byte, cộng 4 byte là 15 byte. Khối sai thành 87 + 3 = 90 bit, tức 12 byte, cộng 4 byte là 16 byte.
- **Theo từng vị trí**. Đoạn chép của lần đoán đúng dài dần từ 5 tới 12 ký tự. Khối đúng luôn ngắn hơn khối sai từ 7 tới 8 bit, đủ để khác một byte.

### 10.2. CRIME trên HPACK

Cùng lần thử với HPACK: mỗi kết nối có một encoder của module, và hai request dùng chung bảng động của nó, như trên một kết nối HTTP/2. Request 1 gửi `cookie: sid=7f3a9c2e` bằng literal có đánh index. Request sau gửi `cookie: sid=<đoán>`, trong đó k ký tự đầu đúng và mọi ký tự sau được thay bằng chữ số hex kế tiếp. Mô hình cho kẻ tấn công đặt được giá trị của chính field `cookie`, vì bảng chỉ khớp khi cả tên lẫn giá trị trùng.

<details>
<summary>Code</summary>

```python
# crime_hpack.py - the probe of crime_deflate.py against HPACK, offline.
# A probe = one connection with one hpack_codec.encoder (its dynamic table
# is shared by the requests on that connection): the victim's request with
# the secret cookie, encoded with the representation given as argument,
# then a request carrying the attacker-chosen field cookie: sid=<guess>.
# The guess has k correct leading characters; every later character is
# replaced by the next hex digit. A decoder on the other side of the
# connection dissects the blocks.
# Run: python3 crime_hpack.py incremental   (or: never)
import sys

import hpack_codec as hc

secret = "7f3a9c2e"
alphabet = "0123456789abcdef"
mode = sys.argv[1]
base = [(":method", "GET"), (":scheme", "https"),
        (":authority", "www.example.net"), (":path", "/")]


def make_guess(k):
    g = secret[:k]
    for c in secret[k:]:
        g += alphabet[(alphabet.index(c) + 1) % 16]
    return g


def probe(g, huff=None):
    enc, dec = hc.encoder(), hc.decoder()
    first = enc.encode(base + [("cookie", "sid=" + secret, mode)], huff)
    rows1 = dec.decode(first)
    lines1 = enc.table.lines()
    block = enc.encode(base + [("cookie", "sid=" + g)], huff)
    return first, rows1, block, dec.decode(block), lines1


def show(title, block, rows):
    print("%s, %d bytes" % (title, len(block)))
    for i in range(0, len(block), 16):
        print("  %04x: %s" % (i, block[i:i + 16].hex(" ")))
    for r in rows:
        index = "-" if r["index"] is None else str(r["index"])
        h = "" if r["value_h"] is None else " H=%d" % r["value_h"]
        print("  off %2d len %2d %-11s index %-2s%s  %s: %s" % (
            r["off"], r["len"], r["kind"], index, h, r["name"], r["value"]))


first, rows1, block, rows, lines1 = probe(secret)
show("request 1 (cookie as %s)" % mode, first, rows1)
print("dynamic table after request 1:")
for line in lines1:
    print("  " + line)
print("probe request, cookie: sid=<guess>")
print("   k  guess     block  cookie field            no Huffman: block field")
for k in range(len(secret) + 1):
    g = make_guess(k)
    block, rows = probe(g)[2:4]
    raw, raw_rows = probe(g, False)[2:4]
    c = rows[-1]
    print("  %2d  %s  %3d    %-11s index %-2d len %2d  %3d    %2d" % (
        k, g, len(block), c["kind"], c["index"], c["len"], len(raw),
        raw_rows[-1]["len"]))
for k in (len(secret) - 1, len(secret)):
    g = make_guess(k)
    block, rows = probe(g)[2:4]
    show("probe k=%d, guess %s" % (k, g), block, rows)
if mode == "incremental":
    n = len(alphabet) ** len(secret)
    print("values 16^%d = %d, mean guesses (N+1)/2 = %s" % (
        len(secret), n, (n + 1) / 2))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 crime_hpack.py incremental
# -> request 1 (cookie as incremental), 28 bytes
# ->   0000: 82 87 41 8c f1 e3 c2 e5 f2 3a 6b a0 ab d4 54 ff
# ->   0010: 84 60 89 41 a4 81 d9 59 1b e4 11 7f
# ->   off  0 len  1 indexed     index 2   :method: GET
# ->   off  1 len  1 indexed     index 7   :scheme: https
# ->   off  2 len 14 incremental index 1  H=1  :authority: www.example.net
# ->   off 16 len  1 indexed     index 4   :path: /
# ->   off 17 len 11 incremental index 32 H=1  cookie: sid=7f3a9c2e
# -> dynamic table after request 1:
# ->   [  1] (s =  50) cookie: sid=7f3a9c2e
# ->   [  2] (s =  57) :authority: www.example.net
# ->         Table size: 107
# -> probe request, cookie: sid=<guess>
# ->    k  guess     block  cookie field            no Huffman: block field
# ->    0  804bad3f   15    incremental index 32 len 11   18    14
# ->    1  704bad3f   15    incremental index 32 len 11   18    14
# ->    2  7f4bad3f   15    incremental index 32 len 11   18    14
# ->    3  7f3bad3f   15    incremental index 32 len 11   18    14
# ->    4  7f3aad3f   15    incremental index 32 len 11   18    14
# ->    5  7f3a9d3f   15    incremental index 32 len 11   18    14
# ->    6  7f3a9c3f   15    incremental index 32 len 11   18    14
# ->    7  7f3a9c2f   15    incremental index 32 len 11   18    14
# ->    8  7f3a9c2e    5    indexed     index 62 len  1    5     1
# -> probe k=7, guess 7f3a9c2f, 15 bytes
# ->   0000: 82 87 bf 84 60 89 41 a4 81 d9 59 1b e4 14 bf
# ->   off  0 len  1 indexed     index 2   :method: GET
# ->   off  1 len  1 indexed     index 7   :scheme: https
# ->   off  2 len  1 indexed     index 63  :authority: www.example.net
# ->   off  3 len  1 indexed     index 4   :path: /
# ->   off  4 len 11 incremental index 32 H=1  cookie: sid=7f3a9c2f
# -> probe k=8, guess 7f3a9c2e, 5 bytes
# ->   0000: 82 87 bf 84 be
# ->   off  0 len  1 indexed     index 2   :method: GET
# ->   off  1 len  1 indexed     index 7   :scheme: https
# ->   off  2 len  1 indexed     index 63  :authority: www.example.net
# ->   off  3 len  1 indexed     index 4   :path: /
# ->   off  4 len  1 indexed     index 62  cookie: sid=7f3a9c2e
# -> values 16^8 = 4294967296, mean guesses (N+1)/2 = 2147483648.5
```

</details>

- **k từ 0 tới 7**. Khối luôn dài 15 byte, 18 byte nếu không nén Huffman. Lần đoán đúng 7 ký tự cũng là một cặp tên và giá trị mới, nên encoder chỉ tìm được tên `cookie` và gửi một literal 11 byte. Đoán đúng một phần không đổi được byte nào.
- **k = 8**. Lần đoán đúng cả giá trị trùng entry 62, nên field thành một byte `be` và khối còn 5 byte. Đây là tín hiệu duy nhất mà kẻ tấn công nhận được.

RFC 7541 mục 7.1.1 mô tả đúng điều này: "HPACK mitigates but does not completely prevent attacks modeled on CRIME [CRIME] by forcing a guess to match an entire header field value rather than individual characters. Attackers can only learn whether a guess is correct or not, so they are reduced to brute-force guesses for the header field values". Với bí mật lấy đều trong $N = 16^8$ giá trị, số lần đoán trung bình là $(N + 1)/2 = 2147483648.5$, so với 128 lần của DEFLATE. Cùng mục RFC đó cảnh báo rằng độ an toàn phụ thuộc vào entropy của giá trị: "values with high entropy are unlikely to be recovered successfully. However, values with low entropy remain vulnerable."

Điều kiện để tấn công là hai bên không tin nhau cùng dùng một bảng động: một bên thêm entry, bên kia dò được entry đó. Theo RFC 7541 mục 7.1.1, điều này xảy ra khi bên trung gian gom request của nhiều client lên một kết nối, hay gom response của nhiều origin server lên một kết nối tới client. Trình duyệt cũng phải tính tới nó: "Web browsers also need to assume that requests made on the same connection by different web origins [ORIGIN] are made by mutually distrustful entities".

### 10.3. CRIME với cookie ngoài bảng động

Lần thử cuối giữ nguyên mọi thứ, chỉ đổi cách request 1 gửi cookie thành literal không bao giờ đánh index.

<details>
<summary>Output</summary>

```bash
python3 crime_hpack.py never
# -> request 1 (cookie as never), 29 bytes
# ->   0000: 82 87 41 8c f1 e3 c2 e5 f2 3a 6b a0 ab d4 54 ff
# ->   0010: 84 1f 11 89 41 a4 81 d9 59 1b e4 11 7f
# ->   off  0 len  1 indexed     index 2   :method: GET
# ->   off  1 len  1 indexed     index 7   :scheme: https
# ->   off  2 len 14 incremental index 1  H=1  :authority: www.example.net
# ->   off 16 len  1 indexed     index 4   :path: /
# ->   off 17 len 12 never       index 32 H=1  cookie: sid=7f3a9c2e
# -> dynamic table after request 1:
# ->   [  1] (s =  57) :authority: www.example.net
# ->         Table size:  57
# -> probe request, cookie: sid=<guess>
# ->    k  guess     block  cookie field            no Huffman: block field
# ->    0  804bad3f   15    incremental index 32 len 11   18    14
# ->    1  704bad3f   15    incremental index 32 len 11   18    14
# ->    2  7f4bad3f   15    incremental index 32 len 11   18    14
# ->    3  7f3bad3f   15    incremental index 32 len 11   18    14
# ->    4  7f3aad3f   15    incremental index 32 len 11   18    14
# ->    5  7f3a9d3f   15    incremental index 32 len 11   18    14
# ->    6  7f3a9c3f   15    incremental index 32 len 11   18    14
# ->    7  7f3a9c2f   15    incremental index 32 len 11   18    14
# ->    8  7f3a9c2e   15    incremental index 32 len 11   18    14
# -> probe k=7, guess 7f3a9c2f, 15 bytes
# ->   0000: 82 87 be 84 60 89 41 a4 81 d9 59 1b e4 14 bf
# ->   off  0 len  1 indexed     index 2   :method: GET
# ->   off  1 len  1 indexed     index 7   :scheme: https
# ->   off  2 len  1 indexed     index 62  :authority: www.example.net
# ->   off  3 len  1 indexed     index 4   :path: /
# ->   off  4 len 11 incremental index 32 H=1  cookie: sid=7f3a9c2f
# -> probe k=8, guess 7f3a9c2e, 15 bytes
# ->   0000: 82 87 be 84 60 89 41 a4 81 d9 59 1b e4 11 7f
# ->   off  0 len  1 indexed     index 2   :method: GET
# ->   off  1 len  1 indexed     index 7   :scheme: https
# ->   off  2 len  1 indexed     index 62  :authority: www.example.net
# ->   off  3 len  1 indexed     index 4   :path: /
# ->   off  4 len 11 incremental index 32 H=1  cookie: sid=7f3a9c2e
```

</details>

- **Request 1** dài 29 byte thay cho 28. Literal không bao giờ đánh index có tiền tố 4 bit, nên index 32 của `cookie` cần hai byte `1f 11`.
- **Bảng động** sau request 1 chỉ có `:authority`. Giá trị bí mật không nằm trong bảng nào.
- **Mọi lần đoán**, kể cả lần đoán đúng cả 8 ký tự, cho cùng 15 byte. Khối của k = 7 và k = 8 chỉ khác nhau ở hai byte Huffman cuối, không khác độ dài.

Hình dưới đây đặt ba phép đo của mục 10.1 tới 10.3 cạnh nhau, trên cùng một trục byte. Mỗi chấm là một lần thử, đặt ở độ dài của request mang phần đoán. Chấm cam là lần thử đúng: ký tự đúng ở vị trí đầu với DEFLATE, cả 8 ký tự với HPACK. Chấm xanh là các lần thử sai. Với DEFLATE, chấm cam thấp hơn mọi chấm khác. Với HPACK, nó chỉ thấp hơn khi cookie nằm trong bảng động.

<p align="center">
  <img src="images/side_channel.svg" alt="Ba biểu đồ chấm: với DEFLATE, ký tự đúng ở vị trí đầu cho 15 byte, 15 ký tự sai cho 16 byte. Với HPACK và literal có đánh index, chỉ lần đoán đúng cả 8 ký tự cho 5 byte, mọi lần khác 15 byte. Với literal không bao giờ đánh index, mọi lần đều 15 byte">
</p>

Đây là lựa chọn mà RFC 7541 mục 7.1.3 gợi ý cho `cookie` và `authorization` (mục 7.2). nghttp2, encoder của curl, chọn đúng như vậy cho `authorization` và cho cookie có giá trị ngắn hơn 20 byte (mục 8.1). Cookie từ 20 byte trở lên thì được thêm vào bảng động, và request sau gửi nó bằng một byte (mục 7.3). Encoder QUICHE của Chrome không dùng literal không bao giờ đánh index, và mục 8.3 thấy hai mẩu cookie vào bảng động rồi được gửi lại bằng index.

### 10.4. Mã Huffman và độ dài của chuỗi

Bảng Huffman của HPACK cố định, nên nó không học gì từ dữ liệu như DEFLATE. Nhưng độ dài mã khác nhau theo ký tự, nên độ dài của một chuỗi nén Huffman vẫn phụ thuộc vào nội dung của nó. Chương trình dưới đây đo mức phụ thuộc đó.

<details>
<summary>Code</summary>

```python
# crime_huff.py - how the static Huffman code (RFC 7541 Appendix B) makes
# the length of a string literal depend on its characters, offline.
# Code lengths come from hpack_codec.codes, parsed from rfc7541.txt.
# Run: python3 crime_huff.py
from math import comb

import hpack_codec as hc

classes = [
    ("digits 0-9", "0123456789"),
    ("hex letters a-f", "abcdef"),
    ("lowercase a-z", "abcdefghijklmnopqrstuvwxyz"),
    ("uppercase A-Z", "ABCDEFGHIJKLMNOPQRSTUVWXYZ"),
    ("symbols", "".join(chr(c) for c in range(33, 127)
                        if not chr(c).isalnum())),
]


def bits(s):
    return sum(hc.codes[ord(c)][1] for c in s)


print("code length per class, bits (min-max) and characters per length:")
for name, chars in classes:
    by_len = {}
    for c in chars:
        by_len.setdefault(hc.codes[ord(c)][1], []).append(c)
    detail = "  ".join("%d:%s" % (n, "".join(by_len[n]))
                       for n in sorted(by_len))
    print("  %-16s %2d chars  %2d-%-2d  %s" % (
        name, len(chars), min(by_len), max(by_len), detail))

print("made-up 8-character secrets:")
print("  secret     bits  Huffman  raw  put_str (H bit)")
for s in ("31415926", "7f3a9c2e", "acecacea", "bdfbdfbd", "deadbeef",
          "ABCDEFGH", "zqxjkvwy", "~^|<>{}`"):
    h = hc.huff_encode(s.encode("ascii"))
    p = hc.put_str(s.encode("ascii"))
    print("  %s  %4d  %4d     %3d   %2d (H=%d)" % (
        s, bits(s), len(h), len(s), len(p), p[0] >> 7))

hexd = "0123456789abcdef"
lo = min(hc.codes[ord(c)][1] for c in hexd)
short = "".join(c for c in hexd if hc.codes[ord(c)][1] == lo)
long = "".join(c for c in hexd if hc.codes[ord(c)][1] == lo + 1)
print("hex digits: %s cost %d bits, %s cost %d bits, other lengths: %d" % (
    short, lo, long, lo + 1, 16 - len(short) - len(long)))
total, by_bytes = 0, {}
for j in range(9):
    n = comb(8, j) * len(long) ** j * len(short) ** (8 - j)
    nbits = 8 * lo + j
    nbytes = (nbits + 7) // 8
    by_bytes[nbytes] = by_bytes.get(nbytes, 0) + n
    total += n
    print("  %d of 8 from %s: %2d bits -> %d bytes, %10d values" % (
        j, long, nbits, nbytes, n))
for nbytes in sorted(by_bytes):
    print("  Huffman length %d bytes: %10d of %d values" % (
        nbytes, by_bytes[nbytes], total))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 crime_huff.py
# -> code length per class, bits (min-max) and characters per length:
# ->   digits 0-9       10 chars   5-6   5:012  6:3456789
# ->   hex letters a-f   6 chars   5-6   5:ace  6:bdf
# ->   lowercase a-z    26 chars   5-7   5:aceiost  6:bdfghlmnpru  7:jkqvwxyz
# ->   uppercase A-Z    26 chars   6-8   6:A  7:BCDEFGHIJKLMNOPQRSTUVWY  8:XZ
# ->   symbols          32 chars   6-19  6:%-./=_  7::  8:&*,;  10:!"()?  11:'+|  12:#>  13:$@[]~  14:^}  15:<`{  19:\
# -> made-up 8-character secrets:
# ->   secret     bits  Huffman  raw  put_str (H bit)
# ->   31415926    45     6       8    7 (H=1)
# ->   7f3a9c2e    44     6       8    7 (H=1)
# ->   acecacea    40     5       8    6 (H=1)
# ->   bdfbdfbd    48     6       8    7 (H=1)
# ->   deadbeef    44     6       8    7 (H=1)
# ->   ABCDEFGH    55     7       8    8 (H=1)
# ->   zqxjkvwy    56     7       8    8 (H=1)
# ->   ~^|<>{}`   109    14       8    9 (H=0)
# -> hex digits: 012ace cost 5 bits, 3456789bdf cost 6 bits, other lengths: 0
# ->   0 of 8 from 3456789bdf: 40 bits -> 5 bytes,    1679616 values
# ->   1 of 8 from 3456789bdf: 41 bits -> 6 bytes,   22394880 values
# ->   2 of 8 from 3456789bdf: 42 bits -> 6 bytes,  130636800 values
# ->   3 of 8 from 3456789bdf: 43 bits -> 6 bytes,  435456000 values
# ->   4 of 8 from 3456789bdf: 44 bits -> 6 bytes,  907200000 values
# ->   5 of 8 from 3456789bdf: 45 bits -> 6 bytes, 1209600000 values
# ->   6 of 8 from 3456789bdf: 46 bits -> 6 bytes, 1008000000 values
# ->   7 of 8 from 3456789bdf: 47 bits -> 6 bytes,  480000000 values
# ->   8 of 8 from 3456789bdf: 48 bits -> 6 bytes,  100000000 values
# ->   Huffman length 5 bytes:    1679616 of 4294967296 values
# ->   Huffman length 6 bytes: 4293287680 of 4294967296 values
```

</details>

- **Theo lớp ký tự**. Chữ số tốn 5 hay 6 bit, chữ thường từ 5 tới 7 bit, chữ hoa từ 6 tới 8 bit, ký hiệu từ 6 tới 19 bit.
- **Bí mật 8 ký tự**. `acecacea` dài 5 byte sau khi nén, `31415926` dài 6 byte, `ABCDEFGH` dài 7 byte. Tám ký hiệu `~^|<>{}` và dấu backtick cần 109 bit, dài hơn bản gốc, nên `put_str` gửi nguyên văn.
- **8 chữ số hex**. `012ace` tốn 5 bit, `3456789bdf` tốn 6 bit. Chuỗi Huffman dài 5 byte chỉ khi cả 8 ký tự thuộc `012ace`: 1679616 trong 4294967296 giá trị. Mọi giá trị khác dài 6 byte.

Độ dài vì vậy để lộ một phần các ký tự, kể cả khi field không bao giờ vào bảng động. Với 8 chữ số hex, chuỗi dài 5 byte thu hẹp bí mật từ 4294967296 xuống 1679616 giá trị, còn chuỗi dài 6 byte chỉ loại 1679616 giá trị đó. [RFC 7541 mục 7.2](https://www.rfc-editor.org/rfc/rfc7541#section-7.2) nhắc tới mức rò rỉ này và kết luận: "There is no currently known attack against a static Huffman encoding. A study has shown that using a static Huffman encoding table created an information leakage; however, this same study concluded that an attacker could not take advantage of this information leakage to recover any meaningful amount of information". Lab không kết luận gì xa hơn câu đó.

## 11. Sai lầm thường gặp

1. **Quên byte nối tiếp khi giá trị bằng đúng $2^N - 1$.** Tiền tố toàn bit 1 nghĩa là còn byte nối tiếp, kể cả khi phần dư bằng 0. Với tiền tố 4 bit, 15 phải viết thành `0f 00` (mục 4). Gửi `0f` một mình thì decoder đọc byte kế tiếp như byte nối tiếp, và mọi thứ sau đó lệch.
2. **Nghĩ mã Huffman luôn làm chuỗi ngắn đi.** Mã dài từ 5 tới 30 bit. `*/*` tốn 22 bit, vẫn 3 byte như bản gốc (mục 5.2), và chuỗi 8 ký hiệu ở mục 10.4 cần 109 bit, dài hơn 64 bit của bản gốc. Vì vậy cờ H được chọn cho từng chuỗi, và curl, Chrome, nginx chỉ nén khi bản Huffman ngắn hơn bản gốc, dù chỉ một byte (mục 5.4). Decoder phải nhận cả hai dạng ở mọi chỗ.
3. **Coi index của một entry động là cố định.** Entry mới luôn vào ở index 62, nên mỗi lần thêm đẩy index của mọi entry cũ lên một. Ở C.3, cùng entry `:authority` là 62, rồi 63, rồi 64 (mục 6.1). Decoder giải mỗi index theo bảng ở đúng lúc đọc nó. Ở C.5.3, `c1` đứng trước literal `date` nên vẫn trỏ được `cache-control`, entry mà chính literal đó đẩy ra (mục 6.2).
4. **Tính kích thước entry trên độ dài trên dây.** RFC 7541 mục 4.1 cộng độ dài của tên và giá trị đã giải mã với 32. Sau request đầu của curl ở mục 8.1, bảng của nginx có 151 byte, tính trên `www.example.net` 15 byte và `curl/7.81.0` 11 byte, không trên 12 và 8 byte Huffman. Hai bên tính khác nhau thì sẽ đẩy ra khác entry, và các index sau đó lệch.
5. **Coi entry lớn hơn bảng là lỗi.** RFC 7541 mục 4.4 chỉ làm rỗng bảng và bỏ entry đó. nginx làm đúng ở ca C3 của mục 6.3. Response của nginx cho Chrome dựa vào quy tắc này: sau lệnh `20`, mỗi literal có đánh index chỉ làm rỗng bảng (mục 8.3). Decoder báo lỗi ở đây sẽ đóng kết nối với một server đúng luật.
6. **Bỏ qua khối field của stream định bỏ.** Hai bên chỉ giữ bảng động giống nhau khi bên nhận làm mọi bước thêm và đẩy ra mà khối yêu cầu (mục 6.1). RFC 9113 mục 4.3 vì vậy đòi giải mã cả khối của stream sẽ bị bỏ (mục 3.3). Bỏ qua một khối có literal có đánh index thì mọi index động sau đó trỏ sai entry. nginx 1.30.9 thêm `x-a: 1` từ khối của một stream mà nó từ chối, và stream sau lấy lại field đó bằng `be` (mục 9.4).
7. **Kiểm encoder chỉ với nginx.** Bộ giải mã của nginx 1.30.9 nhận hai thứ mà RFC 7541 không cho encoder gửi. Đó là padding Huffman dài hơn 7 bit (mục 9.2) và lệnh cập nhật kích thước nằm sau một field (ca D6, mục 6.4). Encoder có lỗi như vậy vẫn nhận 200 từ nginx. nghttp2 và QUICHE từ chối lệnh đặt sai chỗ, và module của note từ chối cả hai lỗi.
8. **Đọc số trong dòng log `out of bound` của nginx như index trên dây.** nginx trừ 62 trước khi ghi log. Byte `de` (index 94) cho `out of bound hpack table index: 32`, và `c0` (index 64) cho `2` (mục 6.3, 7.1). Số 0 trong dòng log này là index 62, như ở ca C4.
9. **Coi literal không bao giờ đánh index là cách che giá trị.** Giá trị vẫn đi trong mỗi khối, nguyên văn hay nén Huffman. Ở request 2 và 3 của curl, `authorization` và `cookie` chiếm 27 trong 38 byte (mục 8.1). Mẫu bit này chỉ giữ giá trị ngoài bảng động, để độ dài khối không cho biết lần đoán nào đúng (mục 10.3). nginx làm proxy HTTP/2 cũng không giữ dấu hiệu này: nó gửi `authorization` lên upstream bằng literal không đánh index (mục 7.2).
10. **Nghĩ HPACK đã chặn hẳn tấn công kiểu CRIME.** HPACK chỉ buộc kẻ tấn công đoán nguyên giá trị (mục 10.2). Với 8 chữ số hex, số lần đoán trung bình là 2147483648.5, thay cho 128 lần của DEFLATE. Giá trị có entropy thấp vẫn bị đoán ra, như RFC 7541 mục 7.1.1 cảnh báo. Độ dài Huffman cũng để lộ một phần các ký tự, kể cả khi field không vào bảng nào: với 8 chữ số hex, chuỗi 5 byte chỉ còn 1679616 giá trị có thể (mục 10.4).
11. **Nghĩ server dùng lại các entry nó thêm vào bảng của client.** Encoder response của nginx không giữ bảng, nên không bao giờ gửi index từ 62 trở lên (mục 7.3). Sau 20 response trên một kết nối, bộ giải mã của libnghttp2, thư viện HPACK của curl, giữ 70 entry, tổng 4067 byte, mà không entry nào được đọc (mục 8.2). Client gửi SETTINGS_HEADER_TABLE_SIZE thì nginx đặt bảng của chiều response về 0, và chi phí này mất đi (mục 8.3).
12. **Chỉ đọc field `cookie` đầu tiên của request.** Chrome cắt cookie thành từng mẩu, mỗi mẩu một field, để mỗi mẩu vào bảng động riêng (mục 8.3). RFC 9113 mục 8.2.3 cho phép điều đó, và bắt bên nhận nối các mẩu bằng `"; "` trước khi đưa ra ngoài HTTP/2. Code chỉ lấy field `cookie` đầu tiên của request `/a.css` sẽ thấy `a=1` và mất `b=22`.
13. **Giới hạn bộ nhớ của decoder chỉ bằng kích thước bảng.** Bảng có giới hạn, nhưng dữ liệu giải mã ra từ một khối thì không. Ở ca C2, một byte `be` trả lại một field dài 4064 byte (mục 9.3). nginx đếm tổng tên cộng giá trị sau khi giải mã, và một khối có tổng 32769 byte nhận ENHANCE_YOUR_CALM ([2.md mục 10.3](../2.md#103-giới-hạn-field-và-continuation-flood)).

## 12. Tóm tắt nhanh (cheat sheet)

Bảng dưới đây tóm tắt năm loại byte đầu của [RFC 7541 mục 6](https://www.rfc-editor.org/rfc/rfc7541#section-6), gồm bốn cách biểu diễn field và lệnh cập nhật kích thước bảng động, mỗi loại kèm một ví dụ đã gặp trong lab (mục 3.4).

<div align="center">

| Mẫu bit | Byte đầu | Loại | Tiền tố | Bảng động | Ví dụ | Mục |
|:---|:---|:---|---:|:---|:---|:---|
| `1` | `80`-`ff` | Field biểu diễn bằng index | 7 | Không đổi | `82` = `:method: GET`, `be` = index 62 | 6.1, 7.1 |
| `01` | `40`-`7f` | Literal có đánh index | 6 | Thêm field ở index 62 | `41` + chuỗi: tên `:authority` ở index 1 | 3.1, 7.1 |
| `001` | `20`-`3f` | Cập nhật kích thước bảng động | 5 | Đẩy entry ra nếu kích thước giảm | `20` = kích thước 0, `3f e1 1f` = 4096 | 6.4 |
| `0001` | `10`-`1f` | Literal không bao giờ đánh index | 4 | Không đổi, bên chuyển tiếp phải giữ mẫu bit | `1f 08` + chuỗi: tên `authorization` ở index 23 | 7.1, 7.2, 8.1 |
| `0000` | `00`-`0f` | Literal không đánh index | 4 | Không đổi | `0f 2b` + chuỗi: tên `user-agent` ở index 58 | 7.1 |

</div>

Bảng dưới đây gom các con số và quy tắc của decoder.

<div align="center">

| Phần | Quy tắc | Mục |
|:---|:---|:---|
| Số nguyên | Nhỏ hơn $2^N - 1$ thì nằm trong tiền tố. Không thì tiền tố đầy, rồi nhóm 7 bit, nhóm thấp trước, bit cao 1 khi còn byte sau | 4 |
| Chuỗi | Bit H, độ dài tiền tố 7 bit tính trên dây, rồi các byte | 5.1 |
| Mã Huffman | 257 symbol, mã dài 5-30 bit, EOS là 30 bit 1 | 5.2 |
| Padding | Bit 1 tới hết byte. Padding dài hơn 7 bit hay có bit 0, và chuỗi chứa EOS, là lỗi giải mã | 5.3 |
| Index | 1-61 là bảng tĩnh, 62 là entry mới nhất của bảng động. Lớn hơn 61 cộng số entry là lỗi. 0 là lỗi với field biểu diễn bằng index, còn với literal thì nghĩa là tên mới | 6.1, 9.2 |
| Kích thước entry | Tên + giá trị + 32, trên chuỗi đã giải mã | 6.2 |
| Thêm entry | Đẩy entry cũ nhất ra tới khi vừa. Entry lớn hơn mức tối đa làm rỗng bảng, không phải lỗi | 6.2 |
| Mức tối đa | 4096 lúc đầu, decoder đặt bằng SETTINGS_HEADER_TABLE_SIZE, encoder báo bằng lệnh `001` ở đầu khối | 6.4 |
| Lỗi giải mã | Lỗi của cả kết nối, GOAWAY với COMPRESSION_ERROR | 3.3 |

</div>

Bảng dưới đây gom những gì nginx 1.30.9 làm trong các lab.

<div align="center">

| Phần | nginx 1.30.9 | Mục |
|:---|:---|:---|
| Bảng của chiều request | 4096 byte, không gửi SETTINGS_HEADER_TABLE_SIZE, cấp ở entry đầu tiên, tên và giá trị trong một vùng đệm vòng | 6.3, 6.4 |
| Số nguyên | Tối đa 4 byte, kể cả byte tiền tố | 4, 9.2 |
| Index sai, Huffman sai, kích thước lớn hơn 4096 | GOAWAY với COMPRESSION_ERROR | 6.3, 6.4, 9.2 |
| Khối dừng giữa một cách biểu diễn | GOAWAY với FRAME_SIZE_ERROR | 9.2 |
| Khác RFC 7541 | Nhận padding 8 và 29 bit. Lệnh kích thước 0 gửi trước entry đầu tiên bị ghi đè | 6.4, 9.2 |
| Dễ dãi hơn nghttp2 và QUICHE | Nhận lệnh kích thước đứng sau một field | 6.4 |
| Debug log | `table account: S free:F` trước mỗi lần thêm. Số trong dòng `out of bound` là index trừ 62 | 6.3 |
| Encoder response | `:status` 200, 204, 206, 304, 400, 404, 500 một byte. Năm literal có đánh index mỗi response 200, không bao giờ trỏ tới | 7.3, 8.2 |
| Sau SETTINGS_HEADER_TABLE_SIZE của client | Response kế tiếp mở đầu bằng `20` | 6.4, 8.3 |
| Stream bị từ chối | Vẫn đọc khối và thêm literal có đánh index vào bảng. Chuỗi của literal khác bị nhảy qua, không kiểm Huffman | 9.4 |
| Proxy HTTP/2 | Gửi mọi field thường của client lên upstream bằng `00` với tên mới, kể cả field tới bằng literal không bao giờ đánh index | 7.2 |

</div>

Bảng dưới đây so ba encoder trong lab.

<div align="center">

| Encoder | Thêm vào bảng động | Literal không bao giờ đánh index | Mục |
|:---|:---|:---|:---|
| nghttp2 1.43.0, của curl | Mọi field trừ 8 tên cố định như `:path` và `etag`, và entry lớn hơn 3/4 bảng | `authorization`, cookie ngắn hơn 20 byte | 7.3, 8.1 |
| QUICHE, của Chrome 159 | Mọi field thường và `:authority`. Cookie được cắt thành từng mẩu ở dấu `;` | Không dùng | 7.3, 8.3 |
| nginx 1.30.9, của response | Tám field cố định, không bao giờ trỏ lại | Không dùng | 7.3, 8.2 |

</div>

- Khối field là một dãy cách biểu diễn field và lệnh cập nhật kích thước bảng động, không có dấu phân cách. Bit cao của byte đầu cho biết loại, phần còn lại của byte là tiền tố của một số nguyên.
- Mỗi chiều của kết nối có một bảng động riêng. Bên nhận giải mã mọi khối theo thứ tự, kể cả khối của stream sẽ bị bỏ.
- Bảng động là hàng đợi FIFO đo bằng byte. Entry mới vào ở 62, entry cũ nhất ra trước.
- Lệnh cập nhật kích thước đứng ở đầu khối, tối đa hai lệnh, và không lớn hơn mức decoder cho phép.
- Bảng chỉ khớp nguyên field, nên độ dài khối chỉ cho biết một lần đoán đúng hay sai cả giá trị. Field bí mật có entropy thấp thì gửi bằng literal không bao giờ đánh index.

## 13. Nguồn tham khảo

- R. Peon, H. Ruellan, RFC 7541, *HPACK: Header Compression for HTTP/2*, 2015, gần như toàn bộ. Phần dùng: mục tiêu và vai trò của encoder (mục 1, 1.1, 2), không gian index (mục 2.3), kích thước entry, eviction và cập nhật kích thước (mục 4), số nguyên và chuỗi (mục 5). Cùng với đó là các cách biểu diễn (mục 6), CRIME, literal không bao giờ đánh index, Huffman và giới hạn bộ nhớ (mục 7). Appendix A, B và C cho bảng tĩnh, mã Huffman và các ví dụ mà module kiểm. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7541)
- M. Thomson, C. Benfield, RFC 9113, *HTTP/2*, 2022. Phần dùng: khối field và context nén của mỗi bên (mục 4.3, 4.3.1), mã lỗi (mục 5.4, 7), cookie cắt thành từng mẩu (mục 8.2.3). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9113)
- P. Deutsch, RFC 1951, *DEFLATE Compressed Data Format Specification version 1.3*, 1996, mục 2 về literal và cặp độ dài, khoảng cách, mục 3.2.6 về mã Huffman cố định. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1951)
- J. Rizzo, T. Duong, *The CRIME attack*, slide trình bày tại ekoparty 2012. Phần dùng: nguyên lý đo độ dài sau khi nén, và slide "Compression in SPDY" về việc SPDY dùng chung một context nén cho mọi request cùng chiều. [docs.google.com](https://docs.google.com/presentation/d/11eBmGiHbYcHR9gL5nDyZChu_-lCa2GizeuOfaLU2HOU/edit)
- Wikipedia, *CRIME*, bản sửa đổi tháng 5/2015 mà RFC 7541 trích dẫn, về tác giả và hội nghị công bố CRIME. [en.wikipedia.org](https://en.wikipedia.org/w/index.php?title=CRIME&oldid=660948120)
- nginx 1.30.9, mã nguồn tại tag [release-1.30.9](https://github.com/nginx/nginx/tree/release-1.30.9). Phần dùng: bộ giải mã HPACK trong `src/http/v2/ngx_http_v2.c` và `ngx_http_v2_table.c`, encoder của response trong `ngx_http_v2_filter_module.c`, mã Huffman trong `src/http/ngx_http_huff_decode.c` và `ngx_http_huff_encode.c`. Cùng với đó là các hằng số trong `ngx_http_v2.h`, module proxy HTTP/2 trong `src/http/modules/ngx_http_proxy_v2_module.c`, cấu trúc của mỗi field trong danh sách request trong `src/core/ngx_hash.h`, và độ dài tối đa của dòng log trong `src/core/ngx_log.h`.
- nghttp2 1.43.0, mã nguồn tại tag [v1.43.0](https://github.com/nghttp2/nghttp2/tree/v1.43.0): `lib/nghttp2_hd.c`, encoder và decoder HPACK mà curl 7.81.0 dùng, và `lib/includes/nghttp2/nghttp2.h`, các hàm đọc số entry và kích thước bảng của decoder.
- QUICHE tại commit [ac027f30](https://quiche.googlesource.com/quiche/+/ac027f3065b8dcdf268386040785a5dc759f79a9), bản mà [`DEPS` dòng 447](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/DEPS#447) của Chromium 159.0.8154.112 ghim. Phần dùng: encoder HPACK trong `quiche/http2/hpack/hpack_encoder.cc` và `hpack_constants.h`, lời gọi encoder trong `quiche/http2/core/spdy_framer.cc`, bộ giải mã trong `quiche/http2/hpack/decoder/hpack_decoder_state.cc`.
- Chromium 159.0.8154.112, mã nguồn tại tag [159.0.8154.112](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112): `net/spdy/spdy_session.cc` về kích thước bảng của decoder và về sự kiện NetLog trước khi mã hóa HEADERS, `net/spdy/buffered_spdy_framer.h` về đường gọi tới `SpdyFramer` của QUICHE.
- zlib 1.2.11, mã nguồn tại tag [v1.2.11](https://github.com/madler/zlib/tree/v1.2.11): `deflate.c` về sync flush, `trees.c` về cách chọn mã Huffman cố định hay động.
- Linux kernel v6.8, mã nguồn tại tag [v6.8](https://github.com/torvalds/linux/tree/v6.8): `net/core/dev.c` và `drivers/net/loopback.c` về hai bản của mỗi gói trong capture trên `lo`.
